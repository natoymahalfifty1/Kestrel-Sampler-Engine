#include "kestrel/bus_mixer.hpp"
#include "kestrel/convolution_ir.hpp"
#include "kestrel/instrument_manifest.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

std::shared_ptr<const kestrel::PreparedImpulseResponse> make_synthetic_ir(
    kestrel::ConvolutionIrRegistry& reg,
    const kestrel::IrChannelLayout layout,
    const double duration_sec) {
    const std::size_t frames = static_cast<std::size_t>(std::llround(duration_sec * 48000.0));
    std::uint16_t channels = 1U;
    if (layout == kestrel::IrChannelLayout::Stereo) channels = 2U;
    if (layout == kestrel::IrChannelLayout::TrueStereo4) channels = 4U;

    kestrel::ConvolutionIrSource src{};
    src.sample_rate = kestrel::kConvolutionSampleRate;
    src.channel_count = channels;
    src.layout = layout;
    src.interleaved_samples.assign(frames * channels, 0.0F);
    for (std::size_t f = 0U; f < frames; ++f) {
        const float env = std::exp(-5.0F * static_cast<float>(f) / static_cast<float>(frames));
        for (std::uint16_t c = 0U; c < channels; ++c) {
            const float phase = 0.037F * static_cast<float>(f) + 0.7F * static_cast<float>(c);
            src.interleaved_samples[f * channels + c] = 0.25F * env * std::cos(phase);
        }
    }
    src.interleaved_samples[0] = 0.5F;
    const auto res = kestrel::prepare_impulse_response(src, reg);
    if (!res.ok()) {
        std::cerr << "IR prep failed: " << res.message << "\n";
        std::exit(2);
    }
    return res.ir;
}

const char* layout_name(const kestrel::IrChannelLayout layout) {
    switch (layout) {
        case kestrel::IrChannelLayout::Mono: return "Mono";
        case kestrel::IrChannelLayout::Stereo: return "Stereo";
        case kestrel::IrChannelLayout::TrueStereo4: return "TrueStereo4";
    }
    return "Unknown";
}

struct BenchRow final {
    std::size_t returns{0U};
    std::string layout;
    double duration_s{0.0};
    std::size_t block_size{0U};
    std::size_t warmup_calls{0U};
    std::size_t measured_calls{0U};
    std::size_t hop_calls{0U};
    std::size_t non_hop_calls{0U};
    double avg_us{0.0};
    double worst_us{0.0};
    double hop_avg_us{0.0};
    double hop_worst_us{0.0};
    double non_hop_avg_us{0.0};
    double non_hop_worst_us{0.0};
    double midi_split_worst_us{0.0};
    double cold_hop_us{0.0};
    double checksum{0.0};
};

} // namespace

int main(int argc, char** argv) {
    std::filesystem::path csv_path = "dsp007_bench_results.csv";
    if (argc >= 2) {
        csv_path = argv[1];
    }

    // Cache-thrash buffer (64 MiB) used only for cold-cache measurement outside timed regions.
    std::vector<std::uint8_t> thrash(64ULL * 1024ULL * 1024ULL, 1U);
    volatile std::uint64_t thrash_sink = 0U;

    const std::array<std::size_t, 3> return_counts{1U, 4U, 7U};
    const std::array<kestrel::IrChannelLayout, 3> layouts{
        kestrel::IrChannelLayout::Mono,
        kestrel::IrChannelLayout::Stereo,
        kestrel::IrChannelLayout::TrueStereo4};
    const std::array<double, 3> durations{1.0, 2.5, 5.0};
    const std::array<std::size_t, 6> block_sizes{1U, 17U, 64U, 128U, 512U, 4096U};

    // Prepare the 9 unique IRs once outside all timed sections.
    kestrel::ConvolutionIrRegistry reg;
    std::vector<std::shared_ptr<const kestrel::PreparedImpulseResponse>> irs;
    for (const auto layout : layouts) {
        for (const double dur : durations) {
            irs.push_back(make_synthetic_ir(reg, layout, dur));
        }
    }

    kestrel::InstrumentManifest manifest{};
    manifest.instrument.id = "dsp007_bench";
    kestrel::GroupDefinition grp{};
    grp.id = "g0";
    grp.output_bus = "bus_1";
    manifest.groups.push_back(grp);
    manifest.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}});

    std::vector<BenchRow> rows;
    rows.reserve(162U);

    // Measure empty loop overhead baseline (clock read overhead)
    double clock_overhead_ns = 0.0;
    {
        constexpr int kClockIters = 1000;
        const auto t0 = Clock::now();
        for (int i = 0; i < kClockIters; ++i) {
            const auto a = Clock::now();
            const auto b = Clock::now();
            thrash_sink += static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
        }
        const auto t1 = Clock::now();
        clock_overhead_ns = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()) / kClockIters;
    }

    std::size_t ir_idx = 0U;
    for (const auto layout : layouts) {
        for (const double dur : durations) {
            const auto& ir = irs[ir_idx++];
            for (const std::size_t ret_count : return_counts) {
                kestrel::BusMixerConfig cfg{};
                cfg.enabled = true;
                for (std::size_t r = 0U; r < ret_count; ++r) {
                    kestrel::AuxBusDefinition aux{};
                    aux.processing.id = "aux_" + std::to_string(r);
                    aux.convolution.enabled = true;
                    aux.convolution.ir = ir;
                    cfg.aux_buses.push_back(aux);
                    cfg.aux_sends.push_back({"s_" + std::to_string(r), "bus_1", aux.processing.id, 0.0F,
                                             kestrel::SendTapPoint::PreFader, true});
                }
                const auto plan_res = kestrel::build_bus_routing_plan(manifest, cfg);
                if (!plan_res.ok()) {
                    std::cerr << "Plan failed: " << plan_res.error.message << "\n";
                    return 3;
                }

                for (const std::size_t bs : block_sizes) {
                    kestrel::BusMixerState state{};
                    const std::size_t alloc_bs = std::max<std::size_t>(bs, 512U);
                    const auto alloc_err = kestrel::allocate_bus_mixer_state(*plan_res.plan, 1U, alloc_bs, state);
                    if (alloc_err.code != kestrel::BusMixerErrorCode::None) {
                        std::cerr << "Alloc failed: " << alloc_err.message << "\n";
                        return 4;
                    }

                    std::vector<float> out_l(alloc_bs, 0.0F);
                    std::vector<float> out_r(alloc_bs, 0.0F);

                    // 1. Cold-cache hop observation: advance 511 frames, thrash 64 MiB cache, time 1-frame (or bs) hop crossing.
                    const std::size_t pre_hop = 511U;
                    state.bus_left[0] = 0.5F;
                    state.bus_right[0] = -0.25F;
                    if (kestrel::mix_and_process_buses(
                            *plan_res.plan, state,
                            std::span<float>(out_l.data(), pre_hop),
                            std::span<float>(out_r.data(), pre_hop)) != kestrel::BusMixerErrorCode::None) {
                        return 5;
                    }
                    std::uint64_t acc_thrash = 0U;
                    for (std::size_t k = 0U; k < thrash.size(); k += 64U) {
                        thrash[k] = static_cast<std::uint8_t>(thrash[k] + 1U);
                        acc_thrash += thrash[k];
                    }
                    thrash_sink += acc_thrash;

                    std::fill(state.bus_left.begin(), state.bus_left.begin() + static_cast<std::ptrdiff_t>(bs), 0.1F);
                    std::fill(state.bus_right.begin(), state.bus_right.begin() + static_cast<std::ptrdiff_t>(bs), -0.1F);
                    const auto cold_t0 = Clock::now();
                    const auto cold_err = kestrel::mix_and_process_buses(
                        *plan_res.plan, state,
                        std::span<float>(out_l.data(), bs),
                        std::span<float>(out_r.data(), bs));
                    const auto cold_t1 = Clock::now();
                    if (cold_err != kestrel::BusMixerErrorCode::None) {
                        return 6;
                    }
                    const double cold_hop_us = static_cast<double>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(cold_t1 - cold_t0).count()) / 1000.0;

                    // 2. Warm-up pass (at least 1024 frames)
                    const std::size_t warmup_calls = std::max<std::size_t>(4U, (1024U + bs - 1U) / bs);
                    for (std::size_t w = 0U; w < warmup_calls; ++w) {
                        state.bus_left[0] = 0.25F;
                        state.bus_right[0] = 0.25F;
                        if (kestrel::mix_and_process_buses(
                                *plan_res.plan, state,
                                std::span<float>(out_l.data(), bs),
                                std::span<float>(out_r.data(), bs)) != kestrel::BusMixerErrorCode::None) {
                            return 7;
                        }
                    }

                    // 3. Steady-state warm-cache measurement pass (at least 16 calls and >= 1024 frames -> >= 2 hops)
                    const std::size_t meas_calls = std::max<std::size_t>(16U, (1024U + bs - 1U) / bs);
                    double total_ns = 0.0;
                    double worst_ns = 0.0;
                    double hop_total_ns = 0.0;
                    double hop_worst_ns = 0.0;
                    double non_hop_total_ns = 0.0;
                    double non_hop_worst_ns = 0.0;
                    std::size_t hop_calls = 0U;
                    std::size_t non_hop_calls = 0U;
                    double checksum = 0.0;

                    for (std::size_t c = 0U; c < meas_calls; ++c) {
                        const std::size_t fifo_before = state.aux_convolver_states[0].metadata.fifo_pos;
                        const bool hits_hop = (fifo_before + bs) >= kestrel::kConvolutionPartitionSize;
                        state.bus_left[0] = 0.2F;
                        state.bus_right[0] = -0.2F;

                        const auto t0 = Clock::now();
                        const auto err = kestrel::mix_and_process_buses(
                            *plan_res.plan, state,
                            std::span<float>(out_l.data(), bs),
                            std::span<float>(out_r.data(), bs));
                        const auto t1 = Clock::now();
                        if (err != kestrel::BusMixerErrorCode::None) {
                            return 8;
                        }

                        const double dt_ns = static_cast<double>(
                            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
                        total_ns += dt_ns;
                        worst_ns = std::max(worst_ns, dt_ns);
                        if (hits_hop) {
                            ++hop_calls;
                            hop_total_ns += dt_ns;
                            hop_worst_ns = std::max(hop_worst_ns, dt_ns);
                        } else {
                            ++non_hop_calls;
                            non_hop_total_ns += dt_ns;
                            non_hop_worst_ns = std::max(non_hop_worst_ns, dt_ns);
                        }
                        checksum += static_cast<double>(out_l[0]) + static_cast<double>(out_r[bs - 1U]);
                    }

                    // 4. MIDI-event-split chunk worst-case (align to hop boundary, split into 17 + (512-17) + 31)
                    const std::size_t rem_to_512 = kestrel::kConvolutionPartitionSize -
                        state.aux_convolver_states[0].metadata.fifo_pos;
                    if (rem_to_512 > 0U && rem_to_512 < kestrel::kConvolutionPartitionSize) {
                        (void)kestrel::mix_and_process_buses(
                            *plan_res.plan, state,
                            std::span<float>(out_l.data(), rem_to_512),
                            std::span<float>(out_r.data(), rem_to_512));
                    }
                    double midi_split_worst_ns = 0.0;
                    const std::array<std::size_t, 3> split_chunks{17U, kestrel::kConvolutionPartitionSize - 17U, 31U};
                    for (int rep = 0; rep < 3; ++rep) {
                        for (const std::size_t sc : split_chunks) {
                            state.bus_left[0] = 0.15F;
                            const auto t0 = Clock::now();
                            if (kestrel::mix_and_process_buses(
                                    *plan_res.plan, state,
                                    std::span<float>(out_l.data(), sc),
                                    std::span<float>(out_r.data(), sc)) != kestrel::BusMixerErrorCode::None) {
                                return 9;
                            }
                            const auto t1 = Clock::now();
                            const double dt_ns = static_cast<double>(
                                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
                            midi_split_worst_ns = std::max(midi_split_worst_ns, dt_ns);
                        }
                    }

                    if (!std::isfinite(checksum)) {
                        return 10;
                    }

                    BenchRow row{};
                    row.returns = ret_count;
                    row.layout = layout_name(layout);
                    row.duration_s = dur;
                    row.block_size = bs;
                    row.warmup_calls = warmup_calls;
                    row.measured_calls = meas_calls;
                    row.hop_calls = hop_calls;
                    row.non_hop_calls = non_hop_calls;
                    row.avg_us = (total_ns / static_cast<double>(meas_calls)) / 1000.0;
                    row.worst_us = worst_ns / 1000.0;
                    row.hop_avg_us = hop_calls > 0U ? (hop_total_ns / static_cast<double>(hop_calls)) / 1000.0 : 0.0;
                    row.hop_worst_us = hop_worst_ns / 1000.0;
                    row.non_hop_avg_us = non_hop_calls > 0U ? (non_hop_total_ns / static_cast<double>(non_hop_calls)) / 1000.0 : 0.0;
                    row.non_hop_worst_us = non_hop_worst_ns / 1000.0;
                    row.midi_split_worst_us = midi_split_worst_ns / 1000.0;
                    row.cold_hop_us = cold_hop_us;
                    row.checksum = checksum;
                    rows.push_back(row);
                }
            }
        }
    }

    std::ofstream ofs(csv_path, std::ios::trunc);
    if (!ofs.good()) {
        std::cerr << "Cannot write CSV: " << csv_path << "\n";
        return 11;
    }
    ofs << "returns,layout,duration_s,block_size,warmup_calls,measured_calls,hop_calls,non_hop_calls,"
        << "avg_us,worst_us,hop_avg_us,hop_worst_us,non_hop_avg_us,non_hop_worst_us,"
        << "midi_split_worst_us,cold_hop_us,checksum\n";
    ofs << std::fixed << std::setprecision(3);
    for (const auto& r : rows) {
        ofs << r.returns << "," << r.layout << "," << r.duration_s << "," << r.block_size << ","
            << r.warmup_calls << "," << r.measured_calls << "," << r.hop_calls << "," << r.non_hop_calls << ","
            << r.avg_us << "," << r.worst_us << "," << r.hop_avg_us << "," << r.hop_worst_us << ","
            << r.non_hop_avg_us << "," << r.non_hop_worst_us << "," << r.midi_split_worst_us << ","
            << r.cold_hop_us << "," << std::setprecision(6) << r.checksum << std::setprecision(3) << "\n";
    }

    std::cout << "dsp007_bench complete: " << rows.size() << " configs written to " << csv_path
              << " (clock_overhead_ns=" << clock_overhead_ns << ", thrash_sink=" << thrash_sink << ")\n";
    return 0;
}
