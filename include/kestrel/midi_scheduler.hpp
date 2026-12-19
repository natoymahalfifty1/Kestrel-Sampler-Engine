#pragma once

#include "kestrel/midi_file.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace kestrel {

inline constexpr std::uint32_t kOfflineOutputSampleRate = 48000U;
inline constexpr std::uint64_t kMaxRenderFrames = 48000ULL * 3600ULL; // 172,800,000 frames (1 hour)
inline constexpr std::uint64_t kMaxTickToFrameDenominator = 32767000000ULL; // 1,000,000 * 32,767
inline constexpr std::uint16_t kMaxSchedulerPpqn = 32767U;
inline constexpr std::uint32_t kMaxTempoMicroseconds = 16777215U; // 24-bit max

struct UInt128 final {
    std::uint64_t hi{0U};
    std::uint64_t lo{0U};
};

struct DivModResult final {
    std::uint64_t quotient{0U};
    std::uint64_t remainder{0U};
};

/// Exact portable C++20 64x64 -> 128-bit unsigned multiplication (no __int128).
[[nodiscard]] constexpr UInt128 mul_u64(
    const std::uint64_t a,
    const std::uint64_t b) noexcept {
    const std::uint64_t a_lo = a & 0xFFFFFFFFULL;
    const std::uint64_t a_hi = a >> 32U;
    const std::uint64_t b_lo = b & 0xFFFFFFFFULL;
    const std::uint64_t b_hi = b >> 32U;
    const std::uint64_t p00 = a_lo * b_lo;
    const std::uint64_t p01 = a_lo * b_hi;
    const std::uint64_t p10 = a_hi * b_lo;
    const std::uint64_t p11 = a_hi * b_hi;
    const std::uint64_t mid = (p00 >> 32U) + (p01 & 0xFFFFFFFFULL) + (p10 & 0xFFFFFFFFULL);
    const std::uint64_t lo = (p00 & 0xFFFFFFFFULL) | (mid << 32U);
    const std::uint64_t hi = p11 + (p01 >> 32U) + (p10 >> 32U) + (mid >> 32U);
    return UInt128{hi, lo};
}

/// Exact portable C++20 128 + 64 -> 128-bit unsigned addition.
[[nodiscard]] constexpr UInt128 add_u64(
    const UInt128 x,
    const std::uint64_t y) noexcept {
    const std::uint64_t lo = x.lo + y;
    const std::uint64_t hi = x.hi + ((lo < x.lo) ? 1ULL : 0ULL);
    return UInt128{hi, lo};
}

/// Exact portable C++20 128 / 64 division specialized for KSE-005 tick-to-frame conversion.
/// Precondition: 0 < d <= kMaxTickToFrameDenominator && n.hi < d.
/// Loop invariant: 0 <= r < d <= 32,767,000,000 < 2^35, so (r << 1U) | n_bit never overflows 64 bits.
[[nodiscard]] constexpr DivModResult divmod_u128_u64(
    const UInt128 n,
    const std::uint64_t d) noexcept {
    std::uint64_t q = 0ULL;
    std::uint64_t r = 0ULL;
    for (int bit = 127; bit >= 0; --bit) {
        const std::uint64_t n_bit = (bit >= 64) ? ((n.hi >> (bit - 64)) & 1ULL)
                                                : ((n.lo >> bit) & 1ULL);
        r = (r << 1U) | n_bit;
        q <<= 1U;
        if (r >= d) {
            r -= d;
            q |= 1ULL;
        }
    }
    return DivModResult{q, r};
}

enum class ScheduleErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    InvalidPpqn,
    InvalidTempo,
    UnsortedTempoMap,
    InvalidEventTick,
    TickOverflow,
    DurationLimitExceeded,
    ArithmeticOverflow,
};

struct ScheduleError final {
    ScheduleErrorCode code{ScheduleErrorCode::None};
    std::string message;
};

struct ScheduledMidiEvent final {
    std::uint64_t frame{0U};
    MidiEvent event;
};

struct MidiSchedule final {
    std::uint64_t eot_frame{0U};
    std::uint64_t final_remainder{0U};
    std::uint64_t denominator{0U};
    std::vector<ScheduledMidiEvent> events;
};

struct MidiScheduleResult final {
    std::optional<MidiSchedule> schedule;
    ScheduleError error;

    [[nodiscard]] bool ok() const noexcept {
        return schedule.has_value();
    }
};

/// Deterministically converts a parsed MidiSequence into 48 kHz output frame positions
/// using exact integer/rational arithmetic (zero floating-point timing accumulation).
/// Events quantized to frame N are intended to be applied before rendering sample N.
[[nodiscard]] MidiScheduleResult schedule_midi_sequence(
    const MidiSequence& sequence,
    std::uint64_t max_render_frames = kMaxRenderFrames);

} // namespace kestrel
