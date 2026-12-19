#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kestrel {

inline constexpr std::size_t kMaxMidiFileBytes = 16ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxMidiTracks = 256U;
inline constexpr std::size_t kMaxMidiEvents = 2000000U;
inline constexpr std::size_t kMaxMidiMetaOrSysExBytes = 65536U;
inline constexpr std::uint64_t kMaxMidiTick = 1000000000ULL;

enum class MidiEventType : std::uint8_t {
    NoteOn = 0,
    NoteOff,
    SustainPedal,
};

enum class MidiErrorCode : std::uint8_t {
    None = 0,
    IoError,
    FileTooLarge,
    InvalidHeader,
    UnsupportedFormat,
    InvalidTimeDivision,
    UnsupportedTimeDivision,
    TruncatedChunk,
    InvalidVlq,
    InvalidRunningStatus,
    InvalidMidiData,
    InvalidTempo,
    MissingEndOfTrack,
    TooManyTracks,
    TooManyEvents,
    PayloadTooLarge,
    TickOverflow,
};

struct MidiError final {
    MidiErrorCode code{MidiErrorCode::None};
    std::string message;
};

struct MidiTempoEvent final {
    std::uint64_t tick{0U};
    std::uint32_t microseconds_per_quarter{500000U};
};

struct MidiEvent final {
    std::uint64_t tick{0U};
    std::uint16_t track_index{0U};
    std::uint64_t sequence_in_track{0U};
    MidiEventType type{MidiEventType::NoteOn};
    std::uint8_t channel{0U};
    std::uint8_t data1{0U}; // midi_key or cc_number (64)
    std::uint8_t data2{0U}; // velocity or cc_value
};

struct MidiFileStats final {
    std::uint16_t format{0U};
    std::uint16_t track_count{0U};
    std::size_t event_count{0U};
    std::size_t tempo_event_count{0U};
    std::size_t ignored_channel_events{0U};
    std::uint64_t end_tick{0U};
};

struct MidiSequence final {
    std::uint16_t ppqn{480U};
    std::uint64_t end_tick{0U};
    std::vector<MidiTempoEvent> tempo_events;
    std::vector<MidiEvent> events;
};

struct MidiLoadResult final {
    std::optional<MidiSequence> sequence;
    MidiFileStats stats{};
    MidiError error;

    [[nodiscard]] bool ok() const noexcept {
        return sequence.has_value();
    }
};

/// Non-real-time deterministic Standard MIDI File (Format 0 / Format 1) parser.
/// Must only be called on loader/worker threads, never on the audio callback.
[[nodiscard]] MidiLoadResult parse_midi_bytes(
    std::span<const std::uint8_t> bytes);

/// Non-real-time bounded file-based SMF loader.
/// Clamps `max_file_bytes` to `kMaxMidiFileBytes` and checks size before reading.
[[nodiscard]] MidiLoadResult load_midi_file(
    const std::filesystem::path& path,
    std::size_t max_file_bytes = kMaxMidiFileBytes);

} // namespace kestrel
