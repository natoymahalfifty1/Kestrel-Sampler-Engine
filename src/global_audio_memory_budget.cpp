#include "kestrel/global_audio_memory_budget.hpp"

namespace kestrel {

bool GlobalAudioMemoryBudget::try_reserve(
    const AudioMemoryPool pool,
    const std::size_t bytes) noexcept {
    if (!is_valid_audio_memory_pool(pool)) {
        return false;
    }
    if (bytes == 0U) {
        return true;
    }

    const std::size_t cap = pool_cap(pool);
    if (bytes > cap || bytes > kGlobalAudioMemoryCeilingBytes) {
        return false;
    }

    // Reserve from global ceiling first so total_reserved_ never exceeds 492 MiB.
    std::size_t cur_total = total_reserved_.load(std::memory_order_acquire);
    for (;;) {
        if (bytes > (kGlobalAudioMemoryCeilingBytes - cur_total)) {
            return false;
        }
        if (total_reserved_.compare_exchange_weak(
                cur_total,
                cur_total + bytes,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            break;
        }
    }

    auto& pool_counter = pool_reserved_[static_cast<std::size_t>(pool)];
    std::size_t cur_pool = pool_counter.load(std::memory_order_acquire);
    for (;;) {
        if (bytes > (cap - cur_pool)) {
            total_reserved_.fetch_sub(bytes, std::memory_order_acq_rel);
            return false;
        }
        if (pool_counter.compare_exchange_weak(
                cur_pool,
                cur_pool + bytes,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            return true;
        }
    }
}

bool GlobalAudioMemoryBudget::release(
    const AudioMemoryPool pool,
    const std::size_t bytes) noexcept {
    if (!is_valid_audio_memory_pool(pool)) {
        return false;
    }
    if (bytes == 0U) {
        return true;
    }

    auto& pool_counter = pool_reserved_[static_cast<std::size_t>(pool)];
    std::size_t cur_pool = pool_counter.load(std::memory_order_acquire);
    for (;;) {
        if (bytes > cur_pool) {
            return false;
        }
        if (pool_counter.compare_exchange_weak(
                cur_pool,
                cur_pool - bytes,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            break;
        }
    }

    total_reserved_.fetch_sub(bytes, std::memory_order_acq_rel);
    return true;
}

std::size_t GlobalAudioMemoryBudget::reserved_bytes(const AudioMemoryPool pool) const noexcept {
    if (!is_valid_audio_memory_pool(pool)) {
        return 0U;
    }
    return pool_reserved_[static_cast<std::size_t>(pool)].load(std::memory_order_acquire);
}

std::size_t GlobalAudioMemoryBudget::total_reserved_bytes() const noexcept {
    return total_reserved_.load(std::memory_order_acquire);
}

bool BudgetReservationGuard::try_reserve(
    const AudioMemoryPool pool,
    const std::size_t bytes) noexcept {
    if (budget_ == nullptr || !is_valid_audio_memory_pool(pool)) {
        release_all();
        return false;
    }
    if (!budget_->try_reserve(pool, bytes)) {
        release_all();
        return false;
    }
    reserved_[static_cast<std::size_t>(pool)] += bytes;
    return true;
}

void BudgetReservationGuard::release_all() noexcept {
    if (budget_ == nullptr) {
        return;
    }
    for (std::size_t i = 0U; i < kAudioMemoryPoolCount; ++i) {
        if (reserved_[i] > 0U) {
            (void)budget_->release(static_cast<AudioMemoryPool>(i), reserved_[i]);
            reserved_[i] = 0U;
        }
    }
}

std::size_t BudgetReservationGuard::reserved_bytes(const AudioMemoryPool pool) const noexcept {
    if (!is_valid_audio_memory_pool(pool)) {
        return 0U;
    }
    return reserved_[static_cast<std::size_t>(pool)];
}

std::size_t BudgetReservationGuard::total_reserved_bytes() const noexcept {
    std::size_t total = 0U;
    for (const std::size_t b : reserved_) {
        total += b;
    }
    return total;
}

} // namespace kestrel
