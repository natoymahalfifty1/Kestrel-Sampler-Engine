#include "kestrel/midi_file.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace kestrel {
namespace {

constexpr std::uint32_t kDefaultTempoMicroseconds = 500000U;

struct RawTempoEvent final {
    std::uint64_t tick{0U};
    std::uint16_t track_index{0U};
    std::uint64_t sequence_in_track{0U};
    std::uint32_t microseconds_per_quarter{kDefaultTempoMicroseconds};
};

[[nodiscard]] MidiLoadResult make_error(
    const MidiErrorCode code,
    std::string message,
    const MidiFileStats& stats = {}) {
    return MidiLoadResult{std::nullopt, stats, MidiError{code, std::move(message)}};
}

[[nodiscard]] bool tag_equals(
    const std::span<const std::uint8_t> bytes,
    const std::size_t offset,
    const char (&tag)[5]) noexcept {
    if (offset + 4U > bytes.size()) {
        return false;
    }
    return bytes[offset] == static_cast<std::uint8_t>(tag[0]) &&
           bytes[offset + 1U] == static_cast<std::uint8_t>(tag[1]) &&
           bytes[offset + 2U] == static_cast<std::uint8_t>(tag[2]) &&
           bytes[offset + 3U] == static_cast<std::uint8_t>(tag[3]);
}

[[nodiscard]] std::uint16_t read_u16_be(
    const std::span<const std::uint8_t> bytes,
    const std::size_t offset) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[offset]) << 8U) |
        static_cast<std::uint16_t>(bytes[offset + 1U]));
}

[[nodiscard]] std::uint32_t read_u32_be(
    const std::span<const std::uint8_t> bytes,
    const std::size_t offset) noexcept {
    return (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
           (static_cast<std::uint32_t>(bytes[offset + 1U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 2U]) << 8U) |
           static_cast<std::uint32_t>(bytes[offset + 3U]);
}

[[nodiscard]] bool read_vlq(
    const std::span<const std::uint8_t> bytes,
    std::size_t& pos,
    std::uint32_t& out_value) noexcept {
    std::uint32_t value = 0U;
    for (std::size_t count = 0U; count < 4U; ++count) {
        if (pos >= bytes.size()) {
            return false;
        }
        const std::uint8_t byte = bytes[pos++];
        value = (value << 7U) | static_cast<std::uint32_t>(byte & 0x7FU);
        if ((byte & 0x80U) == 0U) {
            out_value = value;
            return true;
        }
    }
    // More than 4 bytes in VLQ is invalid.
    return false;
}

[[nodiscard]] constexpr std::uint8_t event_type_priority(const MidiEventType type) noexcept {
    switch (type) {
        case MidiEventType::SustainPedal:
            return 0U;
        case MidiEventType::NoteOff:
            return 1U;
        case MidiEventType::NoteOn:
            return 2U;
    }
    return 3U;
}

} // namespace

MidiLoadResult parse_midi_bytes(const std::span<const std::uint8_t> bytes) {
    if (bytes.size() > kMaxMidiFileBytes) {
        return make_error(MidiErrorCode::FileTooLarge, "MIDI data exceeds kMaxMidiFileBytes");
    }
    if (bytes.size() < 14U) {
        return make_error(MidiErrorCode::InvalidHeader, "MIDI data smaller than 14-byte MThd header");
    }
    if (!tag_equals(bytes, 0U, "MThd")) {
        return make_error(MidiErrorCode::InvalidHeader, "missing MThd header tag");
    }

    const std::uint32_t header_length = read_u32_be(bytes, 4U);
    if (header_length != 6U) {
        return make_error(MidiErrorCode::InvalidHeader, "MThd header length must equal 6");
    }

    const std::uint16_t format = read_u16_be(bytes, 8U);
    const std::uint16_t track_count = read_u16_be(bytes, 10U);
    const std::uint16_t division = read_u16_be(bytes, 12U);

    MidiFileStats stats{};
    stats.format = format;
    stats.track_count = track_count;

    if (format == 2U) {
        return make_error(MidiErrorCode::UnsupportedFormat, "SMF Format 2 is not supported", stats);
    }
    if (format > 1U) {
        return make_error(MidiErrorCode::InvalidHeader, "unknown SMF format value", stats);
    }
    if (track_count == 0U) {
        return make_error(MidiErrorCode::InvalidHeader, "track_count must be at least 1", stats);
    }
    if (format == 0U && track_count != 1U) {
        return make_error(MidiErrorCode::InvalidHeader, "SMF Format 0 must have track_count == 1", stats);
    }
    if (static_cast<std::size_t>(track_count) > kMaxMidiTracks) {
        return make_error(MidiErrorCode::TooManyTracks, "track_count exceeds kMaxMidiTracks", stats);
    }

    if ((division & 0x8000U) != 0U) {
        return make_error(MidiErrorCode::UnsupportedTimeDivision, "SMPTE time division is not supported", stats);
    }
    if (division == 0U) {
        return make_error(MidiErrorCode::InvalidTimeDivision, "PPQN time division must be non-zero", stats);
    }
    const std::uint16_t ppqn = division;

    std::vector<MidiEvent> events;
    std::vector<RawTempoEvent> raw_tempos;
    std::size_t ignored_channel_events = 0U;
    std::uint64_t end_tick = 0U;

    std::size_t offset = 14U;
    std::uint16_t tracks_parsed = 0U;
    while (offset < bytes.size()) {
        if (bytes.size() - offset < 8U) {
            return make_error(MidiErrorCode::TruncatedChunk, "truncated chunk header while locating MTrk", stats);
        }
        const std::uint32_t chunk_len_u32 = read_u32_be(bytes, offset + 4U);
        const std::size_t payload_offset = offset + 8U;
        if (static_cast<std::size_t>(chunk_len_u32) > bytes.size() - payload_offset) {
            return make_error(MidiErrorCode::TruncatedChunk, "chunk payload extends past end of MIDI data", stats);
        }
        const std::size_t chunk_len = static_cast<std::size_t>(chunk_len_u32);
        const bool is_mtrk = tag_equals(bytes, offset, "MTrk");
        offset = payload_offset + chunk_len;

        if (!is_mtrk) {
            continue;
        }
        if (tracks_parsed >= track_count) {
            return make_error(MidiErrorCode::InvalidHeader, "MTrk chunk count exceeds header track_count", stats);
        }

        const std::span<const std::uint8_t> track = bytes.subspan(payload_offset, chunk_len);
        const std::uint16_t track_index = tracks_parsed++;
        std::size_t pos = 0U;
        std::uint64_t abs_tick = 0U;
        std::uint8_t running_status = 0U;
        std::uint64_t sequence_in_track = 0U;
        bool saw_eot = false;

        while (pos < track.size()) {
            std::uint32_t delta = 0U;
            if (!read_vlq(track, pos, delta)) {
                return make_error(MidiErrorCode::InvalidVlq, "invalid or truncated delta-time VLQ", stats);
            }
            if (static_cast<std::uint64_t>(delta) > kMaxMidiTick - abs_tick) {
                return make_error(MidiErrorCode::TickOverflow, "absolute tick exceeds kMaxMidiTick", stats);
            }
            abs_tick += static_cast<std::uint64_t>(delta);

            if (pos >= track.size()) {
                return make_error(MidiErrorCode::TruncatedChunk, "truncated event status byte in MTrk", stats);
            }

            const std::uint8_t first_byte = track[pos];
            if (first_byte == 0xFFU) {
                // Meta event clears running status.
                ++pos;
                running_status = 0U;
                if (pos >= track.size()) {
                    return make_error(MidiErrorCode::TruncatedChunk, "truncated meta event type byte", stats);
                }
                const std::uint8_t meta_type = track[pos++];
                std::uint32_t meta_len = 0U;
                if (!read_vlq(track, pos, meta_len)) {
                    return make_error(MidiErrorCode::InvalidVlq, "invalid or truncated meta payload VLQ", stats);
                }
                if (static_cast<std::size_t>(meta_len) > kMaxMidiMetaOrSysExBytes) {
                    return make_error(MidiErrorCode::PayloadTooLarge, "meta payload exceeds kMaxMidiMetaOrSysExBytes", stats);
                }
                if (static_cast<std::size_t>(meta_len) > track.size() - pos) {
                    return make_error(MidiErrorCode::TruncatedChunk, "meta payload extends past MTrk boundary", stats);
                }

                if (meta_type == 0x2FU) {
                    if (meta_len != 0U) {
                        return make_error(MidiErrorCode::InvalidMidiData, "End-of-Track meta event must have length 0", stats);
                    }
                    saw_eot = true;
                    if (abs_tick > end_tick) {
                        end_tick = abs_tick;
                    }
                    break; // Ignore any bytes remaining inside this MTrk after EOT.
                }

                if (meta_type == 0x51U) {
                    if (meta_len != 3U) {
                        return make_error(MidiErrorCode::InvalidTempo, "Set Tempo meta event must have length 3", stats);
                    }
                    const std::uint32_t us_per_quarter =
                        (static_cast<std::uint32_t>(track[pos]) << 16U) |
                        (static_cast<std::uint32_t>(track[pos + 1U]) << 8U) |
                        static_cast<std::uint32_t>(track[pos + 2U]);
                    if (us_per_quarter == 0U) {
                        return make_error(MidiErrorCode::InvalidTempo, "Set Tempo value cannot be zero", stats);
                    }
                    if (raw_tempos.size() >= kMaxMidiEvents) {
                        return make_error(MidiErrorCode::TooManyEvents, "tempo event count exceeds kMaxMidiEvents", stats);
                    }
                    raw_tempos.push_back(RawTempoEvent{
                        abs_tick,
                        track_index,
                        sequence_in_track++,
                        us_per_quarter
                    });
                }

                pos += static_cast<std::size_t>(meta_len);
                continue;
            }

            if (first_byte == 0xF0U || first_byte == 0xF7U) {
                // SysEx event clears running status.
                ++pos;
                running_status = 0U;
                std::uint32_t sysex_len = 0U;
                if (!read_vlq(track, pos, sysex_len)) {
                    return make_error(MidiErrorCode::InvalidVlq, "invalid or truncated SysEx payload VLQ", stats);
                }
                if (static_cast<std::size_t>(sysex_len) > kMaxMidiMetaOrSysExBytes) {
                    return make_error(MidiErrorCode::PayloadTooLarge, "SysEx payload exceeds kMaxMidiMetaOrSysExBytes", stats);
                }
                if (static_cast<std::size_t>(sysex_len) > track.size() - pos) {
                    return make_error(MidiErrorCode::TruncatedChunk, "SysEx payload extends past MTrk boundary", stats);
                }
                pos += static_cast<std::size_t>(sysex_len);
                continue;
            }

            if (first_byte >= 0xF0U) {
                running_status = 0U;
                return make_error(MidiErrorCode::InvalidMidiData, "unsupported system status byte in SMF track", stats);
            }

            std::uint8_t status = 0U;
            if ((first_byte & 0x80U) != 0U) {
                status = first_byte;
                running_status = first_byte;
                ++pos;
            } else {
                if (running_status == 0U) {
                    return make_error(MidiErrorCode::InvalidRunningStatus, "data byte encountered without active running status", stats);
                }
                status = running_status;
            }

            const std::uint8_t high = static_cast<std::uint8_t>(status & 0xF0U);
            const std::uint8_t channel = static_cast<std::uint8_t>(status & 0x0FU);
            const std::size_t data_count = (high == 0xC0U || high == 0xD0U) ? 1U : 2U;

            if (data_count > track.size() - pos) {
                return make_error(MidiErrorCode::TruncatedChunk, "truncated channel message data bytes", stats);
            }

            const std::uint8_t d1 = track[pos++];
            if ((d1 & 0x80U) != 0U) {
                return make_error(MidiErrorCode::InvalidMidiData, "channel message data byte 1 must be < 0x80", stats);
            }
            std::uint8_t d2 = 0U;
            if (data_count == 2U) {
                d2 = track[pos++];
                if ((d2 & 0x80U) != 0U) {
                    return make_error(MidiErrorCode::InvalidMidiData, "channel message data byte 2 must be < 0x80", stats);
                }
            }

            if (high == 0x90U || high == 0x80U) {
                if (events.size() >= kMaxMidiEvents) {
                    return make_error(MidiErrorCode::TooManyEvents, "channel event count exceeds kMaxMidiEvents", stats);
                }
                const MidiEventType type =
                    (high == 0x90U && d2 > 0U) ? MidiEventType::NoteOn : MidiEventType::NoteOff;
                events.push_back(MidiEvent{
                    abs_tick,
                    track_index,
                    sequence_in_track++,
                    type,
                    channel,
                    d1,
                    d2
                });
            } else if (high == 0xB0U && d1 == 64U) {
                if (events.size() >= kMaxMidiEvents) {
                    return make_error(MidiErrorCode::TooManyEvents, "channel event count exceeds kMaxMidiEvents", stats);
                }
                events.push_back(MidiEvent{
                    abs_tick,
                    track_index,
                    sequence_in_track++,
                    MidiEventType::SustainPedal,
                    channel,
                    d1,
                    d2
                });
            } else {
                ++ignored_channel_events;
            }
        }

        if (!saw_eot) {
            return make_error(MidiErrorCode::MissingEndOfTrack, "MTrk chunk is missing End-of-Track meta event", stats);
        }
    }

    if (tracks_parsed != track_count) {
        return make_error(MidiErrorCode::TruncatedChunk, "fewer MTrk chunks than declared in header", stats);
    }

    // Resolve tempo map deterministically by (tick, track_index, sequence_in_track);
    // last event at a given tick wins. Insert default 500,000 us/q at tick 0 if absent.
    std::sort(
        raw_tempos.begin(),
        raw_tempos.end(),
        [](const RawTempoEvent& a, const RawTempoEvent& b) noexcept {
            if (a.tick != b.tick) {
                return a.tick < b.tick;
            }
            if (a.track_index != b.track_index) {
                return a.track_index < b.track_index;
            }
            return a.sequence_in_track < b.sequence_in_track;
        });

    std::vector<MidiTempoEvent> tempo_events;
    for (const RawTempoEvent& t : raw_tempos) {
        if (!tempo_events.empty() && tempo_events.back().tick == t.tick) {
            tempo_events.back().microseconds_per_quarter = t.microseconds_per_quarter;
        } else {
            tempo_events.push_back(MidiTempoEvent{t.tick, t.microseconds_per_quarter});
        }
    }
    if (tempo_events.empty() || tempo_events.front().tick != 0U) {
        tempo_events.insert(tempo_events.begin(), MidiTempoEvent{0U, kDefaultTempoMicroseconds});
    }

    // Sort channel events deterministically:
    //   1. tick ascending
    //   2. SustainPedal (0) -> NoteOff (1) -> NoteOn (2)
    //   3. track_index ascending
    //   4. sequence_in_track ascending
    std::sort(
        events.begin(),
        events.end(),
        [](const MidiEvent& a, const MidiEvent& b) noexcept {
            if (a.tick != b.tick) {
                return a.tick < b.tick;
            }
            const std::uint8_t pa = event_type_priority(a.type);
            const std::uint8_t pb = event_type_priority(b.type);
            if (pa != pb) {
                return pa < pb;
            }
            if (a.track_index != b.track_index) {
                return a.track_index < b.track_index;
            }
            return a.sequence_in_track < b.sequence_in_track;
        });

    stats.event_count = events.size();
    stats.tempo_event_count = tempo_events.size();
    stats.ignored_channel_events = ignored_channel_events;
    stats.end_tick = end_tick;

    MidiSequence sequence;
    sequence.ppqn = ppqn;
    sequence.end_tick = end_tick;
    sequence.tempo_events = std::move(tempo_events);
    sequence.events = std::move(events);

    return MidiLoadResult{std::move(sequence), stats, MidiError{MidiErrorCode::None, ""}};
}

MidiLoadResult load_midi_file(
    const std::filesystem::path& path,
    const std::size_t max_file_bytes) {
    const std::size_t effective_max = std::min(max_file_bytes, kMaxMidiFileBytes);
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return make_error(MidiErrorCode::IoError, "failed to open MIDI file");
    }

    const std::ifstream::pos_type end_pos = file.tellg();
    if (end_pos < 0) {
        return make_error(MidiErrorCode::IoError, "failed to determine MIDI file size");
    }

    const std::uint64_t file_size_u64 = static_cast<std::uint64_t>(end_pos);
    if (file_size_u64 > static_cast<std::uint64_t>(effective_max)) {
        return make_error(MidiErrorCode::FileTooLarge, "MIDI file exceeds maximum allowed size");
    }

    const std::size_t file_size = static_cast<std::size_t>(file_size_u64);
    std::vector<std::uint8_t> bytes(file_size);
    file.seekg(0, std::ios::beg);
    if (file_size > 0U) {
        file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(file_size));
        if (!file || static_cast<std::size_t>(file.gcount()) != file_size) {
            return make_error(MidiErrorCode::IoError, "failed to read complete MIDI file");
        }
    }
    if (file.peek() != std::ifstream::traits_type::eof()) {
        return make_error(MidiErrorCode::IoError, "MIDI file grew during read");
    }
    return parse_midi_bytes(bytes);
}

} // namespace kestrel
