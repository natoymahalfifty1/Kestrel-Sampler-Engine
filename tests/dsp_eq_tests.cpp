#include "kestrel/bus_mixer.hpp"
#include "kestrel/dsp_eq.hpp"
#include "kestrel/filter_svf.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/offline_renderer.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sample_cursor.hpp"
#include "kestrel/voice_engine.hpp"
#include "kestrel/wav_writer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <new>
#include <numbers>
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

double analytic_biquad_mag_db(const BiquadCoefficients& c, const double freq_hz) {
    const double w = 2.0 * std::numbers::pi * freq_hz / static_cast<double>(kEqSampleRateHz);
    const std::complex<double> z_inv = std::exp(std::complex<double>(0.0, -w));
    const std::complex<double> z_inv2 = z_inv * z_inv;
    const std::complex<double> num = c.b0 + c.b1 * z_inv + c.b2 * z_inv2;
    const std::complex<double> den = 1.0 + c.a1 * z_inv + c.a2 * z_inv2;
    const double mag = std::abs(num / den);
    return 20.0 * std::log10(std::max(mag, 1e-15));
}

double measure_eq_sine_gain_db(const ResolvedParametricEq& eq, const double freq_hz) {
    StereoEqState state{};
    constexpr std::size_t kSettleFrames = 9600U;
    constexpr std::size_t kMeasureFrames = 4800U;
    double sum_in_sq = 0.0;
    double sum_out_sq = 0.0;
    const double w = 2.0 * std::numbers::pi * freq_hz / static_cast<double>(kEqSampleRateHz);

    for (std::size_t n = 0U; n < kSettleFrames + kMeasureFrames; ++n) {
        const float x = static_cast<float>(0.25 * std::sin(w * static_cast<double>(n)));
        float l = x;
        float r = x;
        require(process_stereo_eq_frame(l, r, state, eq) == EqErrorCode::None,
                "process_stereo_eq_frame failed in sine measurement");
        if (n >= kSettleFrames) {
            sum_in_sq += static_cast<double>(x) * static_cast<double>(x);
            sum_out_sq += static_cast<double>(l) * static_cast<double>(l);
        }
    }
    const double ratio = std::sqrt(sum_out_sq / std::max(sum_in_sq, 1e-30));
    return 20.0 * std::log10(std::max(ratio, 1e-15));
}

void test_eq01_peaking() {
    ParametricEqConfig cfg{};
    cfg.enabled = true;
    cfg.bands[0] = EqBandConfig{true, EqBandType::Peaking, 1000.0F, 6.0F, 1.0F, 1.0F};
    ResolvedParametricEq resolved{};
    require(resolve_parametric_eq(cfg, resolved) == EqErrorCode::None, "EQ-01 resolve failed");

    for (const double f : {100.0, 500.0, 1000.0, 2000.0, 10000.0}) {
        const double measured = measure_eq_sine_gain_db(resolved, f);
        const double expected = analytic_biquad_mag_db(resolved.bands[0].coeffs, f);
        require(std::abs(measured - expected) <= 0.2, "EQ-01 peaking magnitude mismatch");
    }
    require(std::abs(measure_eq_sine_gain_db(resolved, 1000.0) - 6.0) <= 0.2,
            "EQ-01 peaking center gain mismatch");
}

void test_eq02_low_shelf() {
    ParametricEqConfig cfg{};
    cfg.enabled = true;
    cfg.bands[0] = EqBandConfig{true, EqBandType::LowShelf, 200.0F, 6.0F, 0.70710677F, 1.0F};
    ResolvedParametricEq resolved{};
    require(resolve_parametric_eq(cfg, resolved) == EqErrorCode::None, "EQ-02 resolve failed");

    for (const double f : {40.0, 200.0, 4000.0}) {
        const double measured = measure_eq_sine_gain_db(resolved, f);
        const double expected = analytic_biquad_mag_db(resolved.bands[0].coeffs, f);
        require(std::abs(measured - expected) <= 0.2, "EQ-02 low shelf mismatch");
    }
    require(measure_eq_sine_gain_db(resolved, 40.0) > 5.5, "EQ-02 low shelf boost missing");
    require(std::abs(measure_eq_sine_gain_db(resolved, 4000.0)) < 0.2, "EQ-02 high freq not flat");
}

void test_eq03_high_shelf() {
    ParametricEqConfig cfg{};
    cfg.enabled = true;
    cfg.bands[0] = EqBandConfig{true, EqBandType::HighShelf, 6000.0F, -6.0F, 0.70710677F, 1.0F};
    ResolvedParametricEq resolved{};
    require(resolve_parametric_eq(cfg, resolved) == EqErrorCode::None, "EQ-03 resolve failed");

    for (const double f : {200.0, 6000.0, 14000.0}) {
        const double measured = measure_eq_sine_gain_db(resolved, f);
        const double expected = analytic_biquad_mag_db(resolved.bands[0].coeffs, f);
        require(std::abs(measured - expected) <= 0.2, "EQ-03 high shelf mismatch");
    }
    require(measure_eq_sine_gain_db(resolved, 14000.0) < -5.5, "EQ-03 high shelf cut missing");
    require(std::abs(measure_eq_sine_gain_db(resolved, 200.0)) < 0.2, "EQ-03 low freq not flat");
}

void test_eq04_high_pass() {
    ParametricEqConfig cfg{};
    cfg.enabled = true;
    cfg.bands[0] = EqBandConfig{true, EqBandType::HighPass, 200.0F, 0.0F, 0.70710677F, 1.0F};
    ResolvedParametricEq resolved{};
    require(resolve_parametric_eq(cfg, resolved) == EqErrorCode::None, "EQ-04 resolve failed");

    for (const double f : {50.0, 200.0, 2000.0}) {
        const double measured = measure_eq_sine_gain_db(resolved, f);
        const double expected = analytic_biquad_mag_db(resolved.bands[0].coeffs, f);
        require(std::abs(measured - expected) <= 0.2, "EQ-04 high pass mismatch");
    }
    require(std::abs(measure_eq_sine_gain_db(resolved, 200.0) + 3.01) <= 0.2,
            "EQ-04 -3dB corner mismatch");
}

void test_eq05_low_pass() {
    ParametricEqConfig cfg{};
    cfg.enabled = true;
    cfg.bands[0] = EqBandConfig{true, EqBandType::LowPass, 4000.0F, 0.0F, 0.70710677F, 1.0F};
    ResolvedParametricEq resolved{};
    require(resolve_parametric_eq(cfg, resolved) == EqErrorCode::None, "EQ-05 resolve failed");

    for (const double f : {400.0, 4000.0, 16000.0}) {
        const double measured = measure_eq_sine_gain_db(resolved, f);
        const double expected = analytic_biquad_mag_db(resolved.bands[0].coeffs, f);
        require(std::abs(measured - expected) <= 0.2, "EQ-05 low pass mismatch");
    }
    require(std::abs(measure_eq_sine_gain_db(resolved, 4000.0) + 3.01) <= 0.2,
            "EQ-05 -3dB corner mismatch");
}

void test_eq06_four_band_cascade() {
    ParametricEqConfig cfg{};
    cfg.enabled = true;
    cfg.bands[0] = EqBandConfig{true, EqBandType::HighPass, 80.0F, 0.0F, 0.70710677F, 1.0F};
    cfg.bands[1] = EqBandConfig{true, EqBandType::LowShelf, 200.0F, 3.0F, 0.70710677F, 1.0F};
    cfg.bands[2] = EqBandConfig{true, EqBandType::Peaking, 2000.0F, -4.0F, 1.2F, 1.0F};
    cfg.bands[3] = EqBandConfig{true, EqBandType::HighShelf, 8000.0F, 3.0F, 0.70710677F, 1.0F};
    ResolvedParametricEq resolved{};
    require(resolve_parametric_eq(cfg, resolved) == EqErrorCode::None, "EQ-06 resolve failed");

    for (const double f : {80.0, 200.0, 1000.0, 2000.0, 8000.0}) {
        const double measured = measure_eq_sine_gain_db(resolved, f);
        double expected = 0.0;
        for (const ResolvedEqBand& b : resolved.bands) {
            expected += analytic_biquad_mag_db(b.coeffs, f);
        }
        require(std::abs(measured - expected) <= 0.3, "EQ-06 4-band cascade mismatch");
    }
}

void test_eq07_stereo_isolation() {
    ParametricEqConfig cfg{};
    cfg.enabled = true;
    cfg.bands[0] = EqBandConfig{true, EqBandType::Peaking, 1000.0F, 6.0F, 2.0F, 1.0F};
    ResolvedParametricEq resolved{};
    require(resolve_parametric_eq(cfg, resolved) == EqErrorCode::None, "EQ-07 resolve failed");

    StereoEqState state{};
    for (int i = 0; i < 64; ++i) {
        float l = (i == 0) ? 0.5F : 0.0F;
        float r = 0.0F;
        require(process_stereo_eq_frame(l, r, state, resolved) == EqErrorCode::None,
                "EQ-07 process failed");
        require(std::bit_cast<std::uint32_t>(r) == 0U, "EQ-07 right channel leaked");
    }
    require(state.bands[0].ch[1].s1 == 0.0 && state.bands[0].ch[1].s2 == 0.0,
            "EQ-07 right state mutated");
    require(state.bands[0].ch[0].s1 != 0.0 || state.bands[0].ch[0].s2 != 0.0,
            "EQ-07 left state should be active");
}

void test_eq08_zero_ulp_bypass() {
    ParametricEqConfig disabled_cfg{};
    disabled_cfg.enabled = false;
    disabled_cfg.bands[0] = EqBandConfig{true, EqBandType::Peaking, 1000.0F, 12.0F, 4.0F, 1.0F};
    ResolvedParametricEq resolved_disabled{};
    require(resolve_parametric_eq(disabled_cfg, resolved_disabled) == EqErrorCode::None,
            "EQ-08 resolve disabled failed");

    ParametricEqConfig enabled_no_bands{};
    enabled_no_bands.enabled = true;
    ResolvedParametricEq resolved_no_bands{};
    require(resolve_parametric_eq(enabled_no_bands, resolved_no_bands) == EqErrorCode::None,
            "EQ-08 resolve no-bands failed");

    StereoEqState s1{};
    StereoEqState s2{};
    for (int i = 0; i < 128; ++i) {
        const float in_l = 0.3125F * std::sin(0.17F * static_cast<float>(i));
        const float in_r = -0.1875F * std::cos(0.23F * static_cast<float>(i));
        float l1 = in_l;
        float r1 = in_r;
        float l2 = in_l;
        float r2 = in_r;
        require(process_stereo_eq_frame(l1, r1, s1, resolved_disabled) == EqErrorCode::None,
                "EQ-08 disabled process failed");
        require(process_stereo_eq_frame(l2, r2, s2, resolved_no_bands) == EqErrorCode::None,
                "EQ-08 no-bands process failed");
        require(std::bit_cast<std::uint32_t>(l1) == std::bit_cast<std::uint32_t>(in_l) &&
                std::bit_cast<std::uint32_t>(r1) == std::bit_cast<std::uint32_t>(in_r),
                "EQ-08 disabled EQ not 0-ULP");
        require(std::bit_cast<std::uint32_t>(l2) == std::bit_cast<std::uint32_t>(in_l) &&
                std::bit_cast<std::uint32_t>(r2) == std::bit_cast<std::uint32_t>(in_r),
                "EQ-08 enabled-no-bands EQ not 0-ULP");
    }
}

void test_eq09_validation_and_coupled_shelf() {
    // Valid shelf boundaries
    {
        EqBandConfig b{false, EqBandType::LowShelf, 200.0F, 24.0F, 0.70710677F, 1.8959F};
        ResolvedEqBand r{};
        require(resolve_eq_band(b, r) == EqErrorCode::None,
                "EQ-09 +24 dB slope 1.8959 should be valid");
        require(std::isfinite(r.coeffs.b0) && std::isfinite(r.coeffs.a2),
                "EQ-09 coeffs must be finite");
    }
    {
        EqBandConfig b{false, EqBandType::HighShelf, 4000.0F, -24.0F, 0.70710677F, 1.8959F};
        ResolvedEqBand r{};
        require(resolve_eq_band(b, r) == EqErrorCode::None,
                "EQ-09 -24 dB slope 1.8959 should be valid");
    }
    {
        EqBandConfig b{true, EqBandType::LowShelf, 200.0F, 12.0F, 0.70710677F, 2.0F};
        ResolvedEqBand r{};
        require(resolve_eq_band(b, r) == EqErrorCode::None,
                "EQ-09 +12 dB slope 2.0 should be valid");
    }
    // Invalid coupled shelf radicand (even when disabled!)
    {
        EqBandConfig b{false, EqBandType::LowShelf, 200.0F, 24.0F, 0.70710677F, 1.8960F};
        ResolvedEqBand r{};
        require(resolve_eq_band(b, r) == EqErrorCode::InvalidConfig,
                "EQ-09 +24 dB slope 1.8960 must fail");
    }
    {
        EqBandConfig b{false, EqBandType::HighShelf, 4000.0F, -24.0F, 0.70710677F, 2.0F};
        ResolvedEqBand r{};
        require(resolve_eq_band(b, r) == EqErrorCode::InvalidConfig,
                "EQ-09 -24 dB slope 2.0 must fail");
    }
    // Invalid out-of-range / NaN / enum even when disabled
    {
        ParametricEqConfig cfg{};
        cfg.enabled = false;
        cfg.bands[2] = EqBandConfig{false, EqBandType::Peaking, 19.9F, 0.0F, 1.0F, 1.0F};
        require(validate_parametric_eq_config(cfg) == EqErrorCode::InvalidConfig,
                "EQ-09 freq < 20 must fail");
        cfg.bands[2].frequency_hz = 21600.1F;
        require(validate_parametric_eq_config(cfg) == EqErrorCode::InvalidConfig,
                "EQ-09 freq > 21600 must fail");
        cfg.bands[2].frequency_hz = 1000.0F;
        cfg.bands[2].q = 0.05F;
        require(validate_parametric_eq_config(cfg) == EqErrorCode::InvalidConfig,
                "EQ-09 q < 0.1 must fail");
        cfg.bands[2].q = 18.1F;
        require(validate_parametric_eq_config(cfg) == EqErrorCode::InvalidConfig,
                "EQ-09 q > 18 must fail");
        cfg.bands[2].q = 1.0F;
        cfg.bands[2].gain_db = std::numeric_limits<float>::quiet_NaN();
        require(validate_parametric_eq_config(cfg) == EqErrorCode::InvalidConfig,
                "EQ-09 NaN gain must fail");
        cfg.bands[2].gain_db = 0.0F;
        cfg.bands[2].type = static_cast<EqBandType>(99);
        require(validate_parametric_eq_config(cfg) == EqErrorCode::InvalidConfig,
                "EQ-09 invalid enum must fail");
    }
}

void test_eq10_denormal_flush() {
    ParametricEqConfig cfg{};
    cfg.enabled = true;
    cfg.bands[0] = EqBandConfig{true, EqBandType::LowPass, 1000.0F, 0.0F, 0.70710677F, 1.0F};
    ResolvedParametricEq resolved{};
    require(resolve_parametric_eq(cfg, resolved) == EqErrorCode::None, "EQ-10 resolve failed");

    StereoEqState state{};
    state.bands[0].ch[0].s1 = 1e-31;
    state.bands[0].ch[0].s2 = -1e-31;
    float l = 0.0F;
    float r = 0.0F;
    require(process_stereo_eq_frame(l, r, state, resolved) == EqErrorCode::None,
            "EQ-10 process failed");
    require(state.bands[0].ch[0].s1 == 0.0 && state.bands[0].ch[0].s2 == 0.0,
            "EQ-10 denormal not flushed");
}

void test_eq11_reset_state() {
    StereoEqState state{};
    state.bands[0].ch[0].s1 = 1.25;
    state.bands[3].ch[1].s2 = -0.5;
    reset_stereo_eq_state(state);
    for (const StereoEqBandState& b : state.bands) {
        require(b.ch[0].s1 == 0.0 && b.ch[0].s2 == 0.0 &&
                b.ch[1].s1 == 0.0 && b.ch[1].s2 == 0.0,
                "EQ-11 reset failed");
    }
}

void test_eq12_extreme_corner_stability() {
    ParametricEqConfig cfg{};
    cfg.enabled = true;
    cfg.bands[0] = EqBandConfig{true, EqBandType::Peaking, 20.0F, 24.0F, 18.0F, 1.0F};
    ResolvedParametricEq resolved{};
    require(resolve_parametric_eq(cfg, resolved) == EqErrorCode::None, "EQ-12 resolve failed");

    StereoEqState state{};
    for (int i = 0; i < 48000; ++i) {
        float l = (i == 0) ? 0.5F : 0.0F;
        float r = (i == 0) ? -0.5F : 0.0F;
        require(process_stereo_eq_frame(l, r, state, resolved) == EqErrorCode::None,
                "EQ-12 process failed");
        require(std::isfinite(l) && std::isfinite(r) && std::abs(l) < 100.0F,
                "EQ-12 unstable output");
    }
}

InstrumentManifest make_test_manifest(const std::size_t bus_count) {
    InstrumentManifest m{};
    m.schema_version = kCurrentManifestSchemaVersion;
    m.instrument.id = "eq-test";
    m.instrument.name = "EQ Test";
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
        std::filesystem::temp_directory_path() / "kestrel_dsp_eq_test_assets";
    std::filesystem::create_directories(tmp_dir);
    AudioBuffer buf(1U, 4096U);
    for (std::size_t i = 0U; i < 4096U; ++i) {
        buf.set_sample(0U, i,
            0.25F * std::sin(2.0F * std::numbers::pi_v<float> * 1000.0F * static_cast<float>(i) / 48000.0F));
    }
    const WavWriteResult wr = write_wav_float32_file(tmp_dir / "sine.wav", buf, 48000U);
    require(wr.ok(), "test wav write failed");

    static GlobalAudioMemoryBudget budget;
    SampleBankLoadResult res = load_sample_bank(m, tmp_dir, budget);
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    require(res.ok(), "load_sample_bank failed");
    require(res.bank->matches_manifest(m), "bank mismatch");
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

void test_bus_and_master_eq_integration_and_partition() {
    const InstrumentManifest m = make_test_manifest(1U);
    const SampleBank bank = make_test_bank(m);
    const MidiSequence midi = make_short_midi();

    OfflineRenderConfig cfg64{};
    cfg64.block_size = 64U;
    cfg64.max_tail_frames = 512U;
    cfg64.bus_config.enabled = true;
    cfg64.bus_config.buses.push_back(m.buses[0]);
    cfg64.bus_config.buses[0].eq.enabled = true;
    cfg64.bus_config.buses[0].eq.bands[0] = EqBandConfig{true, EqBandType::Peaking, 1000.0F, 6.0F, 2.0F, 1.0F};
    cfg64.bus_config.master_eq.enabled = true;
    cfg64.bus_config.master_eq.bands[0] = EqBandConfig{true, EqBandType::LowShelf, 250.0F, -3.0F, 0.70710677F, 1.0F};

    OfflineRenderConfig cfg128 = cfg64;
    cfg128.block_size = 128U;
    OfflineRenderConfig cfg512 = cfg64;
    cfg512.block_size = 512U;

    const OfflineRenderResult r64 = render_midi_to_buffer(m, bank, midi, cfg64);
    const OfflineRenderResult r128 = render_midi_to_buffer(m, bank, midi, cfg128);
    const OfflineRenderResult r512 = render_midi_to_buffer(m, bank, midi, cfg512);
    if (!r64.ok()) {
        throw std::runtime_error("Bus/Master EQ r64 render failed: " + r64.error.message);
    }
    if (!r128.ok() || !r512.ok()) {
        throw std::runtime_error("Bus/Master EQ r128/r512 render failed");
    }
    require(r64.buffer->frame_count() == r128.buffer->frame_count() &&
            r64.buffer->frame_count() == r512.buffer->frame_count(),
            "Block partition frame count mismatch");
    for (std::size_t ch = 0U; ch < 2U; ++ch) {
        const float* p64 = r64.buffer->channel_data(ch);
        const float* p128 = r128.buffer->channel_data(ch);
        const float* p512 = r512.buffer->channel_data(ch);
        for (std::size_t i = 0U; i < r64.buffer->frame_count(); ++i) {
            require(std::bit_cast<std::uint32_t>(p64[i]) ==
                    std::bit_cast<std::uint32_t>(p128[i]) &&
                    std::bit_cast<std::uint32_t>(p64[i]) ==
                    std::bit_cast<std::uint32_t>(p512[i]),
                    "INT-04 block partition invariance failed");
        }
    }

    // Master-only EQ (INT-09): empty buses + master_eq enabled vs baseline disabled
    OfflineRenderConfig master_base{};
    master_base.bus_config.enabled = true;
    const OfflineRenderResult r_master_base = render_midi_to_buffer(m, bank, midi, master_base);
    require(r_master_base.ok(), "INT-09 master baseline render failed");

    OfflineRenderConfig master_only = master_base;
    master_only.bus_config.master_eq.enabled = true;
    master_only.bus_config.master_eq.bands[0] = EqBandConfig{true, EqBandType::Peaking, 1000.0F, 6.0F, 1.0F, 1.0F};
    const OfflineRenderResult r_master_eq = render_midi_to_buffer(m, bank, midi, master_only);
    require(r_master_eq.ok(), "INT-09 master-only EQ render failed");
    require(r_master_eq.buffer->frame_count() >= r_master_base.buffer->frame_count(),
            "INT-09 master EQ frame count must be >= baseline (EQ tail)");

    const std::size_t common_frames = r_master_base.buffer->frame_count();
    double base_sq = 0.0;
    double eq_sq = 0.0;
    float max_abs_diff = 0.0F;
    for (std::size_t ch = 0U; ch < 2U; ++ch) {
        const float* pb = r_master_base.buffer->channel_data(ch);
        const float* pe = r_master_eq.buffer->channel_data(ch);
        for (std::size_t i = 0U; i < common_frames; ++i) {
            base_sq += static_cast<double>(pb[i]) * static_cast<double>(pb[i]);
            eq_sq += static_cast<double>(pe[i]) * static_cast<double>(pe[i]);
            max_abs_diff = std::max(max_abs_diff, std::abs(pe[i] - pb[i]));
        }
    }
    const double base_rms = std::sqrt(base_sq / static_cast<double>(common_frames * 2U));
    const double eq_rms = std::sqrt(eq_sq / static_cast<double>(common_frames * 2U));
    const double gain_diff_db = 20.0 * std::log10(eq_rms / std::max(base_rms, 1e-12));
    require(max_abs_diff > 0.05F, "INT-09 master EQ produced no measurable sample difference");
    require(gain_diff_db > 3.0, "INT-09 master +6 dB 1 kHz EQ boost not applied");
}

void test_rt_zero_alloc_and_atomic_rejection() {
    const InstrumentManifest m = make_test_manifest(2U);
    BusMixerConfig cfg{};
    cfg.enabled = true;
    cfg.buses = m.buses;
    cfg.group_filters.push_back(GroupFilterSetting{"g1", StaticFilterConfig{true, FilterMode::LowPass, 2000.0F, 0.70710677F}});
    cfg.buses[0].filter = StaticFilterConfig{true, FilterMode::HighPass, 120.0F, 0.70710677F};
    cfg.buses[0].eq.enabled = true;
    cfg.buses[0].eq.bands[0] = EqBandConfig{true, EqBandType::Peaking, 1000.0F, 6.0F, 2.0F, 1.0F};
    cfg.buses[1].muted = true;
    cfg.buses[1].eq.enabled = true;
    cfg.buses[1].eq.bands[0] = EqBandConfig{true, EqBandType::LowPass, 500.0F, 0.0F, 0.70710677F, 1.0F};
    cfg.master_eq.enabled = true;
    cfg.master_eq.bands[0] = EqBandConfig{true, EqBandType::HighPass, 80.0F, 0.0F, 0.70710677F, 1.0F};

    const BusRoutingPlanResult plan_res = build_bus_routing_plan(m, cfg);
    require(plan_res.ok(), "plan build failed");
    const BusRoutingPlan& plan = *plan_res.plan;

    BusMixerState state{};
    require(allocate_bus_mixer_state(plan, 8U, 64U, state).code == BusMixerErrorCode::None,
            "allocate_bus_mixer_state failed");

    std::vector<float> out_l(64U, 0.25F);
    std::vector<float> out_r(64U, -0.25F);

    // Zero-allocation RT check (INT-05) and prime all SVF + EQ states to non-zero finite values
    for (std::size_t f = 0U; f < 64U; ++f) {
        state.group_left[f] = 0.15F;
        state.group_right[f] = -0.15F;
        state.bus_left[f] = 0.1F;
        state.bus_right[f] = -0.1F;
    }
    {
        ScopedNoAllocations guard;
        const BusMixerErrorCode err = mix_and_process_buses(plan, state, out_l, out_r);
        require(err == BusMixerErrorCode::None, "RT mix_and_process_buses failed");
        const bool tail = has_pending_mixer_tail(plan, state);
        require(tail, "expected pending SVF/EQ tail");
    }
    require(g_allocation_count.load(std::memory_order_relaxed) == 0U, "RT allocation detected");

    auto verify_atomic_rejection = [&](const char* case_name, auto&& corrupt_fn, auto&& restore_fn) {
        corrupt_fn();
        const auto snap_group_l = snapshot_bytes(state.group_left);
        const auto snap_group_r = snapshot_bytes(state.group_right);
        const auto snap_bus_l = snapshot_bytes(state.bus_left);
        const auto snap_bus_r = snapshot_bytes(state.bus_right);
        const auto snap_out_l = snapshot_bytes(out_l);
        const auto snap_out_r = snapshot_bytes(out_r);
        const auto snap_group_svf = snapshot_bytes(state.group_states);
        const auto snap_bus_svf = snapshot_bytes(state.bus_states);
        const auto snap_bus_eq = snapshot_bytes(state.bus_eq_states);
        const auto snap_master_eq = snapshot_bytes(state.master_eq_state);

        {
            ScopedNoAllocations guard;
            const BusMixerErrorCode err = mix_and_process_buses(plan, state, out_l, out_r);
            require(err == BusMixerErrorCode::NonFiniteOutput, case_name);
        }
        require(g_allocation_count.load(std::memory_order_relaxed) == 0U,
                "INT-06 RT allocation on error");
        require(bytes_equal(state.group_left, snap_group_l) &&
                bytes_equal(state.group_right, snap_group_r) &&
                bytes_equal(state.bus_left, snap_bus_l) &&
                bytes_equal(state.bus_right, snap_bus_r) &&
                bytes_equal(out_l, snap_out_l) &&
                bytes_equal(out_r, snap_out_r) &&
                bytes_equal(state.group_states, snap_group_svf) &&
                bytes_equal(state.bus_states, snap_bus_svf) &&
                bytes_equal(state.bus_eq_states, snap_bus_eq) &&
                bytes_equal(state.master_eq_state, snap_master_eq),
                case_name);
        restore_fn();
    };

    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    const double nan_d = std::numeric_limits<double>::quiet_NaN();

    // 1. Non-finite group_left input
    const float saved_gl = state.group_left[10U];
    verify_atomic_rejection(
        "INT-06 group_left NaN",
        [&]() { state.group_left[10U] = nan_f; },
        [&]() { state.group_left[10U] = saved_gl; });

    // 2. Non-finite bus_left input
    const float saved_bl = state.bus_left[10U];
    verify_atomic_rejection(
        "INT-06 bus_left NaN",
        [&]() { state.bus_left[10U] = nan_f; },
        [&]() { state.bus_left[10U] = saved_bl; });

    // 3. Non-finite group_states
    const StereoFilterState saved_gs = state.group_states[0];
    verify_atomic_rejection(
        "INT-06 group_states NaN",
        [&]() { state.group_states[0].ch[0].ic1eq = nan_f; },
        [&]() { state.group_states[0] = saved_gs; });

    // 4. Non-finite bus_states
    const StereoFilterState saved_bs = state.bus_states[0];
    verify_atomic_rejection(
        "INT-06 bus_states NaN",
        [&]() { state.bus_states[0].ch[1].ic2eq = nan_f; },
        [&]() { state.bus_states[0] = saved_bs; });

    // 5. Non-finite bus_eq_states
    const StereoEqState saved_beq = state.bus_eq_states[0];
    verify_atomic_rejection(
        "INT-06 bus_eq_states NaN",
        [&]() { state.bus_eq_states[0].bands[0].ch[0].s1 = nan_d; },
        [&]() { state.bus_eq_states[0] = saved_beq; });

    // 6. Non-finite master_eq_state
    const StereoEqState saved_meq = state.master_eq_state[0];
    verify_atomic_rejection(
        "INT-06 master_eq_state NaN",
        [&]() { state.master_eq_state[0].bands[0].ch[0].s1 = nan_d; },
        [&]() { state.master_eq_state[0] = saved_meq; });
}

void test_eq_tail_lifecycle() {
    const InstrumentManifest m = make_test_manifest(1U);
    const SampleBank bank = make_test_bank(m);
    const MidiSequence midi = make_short_midi();

    OfflineRenderConfig base_cfg{};
    base_cfg.bus_config.enabled = true;

    OfflineRenderConfig eq_tail_cfg = base_cfg;
    eq_tail_cfg.bus_config.master_eq.enabled = true;
    eq_tail_cfg.bus_config.master_eq.bands[0] =
        EqBandConfig{true, EqBandType::Peaking, 1000.0F, 24.0F, 18.0F, 1.0F};

    const OfflineRenderResult base_res = render_midi_to_buffer(m, bank, midi, base_cfg);
    const OfflineRenderResult tail_res = render_midi_to_buffer(m, bank, midi, eq_tail_cfg);
    require(base_res.ok() && tail_res.ok(), "Tail test render failed");
    require(tail_res.report->tail_frames > base_res.report->tail_frames,
            "High-Q EQ must extend offline render tail");

    // Bounded by max_tail_frames
    eq_tail_cfg.max_tail_frames = 256U;
    const OfflineRenderResult bounded_res = render_midi_to_buffer(m, bank, midi, eq_tail_cfg);
    require(bounded_res.ok(), "Bounded tail render failed");
    require(bounded_res.report->tail_frames <= 256U, "Tail exceeded max_tail_frames");
}

void test_int10_disabled_bus_mixer_eq_rejection_and_legacy() {
    InstrumentManifest m = make_test_manifest(1U);
    const SampleBank bank = make_test_bank(m);
    const MidiSequence midi = make_short_midi();

    // Baseline legacy render (disabled BusMixerConfig, no EQ)
    OfflineRenderConfig legacy_cfg{};
    legacy_cfg.bus_config.enabled = false;
    const OfflineRenderResult legacy_res = render_midi_to_buffer(m, bank, midi, legacy_cfg);
    require(legacy_res.ok(), "INT-10 legacy render failed");

    // Enabled BusMixerConfig with neutral single bus & disabled EQ matches legacy 0-ULP
    OfflineRenderConfig neutral_cfg{};
    neutral_cfg.bus_config.enabled = true;
    const OfflineRenderResult neutral_res = render_midi_to_buffer(m, bank, midi, neutral_cfg);
    require(neutral_res.ok(), "INT-10 neutral render failed");
    require(legacy_res.buffer->frame_count() == neutral_res.buffer->frame_count(),
            "INT-10 legacy vs neutral size mismatch");
    for (std::size_t ch = 0U; ch < 2U; ++ch) {
        const float* p_leg = legacy_res.buffer->channel_data(ch);
        const float* p_neu = neutral_res.buffer->channel_data(ch);
        for (std::size_t i = 0U; i < legacy_res.buffer->frame_count(); ++i) {
            require(std::bit_cast<std::uint32_t>(p_leg[i]) ==
                    std::bit_cast<std::uint32_t>(p_neu[i]),
                    "INT-10 legacy 0-ULP guarantee broken");
        }
    }

    // Disabled BusMixerConfig + active master_eq -> InvalidConfig
    {
        BusMixerConfig cfg{};
        cfg.enabled = false;
        cfg.master_eq.enabled = true;
        const BusRoutingPlanResult res = build_bus_routing_plan(m, cfg);
        require(!res.ok() && res.error.code == BusMixerErrorCode::InvalidConfig,
                "INT-10 disabled BusMixer + master_eq must fail InvalidConfig");
    }

    // Disabled BusMixerConfig + active per-bus EQ in config.buses -> InvalidConfig
    {
        BusMixerConfig cfg{};
        cfg.enabled = false;
        cfg.buses = m.buses;
        cfg.buses[0].eq.enabled = true;
        const BusRoutingPlanResult res = build_bus_routing_plan(m, cfg);
        require(!res.ok() && res.error.code == BusMixerErrorCode::InvalidConfig,
                "INT-10 disabled BusMixer + config.buses EQ must fail InvalidConfig");
    }

    // Disabled BusMixerConfig + active per-bus EQ in manifest.buses -> InvalidConfig
    {
        InstrumentManifest m_eq = m;
        m_eq.buses[0].eq.enabled = true;
        BusMixerConfig cfg{};
        cfg.enabled = false;
        const BusRoutingPlanResult res = build_bus_routing_plan(m_eq, cfg);
        require(!res.ok() && res.error.code == BusMixerErrorCode::InvalidConfig,
                "INT-10 disabled BusMixer + manifest.buses EQ must fail InvalidConfig");
        const OfflineRenderResult ren = render_midi_to_buffer(m_eq, bank, midi, legacy_cfg);
        require(!ren.ok() && ren.error.code == RenderErrorCode::InvalidConfig,
                "INT-10 offline renderer must reject disabled BusMixer + manifest.buses EQ");
    }
}

} // namespace

int main() {
    try {
        test_eq01_peaking();
        test_eq02_low_shelf();
        test_eq03_high_shelf();
        test_eq04_high_pass();
        test_eq05_low_pass();
        test_eq06_four_band_cascade();
        test_eq07_stereo_isolation();
        test_eq08_zero_ulp_bypass();
        test_eq09_validation_and_coupled_shelf();
        test_eq10_denormal_flush();
        test_eq11_reset_state();
        test_eq12_extreme_corner_stability();
        test_bus_and_master_eq_integration_and_partition();
        test_rt_zero_alloc_and_atomic_rejection();
        test_eq_tail_lifecycle();
        test_int10_disabled_bus_mixer_eq_rejection_and_legacy();
        std::cout << "kestrel_dsp_eq_tests: all 16 tests PASSED\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_dsp_eq_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}
