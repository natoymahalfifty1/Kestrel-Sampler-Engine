#include "kestrel/audio_analysis.hpp"

#include "kestrel/audio_buffer.hpp"

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>

namespace {

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require_near(
    const double actual,
    const double expected,
    const double tol,
    const char* message) {
    if (!(std::fabs(actual - expected) <= tol)) {
        throw std::runtime_error(
            std::string(message) + " (actual=" + std::to_string(actual) +
            ", expected=" + std::to_string(expected) + ")");
    }
}

void test_invalid_inputs() {
    // 0 channels (default-constructed empty AudioBuffer)
    const kestrel::AudioBuffer empty_buf{};
    const auto r_ch0 = kestrel::analyze_audio_buffer(empty_buf, 48000U);
    require(!r_ch0.valid, "0-channel buffer must be invalid");
    require(r_ch0.left.peak_dbfs == -144.0F && r_ch0.combined.rms_dbfs == -144.0F,
            "invalid report must keep default -144 dBFS");

    // 3 channels (> 2 unsupported)
    const kestrel::AudioBuffer ch3_buf(3U, 128U);
    const auto r_ch3 = kestrel::analyze_audio_buffer(ch3_buf, 48000U);
    require(!r_ch3.valid, "3-channel buffer must be invalid");

    // sample_rate == 0
    const kestrel::AudioBuffer mono_buf(1U, 128U);
    const auto r_sr0 = kestrel::analyze_audio_buffer(mono_buf, 0U);
    require(!r_sr0.valid, "sample_rate=0 must be invalid");
    require(r_sr0.fft_frames_analyzed == 0U, "invalid report must analyze 0 FFT frames");
}

void test_silence_and_dbfs_floor() {
    const kestrel::AudioBuffer silent(2U, 4096U);
    const auto r = kestrel::analyze_audio_buffer(silent, 48000U);
    require(r.valid, "silent stereo buffer must be valid");
    require(r.channel_count == 2U && r.frame_count == 4096U, "metadata mismatch");
    require_near(r.duration_seconds, 4096.0 / 48000.0, 1e-12, "duration mismatch");
    require(r.left.peak_linear == 0.0F && r.left.rms_linear == 0.0F, "silent L must be 0");
    require(r.left.peak_dbfs == -144.0F && r.left.rms_dbfs == -144.0F, "silent L dBFS floor must be -144");
    require(r.left.crest_factor_db == 0.0F, "silent crest factor must be 0");
    require(r.combined.clipped_sample_count == 0U, "silent clipped count must be 0");
    require(r.fft_frames_analyzed == 1U, "4096 frames must analyze 1 FFT frame");
    require(r.spectral_centroid_hz == 0.0, "silent centroid must be 0");
    for (const auto& band : r.bands) {
        require(band.energy_linear == 0.0F && band.energy_dbfs == -144.0F,
                "silent bands must be 0 / -144 dBFS");
    }

    // Very tiny non-zero sample (1e-9) clamps at 20*log10(1e-7) = -140 dBFS
    kestrel::AudioBuffer tiny(1U, 16U);
    tiny.set_sample(0U, 0U, 1.0e-9F);
    const auto rt = kestrel::analyze_audio_buffer(tiny, 48000U);
    require(rt.valid, "tiny mono buffer must be valid");
    require_near(rt.left.peak_dbfs, -140.0, 1e-4, "tiny non-zero sample must clamp to -140 dBFS");
}

void test_clipping_boundary_and_mono_stereo_combined() {
    // Strict |x| > 1.0F boundary: +/-1.0F must NOT count as clipped.
    kestrel::AudioBuffer clip_buf(2U, 4U);
    clip_buf.set_sample(0U, 0U, 1.0F);
    clip_buf.set_sample(0U, 1U, -1.0F);
    clip_buf.set_sample(0U, 2U, 1.0001F);
    clip_buf.set_sample(0U, 3U, 0.0F);

    clip_buf.set_sample(1U, 0U, -1.0001F);
    clip_buf.set_sample(1U, 1U, 1.5F);
    clip_buf.set_sample(1U, 2U, -1.0F);
    clip_buf.set_sample(1U, 3U, 1.0F);

    const auto rc = kestrel::analyze_audio_buffer(clip_buf, 48000U);
    require(rc.valid, "clip buffer must be valid");
    require(rc.left.clipped_sample_count == 1U, "L must have exactly 1 clipped sample");
    require(rc.right.clipped_sample_count == 2U, "R must have exactly 2 clipped samples");
    require(rc.combined.clipped_sample_count == 3U, "combined must sum L+R clipped samples");
    require_near(rc.combined.peak_linear, 1.5, 1e-6, "combined peak must be max(L,R)");

    // Mono combined == left (never divided by 2); right remains default.
    kestrel::AudioBuffer mono(1U, 100U);
    for (std::size_t i = 0U; i < 100U; ++i) {
        mono.set_sample(0U, i, 0.5F);
    }
    const auto rm = kestrel::analyze_audio_buffer(mono, 48000U);
    require(rm.valid, "mono buffer must be valid");
    require_near(rm.left.peak_linear, 0.5, 1e-6, "mono L peak mismatch");
    require_near(rm.left.rms_linear, 0.5, 1e-6, "mono L rms mismatch");
    require_near(rm.combined.rms_linear, 0.5, 1e-6, "mono combined rms must equal left");
    require_near(rm.combined.crest_factor_db, 0.0, 1e-4, "DC crest factor must be 0 dB");
    require(rm.right.peak_linear == 0.0F && rm.right.peak_dbfs == -144.0F,
            "mono right channel must remain default");

    // Stereo with L = 1.0F, R = 0.0F => combined RMS = sqrt(0.5) ≈ -3.0103 dBFS.
    kestrel::AudioBuffer stereo(2U, 100U);
    for (std::size_t i = 0U; i < 100U; ++i) {
        stereo.set_sample(0U, i, 1.0F);
        stereo.set_sample(1U, i, 0.0F);
    }
    const auto rs = kestrel::analyze_audio_buffer(stereo, 48000U);
    require(rs.valid, "stereo buffer must be valid");
    require_near(rs.left.rms_linear, 1.0, 1e-6, "stereo L rms mismatch");
    require_near(rs.right.rms_linear, 0.0, 1e-6, "stereo R rms mismatch");
    require_near(rs.combined.rms_linear, std::sqrt(0.5), 1e-6, "stereo combined rms mismatch");
    require_near(rs.combined.rms_dbfs, -3.0103, 1e-3, "stereo combined rms dBFS mismatch");
    require_near(rs.combined.crest_factor_db, 3.0103, 1e-3, "stereo combined crest factor mismatch");
}

void test_fft_sine_centroid_bands_and_mid() {
    constexpr std::uint32_t kSr = 48000U;
    constexpr std::size_t kN = 4096U;
    // Bin-centered sine: k0 = 100 => f0 = 100 * 48000 / 4096 = 1171.875 Hz (band 3: 1k-4k Hz).
    constexpr double kBin100Hz = 100.0 * static_cast<double>(kSr) / static_cast<double>(kN);
    kestrel::AudioBuffer sine(1U, kN);
    for (std::size_t n = 0U; n < kN; ++n) {
        sine.set_sample(
            0U,
            n,
            static_cast<float>(std::sin(2.0 * std::numbers::pi * 100.0 * static_cast<double>(n) / static_cast<double>(kN))));
    }
    const auto rs = kestrel::analyze_audio_buffer(sine, kSr);
    require(rs.valid && rs.fft_frames_analyzed == 1U, "sine analysis invalid");
    require_near(rs.left.peak_linear, 1.0, 1e-3, "unit sine peak mismatch");
    require_near(rs.left.rms_linear, std::sqrt(0.5), 1e-3, "unit sine rms mismatch");
    require_near(rs.left.crest_factor_db, 3.0103, 0.02, "unit sine crest factor mismatch");
    require_near(rs.spectral_centroid_hz, kBin100Hz, 1.0, "bin-centered 1171.875 Hz centroid mismatch");

    // Band 3 (1000-4000 Hz) holds the sine energy; with Hann window, sum of P[k0-1..k0+1] ≈ 1.5 (+1.76 dBFS).
    require_near(rs.bands[3].low_hz, 1000.0, 1e-6, "band 3 low_hz mismatch");
    require_near(rs.bands[3].high_hz, 4000.0, 1e-6, "band 3 high_hz mismatch");
    require_near(rs.bands[3].energy_dbfs, 10.0 * std::log10(1.5), 0.1, "band 3 energy_dbfs mismatch");
    require(rs.bands[3].energy_linear > rs.bands[2].energy_linear * 1000.0F,
            "band 3 must dominate adjacent bands");

    // Low band (k0 = 4 => 46.875 Hz in [20, 80))
    kestrel::AudioBuffer low(1U, kN);
    for (std::size_t n = 0U; n < kN; ++n) {
        low.set_sample(
            0U,
            n,
            static_cast<float>(std::sin(2.0 * std::numbers::pi * 4.0 * static_cast<double>(n) / static_cast<double>(kN))));
    }
    const auto rl = kestrel::analyze_audio_buffer(low, kSr);
    require_near(rl.spectral_centroid_hz, 46.875, 1.0, "low-band centroid mismatch");
    require(rl.bands[0].energy_linear > 1.0F, "band 0 (20-80 Hz) must contain low sine energy");

    // High band (k0 = 1200 => 14062.5 Hz in [12000, 24000))
    kestrel::AudioBuffer high(1U, kN);
    for (std::size_t n = 0U; n < kN; ++n) {
        high.set_sample(
            0U,
            n,
            static_cast<float>(std::sin(2.0 * std::numbers::pi * 1200.0 * static_cast<double>(n) / static_cast<double>(kN))));
    }
    const auto rh = kestrel::analyze_audio_buffer(high, kSr);
    require_near(rh.spectral_centroid_hz, 14062.5, 1.0, "high-band centroid mismatch");
    require(rh.bands[5].energy_linear > 1.0F, "band 5 (12k-24k Hz) must contain high sine energy");

    // Opposite-polarity stereo mid cancellation: L + R == 0 -> centroid 0, bands -144 dBFS.
    kestrel::AudioBuffer anti(2U, kN);
    for (std::size_t n = 0U; n < kN; ++n) {
        const float v = sine.sample(0U, n);
        anti.set_sample(0U, n, v);
        anti.set_sample(1U, n, -v);
    }
    const auto ra = kestrel::analyze_audio_buffer(anti, kSr);
    require_near(ra.left.peak_linear, 1.0, 1e-3, "anti-phase L peak must still be 1.0");
    require(ra.spectral_centroid_hz == 0.0, "anti-phase mid must cancel to centroid 0.0");
    for (const auto& band : ra.bands) {
        require(band.energy_dbfs == -144.0F, "anti-phase mid bands must be -144 dBFS");
    }
}

void test_hop_averaging_short_buffer_and_determinism() {
    constexpr std::uint32_t kSr = 48000U;
    // 4096 + 2 * 2048 = 8192 frames => exactly 3 overlapping FFT frames.
    kestrel::AudioBuffer multi(1U, 8192U);
    for (std::size_t n = 0U; n < 8192U; ++n) {
        multi.set_sample(
            0U,
            n,
            static_cast<float>(std::sin(2.0 * std::numbers::pi * 100.0 * static_cast<double>(n) / 4096.0)));
    }
    const auto r1 = kestrel::analyze_audio_buffer(multi, kSr);
    const auto r2 = kestrel::analyze_audio_buffer(multi, kSr);
    require(r1.fft_frames_analyzed == 3U, "8192 frames must analyze 3 FFT frames (hop=2048)");
    require_near(r1.spectral_centroid_hz, 1171.875, 1.0, "multi-frame centroid mismatch");

    // Bit-exact deterministic repeat analysis.
    require(
        std::bit_cast<std::uint64_t>(r1.spectral_centroid_hz) ==
            std::bit_cast<std::uint64_t>(r2.spectral_centroid_hz),
        "repeat centroid must be bit-exact");
    require(
        std::bit_cast<std::uint32_t>(r1.combined.rms_dbfs) ==
            std::bit_cast<std::uint32_t>(r2.combined.rms_dbfs),
        "repeat rms_dbfs must be bit-exact");
    for (std::size_t b = 0U; b < 6U; ++b) {
        require(
            std::bit_cast<std::uint32_t>(r1.bands[b].energy_linear) ==
                std::bit_cast<std::uint32_t>(r2.bands[b].energy_linear),
            "repeat band energy_linear must be bit-exact");
    }

    // Short buffer (< 4096): zero-padded to 4096, analyzes 1 FFT frame.
    kestrel::AudioBuffer short_buf(1U, 256U);
    for (std::size_t n = 0U; n < 256U; ++n) {
        short_buf.set_sample(0U, n, 0.25F * static_cast<float>(std::sin(2.0 * std::numbers::pi * static_cast<double>(n) / 32.0)));
    }
    const auto r_short = kestrel::analyze_audio_buffer(short_buf, kSr);
    require(r_short.valid, "short buffer must be valid");
    require(r_short.fft_frames_analyzed == 1U, "short buffer must analyze 1 zero-padded FFT frame");
    require(std::isfinite(r_short.spectral_centroid_hz) && r_short.spectral_centroid_hz > 0.0,
            "short buffer centroid must be finite and positive");
}

void test_multiframe_spectral_averaging() {
    // R2: Distinct spectral content across overlapping FFT windows (8192 frames => 3 frames, hop=2048).
    // Frames [0, 4096): unit-amplitude bin-centered sine at k0=100 (1171.875 Hz, band 3).
    // Frames [4096, 8192): silence (0.0F).
    // Frame 0 [0, 4096): full sine -> band 3 energy = 1.50.
    // Frame 1 [2048, 6144): symmetric half-Hann sine -> band 3 energy = 0.75.
    // Frame 2 [4096, 8192): silence -> band 3 energy = 0.00.
    // Average across 3 frames = (1.50 + 0.75 + 0.00) / 3 = 0.75 (-1.2494 dBFS).
    // A buggy unaveraged sum would yield 2.25 (+3.522 dBFS).
    constexpr std::uint32_t kSr = 48000U;
    kestrel::AudioBuffer mixed(1U, 8192U);
    for (std::size_t n = 0U; n < 4096U; ++n) {
        mixed.set_sample(
            0U,
            n,
            static_cast<float>(std::sin(2.0 * std::numbers::pi * 100.0 * static_cast<double>(n) / 4096.0)));
    }
    const auto r1 = kestrel::analyze_audio_buffer(mixed, kSr);
    const auto r2 = kestrel::analyze_audio_buffer(mixed, kSr);

    require(r1.valid && r1.fft_frames_analyzed == 3U, "mixed 8192-frame buffer must analyze 3 FFT frames");
    require_near(r1.bands[3].energy_linear, 0.75, 0.03,
                 "averaged band 3 energy must match (1.50 + 0.75 + 0.00) / 3 == 0.75");
    require_near(r1.bands[3].energy_dbfs, 10.0 * std::log10(0.75), 0.2,
                 "averaged band 3 energy_dbfs must match -1.249 dBFS");
    require(r1.bands[3].energy_linear < 1.0F,
            "result must be an average (< 1.0), not a single-frame value (1.5) or sum (2.25)");
    require_near(r1.spectral_centroid_hz, 1171.875, 2.0,
                 "averaged centroid must stay centered on 1171.875 Hz");

    // Bit-exact repeat determinism.
    require(
        std::bit_cast<std::uint32_t>(r1.bands[3].energy_linear) ==
            std::bit_cast<std::uint32_t>(r2.bands[3].energy_linear),
        "mixed multi-frame band 3 energy_linear must be bit-exact across repeats");
    require(
        std::bit_cast<std::uint64_t>(r1.spectral_centroid_hz) ==
            std::bit_cast<std::uint64_t>(r2.spectral_centroid_hz),
        "mixed multi-frame centroid must be bit-exact across repeats");
}

void test_exact_band_boundaries() {
    // R3: Choose sample_rate = 40960 Hz with N = 4096 so bin_hz = 10.0 Hz EXACTLY.
    // Every band edge (20, 80, 250, 1000, 4000, 12000 Hz) lands on an exact integer bin.
    // For a unit sine at exact boundary bin k_b (frequency f_b):
    //   Half-open [low_hz, high_hz) places P[k_b]=1.0 and P[k_b+1]=0.25 in the UPPER band (sum = 1.25),
    //   and only side-lobe P[k_b-1]=0.25 in the LOWER band (sum = 0.25).
    constexpr std::uint32_t kSr = 40960U;
    constexpr std::size_t kN = 4096U;

    auto make_bin_sine = [&](const std::size_t bin) {
        kestrel::AudioBuffer buf(1U, kN);
        for (std::size_t n = 0U; n < kN; ++n) {
            buf.set_sample(
                0U,
                n,
                static_cast<float>(std::sin(
                    2.0 * std::numbers::pi * static_cast<double>(bin) *
                    static_cast<double>(n) / static_cast<double>(kN))));
        }
        return buf;
    };

    // Lower edge of band 0: k=2 => 20.0 Hz (included in [20, 80)).
    const auto r20 = kestrel::analyze_audio_buffer(make_bin_sine(2U), kSr);
    require_near(r20.bands[0].energy_linear, 1.25, 0.02,
                 "20.0 Hz exact lower edge must be included in band 0 [20, 80)");

    // Internal boundaries: (bin, lower_band_idx, upper_band_idx)
    struct EdgeCase final {
        std::size_t bin;
        std::size_t lower_band;
        std::size_t upper_band;
        const char* label;
    };
    const EdgeCase edges[] = {
        {8U, 0U, 1U, "80 Hz boundary [20,80) vs [80,250)"},
        {25U, 1U, 2U, "250 Hz boundary [80,250) vs [250,1000)"},
        {100U, 2U, 3U, "1000 Hz boundary [250,1000) vs [1000,4000)"},
        {400U, 3U, 4U, "4000 Hz boundary [1000,4000) vs [4000,12000)"},
        {1200U, 4U, 5U, "12000 Hz boundary [4000,12000) vs [12000,24000)"},
    };
    for (const EdgeCase& edge : edges) {
        const auto r = kestrel::analyze_audio_buffer(make_bin_sine(edge.bin), kSr);
        require_near(r.bands[edge.lower_band].energy_linear, 0.25, 0.02, edge.label);
        require_near(r.bands[edge.upper_band].energy_linear, 1.25, 0.02, edge.label);
    }
}

void test_empty_buffer_contract() {
    // R1: Existing AudioBuffer::resize/constructor behavior remains unchanged.
    bool threw_invalid = false;
    try {
        const kestrel::AudioBuffer zero_stereo(2U, 0U);
        (void)zero_stereo;
    } catch (const std::invalid_argument&) {
        threw_invalid = true;
    }
    require(threw_invalid, "AudioBuffer(2, 0) contract remains std::invalid_argument");

    // Default-constructed AudioBuffer{} (0x0) remains rejected with valid == false.
    const kestrel::AudioBuffer empty{};
    const auto r_default = kestrel::analyze_audio_buffer(empty, 48000U);
    require(!r_default.valid, "default 0x0 AudioBuffer must report valid == false");
    require(r_default.fft_frames_analyzed == 0U && r_default.spectral_centroid_hz == 0.0,
            "default empty AudioBuffer must have 0 frames analyzed and 0.0 centroid");
    for (const auto& band : r_default.bands) {
        require(band.energy_linear == 0.0F && band.energy_dbfs == -144.0F,
                "default empty AudioBuffer bands must remain default 0 / -144 dBFS");
    }

    // Valid zero-frame mono and stereo buffers via AudioBuffer::make_empty().
    const std::size_t channel_counts[] = {1U, 2U};
    for (const std::size_t ch : channel_counts) {
        const kestrel::AudioBuffer valid_empty = kestrel::AudioBuffer::make_empty(ch);
        require(valid_empty.channel_count() == ch && valid_empty.frame_count() == 0U,
                "make_empty must preserve channel count with 0 frames");

        const auto r = kestrel::analyze_audio_buffer(valid_empty, 48000U);
        require(r.valid, "valid empty mono/stereo buffer must produce valid report");
        require(r.sample_rate == 48000U, "valid empty sample_rate mismatch");
        require(r.channel_count == static_cast<std::uint16_t>(ch), "valid empty channel_count mismatch");
        require(r.frame_count == 0U && r.duration_seconds == 0.0, "valid empty frame/duration must be 0");
        require(r.fft_frames_analyzed == 0U, "valid empty must analyze 0 FFT frames");
        require(r.spectral_centroid_hz == 0.0, "valid empty centroid must be 0.0");
        require(r.left.peak_linear == 0.0F && r.left.peak_dbfs == -144.0F &&
                    r.left.rms_linear == 0.0F && r.left.rms_dbfs == -144.0F &&
                    r.left.crest_factor_db == 0.0F && r.left.clipped_sample_count == 0U,
                "valid empty left metrics must match defaults");
        require(r.right.peak_linear == 0.0F && r.right.peak_dbfs == -144.0F &&
                    r.right.rms_linear == 0.0F && r.right.rms_dbfs == -144.0F &&
                    r.right.crest_factor_db == 0.0F && r.right.clipped_sample_count == 0U,
                "valid empty right metrics must match defaults");
        require(r.combined.peak_linear == 0.0F && r.combined.peak_dbfs == -144.0F &&
                    r.combined.rms_linear == 0.0F && r.combined.rms_dbfs == -144.0F &&
                    r.combined.crest_factor_db == 0.0F && r.combined.clipped_sample_count == 0U,
                "valid empty combined metrics must match defaults");
        for (const auto& band : r.bands) {
            require(band.energy_linear == 0.0F && band.energy_dbfs == -144.0F,
                    "valid empty bands must be 0 / -144 dBFS");
        }
    }
}

} // namespace

int main() {
    try {
        test_invalid_inputs();
        test_silence_and_dbfs_floor();
        test_clipping_boundary_and_mono_stereo_combined();
        test_fft_sine_centroid_bands_and_mid();
        test_hop_averaging_short_buffer_and_determinism();
        test_multiframe_spectral_averaging();
        test_exact_band_boundaries();
        test_empty_buffer_contract();
        std::cout << "kestrel_audio_analysis_tests: all tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_audio_analysis_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}
