#include "kestrel/bus_mixer.hpp"
#include "kestrel/filter_svf.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sample_cursor.hpp"
#include "kestrel/voice_engine.hpp"
#include "kestrel/wav_writer.hpp"
#include "kestrel/zone_selector.hpp"

#include <algorithm>
#include <array>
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

constexpr std::size_t kSampleRate = 48000U;
constexpr std::size_t kTotalFrames = 96000U; // 2.0 s

void write_wav(
    const std::filesystem::path& path,
    const std::uint16_t channels,
    const std::size_t frames) {
    kestrel::AudioBuffer buf(channels, frames);
    for (std::size_t f = 0U; f < frames; ++f) {
        const float v = 0.2F * static_cast<float>(
            std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(f) / 48000.0));
        for (std::uint16_t c = 0U; c < channels; ++c) {
            buf.set_sample(c, f, v);
        }
    }
    (void)kestrel::write_wav_float32_file(path, buf, 48000U);
}

enum class BenchMode : std::uint8_t {
    AllDisabled = 0,
    GroupOnly = 1,
    BusOnly = 2,
    Combined = 3,
};

const char* mode_name(const BenchMode m) {
    switch (m) {
        case BenchMode::AllDisabled: return "all_disabled";
        case BenchMode::GroupOnly: return "group_only";
        case BenchMode::BusOnly: return "bus_only";
        case BenchMode::Combined: return "combined";
    }
    return "unknown";
}

} // namespace

int main() {
    const std::filesystem::path tmp_dir = std::filesystem::temp_directory_path() / "kestrel_bus_bench";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);
    write_wav(tmp_dir / "mono.wav", 1U, 4096U);
    write_wav(tmp_dir / "stereo.wav", 2U, 4096U);

    const std::filesystem::path csv_path =
        "dsp004_bench_results.csv";
    std::ofstream csv(csv_path, std::ios::trunc);
    csv << "voices,groups,buses,block_size,channels,mode,active_voices_verified,median_ns_per_frame_per_voice,median_rtf\n";

    volatile double sink = 0.0;
    std::size_t row_count = 0U;
    for (const std::size_t voices : {std::size_t{1U}, std::size_t{16U}, std::size_t{64U}}) {
        for (const std::size_t groups : {std::size_t{1U}, std::size_t{8U}, std::size_t{64U}, std::size_t{256U}}) {
            for (const std::size_t buses : {std::size_t{1U}, std::size_t{4U}, std::size_t{8U}}) {
                for (const std::uint16_t channels : {std::uint16_t{1U}, std::uint16_t{2U}}) {
                    kestrel::InstrumentManifest m{};
                    m.instrument.id = "bench";
                    m.instrument.name = "Bench";
                    for (std::size_t g = 0U; g < groups; ++g) {
                        kestrel::GroupDefinition gd{};
                        gd.id = "g_" + std::to_string(g);
                        gd.output_bus = "bus_" + std::to_string((g % buses) + 1U);
                        m.groups.push_back(gd);
                    }
                    for (std::size_t v = 0U; v < voices; ++v) {
                        kestrel::ZoneDefinition z{};
                        z.id = "z_" + std::to_string(v);
                        z.group_id = "g_" + std::to_string(v % groups);
                        z.sample_path = (channels == 1U) ? "mono.wav" : "stereo.wav";
                        z.sample_rate = 48000U;
                        z.channel_count = channels;
                        z.frame_count = 4096U;
                        z.sample_end = 4096U;
                        z.loop.enabled = true;
                        z.loop.start_frame = 0U;
                        z.loop.end_frame = 4096U;
                        z.key_low = static_cast<std::uint8_t>(v);
                        z.key_high = static_cast<std::uint8_t>(v);
                        z.root_key = static_cast<std::uint8_t>(v);
                        z.velocity_low = 1U;
                        z.velocity_high = 127U;
                        m.zones.push_back(z);
                    }
                    const auto bank_res = kestrel::load_sample_bank(m, tmp_dir);
                    const auto sel_res = kestrel::ZoneSelector::create_bounded(m);
                    if (!bank_res.ok() || !sel_res.ok()) {
                        std::cerr << "Setup failed\n";
                        return 1;
                    }

                    for (const std::size_t block_size : {std::size_t{64U}, std::size_t{128U}, std::size_t{512U}}) {
                        for (const BenchMode mode : {BenchMode::AllDisabled, BenchMode::GroupOnly, BenchMode::BusOnly, BenchMode::Combined}) {
                            kestrel::BusMixerConfig cfg{};
                            cfg.enabled = true;
                            const bool gf_on = (mode == BenchMode::GroupOnly || mode == BenchMode::Combined);
                            const bool bf_on = (mode == BenchMode::BusOnly || mode == BenchMode::Combined);
                            for (std::size_t b = 0U; b < buses; ++b) {
                                cfg.buses.push_back(kestrel::BusDefinition{
                                    "bus_" + std::to_string(b + 1U),
                                    0.0F,
                                    (b == 0U && buses == 1U && mode == BenchMode::AllDisabled) ? -0.1F : 0.0F,
                                    false,
                                    {bf_on, kestrel::FilterMode::LowPass, 2000.0F, 0.70710677F}});
                            }
                            if (gf_on) {
                                for (std::size_t g = 0U; g < groups; ++g) {
                                    cfg.group_filters.push_back(kestrel::GroupFilterSetting{
                                        "g_" + std::to_string(g),
                                        {true, kestrel::FilterMode::LowPass, 1500.0F, 0.70710677F}});
                                }
                            }

                            const auto plan_res = kestrel::build_bus_routing_plan(m, cfg);
                            if (!plan_res.ok() || plan_res.plan->use_legacy_fast_path) {
                                std::cerr << "Plan error or unexpected fast path\n";
                                return 1;
                            }
                            kestrel::BusMixerState st;
                            if (kestrel::allocate_bus_mixer_state(*plan_res.plan, voices, block_size, st).code != kestrel::BusMixerErrorCode::None) {
                                std::cerr << "Alloc error\n";
                                return 1;
                            }

                            std::array<double, 5> trials_ns{};
                            for (int trial = -1; trial < 5; ++trial) {
                                auto eng_res = kestrel::VoiceEngine::create({48000.0, voices});
                                auto& engine = *eng_res.engine;
                                for (std::size_t v = 0U; v < voices; ++v) {
                                    const auto on_res = engine.note_on(*sel_res.selector, 0U, static_cast<std::uint8_t>(v), 127U);
                                    if (on_res.status != kestrel::VoiceEventStatus::Ok) {
                                        std::cerr << "note_on failed\n";
                                        return 1;
                                    }
                                }
                                if (engine.active_voice_count() != voices) {
                                    std::cerr << "active_voice_count mismatch before render: " << engine.active_voice_count() << " vs " << voices << '\n';
                                    return 1;
                                }
                                std::vector<kestrel::SampleCursor> cursors(voices);
                                std::vector<float> env(block_size, 0.0F), ol(block_size, 0.0F), or_(block_size, 0.0F);
                                std::fill(st.voice_routing.begin(), st.voice_routing.end(), kestrel::VoiceRoutingState{});
                                std::fill(st.group_states.begin(), st.group_states.end(), kestrel::StereoFilterState{});
                                std::fill(st.bus_states.begin(), st.bus_states.end(), kestrel::StereoFilterState{});

                                const auto t0 = std::chrono::steady_clock::now();
                                for (std::size_t f = 0U; f < kTotalFrames; f += block_size) {
                                    const std::size_t chunk = std::min(block_size, kTotalFrames - f);
                                    const auto pb_err = kestrel::render_active_voices_routed(
                                            engine, *bank_res.bank, cursors,
                                            std::span<float>(env.data(), chunk),
                                            *plan_res.plan, st, chunk);
                                    if (pb_err != kestrel::PlaybackErrorCode::None) {
                                        std::cerr << "render_active_voices_routed failed: code=" << static_cast<int>(pb_err)
                                                  << " voices=" << voices << " groups=" << groups
                                                  << " buses=" << buses << " mode=" << mode_name(mode) << '\n';
                                        return 1;
                                    }
                                    if (kestrel::mix_and_process_buses(
                                            *plan_res.plan, st,
                                            std::span<float>(ol.data(), chunk),
                                            std::span<float>(or_.data(), chunk)) != kestrel::BusMixerErrorCode::None) {
                                        std::cerr << "mix_and_process_buses failed\n";
                                        return 1;
                                    }
                                    sink += static_cast<double>(ol[0]) + static_cast<double>(or_[0]);
                                }
                                const auto t1 = std::chrono::steady_clock::now();
                                if (engine.active_voice_count() != voices) {
                                    std::cerr << "active_voice_count mismatch after render: " << engine.active_voice_count() << " vs " << voices << '\n';
                                    return 1;
                                }
                                const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
                                if (trial >= 0) {
                                    trials_ns[static_cast<std::size_t>(trial)] = ns;
                                }
                            }
                            std::sort(trials_ns.begin(), trials_ns.end());
                            const double med_ns = trials_ns[2];
                            const double ns_per_fv = med_ns / (static_cast<double>(kTotalFrames) * static_cast<double>(voices));
                            const double rtf = med_ns / 2.0e9;
                            csv << voices << ',' << groups << ',' << buses << ',' << block_size << ','
                                << (channels == 1U ? "mono" : "stereo") << ',' << mode_name(mode) << ','
                                << voices << ','
                                << std::fixed << std::setprecision(4) << ns_per_fv << ','
                                << std::setprecision(6) << rtf << '\n';
                            ++row_count;
                        }
                    }
                }
            }
        }
    }
    std::filesystem::remove_all(tmp_dir);
    std::cout << "bus_bench completed " << row_count << " rows (sink=" << sink << ") -> " << csv_path.string() << '\n';
    return 0;
}

