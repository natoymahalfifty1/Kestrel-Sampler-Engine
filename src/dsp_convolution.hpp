#pragma once

#include "kestrel/convolution_ir.hpp"
#include "convolution_ir_internal.hpp"
#include "dsp_fft.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace kestrel {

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
