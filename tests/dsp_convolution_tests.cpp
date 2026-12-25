#include "kestrel/bus_mixer.hpp"
#include "kestrel/convolution_ir.hpp"
#include "bus_mixer_internal.hpp"
#include "convolution_ir_internal.hpp"
#include "dsp_convolution.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <vector>

namespace {

std::atomic<bool> g_track_allocations{false};
std::atomic<std::size_t> g_allocation_count{0U};

struct AllocationGuard final {
    AllocationGuard() noexcept {
        g_allocation_count.store(0U, std::memory_order_relaxed);
        g_track_allocations.store(true, std::memory_order_release);
    }
    ~AllocationGuard() noexcept {
        g_track_allocations.store(false, std::memory_order_release);
    }
    AllocationGuard(const AllocationGuard&) = delete;
    AllocationGuard& operator=(const AllocationGuard&) = delete;
};

} // namespace

void* operator new(std::size_t size) {
    if (g_track_allocations.load(std::memory_order_acquire)) {
        g_allocation_count.fetch_add(1U, std::memory_order_relaxed);
    }
    if (void* const ptr = std::malloc(size == 0U ? 1U : size)) {
        return ptr;
    }
    throw std::bad_alloc();
}

void* operator new[](std::size_t size) {
    return ::operator new(size);
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

#include <iostream>

namespace {

using namespace kestrel;
using namespace kestrel::detail;

void require(const bool cond, const char* const msg) {
    if (!cond) {
        g_track_allocations.store(false, std::memory_order_release);
        throw std::runtime_error(msg);
    }
}

/// Independent double-precision direct time-domain convolution reference with B-frame latency.
void direct_convolve_reference(
    const IrChannelLayout layout,
    const std::vector<std::vector<float>>& ir_channels,
    const std::vector<float>& in_l,
    const std::vector<float>& in_r,
    const float wet_trim,
    std::vector<float>& ref_l,
    std::vector<float>& ref_r) {
    const std::size_t total_frames = in_l.size();
    const std::size_t ir_len = ir_channels[0].size();
    ref_l.assign(total_frames, 0.0F);
    ref_r.assign(total_frames, 0.0F);

    for (std::size_t out_n = kConvolutionPartitionSize; out_n < total_frames; ++out_n) {
        const std::size_t n = out_n - kConvolutionPartitionSize;
        const std::size_t k_max = std::min(n + 1U, ir_len);
        double sum_l = 0.0;
        double sum_r = 0.0;

        if (layout == IrChannelLayout::Mono) {
            for (std::size_t k = 0U; k < k_max; ++k) {
                const double h0 = static_cast<double>(ir_channels[0][k]);
                sum_l += static_cast<double>(in_l[n - k]) * h0;
                sum_r += static_cast<double>(in_r[n - k]) * h0;
            }
        } else if (layout == IrChannelLayout::Stereo) {
            for (std::size_t k = 0U; k < k_max; ++k) {
                sum_l += static_cast<double>(in_l[n - k]) * static_cast<double>(ir_channels[0][k]);
                sum_r += static_cast<double>(in_r[n - k]) * static_cast<double>(ir_channels[1][k]);
            }
        } else {
            // TrueStereo4: 0=LL, 1=LR, 2=RL, 3=RR
            for (std::size_t k = 0U; k < k_max; ++k) {
                const double xl = static_cast<double>(in_l[n - k]);
                const double xr = static_cast<double>(in_r[n - k]);
                sum_l += xl * static_cast<double>(ir_channels[0][k]) +
                         xr * static_cast<double>(ir_channels[2][k]);
                sum_r += xl * static_cast<double>(ir_channels[1][k]) +
                         xr * static_cast<double>(ir_channels[3][k]);
            }
        }

        ref_l[out_n] = static_cast<float>(sum_l * static_cast<double>(wet_trim));
        ref_r[out_n] = static_cast<float>(sum_r * static_cast<double>(wet_trim));
    }
}

std::vector<float> make_deterministic_signal(const std::size_t len, const std::uint32_t seed) {
    std::vector<float> out(len, 0.0F);
    std::uint32_t rng = seed;
    for (std::size_t i = 0U; i < len; ++i) {
        rng = rng * 1664525U + 1013904223U;
        const std::int32_t signed_val = static_cast<std::int32_t>(rng) >> 8;
        const float u = static_cast<float>(signed_val) / 8388608.0F;
        out[i] = 0.35F * u;
    }
    return out;
}

void run_in_blocks(
    const PreparedImpulseResponse& ir,
    AuxConvolverState& state,
    const std::vector<float>& in_l,
    const std::vector<float>& in_r,
    const std::size_t block_size,
    std::vector<float>& out_l,
    std::vector<float>& out_r) {
    out_l.assign(in_l.size(), 0.0F);
    out_r.assign(in_r.size(), 0.0F);
    for (std::size_t pos = 0U; pos < in_l.size(); pos += block_size) {
        const std::size_t chunk = std::min(block_size, in_l.size() - pos);
        const auto st = process_aux_convolver_block(
            ir, state,
            std::span<const float>(in_l.data() + pos, chunk),
            std::span<const float>(in_r.data() + pos, chunk),
            std::span<float>(out_l.data() + pos, chunk),
            std::span<float>(out_r.data() + pos, chunk));
        require(st == ConvolverProcessStatus::Ok, "process_aux_convolver_block failed");
    }
}

void test_direct_reference_and_partition_boundaries() {
    ConvolutionIrRegistry reg;

    // 1. Dirac, single-tap delayed, short, boundary, and multi-partition IRs
    struct CaseDef final {
        const char* name;
        IrChannelLayout layout;
        std::size_t ir_len;
        float tol;
        int mode; // 0=dirac, 1=single_tap, 2=random_decay
    };
    const std::array<CaseDef, 7> cases = {{
        {"dirac_mono", IrChannelLayout::Mono, 1U, 1.0e-5F, 0},
        {"single_tap_stereo", IrChannelLayout::Stereo, 800U, 1.0e-5F, 1},
        {"short_173_mono", IrChannelLayout::Mono, 173U, 2.0e-5F, 2},
        {"bound_511_stereo", IrChannelLayout::Stereo, 511U, 2.0e-5F, 2},
        {"bound_512_stereo", IrChannelLayout::Stereo, 512U, 2.0e-5F, 2},
        {"bound_513_truestereo", IrChannelLayout::TrueStereo4, 513U, 2.0e-5F, 2},
        {"multipart_1800_truestereo", IrChannelLayout::TrueStereo4, 1800U, 2.0e-5F, 2},
    }};

    for (const auto& c : cases) {
        const std::uint16_t ch_count =
            (c.layout == IrChannelLayout::Mono) ? 1U : (c.layout == IrChannelLayout::Stereo) ? 2U : 4U;
        std::vector<std::vector<float>> ir_ch(ch_count, std::vector<float>(c.ir_len, 0.0F));
        if (c.mode == 0) {
            ir_ch[0][0] = 1.0F;
        } else if (c.mode == 1) {
            ir_ch[0][731] = 0.625F;
            ir_ch[1][219] = -0.5F;
        } else {
            for (std::uint16_t ch = 0U; ch < ch_count; ++ch) {
                ir_ch[ch] = make_deterministic_signal(c.ir_len, 0x1000U + static_cast<std::uint32_t>(ch * 97U) + static_cast<std::uint32_t>(c.ir_len));
                for (std::size_t i = 0U; i < c.ir_len; ++i) {
                    ir_ch[ch][i] *= std::exp(-2.5F * static_cast<float>(i) / static_cast<float>(c.ir_len));
                }
            }
        }

        ConvolutionIrSource src;
        src.sample_rate = kConvolutionSampleRate;
        src.channel_count = ch_count;
        src.layout = c.layout;
        src.interleaved_samples.resize(c.ir_len * ch_count);
        for (std::size_t i = 0U; i < c.ir_len; ++i) {
            for (std::uint16_t ch = 0U; ch < ch_count; ++ch) {
                src.interleaved_samples[i * ch_count + ch] = ir_ch[ch][i];
            }
        }

        const auto prep = prepare_impulse_response(src, reg);
        require(prep.ok(), "IR prep failed");

        const std::size_t signal_frames = 2200U;
        const std::size_t total_frames = signal_frames + kConvolutionPartitionSize + c.ir_len;
        std::vector<float> in_l = make_deterministic_signal(total_frames, 0xABCD0001U);
        std::vector<float> in_r = make_deterministic_signal(total_frames, 0xABCD0002U);
        std::fill(in_l.begin() + static_cast<std::ptrdiff_t>(signal_frames), in_l.end(), 0.0F);
        std::fill(in_r.begin() + static_cast<std::ptrdiff_t>(signal_frames), in_r.end(), 0.0F);

        const float trim = 0.875F;
        std::vector<float> ref_l, ref_r;
        direct_convolve_reference(c.layout, ir_ch, in_l, in_r, trim, ref_l, ref_r);

        AuxConvolverState state;
        require(allocate_aux_convolver_state(*prep.ir, trim, state), "allocate_aux_convolver_state failed");

        std::vector<float> out_l, out_r;
        run_in_blocks(*prep.ir, state, in_l, in_r, 128U, out_l, out_r);

        // First B=512 frames must be exact zero (fixed algorithmic latency)
        for (std::size_t f = 0U; f < kConvolutionPartitionSize; ++f) {
            require(out_l[f] == 0.0F && out_r[f] == 0.0F, "initial B=512 latency frames must be zero");
        }

        float max_err = 0.0F;
        for (std::size_t f = 0U; f < total_frames; ++f) {
            max_err = std::max(max_err, std::fabs(out_l[f] - ref_l[f]));
            max_err = std::max(max_err, std::fabs(out_r[f] - ref_r[f]));
        }
        if (max_err >= c.tol) {
            std::cerr << "[FAIL] " << c.name << " max_err=" << max_err << " >= tol=" << c.tol << "\n";
            require(false, "UPOLS output exceeded direct-convolution tolerance");
        }
        std::cout << "  [DIRECT] " << c.name << " max_err=" << max_err << " (< " << c.tol << ")\n";
        require(state.metadata.remaining_tail_frames == 0U, "tail must reach 0 after full tail frames");
    }
}

void test_block_size_invariance() {
    ConvolutionIrRegistry reg;
    const std::size_t ir_len = 1100U;
    ConvolutionIrSource src;
    src.sample_rate = kConvolutionSampleRate;
    src.channel_count = 4U;
    src.layout = IrChannelLayout::TrueStereo4;
    src.interleaved_samples = make_deterministic_signal(ir_len * 4U, 0x55443322U);
    const auto prep = prepare_impulse_response(src, reg);
    require(prep.ok(), "prep failed");

    const std::size_t total_frames = 4608U;
    const std::vector<float> in_l = make_deterministic_signal(total_frames, 0x11223344U);
    const std::vector<float> in_r = make_deterministic_signal(total_frames, 0x99887766U);

    std::vector<float> base_l, base_r;
    for (const std::size_t bs : {std::size_t{1U}, std::size_t{64U}, std::size_t{128U}, std::size_t{512U}, std::size_t{4096U}}) {
        AuxConvolverState state;
        require(allocate_aux_convolver_state(*prep.ir, 1.0F, state), "alloc failed");
        std::vector<float> out_l, out_r;
        run_in_blocks(*prep.ir, state, in_l, in_r, bs, out_l, out_r);
        if (bs == 1U) {
            base_l = std::move(out_l);
            base_r = std::move(out_r);
        } else {
            for (std::size_t f = 0U; f < total_frames; ++f) {
                require(std::bit_cast<std::uint32_t>(out_l[f]) == std::bit_cast<std::uint32_t>(base_l[f]) &&
                        std::bit_cast<std::uint32_t>(out_r[f]) == std::bit_cast<std::uint32_t>(base_r[f]),
                        "UPOLS output must be bitwise invariant across block sizes");
            }
        }
    }
}

void test_channel_layouts_asymmetric() {
    ConvolutionIrRegistry reg;

    // Stereo isolation: L-only input produces exact zero on R, and R-only produces exact zero on L.
    {
        ConvolutionIrSource src;
        src.sample_rate = kConvolutionSampleRate;
        src.channel_count = 2U;
        src.layout = IrChannelLayout::Stereo;
        src.interleaved_samples = {0.5F, -0.25F, 0.25F, 0.5F};
        const auto prep = prepare_impulse_response(src, reg);
        require(prep.ok(), "stereo prep failed");

        AuxConvolverState state;
        require(allocate_aux_convolver_state(*prep.ir, 1.0F, state), "alloc failed");
        std::vector<float> in_l(1024U, 0.0F), in_r(1024U, 0.0F), out_l, out_r;
        in_l[0] = 0.8F;
        run_in_blocks(*prep.ir, state, in_l, in_r, 128U, out_l, out_r);
        for (float v : out_r) {
            require(v == 0.0F, "Stereo R output must be zero when R input is silent");
        }
        require(std::fabs(out_l[512] - 0.4F) < 1.0e-5F, "Stereo L output mismatch");
    }

    // TrueStereo4 asymmetric impulses at distinct offsets and gains to catch any swapped path:
    // LL(idx=10, 0.5), LR(idx=25, 0.25), RL(idx=40, -0.75), RR(idx=60, 0.125)
    {
        ConvolutionIrSource src;
        src.sample_rate = kConvolutionSampleRate;
        src.channel_count = 4U;
        src.layout = IrChannelLayout::TrueStereo4;
        src.interleaved_samples.assign(100U * 4U, 0.0F);
        src.interleaved_samples[10U * 4U + 0U] = 0.5F;    // LL
        src.interleaved_samples[25U * 4U + 1U] = 0.25F;   // LR
        src.interleaved_samples[40U * 4U + 2U] = -0.75F;  // RL
        src.interleaved_samples[60U * 4U + 3U] = 0.125F;  // RR
        const auto prep = prepare_impulse_response(src, reg);
        require(prep.ok(), "ts4 prep failed");

        AuxConvolverState state;
        require(allocate_aux_convolver_state(*prep.ir, 1.0F, state), "alloc failed");
        std::vector<float> in_l(1024U, 0.0F), in_r(1024U, 0.0F), out_l, out_r;
        in_l[0] = 1.0F;
        run_in_blocks(*prep.ir, state, in_l, in_r, 64U, out_l, out_r);
        require(std::fabs(out_l[512U + 10U] - 0.5F) < 1.0e-5F, "TrueStereo4 LL path mismatch");
        require(std::fabs(out_r[512U + 25U] - 0.25F) < 1.0e-5F, "TrueStereo4 LR path mismatch");
        require(std::fabs(out_l[512U + 40U]) < 1.0e-5F && std::fabs(out_r[512U + 60U]) < 1.0e-5F,
                "TrueStereo4 R->L/R leaked from L input");

        reset_aux_convolver_state(state);
        std::fill(in_l.begin(), in_l.end(), 0.0F);
        in_r[0] = 1.0F;
        run_in_blocks(*prep.ir, state, in_l, in_r, 64U, out_l, out_r);
        require(std::fabs(out_l[512U + 40U] - (-0.75F)) < 1.0e-5F, "TrueStereo4 RL path mismatch");
        require(std::fabs(out_r[512U + 60U] - 0.125F) < 1.0e-5F, "TrueStereo4 RR path mismatch");
    }
}

void test_silence_reset_tail_and_errors() {
    ConvolutionIrRegistry reg;
    ConvolutionIrSource src;
    src.sample_rate = kConvolutionSampleRate;
    src.channel_count = 1U;
    src.layout = IrChannelLayout::Mono;
    src.interleaved_samples = {1.0F}; // L_IR = 1
    const auto prep = prepare_impulse_response(src, reg);
    require(prep.ok(), "prep failed");

    // Memory byte formula verification for 5.0s (P=469)
    std::size_t state_bytes_5s = 0U;
    require(compute_aux_convolver_state_bytes(469U, state_bytes_5s) && state_bytes_5s == 3878288U,
            "5.0s AuxConvolverState logical bytes must be 3,878,288 B");

    AuxConvolverState state;
    require(allocate_aux_convolver_state(*prep.ir, 1.0F, state), "alloc failed");

    // Silence produces exact silence
    {
        std::vector<float> z(1024U, 0.0F), ol, or_s;
        run_in_blocks(*prep.ir, state, z, z, 128U, ol, or_s);
        for (std::size_t f = 0U; f < 1024U; ++f) {
            require(ol[f] == 0.0F && or_s[f] == 0.0F, "silence must produce exact zero");
        }
        require(state.metadata.remaining_tail_frames == 0U, "silence tail must remain 0");
    }

    // Exact tail boundary test: B=512, L_IR=1, non-zero input at frame 0, block_size=128
    {
        std::vector<float> in_l(128U, 0.0F), in_r(128U, 0.0F), out_l(128U, 0.0F), out_r(128U, 0.0F);
        in_l[0] = 1.0F;
        require(process_aux_convolver_block(*prep.ir, state, in_l, in_r, out_l, out_r) == ConvolverProcessStatus::Ok,
                "block 0 failed");
        require(state.metadata.remaining_tail_frames == 385U, "after 0..127 remaining tail must be 385");

        in_l[0] = 0.0F;
        for (int b = 1; b < 4; ++b) {
            require(process_aux_convolver_block(*prep.ir, state, in_l, in_r, out_l, out_r) == ConvolverProcessStatus::Ok,
                    "zero block failed");
        }
        require(state.metadata.remaining_tail_frames == 1U, "after frames 384..511 remaining tail must be 1");

        std::array<float, 1> last_in{0.0F}, last_ol{0.0F}, last_or{0.0F};
        require(process_aux_convolver_block(*prep.ir, state, last_in, last_in, last_ol, last_or) == ConvolverProcessStatus::Ok,
                "final 1-frame tail block failed");
        require(std::fabs(last_ol[0] - 1.0F) < 1.0e-5F, "frame 512 must emit impulse 1.0F");
        require(state.metadata.remaining_tail_frames == 0U, "tail must be 0 after frame 512");
    }

    // Complete tail-offset matrix: offsets {0, fc/2, fc-1} x frame_counts {1, 17, 511, 512, 4096}
    // across L_IR=1 and multi-frame L_IR=700, with arbitrary chunk splits across 512-frame hops.
    {
        ConvolutionIrSource multi_src;
        multi_src.sample_rate = kConvolutionSampleRate;
        multi_src.channel_count = 1U;
        multi_src.layout = IrChannelLayout::Mono;
        const std::size_t multi_len = 700U;
        multi_src.interleaved_samples.assign(multi_len, 0.0F);
        multi_src.interleaved_samples[0] = 0.5F;
        multi_src.interleaved_samples[multi_len - 1U] = 0.75F; // Exact final IR tap
        const auto multi_prep = prepare_impulse_response(multi_src, reg);
        require(multi_prep.ok(), "multi_prep failed");

        const std::array<std::size_t, 2> ir_lengths = {1U, multi_len};
        const std::array<std::size_t, 5> frame_counts = {1U, 17U, 511U, 512U, 4096U};
        const std::array<std::size_t, 4> drain_splits = {17U, 128U, 511U, 513U};

        for (const std::size_t ir_len : ir_lengths) {
            const auto& ir_obj = (ir_len == 1U) ? *prep.ir : *multi_prep.ir;
            AuxConvolverState tail_state;
            require(allocate_aux_convolver_state(ir_obj, 1.0F, tail_state), "tail alloc failed");

            for (const std::size_t fc : frame_counts) {
                const std::array<std::size_t, 3> offsets = {0U, fc / 2U, fc - 1U};
                for (std::size_t oi = 0U; oi < offsets.size(); ++oi) {
                    const std::size_t offset = offsets[oi];
                    reset_aux_convolver_state(tail_state);

                    std::vector<float> in_l(fc, 0.0F), in_r(fc, 0.0F), ol(fc, 0.0F), or_s(fc, 0.0F);
                    in_l[offset] = 1.0F;

                    // Independent timeline expectation:
                    // Last non-zero input at t_in = offset; last possible non-zero output at
                    // t_end = offset + B + ir_len - 1. After processing `processed` frames
                    // [0 .. processed - 1], remaining frames = (processed <= t_end) ? (t_end + 1 - processed) : 0.
                    const std::uint64_t t_end =
                        static_cast<std::uint64_t>(offset) +
                        static_cast<std::uint64_t>(kConvolutionPartitionSize) +
                        static_cast<std::uint64_t>(ir_len) - 1ULL;
                    std::uint64_t processed = 0ULL;

                    require(process_aux_convolver_block(ir_obj, tail_state, in_l, in_r, ol, or_s) == ConvolverProcessStatus::Ok,
                            "tail matrix initial block failed");
                    processed += static_cast<std::uint64_t>(fc);
                    const std::uint64_t expected_after_first =
                        (processed <= t_end) ? (t_end + 1ULL - processed) : 0ULL;
                    require(tail_state.metadata.remaining_tail_frames == expected_after_first,
                            "remaining_tail_frames mismatch after initial block");

                    // Drain across arbitrary split chunks crossing 512-frame hop boundaries.
                    std::size_t split_idx = 0U;
                    float final_out_sample = (processed > t_end) ? ol[static_cast<std::size_t>(t_end)] : 0.0F;
                    while (tail_state.metadata.remaining_tail_frames > 0ULL) {
                        const std::uint64_t rem = tail_state.metadata.remaining_tail_frames;
                        const std::size_t desired = drain_splits[(split_idx + oi) % drain_splits.size()];
                        const std::size_t chunk = static_cast<std::size_t>(
                            std::min<std::uint64_t>(rem, static_cast<std::uint64_t>(desired)));
                        std::vector<float> zl(chunk, 0.0F), zr(chunk, 0.0F), dl(chunk, 0.0F), dr(chunk, 0.0F);
                        require(process_aux_convolver_block(ir_obj, tail_state, zl, zr, dl, dr) == ConvolverProcessStatus::Ok,
                                "tail matrix drain failed");
                        processed += static_cast<std::uint64_t>(chunk);
                        const std::uint64_t expected_rem =
                            (processed <= t_end) ? (t_end + 1ULL - processed) : 0ULL;
                        require(tail_state.metadata.remaining_tail_frames == expected_rem,
                                "remaining_tail_frames mismatch during drain");
                        if (expected_rem == 0ULL) {
                            final_out_sample = dl[chunk - 1U];
                        }
                        ++split_idx;
                    }
                    const float expected_final = (ir_len == 1U) ? 1.0F : 0.75F;
                    const std::uint64_t expected_total = std::max<std::uint64_t>(static_cast<std::uint64_t>(fc), t_end + 1ULL);
                    require(processed == expected_total, "total processed frames mismatch");
                    require(std::fabs(final_out_sample - expected_final) < 1.0e-5F,
                            "exact final output frame must contain final IR tap");
                }
            }
        }
    }

    // Non-finite input & invalid state rejection
    {
        std::array<float, 4> bad_in{0.0F, std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F};
        std::array<float, 4> zero_in{0.0F, 0.0F, 0.0F, 0.0F};
        std::array<float, 4> ol{}, or_s{};
        require(process_aux_convolver_block(*prep.ir, state, bad_in, zero_in, ol, or_s) == ConvolverProcessStatus::NonFiniteInput,
                "NaN input must return NonFiniteInput");

        AuxConvolverState bad_state;
        require(process_aux_convolver_block(*prep.ir, bad_state, zero_in, zero_in, ol, or_s) == ConvolverProcessStatus::InvalidState,
                "uninitialized state must return InvalidState");
    }

    // Zero-allocation verification across hop boundaries and reset
    {
        reset_aux_convolver_state(state);
        std::array<float, 600> in_l{}, in_r{}, out_l{}, out_r{};
        in_l[0] = 0.5F;
        in_r[100] = -0.25F;
        std::size_t allocs = 0U;
        {
            AllocationGuard guard;
            for (int iter = 0; iter < 8; ++iter) {
                const auto st = process_aux_convolver_block(*prep.ir, state, in_l, in_r, out_l, out_r);
                if (st != ConvolverProcessStatus::Ok) {
                    require(false, "process failed during alloc guard");
                }
            }
            reset_aux_convolver_state(state);
            allocs = g_allocation_count.load(std::memory_order_relaxed);
        }
        require(allocs == 0U, "UPOLS processing and reset must perform 0 dynamic allocations");
    }
}

void test_dsp007d_tail_accounting_regression() {
    // Independent time-domain stereo convolution reference (with B=512 latency).
    auto time_domain_convolve = [](const std::vector<float>& in_l,
                                   const std::vector<float>& in_r,
                                   const std::vector<float>& ir_l,
                                   const std::vector<float>& ir_r,
                                   std::vector<float>& ref_l,
                                   std::vector<float>& ref_r) {
        const std::size_t n = in_l.size();
        ref_l.assign(n, 0.0F);
        ref_r.assign(n, 0.0F);
        for (std::size_t t = 0U; t < n; ++t) {
            if (t < kConvolutionPartitionSize) {
                continue;
            }
            const std::size_t src_t = t - kConvolutionPartitionSize;
            double acc_l = 0.0;
            double acc_r = 0.0;
            const std::size_t k_max = std::min(src_t + 1U, ir_l.size());
            for (std::size_t k = 0U; k < k_max; ++k) {
                acc_l += static_cast<double>(in_l[src_t - k]) * static_cast<double>(ir_l[k]);
                acc_r += static_cast<double>(in_r[src_t - k]) * static_cast<double>(ir_r[k]);
            }
            ref_l[t] = static_cast<float>(acc_l);
            ref_r[t] = static_cast<float>(acc_r);
        }
    };

    ConvolutionIrRegistry reg;
    const std::size_t ir_len = 1000U;
    std::vector<float> ir_samples(ir_len * 2U, 0.0F);
    std::vector<float> ir_l(ir_len, 0.0F);
    std::vector<float> ir_r(ir_len, 0.0F);
    for (std::size_t i = 0U; i < ir_len; ++i) {
        const float v_l = 0.5F * std::exp(-0.004F * static_cast<float>(i)) * std::cos(0.11F * static_cast<float>(i));
        const float v_r = 0.4F * std::exp(-0.003F * static_cast<float>(i)) * std::sin(0.07F * static_cast<float>(i) + 0.3F);
        ir_l[i] = v_l;
        ir_r[i] = v_r;
        ir_samples[i * 2U] = v_l;
        ir_samples[i * 2U + 1U] = v_r;
    }
    // Ensure final tap is non-zero
    ir_l[ir_len - 1U] = 0.05F;
    ir_r[ir_len - 1U] = -0.04F;
    ir_samples[(ir_len - 1U) * 2U] = 0.05F;
    ir_samples[(ir_len - 1U) * 2U + 1U] = -0.04F;

    ConvolutionIrSource ir_src{};
    ir_src.interleaved_samples = ir_samples;
    ir_src.sample_rate = 48000U;
    ir_src.channel_count = 2U;
    ir_src.layout = IrChannelLayout::Stereo;
    const auto prep = prepare_impulse_response(ir_src, reg);
    require(prep.ok(), "DSP-007d tail test IR prep failed");

    // 1. Two impulses separated by < IR duration, different amplitudes/positions, partial blocks,
    //    consecutive nonzero blocks, and zero-input countdown to exact final frame.
    {
        AuxConvolverState state{};
        require(detail::allocate_aux_convolver_state(*prep.ir, 1.0F, state), "state alloc failed");

        const std::size_t total_frames = kConvolutionPartitionSize + ir_len + 300U + 64U;
        std::vector<float> in_l(total_frames, 0.0F);
        std::vector<float> in_r(total_frames, 0.0F);
        in_l[10U] = 0.8F;
        in_r[10U] = -0.6F;
        in_l[250U] = -0.35F;
        in_r[250U] = 0.5F;
        // Consecutive nonzero input in next partial block
        in_l[300U] = 0.25F;
        in_r[300U] = 0.15F;

        const std::size_t expected_last_out = 300U + kConvolutionPartitionSize + ir_len - 1U;
        std::vector<float> ref_l, ref_r;
        time_domain_convolve(in_l, in_r, ir_l, ir_r, ref_l, ref_r);

        std::vector<float> out_l(total_frames, 0.0F);
        std::vector<float> out_r(total_frames, 0.0F);
        const std::array<std::size_t, 6> chunks{100U, 160U, 64U, 200U, 512U, 300U};
        std::size_t cursor = 0U;
        std::size_t chunk_idx = 0U;
        while (cursor < total_frames) {
            const std::size_t blk = (chunk_idx < chunks.size())
                ? std::min(chunks[chunk_idx++], total_frames - cursor)
                : std::min<std::size_t>(137U, total_frames - cursor);
            const auto st = detail::process_aux_convolver_block(
                *prep.ir,
                state,
                std::span<const float>(in_l.data() + cursor, blk),
                std::span<const float>(in_r.data() + cursor, blk),
                std::span<float>(out_l.data() + cursor, blk),
                std::span<float>(out_r.data() + cursor, blk));
            require(st == detail::ConvolverProcessStatus::Ok, "DSP-007d tail block failed");
            cursor += blk;

            // Exact expected remaining tail after each segment
            std::uint64_t expected_tail = 0ULL;
            if (cursor > 300U) {
                expected_tail = (expected_last_out + 1U > cursor)
                    ? static_cast<std::uint64_t>((expected_last_out + 1U) - cursor)
                    : 0ULL;
            } else if (cursor > 250U) {
                const std::size_t last_250 = 250U + kConvolutionPartitionSize + ir_len - 1U;
                expected_tail = static_cast<std::uint64_t>((last_250 + 1U) - cursor);
            } else if (cursor > 10U) {
                const std::size_t last_10 = 10U + kConvolutionPartitionSize + ir_len - 1U;
                expected_tail = static_cast<std::uint64_t>((last_10 + 1U) - cursor);
            }
            require(state.metadata.remaining_tail_frames == expected_tail,
                    "remaining_tail_frames mismatch after segment");
        }

        double max_err = 0.0;
        for (std::size_t t = 0U; t < total_frames; ++t) {
            max_err = std::max(max_err, std::fabs(static_cast<double>(out_l[t]) - static_cast<double>(ref_l[t])));
            max_err = std::max(max_err, std::fabs(static_cast<double>(out_r[t]) - static_cast<double>(ref_r[t])));
            if (t > expected_last_out) {
                require(ref_l[t] == 0.0F && ref_r[t] == 0.0F &&
                            std::fabs(out_l[t]) < 2e-5F && std::fabs(out_r[t]) < 2e-5F,
                        "only float32 FFT rounding noise (< 2e-5) allowed after exact final output frame");
            }
        }
        require(max_err < 2e-5, "UPOLS output must match independent time-domain reference within 2e-5");
        require(std::fabs(out_l[expected_last_out]) > 1e-3F, "exact final output frame must be non-zero");
    }

    // 2. Long IR response followed by a shorter IR response (using separate convolver states
    //    driven by actual processed audio, no manually seeded tail counters) + consecutive nonzero blocks.
    {
        ConvolutionIrSource short_src{};
        short_src.interleaved_samples = {
            1.0F, 0.5F, 0.5F, 0.25F, 0.25F, 0.125F, 0.125F, 0.0625F, 0.0625F, 0.03125F,
            0.03125F, 0.015625F, 0.015625F, 0.0078125F, 0.0078125F, 0.00390625F, 0.00390625F, 0.001953125F, 0.001953125F, 0.001F};
        short_src.sample_rate = 48000U;
        short_src.channel_count = 2U;
        short_src.layout = IrChannelLayout::Stereo;
        const auto short_prep = prepare_impulse_response(short_src, reg);
        require(short_prep.ok(), "short IR prep failed");

        AuxConvolverState long_state{};
        AuxConvolverState short_state{};
        require(detail::allocate_aux_convolver_state(*prep.ir, 1.0F, long_state), "long state alloc failed");
        require(detail::allocate_aux_convolver_state(*short_prep.ir, 1.0F, short_state), "short state alloc failed");

        // Block 0 (128 frames): impulse at frame 0 on long_state only
        std::array<float, 128U> in_l0{}, in_r0{}, ol0{}, or0{};
        std::array<float, 128U> z128{}, sol0{}, sor0{};
        in_l0[0] = 0.75F;
        require(detail::process_aux_convolver_block(*prep.ir, long_state, in_l0, in_r0, ol0, or0) ==
                    detail::ConvolverProcessStatus::Ok, "long block 0 failed");
        require(detail::process_aux_convolver_block(*short_prep.ir, short_state, z128, z128, sol0, sor0) ==
                    detail::ConvolverProcessStatus::Ok, "short block 0 failed");
        require(long_state.metadata.remaining_tail_frames == 1384ULL, "long_state tail after block 0 must be 1384");
        require(short_state.metadata.remaining_tail_frames == 0ULL, "short_state tail after block 0 must be 0");

        // Block 1 (64 frames): consecutive nonzero on long_state at frame 10, AND new shorter impulse on short_state at frame 10
        std::array<float, 64U> in_l1{}, in_r1{}, ol1{}, or1{};
        std::array<float, 64U> sol1{}, sor1{};
        in_l1[10] = 0.5F;
        require(detail::process_aux_convolver_block(*prep.ir, long_state, in_l1, in_r1, ol1, or1) ==
                    detail::ConvolverProcessStatus::Ok, "long block 1 failed");
        require(detail::process_aux_convolver_block(*short_prep.ir, short_state, in_l1, in_r1, sol1, sor1) ==
                    detail::ConvolverProcessStatus::Ok, "short block 1 failed");
        require(long_state.metadata.remaining_tail_frames == 1458ULL, "long_state tail after block 1 must be 1458");
        require(short_state.metadata.remaining_tail_frames == 468ULL, "short_state tail after block 1 must be 468");

        // Block 2 (128 frames): zero input on long_state, new impulse at frame 0 on short_state
        std::array<float, 128U> ol2{}, or2{}, sol2{}, sor2{};
        require(detail::process_aux_convolver_block(*prep.ir, long_state, z128, z128, ol2, or2) ==
                    detail::ConvolverProcessStatus::Ok, "long block 2 failed");
        require(detail::process_aux_convolver_block(*short_prep.ir, short_state, in_l0, in_r0, sol2, sor2) ==
                    detail::ConvolverProcessStatus::Ok, "short block 2 failed");
        require(long_state.metadata.remaining_tail_frames == 1330ULL, "long_state tail after block 2 must be 1330");
        require(short_state.metadata.remaining_tail_frames == 394ULL, "short_state tail after block 2 must be 394");
        require(std::max(long_state.metadata.remaining_tail_frames, short_state.metadata.remaining_tail_frames) == 1330ULL,
                "shorter IR response must not shorten combined pending tail");
    }
}

void test_dsp007d_invalid_ir_metadata_and_layout() {
    kestrel::InstrumentManifest m{};
    m.instrument.id = "dsp007d_bad_ir";
    kestrel::GroupDefinition g0{};
    g0.id = "g0";
    g0.output_bus = "bus_1";
    m.groups.push_back(g0);
    m.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}});

    ConvolutionIrRegistry reg;
    ConvolutionIrSource src{};
    src.interleaved_samples = {1.0F, 0.5F};
    src.sample_rate = 48000U;
    src.channel_count = 2U;
    src.layout = IrChannelLayout::Stereo;
    const auto prep = prepare_impulse_response(src, reg);
    require(prep.ok(), "base IR prep failed");

    auto check_rejected = [&](const PreparedImpulseResponse& bad_ir, const char* msg) {
        auto bad_ptr = std::make_shared<PreparedImpulseResponse>(bad_ir);
        kestrel::BusMixerConfig cfg{};
        cfg.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux0";
        aux.convolution.enabled = true;
        aux.convolution.ir = bad_ptr;
        cfg.aux_buses.push_back(aux);
        const auto res = kestrel::build_bus_routing_plan(m, cfg);
        require(!res.ok() && res.error.code == kestrel::BusMixerErrorCode::InvalidConfig, msg);
    };

    // 1. Invalid sample_rate metadata
    {
        PreparedImpulseResponse bad = *prep.ir;
        bad.metadata.sample_rate = 44100U;
        check_rejected(bad, "invalid IR sample_rate must be rejected");
    }
    // 2. Zero ir_frames metadata
    {
        PreparedImpulseResponse bad = *prep.ir;
        bad.metadata.ir_frames = 0U;
        check_rejected(bad, "zero ir_frames must be rejected");
    }
    // 3. Invalid logical_bytes metadata
    {
        PreparedImpulseResponse bad = *prep.ir;
        bad.metadata.logical_bytes += 16U;
        check_rejected(bad, "mismatched logical_bytes must be rejected");
    }
    // 4. Invalid partition_count
    {
        PreparedImpulseResponse bad = *prep.ir;
        bad.metadata.partition_count = 2U;
        check_rejected(bad, "mismatched partition_count must be rejected");
    }
    // 5. Invalid IrChannelLayout
    {
        PreparedImpulseResponse bad = *prep.ir;
        bad.metadata.layout = static_cast<IrChannelLayout>(99U);
        check_rejected(bad, "invalid IrChannelLayout must be rejected");
    }

    // 6. Exact convolution-state budget boundary (below, exact, above) via internal seam
    {
        // Single 1-partition AuxConvolverState logical bytes = 2 * 1 * 513 * 2 * 4 + 28,736 = 36,944 B.
        constexpr std::size_t kSinglePartStateBytes = 36944U;
        kestrel::BusMixerConfig b_cfg{};
        b_cfg.enabled = true;
        kestrel::AuxBusDefinition e0{}, e1{}, d0{};
        e0.processing.id = "e0";
        e0.convolution.enabled = true;
        e0.convolution.ir = prep.ir;
        e1.processing.id = "e1";
        e1.convolution.enabled = true;
        e1.convolution.ir = prep.ir;
        d0.processing.id = "d0";
        d0.convolution.enabled = false;
        b_cfg.aux_buses.reserve(3U);
        b_cfg.aux_buses.push_back(e0);
        b_cfg.aux_buses.push_back(e1);
        b_cfg.aux_buses.push_back(d0);
        const auto b_plan = kestrel::build_bus_routing_plan(m, b_cfg);
        require(b_plan.ok(), "DSP-007d budget test plan failed");

        // Below limit (extra headroom) succeeds
        kestrel::BusMixerState below_st{};
        require(kestrel::detail::allocate_bus_mixer_state_with_budget(
                    *b_plan.plan, 1U, 128U, kestrel::kMaxMixerScratchBytes,
                    2U * kSinglePartStateBytes + 1024U, below_st).code ==
                    kestrel::BusMixerErrorCode::None,
                "DSP-007d below convolution state budget must succeed");

        // Exact limit succeeds (disabled return adds 0 bytes)
        kestrel::BusMixerState exact_st{};
        require(kestrel::detail::allocate_bus_mixer_state_with_budget(
                    *b_plan.plan, 1U, 128U, kestrel::kMaxMixerScratchBytes,
                    2U * kSinglePartStateBytes, exact_st).code ==
                    kestrel::BusMixerErrorCode::None,
                "DSP-007d exact convolution state budget must succeed");

        // 1 byte above limit (budget = 2 * kSinglePartStateBytes - 1) fails with MemoryBudgetExceeded
        // and leaves pre-existing BusMixerState unchanged
        kestrel::BusMixerState guard_st{};
        guard_st.block_size = 99U;
        require(kestrel::detail::allocate_bus_mixer_state_with_budget(
                    *b_plan.plan, 1U, 128U, kestrel::kMaxMixerScratchBytes,
                    2U * kSinglePartStateBytes - 1U, guard_st).code ==
                    kestrel::BusMixerErrorCode::MemoryBudgetExceeded,
                "DSP-007d exceeding convolution state budget must return MemoryBudgetExceeded");
        require(guard_st.block_size == 99U,
                "DSP-007d MemoryBudgetExceeded must leave pre-existing BusMixerState unchanged");
    }
}

} // namespace

int main() {
    try {
        test_direct_reference_and_partition_boundaries();
        test_block_size_invariance();
        test_channel_layouts_asymmetric();
        test_silence_reset_tail_and_errors();
        test_dsp007d_tail_accounting_regression();
        test_dsp007d_invalid_ir_metadata_and_layout();
        std::cout << "[PASS] kestrel_dsp_convolution_tests: direct-ref, partition boundaries, block-size invariance, Mono/Stereo/TrueStereo4, tail, and 0-alloc checks passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[FAIL] kestrel_dsp_convolution_tests: " << ex.what() << "\n";
        return 1;
    }
}
