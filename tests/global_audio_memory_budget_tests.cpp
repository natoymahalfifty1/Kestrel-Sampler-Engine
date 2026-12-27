#include "kestrel/global_audio_memory_budget.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

void require(const bool cond, const std::string& msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

void test_cap_constants_and_single_instrument_contract() {
    require(kestrel::kAudioMemoryMiB == 1048576ULL, "MiB must be 1048576 bytes");
    require(kestrel::kSampleRamAndPreloadCapBytes == 384ULL * 1024ULL * 1024ULL, "384 MiB");
    require(kestrel::kSingleInstrumentPreloadMaxBytes == 256ULL * 1024ULL * 1024ULL, "256 MiB");
    require(kestrel::kStreamRingCapBytes == 16ULL * 1024ULL * 1024ULL, "16 MiB");
    require(kestrel::kWorkerPageCacheCapBytes == 64ULL * 1024ULL * 1024ULL, "64 MiB");
    require(kestrel::kDecoderScratchCapBytes == 4ULL * 1024ULL * 1024ULL, "4 MiB");
    require(kestrel::kMetadataAndSelectorCapBytes == 24ULL * 1024ULL * 1024ULL, "24 MiB");
    require(kestrel::kGlobalAudioMemoryCeilingBytes == 515899392ULL, "492 MiB = 515899392");

    const std::size_t sum =
        kestrel::GlobalAudioMemoryBudget::pool_cap(kestrel::AudioMemoryPool::SampleRamAndPreload) +
        kestrel::GlobalAudioMemoryBudget::pool_cap(kestrel::AudioMemoryPool::StreamRing) +
        kestrel::GlobalAudioMemoryBudget::pool_cap(kestrel::AudioMemoryPool::WorkerPageCache) +
        kestrel::GlobalAudioMemoryBudget::pool_cap(kestrel::AudioMemoryPool::DecoderScratch) +
        kestrel::GlobalAudioMemoryBudget::pool_cap(kestrel::AudioMemoryPool::MetadataAndSelector);
    require(sum == kestrel::GlobalAudioMemoryBudget::global_cap(), "Pool caps must sum to 492 MiB");

    // Verify single-instrument 256 MiB limit leaves 128 MiB transition headroom in 384 MiB pool.
    require(
        kestrel::kSampleRamAndPreloadCapBytes - kestrel::kSingleInstrumentPreloadMaxBytes ==
            128ULL * kestrel::kAudioMemoryMiB,
        "Transition headroom must be 128 MiB");
}

void test_exact_cap_over_cap_and_pool_isolation() {
    kestrel::GlobalAudioMemoryBudget budget;

    // Exact-cap reservation succeeds.
    require(
        budget.try_reserve(kestrel::AudioMemoryPool::DecoderScratch, kestrel::kDecoderScratchCapBytes),
        "Exact 4 MiB DecoderScratch reservation must succeed");
    require(
        budget.reserved_bytes(kestrel::AudioMemoryPool::DecoderScratch) == kestrel::kDecoderScratchCapBytes,
        "DecoderScratch reserved bytes mismatch");
    require(
        budget.total_reserved_bytes() == kestrel::kDecoderScratchCapBytes,
        "Total reserved bytes mismatch");

    // One-byte-over-cap is rejected without mutating counters.
    require(
        !budget.try_reserve(kestrel::AudioMemoryPool::DecoderScratch, 1U),
        "1 byte over DecoderScratch cap must fail");
    require(
        budget.reserved_bytes(kestrel::AudioMemoryPool::DecoderScratch) == kestrel::kDecoderScratchCapBytes,
        "Failed reservation must not alter pool counter");

    // Pool isolation: other pools remain available up to their own caps.
    require(
        budget.try_reserve(kestrel::AudioMemoryPool::StreamRing, kestrel::kStreamRingCapBytes),
        "StreamRing exact cap must succeed independently");
    require(
        budget.try_reserve(kestrel::AudioMemoryPool::WorkerPageCache, kestrel::kWorkerPageCacheCapBytes),
        "WorkerPageCache exact cap must succeed independently");
    require(
        budget.try_reserve(kestrel::AudioMemoryPool::MetadataAndSelector, kestrel::kMetadataAndSelectorCapBytes),
        "MetadataAndSelector exact cap must succeed independently");
    require(
        budget.try_reserve(kestrel::AudioMemoryPool::SampleRamAndPreload, kestrel::kSampleRamAndPreloadCapBytes),
        "SampleRamAndPreload exact cap must succeed independently");

    require(
        budget.total_reserved_bytes() == kestrel::kGlobalAudioMemoryCeilingBytes,
        "All 5 pools at cap must equal 492 MiB global ceiling");

    // Overflow-safe size_t max rejection.
    require(
        !budget.try_reserve(
            kestrel::AudioMemoryPool::SampleRamAndPreload,
            std::numeric_limits<std::size_t>::max()),
        "SIZE_MAX reservation must fail cleanly");

    require(budget.release(kestrel::AudioMemoryPool::SampleRamAndPreload, kestrel::kSampleRamAndPreloadCapBytes), "Release 1");
    require(budget.release(kestrel::AudioMemoryPool::StreamRing, kestrel::kStreamRingCapBytes), "Release 2");
    require(budget.release(kestrel::AudioMemoryPool::WorkerPageCache, kestrel::kWorkerPageCacheCapBytes), "Release 3");
    require(budget.release(kestrel::AudioMemoryPool::DecoderScratch, kestrel::kDecoderScratchCapBytes), "Release 4");
    require(budget.release(kestrel::AudioMemoryPool::MetadataAndSelector, kestrel::kMetadataAndSelectorCapBytes), "Release 5");
    require(budget.total_reserved_bytes() == 0U, "All counters must return to 0");
}

void test_zero_byte_invalid_pool_and_underflow() {
    kestrel::GlobalAudioMemoryBudget budget;
    const auto invalid_pool = static_cast<kestrel::AudioMemoryPool>(99U);

    require(!kestrel::is_valid_audio_memory_pool(invalid_pool), "Pool 99 must be invalid");
    require(kestrel::GlobalAudioMemoryBudget::pool_cap(invalid_pool) == 0U, "Invalid pool cap must be 0");
    require(!budget.try_reserve(invalid_pool, 0U), "Invalid pool 0-byte reserve must fail");
    require(!budget.try_reserve(invalid_pool, 64U), "Invalid pool reserve must fail");
    require(!budget.release(invalid_pool, 0U), "Invalid pool 0-byte release must fail");
    require(budget.reserved_bytes(invalid_pool) == 0U, "Invalid pool reserved_bytes must be 0");

    // Valid pool zero-byte behavior.
    require(budget.try_reserve(kestrel::AudioMemoryPool::StreamRing, 0U), "Valid 0-byte reserve succeeds");
    require(budget.release(kestrel::AudioMemoryPool::StreamRing, 0U), "Valid 0-byte release succeeds");
    require(budget.total_reserved_bytes() == 0U, "0-byte ops keep total 0");

    // Underflow rejection.
    require(budget.try_reserve(kestrel::AudioMemoryPool::StreamRing, 100U), "Reserve 100");
    require(!budget.release(kestrel::AudioMemoryPool::StreamRing, 101U), "Underflow release 101 must fail");
    require(budget.reserved_bytes(kestrel::AudioMemoryPool::StreamRing) == 100U, "Counter must stay 100");
    require(budget.release(kestrel::AudioMemoryPool::StreamRing, 100U), "Exact release 100 succeeds");
    require(!budget.release(kestrel::AudioMemoryPool::StreamRing, 1U), "Release from 0 must fail");
}

void test_raii_guard_move_and_partial_rollback() {
    kestrel::GlobalAudioMemoryBudget budget;

    // 1. Automatic release on destruction.
    {
        kestrel::BudgetReservationGuard guard(budget);
        require(guard.try_reserve(kestrel::AudioMemoryPool::SampleRamAndPreload, 1024U), "Guard reserve 1");
        require(guard.try_reserve(kestrel::AudioMemoryPool::MetadataAndSelector, 512U), "Guard reserve 2");
        require(budget.total_reserved_bytes() == 1536U, "Total 1536");
    }
    require(budget.total_reserved_bytes() == 0U, "Guard destruction must release all");

    // 2. Move construction & move assignment.
    {
        kestrel::BudgetReservationGuard g1(budget);
        require(g1.try_reserve(kestrel::AudioMemoryPool::SampleRamAndPreload, 2048U), "g1 reserve");

        kestrel::BudgetReservationGuard g2(std::move(g1));
        require(g1.total_reserved_bytes() == 0U, "Moved-from g1 must hold 0");
        require(g2.total_reserved_bytes() == 2048U, "Moved-to g2 must hold 2048");
        require(budget.total_reserved_bytes() == 2048U, "Budget total unchanged on move");

        kestrel::BudgetReservationGuard g3(budget);
        require(g3.try_reserve(kestrel::AudioMemoryPool::DecoderScratch, 512U), "g3 reserve");
        require(budget.total_reserved_bytes() == 2560U, "Budget total 2560");

        g3 = std::move(g2);
        require(g2.total_reserved_bytes() == 0U, "Moved-from g2 must hold 0");
        require(g3.total_reserved_bytes() == 2048U, "g3 holds 2048 after move assignment");
        require(
            budget.reserved_bytes(kestrel::AudioMemoryPool::DecoderScratch) == 0U &&
                budget.total_reserved_bytes() == 2048U,
            "Move assignment must release old g3 reservation");
    }
    require(budget.total_reserved_bytes() == 0U, "All moved guards destroyed -> 0");

    // 3. Partial multi-pool reservation rollback on failure.
    {
        kestrel::BudgetReservationGuard guard(budget);
        require(guard.try_reserve(kestrel::AudioMemoryPool::SampleRamAndPreload, 4096U), "Partial 1");
        require(guard.try_reserve(kestrel::AudioMemoryPool::MetadataAndSelector, 1024U), "Partial 2");
        require(
            !guard.try_reserve(
                kestrel::AudioMemoryPool::DecoderScratch,
                kestrel::kDecoderScratchCapBytes + 1U),
            "Over-cap 3rd reservation must fail");
        require(guard.total_reserved_bytes() == 0U, "Guard must roll back all prior reservations");
        require(budget.total_reserved_bytes() == 0U, "Budget must return to 0 on partial rollback");
    }

    // 4. Move-based ownership transfer into an owning runtime-package object.
    {
        struct OwningRuntimePackage final {
            kestrel::BudgetReservationGuard reservation;
        };

        auto make_package = [&budget]() -> OwningRuntimePackage {
            kestrel::BudgetReservationGuard guard(budget);
            require(guard.try_reserve(kestrel::AudioMemoryPool::SampleRamAndPreload, 8192U), "Pkg preload");
            require(guard.try_reserve(kestrel::AudioMemoryPool::MetadataAndSelector, 1024U), "Pkg meta");
            return OwningRuntimePackage{std::move(guard)};
        };

        {
            OwningRuntimePackage pkg = make_package();
            require(pkg.reservation.total_reserved_bytes() == 9216U, "Owning package holds 9216 bytes");
            require(budget.total_reserved_bytes() == 9216U, "Budget retains 9216 bytes while package lives");
        }
        require(budget.total_reserved_bytes() == 0U, "Budget returns to 0 when owning package is destroyed");
    }
}

void test_concurrent_sample_ram_reservations() {
    kestrel::GlobalAudioMemoryBudget budget;
    constexpr std::size_t kThreads = 8U;
    constexpr std::size_t kIterationsPerThread = 200U;
    constexpr std::size_t kChunkBytes = 4ULL * kestrel::kAudioMemoryMiB; // 4 MiB chunks

    std::atomic<bool> start_flag{false};
    std::atomic<bool> invariant_violated{false};
    std::vector<std::thread> workers;
    workers.reserve(kThreads);

    for (std::size_t t = 0U; t < kThreads; ++t) {
        workers.emplace_back([&]() {
            while (!start_flag.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            std::vector<std::size_t> held_chunks;
            held_chunks.reserve(kIterationsPerThread);
            for (std::size_t i = 0U; i < kIterationsPerThread; ++i) {
                if (budget.try_reserve(kestrel::AudioMemoryPool::SampleRamAndPreload, kChunkBytes)) {
                    held_chunks.push_back(kChunkBytes);
                }
                const std::size_t pool_now =
                    budget.reserved_bytes(kestrel::AudioMemoryPool::SampleRamAndPreload);
                const std::size_t total_now = budget.total_reserved_bytes();
                if (pool_now > kestrel::kSampleRamAndPreloadCapBytes ||
                    total_now > kestrel::kGlobalAudioMemoryCeilingBytes) {
                    invariant_violated.store(true, std::memory_order_release);
                }
                if ((i % 3U) == 0U && !held_chunks.empty()) {
                    const std::size_t rel = held_chunks.back();
                    held_chunks.pop_back();
                    if (!budget.release(kestrel::AudioMemoryPool::SampleRamAndPreload, rel)) {
                        invariant_violated.store(true, std::memory_order_release);
                    }
                }
            }
            for (const std::size_t rel : held_chunks) {
                if (!budget.release(kestrel::AudioMemoryPool::SampleRamAndPreload, rel)) {
                    invariant_violated.store(true, std::memory_order_release);
                }
            }
        });
    }

    start_flag.store(true, std::memory_order_release);
    for (auto& w : workers) {
        w.join();
    }

    require(!invariant_violated.load(std::memory_order_acquire), "Pool or global cap violated under concurrency");
    require(
        budget.reserved_bytes(kestrel::AudioMemoryPool::SampleRamAndPreload) == 0U &&
            budget.total_reserved_bytes() == 0U,
        "All concurrent reservations must return to 0 after release");
}

} // namespace

int main() {
    try {
        test_cap_constants_and_single_instrument_contract();
        test_exact_cap_over_cap_and_pool_isolation();
        test_zero_byte_invalid_pool_and_underflow();
        test_raii_guard_move_and_partial_rollback();
        test_concurrent_sample_ram_reservations();
        std::cout << "kestrel_global_audio_memory_budget_tests: PASS\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_global_audio_memory_budget_tests FAIL: " << ex.what() << "\n";
        return 1;
    }
}
