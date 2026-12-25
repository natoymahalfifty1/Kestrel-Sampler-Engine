#include "kestrel/bus_mixer.hpp"
#include "kestrel/convolution_ir.hpp"
#include "kestrel/instrument_manifest.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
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

std::string fmt_opt_us(const std::size_t count, const double value_us) {
    if (count == 0U) {
        return "NA";
    }
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3) << value_us;
    return oss.str();
}

struct BenchRow final {
    std::size_t returns{0U};
    std::string layout;
    double duration_s{0.0};
    std::size_t block_size{0U};
    std::size_t warmup_calls{0U};
    std::size_t measured_calls{0U};
    std::size_t non_hop_calls{0U};
    std::size_t single_hop_calls{0U};
    std::size_t multi_hop_calls{0U};
    std::size_t total_hop_events{0U};
    double avg_us{0.0};
    double obs_max_us{0.0};
    double non_hop_avg_us{0.0};
    double non_hop_max_us{0.0};
    double single_hop_avg_us{0.0};
    double single_hop_max_us{0.0};
    double multi_hop_avg_us{0.0};
    double multi_hop_max_us{0.0};
    double max_split_chunk_us{0.0};
    double split_seq_total_avg_us{0.0};
    double split_seq_total_max_us{0.0};
    std::size_t cold_call_hops{0U};
    double cold_call_us{0.0};
    double energy_sum{0.0};
    std::uint64_t output_hash{0U};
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

                    // 1. Cold-cache hop observation: advance 511 frames, thrash 64 MiB cache, time hop-crossing call.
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
                    const double cold_call_us = static_cast<double>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(cold_t1 - cold_t0).count()) / 1000.0;
                    const std::size_t cold_call_hops = (pre_hop + bs) / kestrel::kConvolutionPartitionSize;

                    // 2. Warm-up pass (>= 2048 frames, >= 8 calls)
                    const std::size_t warmup_calls = std::max<std::size_t>(8U, (2048U + bs - 1U) / bs);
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

                    // 3. Steady-state warm-cache measurement pass (>= 64 calls and >= 16384 frames -> >= 32 hops)
                    const std::size_t meas_calls = std::max<std::size_t>(64U, (16384U + bs - 1U) / bs);
                    double total_ns = 0.0;
                    double obs_max_ns = 0.0;
                    double non_hop_total_ns = 0.0;
                    double non_hop_max_ns = 0.0;
                    double single_hop_total_ns = 0.0;
                    double single_hop_max_ns = 0.0;
                    double multi_hop_total_ns = 0.0;
                    double multi_hop_max_ns = 0.0;
                    std::size_t non_hop_calls = 0U;
                    std::size_t single_hop_calls = 0U;
                    std::size_t multi_hop_calls = 0U;
                    std::size_t total_hop_events = 0U;
                    double energy_sum = 0.0;
                    std::uint64_t output_hash = 14695981039346656037ULL;

                    for (std::size_t c = 0U; c < meas_calls; ++c) {
                        const std::size_t fifo_before = state.aux_convolver_states[0].metadata.fifo_pos;
                        const std::size_t hops_in_call = (fifo_before + bs) / kestrel::kConvolutionPartitionSize;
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
                        obs_max_ns = std::max(obs_max_ns, dt_ns);
                        total_hop_events += hops_in_call;
                        if (hops_in_call == 0U) {
                            ++non_hop_calls;
                            non_hop_total_ns += dt_ns;
                            non_hop_max_ns = std::max(non_hop_max_ns, dt_ns);
                        } else if (hops_in_call == 1U) {
                            ++single_hop_calls;
                            single_hop_total_ns += dt_ns;
                            single_hop_max_ns = std::max(single_hop_max_ns, dt_ns);
                        } else {
                            ++multi_hop_calls;
                            multi_hop_total_ns += dt_ns;
                            multi_hop_max_ns = std::max(multi_hop_max_ns, dt_ns);
                        }

                        // Deterministic full-buffer output consumption outside timed region
                        for (std::size_t f = 0U; f < bs; ++f) {
                            const float l = out_l[f];
                            const float r = out_r[f];
                            energy_sum += static_cast<double>(l) * static_cast<double>(l) +
                                          static_cast<double>(r) * static_cast<double>(r);
                            output_hash ^= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(l));
                            output_hash *= 1099511628211ULL;
                            output_hash ^= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(r));
                            output_hash *= 1099511628211ULL;
                        }
                    }

                    // 4. MIDI-event-split sequence (align to fifo_pos == 0, then 17 + 495 + 31; chunk 495 crosses hop boundary)
                    const std::size_t rem_to_512 = (kestrel::kConvolutionPartitionSize -
                        state.aux_convolver_states[0].metadata.fifo_pos) % kestrel::kConvolutionPartitionSize;
                    if (rem_to_512 > 0U) {
                        if (kestrel::mix_and_process_buses(
                                *plan_res.plan, state,
                                std::span<float>(out_l.data(), rem_to_512),
                                std::span<float>(out_r.data(), rem_to_512)) != kestrel::BusMixerErrorCode::None) {
                            return 9;
                        }
                    }
                    double max_split_chunk_ns = 0.0;
                    double split_seq_total_ns = 0.0;
                    double split_seq_max_ns = 0.0;
                    constexpr int kSplitReps = 8;
                    const std::array<std::size_t, 3> split_chunks{17U, kestrel::kConvolutionPartitionSize - 17U, 31U};
                    for (int rep = 0; rep < kSplitReps; ++rep) {
                        const std::size_t rem_rep = (kestrel::kConvolutionPartitionSize -
                            state.aux_convolver_states[0].metadata.fifo_pos) % kestrel::kConvolutionPartitionSize;
                        if (rem_rep > 0U) {
                            (void)kestrel::mix_and_process_buses(
                                *plan_res.plan, state,
                                std::span<float>(out_l.data(), rem_rep),
                                std::span<float>(out_r.data(), rem_rep));
                        }
                        double seq_ns = 0.0;
                        for (const std::size_t sc : split_chunks) {
                            state.bus_left[0] = 0.15F;
                            const auto t0 = Clock::now();
                            if (kestrel::mix_and_process_buses(
                                    *plan_res.plan, state,
                                    std::span<float>(out_l.data(), sc),
                                    std::span<float>(out_r.data(), sc)) != kestrel::BusMixerErrorCode::None) {
                                return 10;
                            }
                            const auto t1 = Clock::now();
                            const double dt_ns = static_cast<double>(
                                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
                            max_split_chunk_ns = std::max(max_split_chunk_ns, dt_ns);
                            seq_ns += dt_ns;
                        }
                        split_seq_total_ns += seq_ns;
                        split_seq_max_ns = std::max(split_seq_max_ns, seq_ns);
                    }

                    if (!std::isfinite(energy_sum) || !(energy_sum > 0.0)) {
                        std::cerr << "Invalid benchmark output energy for bs=" << bs << "\n";
                        return 11;
                    }

                    BenchRow row{};
                    row.returns = ret_count;
                    row.layout = layout_name(layout);
                    row.duration_s = dur;
                    row.block_size = bs;
                    row.warmup_calls = warmup_calls;
                    row.measured_calls = meas_calls;
                    row.non_hop_calls = non_hop_calls;
                    row.single_hop_calls = single_hop_calls;
                    row.multi_hop_calls = multi_hop_calls;
                    row.total_hop_events = total_hop_events;
                    row.avg_us = (total_ns / static_cast<double>(meas_calls)) / 1000.0;
                    row.obs_max_us = obs_max_ns / 1000.0;
                    row.non_hop_avg_us = non_hop_calls > 0U ? (non_hop_total_ns / static_cast<double>(non_hop_calls)) / 1000.0 : 0.0;
                    row.non_hop_max_us = non_hop_max_ns / 1000.0;
                    row.single_hop_avg_us = single_hop_calls > 0U ? (single_hop_total_ns / static_cast<double>(single_hop_calls)) / 1000.0 : 0.0;
                    row.single_hop_max_us = single_hop_max_ns / 1000.0;
                    row.multi_hop_avg_us = multi_hop_calls > 0U ? (multi_hop_total_ns / static_cast<double>(multi_hop_calls)) / 1000.0 : 0.0;
                    row.multi_hop_max_us = multi_hop_max_ns / 1000.0;
                    row.max_split_chunk_us = max_split_chunk_ns / 1000.0;
                    row.split_seq_total_avg_us = (split_seq_total_ns / static_cast<double>(kSplitReps)) / 1000.0;
                    row.split_seq_total_max_us = split_seq_max_ns / 1000.0;
                    row.cold_call_hops = cold_call_hops;
                    row.cold_call_us = cold_call_us;
                    row.energy_sum = energy_sum;
                    row.output_hash = output_hash;
                    rows.push_back(row);
                }
            }
        }
    }

    std::ofstream ofs(csv_path, std::ios::trunc);
    if (!ofs.good()) {
        std::cerr << "Cannot write CSV: " << csv_path << "\n";
        return 12;
    }
    ofs << "returns,layout,duration_s,block_size,warmup_calls,measured_calls,"
        << "non_hop_calls,single_hop_calls,multi_hop_calls,total_hop_events,"
        << "avg_us,obs_max_us,non_hop_avg_us,non_hop_max_us,"
        << "single_hop_avg_us,single_hop_max_us,multi_hop_avg_us,multi_hop_max_us,"
        << "max_split_chunk_us,split_seq_total_avg_us,split_seq_total_max_us,split_hop_chunk,"
        << "cold_call_hops,cold_call_us,energy_sum,output_hash_hex\n";
    for (const auto& r : rows) {
        ofs << r.returns << "," << r.layout << "," << std::fixed << std::setprecision(3) << r.duration_s << ","
            << r.block_size << "," << r.warmup_calls << "," << r.measured_calls << ","
            << r.non_hop_calls << "," << r.single_hop_calls << "," << r.multi_hop_calls << "," << r.total_hop_events << ","
            << r.avg_us << "," << r.obs_max_us << ","
            << fmt_opt_us(r.non_hop_calls, r.non_hop_avg_us) << "," << fmt_opt_us(r.non_hop_calls, r.non_hop_max_us) << ","
            << fmt_opt_us(r.single_hop_calls, r.single_hop_avg_us) << "," << fmt_opt_us(r.single_hop_calls, r.single_hop_max_us) << ","
            << fmt_opt_us(r.multi_hop_calls, r.multi_hop_avg_us) << "," << fmt_opt_us(r.multi_hop_calls, r.multi_hop_max_us) << ","
            << r.max_split_chunk_us << "," << r.split_seq_total_avg_us << "," << r.split_seq_total_max_us << ",495,"
            << r.cold_call_hops << "," << r.cold_call_us << "," << std::setprecision(6) << r.energy_sum << ",0x" << std::hex << r.output_hash << std::dec << "\n";
    }

    std::cout << "dsp007_bench complete: " << rows.size() << " configs written to " << csv_path
              << " (clock_overhead_ns=" << clock_overhead_ns << ", thrash_sink=" << thrash_sink << ")\n";
    return 0;
}
