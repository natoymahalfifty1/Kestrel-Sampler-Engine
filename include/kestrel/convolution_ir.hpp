#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace kestrel {

inline constexpr std::uint32_t kConvolutionSampleRate = 48000U;
inline constexpr std::uint32_t kMinIrSampleRate = 8000U;
inline constexpr std::uint32_t kMaxIrSampleRate = 192000U;
inline constexpr std::size_t kConvolutionPartitionSize = 512U;
inline constexpr std::size_t kConvolutionFftSize = 1024U;
inline constexpr std::size_t kConvolutionComplexBins = 513U;
inline constexpr double kMaxIrDurationSeconds = 5.0;
inline constexpr std::size_t kMaxIrFrames = 240000U;
inline constexpr std::size_t kMaxIrWavFileBytes = 16ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxConvolutionIrBytes = 32ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxConcurrentIrPreparations = 1U;

enum class IrChannelLayout : std::uint8_t {
    Mono = 0,        // 1-channel WAV -> 1 path (shared L/R)
    Stereo = 1,      // 2-channel WAV -> 2 paths (L->L, R->R)
    TrueStereo4 = 2, // 4-channel WAV (L->L, L->R, R->L, R->R) -> 4 paths
};

enum class ConvolutionErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    FileNotFound,
    IoError,
    InvalidWav,
    UnsupportedFormat,
    InvalidSampleRate,
    InvalidChannelLayout,
    EmptyImpulseResponse,
    IrDurationExceeded,
    NonFiniteSamples,
    PeakThresholdExceeded,
    InvalidPartitionDimensions,
    FftPreparationFailed,
    MemoryBudgetExceeded,
    AllocationFailed,
};

struct ConvolutionIrSource final {
    std::filesystem::path file_path;        // Mutually exclusive with interleaved_samples
    std::vector<float> interleaved_samples; // Inline synthetic/test IR
    std::uint32_t sample_rate{kConvolutionSampleRate};
    std::uint16_t channel_count{0U};
    IrChannelLayout layout{IrChannelLayout::Stereo};
    float max_allowed_peak{1.0F}; // Finite, (0.0F, 1.0F]
    bool allow_resample{true};
};

struct PreparedImpulseResponse; // Opaque immutable shared handle
struct PrepareIrResult;

namespace detail {
struct ConvolutionIrRegistryAccess;
} // namespace detail

/// Off-RT handle to an engine-wide aggregate IR budget domain.
/// Handles copied from the same root share one RegistryState.
class ConvolutionIrRegistry final {
public:
    struct RegistryState;

    /// Creates an independent engine-level budget domain (clamped to <= kMaxConvolutionIrBytes).
    explicit ConvolutionIrRegistry(std::size_t max_bytes = kMaxConvolutionIrBytes);
    ConvolutionIrRegistry(const ConvolutionIrRegistry&) noexcept = default;
    ConvolutionIrRegistry& operator=(const ConvolutionIrRegistry&) noexcept = default;
    ConvolutionIrRegistry(ConvolutionIrRegistry&&) noexcept = default;
    ConvolutionIrRegistry& operator=(ConvolutionIrRegistry&&) noexcept = default;
    ~ConvolutionIrRegistry() = default;

    [[nodiscard]] std::size_t capacity_bytes() const noexcept;
    [[nodiscard]] std::size_t reserved_bytes() const noexcept;

private:
    friend struct detail::ConvolutionIrRegistryAccess;
    friend PrepareIrResult prepare_impulse_response(
        const ConvolutionIrSource& source,
        ConvolutionIrRegistry& registry);

    std::shared_ptr<RegistryState> state_;
};

struct PrepareIrResult final {
    std::shared_ptr<const PreparedImpulseResponse> ir;
    ConvolutionErrorCode error{ConvolutionErrorCode::None};
    std::string message;

    [[nodiscard]] bool ok() const noexcept { return ir != nullptr; }
};

/// Off-RT only: validates, loads/resamples to 48 kHz, partitions, computes immutable
/// spectra, reserves persistent IR bytes in `registry`, and publishes an immutable handle.
[[nodiscard]] PrepareIrResult prepare_impulse_response(
    const ConvolutionIrSource& source,
    ConvolutionIrRegistry& registry);

} // namespace kestrel
