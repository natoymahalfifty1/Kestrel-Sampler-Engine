#include "kestrel/resampler_table.hpp"
#include "kestrel/sample_cursor.hpp"

#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/voice_engine.hpp"
#include "kestrel/zone_selector.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <new>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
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

inline constexpr double kSampleRate = 48000.0;
inline constexpr std::size_t kSrcFrames = 24576U;
inline constexpr std::size_t kOutFrames = 4096U;
inline constexpr std::size_t kSampleStart = 32U;
inline constexpr double kSrcAmplitude = 0.80;
inline constexpr double kDeltaF = kSampleRate / static_cast<double>(kOutFrames);
inline constexpr double kGuardLoHz = 58.59;
inline constexpr double kGuardHiHz = 23941.41;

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
    require(ofs.good(), "failed to open temp WAV file for writing");
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(ofs.good(), "failed to write temp WAV file");
}

kestrel::InstrumentManifest make_single_zone_manifest(
    const std::string& id,
    const std::string& wav_filename,
    const std::uint64_t sample_start,
    const std::uint64_t sample_end,
    const bool loop_enabled,
    const std::uint64_t loop_start,
    const std::uint64_t loop_end) {
    kestrel::InstrumentManifest manifest;
    manifest.schema_version = 1U;
    manifest.instrument.id = id;

    kestrel::GroupDefinition grp;
    grp.id = "g0";
    grp.name = "main";
    grp.articulation = kestrel::ArticulationType::Normal;
    grp.gain_db = 0.0F;
    grp.pan = 0.0F;
    manifest.groups.push_back(grp);

    kestrel::ZoneDefinition z;
    z.id = "z0";
    z.group_id = "g0";
    z.sample_path = wav_filename;
    z.root_key = 60U;
    z.key_low = 0U;
    z.key_high = 127U;
    z.velocity_low = 1U;
    z.velocity_high = 127U;
    z.sample_start = sample_start;
    if (sample_end > 0U) {
        z.sample_end = sample_end;
    }
    z.loop.enabled = loop_enabled;
    z.loop.start_frame = loop_start;
    z.loop.end_frame = loop_end;
    z.gain_db = 0.0F;
    z.pan = 0.0F;
    manifest.zones.push_back(z);
    return manifest;
}

struct Rig final {
    std::optional<kestrel::SampleBank> bank;
    std::optional<kestrel::BoundedZoneSelector> selector;
    std::optional<kestrel::VoiceEngine> engine;
    std::vector<kestrel::SampleCursor> cursors;
};

Rig build_rig(
    const std::filesystem::path& dir,
    const std::string& wav_name,
    const std::vector<float>& samples,
    const std::uint64_t sample_start,
    const std::uint64_t sample_end,
    const bool loop_enabled,
    const std::uint64_t loop_start,
    const std::uint64_t loop_end,
    const double phase_increment) {
    write_float32_wav(dir / wav_name, 48000U, 1U, samples);
    const auto manifest = make_single_zone_manifest(
        "sinc_test", wav_name, sample_start, sample_end, loop_enabled, loop_start, loop_end);

    static kestrel::GlobalAudioMemoryBudget budget;
    auto bank_res = kestrel::load_sample_bank(manifest, dir, budget);
    if (!bank_res.ok()) {
        throw std::runtime_error("load_sample_bank failed (" + wav_name + "): " + bank_res.error.message);
    }

    auto sel_res = kestrel::ZoneSelector::create_bounded(manifest);
    require(sel_res.ok(), "ZoneSelector::create_bounded failed");

    kestrel::VoiceEngineConfig cfg;
    cfg.sample_rate = kSampleRate;
    cfg.max_voices = 4U;
    cfg.default_envelope.attack_ms = 0.0F;
    cfg.default_envelope.decay_ms = 0.0F;
    cfg.default_envelope.sustain_level = 1.0F;
    cfg.default_envelope.release_ms = 0.0F;
    auto eng_res = kestrel::VoiceEngine::create(cfg);
    require(eng_res.ok(), "VoiceEngine::create failed");

    const auto note_res = eng_res.engine->note_on(*sel_res.selector, 0U, 60U, 100U);
    require(note_res.status == kestrel::VoiceEventStatus::Ok, "note_on failed");

    Rig rig;
    rig.bank = std::move(bank_res.bank);
    rig.selector = std::move(sel_res.selector);
    rig.engine = std::move(eng_res.engine);
    rig.cursors.resize(cfg.max_voices);

    const auto snap = rig.engine->voice_snapshot_at_slot(note_res.slot_index);
    require(snap.has_value(), "voice_snapshot_at_slot failed");
    const auto init_err = kestrel::initialize_sample_cursor(rig.cursors[note_res.slot_index], *snap, *rig.bank);
    require(init_err == kestrel::PlaybackErrorCode::None, "initialize_sample_cursor failed");
    rig.cursors[note_res.slot_index].phase_increment = phase_increment;
    return rig;
}

double fold_freq(const double f_out) noexcept {
    const double m = std::fmod(f_out, kSampleRate);
    return (m > (0.5 * kSampleRate)) ? (kSampleRate - m) : m;
}

std::vector<float> make_sine_buffer(const double f_src, const std::size_t frames) {
    std::vector<float> buf(frames);
    for (std::size_t n = 0U; n < frames; ++n) {
        buf[n] = static_cast<float>(
            kSrcAmplitude * std::sin(2.0 * std::numbers::pi * f_src * static_cast<double>(n) / kSampleRate));
    }
    return buf;
}

void radix2_fft(std::vector<std::complex<double>>& data) {
    const std::size_t n = data.size();
    for (std::size_t i = 1U, j = 0U; i < n; ++i) {
        std::size_t bit = n >> 1U;
        for (; (j & bit) != 0U; bit >>= 1U) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(data[i], data[j]);
        }
    }
    for (std::size_t len = 2U; len <= n; len <<= 1U) {
        const double ang = -2.0 * std::numbers::pi / static_cast<double>(len);
        const std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0U; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (std::size_t j = 0U; j < len / 2U; ++j) {
                const auto u = data[i + j];
                const auto v = data[i + j + len / 2U] * w;
                data[i + j] = u + v;
                data[i + j + len / 2U] = u - v;
                w *= wlen;
            }
        }
    }
}

double measure_tone_amplitude(std::span<const float> signal, const double f_target) {
    require(signal.size() == kOutFrames, "unexpected FFT length");
    constexpr double a0 = 0.35875;
    constexpr double a1 = 0.48829;
    constexpr double a2 = 0.14128;
    constexpr double a3 = 0.01168;

    std::vector<std::complex<double>> spec(kOutFrames);
    double e_w = 0.0;
    for (std::size_t n = 0U; n < kOutFrames; ++n) {
        const double t = 2.0 * std::numbers::pi * static_cast<double>(n) / static_cast<double>(kOutFrames);
        const double w = a0 - a1 * std::cos(t) + a2 * std::cos(2.0 * t) - a3 * std::cos(3.0 * t);
        e_w += w * w;
        spec[n] = std::complex<double>(w * static_cast<double>(signal[n]), 0.0);
    }

    radix2_fft(spec);

    const std::ptrdiff_t k_t = static_cast<std::ptrdiff_t>(std::llround(f_target / kDeltaF));
    const std::ptrdiff_t k_lo = std::max<std::ptrdiff_t>(1, k_t - 4);
    const std::ptrdiff_t k_hi = std::min<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(kOutFrames / 2U) - 1, k_t + 4);

    double p_1sided = 0.0;
    for (std::ptrdiff_t k = k_lo; k <= k_hi; ++k) {
        p_1sided += std::norm(spec[static_cast<std::size_t>(k)]);
    }
    return 2.0 * std::sqrt(p_1sided / (static_cast<double>(kOutFrames) * e_w));
}

double render_and_measure(
    const std::filesystem::path& dir,
    const std::string& tag,
    const double f_src,
    const double phase_increment,
    const double f_target,
    const kestrel::InterpolationMode mode,
    const kestrel::ResamplerTable* table) {
    const auto samples = make_sine_buffer(f_src, kSrcFrames);
    Rig rig = build_rig(
        dir, tag + ".wav", samples, kSampleStart, 0U, false, 0U, 0U, phase_increment);
    std::vector<float> env(kOutFrames), out_l(kOutFrames), out_r(kOutFrames);
    const auto err = kestrel::render_active_voices_block(
        *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r, mode, table);
    require(err == kestrel::PlaybackErrorCode::None, "render_and_measure failed");
    return measure_tone_amplitude(out_l, f_target);
}

void test_table_integrity(const kestrel::ResamplerTable& table) {
    require(kestrel::ResamplerTable::memory_bytes() == 163840U, "table memory must be 163,840 bytes");

    require(kestrel::ResamplerTable::select_band(0.5) == 0U, "select_band(0.5)");
    require(kestrel::ResamplerTable::select_band(1.0) == 0U, "select_band(1.0)");
    require(kestrel::ResamplerTable::select_band(1.001) == 1U, "select_band(1.001)");
    require(kestrel::ResamplerTable::select_band(1.5) == 1U, "select_band(1.5)");
    require(kestrel::ResamplerTable::select_band(2.0) == 2U, "select_band(2.0)");
    require(kestrel::ResamplerTable::select_band(3.0) == 3U, "select_band(3.0)");
    require(kestrel::ResamplerTable::select_band(4.0) == 4U, "select_band(4.0)");
    require(kestrel::ResamplerTable::select_band(4.001) == 4U, "select_band(4.001)");
    require(kestrel::ResamplerTable::select_band(16.0) == 4U, "select_band(16.0)");

    double prev_center = std::numeric_limits<double>::infinity();
    for (std::size_t b = 0U; b < kestrel::kSincCutoffBands; ++b) {
        for (std::size_t p = 0U; p < kestrel::kSincPhases; ++p) {
            const auto c = table.phase_coeffs(b, p);
            double sum = 0.0;
            for (std::size_t k = 0U; k < kestrel::kSincTaps; ++k) {
                require(std::isfinite(c[k]), "coefficient must be finite");
                sum += static_cast<double>(c[k]);
            }
            require_near(sum, 1.0, 1e-5, "per-phase DC unity");
        }

        const auto p0 = table.phase_coeffs(b, 0U);
        for (std::size_t m = 1U; m <= 15U; ++m) {
            require_near(p0[15U - m], p0[15U + m], 1e-6, "phase-0 interior symmetry");
        }

        const auto p128 = table.phase_coeffs(b, 128U);
        for (std::size_t k = 0U; k < 16U; ++k) {
            require_near(p128[k], p128[31U - k], 1e-6, "half-phase full 32-tap symmetry");
        }

        for (std::size_t p = 1U; p < kestrel::kSincPhases; ++p) {
            const auto cp = table.phase_coeffs(b, p);
            const auto cm = table.phase_coeffs(b, kestrel::kSincPhases - p);
            for (std::size_t k = 0U; k < kestrel::kSincTaps; ++k) {
                require_near(cp[k], cm[31U - k], 1e-6, "cross-phase mirror symmetry k'=31-k");
            }
        }

        const double center = static_cast<double>(p0[15U]);
        require_near(center, 2.0 * kestrel::ResamplerTable::band_cutoff(b), 0.05, "center tap near 2*fc");
        require(center < prev_center, "center tap must strictly decrease across bands");
        prev_center = center;
    }
    std::cout << "[PASS] Table integrity & symmetry (163,840 B, 5x256x32)\n";
}

void test_phase_lookup_and_rollover_carry(
    const std::filesystem::path& dir,
    const kestrel::ResamplerTable& table) {
    constexpr std::size_t kFrames = 128U;
    std::vector<float> src(kFrames);
    for (std::size_t i = 0U; i < kFrames; ++i) {
        src[i] = static_cast<float>(0.35 * std::sin(0.17 * static_cast<double>(i) + 0.25));
    }
    const double mono_center = std::sqrt(0.5);
    const std::array<double, 5> fracs = {
        0.0,
        (0.5 / 256.0) - 1e-6,
        (0.5 / 256.0) + 1e-6,
        255.0 / 256.0,
        (255.5 / 256.0) + 1e-6,
    };
    const std::array<std::size_t, 5> expected_phase = {0U, 0U, 1U, 255U, 0U};
    const std::array<bool, 5> expected_carry = {false, false, false, false, true};

    // Interior non-loop cases
    for (std::size_t c = 0U; c < fracs.size(); ++c) {
        Rig rig = build_rig(dir, "phase_nl_" + std::to_string(c) + ".wav", src, 0U, 0U, false, 0U, 0U, 1.0);
        rig.cursors[0U].position_frames = 64.0 + fracs[c];
        std::vector<float> env(1U), out_l(1U), out_r(1U);
        const auto err = kestrel::render_active_voices_block(
            *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r,
            kestrel::InterpolationMode::WindowedSinc32, &table);
        require(err == kestrel::PlaybackErrorCode::None, "phase lookup render failed");

        const std::size_t eff_i1 = 64U + (expected_carry[c] ? 1U : 0U);
        const auto coeffs = table.phase_coeffs(0U, expected_phase[c]);
        double acc = 0.0;
        for (std::size_t k = 0U; k < kestrel::kSincTaps; ++k) {
            const std::ptrdiff_t idx = static_cast<std::ptrdiff_t>(eff_i1) + static_cast<std::ptrdiff_t>(k) - 15;
            acc += static_cast<double>(coeffs[k]) * static_cast<double>(src[static_cast<std::size_t>(idx)]);
        }
        require_near(out_l[0U], acc * mono_center, 1e-5, "phase lookup non-loop exact match");
    }

    // Loop-wrap edge case: base_i1 = 127 (last loop frame), rollover carries to loop start (0)
    {
        Rig rig = build_rig(dir, "phase_wrap.wav", src, 0U, 0U, true, 0U, kFrames, 1.0);
        rig.cursors[0U].position_frames = static_cast<double>(kFrames - 1U) + (255.5 / 256.0) + 1e-6;
        std::vector<float> env(1U), out_l(1U), out_r(1U);
        const auto err = kestrel::render_active_voices_block(
            *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r,
            kestrel::InterpolationMode::WindowedSinc32, &table);
        require(err == kestrel::PlaybackErrorCode::None, "phase rollover wrap render failed");

        const auto coeffs = table.phase_coeffs(0U, 0U);
        double acc = 0.0;
        for (std::size_t k = 0U; k < kestrel::kSincTaps; ++k) {
            const std::ptrdiff_t rel = static_cast<std::ptrdiff_t>(k) - 15;
            const std::size_t idx = static_cast<std::size_t>((rel + static_cast<std::ptrdiff_t>(kFrames)) % static_cast<std::ptrdiff_t>(kFrames));
            acc += static_cast<double>(coeffs[k]) * static_cast<double>(src[idx]);
        }
        require_near(out_l[0U], acc * mono_center, 1e-5, "phase rollover loop-wrap exact match");
    }
    std::cout << "[PASS] Phase lookup & rollover carry boundary cases\n";
}

void test_estimator_self_validation() {
    const double a_true = kSrcAmplitude * std::sqrt(0.5);
    const std::array<double, 6> bins = {1024.0, 1536.0, 85.333, 85.5, 682.667, 1365.333};
    for (const double bin : bins) {
        const double f_hz = bin * kDeltaF;
        std::vector<float> sig(kOutFrames);
        for (std::size_t n = 0U; n < kOutFrames; ++n) {
            sig[n] = static_cast<float>(
                a_true * std::sin(2.0 * std::numbers::pi * f_hz * static_cast<double>(n) / kSampleRate));
        }
        const double a_meas = measure_tone_amplitude(sig, f_hz);
        const double err_db = std::fabs(20.0 * std::log10(std::max(a_meas, 1e-12) / a_true));
        require(err_db <= 0.05, "estimator self-validation failed");
    }
    std::cout << "[PASS] One-sided Parseval estimator self-validation (<= 0.05 dB)\n";
}

void test_alias_rejection_matrix(
    const std::filesystem::path& dir,
    const kestrel::ResamplerTable& table) {
    struct Row {
        double inc;
        double f_src;
        bool gated;
    };
    const std::array<Row, 5> rows = {{
        {1.5, 20000.0, true},
        {2.0, 16000.0, true},
        {3.0, 12000.0, true},
        {4.0, 10000.0, true},
        {5.0, 6000.0, false},
    }};

    std::cout << "\n--- Alias-Rejection Matrix (dBc, N_out=4096) ---\n";
    std::cout << std::fixed << std::setprecision(2);
    for (const auto& r : rows) {
        const double f_alias = fold_freq(r.f_src * r.inc);
        const double f_ref_src = 1000.0 / r.inc;
        const std::string tag_base = "al_" + std::to_string(static_cast<int>(r.inc * 10.0));

        const double ref_lin = render_and_measure(dir, tag_base + "_rl", f_ref_src, r.inc, 1000.0, kestrel::InterpolationMode::Linear, nullptr);
        const double al_lin = render_and_measure(dir, tag_base + "_l", r.f_src, r.inc, f_alias, kestrel::InterpolationMode::Linear, nullptr);
        const double dbc_lin = 20.0 * std::log10(std::max(al_lin, 1e-12) / std::max(ref_lin, 1e-12));

        const double ref_cub = render_and_measure(dir, tag_base + "_rc", f_ref_src, r.inc, 1000.0, kestrel::InterpolationMode::CubicHermite4, nullptr);
        const double al_cub = render_and_measure(dir, tag_base + "_c", r.f_src, r.inc, f_alias, kestrel::InterpolationMode::CubicHermite4, nullptr);
        const double dbc_cub = 20.0 * std::log10(std::max(al_cub, 1e-12) / std::max(ref_cub, 1e-12));

        const double ref_s = render_and_measure(dir, tag_base + "_rs", f_ref_src, r.inc, 1000.0, kestrel::InterpolationMode::WindowedSinc32, &table);
        const double al_s = render_and_measure(dir, tag_base + "_s", r.f_src, r.inc, f_alias, kestrel::InterpolationMode::WindowedSinc32, &table);
        const double dbc_s = 20.0 * std::log10(std::max(al_s, 1e-12) / std::max(ref_s, 1e-12));

        std::cout << "  " << r.inc << "x (f_src=" << r.f_src << " Hz -> fold=" << f_alias
                  << " Hz): Linear=" << dbc_lin << " dBc, Cubic=" << dbc_cub
                  << " dBc, Sinc32=" << dbc_s << " dBc"
                  << (r.gated ? "" : " [clamped residual]") << "\n";

        if (r.gated) {
            require(dbc_s <= dbc_lin - 12.0, "WindowedSinc32 must beat Linear by >= 12 dB");
            require(dbc_s <= dbc_cub - 12.0, "WindowedSinc32 must beat CubicHermite4 by >= 12 dB");
        }
    }
    std::cout << "[PASS] Alias-rejection matrix gate (>= 12 dB advantage over Linear & Cubic)\n";
}

void test_passband_ripple(
    const std::filesystem::path& dir,
    const kestrel::ResamplerTable& table) {
    const std::array<double, 5> incs = {1.0, 1.5, 2.0, 3.0, 4.0};
    const std::array<double, 14> sweep = {
        100.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 6000.0,
        8000.0, 10000.0, 12000.0, 14000.0, 16000.0, 18000.0, 20000.0
    };

    std::cout << "\n--- Passband Ripple (<= 1.0 dB through 0.7 * f_out_cutoff) ---\n";
    std::cout << std::fixed << std::setprecision(4);
    for (std::size_t b = 0U; b < incs.size(); ++b) {
        const double inc = incs[b];
        const double limit_hz = 0.7 * kestrel::ResamplerTable::band_cutoff(b) * kSampleRate * inc;
        const double a_ref = render_and_measure(
            dir, "pb_ref_" + std::to_string(b), 100.0 / inc, inc, 100.0,
            kestrel::InterpolationMode::WindowedSinc32, &table);

        double min_db = 0.0;
        double max_db = 0.0;
        for (const double f_out : sweep) {
            if (f_out > limit_hz) {
                continue;
            }
            const double a = render_and_measure(
                dir, "pb_" + std::to_string(b) + "_" + std::to_string(static_cast<int>(f_out)),
                f_out / inc, inc, f_out, kestrel::InterpolationMode::WindowedSinc32, &table);
            const double g_db = 20.0 * std::log10(std::max(a, 1e-12) / std::max(a_ref, 1e-12));
            min_db = std::min(min_db, g_db);
            max_db = std::max(max_db, g_db);
        }
        const double ripple = max_db - min_db;
        std::cout << "  Band " << b << " (" << inc << "x, <= " << limit_hz
                  << " Hz): min=" << min_db << " dB, max=" << max_db
                  << " dB, ripple=" << ripple << " dB\n";
        require(ripple <= 1.0, "passband ripple exceeded 1.0 dB");
    }
    std::cout << "[PASS] Passband ripple <= 1.0 dB across all 5 bands\n";
}

void test_transition_matrix(
    const std::filesystem::path& dir,
    const kestrel::ResamplerTable& table) {
    struct Pair {
        double inc_below;
        double inc_above;
    };
    const std::array<Pair, 5> pairs = {{
        {0.999, 1.001},
        {1.499, 1.501},
        {1.999, 2.001},
        {2.999, 3.001},
        {3.999, 4.001},
    }};
    const std::array<double, 8> freqs = {
        1000.0, 4000.0, 6000.0, 8000.0, 10000.0, 12000.0, 16000.0, 18000.0
    };

    std::cout << "\n--- Audited 40-Cell Transition Matrix (Section 5.3) ---\n";
    std::cout << std::fixed << std::setprecision(4);
    for (std::size_t pi = 0U; pi < pairs.size(); ++pi) {
        const auto& pr = pairs[pi];
        const std::size_t b_lo = kestrel::ResamplerTable::select_band(pr.inc_below);
        const std::size_t b_hi = kestrel::ResamplerTable::select_band(pr.inc_above);
        const bool is_clamp = (b_lo == b_hi);
        const double cut_lo = 0.7 * kestrel::ResamplerTable::band_cutoff(b_lo) * kSampleRate * pr.inc_below;
        const double cut_hi = 0.7 * kestrel::ResamplerTable::band_cutoff(b_hi) * kSampleRate * pr.inc_above;
        const double fsrc_cut_lo = kestrel::ResamplerTable::band_cutoff(b_lo) * kSampleRate;
        const double fsrc_cut_hi = kestrel::ResamplerTable::band_cutoff(b_hi) * kSampleRate;

        const double ref_lo = is_clamp
            ? render_and_measure(
                  dir, "tr_ref_lo_" + std::to_string(pi), 1000.0 / pr.inc_below, pr.inc_below,
                  1000.0, kestrel::InterpolationMode::WindowedSinc32, &table)
            : 0.0;
        const double ref_hi = is_clamp
            ? render_and_measure(
                  dir, "tr_ref_hi_" + std::to_string(pi), 1000.0 / pr.inc_above, pr.inc_above,
                  1000.0, kestrel::InterpolationMode::WindowedSinc32, &table)
            : 0.0;

        std::cout << "  Pair " << pr.inc_below << " -> " << pr.inc_above
                  << " (B" << b_lo << " -> B" << b_hi << (is_clamp ? " clamp" : "") << "):\n";

        for (const double f_src : freqs) {
            const double ff_lo = fold_freq(f_src * pr.inc_below);
            const double ff_hi = fold_freq(f_src * pr.inc_above);
            const bool valid =
                (ff_lo >= kGuardLoHz && ff_lo <= kGuardHiHz) &&
                (ff_hi >= kGuardLoHz && ff_hi <= kGuardHiHz);

            if (!valid) {
                std::cout << "    " << static_cast<int>(f_src / 1000.0)
                          << " kHz: EXCLUDED (f_fold=" << ff_lo << "/" << ff_hi << " Hz)\n";
                continue;
            }

            const std::string tag = "tr_" + std::to_string(pi) + "_" + std::to_string(static_cast<int>(f_src));
            const double a_lo = render_and_measure(
                dir, tag + "_lo", f_src, pr.inc_below, ff_lo,
                kestrel::InterpolationMode::WindowedSinc32, &table);
            const double a_hi = render_and_measure(
                dir, tag + "_hi", f_src, pr.inc_above, ff_hi,
                kestrel::InterpolationMode::WindowedSinc32, &table);
            const double delta_db = 20.0 * std::log10(std::max(a_hi, 1e-12) / std::max(a_lo, 1e-12));

            if (is_clamp) {
                const double src_pass_max = 0.7 * fsrc_cut_lo;
                const double src_stop_min = 1.6 * fsrc_cut_lo;
                const double dbc_lo = 20.0 * std::log10(std::max(a_lo, 1e-12) / std::max(ref_lo, 1e-12));
                const double dbc_hi = 20.0 * std::log10(std::max(a_hi, 1e-12) / std::max(ref_hi, 1e-12));
                if (f_src <= src_pass_max) {
                    std::cout << "    " << static_cast<int>(f_src / 1000.0)
                              << " kHz [CLAMP-PASS]: f_fold=" << ff_lo << "/" << ff_hi
                              << " Hz, delta=" << delta_db << " dB\n";
                    require(std::fabs(delta_db) <= 0.1, "clamp passband |delta_dB| must be <= 0.1 dB");
                } else if (f_src >= src_stop_min) {
                    std::cout << "    " << static_cast<int>(f_src / 1000.0)
                              << " kHz [CLAMP-STOP]: f_fold=" << ff_lo << "/" << ff_hi
                              << " Hz, delta=" << delta_db << " dB, alias_dBc="
                              << dbc_lo << "/" << dbc_hi << " dBc\n";
                    require(dbc_lo <= -60.0 && dbc_hi <= -60.0,
                            "clamp stopband residual must be <= -60.0 dBc on both sides");
                } else {
                    std::cout << "    " << static_cast<int>(f_src / 1000.0)
                              << " kHz [CLAMP-SUPP]: f_fold=" << ff_lo << "/" << ff_hi
                              << " Hz, delta=" << delta_db << " dB, alias_dBc="
                              << dbc_lo << "/" << dbc_hi << " dBc\n";
                }
            } else {
                const bool in_band = (ff_lo <= cut_lo) && (ff_hi <= cut_hi);
                const bool upper = !in_band &&
                                   (f_src >= 0.8 * fsrc_cut_hi) && (f_src <= fsrc_cut_lo);

                const char* cls = in_band ? "IN-BAND" : (upper ? "UPPER  " : "SUPP   ");
                std::cout << "    " << static_cast<int>(f_src / 1000.0)
                          << " kHz [" << cls << "]: f_fold=" << ff_lo << "/" << ff_hi
                          << " Hz, delta=" << delta_db << " dB\n";

                if (in_band) {
                    require(std::fabs(delta_db) <= 0.5, "in-band transition |delta_dB| must be <= 0.5 dB");
                } else if (upper) {
                    require(delta_db < 0.0, "upper-band transition delta_dB must be < 0.0 dB");
                }
            }
        }
    }
    std::cout << "[PASS] All Section 5.3 transition acceptance assertions passed\n";
}

void test_boundaries_non_finite_and_zero_alloc(
    const std::filesystem::path& dir,
    const kestrel::ResamplerTable& table) {
    // 1. 128-frame periodic loop wrap starting at 127.5
    {
        constexpr std::size_t kLen = 128U;
        std::vector<float> src(kLen);
        for (std::size_t i = 0U; i < kLen; ++i) {
            src[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(kLen)));
        }
        Rig rig = build_rig(dir, "b_loop128.wav", src, 0U, 0U, true, 0U, kLen, 1.37);
        rig.cursors[0U].position_frames = 127.5;
        std::vector<float> env(64U), out_l(64U), out_r(64U);
        const auto err = kestrel::render_active_voices_block(
            *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r,
            kestrel::InterpolationMode::WindowedSinc32, &table);
        require(err == kestrel::PlaybackErrorCode::None, "128-frame loop wrap failed");
        for (std::size_t f = 0U; f < 64U; ++f) {
            require(std::isfinite(out_l[f]) && std::isfinite(out_r[f]), "128-frame wrap output non-finite");
        }
    }

    // 2. Short loops 1, 2, 3
    for (const std::size_t len : {std::size_t{1U}, std::size_t{2U}, std::size_t{3U}}) {
        std::vector<float> src(len, 0.25F);
        Rig rig = build_rig(dir, "b_sloop_" + std::to_string(len) + ".wav", src, 0U, 0U, true, 0U, len, 1.75);
        std::vector<float> env(32U), out_l(32U), out_r(32U);
        const auto err = kestrel::render_active_voices_block(
            *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r,
            kestrel::InterpolationMode::WindowedSinc32, &table);
        require(err == kestrel::PlaybackErrorCode::None, "short loop failed");
        for (std::size_t f = 0U; f < 32U; ++f) {
            require_near(out_l[f], 0.25 * std::sqrt(0.5), 1e-4, "short constant loop value");
        }
    }

    // 3. Non-loop short frames 1, 2, 3
    for (const std::size_t len : {std::size_t{1U}, std::size_t{2U}, std::size_t{3U}}) {
        std::vector<float> src(len, 0.40F);
        Rig rig = build_rig(dir, "b_snl_" + std::to_string(len) + ".wav", src, 0U, 0U, false, 0U, 0U, 0.5);
        std::vector<float> env(16U), out_l(16U), out_r(16U);
        const auto err = kestrel::render_active_voices_block(
            *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r,
            kestrel::InterpolationMode::WindowedSinc32, &table);
        require(err == kestrel::PlaybackErrorCode::None, "non-loop short frame failed");
        require_near(out_l[0U], 0.40 * std::sqrt(0.5), 1e-4, "non-loop short frame first sample");
        require(out_l[15U] == 0.0F, "non-loop short frame must be silent after end");
    }

    // 4. Case A: sample_start < loop_start_frame (pre-loop clamping)
    {
        std::vector<float> src(128U, 0.30F);
        Rig rig = build_rig(dir, "b_case_a.wav", src, 0U, 0U, true, 32U, 96U, 1.0);
        std::vector<float> env(64U), out_l(64U), out_r(64U);
        const auto err = kestrel::render_active_voices_block(
            *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r,
            kestrel::InterpolationMode::WindowedSinc32, &table);
        require(err == kestrel::PlaybackErrorCode::None, "Case A pre-loop failed");
        for (std::size_t f = 0U; f < 64U; ++f) {
            require_near(out_l[f], 0.30 * std::sqrt(0.5), 1e-4, "Case A constant sample");
        }
    }

    // 5. Non-finite 32nd tap (k=31 => eff_i1 + 16)
    {
        std::vector<float> src(64U, 0.0F);
        Rig rig = build_rig(dir, "b_nan_k31.wav", src, 0U, 0U, false, 0U, 0U, 1.0);
        auto* mutable_ch0 = const_cast<float*>(rig.bank->asset_channel_data(0U, 0U));
        require(mutable_ch0 != nullptr, "expected non-null channel 0");
        mutable_ch0[16U + 16U] = std::numeric_limits<float>::quiet_NaN();
        rig.cursors[0U].position_frames = 16.0;
        std::vector<float> env(1U), out_l(1U), out_r(1U);
        const auto err = kestrel::render_active_voices_block(
            *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r,
            kestrel::InterpolationMode::WindowedSinc32, &table);
        require(err == kestrel::PlaybackErrorCode::NonFiniteSample, "expected NonFiniteSample on k=31 NaN");
    }

    // 6. Null resampler table
    {
        std::vector<float> src(64U, 0.1F);
        Rig rig = build_rig(dir, "b_null.wav", src, 0U, 0U, false, 0U, 0U, 1.0);
        std::vector<float> env(16U), out_l(16U), out_r(16U);
        const auto err = kestrel::render_active_voices_block(
            *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r,
            kestrel::InterpolationMode::WindowedSinc32, nullptr);
        require(err == kestrel::PlaybackErrorCode::MissingResamplerTable, "expected MissingResamplerTable");
    }

    // 7. Zero real-time allocations
    {
        std::vector<float> src(1024U, 0.2F);
        Rig rig = build_rig(dir, "b_noalloc.wav", src, 0U, 0U, true, 0U, 1024U, 2.5);
        std::vector<float> env(256U), out_l(256U), out_r(256U);
        {
            ScopedNoAllocations guard;
            const auto err = kestrel::render_active_voices_block(
                *rig.engine, *rig.bank, rig.cursors, env, out_l, out_r,
                kestrel::InterpolationMode::WindowedSinc32, &table);
            require(err == kestrel::PlaybackErrorCode::None, "zero-alloc render failed");
        }
        require(g_allocation_count.load(std::memory_order_relaxed) == 0U,
                "WindowedSinc32 render must perform zero allocations");
    }
    std::cout << "[PASS] Boundaries, non-finite 32nd tap, MissingResamplerTable & 0 RT allocations\n";
}

} // namespace

int main() {
    try {
        const auto table = kestrel::ResamplerTable::create();
        require(table != nullptr, "ResamplerTable::create() returned nullptr");

        TempDir tmp("kestrel-windowed-sinc-tests");
        test_table_integrity(*table);
        test_phase_lookup_and_rollover_carry(tmp.path, *table);
        test_estimator_self_validation();
        test_alias_rejection_matrix(tmp.path, *table);
        test_passband_ripple(tmp.path, *table);
        test_transition_matrix(tmp.path, *table);
        test_boundaries_non_finite_and_zero_alloc(tmp.path, *table);

        std::cout << "\nkestrel_windowed_sinc_tests: all tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_windowed_sinc_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}
