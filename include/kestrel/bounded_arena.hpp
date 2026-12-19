#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

namespace kestrel {

/// Trivial aggregate pointer-plus-length view for bounded arena-backed records.
/// `data` must refer to valid storage (e.g., an owning arena or another explicitly
/// valid owner) for the entire period of use.
struct StringRef final {
    const char* data;
    std::size_t size;
};

[[nodiscard]] constexpr std::string_view as_string_view(
    const StringRef value) noexcept {
    return value.data == nullptr
        ? std::string_view{}
        : std::string_view{value.data, value.size};
}

static_assert(std::is_trivially_default_constructible_v<StringRef>);
static_assert(std::is_trivially_copyable_v<StringRef>);
static_assert(std::is_trivially_destructible_v<StringRef>);
static_assert(std::is_aggregate_v<StringRef>);

/// Fixed-capacity, non-copyable, movable arena with no upstream fallback allocator,
/// standards-backed aligned backing storage, overflow-safe bounds, and high-water tracking.
///
/// Alignment guarantee (C++20 N4861 [basic.stc.dynamic.allocation] 3.1,
/// [new.delete.single] 14 & 24):
/// - Backing storage is allocated with:
///     ::operator new(capacity_bytes, std::align_val_t{kMaxAlignment}, std::nothrow)
///   and released by AlignedDeleter with the matching:
///     ::operator delete(ptr, std::align_val_t{kMaxAlignment})
/// - Guarantees kMaxAlignment alignment for every non-zero capacity, including very small
///   allocations (1, 2, 4, 8 bytes), without relying on incidental malloc alignment.
/// - Does NOT automatically destroy non-trivial objects stored inside backing_;
///   higher-level owners must destroy live non-trivial objects before releasing or
///   replacing backing storage.
class BoundedArena final {
public:
#if defined(__STDCPP_DEFAULT_NEW_ALIGNMENT__)
    static constexpr std::size_t kMaxAlignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
    static constexpr std::size_t kMaxAlignment = alignof(std::max_align_t);
#endif

    static_assert(kMaxAlignment != 0U && (kMaxAlignment & (kMaxAlignment - 1U)) == 0U,
                  "kMaxAlignment must be a non-zero power of two");

    struct AlignedDeleter final {
        void operator()(std::byte* ptr) const noexcept {
            if (ptr != nullptr) {
                ::operator delete(ptr, std::align_val_t{kMaxAlignment});
            }
        }
    };

    using BackingPtr = std::unique_ptr<std::byte, AlignedDeleter>;

    BoundedArena() noexcept = default;
    BoundedArena(const BoundedArena&) = delete;
    BoundedArena& operator=(const BoundedArena&) = delete;

    BoundedArena(BoundedArena&& other) noexcept
        : backing_(std::move(other.backing_)),
          capacity_bytes_(other.capacity_bytes_),
          offset_(other.offset_),
          high_water_bytes_(other.high_water_bytes_),
          failed_allocations_(other.failed_allocations_) {
        other.reset_counters_to_empty();
    }

    BoundedArena& operator=(BoundedArena&& other) noexcept {
        if (this == &other) {
            return *this;
        }
        backing_ = std::move(other.backing_);
        capacity_bytes_ = other.capacity_bytes_;
        offset_ = other.offset_;
        high_water_bytes_ = other.high_water_bytes_;
        failed_allocations_ = other.failed_allocations_;
        other.reset_counters_to_empty();
        return *this;
    }

    ~BoundedArena() noexcept = default;

    [[nodiscard]] static constexpr bool is_supported_alignment(const std::size_t align) noexcept {
        return align != 0U && (align & (align - 1U)) == 0U && align <= kMaxAlignment;
    }

    [[nodiscard]] static std::optional<BoundedArena> create(
        const std::size_t capacity_bytes) noexcept {
        BoundedArena arena;
        if (capacity_bytes > 0U) {
            void* raw = ::operator new(
                capacity_bytes, std::align_val_t{kMaxAlignment}, std::nothrow);
            if (raw == nullptr) {
                return std::nullopt;
            }
            arena.backing_.reset(static_cast<std::byte*>(raw));
        }
        arena.capacity_bytes_ = capacity_bytes;
        return arena;
    }

    /// Alignment must be a nonzero power of 2 and <= kMaxAlignment.
    /// Validates alignment before checking bytes == 0.
    /// If bytes == 0 with valid alignment: leaves offset_/high_water_bytes_/failed_allocations_
    /// unchanged and returns nullptr.
    /// Non-zero allocation on a null backing fails and increments failed_allocations_.
    /// Overflow-safe alignment: rem = offset_ % alignment; pad = rem == 0 ? 0 : alignment - rem.
    /// On invalid alignment, overflow, or insufficient capacity: leaves offset_/high_water_bytes_
    /// unchanged, increments failed_allocations_, and returns nullptr (no fallback, no rollback).
    [[nodiscard]] void* allocate_bytes(
        const std::size_t bytes,
        const std::size_t alignment) noexcept {
        if (!is_supported_alignment(alignment)) {
            ++failed_allocations_;
            return nullptr;
        }
        if (bytes == 0U) {
            return nullptr;
        }
        if (!backing_) {
            ++failed_allocations_;
            return nullptr;
        }
        const std::size_t rem = offset_ % alignment;
        const std::size_t pad = (rem == 0U) ? 0U : (alignment - rem);
        if (pad > capacity_bytes_ - offset_) {
            ++failed_allocations_;
            return nullptr;
        }
        const std::size_t aligned_offset = offset_ + pad;
        if (bytes > capacity_bytes_ - aligned_offset) {
            ++failed_allocations_;
            return nullptr;
        }
        void* ptr = backing_.get() + aligned_offset;
        offset_ = aligned_offset + bytes;
        high_water_bytes_ = std::max(high_water_bytes_, offset_);
        return ptr;
    }

    /// Allocates and value-initializes count elements of trivial T using standard
    /// non-allocating placement array-new.
    /// Per C++20 [expr.new] (CWG 2382 / P1969R0), operator new[](std::size_t, void*)
    /// has zero array-allocation overhead, and the returned pointer points directly to
    /// the first element (no redundant std::launder).
    /// Returns empty span on count == 0, overflow, or insufficient capacity.
    template <typename T>
    [[nodiscard]] std::span<T> allocate_array(const std::size_t count) noexcept {
        static_assert(std::is_trivially_default_constructible_v<T> &&
                          std::is_trivially_copyable_v<T> &&
                          std::is_trivially_destructible_v<T>,
                      "allocate_array<T> requires trivial default-constructible, copyable, destructible T");
        static_assert(alignof(T) <= kMaxAlignment,
                      "T alignment exceeds BoundedArena::kMaxAlignment");
        if (count == 0U) {
            return {};
        }
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
            ++failed_allocations_;
            return {};
        }
        void* raw = allocate_bytes(count * sizeof(T), alignof(T));
        if (raw == nullptr) {
            return {};
        }
        T* elements = ::new (raw) T[count]{};
        return std::span<T>(elements, count);
    }

    [[nodiscard]] const std::byte* data() const noexcept { return backing_.get(); }
    [[nodiscard]] std::size_t capacity_bytes() const noexcept { return capacity_bytes_; }
    [[nodiscard]] std::size_t used_bytes() const noexcept { return offset_; }
    [[nodiscard]] std::size_t high_water_bytes() const noexcept { return high_water_bytes_; }
    [[nodiscard]] std::size_t failed_allocations() const noexcept { return failed_allocations_; }

private:
    void reset_counters_to_empty() noexcept {
        capacity_bytes_ = 0U;
        offset_ = 0U;
        high_water_bytes_ = 0U;
        failed_allocations_ = 0U;
    }

    BackingPtr backing_;
    std::size_t capacity_bytes_{0U};
    std::size_t offset_{0U};
    std::size_t high_water_bytes_{0U};
    std::size_t failed_allocations_{0U};
};

static_assert(alignof(StringRef) <= BoundedArena::kMaxAlignment);

} // namespace kestrel
