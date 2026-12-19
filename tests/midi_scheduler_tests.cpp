#include "kestrel/midi_scheduler.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

using namespace kestrel;

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_vector_a_max_bounds() {
    constexpr std::uint64_t ppqn = 32767ULL;
    constexpr std::uint64_t tempo_us = 16777215ULL;
    constexpr std::uint64_t delta_ticks = 1000000000ULL;
    constexpr std::uint64_t num = 48000ULL * tempo_us;
    constexpr std::uint64_t den = 1000000ULL * ppqn;

    static_assert(num == 805306320000ULL);
    static_assert(den == 32767000000ULL);
    static_assert(den == kMaxTickToFrameDenominator);

    const UInt128 scaled = mul_u64(delta_ticks, num);
    require(scaled.hi < den, "precondition scaled.hi < den must hold");
    const DivModResult dm = divmod_u128_u64(scaled, den);
    require(dm.quotient == 24576748558ULL, "Test A exact quotient mismatch");
    require(dm.remainder == 14000000ULL, "Test A exact remainder mismatch");

    // Verify schedule_midi_sequence() rejects this duration against kMaxRenderFrames
    MidiSequence seq;
    seq.ppqn = static_cast<std::uint16_t>(ppqn);
    seq.end_tick = delta_ticks;
    seq.tempo_events.push_back(MidiTempoEvent{0U, static_cast<std::uint32_t>(tempo_us)});
    const auto res = schedule_midi_sequence(seq);
    require(!res.ok() && res.error.code == ScheduleErrorCode::DurationLimitExceeded,
            "Test A must be rejected with DurationLimitExceeded");
}

void test_vector_b_carried_remainder() {
    constexpr std::uint64_t ppqn = 480ULL;
    constexpr std::uint64_t den = 1000000ULL * ppqn;
    static_assert(den == 480000000ULL);

    // Segment 1: tick 0 -> 1, tempo = 333,333 us
    const std::uint64_t num1 = 48000ULL * 333333ULL;
    const DivModResult dm1 = divmod_u128_u64(mul_u64(1ULL, num1), den);
    require(dm1.quotient == 33ULL, "Test B segment 1 quotient mismatch");
    require(dm1.remainder == 159984000ULL, "Test B segment 1 remainder mismatch");

    // Segment 2: tick 1 -> 2, tempo = 666,667 us + carried remainder
    const std::uint64_t num2 = 48000ULL * 666667ULL;
    const UInt128 scaled2 = add_u64(mul_u64(1ULL, num2), dm1.remainder);
    require(scaled2.hi == 0ULL && scaled2.lo == 32160000000ULL,
            "Test B segment 2 numerator + carried remainder mismatch");
    const DivModResult dm2 = divmod_u128_u64(scaled2, den);
    require(dm2.quotient == 67ULL, "Test B segment 2 quotient mismatch");
    require(dm2.remainder == 0ULL, "Test B segment 2 remainder mismatch");
    require(dm1.quotient + dm2.quotient == 100ULL, "Test B total must be exactly 100 frames");

    // Verify end-to-end through schedule_midi_sequence()
    MidiSequence seq;
    seq.ppqn = 480U;
    seq.end_tick = 2U;
    seq.tempo_events = {
        MidiTempoEvent{0U, 333333U},
        MidiTempoEvent{1U, 666667U},
    };
    seq.events = {
        MidiEvent{0U, 0U, 0U, MidiEventType::NoteOn, 0U, 60U, 100U},
        MidiEvent{1U, 0U, 1U, MidiEventType::NoteOn, 0U, 62U, 100U},
        MidiEvent{2U, 0U, 2U, MidiEventType::NoteOff, 0U, 60U, 0U},
    };
    const auto res = schedule_midi_sequence(seq);
    require(res.ok(), "Test B schedule must succeed");
    require(res.schedule->eot_frame == 100ULL && res.schedule->final_remainder == 0ULL &&
                res.schedule->denominator == den,
            "Test B schedule EOT/remainder/denominator mismatch");
    require(res.schedule->events.size() == 3U, "Test B event count mismatch");
    require(res.schedule->events[0].frame == 0ULL &&
                res.schedule->events[1].frame == 33ULL &&
                res.schedule->events[2].frame == 100ULL,
            "Test B scheduled event frames mismatch");
}

void test_arithmetic_helpers_edge_cases() {
    // mul_u64 max * max
    const UInt128 m = mul_u64(
        std::numeric_limits<std::uint64_t>::max(),
        std::numeric_limits<std::uint64_t>::max());
    require(m.hi == 0xFFFFFFFFFFFFFFFEULL && m.lo == 1ULL, "mul_u64(max, max) mismatch");

    // add_u64 carry propagation across 64-bit boundary
    const UInt128 a = add_u64(UInt128{5ULL, std::numeric_limits<std::uint64_t>::max()}, 1ULL);
    require(a.hi == 6ULL && a.lo == 0ULL, "add_u64 carry mismatch");

    // divmod_u128_u64 zero numerator
    const DivModResult z = divmod_u128_u64(UInt128{0ULL, 0ULL}, 480000000ULL);
    require(z.quotient == 0ULL && z.remainder == 0ULL, "divmod zero mismatch");
}

void test_scheduling_ordering_and_boundaries() {
    // Distinct ticks quantizing to the same frame (ppqn=480, tempo=1000 us -> 48 frames / 480 ticks = 0.1 frame/tick -> ticks 0, 5, 9 all frame 0)
    MidiSequence seq;
    seq.ppqn = 480U;
    seq.end_tick = 480U;
    seq.tempo_events = {MidiTempoEvent{0U, 1000U}};
    seq.events = {
        MidiEvent{0U, 0U, 0U, MidiEventType::SustainPedal, 0U, 64U, 127U},
        MidiEvent{0U, 0U, 1U, MidiEventType::NoteOn, 0U, 60U, 100U},
        MidiEvent{5U, 1U, 0U, MidiEventType::NoteOff, 0U, 60U, 0U},
        MidiEvent{9U, 1U, 1U, MidiEventType::NoteOn, 0U, 64U, 90U},
    };
    const auto r1 = schedule_midi_sequence(seq);
    require(r1.ok(), "same-frame schedule must succeed");
    require(r1.schedule->events.size() == 4U, "event count");
    for (std::size_t i = 0U; i < 4U; ++i) {
        require(r1.schedule->events[i].frame == 0ULL, "ticks 0, 5, 9 must all quantize to frame 0");
    }
    require(r1.schedule->events[0].event.type == MidiEventType::SustainPedal &&
                r1.schedule->events[1].event.tick == 0U &&
                r1.schedule->events[2].event.tick == 5U &&
                r1.schedule->events[3].event.tick == 9U,
            "event ordering must be preserved across same-frame quantization");

    // Repeat determinism
    const auto r2 = schedule_midi_sequence(seq);
    require(r2.ok() && r2.schedule->eot_frame == r1.schedule->eot_frame &&
                r2.schedule->final_remainder == r1.schedule->final_remainder,
            "repeat scheduling must be identical");

    // Exact duration-limit boundary: eot_frame == max_render_frames PASS, +1 FAIL
    MidiSequence dur;
    dur.ppqn = 480U;
    dur.end_tick = 480U; // 1 quarter note at 500,000 us = 24,000 frames
    dur.tempo_events = {MidiTempoEvent{0U, 500000U}};
    require(schedule_midi_sequence(dur, 24000ULL).ok(), "exact duration limit must pass");
    const auto over = schedule_midi_sequence(dur, 23999ULL);
    require(!over.ok() && over.error.code == ScheduleErrorCode::DurationLimitExceeded,
            "1 frame over duration limit must fail with DurationLimitExceeded");

    // Zero delta tick / empty events
    MidiSequence zero;
    zero.ppqn = 480U;
    zero.end_tick = 0U;
    zero.tempo_events = {MidiTempoEvent{0U, 500000U}};
    const auto zr = schedule_midi_sequence(zero);
    require(zr.ok() && zr.schedule->eot_frame == 0ULL && zr.schedule->final_remainder == 0ULL,
            "zero-length sequence must schedule cleanly");
}

void test_invalid_inputs() {
    MidiSequence base;
    base.ppqn = 480U;
    base.end_tick = 480U;
    base.tempo_events = {MidiTempoEvent{0U, 500000U}};

    // Invalid config
    require(schedule_midi_sequence(base, 0U).error.code == ScheduleErrorCode::InvalidConfig, "max 0");
    require(schedule_midi_sequence(base, kMaxRenderFrames + 1ULL).error.code == ScheduleErrorCode::InvalidConfig,
            "max > kMaxRenderFrames");

    // Invalid PPQN
    MidiSequence bad = base;
    bad.ppqn = 0U;
    require(schedule_midi_sequence(bad).error.code == ScheduleErrorCode::InvalidPpqn, "ppqn 0");
    bad.ppqn = 32768U;
    require(schedule_midi_sequence(bad).error.code == ScheduleErrorCode::InvalidPpqn, "ppqn 32768");

    // Invalid tempo
    bad = base;
    bad.tempo_events.clear();
    require(schedule_midi_sequence(bad).error.code == ScheduleErrorCode::InvalidTempo, "empty tempo");
    bad = base;
    bad.tempo_events = {MidiTempoEvent{1U, 500000U}};
    require(schedule_midi_sequence(bad).error.code == ScheduleErrorCode::InvalidTempo, "tempo not at 0");
    bad = base;
    bad.tempo_events = {MidiTempoEvent{0U, 0U}};
    require(schedule_midi_sequence(bad).error.code == ScheduleErrorCode::InvalidTempo, "tempo 0");
    bad = base;
    bad.tempo_events = {MidiTempoEvent{0U, kMaxTempoMicroseconds + 1U}};
    require(schedule_midi_sequence(bad).error.code == ScheduleErrorCode::InvalidTempo, "tempo > max");

    // Unsorted / duplicate tempo ticks
    bad = base;
    bad.tempo_events = {MidiTempoEvent{0U, 500000U}, MidiTempoEvent{0U, 400000U}};
    require(schedule_midi_sequence(bad).error.code == ScheduleErrorCode::UnsortedTempoMap, "duplicate tempo tick");

    // Tick overflow & invalid event tick
    bad = base;
    bad.end_tick = kMaxMidiTick + 1ULL;
    require(schedule_midi_sequence(bad).error.code == ScheduleErrorCode::TickOverflow, "end_tick overflow");
    bad = base;
    bad.events = {MidiEvent{481U, 0U, 0U, MidiEventType::NoteOn, 0U, 60U, 100U}};
    require(schedule_midi_sequence(bad).error.code == ScheduleErrorCode::InvalidEventTick, "event > end_tick");
}

} // namespace

int main() {
    try {
        test_vector_a_max_bounds();
        test_vector_b_carried_remainder();
        test_arithmetic_helpers_edge_cases();
        test_scheduling_ordering_and_boundaries();
        test_invalid_inputs();
        std::cout << "kestrel_midi_scheduler_tests: ALL PASSED\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_midi_scheduler_tests FAILED: " << ex.what() << '\n';
        return 1;
    }
}
