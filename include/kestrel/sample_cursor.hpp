#pragma once

#include "kestrel/midi_scheduler.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/voice_engine.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace kestrel {

class ResamplerTable;

enum class InterpolationMode : std::uint8_t {
    Linear = 0,
    CubicHermite4 = 1,
    WindowedSinc32 = 2,
};

enum class PlaybackErrorCode : std::uint8_t {
    None = 0,
    InvalidBufferSize,
    InvalidAsset,
    InvalidSampleBounds,
    UnsupportedChannelCount,
    UnsupportedSampleRate,
    InvalidCursorState,
    NonFiniteSample,
    NonFiniteOutput,
    InvalidInterpolationMode,
    MissingResamplerTable,
};

/// Per-voice sample cursor matching KSE-005 v14 Section 6.1 layout.
/// Exact size is 48 bytes on 64-bit targets.
struct SampleCursor final {
    VoiceId voice_id{0U};        // 8 B
    std::size_t zone_index{0U};  // 8 B (64-bit)
    std::size_t asset_index{0U}; // 8 B (64-bit)
    double position_frames{0.0}; // 8 B
    double phase_increment{0.0}; // 8 B
    float linear_gain{1.0F};     // 4 B
    float pan{0.0F};             // 4 B
};

static_assert(
    sizeof(std::size_t) != 8U || sizeof(SampleCursor) == 48U,
    "SampleCursor must be exactly 48 bytes on 64-bit targets");

/// Initializes cursor from an active VoiceSnapshot and immutable SampleBank
/// for the fixed 48 kHz offline output contract.
/// Allocation-free, lock-free, and noexcept.
[[nodiscard]] PlaybackErrorCode initialize_sample_cursor(
    SampleCursor& cursor,
    const VoiceSnapshot& snapshot,
    const SampleBank& bank) noexcept;

/// Renders all active VoiceEngine slots for out_left.size() frames at the fixed
/// 48 kHz offline output contract, accumulating into out_left/out_right in
/// ascending slot_index order.
/// Immediately replaces cursors on VoiceId change (hard-cut steal policy).
/// Allocation-free, lock-free, and noexcept.
[[nodiscard]] PlaybackErrorCode render_active_voices_block(
    VoiceEngine& engine,
    const SampleBank& bank,
    std::span<SampleCursor> cursors,
    std::span<float> envelope_scratch,
    std::span<float> out_left,
    std::span<float> out_right,
    InterpolationMode interpolation_mode = InterpolationMode::Linear,
    const ResamplerTable* resampler_table = nullptr) noexcept;

} // namespace kestrel
