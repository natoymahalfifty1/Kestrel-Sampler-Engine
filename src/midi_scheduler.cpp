#include "kestrel/midi_scheduler.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace kestrel {
namespace {

constexpr std::uint64_t kMicrosecondsPerSecond = 1000000ULL;

[[nodiscard]] MidiScheduleResult make_error(
    const ScheduleErrorCode code,
    std::string message) {
    return MidiScheduleResult{std::nullopt, ScheduleError{code, std::move(message)}};
}

[[nodiscard]] bool advance_segment(
    const std::uint64_t delta_ticks,
    const std::uint32_t tempo_us,
    const std::uint64_t denominator,
    std::uint64_t& cur_frame,
    std::uint64_t& cur_rem,
    ScheduleError& error) noexcept {
    if (delta_ticks == 0U) {
        return true;
    }
    const std::uint64_t num =
        static_cast<std::uint64_t>(kOfflineOutputSampleRate) * static_cast<std::uint64_t>(tempo_us);
    const UInt128 scaled = add_u64(mul_u64(delta_ticks, num), cur_rem);
    if (denominator == 0U || denominator > kMaxTickToFrameDenominator || scaled.hi >= denominator) {
        error = ScheduleError{
            ScheduleErrorCode::ArithmeticOverflow,
            "tick-to-frame division preconditions violated"
        };
        return false;
    }
    const DivModResult dm = divmod_u128_u64(scaled, denominator);
    if (dm.quotient > std::numeric_limits<std::uint64_t>::max() - cur_frame) {
        error = ScheduleError{
            ScheduleErrorCode::ArithmeticOverflow,
            "output frame position overflows uint64_t"
        };
        return false;
    }
    cur_frame += dm.quotient;
    cur_rem = dm.remainder;
    return true;
}

} // namespace

MidiScheduleResult schedule_midi_sequence(
    const MidiSequence& sequence,
    const std::uint64_t max_render_frames) {
    if (max_render_frames == 0U || max_render_frames > kMaxRenderFrames) {
        return make_error(
            ScheduleErrorCode::InvalidConfig,
            "max_render_frames must be in [1, kMaxRenderFrames]");
    }
    if (sequence.ppqn == 0U || sequence.ppqn > kMaxSchedulerPpqn) {
        return make_error(
            ScheduleErrorCode::InvalidPpqn,
            "sequence.ppqn must be in [1, 32767]");
    }
    if (sequence.end_tick > kMaxMidiTick) {
        return make_error(
            ScheduleErrorCode::TickOverflow,
            "sequence.end_tick exceeds kMaxMidiTick");
    }
    if (sequence.tempo_events.empty() || sequence.tempo_events.front().tick != 0U) {
        return make_error(
            ScheduleErrorCode::InvalidTempo,
            "tempo_events must be non-empty and start at tick 0");
    }

    for (std::size_t i = 0U; i < sequence.tempo_events.size(); ++i) {
        const MidiTempoEvent& t = sequence.tempo_events[i];
        if (t.microseconds_per_quarter == 0U || t.microseconds_per_quarter > kMaxTempoMicroseconds) {
            return make_error(
                ScheduleErrorCode::InvalidTempo,
                "tempo microseconds_per_quarter must be in [1, 16777215]");
        }
        if (t.tick > kMaxMidiTick) {
            return make_error(
                ScheduleErrorCode::TickOverflow,
                "tempo event tick exceeds kMaxMidiTick");
        }
        if (i > 0U && t.tick <= sequence.tempo_events[i - 1U].tick) {
            return make_error(
                ScheduleErrorCode::UnsortedTempoMap,
                "tempo_events ticks must be strictly increasing");
        }
    }

    const std::uint64_t denominator =
        kMicrosecondsPerSecond * static_cast<std::uint64_t>(sequence.ppqn);

    std::uint64_t cur_tick = 0U;
    std::uint64_t cur_frame = 0U;
    std::uint64_t cur_rem = 0U;
    std::size_t tempo_idx = 0U;
    std::uint32_t cur_tempo = sequence.tempo_events[0].microseconds_per_quarter;
    ScheduleError seg_error;

    auto advance_to = [&](const std::uint64_t target_tick) -> bool {
        while (tempo_idx + 1U < sequence.tempo_events.size() &&
               sequence.tempo_events[tempo_idx + 1U].tick <= target_tick) {
            const std::uint64_t next_tick = sequence.tempo_events[tempo_idx + 1U].tick;
            if (!advance_segment(next_tick - cur_tick, cur_tempo, denominator, cur_frame, cur_rem, seg_error)) {
                return false;
            }
            cur_tick = next_tick;
            ++tempo_idx;
            cur_tempo = sequence.tempo_events[tempo_idx].microseconds_per_quarter;
        }
        if (target_tick > cur_tick) {
            if (!advance_segment(target_tick - cur_tick, cur_tempo, denominator, cur_frame, cur_rem, seg_error)) {
                return false;
            }
            cur_tick = target_tick;
        }
        return true;
    };

    std::vector<ScheduledMidiEvent> scheduled;
    scheduled.reserve(sequence.events.size());

    std::uint64_t prev_event_tick = 0U;
    for (std::size_t i = 0U; i < sequence.events.size(); ++i) {
        const MidiEvent& ev = sequence.events[i];
        if (ev.tick > kMaxMidiTick) {
            return make_error(
                ScheduleErrorCode::TickOverflow,
                "MIDI event tick exceeds kMaxMidiTick");
        }
        if (ev.tick > sequence.end_tick || (i > 0U && ev.tick < prev_event_tick)) {
            return make_error(
                ScheduleErrorCode::InvalidEventTick,
                "MIDI events must be non-decreasing in tick and <= end_tick");
        }
        if (!advance_to(ev.tick)) {
            return MidiScheduleResult{std::nullopt, std::move(seg_error)};
        }
        scheduled.push_back(ScheduledMidiEvent{cur_frame, ev});
        prev_event_tick = ev.tick;
    }

    if (!advance_to(sequence.end_tick)) {
        return MidiScheduleResult{std::nullopt, std::move(seg_error)};
    }

    if (cur_frame > max_render_frames) {
        return make_error(
            ScheduleErrorCode::DurationLimitExceeded,
            "computed EOT frame exceeds max_render_frames");
    }

    MidiSchedule result;
    result.eot_frame = cur_frame;
    result.final_remainder = cur_rem;
    result.denominator = denominator;
    result.events = std::move(scheduled);

    return MidiScheduleResult{std::move(result), ScheduleError{ScheduleErrorCode::None, ""}};
}

} // namespace kestrel
