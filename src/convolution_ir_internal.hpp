#pragma once

#include "kestrel/convolution_ir.hpp"
#include "kestrel/wav_reader.hpp"
#include "dsp_fft.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace kestrel {

struct PreparedIrMetadata final {
    std::size_t ir_frames{0U};
    std::size_t partition_count{0U};
    std::size_t logical_bytes{0U};
    std::uint32_t sample_rate{kConvolutionSampleRate};
    IrChannelLayout layout{IrChannelLayout::Stereo};
    std::uint8_t path_count{0U};
};

static_assert(
    sizeof(std::size_t) != 8U || sizeof(PreparedIrMetadata) == 32U,
    "PreparedIrMetadata must be exactly 32 bytes on 64-bit targets");

/// Immutable prepared impulse response stored behind std::shared_ptr<const PreparedImpulseResponse>.
/// Spectra layout: path-major, partition-major, bin-major:
///   index(path, partition, bin) = ((path * partition_count) + partition) * kConvolutionComplexBins + bin
struct PreparedImpulseResponse final {
    PreparedIrMetadata metadata{};
    detail::TwiddleTable twiddles{};
    std::vector<float> spectra_re;
    std::vector<float> spectra_im;
};

namespace detail {

[[nodiscard]] constexpr std::size_t ir_spectrum_index(
    const std::size_t path,
    const std::size_t partition,
    const std::size_t bin,
    const std::size_t partition_count) noexcept {
    return ((path * partition_count) + partition) * kConvolutionComplexBins + bin;
}

[[nodiscard]] bool checked_mul_size(std::size_t a, std::size_t b, std::size_t& out) noexcept;
[[nodiscard]] bool checked_add_size(std::size_t a, std::size_t b, std::size_t& out) noexcept;

/// Computes exact integer ceiling dst_frames = (src_frames * 48000 + src_rate - 1) / src_rate.
[[nodiscard]] bool compute_resampled_frame_count(
    std::uint64_t src_frames,
    std::uint32_t src_rate,
    std::size_t& out_dst_frames) noexcept;

/// Computes exact logical IR byte budget:
///   (path_count * partition_count * 513 * 2 * sizeof(float)) + sizeof(TwiddleTable) + 32
[[nodiscard]] bool compute_persistent_ir_bytes(
    std::size_t path_count,
    std::size_t partition_count,
    std::size_t& out_bytes) noexcept;

/// Compares Pass 1 and Pass 2 WavMetadata across all fields for TOCTOU protection.
[[nodiscard]] bool wav_metadata_matches(
    const WavMetadata& a,
    const WavMetadata& b) noexcept;

struct ConvolutionIrTestHooks final {
    std::function<WavMetadataResult(const std::filesystem::path&, std::size_t)> read_metadata;
    std::function<WavDecodeResult(const std::filesystem::path&, std::size_t)> decode_wav;
    std::function<void()> on_prep_lock_acquired;
    bool fail_candidate_alloc{false};
    bool fail_spectrum_alloc{false};
    bool fail_fft_prep{false};
    bool fail_shared_ptr_control_block{false};
};

[[nodiscard]] PrepareIrResult prepare_impulse_response_with_hooks(
    const ConvolutionIrSource& source,
    ConvolutionIrRegistry& registry,
    const ConvolutionIrTestHooks* hooks);

} // namespace detail

} // namespace kestrel
