#pragma once

#include "kestrel/live_midi_event.hpp"

#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace kestrel {

enum class SpscPushStatus : std::uint8_t {
    Ok = 0,
    Overflowed,
    GenerationExhausted,
    SourceDisabled,
};

/// Strict single-producer / single-consumer bounded ring buffer with
/// non-wrapping generation-based overflow recovery.
/// - Producer owns `tail_`, `producer_generation_`, `overflow_count_`.
/// - Consumer owns `head_` and `consumer_generation_`.
/// - Neither thread ever resets the other thread's indices while active.
template <typename T, std::size_t Capacity = kDefaultMidiEventQueueCapacity>
class SpscRingBuffer final {
public:
    static_assert(
        Capacity >= 2U && (Capacity & (Capacity - 1U)) == 0U,
        "SpscRingBuffer Capacity must be a power of two >= 2");
    static_assert(std::is_trivially_copyable_v<T>, "T must be trivially copyable");
    static_assert(std::is_trivially_destructible_v<T>, "T must be trivially destructible");
    static_assert(
        requires(T t) {
            { t.generation } -> std::convertible_to<std::uint64_t>;
        },
        "T must have a generation field");

    SpscRingBuffer() = default;
    SpscRingBuffer(const SpscRingBuffer&) = delete;
    SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;
    SpscRingBuffer(SpscRingBuffer&&) = delete;
    SpscRingBuffer& operator=(SpscRingBuffer&&) = delete;

    [[nodiscard]] static constexpr std::size_t capacity() noexcept {
        return Capacity;
    }

    /// Producer-only non-blocking enqueue.
    /// Stamps `item.generation` with the active `producer_generation_`.
    /// On full queue: increments `overflow_count_` and either advances
    /// `producer_generation_` or fails closed if `producer_generation_ == UINT64_MAX`.
    [[nodiscard]] SpscPushStatus push(T item) noexcept {
        if (source_disabled_.value.load(std::memory_order_acquire)) {
            return SpscPushStatus::SourceDisabled;
        }

        const std::size_t tail = tail_.value.load(std::memory_order_relaxed);
        const std::size_t head = head_.value.load(std::memory_order_acquire);
        const std::uint64_t gen = producer_generation_.value.load(std::memory_order_relaxed);

        if ((tail - head) >= Capacity) {
            overflow_count_.value.fetch_add(1U, std::memory_order_relaxed);
            if (gen == std::numeric_limits<std::uint64_t>::max()) {
                source_disabled_.value.store(true, std::memory_order_release);
                return SpscPushStatus::GenerationExhausted;
            }
            producer_generation_.value.store(gen + 1U, std::memory_order_release);
            return SpscPushStatus::Overflowed;
        }

        item.generation = gen;
        storage_[tail & kMask] = item;
        tail_.value.store(tail + 1U, std::memory_order_release);
        return SpscPushStatus::Ok;
    }

    /// Consumer-only non-blocking peek at the head item without advancing `head_`.
    [[nodiscard]] bool try_peek(T& out) const noexcept {
        const std::size_t head = head_.value.load(std::memory_order_relaxed);
        const std::size_t tail = tail_.value.load(std::memory_order_acquire);
        if (head == tail) {
            return false;
        }
        out = storage_[head & kMask];
        return true;
    }

    /// Consumer-only advance of `head_` by one item.
    /// Precondition: caller previously observed `try_peek()` returning true.
    void pop_discard() noexcept {
        const std::size_t head = head_.value.load(std::memory_order_relaxed);
        head_.value.store(head + 1U, std::memory_order_release);
    }

    /// Consumer-only pop (peek + advance).
    [[nodiscard]] bool try_pop(T& out) noexcept {
        if (!try_peek(out)) {
            return false;
        }
        pop_discard();
        return true;
    }

    [[nodiscard]] std::uint64_t producer_generation() const noexcept {
        return producer_generation_.value.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::uint64_t consumer_generation() const noexcept {
        return consumer_generation_;
    }

    void set_consumer_generation(const std::uint64_t gen) noexcept {
        consumer_generation_ = gen;
    }

    [[nodiscard]] bool is_source_disabled() const noexcept {
        return source_disabled_.value.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::uint64_t overflow_count() const noexcept {
        return overflow_count_.value.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::size_t size_approx() const noexcept {
        const std::size_t tail = tail_.value.load(std::memory_order_acquire);
        const std::size_t head = head_.value.load(std::memory_order_acquire);
        return tail - head;
    }

    [[nodiscard]] bool empty_approx() const noexcept {
        return size_approx() == 0U;
    }

    /// Off-RT reset permitted ONLY after both producer and consumer have quiesced.
    /// If either side is not confirmed quiesced or initial_generation == 0,
    /// leaves queue state untouched and returns false.
    [[nodiscard]] bool reset_after_quiescence(
        const bool producer_quiesced,
        const bool consumer_quiesced,
        const std::uint64_t initial_generation = 1U) noexcept {
        if (!producer_quiesced || !consumer_quiesced || initial_generation == 0U) {
            source_disabled_.value.store(true, std::memory_order_release);
            return false;
        }
        for (T& slot : storage_) {
            slot = T{};
        }
        head_.value.store(0U, std::memory_order_relaxed);
        tail_.value.store(0U, std::memory_order_relaxed);
        producer_generation_.value.store(initial_generation, std::memory_order_relaxed);
        consumer_generation_ = initial_generation;
        overflow_count_.value.store(0U, std::memory_order_relaxed);
        source_disabled_.value.store(false, std::memory_order_release);
        return true;
    }

private:
    static constexpr std::size_t kMask = Capacity - 1U;

    template <typename M>
    struct CacheLineSlot final {
        M value{};
        std::array<std::uint8_t, 64U - sizeof(M)> pad{};
    };

    CacheLineSlot<std::atomic<std::size_t>> head_{};
    CacheLineSlot<std::atomic<std::size_t>> tail_{};
    CacheLineSlot<std::atomic<std::uint64_t>> producer_generation_{std::atomic<std::uint64_t>{1U}};
    CacheLineSlot<std::atomic<bool>> source_disabled_{std::atomic<bool>{false}};
    CacheLineSlot<std::atomic<std::uint64_t>> overflow_count_{std::atomic<std::uint64_t>{0U}};
    std::uint64_t consumer_generation_{1U};
    std::array<T, Capacity> storage_{};
};

using LiveMidiEventQueue = SpscRingBuffer<LiveMidiEvent, kDefaultMidiEventQueueCapacity>;

} // namespace kestrel
