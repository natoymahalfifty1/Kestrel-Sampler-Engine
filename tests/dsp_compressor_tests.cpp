#include "kestrel/bus_mixer.hpp"
#include "kestrel/dsp_compressor.hpp"
#include "kestrel/dsp_eq.hpp"
#include "kestrel/filter_svf.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/offline_renderer.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/wav_writer.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <new>
#include <numbers>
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

using namespace kestrel;

void require(const bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

template <typename T>
std::vector<std::uint8_t> snapshot_bytes(const std::vector<T>& vec) {
    std::vector<std::uint8_t> bytes(vec.size() * sizeof(T));
    if (!bytes.empty()) {
        std::memcpy(bytes.data(), vec.data(), bytes.size());
    }
    return bytes;
}

template <typename T>
bool bytes_equal(const std::vector<T>& vec, const std::vector<std::uint8_t>& snap) {
    if (vec.size() * sizeof(T) != snap.size()) {
        return false;
    }
    if (snap.empty()) {
        return true;
    }
    return std::memcmp(vec.data(), snap.data(), snap.size()) == 0;
}

double steady_state_dc_gain_db(const ResolvedCompressorConfig& cfg, const double in_db) {
    const float amp = static_cast<float>(std::pow(10.0, in_db / 20.0));
    CompressorState st{};
    float out_l = amp;
    float out_r = amp;
    for (int i = 0; i < 48000; ++i) {
        out_l = amp;
        out_r = amp;
        require(process_stereo_compressor_frame(out_l, out_r, st, cfg) == CompressorErrorCode::None,
                "compressor frame failed");
    }
    return 20.0 * std::log10(std::max(static_cast<double>(out_l), 1e-15));
}

void test_cmp01_hard_knee_transfer() {
    CompressorConfig cfg{};
    cfg.enabled = true;
    cfg.threshold_db = -18.0F;
    cfg.ratio = 4.0F;
    cfg.attack_ms = 0.05F;
    cfg.release_ms = 5.0F;
    cfg.knee_width_db = 0.0F;
    cfg.makeup_gain_db = 0.0F;

    ResolvedCompressorConfig res{};
    require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-01 resolve failed");

    require(std::abs(steady_state_dc_gain_db(res, -30.0) - (-30.0)) <= 0.1, "CMP-01 below thresh");
    require(std::abs(steady_state_dc_gain_db(res, -18.0) - (-18.0)) <= 0.1, "CMP-01 at thresh");
    require(std::abs(steady_state_dc_gain_db(res, -6.0) - (-15.0)) <= 0.1, "CMP-01 +12dB over");
    require(std::abs(steady_state_dc_gain_db(res, 0.0) - (-13.5)) <= 0.1, "CMP-01 +18dB over");
}

void test_cmp02_threshold_ratio_boundaries() {
    {
        CompressorConfig cfg{true, -60.0F, 100.0F, 0.05F, 5.0F, 0.0F, 0.0F};
        ResolvedCompressorConfig res{};
        require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-02 min thresh/max ratio");
        const double out_db = steady_state_dc_gain_db(res, 0.0);
        require(std::abs(out_db - (-59.4)) <= 0.1, "CMP-02 100:1 limiting mismatch");
    }
    {
        CompressorConfig cfg{true, 0.0F, 1.0F, 0.05F, 5.0F, 0.0F, 0.0F};
        ResolvedCompressorConfig res{};
        require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-02 ratio 1.0");
        require(std::abs(steady_state_dc_gain_db(res, -6.0) - (-6.0)) <= 0.05, "CMP-02 ratio 1.0 unity");
    }
}

void test_cmp03_soft_knee_continuity() {
    CompressorConfig cfg{true, -18.0F, 4.0F, 0.05F, 5.0F, 6.0F, 0.0F};
    ResolvedCompressorConfig res{};
    require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-03 resolve");

    // Below knee (-21 dB), midpoint (-18 dB), above knee (-15 dB)
    require(std::abs(steady_state_dc_gain_db(res, -21.0) - (-21.0)) <= 0.1, "CMP-03 lower knee");
    // At d=0, L_out = -18 - (1 - 1/4)*(3^2)/(12) = -18 - 0.5625 = -18.5625
    require(std::abs(steady_state_dc_gain_db(res, -18.0) - (-18.5625)) <= 0.1, "CMP-03 knee midpoint");
    // At d=+3 (-15 dB), L_out = -18 + 3/4 = -17.25
    require(std::abs(steady_state_dc_gain_db(res, -15.0) - (-17.25)) <= 0.1, "CMP-03 upper knee");
}

void test_cmp04_cmp05_attack_release_ballistics() {
    CompressorConfig cfg{true, -12.0F, 4.0F, 10.0F, 100.0F, 0.0F, 0.0F};
    ResolvedCompressorConfig res{};
    require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-04/05 resolve");

    CompressorState st{};
    const float high_in = 1.0F; // 0 dBFS -> target GR = -9 dB
    const double target_gr = -9.0;
    const double atk_63 = target_gr * (1.0 - std::exp(-1.0));
    int atk_sample = -1;
    const int expected_atk = static_cast<int>(std::round(48000.0 * 0.010)); // 480 samples
    for (int n = 1; n <= 2000; ++n) {
        float l = high_in;
        float r = high_in;
        require(process_stereo_compressor_frame(l, r, st, res) == CompressorErrorCode::None, "CMP-04 proc");
        if (atk_sample < 0 && st.env_db <= atk_63) {
            atk_sample = n;
        }
    }
    require(std::abs(atk_sample - expected_atk) <= 1, "CMP-04 attack time constant outside +/-1 sample");

    // Settle to -9 dB, then step down to -30 dBFS (target GR = 0 dB) and measure release tau
    for (int n = 0; n < 10000; ++n) {
        float l = high_in;
        float r = high_in;
        (void)process_stereo_compressor_frame(l, r, st, res);
    }
    const double rel_start = st.env_db;
    const double rel_37 = rel_start * std::exp(-1.0);
    const float low_in = static_cast<float>(std::pow(10.0, -30.0 / 20.0));
    int rel_sample = -1;
    const int expected_rel = static_cast<int>(std::round(48000.0 * 0.100)); // 4800 samples
    for (int n = 1; n <= 20000; ++n) {
        float l = low_in;
        float r = low_in;
        require(process_stereo_compressor_frame(l, r, st, res) == CompressorErrorCode::None, "CMP-05 proc");
        if (rel_sample < 0 && st.env_db >= rel_37) {
            rel_sample = n;
        }
    }
    require(std::abs(rel_sample - expected_rel) <= 1, "CMP-05 release time constant outside +/-1 sample");
}

void test_cmp06_stereo_link() {
    CompressorConfig cfg{true, -12.0F, 4.0F, 0.05F, 5.0F, 0.0F, 0.0F};
    ResolvedCompressorConfig res{};
    require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-06 resolve");

    CompressorState st{};
    float l = 0.05F;
    float r = 1.0F;
    for (int i = 0; i < 4800; ++i) {
        l = 0.05F;
        r = 1.0F;
        require(process_stereo_compressor_frame(l, r, st, res) == CompressorErrorCode::None, "CMP-06 proc");
    }
    const double gain_l = static_cast<double>(l) / 0.05;
    const double gain_r = static_cast<double>(r) / 1.0;
    require(std::abs(gain_l - gain_r) <= 1e-6, "CMP-06 stereo link gain mismatch");
}

void test_cmp07_makeup_gain() {
    CompressorConfig cfg{true, -12.0F, 4.0F, 0.05F, 5.0F, 0.0F, 6.0F};
    ResolvedCompressorConfig res{};
    require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-07 resolve");

    const double out_below = steady_state_dc_gain_db(res, -24.0);
    require(std::abs(out_below - (-18.0)) <= 1e-4, "CMP-07 makeup below threshold");

    const double out_above = steady_state_dc_gain_db(res, 0.0);
    // 0 dBFS @ thresh -12, ratio 4 -> -9 dB + 6 dB makeup = -3 dBFS
    require(std::abs(out_above - (-3.0)) <= 1e-4, "CMP-07 makeup post-GR");

    CompressorState st{};
    float l = 0.05F;
    float r = 0.05F;
    require(process_stereo_compressor_frame(l, r, st, res) == CompressorErrorCode::None, "CMP-07 single");
    const double expected_lin = 0.05 * std::pow(10.0, 6.0 / 20.0);
    require(std::abs(static_cast<double>(l) - expected_lin) <= 1e-5, "CMP-07 linear makeup tol");
}

void test_cmp08_cmp09_cmp10_cmp11_cmp12() {
    // CMP-08 Silence safety
    {
        CompressorConfig cfg{true, -12.0F, 4.0F, 1.0F, 50.0F, 6.0F, 3.0F};
        ResolvedCompressorConfig res{};
        require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-08 resolve");
        CompressorState st{};
        for (int i = 0; i < 1000; ++i) {
            float l = 0.0F;
            float r = 0.0F;
            require(process_stereo_compressor_frame(l, r, st, res) == CompressorErrorCode::None, "CMP-08 proc");
            require(std::isfinite(l) && std::isfinite(r) && l == 0.0F && r == 0.0F && st.env_db == 0.0,
                    "CMP-08 silence output/state");
        }
    }
    // CMP-09 Disabled 0-ULP bypass
    {
        CompressorConfig cfg{false, -12.0F, 4.0F, 1.0F, 50.0F, 6.0F, 12.0F};
        ResolvedCompressorConfig res{};
        require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-09 resolve");
        CompressorState st{};
        for (int i = 0; i < 64; ++i) {
            const float in_l = 0.375F * std::sin(0.2F * static_cast<float>(i));
            const float in_r = -0.625F * std::cos(0.3F * static_cast<float>(i));
            float l = in_l;
            float r = in_r;
            require(process_stereo_compressor_frame(l, r, st, res) == CompressorErrorCode::None, "CMP-09 proc");
            require(std::bit_cast<std::uint32_t>(l) == std::bit_cast<std::uint32_t>(in_l) &&
                    std::bit_cast<std::uint32_t>(r) == std::bit_cast<std::uint32_t>(in_r),
                    "CMP-09 bypass not 0-ULP");
        }
    }
    // CMP-10 Validation & non-finite rejection
    {
        const float nan_f = std::numeric_limits<float>::quiet_NaN();
        CompressorConfig base{};
        base.enabled = false;
        require(validate_compressor_config(base) == CompressorErrorCode::None, "CMP-10 default");

        auto check_bad = [&](auto mut) {
            CompressorConfig c = base;
            mut(c);
            require(validate_compressor_config(c) == CompressorErrorCode::InvalidConfig,
                    "CMP-10 invalid config must be rejected even when disabled");
        };
        check_bad([](CompressorConfig& c) { c.threshold_db = -60.1F; });
        check_bad([](CompressorConfig& c) { c.threshold_db = 0.1F; });
        check_bad([](CompressorConfig& c) { c.ratio = 0.99F; });
        check_bad([](CompressorConfig& c) { c.ratio = 100.1F; });
        check_bad([](CompressorConfig& c) { c.attack_ms = 0.04F; });
        check_bad([](CompressorConfig& c) { c.attack_ms = 500.1F; });
        check_bad([](CompressorConfig& c) { c.release_ms = 4.9F; });
        check_bad([](CompressorConfig& c) { c.release_ms = 5000.1F; });
        check_bad([](CompressorConfig& c) { c.knee_width_db = -0.1F; });
        check_bad([](CompressorConfig& c) { c.knee_width_db = 24.1F; });
        check_bad([](CompressorConfig& c) { c.makeup_gain_db = -24.1F; });
        check_bad([](CompressorConfig& c) { c.makeup_gain_db = 24.1F; });
        check_bad([&](CompressorConfig& c) { c.threshold_db = nan_f; });

        CompressorConfig en{true, -12.0F, 4.0F, 1.0F, 50.0F, 0.0F, 0.0F};
        ResolvedCompressorConfig res{};
        require(resolve_compressor_config(en, res) == CompressorErrorCode::None, "CMP-10 en");
        CompressorState st{};
        float l = nan_f;
        float r = 0.0F;
        require(process_stereo_compressor_frame(l, r, st, res) == CompressorErrorCode::NonFiniteOutput,
                "CMP-10 non-finite input");
        l = 0.0F;
        st.env_db = std::numeric_limits<double>::quiet_NaN();
        require(process_stereo_compressor_frame(l, r, st, res) == CompressorErrorCode::NonFiniteOutput,
                "CMP-10 non-finite state");

        // R29-02: finite out-of-domain ResolvedCompressorConfig values
        auto check_bad_resolved = [&](auto mut, const char* msg) {
            ResolvedCompressorConfig bad = res;
            mut(bad);
            require(validate_resolved_compressor(bad) == CompressorErrorCode::InvalidConfig, msg);
        };
        check_bad_resolved([](ResolvedCompressorConfig& r) { r.threshold_db = -60.01; }, "R29-02 resolved threshold < -60");
        check_bad_resolved([](ResolvedCompressorConfig& r) { r.threshold_db = 0.01; }, "R29-02 resolved threshold > 0");
        check_bad_resolved([](ResolvedCompressorConfig& r) { r.ratio = 100.01; }, "R29-02 resolved ratio > 100");
        check_bad_resolved([](ResolvedCompressorConfig& r) { r.slope_factor = 0.5; }, "R29-02 resolved slope_factor mismatch");
        check_bad_resolved([](ResolvedCompressorConfig& r) { r.knee_width_db = 24.01; }, "R29-02 resolved knee > 24");
        check_bad_resolved([](ResolvedCompressorConfig& r) { r.alpha_attack = 0.5; }, "R29-02 resolved alpha_attack out of range");
        check_bad_resolved([](ResolvedCompressorConfig& r) { r.alpha_release = 0.9; }, "R29-02 resolved alpha_release out of range");
        check_bad_resolved([](ResolvedCompressorConfig& r) { r.makeup_linear = 0.05; }, "R29-02 resolved makeup < -24 dB");
        check_bad_resolved([](ResolvedCompressorConfig& r) { r.makeup_linear = 16.0; }, "R29-02 resolved makeup > +24 dB");

        // R29-05: exact 6 min/max boundary tests for resolve_compressor_config & validate_resolved_compressor
        {
            CompressorConfig min_cfg{true, -60.0F, 1.0F, 0.05F, 5.0F, 0.0F, -24.0F};
            ResolvedCompressorConfig min_res{};
            require(resolve_compressor_config(min_cfg, min_res) == CompressorErrorCode::None,
                    "R29-05 min boundary resolve failed");
            require(validate_resolved_compressor(min_res) == CompressorErrorCode::None,
                    "R29-05 min boundary validate failed");

            CompressorConfig max_cfg{true, 0.0F, 100.0F, 500.0F, 5000.0F, 24.0F, 24.0F};
            ResolvedCompressorConfig max_res{};
            require(resolve_compressor_config(max_cfg, max_res) == CompressorErrorCode::None,
                    "R29-05 max boundary resolve failed");
            require(validate_resolved_compressor(max_res) == CompressorErrorCode::None,
                    "R29-05 max boundary validate failed");
        }
        {
            ResolvedCompressorConfig b = res;
            b.alpha_attack = 0.6592406302004438;
            require(validate_resolved_compressor(b) == CompressorErrorCode::None, "R29-05 min alpha_attack");
            b.alpha_attack = 0.9999583342013768;
            require(validate_resolved_compressor(b) == CompressorErrorCode::None, "R29-05 max alpha_attack");
            b.alpha_attack = res.alpha_attack;
            b.alpha_release = 0.99584200184511;
            require(validate_resolved_compressor(b) == CompressorErrorCode::None, "R29-05 min alpha_release");
            b.alpha_release = 0.9999958333420139;
            require(validate_resolved_compressor(b) == CompressorErrorCode::None, "R29-05 max alpha_release");
            b.alpha_release = res.alpha_release;
            b.makeup_linear = 0.06309573444801933;
            require(validate_resolved_compressor(b) == CompressorErrorCode::None, "R29-05 min makeup_linear");
            b.makeup_linear = 15.848931924611133;
            require(validate_resolved_compressor(b) == CompressorErrorCode::None, "R29-05 max makeup_linear");
        }
    }
    // CMP-11 Denormal handling & CMP-12 Reset
    {
        CompressorConfig cfg{true, -12.0F, 4.0F, 1.0F, 5.0F, 0.0F, 0.0F};
        ResolvedCompressorConfig res{};
        require(resolve_compressor_config(cfg, res) == CompressorErrorCode::None, "CMP-11 resolve");
        CompressorState st{};
        st.env_db = -1e-31;
        float l = 0.0F;
        float r = 0.0F;
        require(process_stereo_compressor_frame(l, r, st, res) == CompressorErrorCode::None, "CMP-11 proc");
        require(st.env_db == 0.0, "CMP-11 denormal not flushed");

        st.env_db = -5.5;
        reset_compressor_state(st);
        require(st.env_db == 0.0, "CMP-12 reset failed");
    }
}

void test_cmp13_fast_polynomial_accuracy() {
    constexpr double kLog10Of2 = 0.30102999566398119521;
    constexpr double kLog2Of10Div20 = 0.16609640474436811739;

    double max_log_err_db = 0.0;
    auto check_log = [&](const double x) {
        const double approx_db = 20.0 * kLog10Of2 * fast_log2_approx(x);
        const double ref_db = 20.0 * std::log10(x);
        const double err = std::abs(approx_db - ref_db);
        max_log_err_db = std::max(max_log_err_db, err);
        require(err < 1.0e-4, "CMP-13 fast_log2 error >= 1e-4 dB");
    };
    for (int i = 0; i <= 10000; ++i) {
        const double x = std::pow(10.0, -12.0 + 18.0 * static_cast<double>(i) / 10000.0);
        check_log(x);
    }
    check_log(1e-12);
    check_log(1.0);
    check_log(1e6);
    check_log(std::nextafter(1.0, 0.0));
    check_log(std::nextafter(1.0, 2.0));
    check_log(std::nextafter(2.0, 1.0));
    check_log(std::nextafter(2.0, 4.0));

    double max_exp_err_db = 0.0;
    auto check_exp = [&](const double g_db) {
        const double approx_lin = fast_exp2_approx(g_db * kLog2Of10Div20);
        const double ref_lin = std::pow(10.0, g_db / 20.0);
        const double err = std::abs(20.0 * std::log10(approx_lin / ref_lin));
        max_exp_err_db = std::max(max_exp_err_db, err);
        require(err < 1.0e-4, "CMP-13 fast_exp2 error >= 1e-4 dB");
    };
    for (int i = 0; i <= 10000; ++i) {
        const double g = -240.0 + 240.0 * static_cast<double>(i) / 10000.0;
        check_exp(g);
    }
    check_exp(-240.0);
    check_exp(-12.0);
    check_exp(0.0);
    check_exp(-20.0 * std::log10(2.0));
    check_exp(-20.0 * std::log10(4.0));
    check_exp(-20.0 * std::log10(16.0));
}

InstrumentManifest make_test_manifest(const std::size_t bus_count) {
    InstrumentManifest m{};
    m.schema_version = kCurrentManifestSchemaVersion;
    m.instrument.id = "comp-test";
    m.instrument.name = "Comp Test";
    m.asset_policy.require_relative_paths = true;

    GroupDefinition g{};
    g.id = "g1";
    g.name = "G1";
    g.output_bus = "bus_1";
    m.groups.push_back(g);

    ZoneDefinition z{};
    z.id = "z1";
    z.group_id = "g1";
    z.sample_path = "sine.wav";
    z.key_low = 0;
    z.key_high = 127;
    z.root_key = 60;
    z.velocity_low = 1;
    z.velocity_high = 127;
    z.sample_rate = 48000U;
    z.channel_count = std::uint16_t{1U};
    z.frame_count = 4096U;
    z.sample_end = 4096U;
    m.zones.push_back(z);

    for (std::size_t i = 0U; i < bus_count; ++i) {
        BusDefinition b{};
        b.id = "bus_" + std::to_string(i + 1U);
        m.buses.push_back(b);
    }
    return m;
}

SampleBank make_test_bank(const InstrumentManifest& m) {
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / "kestrel_dsp_comp_test_assets";
    std::filesystem::create_directories(tmp_dir);
    AudioBuffer buf(1U, 4096U);
    for (std::size_t i = 0U; i < 4096U; ++i) {
        buf.set_sample(0U, i,
            0.5F * std::sin(2.0F * std::numbers::pi_v<float> * 1000.0F * static_cast<float>(i) / 48000.0F));
    }
    const WavWriteResult wr = write_wav_float32_file(tmp_dir / "sine.wav", buf, 48000U);
    require(wr.ok(), "test wav write failed");

    static GlobalAudioMemoryBudget budget;
    SampleBankLoadResult res = load_sample_bank(m, tmp_dir, budget);
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    require(res.ok(), "load_sample_bank failed");
    return std::move(*res.bank);
}

MidiSequence make_short_midi() {
    MidiSequence seq{};
    seq.ppqn = 480U;
    seq.end_tick = 100U;
    seq.tempo_events.push_back(MidiTempoEvent{0U, 500000U});
    seq.events.push_back(MidiEvent{0U, 0U, 0U, MidiEventType::NoteOn, 0U, 60U, 100U});
    seq.events.push_back(MidiEvent{100U, 0U, 1U, MidiEventType::NoteOff, 0U, 60U, 0U});
    return seq;
}

void test_int01_02_03_04_09() {
    const InstrumentManifest m = make_test_manifest(2U);
    const SampleBank bank = make_test_bank(m);
    const MidiSequence midi = make_short_midi();

    // INT-01: Bus isolation (bus 1 compressed, bus 2 uncompressed)
    {
        BusMixerConfig cfg{};
        cfg.enabled = true;
        cfg.buses = m.buses;
        cfg.buses[0].compressor = CompressorConfig{true, -24.0F, 4.0F, 0.05F, 5.0F, 0.0F, 0.0F};
        const auto plan_res = build_bus_routing_plan(m, cfg);
        require(plan_res.ok(), "INT-01 plan");
        BusMixerState st{};
        require(allocate_bus_mixer_state(*plan_res.plan, 4U, 64U, st).code == BusMixerErrorCode::None, "INT-01 alloc");
        for (std::size_t f = 0U; f < 64U; ++f) {
            st.bus_left[f] = 0.5F;
            st.bus_right[f] = 0.5F;
            st.bus_left[64U + f] = 0.25F;
            st.bus_right[64U + f] = 0.25F;
        }
        std::vector<float> ol(64U, 0.0F);
        std::vector<float> orr(64U, 0.0F);
        require(mix_and_process_buses(*plan_res.plan, st, ol, orr) == BusMixerErrorCode::None, "INT-01 mix");
        require(ol[63U] < 0.5F + 0.25F, "INT-01 bus 1 compression not applied");
        require(ol[63U] > 0.25F, "INT-01 bus 2 signal lost");
    }

    // INT-02, INT-03, INT-04: Full chain + block partition invariance (64, 128, 512)
    {
        OfflineRenderConfig cfg64{};
        cfg64.block_size = 64U;
        cfg64.max_tail_frames = 512U;
        cfg64.bus_config.enabled = true;
        cfg64.bus_config.buses = m.buses;
        cfg64.bus_config.buses[0].filter = StaticFilterConfig{true, FilterMode::LowPass, 4000.0F, 0.70710677F};
        cfg64.bus_config.buses[0].eq.enabled = true;
        cfg64.bus_config.buses[0].eq.bands[0] = EqBandConfig{true, EqBandType::Peaking, 1000.0F, 3.0F, 1.0F, 1.0F};
        cfg64.bus_config.buses[0].compressor = CompressorConfig{true, -18.0F, 4.0F, 1.0F, 50.0F, 6.0F, 0.0F};
        cfg64.bus_config.master_eq.enabled = true;
        cfg64.bus_config.master_eq.bands[0] = EqBandConfig{true, EqBandType::HighPass, 80.0F, 0.0F, 0.70710677F, 1.0F};
        cfg64.bus_config.master_compressor = CompressorConfig{true, -20.0F, 3.0F, 2.0F, 60.0F, 4.0F, 1.0F};

        OfflineRenderConfig cfg128 = cfg64;
        cfg128.block_size = 128U;
        OfflineRenderConfig cfg512 = cfg64;
        cfg512.block_size = 512U;

        const auto r64 = render_midi_to_buffer(m, bank, midi, cfg64);
        const auto r128 = render_midi_to_buffer(m, bank, midi, cfg128);
        const auto r512 = render_midi_to_buffer(m, bank, midi, cfg512);
        require(r64.ok() && r128.ok() && r512.ok(), "INT-03/04 renders failed");
        require(r64.buffer->frame_count() == r128.buffer->frame_count() &&
                r64.buffer->frame_count() == r512.buffer->frame_count(),
                "INT-04 frame count mismatch");
        for (std::size_t ch = 0U; ch < 2U; ++ch) {
            const float* p64 = r64.buffer->channel_data(ch);
            const float* p128 = r128.buffer->channel_data(ch);
            const float* p512 = r512.buffer->channel_data(ch);
            for (std::size_t i = 0U; i < r64.buffer->frame_count(); ++i) {
                require(std::bit_cast<std::uint32_t>(p64[i]) == std::bit_cast<std::uint32_t>(p128[i]) &&
                        std::bit_cast<std::uint32_t>(p64[i]) == std::bit_cast<std::uint32_t>(p512[i]),
                        "INT-04 block partition invariance failed");
            }
        }
    }

    // INT-09: Master-only compressor (manifest with NO BusDefinition entries -> synthesized neutral bus_1)
    {
        InstrumentManifest m_nobus = make_test_manifest(0U);
        require(m_nobus.buses.empty(), "INT-09 manifest must have no BusDefinition entries");
        const SampleBank bank_nobus = make_test_bank(m_nobus);

        BusMixerConfig base_bcfg{};
        base_bcfg.enabled = true;
        const auto base_plan = build_bus_routing_plan(m_nobus, base_bcfg);
        require(base_plan.ok() && base_plan.plan->source_bus_count == 1U && base_plan.plan->use_legacy_fast_path,
                "INT-09 neutral synthesized bus_1 baseline");

        BusMixerConfig comp_bcfg{};
        comp_bcfg.enabled = true;
        comp_bcfg.master_compressor = CompressorConfig{true, -24.0F, 4.0F, 0.05F, 50.0F, 0.0F, 0.0F};
        const auto comp_plan = build_bus_routing_plan(m_nobus, comp_bcfg);
        require(comp_plan.ok() && comp_plan.plan->source_bus_count == 1U && !comp_plan.plan->use_legacy_fast_path,
                "INT-09 synthesized neutral bus_1 + master_compressor must route");

        OfflineRenderConfig base_cfg{};
        base_cfg.bus_config = base_bcfg;
        const auto r_base = render_midi_to_buffer(m_nobus, bank_nobus, midi, base_cfg);

        OfflineRenderConfig comp_cfg{};
        comp_cfg.bus_config = comp_bcfg;
        const auto r_comp = render_midi_to_buffer(m_nobus, bank_nobus, midi, comp_cfg);
        require(r_base.ok() && r_comp.ok(), "INT-09 render failed");
        require(r_base.report->tail_frames == r_comp.report->tail_frames &&
                r_base.buffer->frame_count() == r_comp.buffer->frame_count(),
                "INT-09 compressor must NOT extend tail");

        double base_sq = 0.0;
        double comp_sq = 0.0;
        for (std::size_t i = 0U; i < r_base.buffer->frame_count(); ++i) {
            const double b = static_cast<double>(r_base.buffer->channel_data(0U)[i]);
            const double c = static_cast<double>(r_comp.buffer->channel_data(0U)[i]);
            base_sq += b * b;
            comp_sq += c * c;
        }
        require(comp_sq < base_sq * 0.8, "INT-09 master compressor did not attenuate");
    }
}

void test_int05_int06_atomic_rejection_and_zero_alloc() {
    const InstrumentManifest m = make_test_manifest(2U);
    BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = m.buses;
    cfg.group_filters.push_back(GroupFilterSetting{"g1", StaticFilterConfig{true, FilterMode::LowPass, 2000.0F, 0.70710677F}});
    cfg.buses[0].filter = StaticFilterConfig{true, FilterMode::HighPass, 120.0F, 0.70710677F};
    cfg.buses[0].eq.enabled = true;
    cfg.buses[0].eq.bands[0] = EqBandConfig{true, EqBandType::Peaking, 1000.0F, 6.0F, 2.0F, 1.0F};
    cfg.buses[0].compressor = CompressorConfig{true, -24.0F, 4.0F, 1.0F, 50.0F, 6.0F, 0.0F};
    cfg.buses[1].muted = true;
    cfg.buses[1].compressor.enabled = true;
    cfg.master_eq.enabled = true;
    cfg.master_eq.bands[0] = EqBandConfig{true, EqBandType::HighPass, 80.0F, 0.0F, 0.70710677F, 1.0F};
    cfg.master_compressor = CompressorConfig{true, -18.0F, 4.0F, 1.0F, 50.0F, 0.0F, 0.0F};

    const auto plan_res = build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "INT-05/06 plan failed");
    const BusRoutingPlan& plan = *plan_res.plan;

    BusMixerState state{};
    require(allocate_bus_mixer_state(plan, 8U, 64U, state).code == BusMixerErrorCode::None,
            "INT-05/06 alloc failed");

    std::vector<float> out_l(64U, 0.25F);
    std::vector<float> out_r(64U, -0.25F);

    for (std::size_t f = 0U; f < 64U; ++f) {
        state.group_left[f] = 0.2F;
        state.group_right[f] = -0.2F;
        state.bus_left[f] = 0.3F;
        state.bus_right[f] = -0.3F;
    }
    {
        ScopedNoAllocations guard;
        require(mix_and_process_buses(plan, state, out_l, out_r) == BusMixerErrorCode::None,
                "INT-05 RT mix failed");
        require(has_pending_mixer_tail(plan, state), "INT-05 expected pending SVF/EQ tail");
    }
    require(g_allocation_count.load(std::memory_order_relaxed) == 0U, "INT-05 RT allocation detected");

    auto verify_atomic = [&](const char* name, auto&& corrupt_fn, auto&& restore_fn) {
        corrupt_fn();
        const auto s_gl = snapshot_bytes(state.group_left);
        const auto s_gr = snapshot_bytes(state.group_right);
        const auto s_bl = snapshot_bytes(state.bus_left);
        const auto s_br = snapshot_bytes(state.bus_right);
        const auto s_ol = snapshot_bytes(out_l);
        const auto s_or = snapshot_bytes(out_r);
        const auto s_gs = snapshot_bytes(state.group_states);
        const auto s_bs = snapshot_bytes(state.bus_states);
        const auto s_beq = snapshot_bytes(state.bus_eq_states);
        const auto s_bc = snapshot_bytes(state.bus_comp_states);
        const auto s_meq = snapshot_bytes(state.master_eq_state);
        const auto s_mc = snapshot_bytes(state.master_comp_state);

        {
            ScopedNoAllocations guard;
            require(mix_and_process_buses(plan, state, out_l, out_r) == BusMixerErrorCode::NonFiniteOutput,
                    name);
        }
        require(g_allocation_count.load(std::memory_order_relaxed) == 0U, "INT-06 RT alloc on error");
        require(bytes_equal(state.group_left, s_gl) &&
                bytes_equal(state.group_right, s_gr) &&
                bytes_equal(state.bus_left, s_bl) &&
                bytes_equal(state.bus_right, s_br) &&
                bytes_equal(out_l, s_ol) &&
                bytes_equal(out_r, s_or) &&
                bytes_equal(state.group_states, s_gs) &&
                bytes_equal(state.bus_states, s_bs) &&
                bytes_equal(state.bus_eq_states, s_beq) &&
                bytes_equal(state.bus_comp_states, s_bc) &&
                bytes_equal(state.master_eq_state, s_meq) &&
                bytes_equal(state.master_comp_state, s_mc),
                name);
        restore_fn();
    };

    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    const double nan_d = std::numeric_limits<double>::quiet_NaN();

    const float saved_gl = state.group_left[10U];
    verify_atomic("INT-06 group_left NaN",
        [&]() { state.group_left[10U] = nan_f; },
        [&]() { state.group_left[10U] = saved_gl; });

    const float saved_bl = state.bus_left[10U];
    verify_atomic("INT-06 bus_left NaN",
        [&]() { state.bus_left[10U] = nan_f; },
        [&]() { state.bus_left[10U] = saved_bl; });

    const CompressorState saved_bc = state.bus_comp_states[0];
    verify_atomic("INT-06 bus_comp_states NaN",
        [&]() { state.bus_comp_states[0].env_db = nan_d; },
        [&]() { state.bus_comp_states[0] = saved_bc; });

    const CompressorState saved_mc = state.master_comp_state[0];
    verify_atomic("INT-06 master_comp_state NaN",
        [&]() { state.master_comp_state[0].env_db = nan_d; },
        [&]() { state.master_comp_state[0] = saved_mc; });

    // R29-04A: corrupt active group_states, bus_states, bus_eq_states, master_eq_state
    const StereoFilterState saved_gs = state.group_states[0];
    verify_atomic("INT-06 group_states NaN",
        [&]() { state.group_states[0].ch[0].ic1eq = nan_f; },
        [&]() { state.group_states[0] = saved_gs; });

    const StereoFilterState saved_bs = state.bus_states[0];
    verify_atomic("INT-06 bus_states NaN",
        [&]() { state.bus_states[0].ch[1].ic2eq = nan_f; },
        [&]() { state.bus_states[0] = saved_bs; });

    const StereoEqState saved_beq = state.bus_eq_states[0];
    verify_atomic("INT-06 bus_eq_states NaN",
        [&]() { state.bus_eq_states[0].bands[0].ch[0].s1 = nan_d; },
        [&]() { state.bus_eq_states[0] = saved_beq; });

    const StereoEqState saved_meq = state.master_eq_state[0];
    verify_atomic("INT-06 master_eq_state NaN",
        [&]() { state.master_eq_state[0].bands[0].ch[0].s1 = nan_d; },
        [&]() { state.master_eq_state[0] = saved_meq; });

    // R29-02: Tier-2 preflight rejects malformed finite ResolvedCompressorConfig with 0 mutation
    BusRoutingPlan bad_plan = plan;
    bad_plan.source_buses[0].compressor.ratio = 105.0;
    const auto s_gl = snapshot_bytes(state.group_left);
    const auto s_gr = snapshot_bytes(state.group_right);
    const auto s_bl = snapshot_bytes(state.bus_left);
    const auto s_br = snapshot_bytes(state.bus_right);
    const auto s_ol = snapshot_bytes(out_l);
    const auto s_or = snapshot_bytes(out_r);
    const auto s_gs = snapshot_bytes(state.group_states);
    const auto s_bs = snapshot_bytes(state.bus_states);
    const auto s_beq = snapshot_bytes(state.bus_eq_states);
    const auto s_bc = snapshot_bytes(state.bus_comp_states);
    const auto s_meq = snapshot_bytes(state.master_eq_state);
    const auto s_mc = snapshot_bytes(state.master_comp_state);
    {
        ScopedNoAllocations guard;
        require(mix_and_process_buses(bad_plan, state, out_l, out_r) == BusMixerErrorCode::InvalidBufferSize,
                "R29-02 Tier-2 malformed resolved compressor must reject");
    }
    require(g_allocation_count.load(std::memory_order_relaxed) == 0U, "R29-02 RT alloc on error");
    require(bytes_equal(state.group_left, s_gl) && bytes_equal(state.group_right, s_gr) &&
            bytes_equal(state.bus_left, s_bl) && bytes_equal(state.bus_right, s_br) &&
            bytes_equal(out_l, s_ol) && bytes_equal(out_r, s_or) &&
            bytes_equal(state.group_states, s_gs) && bytes_equal(state.bus_states, s_bs) &&
            bytes_equal(state.bus_eq_states, s_beq) && bytes_equal(state.bus_comp_states, s_bc) &&
            bytes_equal(state.master_eq_state, s_meq) && bytes_equal(state.master_comp_state, s_mc),
            "R29-02 Tier-2 rejection mutated state");
}

void test_int07_tail_rule() {
    const InstrumentManifest m = make_test_manifest(1U);
    const SampleBank bank = make_test_bank(m);
    const MidiSequence midi = make_short_midi();

    // 1. Compressor alone must NOT extend render tail
    OfflineRenderConfig base_cfg{};
    base_cfg.bus_config.enabled = true;
    const auto r_base = render_midi_to_buffer(m, bank, midi, base_cfg);

    OfflineRenderConfig comp_only = base_cfg;
    comp_only.bus_config.buses = m.buses;
    comp_only.bus_config.buses[0].compressor = CompressorConfig{true, -30.0F, 4.0F, 0.05F, 5000.0F, 0.0F, 0.0F};
    comp_only.bus_config.master_compressor = CompressorConfig{true, -30.0F, 4.0F, 0.05F, 5000.0F, 0.0F, 0.0F};
    const auto r_comp = render_midi_to_buffer(m, bank, midi, comp_only);
    require(r_base.ok() && r_comp.ok(), "INT-07 comp-only render failed");
    require(r_comp.report->tail_frames == r_base.report->tail_frames,
            "INT-07 compressor alone must not extend offline render tail");

    // 2. EQ tail continues and feeds compressor, bounded by max_tail_frames
    OfflineRenderConfig eq_comp = comp_only;
    eq_comp.bus_config.master_eq.enabled = true;
    eq_comp.bus_config.master_eq.bands[0] = EqBandConfig{true, EqBandType::Peaking, 1000.0F, 24.0F, 18.0F, 1.0F};
    const auto r_eq_comp = render_midi_to_buffer(m, bank, midi, eq_comp);
    require(r_eq_comp.ok(), "INT-07 eq+comp render failed");
    require(r_eq_comp.report->tail_frames > r_base.report->tail_frames,
            "INT-07 EQ tail + compressor did not extend beyond base tail");

    eq_comp.max_tail_frames = 256U;
    const auto r_eq_comp_bounded = render_midi_to_buffer(m, bank, midi, eq_comp);
    require(r_eq_comp_bounded.ok() && r_eq_comp_bounded.report->tail_frames <= 256U,
            "INT-07 EQ tail + compressor exceeded max_tail_frames");
}

void test_int10_disabled_bus_mixer_comp_and_legacy() {
    InstrumentManifest m = make_test_manifest(1U);
    const SampleBank bank = make_test_bank(m);
    const MidiSequence midi = make_short_midi();

    // Legacy 0-ULP check when all DSP disabled
    OfflineRenderConfig legacy_cfg{};
    legacy_cfg.bus_config.enabled = false;
    const auto r_leg = render_midi_to_buffer(m, bank, midi, legacy_cfg);

    OfflineRenderConfig neutral_cfg{};
    neutral_cfg.bus_config.enabled = true;
    const auto r_neu = render_midi_to_buffer(m, bank, midi, neutral_cfg);
    require(r_leg.ok() && r_neu.ok(), "INT-10 legacy/neutral failed");
    require(r_leg.buffer->frame_count() == r_neu.buffer->frame_count(), "INT-10 frame count");
    for (std::size_t ch = 0U; ch < 2U; ++ch) {
        const float* pl = r_leg.buffer->channel_data(ch);
        const float* pn = r_neu.buffer->channel_data(ch);
        for (std::size_t i = 0U; i < r_leg.buffer->frame_count(); ++i) {
            require(std::bit_cast<std::uint32_t>(pl[i]) == std::bit_cast<std::uint32_t>(pn[i]),
                    "INT-10 legacy 0-ULP broken");
        }
    }

    // Disabled BusMixer + master_compressor -> InvalidConfig
    {
        BusMixerConfig cfg{};
        cfg.enabled = false;
        cfg.master_compressor.enabled = true;
        const auto res = build_bus_routing_plan(m, cfg);
        require(!res.ok() && res.error.code == BusMixerErrorCode::InvalidConfig,
                "INT-10 disabled BusMixer + master_compressor");
    }
    // Disabled BusMixer + config.buses compressor -> InvalidConfig
    {
        BusMixerConfig cfg{};
        cfg.enabled = false;
        cfg.buses = m.buses;
        cfg.buses[0].compressor.enabled = true;
        const auto res = build_bus_routing_plan(m, cfg);
        require(!res.ok() && res.error.code == BusMixerErrorCode::InvalidConfig,
                "INT-10 disabled BusMixer + config.buses compressor");
    }
    // Disabled BusMixer + manifest.buses compressor -> InvalidConfig
    {
        InstrumentManifest m_comp = m;
        m_comp.buses[0].compressor.enabled = true;
        BusMixerConfig cfg{};
        cfg.enabled = false;
        const auto res = build_bus_routing_plan(m_comp, cfg);
        require(!res.ok() && res.error.code == BusMixerErrorCode::InvalidConfig,
                "INT-10 disabled BusMixer + manifest.buses compressor");
    }
    // R29-01: Disabled BusMixer + disabled manifest.buses compressor with threshold_db = NaN -> InvalidConfig
    {
        InstrumentManifest m_nan = m;
        m_nan.buses[0].compressor.enabled = false;
        m_nan.buses[0].compressor.threshold_db = std::numeric_limits<float>::quiet_NaN();
        BusMixerConfig cfg{};
        cfg.enabled = false;
        const auto res = build_bus_routing_plan(m_nan, cfg);
        require(!res.ok() && res.error.code == BusMixerErrorCode::InvalidConfig,
                "R29-01 disabled BusMixer + disabled manifest.buses NaN threshold_db");
    }
    // R29-01: Disabled BusMixer + disabled config.buses compressor with ratio = NaN -> InvalidConfig
    {
        BusMixerConfig cfg{};
        cfg.enabled = false;
        cfg.buses = m.buses;
        cfg.buses[0].compressor.enabled = false;
        cfg.buses[0].compressor.ratio = std::numeric_limits<float>::quiet_NaN();
        const auto res = build_bus_routing_plan(m, cfg);
        require(!res.ok() && res.error.code == BusMixerErrorCode::InvalidConfig,
                "R29-01 disabled BusMixer + disabled config.buses NaN ratio");
    }
    // R29-01: Disabled BusMixer + valid disabled compressor in manifest/config -> legacy fast path
    {
        BusMixerConfig cfg{};
        cfg.enabled = false;
        cfg.buses = m.buses;
        cfg.buses[0].compressor.enabled = false;
        const auto res = build_bus_routing_plan(m, cfg);
        require(res.ok() && res.plan->use_legacy_fast_path,
                "R29-01 valid disabled compressor must preserve legacy fast path");
    }
}

} // namespace

int main() {
    try {
        test_cmp01_hard_knee_transfer();
        test_cmp02_threshold_ratio_boundaries();
        test_cmp03_soft_knee_continuity();
        test_cmp04_cmp05_attack_release_ballistics();
        test_cmp06_stereo_link();
        test_cmp07_makeup_gain();
        test_cmp08_cmp09_cmp10_cmp11_cmp12();
        test_cmp13_fast_polynomial_accuracy();
        test_int01_02_03_04_09();
        test_int05_int06_atomic_rejection_and_zero_alloc();
        test_int07_tail_rule();
        test_int10_disabled_bus_mixer_comp_and_legacy();
        std::cout << "kestrel_dsp_compressor_tests: all 12 test suites (CMP-01..13, INT-01..10) PASSED\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_dsp_compressor_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}
