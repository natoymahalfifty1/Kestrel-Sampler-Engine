#pragma once

#include "kestrel/convolution_ir.hpp"
#include "convolution_ir_internal.hpp"
#include "dsp_fft.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace kestrel {

struct AuxConvolverMetadata final {
    std::uint64_t remaining_tail_frames{0U};
    std::size_t fifo_pos{0U};
    std::size_t fdl_head{0U};
    std::size_t partition_count{0U};
    std::size_t ir_frames{0U};
    float wet_trim_linear{1.0F};
    IrChannelLayout layout{IrChannelLayout::Stereo};
};

static_assert(
    sizeof(std::size_t) != 8U || sizeof(AuxConvolverMetadata) == 48U,
    "AuxConvolverMetadata must be exactly 48 bytes on 64-bit targets");

/// Per-instance runtime state for Uniform Partitioned Overlap-Save (UPOLS)
/// convolution (B = 512, N = 1024, K = 513).
struct AuxConvolverState final {
    AuxConvolverMetadata metadata{};
    std::vector<float> fdl_re;              // 2 * partition_count * 513
    std::vector<float> fdl_im;              // 2 * partition_count * 513
    std::vector<float> input_fifo_l;        // 512
    std::vector<float> input_fifo_r;        // 512
    std::vector<float> prev_input_l;        // 512
    std::vector<float> prev_input_r;        // 512
    std::vector<float> output_fifo_l;       // 512 (pre-zeroed for B-frame latency)
    std::vector<float> output_fifo_r;       // 512 (pre-zeroed for B-frame latency)
    std::vector<float> fft_time_work;       // 1024
    std::vector<float> fft_complex_work_re; // 512
    std::vector<float> fft_complex_work_im; // 512
    std::vector<float> accum_spec_l_re;     // 513
    std::vector<float> accum_spec_l_im;     // 513
    std::vector<float> accum_spec_r_re;     // 513
    std::vector<float> accum_spec_r_im;     // 513

    void swap(AuxConvolverState& other) noexcept;
};

static_assert(noexcept(std::declval<AuxConvolverState&>().swap(std::declval<AuxConvolverState&>())));

namespace detail {

enum class ConvolverProcessStatus : std::uint8_t {
    Ok = 0,
    InvalidState,
    NonFiniteInput,
    NonFiniteOutput,
};

[[nodiscard]] constexpr std::size_t fdl_spectrum_index(
    const std::size_t stream,
    const std::size_t slot,
    const std::size_t bin,
    const std::size_t partition_count) noexcept {
    return ((stream * partition_count) + slot) * kConvolutionComplexBins + bin;
}

/// Computes exact logical AuxConvolverState bytes (FDL + 28,688 B FIFOs/work + 48 B metadata).
[[nodiscard]] bool compute_aux_convolver_state_bytes(
    std::size_t partition_count,
    std::size_t& out_bytes) noexcept;

/// Off-RT: allocates and zero-initializes AuxConvolverState for `ir` using atomic candidate swap.
[[nodiscard]] bool allocate_aux_convolver_state(
    const PreparedImpulseResponse& ir,
    float wet_trim_linear,
    AuxConvolverState& out_state) noexcept;

/// RT-safe: zeros all FDL/FIFO/work buffers and resets scalar counters without allocation.
void reset_aux_convolver_state(AuxConvolverState& state) noexcept;

/// RT-safe O(1): validates structural invariants and vector dimensions against `ir`.
[[nodiscard]] bool validate_aux_convolver_state(
    const PreparedImpulseResponse& ir,
    const AuxConvolverState& state) noexcept;

/// RT-safe (allocation-free, lock-free, noexcept): processes `in_left`/`in_right`
/// through UPOLS convolution and writes `out_left`/`out_right` (supports arbitrary
/// `frame_count >= 1`, bit-exact across all block sizes).
[[nodiscard]] ConvolverProcessStatus process_aux_convolver_block(
    const PreparedImpulseResponse& ir,
    AuxConvolverState& state,
    std::span<const float> in_left,
    std::span<const float> in_right,
    std::span<float> out_left,
    std::span<float> out_right) noexcept;

} // namespace detail

} // namespace kestrel
