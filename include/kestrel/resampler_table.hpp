#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace kestrel {

inline constexpr std::size_t kSincTaps = 32U;
inline constexpr std::size_t kSincHalfTaps = kSincTaps / 2U;
inline constexpr std::size_t kSincPhases = 256U;
inline constexpr std::size_t kSincCutoffBands = 5U;
inline constexpr double kSincKaiserBeta = 6.0;

/// Pre-built immutable 5-band, 256-phase, 32-tap Kaiser (beta=6.0) windowed-sinc
/// polyphase filter table (163,840 bytes / 160 KiB of coefficients).
/// Built once off-RT; all runtime accessors are const, noexcept, O(1), and allocation-free.
class ResamplerTable final {
public:
    using TapArray = std::array<float, kSincTaps>;
    using PhaseTable = std::array<TapArray, kSincPhases>;
    using BandTable = std::array<PhaseTable, kSincCutoffBands>;

    /// Off-RT factory. Returns nullptr on allocation failure.
    [[nodiscard]] static std::unique_ptr<const ResamplerTable> create() noexcept;

    /// Returns the cutoff ratio B_b for band b in [0, kSincCutoffBands - 1].
    [[nodiscard]] static constexpr double band_ratio(const std::size_t band) noexcept {
        constexpr std::array<double, kSincCutoffBands> kRatios = {1.0, 1.5, 2.0, 3.0, 4.0};
        return (band < kSincCutoffBands) ? kRatios[band] : kRatios.back();
    }

    /// Returns normalized cutoff frequency f_c(b) in cycles per source sample.
    [[nodiscard]] static constexpr double band_cutoff(const std::size_t band) noexcept {
        const double ratio = band_ratio(band);
        const double scaled = 0.45 / ((ratio > 1.0) ? ratio : 1.0);
        return (scaled < 0.45) ? scaled : 0.45;
    }

    /// Deterministically selects the smallest pre-built band ratio >= phase_increment.
    /// Clamps phase_increment > 4.0 to the highest pre-built band (4).
    [[nodiscard]] static constexpr std::size_t select_band(const double phase_increment) noexcept {
        if (phase_increment <= 1.0) {
            return 0U;
        }
        if (phase_increment <= 1.5) {
            return 1U;
        }
        if (phase_increment <= 2.0) {
            return 2U;
        }
        if (phase_increment <= 3.0) {
            return 3U;
        }
        return 4U;
    }

    /// Returns immutable 32-tap coefficient span for (band, phase).
    /// Out-of-range indices are clamped defensively.
    [[nodiscard]] std::span<const float, kSincTaps> phase_coeffs(
        const std::size_t band,
        const std::size_t phase) const noexcept {
        const std::size_t safe_band = (band < kSincCutoffBands) ? band : (kSincCutoffBands - 1U);
        const std::size_t safe_phase = (phase < kSincPhases) ? phase : (kSincPhases - 1U);
        return std::span<const float, kSincTaps>(bands_[safe_band][safe_phase]);
    }

    [[nodiscard]] static constexpr std::size_t memory_bytes() noexcept {
        return sizeof(BandTable);
    }

private:
    ResamplerTable() noexcept = default;
    void populate() noexcept;

    BandTable bands_{};
};

static_assert(
    ResamplerTable::memory_bytes() == kSincCutoffBands * kSincPhases * kSincTaps * sizeof(float),
    "ResamplerTable coefficient storage must be packed (163,840 bytes)");
static_assert(
    ResamplerTable::memory_bytes() == 163840U,
    "ResamplerTable coefficient storage must be exactly 160 KiB");

} // namespace kestrel
