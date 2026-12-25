#include "dsp_convolution.hpp"

#include <algorithm>
#include <cmath>
#include <new>
#include <utility>

namespace kestrel {

void AuxConvolverState::swap(AuxConvolverState& other) noexcept {
    using std::swap;
    swap(metadata, other.metadata);
    fdl_re.swap(other.fdl_re);
    fdl_im.swap(other.fdl_im);
    input_fifo_l.swap(other.input_fifo_l);
    input_fifo_r.swap(other.input_fifo_r);
    prev_input_l.swap(other.prev_input_l);
    prev_input_r.swap(other.prev_input_r);
    output_fifo_l.swap(other.output_fifo_l);
    output_fifo_r.swap(other.output_fifo_r);
    fft_time_work.swap(other.fft_time_work);
    fft_complex_work_re.swap(other.fft_complex_work_re);
    fft_complex_work_im.swap(other.fft_complex_work_im);
    accum_spec_l_re.swap(other.accum_spec_l_re);
    accum_spec_l_im.swap(other.accum_spec_l_im);
    accum_spec_r_re.swap(other.accum_spec_r_re);
    accum_spec_r_im.swap(other.accum_spec_r_im);
}

namespace detail {

namespace {

inline constexpr std::size_t kConvolverScratchPayloadBytes =
    (6U * kConvolutionPartitionSize * sizeof(float)) + // input_fifo l/r, prev_input l/r, output_fifo l/r
    (kConvolutionFftSize * sizeof(float)) +            // fft_time_work
    (2U * kComplexFftSize * sizeof(float)) +           // fft_complex_work re/im
    (4U * kConvolutionComplexBins * sizeof(float));    // accum_spec l/r re/im

static_assert(
    kConvolverScratchPayloadBytes == 28688U,
    "AuxConvolverState FIFOs + work scratch must be exactly 28,688 bytes");

[[nodiscard]] bool accumulate_path_into_channel(
    const float* const fdl_re_slot,
    const float* const fdl_im_slot,
    const float* const ir_re_part,
    const float* const ir_im_part,
    float* const accum_re,
    float* const accum_im) noexcept {
    for (std::size_t b = 0U; b < kConvolutionComplexBins; ++b) {
        const float xr = fdl_re_slot[b];
        const float xi = fdl_im_slot[b];
        const float hr = ir_re_part[b];
        const float hi = ir_im_part[b];
        if (!std::isfinite(xr) || !std::isfinite(xi)) {
            return false;
        }
        const double pr = (static_cast<double>(xr) * static_cast<double>(hr)) -
                          (static_cast<double>(xi) * static_cast<double>(hi));
        const double pi = (static_cast<double>(xr) * static_cast<double>(hi)) +
                          (static_cast<double>(xi) * static_cast<double>(hr));
        const float ar = static_cast<float>(static_cast<double>(accum_re[b]) + pr);
        const float ai = static_cast<float>(static_cast<double>(accum_im[b]) + pi);
        if (!std::isfinite(ar) || !std::isfinite(ai)) {
            return false;
        }
        accum_re[b] = ar;
        accum_im[b] = ai;
    }
    return true;
}

[[nodiscard]] bool run_upols_hop(
    const PreparedImpulseResponse& ir,
    AuxConvolverState& state) noexcept {
    const std::size_t part_count = state.metadata.partition_count;
    const std::size_t head = state.metadata.fdl_head;

    const std::span<float, kConvolutionFftSize> time_work(
        state.fft_time_work.data(), kConvolutionFftSize);
    const std::span<float, kComplexFftSize> work_re(
        state.fft_complex_work_re.data(), kComplexFftSize);
    const std::span<float, kComplexFftSize> work_im(
        state.fft_complex_work_im.data(), kComplexFftSize);

    // 1. Forward RFFT for L (stream 0) and R (stream 1) into FDL[stream, head].
    const std::size_t fdl_off_l = fdl_spectrum_index(0U, head, 0U, part_count);
    std::copy_n(state.prev_input_l.data(), kConvolutionPartitionSize, state.fft_time_work.data());
    std::copy_n(state.input_fifo_l.data(), kConvolutionPartitionSize,
                state.fft_time_work.data() + kConvolutionPartitionSize);
    RealFft::forward(
        ir.twiddles,
        time_work,
        std::span<float, kConvolutionComplexBins>(state.fdl_re.data() + fdl_off_l, kConvolutionComplexBins),
        std::span<float, kConvolutionComplexBins>(state.fdl_im.data() + fdl_off_l, kConvolutionComplexBins),
        work_re,
        work_im);

    const std::size_t fdl_off_r = fdl_spectrum_index(1U, head, 0U, part_count);
    std::copy_n(state.prev_input_r.data(), kConvolutionPartitionSize, state.fft_time_work.data());
    std::copy_n(state.input_fifo_r.data(), kConvolutionPartitionSize,
                state.fft_time_work.data() + kConvolutionPartitionSize);
    RealFft::forward(
        ir.twiddles,
        time_work,
        std::span<float, kConvolutionComplexBins>(state.fdl_re.data() + fdl_off_r, kConvolutionComplexBins),
        std::span<float, kConvolutionComplexBins>(state.fdl_im.data() + fdl_off_r, kConvolutionComplexBins),
        work_re,
        work_im);

    // 2. Zero-initialize output spectrum accumulators (Convention B).
    std::fill_n(state.accum_spec_l_re.data(), kConvolutionComplexBins, 0.0F);
    std::fill_n(state.accum_spec_l_im.data(), kConvolutionComplexBins, 0.0F);
    std::fill_n(state.accum_spec_r_re.data(), kConvolutionComplexBins, 0.0F);
    std::fill_n(state.accum_spec_r_im.data(), kConvolutionComplexBins, 0.0F);

    // 3. Accumulate p = 0 .. P - 1 in ascending order.
    const IrChannelLayout layout = ir.metadata.layout;
    for (std::size_t p = 0U; p < part_count; ++p) {
        const std::size_t sum = head + p;
        const std::size_t slot = (sum >= part_count) ? (sum - part_count) : sum;

        const std::size_t xl_off = fdl_spectrum_index(0U, slot, 0U, part_count);
        const std::size_t xr_off = fdl_spectrum_index(1U, slot, 0U, part_count);

        const float* const xl_re = state.fdl_re.data() + xl_off;
        const float* const xl_im = state.fdl_im.data() + xl_off;
        const float* const xr_re = state.fdl_re.data() + xr_off;
        const float* const xr_im = state.fdl_im.data() + xr_off;

        if (layout == IrChannelLayout::Mono) {
            const std::size_t h0_off = ir_spectrum_index(0U, p, 0U, part_count);
            const float* const h0_re = ir.spectra_re.data() + h0_off;
            const float* const h0_im = ir.spectra_im.data() + h0_off;
            if (!accumulate_path_into_channel(
                    xl_re, xl_im, h0_re, h0_im, state.accum_spec_l_re.data(), state.accum_spec_l_im.data()) ||
                !accumulate_path_into_channel(
                    xr_re, xr_im, h0_re, h0_im, state.accum_spec_r_re.data(), state.accum_spec_r_im.data())) {
                return false;
            }
        } else if (layout == IrChannelLayout::Stereo) {
            const std::size_t hl_off = ir_spectrum_index(0U, p, 0U, part_count);
            const std::size_t hr_off = ir_spectrum_index(1U, p, 0U, part_count);
            if (!accumulate_path_into_channel(
                    xl_re, xl_im, ir.spectra_re.data() + hl_off, ir.spectra_im.data() + hl_off,
                    state.accum_spec_l_re.data(), state.accum_spec_l_im.data()) ||
                !accumulate_path_into_channel(
                    xr_re, xr_im, ir.spectra_re.data() + hr_off, ir.spectra_im.data() + hr_off,
                    state.accum_spec_r_re.data(), state.accum_spec_r_im.data())) {
                return false;
            }
        } else {
            // TrueStereo4: 0=LL, 1=LR, 2=RL, 3=RR -> y_L = (L*LL)+(R*RL), y_R = (L*LR)+(R*RR).
            const std::size_t hll_off = ir_spectrum_index(0U, p, 0U, part_count);
            const std::size_t hlr_off = ir_spectrum_index(1U, p, 0U, part_count);
            const std::size_t hrl_off = ir_spectrum_index(2U, p, 0U, part_count);
            const std::size_t hrr_off = ir_spectrum_index(3U, p, 0U, part_count);
            if (!accumulate_path_into_channel(
                    xl_re, xl_im, ir.spectra_re.data() + hll_off, ir.spectra_im.data() + hll_off,
                    state.accum_spec_l_re.data(), state.accum_spec_l_im.data()) ||
                !accumulate_path_into_channel(
                    xr_re, xr_im, ir.spectra_re.data() + hrl_off, ir.spectra_im.data() + hrl_off,
                    state.accum_spec_l_re.data(), state.accum_spec_l_im.data()) ||
                !accumulate_path_into_channel(
                    xl_re, xl_im, ir.spectra_re.data() + hlr_off, ir.spectra_im.data() + hlr_off,
                    state.accum_spec_r_re.data(), state.accum_spec_r_im.data()) ||
                !accumulate_path_into_channel(
                    xr_re, xr_im, ir.spectra_re.data() + hrr_off, ir.spectra_im.data() + hrr_off,
                    state.accum_spec_r_re.data(), state.accum_spec_r_im.data())) {
                return false;
            }
        }
    }

    // 4. Advance FDL ring head backward modulo P.
    state.metadata.fdl_head = (head == 0U) ? (part_count - 1U) : (head - 1U);

    // 5. Inverse RFFT and overlap-save discard [0..511] -> output_fifo [512..1023].
    RealFft::inverse(
        ir.twiddles,
        std::span<const float, kConvolutionComplexBins>(state.accum_spec_l_re.data(), kConvolutionComplexBins),
        std::span<const float, kConvolutionComplexBins>(state.accum_spec_l_im.data(), kConvolutionComplexBins),
        time_work,
        work_re,
        work_im);
    for (std::size_t i = 0U; i < kConvolutionPartitionSize; ++i) {
        const float y = state.fft_time_work[kConvolutionPartitionSize + i];
        if (!std::isfinite(y)) {
            return false;
        }
        state.output_fifo_l[i] = y;
    }

    RealFft::inverse(
        ir.twiddles,
        std::span<const float, kConvolutionComplexBins>(state.accum_spec_r_re.data(), kConvolutionComplexBins),
        std::span<const float, kConvolutionComplexBins>(state.accum_spec_r_im.data(), kConvolutionComplexBins),
        time_work,
        work_re,
        work_im);
    for (std::size_t i = 0U; i < kConvolutionPartitionSize; ++i) {
        const float y = state.fft_time_work[kConvolutionPartitionSize + i];
        if (!std::isfinite(y)) {
            return false;
        }
        state.output_fifo_r[i] = y;
    }

    // 6. Shift input_fifo -> prev_input and reset fifo_pos.
    std::copy_n(state.input_fifo_l.data(), kConvolutionPartitionSize, state.prev_input_l.data());
    std::copy_n(state.input_fifo_r.data(), kConvolutionPartitionSize, state.prev_input_r.data());
    state.metadata.fifo_pos = 0U;
    return true;
}

} // namespace

bool compute_aux_convolver_state_bytes(
    const std::size_t partition_count,
    std::size_t& out_bytes) noexcept {
    if (partition_count == 0U) {
        return false;
    }
    std::size_t stream_parts = 0U;
    std::size_t fdl_bins = 0U;
    std::size_t fdl_bytes = 0U;
    std::size_t with_scratch = 0U;
    if (!checked_mul_size(2U, partition_count, stream_parts) ||
        !checked_mul_size(stream_parts, kConvolutionComplexBins, fdl_bins) ||
        !checked_mul_size(fdl_bins, 2U * sizeof(float), fdl_bytes) ||
        !checked_add_size(fdl_bytes, kConvolverScratchPayloadBytes, with_scratch) ||
        !checked_add_size(with_scratch, sizeof(AuxConvolverMetadata), out_bytes)) {
        return false;
    }
    return true;
}

bool allocate_aux_convolver_state(
    const PreparedImpulseResponse& ir,
    const float wet_trim_linear,
    AuxConvolverState& out_state) noexcept {
    if (ir.metadata.partition_count == 0U || ir.metadata.ir_frames == 0U ||
        !std::isfinite(wet_trim_linear)) {
        return false;
    }
    const std::size_t part_count = ir.metadata.partition_count;
    std::size_t fdl_elems = 0U;
    if (!checked_mul_size(2U, part_count, fdl_elems) ||
        !checked_mul_size(fdl_elems, kConvolutionComplexBins, fdl_elems)) {
        return false;
    }

    try {
        AuxConvolverState candidate{};
        candidate.metadata.remaining_tail_frames = 0U;
        candidate.metadata.fifo_pos = 0U;
        candidate.metadata.fdl_head = 0U;
        candidate.metadata.partition_count = part_count;
        candidate.metadata.ir_frames = ir.metadata.ir_frames;
        candidate.metadata.wet_trim_linear = wet_trim_linear;
        candidate.metadata.layout = ir.metadata.layout;

        candidate.fdl_re.assign(fdl_elems, 0.0F);
        candidate.fdl_im.assign(fdl_elems, 0.0F);
        candidate.input_fifo_l.assign(kConvolutionPartitionSize, 0.0F);
        candidate.input_fifo_r.assign(kConvolutionPartitionSize, 0.0F);
        candidate.prev_input_l.assign(kConvolutionPartitionSize, 0.0F);
        candidate.prev_input_r.assign(kConvolutionPartitionSize, 0.0F);
        candidate.output_fifo_l.assign(kConvolutionPartitionSize, 0.0F);
        candidate.output_fifo_r.assign(kConvolutionPartitionSize, 0.0F);
        candidate.fft_time_work.assign(kConvolutionFftSize, 0.0F);
        candidate.fft_complex_work_re.assign(kComplexFftSize, 0.0F);
        candidate.fft_complex_work_im.assign(kComplexFftSize, 0.0F);
        candidate.accum_spec_l_re.assign(kConvolutionComplexBins, 0.0F);
        candidate.accum_spec_l_im.assign(kConvolutionComplexBins, 0.0F);
        candidate.accum_spec_r_re.assign(kConvolutionComplexBins, 0.0F);
        candidate.accum_spec_r_im.assign(kConvolutionComplexBins, 0.0F);

        out_state.swap(candidate);
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    } catch (const std::length_error&) {
        return false;
    }
}

void reset_aux_convolver_state(AuxConvolverState& state) noexcept {
    std::fill(state.fdl_re.begin(), state.fdl_re.end(), 0.0F);
    std::fill(state.fdl_im.begin(), state.fdl_im.end(), 0.0F);
    std::fill(state.input_fifo_l.begin(), state.input_fifo_l.end(), 0.0F);
    std::fill(state.input_fifo_r.begin(), state.input_fifo_r.end(), 0.0F);
    std::fill(state.prev_input_l.begin(), state.prev_input_l.end(), 0.0F);
    std::fill(state.prev_input_r.begin(), state.prev_input_r.end(), 0.0F);
    std::fill(state.output_fifo_l.begin(), state.output_fifo_l.end(), 0.0F);
    std::fill(state.output_fifo_r.begin(), state.output_fifo_r.end(), 0.0F);
    std::fill(state.fft_time_work.begin(), state.fft_time_work.end(), 0.0F);
    std::fill(state.fft_complex_work_re.begin(), state.fft_complex_work_re.end(), 0.0F);
    std::fill(state.fft_complex_work_im.begin(), state.fft_complex_work_im.end(), 0.0F);
    std::fill(state.accum_spec_l_re.begin(), state.accum_spec_l_re.end(), 0.0F);
    std::fill(state.accum_spec_l_im.begin(), state.accum_spec_l_im.end(), 0.0F);
    std::fill(state.accum_spec_r_re.begin(), state.accum_spec_r_re.end(), 0.0F);
    std::fill(state.accum_spec_r_im.begin(), state.accum_spec_r_im.end(), 0.0F);
    state.metadata.remaining_tail_frames = 0U;
    state.metadata.fifo_pos = 0U;
    state.metadata.fdl_head = 0U;
}

bool validate_aux_convolver_state(
    const PreparedImpulseResponse& ir,
    const AuxConvolverState& state) noexcept {
    const std::size_t part_count = ir.metadata.partition_count;
    if (part_count == 0U || ir.metadata.ir_frames == 0U) {
        return false;
    }
    const std::size_t path_count = static_cast<std::size_t>(ir.metadata.path_count);
    std::size_t expected_ir_bins = 0U;
    std::size_t expected_fdl_bins = 0U;
    if (!checked_mul_size(path_count, part_count, expected_ir_bins) ||
        !checked_mul_size(expected_ir_bins, kConvolutionComplexBins, expected_ir_bins) ||
        !checked_mul_size(2U, part_count, expected_fdl_bins) ||
        !checked_mul_size(expected_fdl_bins, kConvolutionComplexBins, expected_fdl_bins)) {
        return false;
    }
    if (ir.spectra_re.size() != expected_ir_bins || ir.spectra_im.size() != expected_ir_bins) {
        return false;
    }
    if (state.metadata.partition_count != part_count ||
        state.metadata.ir_frames != ir.metadata.ir_frames ||
        state.metadata.layout != ir.metadata.layout ||
        !std::isfinite(state.metadata.wet_trim_linear) ||
        state.metadata.fifo_pos >= kConvolutionPartitionSize ||
        state.metadata.fdl_head >= part_count) {
        return false;
    }
    return state.fdl_re.size() == expected_fdl_bins &&
           state.fdl_im.size() == expected_fdl_bins &&
           state.input_fifo_l.size() == kConvolutionPartitionSize &&
           state.input_fifo_r.size() == kConvolutionPartitionSize &&
           state.prev_input_l.size() == kConvolutionPartitionSize &&
           state.prev_input_r.size() == kConvolutionPartitionSize &&
           state.output_fifo_l.size() == kConvolutionPartitionSize &&
           state.output_fifo_r.size() == kConvolutionPartitionSize &&
           state.fft_time_work.size() == kConvolutionFftSize &&
           state.fft_complex_work_re.size() == kComplexFftSize &&
           state.fft_complex_work_im.size() == kComplexFftSize &&
           state.accum_spec_l_re.size() == kConvolutionComplexBins &&
           state.accum_spec_l_im.size() == kConvolutionComplexBins &&
           state.accum_spec_r_re.size() == kConvolutionComplexBins &&
           state.accum_spec_r_im.size() == kConvolutionComplexBins;
}

ConvolverProcessStatus process_aux_convolver_block(
    const PreparedImpulseResponse& ir,
    AuxConvolverState& state,
    const std::span<const float> in_left,
    const std::span<const float> in_right,
    const std::span<float> out_left,
    const std::span<float> out_right) noexcept {
    if (!validate_aux_convolver_state(ir, state)) {
        return ConvolverProcessStatus::InvalidState;
    }
    const std::size_t frame_count = in_left.size();
    if (in_right.size() != frame_count || out_left.size() != frame_count || out_right.size() != frame_count) {
        return ConvolverProcessStatus::InvalidState;
    }
    if (frame_count == 0U) {
        return ConvolverProcessStatus::Ok;
    }

    // Step 1: Inspect input samples (finiteness + last non-zero offset f_last).
    bool has_nonzero = false;
    std::size_t f_last = 0U;
    for (std::size_t f = 0U; f < frame_count; ++f) {
        const float il = in_left[f];
        const float ir_s = in_right[f];
        if (!std::isfinite(il) || !std::isfinite(ir_s)) {
            return ConvolverProcessStatus::NonFiniteInput;
        }
        if (il != 0.0F || ir_s != 0.0F) {
            has_nonzero = true;
            f_last = f;
        }
    }

    // Step 2: Process sample-by-sample through FIFOs and B-frame UPOLS hops (in-place safe).
    const float trim = state.metadata.wet_trim_linear;
    for (std::size_t f = 0U; f < frame_count; ++f) {
        const std::size_t pos = state.metadata.fifo_pos;
        const float in_l_val = in_left[f];
        const float in_r_val = in_right[f];
        const float ol = state.output_fifo_l[pos] * trim;
        const float or_s = state.output_fifo_r[pos] * trim;
        if (!std::isfinite(ol) || !std::isfinite(or_s)) {
            return ConvolverProcessStatus::NonFiniteOutput;
        }
        out_left[f] = ol;
        out_right[f] = or_s;

        state.input_fifo_l[pos] = in_l_val;
        state.input_fifo_r[pos] = in_r_val;
        state.metadata.fifo_pos = pos + 1U;

        if (state.metadata.fifo_pos == kConvolutionPartitionSize) {
            if (!run_upols_hop(ir, state)) {
                return ConvolverProcessStatus::NonFiniteOutput;
            }
        }
    }

    // Step 3: Update remaining_tail_frames using exact timeline max(decayed_prev, new_tail).
    const std::uint64_t fc = static_cast<std::uint64_t>(frame_count);
    const std::uint64_t decayed_prev =
        (state.metadata.remaining_tail_frames > fc)
            ? (state.metadata.remaining_tail_frames - fc)
            : 0ULL;
    if (has_nonzero) {
        const std::uint64_t full_tail =
            static_cast<std::uint64_t>(kConvolutionPartitionSize) +
            static_cast<std::uint64_t>(ir.metadata.ir_frames) - 1ULL;
        const std::uint64_t elapsed_in_block = static_cast<std::uint64_t>((frame_count - 1U) - f_last);
        const std::uint64_t new_tail =
            (full_tail > elapsed_in_block) ? (full_tail - elapsed_in_block) : 0ULL;
        state.metadata.remaining_tail_frames = std::max(decayed_prev, new_tail);
    } else {
        state.metadata.remaining_tail_frames = decayed_prev;
    }

    return ConvolverProcessStatus::Ok;
}

} // namespace detail

} // namespace kestrel
