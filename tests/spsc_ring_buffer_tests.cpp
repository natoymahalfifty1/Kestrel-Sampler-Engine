#include "kestrel/spsc_ring_buffer.hpp"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

kestrel::LiveMidiEvent make_note_on(
    const std::uint64_t frame,
    const std::uint8_t note = 60U,
    const std::uint8_t vel = 100U) noexcept {
    kestrel::LiveMidiEvent ev;
    ev.target_frame = frame;
    ev.type = kestrel::LiveMidiEventType::NoteOn;
    ev.channel = 0U;
    ev.data1 = note;
    ev.data2 = vel;
    return ev;
}

void test_empty_and_fifo() {
    kestrel::SpscRingBuffer<kestrel::LiveMidiEvent, 8U> q;
    require(q.empty_approx(), "New queue must be empty");
    require(q.size_approx() == 0U, "New queue size must be 0");
    require(q.producer_generation() == 1U, "Initial producer generation must be 1");
    require(q.consumer_generation() == 1U, "Initial consumer generation must be 1");

    kestrel::LiveMidiEvent peeked{};
    require(!q.try_peek(peeked), "try_peek on empty queue must return false");
    require(!q.try_pop(peeked), "try_pop on empty queue must return false");

    for (std::uint64_t i = 0U; i < 5U; ++i) {
        const auto status = q.push(make_note_on(i, static_cast<std::uint8_t>(60U + i)));
        require(status == kestrel::SpscPushStatus::Ok, "Push within capacity must succeed");
    }
    require(q.size_approx() == 5U, "Queue size must be 5");

    for (std::uint64_t i = 0U; i < 5U; ++i) {
        kestrel::LiveMidiEvent ev{};
        require(q.try_peek(ev), "try_peek must succeed");
        require(ev.target_frame == i, "try_peek must preserve FIFO order");
        require(ev.generation == 1U, "Enqueued event generation must be 1");
        kestrel::LiveMidiEvent popped{};
        require(q.try_pop(popped), "try_pop must succeed");
        require(popped.target_frame == i, "try_pop must return same FIFO item");
        require(popped.data1 == static_cast<std::uint8_t>(60U + i), "Payload mismatch");
    }
    require(q.empty_approx(), "Queue must be empty after popping all items");
}

void test_capacity_boundaries_and_wraparound() {
    kestrel::SpscRingBuffer<kestrel::LiveMidiEvent, 4U> q;
    for (int cycle = 0; cycle < 10; ++cycle) {
        for (std::size_t i = 0U; i < q.capacity(); ++i) {
            const auto st = q.push(make_note_on(
                static_cast<std::uint64_t>(cycle) * 10U + static_cast<std::uint64_t>(i)));
            require(st == kestrel::SpscPushStatus::Ok, "Fill to exact capacity must succeed");
        }
        require(q.size_approx() == 4U, "Full queue size must equal capacity");

        // Next push overflows and increments generation.
        const auto ov = q.push(make_note_on(999U));
        require(ov == kestrel::SpscPushStatus::Overflowed, "Push past capacity must overflow");
        require(q.overflow_count() == static_cast<std::uint64_t>(cycle + 1),
                "Overflow count must increment");
        require(q.producer_generation() == static_cast<std::uint64_t>(cycle + 2),
                "Producer generation must increment on overflow");

        for (std::size_t i = 0U; i < q.capacity(); ++i) {
            kestrel::LiveMidiEvent ev{};
            require(q.try_pop(ev), "Pop during wraparound cycle must succeed");
            require(ev.target_frame ==
                        static_cast<std::uint64_t>(cycle) * 10U + static_cast<std::uint64_t>(i),
                    "Wraparound FIFO frame mismatch");
            require(ev.generation == static_cast<std::uint64_t>(cycle + 1),
                    "Event must carry pre-overflow generation");
        }
        require(q.empty_approx(), "Queue must be empty after draining cycle");
    }

    // Default 2048-capacity queue boundary check.
    kestrel::LiveMidiEventQueue default_q;
    require(default_q.capacity() == 2048U, "Default queue capacity must be 2048");
    for (std::size_t i = 0U; i < 2048U; ++i) {
        require(default_q.push(make_note_on(i)) == kestrel::SpscPushStatus::Ok,
                "Default queue fill must succeed up to 2048");
    }
    require(default_q.push(make_note_on(2048U)) == kestrel::SpscPushStatus::Overflowed,
            "Default queue 2049th push must overflow");
}

void test_generation_exhaustion_and_quiescence_reset() {
    kestrel::SpscRingBuffer<kestrel::LiveMidiEvent, 4U> q;

    // Unconfirmed quiescence must refuse reset and disable source.
    require(!q.reset_after_quiescence(false, true),
            "Reset without producer quiescence must fail");
    require(q.is_source_disabled(), "Failed quiescence check must leave source disabled");
    require(!q.reset_after_quiescence(true, false),
            "Reset without consumer quiescence must fail");
    require(q.is_source_disabled(), "Failed quiescence check must keep source disabled");

    // Seed generation to UINT64_MAX after confirming both sides quiesced.
    require(q.reset_after_quiescence(true, true, std::numeric_limits<std::uint64_t>::max()),
            "Quiescence-verified reset to UINT64_MAX must succeed");
    require(!q.is_source_disabled(), "Source must be enabled after valid reset");
    require(q.producer_generation() == std::numeric_limits<std::uint64_t>::max(),
            "Producer generation must be UINT64_MAX");

    // Fill queue at UINT64_MAX.
    for (std::size_t i = 0U; i < 4U; ++i) {
        require(q.push(make_note_on(i)) == kestrel::SpscPushStatus::Ok,
                "Push at UINT64_MAX while space remains must succeed");
    }

    // Overflow at UINT64_MAX must fail closed and NEVER wrap to 0 or 1.
    const auto ex = q.push(make_note_on(100U));
    require(ex == kestrel::SpscPushStatus::GenerationExhausted,
            "Overflow at UINT64_MAX must return GenerationExhausted");
    require(q.is_source_disabled(), "Source must fail closed on generation exhaustion");
    require(q.producer_generation() == std::numeric_limits<std::uint64_t>::max(),
            "Generation must never wrap on exhaustion");

    // Subsequent pushes while disabled must return SourceDisabled without mutating generation.
    require(q.push(make_note_on(101U)) == kestrel::SpscPushStatus::SourceDisabled,
            "Push while source disabled must return SourceDisabled");
    require(q.producer_generation() == std::numeric_limits<std::uint64_t>::max(),
            "Generation must remain UINT64_MAX while disabled");

    // Clean quiescence-verified reset restores generation 1.
    require(q.reset_after_quiescence(true, true),
            "Clean quiescence reset must succeed");
    require(!q.is_source_disabled(), "Source must re-enable after clean reset");
    require(q.producer_generation() == 1U, "Producer generation must reset to 1");
    require(q.consumer_generation() == 1U, "Consumer generation must reset to 1");
    require(q.overflow_count() == 0U, "Overflow count must reset to 0");
    require(q.push(make_note_on(1U)) == kestrel::SpscPushStatus::Ok,
            "Push after clean reset must succeed");
}

void test_concurrent_spsc_stress() {
    kestrel::LiveMidiEventQueue q;
    constexpr std::uint64_t kTotalEvents = 200000U;

    std::atomic<bool> producer_done{false};
    std::uint64_t accepted_count = 0U;
    std::uint64_t overflowed_count = 0U;

    std::thread producer([&]() {
        for (std::uint64_t i = 0U; i < kTotalEvents; ++i) {
            const auto st = q.push(make_note_on(i, static_cast<std::uint8_t>(i & 0x7FU)));
            if (st == kestrel::SpscPushStatus::Ok) {
                ++accepted_count;
            } else {
                ++overflowed_count;
            }
        }
        producer_done.store(true, std::memory_order_release);
    });

    std::uint64_t consumed_count = 0U;
    std::uint64_t last_frame = 0U;
    bool have_last = false;
    std::uint64_t last_gen = 1U;

    std::thread consumer([&]() {
        kestrel::LiveMidiEvent ev{};
        while (!producer_done.load(std::memory_order_acquire) || !q.empty_approx()) {
            if (q.try_pop(ev)) {
                if (have_last) {
                    require(ev.target_frame > last_frame,
                            "Concurrent SPSC events must be strictly increasing (no dupes/reorder)");
                }
                require(ev.generation >= last_gen,
                        "Event generation must be monotonically non-decreasing");
                last_gen = ev.generation;
                last_frame = ev.target_frame;
                have_last = true;
                ++consumed_count;
            }
        }
    });

    producer.join();
    consumer.join();

    require(accepted_count + overflowed_count == kTotalEvents,
            "All attempted events must be accounted for");
    require(consumed_count == accepted_count,
            "Every successfully enqueued event must be consumed without loss or duplication");
    require(q.overflow_count() == overflowed_count,
            "Queue overflow telemetry must match producer overflow count");
}

} // namespace

int main() {
    try {
        test_empty_and_fifo();
        test_capacity_boundaries_and_wraparound();
        test_generation_exhaustion_and_quiescence_reset();
        test_concurrent_spsc_stress();
        std::cout << "kestrel_spsc_ring_buffer_tests: PASS\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_spsc_ring_buffer_tests FAIL: " << ex.what() << "\n";
        return 1;
    }
}
