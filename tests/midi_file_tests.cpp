#include "kestrel/midi_file.hpp"

#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace {

using namespace kestrel;

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void append_tag(std::vector<std::uint8_t>& out, const char (&tag)[5]) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(tag[i]));
    }
}

void append_u16_be(std::vector<std::uint8_t>& out, const std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

void append_u32_be(std::vector<std::uint8_t>& out, const std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

void append_vlq(std::vector<std::uint8_t>& out, std::uint32_t v) {
    std::uint8_t buf[4]{};
    std::size_t n = 0U;
    buf[n++] = static_cast<std::uint8_t>(v & 0x7FU);
    v >>= 7U;
    while (v > 0U) {
        buf[n++] = static_cast<std::uint8_t>((v & 0x7FU) | 0x80U);
        v >>= 7U;
    }
    while (n > 0U) {
        out.push_back(buf[--n]);
    }
}

void append_eot(std::vector<std::uint8_t>& track, const std::uint32_t delta = 0U) {
    append_vlq(track, delta);
    track.push_back(0xFFU);
    track.push_back(0x2FU);
    track.push_back(0x00U);
}

void append_tempo(std::vector<std::uint8_t>& track, const std::uint32_t delta, const std::uint32_t us_per_q) {
    append_vlq(track, delta);
    track.push_back(0xFFU);
    track.push_back(0x51U);
    track.push_back(0x03U);
    track.push_back(static_cast<std::uint8_t>((us_per_q >> 16U) & 0xFFU));
    track.push_back(static_cast<std::uint8_t>((us_per_q >> 8U) & 0xFFU));
    track.push_back(static_cast<std::uint8_t>(us_per_q & 0xFFU));
}

std::vector<std::uint8_t> make_smf(
    const std::uint16_t format,
    const std::uint16_t division,
    const std::vector<std::vector<std::uint8_t>>& tracks) {
    std::vector<std::uint8_t> out;
    append_tag(out, "MThd");
    append_u32_be(out, 6U);
    append_u16_be(out, format);
    append_u16_be(out, static_cast<std::uint16_t>(tracks.size()));
    append_u16_be(out, division);
    for (const auto& t : tracks) {
        append_tag(out, "MTrk");
        append_u32_be(out, static_cast<std::uint32_t>(t.size()));
        out.insert(out.end(), t.begin(), t.end());
    }
    return out;
}

void test_valid_format0_and_running_status_and_channel_msgs() {
    std::vector<std::uint8_t> t;
    // Note On ch0 key 60 vel 100 at tick 0
    append_vlq(t, 0U);
    t.push_back(0x90U);
    t.push_back(60U);
    t.push_back(100U);
    // Running status Note On vel 0 -> normalized to NoteOff at tick 120
    append_vlq(t, 120U);
    t.push_back(60U);
    t.push_back(0U);
    // Explicit NoteOff at tick 240
    append_vlq(t, 120U);
    t.push_back(0x80U);
    t.push_back(64U);
    t.push_back(40U);
    // CC64 sustain down at tick 240
    append_vlq(t, 0U);
    t.push_back(0xB0U);
    t.push_back(64U);
    t.push_back(127U);
    // Ignored channel messages: CC7 (2 bytes), PolyAftertouch (2), ProgChange (1), ChanAftertouch (1), PitchBend (2)
    append_vlq(t, 0U); t.push_back(0xB0U); t.push_back(7U); t.push_back(100U);
    append_vlq(t, 0U); t.push_back(0xA0U); t.push_back(60U); t.push_back(50U);
    append_vlq(t, 0U); t.push_back(0xC0U); t.push_back(12U);
    append_vlq(t, 0U); t.push_back(0xD0U); t.push_back(30U);
    append_vlq(t, 0U); t.push_back(0xE0U); t.push_back(0U); t.push_back(64U);
    append_eot(t, 100U);
    // Trailing junk bytes after EOT inside MTrk must be ignored
    t.push_back(0xDEU);
    t.push_back(0xADU);

    const auto midi = make_smf(0U, 480U, {t});
    const auto res = parse_midi_bytes(midi);
    require(res.ok() && res.error.code == MidiErrorCode::None, "valid Format 0 must succeed");
    require(res.stats.format == 0U && res.stats.track_count == 1U, "stats format/track mismatch");
    require(res.stats.ignored_channel_events == 5U, "expected 5 ignored channel events");
    require(res.sequence->ppqn == 480U && res.sequence->end_tick == 340U, "ppqn/end_tick mismatch");
    // Default tempo inserted at tick 0
    require(res.sequence->tempo_events.size() == 1U &&
                res.sequence->tempo_events[0].tick == 0U &&
                res.sequence->tempo_events[0].microseconds_per_quarter == 500000U,
            "default 500000 us/q tempo must be inserted at tick 0");
    // Events sorted: tick 0 NoteOn, tick 120 NoteOff (vel 0), tick 240 SustainPedal before NoteOff
    require(res.sequence->events.size() == 4U, "expected 4 events");
    require(res.sequence->events[0].type == MidiEventType::NoteOn && res.sequence->events[0].tick == 0U, "ev0");
    require(res.sequence->events[1].type == MidiEventType::NoteOff && res.sequence->events[1].tick == 120U, "ev1");
    require(res.sequence->events[2].type == MidiEventType::SustainPedal && res.sequence->events[2].tick == 240U, "ev2");
    require(res.sequence->events[3].type == MidiEventType::NoteOff && res.sequence->events[3].tick == 240U, "ev3");

    // Repeat determinism
    const auto res2 = parse_midi_bytes(midi);
    require(res2.ok() && res2.sequence->events.size() == res.sequence->events.size(), "repeat determinism");
    for (std::size_t i = 0U; i < res.sequence->events.size(); ++i) {
        const auto& a = res.sequence->events[i];
        const auto& b = res2.sequence->events[i];
        require(a.tick == b.tick && a.track_index == b.track_index &&
                    a.sequence_in_track == b.sequence_in_track &&
                    a.type == b.type && a.data1 == b.data1 && a.data2 == b.data2,
                "repeat parse mismatch");
    }
}

void test_format1_ordering_and_tempo_conflicts() {
    // Track 0: tempo 400000 at tick 0, NoteOn at tick 100
    std::vector<std::uint8_t> t0;
    append_tempo(t0, 0U, 400000U);
    append_vlq(t0, 100U); t0.push_back(0x90U); t0.push_back(60U); t0.push_back(90U);
    append_eot(t0, 50U);

    // Track 1: conflicting tempo 300000 at tick 0 (wins!), NoteOff and SustainPedal at tick 100
    std::vector<std::uint8_t> t1;
    append_tempo(t1, 0U, 300000U);
    append_vlq(t1, 100U); t1.push_back(0x80U); t1.push_back(60U); t1.push_back(0U);
    append_vlq(t1, 0U); t1.push_back(0xB0U); t1.push_back(64U); t1.push_back(0U);
    append_eot(t1, 200U);

    const auto midi = make_smf(1U, 960U, {t0, t1});
    const auto res = parse_midi_bytes(midi);
    require(res.ok(), "valid Format 1 must succeed");
    require(res.sequence->end_tick == 300U, "end_tick must be max EOT across tracks");
    require(res.sequence->tempo_events.size() == 1U &&
                res.sequence->tempo_events[0].microseconds_per_quarter == 300000U,
            "same-tick tempo conflict must keep last event by (tick, track, seq)");
    // At tick 100: SustainPedal (t1) -> NoteOff (t1) -> NoteOn (t0)
    require(res.sequence->events.size() == 3U, "expected 3 events");
    require(res.sequence->events[0].type == MidiEventType::SustainPedal, "SustainPedal first");
    require(res.sequence->events[1].type == MidiEventType::NoteOff, "NoteOff second");
    require(res.sequence->events[2].type == MidiEventType::NoteOn, "NoteOn third");
}

void test_meta_sysex_and_running_status_invalidation() {
    // SysEx and Meta clear running status -> following bare data byte must fail with InvalidRunningStatus
    {
        std::vector<std::uint8_t> t;
        append_vlq(t, 0U); t.push_back(0x90U); t.push_back(60U); t.push_back(80U);
        // Meta text event (0xFF 0x01 0x02 'h' 'i')
        append_vlq(t, 0U); t.push_back(0xFFU); t.push_back(0x01U); t.push_back(0x02U); t.push_back('h'); t.push_back('i');
        // Bare data byte after meta
        append_vlq(t, 0U); t.push_back(60U); t.push_back(80U);
        append_eot(t);
        const auto res = parse_midi_bytes(make_smf(0U, 480U, {t}));
        require(!res.ok() && res.error.code == MidiErrorCode::InvalidRunningStatus,
                "meta must invalidate running status");
    }

    // Valid SysEx F0 and F7 bounded skip
    {
        std::vector<std::uint8_t> t;
        append_vlq(t, 0U); t.push_back(0xF0U); append_vlq(t, 3U); t.push_back(0x7EU); t.push_back(0x7FU); t.push_back(0xF7U);
        append_vlq(t, 0U); t.push_back(0xF7U); append_vlq(t, 2U); t.push_back(0x01U); t.push_back(0x02U);
        append_eot(t);
        require(parse_midi_bytes(make_smf(0U, 480U, {t})).ok(), "valid SysEx F0/F7 must succeed");
    }

    // Oversized SysEx payload (> 65536 bytes) rejected with PayloadTooLarge
    {
        std::vector<std::uint8_t> t;
        append_vlq(t, 0U);
        t.push_back(0xF0U);
        append_vlq(t, static_cast<std::uint32_t>(kMaxMidiMetaOrSysExBytes + 1U));
        append_eot(t);
        const auto res = parse_midi_bytes(make_smf(0U, 480U, {t}));
        require(!res.ok() && res.error.code == MidiErrorCode::PayloadTooLarge,
                "oversized SysEx payload must fail with PayloadTooLarge");
    }

    // Running status cleared by SysEx
    {
        std::vector<std::uint8_t> t;
        append_vlq(t, 0U); t.push_back(0x90U); t.push_back(60U); t.push_back(80U);
        append_vlq(t, 0U); t.push_back(0xF0U); append_vlq(t, 1U); t.push_back(0xF7U);
        append_vlq(t, 0U); t.push_back(60U); t.push_back(80U);
        append_eot(t);
        const auto res = parse_midi_bytes(make_smf(0U, 480U, {t}));
        require(!res.ok() && res.error.code == MidiErrorCode::InvalidRunningStatus,
                "SysEx must invalidate running status");
    }
}

void test_errors_and_limits() {
    // Format 2 unsupported
    {
        std::vector<std::uint8_t> t; append_eot(t);
        const auto res = parse_midi_bytes(make_smf(2U, 480U, {t}));
        require(!res.ok() && res.error.code == MidiErrorCode::UnsupportedFormat, "Format 2");
    }
    // Format 0 with track_count != 1
    {
        std::vector<std::uint8_t> t; append_eot(t);
        const auto res = parse_midi_bytes(make_smf(0U, 480U, {t, t}));
        require(!res.ok() && res.error.code == MidiErrorCode::InvalidHeader, "Format 0 track_count 2");
    }
    // SMPTE time division rejected
    {
        std::vector<std::uint8_t> t; append_eot(t);
        const auto res = parse_midi_bytes(make_smf(0U, 0xE728U, {t}));
        require(!res.ok() && res.error.code == MidiErrorCode::UnsupportedTimeDivision, "SMPTE");
    }
    // Zero PPQN rejected
    {
        std::vector<std::uint8_t> t; append_eot(t);
        const auto res = parse_midi_bytes(make_smf(0U, 0U, {t}));
        require(!res.ok() && res.error.code == MidiErrorCode::InvalidTimeDivision, "PPQN 0");
    }
    // Truncated / invalid header
    {
        const std::vector<std::uint8_t> short_hdr = {'M', 'T', 'h', 'd', 0, 0};
        require(parse_midi_bytes(short_hdr).error.code == MidiErrorCode::InvalidHeader, "short hdr");
    }
    // Truncated chunk
    {
        std::vector<std::uint8_t> m = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x01, 0xE0, 'M', 'T', 'r', 'k', 0, 0, 0, 20, 0};
        require(parse_midi_bytes(m).error.code == MidiErrorCode::TruncatedChunk, "truncated chunk");
    }
    // Missing EOT
    {
        std::vector<std::uint8_t> t;
        append_vlq(t, 0U); t.push_back(0x90U); t.push_back(60U); t.push_back(80U);
        require(parse_midi_bytes(make_smf(0U, 480U, {t})).error.code == MidiErrorCode::MissingEndOfTrack, "missing EOT");
    }
    // 5-byte VLQ rejected
    {
        std::vector<std::uint8_t> t = {0x81U, 0x80U, 0x80U, 0x80U, 0x00U, 0xFFU, 0x2FU, 0x00U};
        require(parse_midi_bytes(make_smf(0U, 480U, {t})).error.code == MidiErrorCode::InvalidVlq, "5-byte VLQ");
    }
    // Tick overflow beyond kMaxMidiTick
    {
        std::vector<std::uint8_t> t;
        for (int i = 0; i < 4; ++i) {
            append_vlq(t, 268435455U); // 4 * 268,435,455 > 1,000,000,000
            t.push_back(0xFFU); t.push_back(0x01U); t.push_back(0x00U);
        }
        append_eot(t);
        require(parse_midi_bytes(make_smf(0U, 480U, {t})).error.code == MidiErrorCode::TickOverflow, "tick overflow");
    }
    // Invalid channel data byte (>= 0x80)
    {
        std::vector<std::uint8_t> t;
        append_vlq(t, 0U); t.push_back(0x90U); t.push_back(0x80U); t.push_back(64U);
        append_eot(t);
        require(parse_midi_bytes(make_smf(0U, 480U, {t})).error.code == MidiErrorCode::InvalidMidiData, "bad data byte");
    }
    // Zero tempo and malformed tempo length
    {
        std::vector<std::uint8_t> t;
        append_tempo(t, 0U, 0U);
        append_eot(t);
        require(parse_midi_bytes(make_smf(0U, 480U, {t})).error.code == MidiErrorCode::InvalidTempo, "zero tempo");
    }
    {
        std::vector<std::uint8_t> t = {0x00U, 0xFFU, 0x51U, 0x02U, 0x01U, 0x02U, 0x00U, 0xFFU, 0x2FU, 0x00U};
        require(parse_midi_bytes(make_smf(0U, 480U, {t})).error.code == MidiErrorCode::InvalidTempo, "bad tempo len");
    }
    // Too many tracks (> 256)
    {
        std::vector<std::uint8_t> m = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0x01, 0x01, 0x01, 0xE0}; // 257 tracks
        require(parse_midi_bytes(m).error.code == MidiErrorCode::TooManyTracks, "too many tracks");
    }
    // Maximum meta payload boundary: 65536 allowed, 65537 rejected
    {
        std::vector<std::uint8_t> t;
        append_vlq(t, 0U); t.push_back(0xFFU); t.push_back(0x01U);
        append_vlq(t, static_cast<std::uint32_t>(kMaxMidiMetaOrSysExBytes));
        t.insert(t.end(), kMaxMidiMetaOrSysExBytes, 0x41U);
        append_eot(t);
        require(parse_midi_bytes(make_smf(0U, 480U, {t})).ok(), "exact max meta payload must pass");
    }
    // load_midi_file(): missing file, oversized file, valid file
    {
        const auto dir = std::filesystem::temp_directory_path() / "kestrel_midi_test";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir);

        require(load_midi_file(dir / "missing.mid").error.code == MidiErrorCode::IoError, "missing file");

        std::vector<std::uint8_t> t; append_eot(t, 48U);
        const auto midi = make_smf(0U, 480U, {t});
        const auto path = dir / "valid.mid";
        {
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(midi.data()), static_cast<std::streamsize>(midi.size()));
        }
        require(load_midi_file(path).ok(), "valid load_midi_file");
        require(load_midi_file(path, midi.size() - 1U).error.code == MidiErrorCode::FileTooLarge, "oversized file");

        std::filesystem::remove_all(dir, ec);
    }
}

void test_track_count_integrity_and_unknown_chunks() {
    std::vector<std::uint8_t> empty_track;
    append_eot(empty_track);

    // Format 0: 1 declared, 1 actual MTrk -> PASS
    require(parse_midi_bytes(make_smf(0U, 480U, {empty_track})).ok(),
            "Format 0 with 1 declared and 1 actual MTrk must pass");

    // Format 0: 1 declared, 2 actual MTrk chunks -> reject (InvalidHeader)
    {
        auto midi = make_smf(0U, 480U, {empty_track});
        append_tag(midi, "MTrk");
        append_u32_be(midi, static_cast<std::uint32_t>(empty_track.size()));
        midi.insert(midi.end(), empty_track.begin(), empty_track.end());
        const auto res = parse_midi_bytes(midi);
        require(!res.ok() && res.error.code == MidiErrorCode::InvalidHeader,
                "Format 0 with extra MTrk chunk must be rejected");
    }

    // Format 1: 2 declared, 2 actual MTrk -> PASS
    require(parse_midi_bytes(make_smf(1U, 480U, {empty_track, empty_track})).ok(),
            "Format 1 with exact declared MTrk count must pass");

    // Format 1: 2 declared, 1 actual MTrk -> reject (TruncatedChunk)
    {
        auto midi = make_smf(1U, 480U, {empty_track});
        midi[11] = 2U; // declare 2 tracks, provide only 1
        const auto res = parse_midi_bytes(midi);
        require(!res.ok() && res.error.code == MidiErrorCode::TruncatedChunk,
                "Format 1 with fewer MTrk chunks than declared must be rejected");
    }

    // Format 1: 2 declared, 3 actual MTrk -> reject (InvalidHeader)
    {
        auto midi = make_smf(1U, 480U, {empty_track, empty_track});
        append_tag(midi, "MTrk");
        append_u32_be(midi, static_cast<std::uint32_t>(empty_track.size()));
        midi.insert(midi.end(), empty_track.begin(), empty_track.end());
        const auto res = parse_midi_bytes(midi);
        require(!res.ok() && res.error.code == MidiErrorCode::InvalidHeader,
                "Format 1 with more MTrk chunks than declared must be rejected");
    }

    // Unknown non-MTrk chunk safely skipped without affecting MTrk count -> PASS
    {
        auto midi = make_smf(1U, 480U, {empty_track, empty_track});
        append_tag(midi, "JUNK");
        append_u32_be(midi, 4U);
        midi.insert(midi.end(), {0x11U, 0x22U, 0x33U, 0x44U});
        require(parse_midi_bytes(midi).ok(),
                "trailing valid unknown non-MTrk chunk must be skipped cleanly");
    }

    // Truncated unknown chunk after declared tracks -> reject (TruncatedChunk)
    {
        auto midi = make_smf(0U, 480U, {empty_track});
        append_tag(midi, "JUNK");
        append_u32_be(midi, 10U);
        midi.insert(midi.end(), {0x01U, 0x02U});
        const auto res = parse_midi_bytes(midi);
        require(!res.ok() && res.error.code == MidiErrorCode::TruncatedChunk,
                "truncated trailing unknown chunk must be rejected");
    }
}

void test_exact_resource_boundaries() {
    std::vector<std::uint8_t> empty_track;
    append_eot(empty_track);

    // 1. kMaxMidiTracks: 256 valid tracks accepted, 257 rejected with TooManyTracks
    {
        std::vector<std::vector<std::uint8_t>> tracks(kMaxMidiTracks, empty_track);
        const auto res = parse_midi_bytes(make_smf(1U, 480U, tracks));
        require(res.ok() && res.stats.track_count == kMaxMidiTracks,
                "Format 1 with exactly 256 tracks must pass");
    }

    // 2. kMaxMidiFileBytes: exactly 16 MiB valid padded SMF accepted; 16 MiB + 1 rejected
    {
        auto midi = make_smf(0U, 480U, {empty_track});
        const std::size_t pad_chunk_header = 8U;
        const std::size_t pad_payload = kMaxMidiFileBytes - midi.size() - pad_chunk_header;
        midi.reserve(kMaxMidiFileBytes + 1U);
        append_tag(midi, "JUNK");
        append_u32_be(midi, static_cast<std::uint32_t>(pad_payload));
        midi.resize(kMaxMidiFileBytes, 0x00U);
        require(midi.size() == kMaxMidiFileBytes, "fixture must be exactly kMaxMidiFileBytes");
        require(parse_midi_bytes(midi).ok(),
                "valid SMF of exact size kMaxMidiFileBytes (16 MiB) must pass");

        midi.push_back(0x00U);
        const auto over = parse_midi_bytes(midi);
        require(!over.ok() && over.error.code == MidiErrorCode::FileTooLarge,
                "input larger than kMaxMidiFileBytes must fail with FileTooLarge");
    }

    // 3. kMaxMidiEvents: exactly 2,000,000 accepted; 2,000,001 rejected with TooManyEvents
    {
        // Compact running-status encoding: first NoteOn is 4 bytes, each subsequent is 3 bytes.
        std::vector<std::uint8_t> track;
        track.reserve(1U + (kMaxMidiEvents + 1U) * 3U + 4U);
        track.push_back(0x00U); // delta 0
        track.push_back(0x90U); // NoteOn ch 0
        track.push_back(60U);
        track.push_back(100U);
        for (std::size_t i = 1U; i < kMaxMidiEvents; ++i) {
            track.push_back(0x00U); // delta 0
            track.push_back(60U);
            track.push_back(100U);
        }
        append_eot(track);

        const auto exact_midi = make_smf(0U, 480U, {track});
        const auto ok_res = parse_midi_bytes(exact_midi);
        require(ok_res.ok() && ok_res.stats.event_count == kMaxMidiEvents,
                "exactly kMaxMidiEvents (2,000,000) channel events must pass");

        // Insert one more running-status NoteOn before the 4-byte EOT
        track.resize(track.size() - 4U);
        track.push_back(0x00U);
        track.push_back(60U);
        track.push_back(100U);
        append_eot(track);

        const auto over_midi = make_smf(0U, 480U, {track});
        const auto over_res = parse_midi_bytes(over_midi);
        require(!over_res.ok() && over_res.error.code == MidiErrorCode::TooManyEvents,
                "kMaxMidiEvents + 1 (2,000,001) channel events must fail with TooManyEvents");
    }
}

} // namespace

int main() {
    try {
        test_valid_format0_and_running_status_and_channel_msgs();
        test_format1_ordering_and_tempo_conflicts();
        test_meta_sysex_and_running_status_invalidation();
        test_errors_and_limits();
        test_track_count_integrity_and_unknown_chunks();
        test_exact_resource_boundaries();
        std::cout << "kestrel_midi_file_tests: ALL PASSED\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_midi_file_tests FAILED: " << ex.what() << '\n';
        return 1;
    }
}
