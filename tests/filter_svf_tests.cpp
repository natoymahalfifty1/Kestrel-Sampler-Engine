#include "kestrel/filter_svf.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/offline_renderer.hpp"
#include "kestrel/sample_cursor.hpp"

#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/resampler_table.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/voice_engine.hpp"
#include "kestrel/zone_selector.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <new>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace {

std::atomic<bool> g_track_allocations{false};
std::atomic<std::size_t> g_allocation_count{0U};

struct ScopedNoAllocations final {
    ScopedNoAllocations() noexcept {
        g_allocation_count.store(0U, std::memory_order_relaxed);
        g_track_allocations.store(true, std::memory_order_relaxed);
    }
    ~ScopedNoAllocations() noexcept {
        g_track_allocations.store(false, std::memory_order_relaxed);
    }
};

} // namespace

#if defined(__GNUC__) || defined(__clang__)
#define KESTREL_NOINLINE __attribute__((noinline))
#else
#define KESTREL_NOINLINE
#endif

KESTREL_NOINLINE void* operator new(const std::size_t size) {
    if (g_track_allocations.load(std::memory_order_relaxed)) {
        g_allocation_count.fetch_add(1U, std::memory_order_relaxed);
    }
    void* ptr = std::malloc(size == 0U ? 1U : size);
    if (ptr == nullptr) {
        throw std::bad_alloc();
    }
    return ptr;
}

KESTREL_NOINLINE void* operator new[](const std::size_t size) {
    return ::operator new(size);
}

KESTREL_NOINLINE void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

KESTREL_NOINLINE void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

KESTREL_NOINLINE void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

KESTREL_NOINLINE void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

namespace {

constexpr double kFs = kestrel::kFilterSampleRateHz; // 48000.0
constexpr double kButterworthQ = 0.7071067811865475244;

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
            ", expected=" + std::to_string(expected) +
            ", tol=" + std::to_string(tol) + ")");
    }
}

struct TempDir final {
    std::filesystem::path path;

    explicit TempDir(const char* name) {
        path = std::filesystem::temp_directory_path() / name;
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void append_u16_le(std::vector<std::uint8_t>& out, const std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void append_u32_le(std::vector<std::uint8_t>& out, const std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

void append_f32_le(std::vector<std::uint8_t>& out, const float v) {
    append_u32_le(out, std::bit_cast<std::uint32_t>(v));
}

void write_float32_wav(
    const std::filesystem::path& file_path,
    const std::uint32_t sample_rate,
    const std::uint16_t channels,
    const std::vector<float>& interleaved_samples) {
    const std::uint32_t frame_count =
        static_cast<std::uint32_t>(interleaved_samples.size() / channels);
    const std::uint32_t data_bytes =
        static_cast<std::uint32_t>(interleaved_samples.size() * 4U);
    const std::uint32_t block_align = static_cast<std::uint32_t>(channels) * 4U;
    const std::uint32_t byte_rate = sample_rate * block_align;
    const std::uint32_t riff_size = 48U + data_bytes;

    std::vector<std::uint8_t> bytes;
    bytes.reserve(56U + data_bytes);
    bytes.insert(bytes.end(), {'R', 'I', 'F', 'F'});
    append_u32_le(bytes, riff_size);
    bytes.insert(bytes.end(), {'W', 'A', 'V', 'E'});
    bytes.insert(bytes.end(), {'f', 'm', 't', ' '});
    append_u32_le(bytes, 16U);
    append_u16_le(bytes, 0x0003U);
    append_u16_le(bytes, channels);
    append_u32_le(bytes, sample_rate);
    append_u32_le(bytes, byte_rate);
    append_u16_le(bytes, static_cast<std::uint16_t>(block_align));
    append_u16_le(bytes, 32U);
    bytes.insert(bytes.end(), {'f', 'a', 'c', 't'});
    append_u32_le(bytes, 4U);
    append_u32_le(bytes, frame_count);
    bytes.insert(bytes.end(), {'d', 'a', 't', 'a'});
    append_u32_le(bytes, data_bytes);
    for (const float s : interleaved_samples) {
        append_f32_le(bytes, s);
    }

    std::ofstream ofs(file_path, std::ios::binary | std::ios::trunc);
    require(ofs.good(), "failed to open temp WAV file");
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(ofs.good(), "failed to write temp WAV file");
}

double exact_tpt_magnitude(
    const kestrel::FilterMode mode,
    const double freq_hz,
    const double fc_hz,
    const double q) {
    const double g = std::tan(std::numbers::pi * fc_hz / kFs);
    const double u = std::tan(std::numbers::pi * freq_hz / kFs) / g;
    const double k = 1.0 / q;
    const double denom = std::sqrt((1.0 - u * u) * (1.0 - u * u) + (k * u) * (k * u));
    switch (mode) {
    case kestrel::FilterMode::LowPass:
        return 1.0 / denom;
    case kestrel::FilterMode::HighPass:
        return (u * u) / denom;
    case kestrel::FilterMode::BandPass:
        return (k * u) / denom;
    }
    return 0.0;
}

double measure_steady_state_magnitude(
    const kestrel::FilterMode mode,
    const double freq_hz,
    const double fc_hz,
    const double q,
    const std::size_t warmup_frames = 8192U,
    const std::size_t measure_frames = 8192U) {
    kestrel::SvfChannelState state{};
    const double omega = 2.0 * std::numbers::pi * freq_hz / kFs;
    double re = 0.0;
    double im = 0.0;

    for (std::size_t n = 0U; n < warmup_frames + measure_frames; ++n) {
        const float x = static_cast<float>(std::sin(omega * static_cast<double>(n)));
        float y = 0.0F;
        const kestrel::FilterErrorCode err =
            kestrel::process_svf_sample(x, state, mode, fc_hz, q, y);
        require(err == kestrel::FilterErrorCode::None, "process_svf_sample failed");
        if (n >= warmup_frames) {
            const double angle = omega * static_cast<double>(n);
            re += static_cast<double>(y) * std::sin(angle);
            im += static_cast<double>(y) * std::cos(angle);
        }
    }
    const double scale = 2.0 / static_cast<double>(measure_frames);
    return std::hypot(re * scale, im * scale);
}

double to_db(const double linear) {
    return 20.0 * std::log10(std::max(linear, 1e-12));
}

double compute_window_rms(const std::vector<float>& buf, const std::size_t start, const std::size_t count) {
    double sum_sq = 0.0;
    for (std::size_t i = start; i < start + count; ++i) {
        const double v = static_cast<double>(buf[i]);
        sum_sq += v * v;
    }
    return std::sqrt(sum_sq / static_cast<double>(count));
}

struct TestRig final {
    TempDir dir;
    kestrel::InstrumentManifest manifest;
    std::optional<kestrel::SampleBank> bank;
    std::optional<kestrel::BoundedZoneSelector> selector;
    std::optional<kestrel::VoiceEngine> engine;

    explicit TestRig(const char* name) : dir(name) {}
};

TestRig make_rig(
    const char* temp_name,
    const std::size_t channels,
    const std::vector<float>& ch0,
    const std::vector<float>& ch1 = {},
    const std::uint8_t root_key = 60U,
    const bool loop_enabled = true,
    const std::size_t max_voices = 8U,
    const float attack_ms = 0.0F,
    const float decay_ms = 0.0F,
    const float sustain = 1.0F,
    const float release_ms = 0.0F,
    const float zone_pan = 0.0F,
    const float zone_gain_db = 0.0F) {
    TestRig rig(temp_name);
    rig.manifest.schema_version = 1U;
    rig.manifest.instrument.id = "svf_test";

    kestrel::GroupDefinition g;
    g.id = "grp";
    g.name = "Main";
    g.articulation = kestrel::ArticulationType::Normal;
    g.gain_db = 0.0F;
    g.pan = 0.0F;
    rig.manifest.groups.push_back(g);

    kestrel::ZoneDefinition z;
    z.id = "z0";
    z.group_id = "grp";
    z.sample_path = "synth.wav";
    z.key_low = 0U;
    z.key_high = 127U;
    z.root_key = root_key;
    z.velocity_low = 1U;
    z.velocity_high = 127U;
    z.gain_db = zone_gain_db;
    z.pan = zone_pan;
    z.sample_start = 0U;
    z.sample_end = static_cast<std::uint64_t>(ch0.size());
    z.loop.enabled = loop_enabled;
    z.loop.start_frame = 0U;
    z.loop.end_frame = static_cast<std::uint64_t>(ch0.size());
    rig.manifest.zones.push_back(z);

    std::vector<float> interleaved(ch0.size() * channels, 0.0F);
    for (std::size_t i = 0U; i < ch0.size(); ++i) {
        if (channels == 1U) {
            interleaved[i] = ch0[i];
        } else {
            interleaved[i * 2U] = ch0[i];
            interleaved[i * 2U + 1U] = ch1[i];
        }
    }
    write_float32_wav(rig.dir.path / "synth.wav", 48000U, static_cast<std::uint16_t>(channels), interleaved);

    static kestrel::GlobalAudioMemoryBudget budget;
    auto bank_res = kestrel::load_sample_bank(rig.manifest, rig.dir.path, budget);
    require(bank_res.ok(), "load_sample_bank failed");
    rig.bank = std::move(bank_res.bank);

    auto sel_res = kestrel::ZoneSelector::create_bounded(rig.manifest, kestrel::ZoneSelectorLimits{});
    require(sel_res.ok(), "ZoneSelector::create_bounded failed");
    rig.selector = std::move(sel_res.selector);

    kestrel::VoiceEngineConfig eng_cfg{};
    eng_cfg.sample_rate = 48000.0;
    eng_cfg.max_voices = max_voices;
    eng_cfg.default_envelope = kestrel::EnvelopeParameters{attack_ms, decay_ms, sustain, release_ms};
    auto eng_res = kestrel::VoiceEngine::create(eng_cfg);
    require(eng_res.ok(), "VoiceEngine::create failed");
    rig.engine = std::move(eng_res.engine);
    return rig;
}

std::vector<float> make_sine(const std::size_t frames, const double freq_hz, const double amp = 1.0) {
    std::vector<float> out(frames, 0.0F);
    const double omega = 2.0 * std::numbers::pi * freq_hz / kFs;
    for (std::size_t i = 0U; i < frames; ++i) {
        out[i] = static_cast<float>(amp * std::sin(omega * static_cast<double>(i)));
    }
    return out;
}

// SVF-01: LowPass frequency response vs exact digital TPT-SVF |H_LP(f)|
void test_svf01_lowpass_response() {
    constexpr std::array<double, 6> kFreqs{100.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0};
    for (const double f : kFreqs) {
        const double actual_db = to_db(measure_steady_state_magnitude(
            kestrel::FilterMode::LowPass, f, 1000.0, kButterworthQ));
        const double expected_db = to_db(exact_tpt_magnitude(
            kestrel::FilterMode::LowPass, f, 1000.0, kButterworthQ));
        require_near(actual_db, expected_db, 0.25, "SVF-01 LP magnitude mismatch");
    }
    const double fc_db = to_db(measure_steady_state_magnitude(
        kestrel::FilterMode::LowPass, 1000.0, 1000.0, kButterworthQ));
    require_near(fc_db, -3.0103, 0.1, "SVF-01 LP -3.01 dB at fc");
}

// SVF-02: HighPass frequency response vs exact digital TPT-SVF |H_HP(f)|
void test_svf02_highpass_response() {
    constexpr std::array<double, 7> kFreqs{100.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 16000.0};
    for (const double f : kFreqs) {
        const double actual_db = to_db(measure_steady_state_magnitude(
            kestrel::FilterMode::HighPass, f, 1000.0, kButterworthQ));
        const double expected_db = to_db(exact_tpt_magnitude(
            kestrel::FilterMode::HighPass, f, 1000.0, kButterworthQ));
        require_near(actual_db, expected_db, 0.25, "SVF-02 HP magnitude mismatch");
    }
}

// SVF-03: Peak-normalized BandPass response (k * v1, fc=1kHz, Q=2.0) and exact digital -3.01 dB crossings
void test_svf03_bandpass_response() {
    constexpr double fc = 1000.0;
    constexpr double q = 2.0;
    const double k = 1.0 / q;
    const double g = std::tan(std::numbers::pi * fc / kFs);
    const double u_minus = std::sqrt(1.0 + k * k / 4.0) - k / 2.0;
    const double u_plus = std::sqrt(1.0 + k * k / 4.0) + k / 2.0;
    const double f_minus = (kFs / std::numbers::pi) * std::atan(g * u_minus);
    const double f_plus = (kFs / std::numbers::pi) * std::atan(g * u_plus);

    require_near(f_minus, 781.21, 0.05, "SVF-03 exact f-");
    require_near(f_plus, 1279.61, 0.05, "SVF-03 exact f+");

    const double peak_db = to_db(measure_steady_state_magnitude(
        kestrel::FilterMode::BandPass, fc, fc, q));
    require_near(peak_db, 0.0, 0.1, "SVF-03 BP peak gain at fc");

    const double fm_db = to_db(measure_steady_state_magnitude(
        kestrel::FilterMode::BandPass, f_minus, fc, q));
    const double fp_db = to_db(measure_steady_state_magnitude(
        kestrel::FilterMode::BandPass, f_plus, fc, q));
    require_near(fm_db, -3.0103, 0.15, "SVF-03 BP -3.01 dB at f-");
    require_near(fp_db, -3.0103, 0.15, "SVF-03 BP -3.01 dB at f+");

    auto find_crossing = [&](double lo, double hi, const bool rising) {
        for (int it = 0; it < 20; ++it) {
            const double mid = 0.5 * (lo + hi);
            const double mag_db = to_db(measure_steady_state_magnitude(
                kestrel::FilterMode::BandPass, mid, fc, q, 4096U, 4096U));
            if ((mag_db < -3.0103) == rising) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        return 0.5 * (lo + hi);
    };
    const double measured_f_minus = find_crossing(700.0, 850.0, true);
    const double measured_f_plus = find_crossing(1200.0, 1400.0, false);
    require_near(measured_f_minus, f_minus, 2.0, "SVF-03 measured f- within ±2.0 Hz");
    require_near(measured_f_plus, f_plus, 2.0, "SVF-03 measured f+ within ±2.0 Hz");
}

// SVF-04: Impulse & steady-state sine (no DC offset or drift)
void test_svf04_impulse_and_steady_state() {
    kestrel::SvfChannelState state{};
    double peak = 0.0;
    double last_abs = 0.0;
    for (std::size_t n = 0U; n < 4096U; ++n) {
        const float x = (n == 0U) ? 1.0F : 0.0F;
        float y = 0.0F;
        require(kestrel::process_svf_sample(x, state, kestrel::FilterMode::LowPass, 1000.0, kButterworthQ, y)
                == kestrel::FilterErrorCode::None, "SVF-04 impulse failed");
        require(std::isfinite(y), "SVF-04 non-finite impulse");
        peak = std::max(peak, std::fabs(static_cast<double>(y)));
        last_abs = std::fabs(static_cast<double>(y));
    }
    require(peak > 0.0 && last_abs < 1e-4 * peak, "SVF-04 impulse did not decay");

    kestrel::SvfChannelState sine_state{};
    const double omega = 2.0 * std::numbers::pi * 1000.0 / kFs;
    double sum = 0.0;
    constexpr std::size_t kWarmup = 4800U;
    constexpr std::size_t kMeasure = 4800U;
    for (std::size_t n = 0U; n < kWarmup + kMeasure; ++n) {
        const float x = static_cast<float>(std::sin(omega * static_cast<double>(n)));
        float y = 0.0F;
        require(kestrel::process_svf_sample(x, sine_state, kestrel::FilterMode::LowPass, 1000.0, kButterworthQ, y)
                == kestrel::FilterErrorCode::None, "SVF-04 sine failed");
        if (n >= kWarmup) {
            sum += static_cast<double>(y);
        }
    }
    require(std::fabs(sum / static_cast<double>(kMeasure)) < 1e-5, "SVF-04 unexpected DC offset");
}

// SVF-05: Cutoff boundaries (20 Hz and 21,600 Hz)
void test_svf05_cutoff_boundaries() {
    const double lp_20 = measure_steady_state_magnitude(
        kestrel::FilterMode::LowPass, 20.0, 20.0, kButterworthQ, 9600U, 9600U);
    const double lp_10k = measure_steady_state_magnitude(
        kestrel::FilterMode::LowPass, 10000.0, 20.0, kButterworthQ, 4096U, 4096U);
    require(lp_10k < 1e-3 * lp_20, "SVF-05 LP at 20 Hz should strongly attenuate 10 kHz");

    const double hp_21k6 = measure_steady_state_magnitude(
        kestrel::FilterMode::HighPass, 21600.0, 21600.0, kButterworthQ, 4096U, 4096U);
    const double hp_20 = measure_steady_state_magnitude(
        kestrel::FilterMode::HighPass, 20.0, 21600.0, kButterworthQ, 9600U, 9600U);
    require(hp_20 < 1e-3 * hp_21k6, "SVF-05 HP at 21.6 kHz should strongly attenuate 20 Hz");
}

// SVF-06: Q range (0.5, 0.7071, 2.0, 10.0)
void test_svf06_q_range() {
    constexpr std::array<double, 4> kQs{0.5, kButterworthQ, 2.0, 10.0};
    for (const double q : kQs) {
        const double lp_db = to_db(measure_steady_state_magnitude(
            kestrel::FilterMode::LowPass, 1000.0, 1000.0, q, 12000U, 8192U));
        const double hp_db = to_db(measure_steady_state_magnitude(
            kestrel::FilterMode::HighPass, 1000.0, 1000.0, q, 12000U, 8192U));
        const double bp_db = to_db(measure_steady_state_magnitude(
            kestrel::FilterMode::BandPass, 1000.0, 1000.0, q, 12000U, 8192U));
        require_near(lp_db, to_db(q), 0.25, "SVF-06 LP |H(fc)| != Q");
        require_near(hp_db, to_db(q), 0.25, "SVF-06 HP |H(fc)| != Q");
        require_near(bp_db, 0.0, 0.1, "SVF-06 BP peak gain != 0 dB");
    }
}

// SVF-07: Q=10.0 resonance stability with exact theoretical resonant peak sine frequencies & moving-window RMS decay (NB-3)
void test_svf07_resonance_stability() {
    constexpr std::size_t kFrames = 48000U;
    constexpr double kQ = 10.0;
    struct Case {
        kestrel::FilterMode mode;
        double fc_hz;
        double sine_peak_hz;
        double max_sine_peak;
        std::size_t rms_window;
    };
    constexpr std::array<Case, 6> kCases{{
        {kestrel::FilterMode::LowPass, 20.0, 19.950, 10.5, 2400U},
        {kestrel::FilterMode::HighPass, 20.0, 20.050, 10.5, 2400U},
        {kestrel::FilterMode::BandPass, 20.0, 20.000, 1.05, 2400U},
        {kestrel::FilterMode::LowPass, 21600.0, 21594.076, 10.5, 1024U},
        {kestrel::FilterMode::HighPass, 21600.0, 21605.910, 10.5, 1024U},
        {kestrel::FilterMode::BandPass, 21600.0, 21600.000, 1.05, 1024U},
    }};

    for (const Case& c : kCases) {
        kestrel::SvfChannelState sine_state{};
        const double omega = 2.0 * std::numbers::pi * c.sine_peak_hz / kFs;
        double sample_peak = 0.0;
        for (std::size_t n = 0U; n < kFrames; ++n) {
            const float x = static_cast<float>(std::sin(omega * static_cast<double>(n)));
            float y = 0.0F;
            require(kestrel::process_svf_sample(x, sine_state, c.mode, c.fc_hz, kQ, y)
                    == kestrel::FilterErrorCode::None, "SVF-07 sine failed");
            require(std::isfinite(y), "SVF-07 non-finite sine output");
            sample_peak = std::max(sample_peak, std::fabs(static_cast<double>(y)));
        }
        require(sample_peak <= c.max_sine_peak, "SVF-07 sine sample peak exceeded bound");

        kestrel::SvfChannelState imp_state{};
        std::vector<float> imp_out(kFrames, 0.0F);
        double imp_sample_peak = 0.0;
        for (std::size_t n = 0U; n < kFrames; ++n) {
            const float x = (n == 0U) ? 1.0F : 0.0F;
            float y = 0.0F;
            require(kestrel::process_svf_sample(x, imp_state, c.mode, c.fc_hz, kQ, y)
                    == kestrel::FilterErrorCode::None, "SVF-07 impulse failed");
            require(std::isfinite(y), "SVF-07 non-finite impulse output");
            imp_out[n] = y;
            imp_sample_peak = std::max(imp_sample_peak, std::fabs(static_cast<double>(y)));
        }
        require(imp_sample_peak > 0.0, "SVF-07 impulse sample peak is zero");

        if (c.fc_hz == 21600.0) {
            const double last_rms = compute_window_rms(imp_out, kFrames - c.rms_window, c.rms_window);
            require(last_rms < 0.01 * imp_sample_peak,
                    "SVF-07 21.6 kHz impulse final 1024-sample window RMS did not decay below 0.01 * sample peak");
        } else {
            double prev_rms = std::numeric_limits<double>::infinity();
            for (std::size_t start = 36000U; start + c.rms_window <= kFrames; start += c.rms_window) {
                const double rms = compute_window_rms(imp_out, start, c.rms_window);
                require(rms < prev_rms, "SVF-07 20 Hz cycle-aligned 2400-sample RMS window did not strictly decrease");
                prev_rms = rms;
            }
        }
    }
}

// SVF-07b: Deterministic cutoff-modulation stress test (NB-2)
void test_svf07b_modulation_stress() {
    kestrel::VoiceFilterConfig cfg{};
    cfg.enabled = true;
    cfg.mode = kestrel::FilterMode::LowPass;
    cfg.cutoff_hz = 1000.0F;
    cfg.resonance_q = 10.0F;
    cfg.velocity_to_cutoff_oct = 8.0F;
    cfg.envelope_to_cutoff_oct = -8.0F;
    cfg.key_track = 2.0F;
    require(kestrel::validate_filter_config(cfg) == kestrel::FilterErrorCode::None, "SVF-07b config invalid");

    kestrel::SvfChannelState state{};
    bool hit_min_clamp = false;
    bool hit_max_clamp = false;
    constexpr std::size_t kFrames = 48000U;
    constexpr std::uint8_t kRootKey = 60U;
    const double omega = 2.0 * std::numbers::pi * 440.0 / kFs;

    for (std::size_t n = 0U; n < kFrames; ++n) {
        const bool high = ((n / 256U) % 2U) == 0U;
        const std::uint8_t vel = high ? 127U : 1U;
        const float env = high ? 0.0F : 1.0F;
        const std::uint8_t key = high ? 96U : 24U;
        const double fc = kestrel::compute_target_cutoff_hz(cfg, vel, env, key, kRootKey);
        if (fc == static_cast<double>(kestrel::kMinFilterCutoffHz)) {
            hit_min_clamp = true;
        }
        if (fc == static_cast<double>(kestrel::kMaxFilterCutoffHz)) {
            hit_max_clamp = true;
        }

        const float x = static_cast<float>(std::sin(omega * static_cast<double>(n)));
        float y = 0.0F;
        require(kestrel::process_svf_sample(x, state, cfg.mode, fc, 10.0, y)
                == kestrel::FilterErrorCode::None, "SVF-07b process failed");
        require(std::isfinite(y) && std::fabs(static_cast<double>(y)) < 100.0, "SVF-07b output blew up");
    }
    require(hit_min_clamp && hit_max_clamp, "SVF-07b must hit both 20 Hz and 21,600 Hz clamps");
}

// SVF-08: Velocity-to-cutoff modulation
void test_svf08_velocity_modulation() {
    kestrel::VoiceFilterConfig cfg{};
    cfg.cutoff_hz = 1000.0F;
    cfg.velocity_to_cutoff_oct = 4.0F;
    for (const std::uint8_t vel : {std::uint8_t{1U}, std::uint8_t{64U}, std::uint8_t{127U}}) {
        const double expected = 1000.0 * std::exp2(4.0 * static_cast<double>(vel) / 127.0);
        const double actual = kestrel::compute_target_cutoff_hz(cfg, vel, 0.0F, 60U, 60U);
        require_near(actual, expected, 1e-3, "SVF-08 velocity cutoff mismatch");
    }
    cfg.velocity_to_cutoff_oct = -4.0F;
    const double expected_neg = 1000.0 * std::exp2(-4.0 * 127.0 / 127.0);
    require_near(kestrel::compute_target_cutoff_hz(cfg, 127U, 0.0F, 60U, 60U),
                 expected_neg, 1e-3, "SVF-08 negative velocity cutoff mismatch");
}

// SVF-09: Envelope-to-cutoff modulation & exact zero output when env == 0.0F
void test_svf09_envelope_modulation_and_zero_tail() {
    kestrel::VoiceFilterConfig cfg{};
    cfg.enabled = true;
    cfg.mode = kestrel::FilterMode::LowPass;
    cfg.cutoff_hz = 500.0F;
    cfg.resonance_q = 8.0F;
    cfg.envelope_to_cutoff_oct = 4.0F;

    require_near(kestrel::compute_target_cutoff_hz(cfg, 0U, 0.0F, 60U, 60U), 500.0, 1e-3, "SVF-09 env=0");
    require_near(kestrel::compute_target_cutoff_hz(cfg, 0U, 0.5F, 60U, 60U), 2000.0, 1e-3, "SVF-09 env=0.5");
    require_near(kestrel::compute_target_cutoff_hz(cfg, 0U, 1.0F, 60U, 60U), 8000.0, 1e-3, "SVF-09 env=1.0");

    const std::vector<float> sine = make_sine(4800U, 500.0, 0.8);
    TestRig rig = make_rig("kestrel_svf09", 1U, sine, {}, 60U, true, 4U, 0.0F, 0.0F, 1.0F, 2.0F);
    require(rig.engine->note_on(*rig.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
            "SVF-09 note_on failed");
    std::vector<kestrel::SampleCursor> cursors(4U);
    std::vector<kestrel::VoiceFilterState> fstates(4U);
    std::vector<float> env(64U, 0.0F);
    std::vector<float> out_l(64U, 0.0F);
    std::vector<float> out_r(64U, 0.0F);

    for (int b = 0; b < 4; ++b) {
        require(kestrel::render_active_voices_block(
                    *rig.engine, *rig.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
                == kestrel::PlaybackErrorCode::None, "SVF-09 charge block failed");
    }
    require(std::fabs(fstates[0].ch[0].ic1eq) > 1e-4 || std::fabs(fstates[0].ch[0].ic2eq) > 1e-4,
            "SVF-09 filter state should hold energy before release");

    const auto off_res = rig.engine->note_off(0U, 60U);
    require(off_res.status == kestrel::VoiceEventStatus::Ok, "SVF-09 note_off failed");
    for (int b = 0; b < 3; ++b) {
        require(kestrel::render_active_voices_block(
                    *rig.engine, *rig.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
                == kestrel::PlaybackErrorCode::None, "SVF-09 release block failed");
    }
    for (std::size_t f = 0U; f < 64U; ++f) {
        if (env[f] == 0.0F) {
            require(out_l[f] == 0.0F && out_r[f] == 0.0F, "SVF-09 non-zero output when env==0");
        }
    }
}

// SVF-10: Key tracking relative to zone.root_key
void test_svf10_key_tracking() {
    kestrel::VoiceFilterConfig cfg{};
    cfg.cutoff_hz = 1000.0F;
    cfg.key_track = 0.0F;
    require_near(kestrel::compute_target_cutoff_hz(cfg, 0U, 0.0F, 72U, 60U), 1000.0, 1e-3, "SVF-10 kt=0");
    cfg.key_track = 1.0F;
    require_near(kestrel::compute_target_cutoff_hz(cfg, 0U, 0.0F, 72U, 60U), 2000.0, 1e-3, "SVF-10 kt=1 +12st");
    require_near(kestrel::compute_target_cutoff_hz(cfg, 0U, 0.0F, 48U, 60U), 500.0, 1e-3, "SVF-10 kt=1 -12st");
    cfg.key_track = 0.5F;
    require_near(kestrel::compute_target_cutoff_hz(cfg, 0U, 0.0F, 72U, 60U), 1000.0 * std::numbers::sqrt2, 1e-3, "SVF-10 kt=0.5");
}

// SVF-11: Mono pre-pan & stereo L/R independence
void test_svf11_channel_independence() {
    std::vector<float> l_imp(256U, 0.0F);
    std::vector<float> r_zero(256U, 0.0F);
    l_imp[0] = 1.0F;
    TestRig stereo_rig = make_rig("kestrel_svf11", 2U, l_imp, r_zero, 60U, false, 4U);
    require(stereo_rig.engine->note_on(*stereo_rig.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
            "SVF-11 stereo note_on failed");

    kestrel::VoiceFilterConfig cfg{};
    cfg.enabled = true;
    cfg.mode = kestrel::FilterMode::LowPass;
    cfg.cutoff_hz = 1000.0F;
    cfg.resonance_q = 2.0F;

    std::vector<kestrel::SampleCursor> cursors(4U);
    std::vector<kestrel::VoiceFilterState> fstates(4U);
    std::vector<float> env(128U, 0.0F);
    std::vector<float> out_l(128U, 0.0F);
    std::vector<float> out_r(128U, 0.0F);
    require(kestrel::render_active_voices_block(
                *stereo_rig.engine, *stereo_rig.bank, cursors, env, out_l, out_r,
                kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
            == kestrel::PlaybackErrorCode::None, "SVF-11 stereo render failed");

    bool saw_nonzero_l = false;
    for (std::size_t f = 0U; f < 128U; ++f) {
        if (std::fabs(out_l[f]) > 1e-6F) {
            saw_nonzero_l = true;
        }
        require(out_r[f] == 0.0F, "SVF-11 stereo L bled into silent R");
    }
    require(saw_nonzero_l, "SVF-11 stereo L was unexpectedly silent");
    require(fstates[0].ch[1].ic1eq == 0.0 && fstates[0].ch[1].ic2eq == 0.0,
            "SVF-11 stereo R integrator state modified by silent channel");

    // Mono pre-pan assertion: compare rendered output against independently filtered mono * pan gains
    const std::vector<float> mono_src = make_sine(128U, 440.0, 0.7);
    constexpr float kPan = 0.35F;
    TestRig mono_rig = make_rig("kestrel_svf11_mono", 1U, mono_src, {}, 60U, false, 4U, 0.0F, 0.0F, 1.0F, 0.0F, kPan);
    require(mono_rig.engine->note_on(*mono_rig.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
            "SVF-11 mono note_on failed");
    std::vector<kestrel::SampleCursor> m_cursors(4U);
    std::vector<kestrel::VoiceFilterState> m_fstates(4U);
    std::vector<float> m_env(128U, 0.0F);
    std::vector<float> m_l(128U, 0.0F);
    std::vector<float> m_r(128U, 0.0F);
    require(kestrel::render_active_voices_block(
                *mono_rig.engine, *mono_rig.bank, m_cursors, m_env, m_l, m_r,
                kestrel::InterpolationMode::Linear, nullptr, {}, m_fstates, cfg)
            == kestrel::PlaybackErrorCode::None, "SVF-11 mono render failed");

    const double angle = (static_cast<double>(kPan) + 1.0) * (std::numbers::pi / 4.0);
    const float gain_l = static_cast<float>(std::cos(angle));
    const float gain_r = static_cast<float>(std::sin(angle));
    kestrel::SvfChannelState ref_state{};
    for (std::size_t f = 0U; f < 128U; ++f) {
        float y = 0.0F;
        require(kestrel::process_svf_sample(
                    mono_src[f], ref_state, cfg.mode,
                    static_cast<double>(cfg.cutoff_hz),
                    static_cast<double>(cfg.resonance_q), y)
                == kestrel::FilterErrorCode::None, "SVF-11 mono ref failed");
        const float expected_l = (y * m_env[f]) * gain_l;
        const float expected_r = (y * m_env[f]) * gain_r;
        require_near(m_l[f], expected_l, 1e-6, "SVF-11 mono pre-pan L mismatch");
        require_near(m_r[f], expected_r, 1e-6, "SVF-11 mono pre-pan R mismatch");
    }
}

// SVF-12: VoiceId replacement & hard-cut steal resets integrators immediately
void test_svf12_steal_resets_state() {
    const std::vector<float> zero(256U, 0.0F);
    TestRig rig = make_rig("kestrel_svf12", 1U, zero, {}, 60U, true, 1U);
    require(rig.engine->note_on(*rig.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
            "SVF-12 note1 failed");

    kestrel::VoiceFilterConfig cfg{};
    cfg.enabled = true;
    cfg.mode = kestrel::FilterMode::LowPass;
    cfg.cutoff_hz = 1000.0F;
    cfg.resonance_q = 10.0F;

    std::vector<kestrel::SampleCursor> cursors(1U);
    std::vector<kestrel::VoiceFilterState> fstates(1U);
    fstates[0].voice_id = rig.engine->slot_voice_id(0U);
    fstates[0].ch[0].ic1eq = 5.0;
    fstates[0].ch[0].ic2eq = -5.0;

    const auto steal_res = rig.engine->note_on(*rig.selector, 0U, 62U, 100U);
    require(steal_res.status == kestrel::VoiceEventStatus::Ok && steal_res.stolen.has_value(),
            "SVF-12 steal failed");

    std::vector<float> env(64U, 0.0F);
    std::vector<float> out_l(64U, 0.0F);
    std::vector<float> out_r(64U, 0.0F);
    require(kestrel::render_active_voices_block(
                *rig.engine, *rig.bank, cursors, env, out_l, out_r,
                kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
            == kestrel::PlaybackErrorCode::None, "SVF-12 render after steal failed");

    for (std::size_t f = 0U; f < 64U; ++f) {
        require(out_l[f] == 0.0F && out_r[f] == 0.0F, "SVF-12 stale filter energy leaked after steal");
    }
    require(fstates[0].voice_id == rig.engine->slot_voice_id(0U), "SVF-12 filter voice_id not updated");
    require(fstates[0].ch[0].ic1eq == 0.0 && fstates[0].ch[0].ic2eq == 0.0, "SVF-12 state not zeroed");
}

// SVF-13: Initialization & clear at render-block entry when current_id == 0U (R2-01)
void test_svf13_init_and_idle_clear() {
    kestrel::VoiceFilterState default_state{};
    require(default_state.voice_id == 0U &&
            default_state.ch[0].ic1eq == 0.0 && default_state.ch[0].ic2eq == 0.0 &&
            default_state.ch[1].ic1eq == 0.0 && default_state.ch[1].ic2eq == 0.0,
            "SVF-13 default state not zeroed");

    const std::vector<float> zero(64U, 0.0F);
    TestRig rig = make_rig("kestrel_svf13", 1U, zero, {}, 60U, false, 2U);
    kestrel::VoiceFilterConfig cfg{};
    cfg.enabled = true;
    std::vector<kestrel::SampleCursor> cursors(2U);
    std::vector<kestrel::VoiceFilterState> fstates(2U);
    fstates[0].voice_id = 999U;
    fstates[0].ch[0].ic1eq = 1.25;
    fstates[0].ch[0].ic2eq = -2.5;

    std::vector<float> env(16U, 0.0F);
    std::vector<float> out_l(16U, 0.0F);
    std::vector<float> out_r(16U, 0.0F);
    require(kestrel::render_active_voices_block(
                *rig.engine, *rig.bank, cursors, env, out_l, out_r,
                kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
            == kestrel::PlaybackErrorCode::None, "SVF-13 idle render failed");
    // Also exercise an actual active voice transitioning to Idle via release envelope
    const std::vector<float> sine = make_sine(256U, 500.0, 0.8);
    TestRig idle_rig = make_rig("kestrel_svf13_idle", 1U, sine, {}, 60U, true, 2U, 0.0F, 0.0F, 1.0F, 1.0F);
    require(idle_rig.engine->note_on(*idle_rig.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
            "SVF-13 note_on failed");
    std::vector<kestrel::SampleCursor> c2(2U);
    std::vector<kestrel::VoiceFilterState> fs2(2U);
    std::vector<float> e2(64U, 0.0F), l2(64U, 0.0F), r2(64U, 0.0F);
    require(kestrel::render_active_voices_block(
                *idle_rig.engine, *idle_rig.bank, c2, e2, l2, r2,
                kestrel::InterpolationMode::Linear, nullptr, {}, fs2, cfg)
            == kestrel::PlaybackErrorCode::None, "SVF-13 active render failed");
    require(fs2[0].voice_id != 0U, "SVF-13 voice_id should be active");
    require(idle_rig.engine->note_off(0U, 60U).status == kestrel::VoiceEventStatus::Ok,
            "SVF-13 note_off failed");
    // Render through 1 ms (48-frame) release until slot transitions to Idle
    require(kestrel::render_active_voices_block(
                *idle_rig.engine, *idle_rig.bank, c2, e2, l2, r2,
                kestrel::InterpolationMode::Linear, nullptr, {}, fs2, cfg)
            == kestrel::PlaybackErrorCode::None, "SVF-13 release render failed");
    require(idle_rig.engine->slot_voice_id(0U) == 0U, "SVF-13 slot should now be Idle");
    // Next render-block entry observes current_id == 0U and clears VoiceFilterState
    require(kestrel::render_active_voices_block(
                *idle_rig.engine, *idle_rig.bank, c2, e2, l2, r2,
                kestrel::InterpolationMode::Linear, nullptr, {}, fs2, cfg)
            == kestrel::PlaybackErrorCode::None, "SVF-13 post-idle render failed");
    require(fs2[0].voice_id == 0U &&
            fs2[0].ch[0].ic1eq == 0.0 && fs2[0].ch[0].ic2eq == 0.0 &&
            fs2[0].ch[1].ic1eq == 0.0 && fs2[0].ch[1].ic2eq == 0.0,
            "SVF-13 actual Idle slot state not cleared on next block entry");
}

// SVF-14a: Filter-level block-partition invariance (0 ULP across 64, 128, 512)
void test_svf14a_filter_block_invariance() {
    constexpr std::size_t kTotal = 1024U;
    const std::vector<float> input = make_sine(kTotal, 750.0, 0.7);
    auto run_partition = [&](const std::size_t block) {
        kestrel::SvfChannelState st{};
        std::vector<float> out(kTotal, 0.0F);
        for (std::size_t pos = 0U; pos < kTotal; pos += block) {
            const std::size_t n = std::min(block, kTotal - pos);
            for (std::size_t i = 0U; i < n; ++i) {
                const double fc = 400.0 + 4.0 * static_cast<double>(pos + i);
                require(kestrel::process_svf_sample(
                            input[pos + i], st, kestrel::FilterMode::LowPass, fc, 2.0, out[pos + i])
                        == kestrel::FilterErrorCode::None, "SVF-14a failed");
            }
        }
        return out;
    };

    const auto r64 = run_partition(64U);
    const auto r128 = run_partition(128U);
    const auto r512 = run_partition(512U);
    for (std::size_t i = 0U; i < kTotal; ++i) {
        require(std::bit_cast<std::uint32_t>(r64[i]) == std::bit_cast<std::uint32_t>(r128[i]) &&
                std::bit_cast<std::uint32_t>(r64[i]) == std::bit_cast<std::uint32_t>(r512[i]),
                "SVF-14a filter-level block-partition mismatch");
    }
}

// SVF-14b: End-to-end renderer block-partition invariance (0 ULP across 64, 128, 512)
void test_svf14b_renderer_block_invariance() {
    constexpr std::size_t kTotal = 1024U;
    const std::vector<float> sine = make_sine(kTotal, 550.0, 0.6);
    auto run_block = [&](const std::size_t block) {
        TestRig rig = make_rig("kestrel_svf14b", 1U, sine, {}, 60U, true, 4U, 10.0F, 5.0F, 0.5F, 0.0F);
        require(rig.engine->note_on(*rig.selector, 0U, 60U, 110U).status == kestrel::VoiceEventStatus::Ok,
                "SVF-14b note_on failed");
        kestrel::VoiceFilterConfig cfg{};
        cfg.enabled = true;
        cfg.mode = kestrel::FilterMode::LowPass;
        cfg.cutoff_hz = 400.0F;
        cfg.resonance_q = 2.0F;
        cfg.envelope_to_cutoff_oct = 4.0F;

        std::vector<kestrel::SampleCursor> cursors(4U);
        std::vector<kestrel::VoiceFilterState> fstates(4U);
        std::vector<float> env(block, 0.0F);
        std::vector<float> l(block, 0.0F);
        std::vector<float> r(block, 0.0F);
        std::vector<float> out_l(kTotal, 0.0F);
        std::vector<float> out_r(kTotal, 0.0F);
        for (std::size_t pos = 0U; pos < kTotal; pos += block) {
            const std::size_t n = std::min(block, kTotal - pos);
            require(kestrel::render_active_voices_block(
                        *rig.engine, *rig.bank, cursors,
                        std::span<float>(env.data(), n),
                        std::span<float>(l.data(), n),
                        std::span<float>(r.data(), n),
                        kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
                    == kestrel::PlaybackErrorCode::None, "SVF-14b render failed");
            std::copy_n(l.data(), n, out_l.data() + pos);
            std::copy_n(r.data(), n, out_r.data() + pos);
        }
        return std::pair{out_l, out_r};
    };

    const auto [l64, r64] = run_block(64U);
    const auto [l128, r128] = run_block(128U);
    const auto [l512, r512] = run_block(512U);
    for (std::size_t i = 0U; i < kTotal; ++i) {
        require(std::bit_cast<std::uint32_t>(l64[i]) == std::bit_cast<std::uint32_t>(l128[i]) &&
                std::bit_cast<std::uint32_t>(l64[i]) == std::bit_cast<std::uint32_t>(l512[i]) &&
                std::bit_cast<std::uint32_t>(r64[i]) == std::bit_cast<std::uint32_t>(r128[i]) &&
                std::bit_cast<std::uint32_t>(r64[i]) == std::bit_cast<std::uint32_t>(r512[i]),
                "SVF-14b end-to-end renderer block-partition mismatch");
    }
}

// SVF-15: Denormal flush & non-finite detection (input and integrator states)
void test_svf15_denormal_and_nonfinite() {
    kestrel::SvfChannelState st{};
    st.ic1eq = 1e-35;
    st.ic2eq = -1e-35;
    float y = 0.0F;
    require(kestrel::process_svf_sample(0.0F, st, kestrel::FilterMode::LowPass, 1000.0, kButterworthQ, y)
            == kestrel::FilterErrorCode::None, "SVF-15 denormal call failed");
    require(st.ic1eq == 0.0 && st.ic2eq == 0.0, "SVF-15 denormals not flushed to zero");

    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    const float inf_f = std::numeric_limits<float>::infinity();
    require(kestrel::process_svf_sample(nan_f, st, kestrel::FilterMode::LowPass, 1000.0, kButterworthQ, y)
            == kestrel::FilterErrorCode::NonFinite, "SVF-15 NaN input not rejected");
    require(kestrel::process_svf_sample(inf_f, st, kestrel::FilterMode::LowPass, 1000.0, kButterworthQ, y)
            == kestrel::FilterErrorCode::NonFinite, "SVF-15 Inf input not rejected");

    kestrel::SvfChannelState bad_st{};
    bad_st.ic1eq = std::numeric_limits<double>::quiet_NaN();
    require(kestrel::process_svf_sample(0.1F, bad_st, kestrel::FilterMode::LowPass, 1000.0, kButterworthQ, y)
            == kestrel::FilterErrorCode::NonFinite, "SVF-15 NaN state ic1eq not rejected");
    bad_st = kestrel::SvfChannelState{};
    bad_st.ic2eq = std::numeric_limits<double>::infinity();
    require(kestrel::process_svf_sample(0.1F, bad_st, kestrel::FilterMode::LowPass, 1000.0, kButterworthQ, y)
            == kestrel::FilterErrorCode::NonFinite, "SVF-15 Inf state ic2eq not rejected");
}

// SVF-16: Zero RT allocations, validation & ABI checks
void test_svf16_rt_safety_and_validation() {
    static_assert(sizeof(kestrel::SvfChannelState) == 16U);
    static_assert(sizeof(kestrel::VoiceFilterState) == 40U);
    static_assert(sizeof(std::size_t) != 8U || sizeof(kestrel::SampleCursor) == 48U);
    static_assert(std::is_trivially_copyable_v<kestrel::VoiceFilterState>);
    static_assert(std::is_standard_layout_v<kestrel::VoiceFilterState>);
    static_assert(std::is_trivially_destructible_v<kestrel::VoiceFilterState>);
    static_assert(std::is_same_v<decltype(kestrel::VoiceFilterState::voice_id), kestrel::VoiceId>);

    const std::vector<float> sine = make_sine(256U, 440.0, 0.5);
    TestRig rig = make_rig("kestrel_svf16", 1U, sine, {}, 60U, true, 4U);
    require(rig.engine->note_on(*rig.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
            "SVF-16 note_on failed");

    std::vector<kestrel::SampleCursor> cursors(4U);
    std::vector<kestrel::VoiceFilterState> fstates(4U);
    std::vector<float> env(128U, 0.0F);
    std::vector<float> out_l(128U, 0.0F);
    std::vector<float> out_r(128U, 0.0F);

    kestrel::VoiceFilterConfig bad_cfg{};
    bad_cfg.enabled = false;
    bad_cfg.cutoff_hz = 10.0F;
    require(kestrel::render_active_voices_block(
                *rig.engine, *rig.bank, cursors, env,
                std::span<float>{}, std::span<float>{},
                kestrel::InterpolationMode::Linear, nullptr, {}, {}, bad_cfg)
            == kestrel::PlaybackErrorCode::InvalidFilterConfig,
            "SVF-16 invalid config while disabled not rejected");

    bad_cfg = kestrel::VoiceFilterConfig{};
    bad_cfg.enabled = false;
    bad_cfg.mode = static_cast<kestrel::FilterMode>(99);
    require(kestrel::validate_filter_config(bad_cfg) == kestrel::FilterErrorCode::InvalidConfig,
            "SVF-16 unknown mode not rejected");

    kestrel::VoiceFilterConfig cfg{};
    cfg.enabled = true;
    cfg.mode = kestrel::FilterMode::LowPass;
    cfg.cutoff_hz = 1200.0F;
    cfg.resonance_q = 1.5F;
    cfg.envelope_to_cutoff_oct = 2.0F;
    require(kestrel::render_active_voices_block(
                *rig.engine, *rig.bank, cursors, env, out_l, out_r,
                kestrel::InterpolationMode::Linear, nullptr, {}, {}, cfg)
            == kestrel::PlaybackErrorCode::InvalidBufferSize,
            "SVF-16 missing filter_states span not rejected");

    {
        ScopedNoAllocations guard;
        require(kestrel::render_active_voices_block(
                    *rig.engine, *rig.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
                == kestrel::PlaybackErrorCode::None, "SVF-16 RT render failed");
    }
    require(g_allocation_count.load(std::memory_order_relaxed) == 0U,
            "SVF-16 heap allocation detected inside render callback");
}

// SVF-17: Disabled-filter 0-ULP bit-exact parity across interpolation modes & velocity curves
void test_svf17_disabled_bit_exact() {
    const std::vector<float> sine = make_sine(512U, 440.0, 0.5);
    const auto table = kestrel::ResamplerTable::create();
    require(static_cast<bool>(table), "SVF-17 ResamplerTable::create failed");

    for (const auto mode : {
             kestrel::InterpolationMode::Linear,
             kestrel::InterpolationMode::CubicHermite4,
             kestrel::InterpolationMode::WindowedSinc32}) {
        for (const auto curve : {
                 kestrel::VelocityCurve::Bypass,
                 kestrel::VelocityCurve::Linear,
                 kestrel::VelocityCurve::Power}) {
            kestrel::VelocityCurveConfig vcfg{curve, 1.5F};
            TestRig rig_a = make_rig("kestrel_svf17a", 1U, sine, {}, 60U, true, 4U);
            TestRig rig_b = make_rig("kestrel_svf17b", 1U, sine, {}, 60U, true, 4U);
            require(rig_a.engine->note_on(*rig_a.selector, 0U, 60U, 80U).status == kestrel::VoiceEventStatus::Ok,
                    "SVF-17 note_on A failed");
            require(rig_b.engine->note_on(*rig_b.selector, 0U, 60U, 80U).status == kestrel::VoiceEventStatus::Ok,
                    "SVF-17 note_on B failed");

            std::vector<kestrel::SampleCursor> ca(4U), cb(4U);
            std::vector<float> env(128U, 0.0F);
            std::vector<float> la(128U, 0.0F), ra(128U, 0.0F), lb(128U, 0.0F), rb(128U, 0.0F);
            kestrel::VoiceFilterConfig disabled{};
            disabled.enabled = false;
            disabled.cutoff_hz = 250.0F;

            require(kestrel::render_active_voices_block(
                        *rig_a.engine, *rig_a.bank, ca, env, la, ra,
                        mode, table.get(), vcfg)
                    == kestrel::PlaybackErrorCode::None, "SVF-17 default call failed");
            require(kestrel::render_active_voices_block(
                        *rig_b.engine, *rig_b.bank, cb, env, lb, rb,
                        mode, table.get(), vcfg, {}, disabled)
                    == kestrel::PlaybackErrorCode::None, "SVF-17 disabled call failed");

            for (std::size_t f = 0U; f < 128U; ++f) {
                require(std::bit_cast<std::uint32_t>(la[f]) == std::bit_cast<std::uint32_t>(lb[f]) &&
                        std::bit_cast<std::uint32_t>(ra[f]) == std::bit_cast<std::uint32_t>(rb[f]),
                        "SVF-17 disabled filter changed output bits");
            }
        }
    }
}

// SVF-18: OfflineRenderConfig forwarding & invalid filter_config rejection
void test_svf18_offline_renderer_forwarding() {
    const std::vector<float> sine = make_sine(2048U, 440.0, 0.5);
    TestRig rig = make_rig("kestrel_svf18", 1U, sine, {}, 60U, true, 4U);

    kestrel::MidiSequence seq{};
    seq.ppqn = 480U;
    seq.end_tick = 480U;
    seq.tempo_events.push_back(kestrel::MidiTempoEvent{0U, 500000U});
    kestrel::MidiEvent on{};
    on.tick = 0U;
    on.type = kestrel::MidiEventType::NoteOn;
    on.channel = 0U;
    on.data1 = 60U;
    on.data2 = 100U;
    seq.events.push_back(on);
    kestrel::MidiEvent off{};
    off.tick = 480U;
    off.type = kestrel::MidiEventType::NoteOff;
    off.channel = 0U;
    off.data1 = 60U;
    off.data2 = 0U;
    seq.events.push_back(off);

    kestrel::OfflineRenderConfig bad_cfg{};
    bad_cfg.filter_config.enabled = false;
    bad_cfg.filter_config.resonance_q = 20.0F;
    const auto bad_res = kestrel::render_midi_to_buffer(rig.manifest, *rig.bank, seq, bad_cfg);
    require(!bad_res.ok() && bad_res.error.code == kestrel::RenderErrorCode::InvalidConfig,
            "SVF-18 invalid OfflineRenderConfig::filter_config not rejected");

    kestrel::OfflineRenderConfig ok_cfg{};
    ok_cfg.filter_config.enabled = true;
    ok_cfg.filter_config.mode = kestrel::FilterMode::LowPass;
    ok_cfg.filter_config.cutoff_hz = 1000.0F;
    const auto ok_res = kestrel::render_midi_to_buffer(rig.manifest, *rig.bank, seq, ok_cfg);
    require(ok_res.ok(), "SVF-18 valid OfflineRenderConfig::filter_config failed");

    kestrel::OfflineRenderConfig off_cfg{};
    const auto off_res = kestrel::render_midi_to_buffer(rig.manifest, *rig.bank, seq, off_cfg);
    require(off_res.ok(), "SVF-18 disabled render failed");

    bool differs = false;
    const float* l_on = ok_res.buffer->channel_data(0U);
    const float* l_off = off_res.buffer->channel_data(0U);
    for (std::size_t f = 0U; f < ok_res.buffer->frame_count(); ++f) {
        if (std::fabs(l_on[f] - l_off[f]) > 1e-3F) {
            differs = true;
            break;
        }
    }
    require(differs, "SVF-18 OfflineRenderConfig::filter_config did not affect output");
}

// SVF-19: B-01 Non-looping sample exhaustion preserves SVF resonant tail under zero input
void test_svf19_non_looping_tail_preservation() {
    constexpr std::size_t kSrcFrames = 64U;
    constexpr std::size_t kRenderFrames = 512U;
    const std::vector<float> src_mono = make_sine(kSrcFrames, 1000.0, 0.8);
    kestrel::VoiceFilterConfig cfg{};
    cfg.enabled = true;
    cfg.mode = kestrel::FilterMode::LowPass;
    cfg.cutoff_hz = 1000.0F;
    cfg.resonance_q = 10.0F;

    // Mono: ringing continues, decays, and zeroes out once envelope hits 0.0F
    {
        TestRig rig = make_rig("kestrel_svf19_mono", 1U, src_mono, {}, 60U, false, 4U, 0.0F, 0.0F, 1.0F, 2.0F);
        require(rig.engine->note_on(*rig.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
                "SVF-19 mono note_on failed");
        std::vector<kestrel::SampleCursor> cursors(4U);
        std::vector<kestrel::VoiceFilterState> fstates(4U);
        std::vector<float> env(kRenderFrames, 0.0F);
        std::vector<float> out_l(kRenderFrames, 0.0F);
        std::vector<float> out_r(kRenderFrames, 0.0F);

        require(kestrel::render_active_voices_block(
                    *rig.engine, *rig.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
                == kestrel::PlaybackErrorCode::None, "SVF-19 mono render failed");

        const double tail_rms_early = compute_window_rms(out_l, 64U, 128U);
        const double tail_rms_late = compute_window_rms(out_l, 384U, 128U);
        require(tail_rms_early > 1e-2, "SVF-19 mono resonant tail was truncated after sample exhaustion");
        require(tail_rms_late < tail_rms_early, "SVF-19 mono resonant tail did not decay");

        // Integrator state must still evolve (not freeze) across zero-input tail
        const double ic1_before = fstates[0].ch[0].ic1eq;
        const double ic2_before = fstates[0].ch[0].ic2eq;
        std::vector<float> env2(64U, 0.0F), l2(64U, 0.0F), r2(64U, 0.0F);
        require(kestrel::render_active_voices_block(
                    *rig.engine, *rig.bank, cursors, env2, l2, r2,
                    kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
                == kestrel::PlaybackErrorCode::None, "SVF-19 mono tail step 2 failed");
        require(fstates[0].ch[0].ic1eq != ic1_before || fstates[0].ch[0].ic2eq != ic2_before,
                "SVF-19 integrator state froze after sample exhaustion");

        // Release envelope to 0.0F and confirm output reaches exact 0.0F
        require(rig.engine->note_off(0U, 60U).status == kestrel::VoiceEventStatus::Ok,
                "SVF-19 mono note_off failed");
        std::vector<float> env3(192U, 0.0F), l3(192U, 0.0F), r3(192U, 0.0F);
        require(kestrel::render_active_voices_block(
                    *rig.engine, *rig.bank, cursors, env3, l3, r3,
                    kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
                == kestrel::PlaybackErrorCode::None, "SVF-19 mono release failed");
        bool saw_zero_env = false;
        for (std::size_t f = 0U; f < 192U; ++f) {
            if (env3[f] == 0.0F) {
                saw_zero_env = true;
                require(l3[f] == 0.0F && r3[f] == 0.0F, "SVF-19 non-zero output after env reached 0");
            }
        }
        require(saw_zero_env, "SVF-19 release did not reach env == 0");
    }

    // Stereo: L rings after exhaustion while silent R stays strictly 0.0F
    {
        const std::vector<float> zero_r(kSrcFrames, 0.0F);
        TestRig rig = make_rig("kestrel_svf19_stereo", 2U, src_mono, zero_r, 60U, false, 4U);
        require(rig.engine->note_on(*rig.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
                "SVF-19 stereo note_on failed");
        std::vector<kestrel::SampleCursor> cursors(4U);
        std::vector<kestrel::VoiceFilterState> fstates(4U);
        std::vector<float> env(kRenderFrames, 0.0F);
        std::vector<float> out_l(kRenderFrames, 0.0F);
        std::vector<float> out_r(kRenderFrames, 0.0F);
        require(kestrel::render_active_voices_block(
                    *rig.engine, *rig.bank, cursors, env, out_l, out_r,
                    kestrel::InterpolationMode::Linear, nullptr, {}, fstates, cfg)
                == kestrel::PlaybackErrorCode::None, "SVF-19 stereo render failed");
        require(compute_window_rms(out_l, 64U, 128U) > 1e-2,
                "SVF-19 stereo L resonant tail was truncated");
        for (std::size_t f = 0U; f < kRenderFrames; ++f) {
            require(out_r[f] == 0.0F, "SVF-19 stereo R leaked from L during tail");
        }
        require(fstates[0].ch[1].ic1eq == 0.0 && fstates[0].ch[1].ic2eq == 0.0,
                "SVF-19 stereo R integrator state modified during tail");
    }

    // Disabled filter: exact 0.0F after exhaustion and 0-ULP parity with default call
    {
        TestRig rig_a = make_rig("kestrel_svf19_off_a", 1U, src_mono, {}, 60U, false, 4U);
        TestRig rig_b = make_rig("kestrel_svf19_off_b", 1U, src_mono, {}, 60U, false, 4U);
        require(rig_a.engine->note_on(*rig_a.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
                "SVF-19 off note_on A failed");
        require(rig_b.engine->note_on(*rig_b.selector, 0U, 60U, 100U).status == kestrel::VoiceEventStatus::Ok,
                "SVF-19 off note_on B failed");
        std::vector<kestrel::SampleCursor> ca(4U), cb(4U);
        std::vector<float> env(kRenderFrames, 0.0F);
        std::vector<float> la(kRenderFrames, 0.0F), ra(kRenderFrames, 0.0F);
        std::vector<float> lb(kRenderFrames, 0.0F), rb(kRenderFrames, 0.0F);
        kestrel::VoiceFilterConfig disabled{};
        require(kestrel::render_active_voices_block(
                    *rig_a.engine, *rig_a.bank, ca, env, la, ra,
                    kestrel::InterpolationMode::Linear)
                == kestrel::PlaybackErrorCode::None, "SVF-19 off A failed");
        require(kestrel::render_active_voices_block(
                    *rig_b.engine, *rig_b.bank, cb, env, lb, rb,
                    kestrel::InterpolationMode::Linear, nullptr, {}, {}, disabled)
                == kestrel::PlaybackErrorCode::None, "SVF-19 off B failed");
        for (std::size_t f = 0U; f < kRenderFrames; ++f) {
            if (f >= kSrcFrames) {
                require(lb[f] == 0.0F && rb[f] == 0.0F, "SVF-19 disabled filter emitted tail");
            }
            require(std::bit_cast<std::uint32_t>(la[f]) == std::bit_cast<std::uint32_t>(lb[f]) &&
                    std::bit_cast<std::uint32_t>(ra[f]) == std::bit_cast<std::uint32_t>(rb[f]),
                    "SVF-19 disabled filter bit mismatch");
        }
    }
}

} // namespace

int main() {
    try {
        test_svf01_lowpass_response();
        std::cout << "[PASS] SVF-01 LowPass response\n";
        test_svf02_highpass_response();
        std::cout << "[PASS] SVF-02 HighPass response\n";
        test_svf03_bandpass_response();
        std::cout << "[PASS] SVF-03 BandPass peak-normalized & exact -3.01 dB crossings\n";
        test_svf04_impulse_and_steady_state();
        std::cout << "[PASS] SVF-04 Impulse & steady-state sine\n";
        test_svf05_cutoff_boundaries();
        std::cout << "[PASS] SVF-05 Cutoff boundaries\n";
        test_svf06_q_range();
        std::cout << "[PASS] SVF-06 Q range\n";
        test_svf07_resonance_stability();
        std::cout << "[PASS] SVF-07 Q=10 resonance stability & moving-window RMS decay\n";
        test_svf07b_modulation_stress();
        std::cout << "[PASS] SVF-07b Cutoff-modulation stress\n";
        test_svf08_velocity_modulation();
        std::cout << "[PASS] SVF-08 Velocity-to-cutoff modulation\n";
        test_svf09_envelope_modulation_and_zero_tail();
        std::cout << "[PASS] SVF-09 Envelope modulation & zero-env silence\n";
        test_svf10_key_tracking();
        std::cout << "[PASS] SVF-10 Key tracking\n";
        test_svf11_channel_independence();
        std::cout << "[PASS] SVF-11 Mono/stereo channel independence\n";
        test_svf12_steal_resets_state();
        std::cout << "[PASS] SVF-12 Hard-cut steal resets state\n";
        test_svf13_init_and_idle_clear();
        std::cout << "[PASS] SVF-13 Init & idle clear at render-block entry\n";
        test_svf14a_filter_block_invariance();
        std::cout << "[PASS] SVF-14a Filter-level block-partition invariance\n";
        test_svf14b_renderer_block_invariance();
        std::cout << "[PASS] SVF-14b End-to-end renderer block-partition invariance\n";
        test_svf15_denormal_and_nonfinite();
        std::cout << "[PASS] SVF-15 Denormal flush & non-finite detection\n";
        test_svf16_rt_safety_and_validation();
        std::cout << "[PASS] SVF-16 Zero RT allocations, validation & ABI\n";
        test_svf17_disabled_bit_exact();
        std::cout << "[PASS] SVF-17 Disabled-filter 0-ULP bit-exact\n";
        test_svf18_offline_renderer_forwarding();
        std::cout << "[PASS] SVF-18 OfflineRenderConfig forwarding\n";
        test_svf19_non_looping_tail_preservation();
        std::cout << "[PASS] SVF-19 Non-looping sample exhaustion resonant tail\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[FAIL] " << ex.what() << '\n';
        return 1;
    }
}
