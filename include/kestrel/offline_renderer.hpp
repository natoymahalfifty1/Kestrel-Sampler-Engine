#pragma once

#include "kestrel/audio_buffer.hpp"
#include "kestrel/bus_mixer.hpp"
#include "kestrel/filter_svf.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/midi_scheduler.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/sample_cursor.hpp"
#include "kestrel/voice_engine.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace kestrel {

inline constexpr std::size_t kDefaultRenderBlockSize = 128U;
inline constexpr std::size_t kMaxRenderBlockSize = 4096U;
inline constexpr std::uint64_t kMaxBufferRenderFrames = 48000ULL * 300ULL;
inline constexpr std::uint64_t kMaxTailFrames = 48000ULL * 60ULL;

enum class RenderErrorCode : std::uint8_t {
    None = 0,
    InvalidConfig,
    EngineCreateFailed,
    SelectorBuildFailed,
    SampleBankMismatch,
    VoiceEventFailed,
    DurationLimitExceeded,
    MemoryBudgetExceeded,
    NonFiniteOutput,
    OutputTooLarge,
    OutputWriteFailed,
};

struct RenderError final {
    RenderErrorCode code{RenderErrorCode::None};
    std::string message;
};

struct OfflineRenderConfig final {
    std::size_t block_size{kDefaultRenderBlockSize};
    std::uint64_t max_render_frames{kMaxRenderFrames};
    std::uint64_t max_buffer_render_frames{kMaxBufferRenderFrames};
    std::uint64_t max_tail_frames{kMaxTailFrames};
    bool auto_all_notes_off_at_eot{true};
    bool fail_on_missing_or_ambiguous_zone{true};
    ZoneSelectorLimits selector_limits{};
    VoiceEngineConfig voice_config{};
    InterpolationMode interpolation_mode{InterpolationMode::Linear};
    VelocityCurveConfig velocity_config{};
    VoiceFilterConfig filter_config{};
    BusMixerConfig bus_config{};
};

struct RenderReport final {
    std::uint64_t rendered_frames{0U};
    std::uint64_t eot_frame{0U};
    std::uint64_t tail_frames{0U};
    std::size_t peak_active_voices{0U};
    std::uint64_t stolen_voice_count{0U};
    std::uint64_t clipped_sample_count{0U};
    std::uint64_t no_zone_match_count{0U};
    std::uint64_t ambiguous_zone_count{0U};
    std::uint64_t voice_id_exhausted_count{0U};
    bool tail_budget_exhausted{false};
};

struct OfflineRenderResult final {
    std::optional<AudioBuffer> buffer;
    std::optional<RenderReport> report;
    RenderError error;

    [[nodiscard]] bool ok() const noexcept {
        return buffer.has_value() && report.has_value();
    }
};

struct OfflineRenderFileResult final {
    std::optional<RenderReport> report;
    RenderError error;

    [[nodiscard]] bool ok() const noexcept {
        return report.has_value();
    }
};

/// Offline-only render to an in-memory stereo 48 kHz AudioBuffer (capped at max_buffer_render_frames).
[[nodiscard]] OfflineRenderResult render_midi_to_buffer(
    const InstrumentManifest& manifest,
    const SampleBank& samples,
    const MidiSequence& midi,
    const OfflineRenderConfig& config = {});

/// Offline-only render streamed in bounded blocks directly to a 32-bit float stereo 48 kHz WAV file.
[[nodiscard]] OfflineRenderFileResult render_midi_to_wav_file(
    const InstrumentManifest& manifest,
    const SampleBank& samples,
    const MidiSequence& midi,
    const std::filesystem::path& output_wav_path,
    const OfflineRenderConfig& config = {});

} // namespace kestrel
