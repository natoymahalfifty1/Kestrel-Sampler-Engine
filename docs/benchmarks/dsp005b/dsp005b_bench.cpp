#include "kestrel/bus_mixer.hpp"
#include "kestrel/dsp_compressor.hpp"
#include "kestrel/dsp_eq.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sample_cursor.hpp"
#include "kestrel/voice_engine.hpp"
#include "kestrel/wav_writer.hpp"
#include "kestrel/zone_selector.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <string>
#include <vector>

namespace {

using namespace kestrel;

constexpr std::size_t kSampleRate = 48000U;
constexpr std::size_t kTotalFrames = 96000U; // 2.0 s per trial

void write_stereo_wav(const std::filesystem::path& path, const std::size_t frames) {
    AudioBuffer buf(2U, frames);
    for (std::size_t f = 0U; f < frames; ++f) {
        const float v = 0.25F * static_cast<float>(
            std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(f) / 48000.0));
        buf.set_sample(0U, f, v);
        buf.set_sample(1U, f, v);
    }
    (void)write_wav_float32_file(path, buf, 48000U);
}

ParametricEqConfig make_eq_config(const std::size_t eq_bands) {
    ParametricEqConfig eq{};
    if (eq_bands == 0U) {
        return eq;
    }
    eq.enabled = true;
    eq.bands[0] = EqBandConfig{true, EqBandType::HighPass, 80.0F, 0.0F, 0.70710677F, 1.0F};
    eq.bands[1] = EqBandConfig{true, EqBandType::LowShelf, 200.0F, 2.5F, 0.70710677F, 1.0F};
    eq.bands[2] = EqBandConfig{true, EqBandType::Peaking, 1500.0F, -3.0F, 1.2F, 1.0F};
    eq.bands[3] = EqBandConfig{true, EqBandType::HighShelf, 6000.0F, 2.0F, 0.70710677F, 1.0F};
    return eq;
}

CompressorConfig make_comp_config(const bool enabled) {
    CompressorConfig c{};
    c.enabled = enabled;
    c.threshold_db = -18.0F;
    c.ratio = 4.0F;
    c.attack_ms = 5.0F;
    c.release_ms = 80.0F;
    c.knee_width_db = 6.0F;
    c.makeup_gain_db = 1.5F;
    return c;
}

struct BenchResult final {
    double median_ns_per_frame_voice{0.0};
    double median_rtf{0.0};
};

BenchResult run_case(
    const std::size_t block_size,
    const std::size_t active_voices,
    const std::size_t bus_count,
    const std::size_t eq_bands,
    const bool comp_on,
    const std::filesystem::path& asset_dir) {
    InstrumentManifest m{};
    m.schema_version = kCurrentManifestSchemaVersion;
    m.instrument.id = "bench";
    m.instrument.name = "Bench";
    m.asset_policy.require_relative_paths = true;

    for (std::size_t b = 0U; b < bus_count; ++b) {
        GroupDefinition g{};
        g.id = "g_" + std::to_string(b);
        g.name = g.id;
        g.output_bus = "bus_" + std::to_string(b + 1U);
        m.groups.push_back(g);

        ZoneDefinition z{};
        z.id = "z_" + std::to_string(b);
        z.group_id = g.id;
        z.sample_path = "stereo.wav";
        z.key_low = static_cast<std::uint8_t>(b);
        z.key_high = static_cast<std::uint8_t>(b);
        z.root_key = static_cast<std::uint8_t>(b);
        z.velocity_low = 1;
        z.velocity_high = 127;
        z.sample_rate = 48000U;
        z.channel_count = std::uint16_t{2U};
        z.frame_count = 48000U * 4U;
        z.sample_end = 48000U * 4U;
        z.loop.enabled = true;
        z.loop.start_frame = 0U;
        z.loop.end_frame = 48000U * 4U;
        m.zones.push_back(z);

        BusDefinition bus{};
        bus.id = g.output_bus;
        bus.eq = make_eq_config(eq_bands);
        bus.compressor = make_comp_config(comp_on);
        m.buses.push_back(bus);
    }

    const auto bank_res = load_sample_bank(m, asset_dir);
    if (!bank_res.ok()) {
        throw std::runtime_error("load_sample_bank failed: " + bank_res.error.message);
    }
    const auto sel_res = ZoneSelector::create_bounded(m);
    if (!sel_res.ok()) {
        throw std::runtime_error("ZoneSelector::create_bounded failed: " + sel_res.error.message);
    }
    VoiceEngineConfig vcfg{};
    vcfg.max_voices = 64U;

    BusMixerConfig bcfg{};
    bcfg.enabled = true;
    bcfg.buses = m.buses;
    bcfg.master_eq = make_eq_config(eq_bands);
    bcfg.master_compressor = make_comp_config(comp_on);

    const auto plan_res = build_bus_routing_plan(m, bcfg);
    if (!plan_res.ok()) {
        throw std::runtime_error("build_bus_routing_plan failed: " + plan_res.error.message);
    }
    const BusRoutingPlan& plan = *plan_res.plan;

    auto run_one_trial = [&]() -> double {
        auto eng_res = VoiceEngine::create(vcfg);
        if (!eng_res.ok()) {
            throw std::runtime_error("VoiceEngine::create failed: " + eng_res.error.message);
        }
        BusMixerState mstate{};
        const BusMixerError alloc_err = allocate_bus_mixer_state(plan, 64U, block_size, mstate);
        if (alloc_err.code != BusMixerErrorCode::None) {
            throw std::runtime_error("allocate_bus_mixer_state failed: " + alloc_err.message);
        }
        std::vector<SampleCursor> cursors(64U);
        std::vector<float> env(block_size, 0.0F);
        std::vector<float> out_l(block_size, 0.0F);
        std::vector<float> out_r(block_size, 0.0F);

        for (std::size_t v = 0U; v < active_voices; ++v) {
            const std::uint8_t key = static_cast<std::uint8_t>(v % bus_count);
            const NoteOnResult note_res = eng_res.engine->note_on(*sel_res.selector, 0U, key, 100U);
            if (note_res.status != VoiceEventStatus::Ok) {
                throw std::runtime_error("note_on failed");
            }
        }
        if (eng_res.engine->active_voice_count() != active_voices) {
            throw std::runtime_error("active_voice_count mismatch");
        }
        float max_abs_out = 0.0F;
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t pos = 0U; pos < kTotalFrames; pos += block_size) {
            const std::size_t chunk = std::min(block_size, kTotalFrames - pos);
            if (plan.use_legacy_fast_path) {
                const PlaybackErrorCode pb_err = render_active_voices_block(
                    *eng_res.engine, *bank_res.bank, cursors,
                    std::span<float>(env.data(), chunk),
                    std::span<float>(out_l.data(), chunk),
                    std::span<float>(out_r.data(), chunk));
                if (pb_err != PlaybackErrorCode::None) {
                    throw std::runtime_error("render_active_voices_block failed");
                }
            } else {
                const PlaybackErrorCode pb_err = render_active_voices_routed(
                    *eng_res.engine, *bank_res.bank, cursors,
                    std::span<float>(env.data(), chunk),
                    plan, mstate, chunk);
                if (pb_err != PlaybackErrorCode::None) {
                    throw std::runtime_error("render_active_voices_routed failed");
                }
                const BusMixerErrorCode mix_err = mix_and_process_buses(
                    plan, mstate,
                    std::span<float>(out_l.data(), chunk),
                    std::span<float>(out_r.data(), chunk));
                if (mix_err != BusMixerErrorCode::None) {
                    throw std::runtime_error("mix_and_process_buses failed");
                }
            }
            for (std::size_t f = 0U; f < chunk; ++f) {
                if (!std::isfinite(out_l[f]) || !std::isfinite(out_r[f])) {
                    throw std::runtime_error("non-finite benchmark output");
                }
                max_abs_out = std::max(max_abs_out, std::max(std::abs(out_l[f]), std::abs(out_r[f])));
            }
        }
        const auto t1 = std::chrono::steady_clock::now();
        if (max_abs_out <= 1e-4F) {
            throw std::runtime_error("benchmark output unexpectedly silent");
        }
        return std::chrono::duration<double>(t1 - t0).count();
    };

    // 1 warmup + 5 timed trials
    (void)run_one_trial();
    std::vector<double> secs(5U, 0.0);
    for (std::size_t t = 0U; t < 5U; ++t) {
        secs[t] = run_one_trial();
    }
    std::sort(secs.begin(), secs.end());
    const double med_s = secs[2U];
    const double real_s = static_cast<double>(kTotalFrames) / static_cast<double>(kSampleRate);
    BenchResult res{};
    res.median_rtf = med_s / real_s;
    res.median_ns_per_frame_voice =
        (med_s * 1e9) / (static_cast<double>(kTotalFrames) * static_cast<double>(active_voices));
    return res;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const std::filesystem::path csv_path =
            (argc >= 2) ? std::filesystem::path(argv[1]) : std::filesystem::path("dsp005b_bench_results.csv");
        const std::filesystem::path asset_dir =
            std::filesystem::temp_directory_path() / "kse_dsp005b_bench_assets";
        std::filesystem::create_directories(asset_dir);
        write_stereo_wav(asset_dir / "stereo.wav", 48000U * 4U);

        std::ofstream csv(csv_path, std::ios::trunc);
        csv << "block_size,active_voices,bus_count,eq_bands,compressor,is_max_config,median_ns_per_frame_voice,median_rtf\n";

        const std::size_t blocks[] = {64U, 128U, 512U};
        const std::size_t voices[] = {1U, 16U, 64U};
        const std::size_t buses[] = {1U, 4U, 8U};
        const std::size_t eqs[] = {0U, 4U};
        const bool comps[] = {false, true};

        double worst_rtf = 0.0;
        std::size_t count = 0U;
        for (const std::size_t bs : blocks) {
            for (const std::size_t av : voices) {
                for (const std::size_t bc : buses) {
                    for (const std::size_t eq : eqs) {
                        for (const bool cp : comps) {
                            const bool is_max = (av == 64U && bc == 8U && eq == 4U && cp);
                            const BenchResult r = run_case(bs, av, bc, eq, cp, asset_dir);
                            worst_rtf = std::max(worst_rtf, r.median_rtf);
                            ++count;
                            csv << bs << "," << av << "," << bc << "," << eq << ","
                                << (cp ? "on" : "off") << "," << (is_max ? "true" : "false") << ","
                                << std::fixed << std::setprecision(3) << r.median_ns_per_frame_voice << ","
                                << std::setprecision(5) << r.median_rtf << "\n";
                        }
                    }
                }
            }
        }

        std::error_code ec;
        std::filesystem::remove_all(asset_dir, ec);
        std::cout << "dsp005b_bench: " << count << " configurations completed, worst_rtf="
                  << std::fixed << std::setprecision(5) << worst_rtf << "\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "dsp005b_bench FAILED: " << ex.what() << "\n";
        return 1;
    }
}
