#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace kestrel {

inline constexpr std::size_t kAudioMemoryMiB = 1024ULL * 1024ULL;

inline constexpr std::size_t kSampleRamAndPreloadCapBytes = 384ULL * kAudioMemoryMiB;
inline constexpr std::size_t kSingleInstrumentPreloadMaxBytes = 256ULL * kAudioMemoryMiB;
inline constexpr std::size_t kStreamRingCapBytes = 16ULL * kAudioMemoryMiB;
inline constexpr std::size_t kWorkerPageCacheCapBytes = 64ULL * kAudioMemoryMiB;
inline constexpr std::size_t kDecoderScratchCapBytes = 4ULL * kAudioMemoryMiB;
inline constexpr std::size_t kMetadataAndSelectorCapBytes = 24ULL * kAudioMemoryMiB;
inline constexpr std::size_t kGlobalAudioMemoryCeilingBytes = 492ULL * kAudioMemoryMiB;

static_assert(
    kGlobalAudioMemoryCeilingBytes == 515899392ULL,
    "Global audio memory ceiling must be exactly 492 MiB (515,899,392 bytes)");
static_assert(
    kSampleRamAndPreloadCapBytes + kStreamRingCapBytes + kWorkerPageCacheCapBytes +
            kDecoderScratchCapBytes + kMetadataAndSelectorCapBytes ==
        kGlobalAudioMemoryCeilingBytes,
    "Five disjoint memory pool caps must sum exactly to 492 MiB");
static_assert(
    kSingleInstrumentPreloadMaxBytes <= kSampleRamAndPreloadCapBytes,
    "Single-instrument preload limit must not exceed SampleRamAndPreload pool cap");

static_assert(
    std::atomic<std::size_t>::is_always_lock_free,
    "GlobalAudioMemoryBudget requires std::atomic<std::size_t> to be always lock-free");

enum class AudioMemoryPool : std::uint8_t {
    SampleRamAndPreload = 0,
    StreamRing = 1,
    WorkerPageCache = 2,
    DecoderScratch = 3,
    MetadataAndSelector = 4,
};

inline constexpr std::size_t kAudioMemoryPoolCount = 5U;

[[nodiscard]] constexpr bool is_valid_audio_memory_pool(const AudioMemoryPool pool) noexcept {
    return static_cast<std::size_t>(pool) < kAudioMemoryPoolCount;
}

[[nodiscard]] constexpr std::size_t audio_memory_pool_cap(const AudioMemoryPool pool) noexcept {
    switch (pool) {
    case AudioMemoryPool::SampleRamAndPreload:
        return kSampleRamAndPreloadCapBytes;
    case AudioMemoryPool::StreamRing:
        return kStreamRingCapBytes;
    case AudioMemoryPool::WorkerPageCache:
        return kWorkerPageCacheCapBytes;
    case AudioMemoryPool::DecoderScratch:
        return kDecoderScratchCapBytes;
    case AudioMemoryPool::MetadataAndSelector:
        return kMetadataAndSelectorCapBytes;
    }
    return 0U;
}

/// Lock-free, allocation-free global memory-budget tracker enforcing the five
/// disjoint Phase 2 pools and the 492 MiB global hard ceiling.
class GlobalAudioMemoryBudget final {
public:
    GlobalAudioMemoryBudget() noexcept = default;
    ~GlobalAudioMemoryBudget() noexcept = default;

    GlobalAudioMemoryBudget(const GlobalAudioMemoryBudget&) = delete;
    GlobalAudioMemoryBudget& operator=(const GlobalAudioMemoryBudget&) = delete;
    GlobalAudioMemoryBudget(GlobalAudioMemoryBudget&&) = delete;
    GlobalAudioMemoryBudget& operator=(GlobalAudioMemoryBudget&&) = delete;

    [[nodiscard]] static constexpr std::size_t pool_cap(const AudioMemoryPool pool) noexcept {
        return audio_memory_pool_cap(pool);
    }

    [[nodiscard]] static constexpr std::size_t global_cap() noexcept {
        return kGlobalAudioMemoryCeilingBytes;
    }

    /// Atomically reserves `bytes` from `pool` and the global ceiling before any
    /// consumer allocation. Returns false (with counters unchanged) if `pool` is
    /// invalid or either the pool cap or 492 MiB global ceiling would be exceeded.
    /// Zero-byte reservations for valid pools succeed as a no-op.
    [[nodiscard]] bool try_reserve(AudioMemoryPool pool, std::size_t bytes) noexcept;

    /// Atomically releases `bytes` from `pool` and the global counter.
    /// Returns false without modifying counters if `pool` is invalid or if
    /// releasing `bytes` would underflow the pool or global counter.
    /// Zero-byte releases for valid pools succeed as a no-op.
    [[nodiscard]] bool release(AudioMemoryPool pool, std::size_t bytes) noexcept;

    [[nodiscard]] std::size_t reserved_bytes(AudioMemoryPool pool) const noexcept;
    [[nodiscard]] std::size_t total_reserved_bytes() const noexcept;

private:
    std::array<std::atomic<std::size_t>, kAudioMemoryPoolCount> pool_reserved_{};
    std::atomic<std::size_t> total_reserved_{0U};
};

/// Move-only, non-throwing RAII reservation guard supporting multi-pool
/// reservations with automatic rollback on partial failure.
///
/// Thread-ownership assumptions:
/// - A single guard instance is owned and mutated by one thread at a time
///   (e.g., an off-RT loader thread) while the underlying `GlobalAudioMemoryBudget`
///   supports concurrent reservations from multiple threads.
/// - Transfer ownership by moving the `BudgetReservationGuard` into the owning
///   runtime-package object; callers must not manually call
///   `GlobalAudioMemoryBudget::release()` for bytes owned by a guard.
/// - The referenced `GlobalAudioMemoryBudget` must strictly outlive every guard
///   that holds reservations against it.
class BudgetReservationGuard final {
public:
    explicit BudgetReservationGuard(GlobalAudioMemoryBudget& budget) noexcept
        : budget_(&budget) {}

    ~BudgetReservationGuard() noexcept {
        release_all();
    }

    BudgetReservationGuard(const BudgetReservationGuard&) = delete;
    BudgetReservationGuard& operator=(const BudgetReservationGuard&) = delete;

    BudgetReservationGuard(BudgetReservationGuard&& other) noexcept
        : budget_(other.budget_),
          reserved_(other.reserved_) {
        other.budget_ = nullptr;
        other.reserved_.fill(0U);
    }

    BudgetReservationGuard& operator=(BudgetReservationGuard&& other) noexcept {
        if (this != &other) {
            release_all();
            budget_ = other.budget_;
            reserved_ = other.reserved_;
            other.budget_ = nullptr;
            other.reserved_.fill(0U);
        }
        return *this;
    }

    /// Reserves `bytes` in `pool`. If reservation fails, automatically rolls
    /// back all prior reservations held by this guard and returns false.
    [[nodiscard]] bool try_reserve(AudioMemoryPool pool, std::size_t bytes) noexcept;

    /// Releases all reservations currently held by this guard.
    void release_all() noexcept;

    [[nodiscard]] std::size_t reserved_bytes(AudioMemoryPool pool) const noexcept;
    [[nodiscard]] std::size_t total_reserved_bytes() const noexcept;

private:
    GlobalAudioMemoryBudget* budget_{nullptr};
    std::array<std::size_t, kAudioMemoryPoolCount> reserved_{};
};

} // namespace kestrel
