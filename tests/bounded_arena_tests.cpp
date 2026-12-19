#include "kestrel/bounded_arena.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace {

using kestrel::BoundedArena;
using kestrel::StringRef;
using kestrel::as_string_view;

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct TestAggregate final {
    std::uint32_t id;
    std::int32_t delta;
    float gain;
    bool enabled;
    const char* ptr;
};

static_assert(std::is_trivially_default_constructible_v<StringRef>);
static_assert(std::is_trivially_copyable_v<StringRef>);
static_assert(std::is_trivially_destructible_v<StringRef>);
static_assert(std::is_aggregate_v<StringRef>);
static_assert(alignof(StringRef) <= BoundedArena::kMaxAlignment);

static_assert(std::is_trivially_default_constructible_v<TestAggregate>);
static_assert(std::is_trivially_copyable_v<TestAggregate>);
static_assert(std::is_trivially_destructible_v<TestAggregate>);
static_assert(std::is_aggregate_v<TestAggregate>);
static_assert(alignof(TestAggregate) <= BoundedArena::kMaxAlignment);

static_assert(std::is_trivially_default_constructible_v<std::uint32_t>);
static_assert(std::is_trivially_copyable_v<std::uint32_t>);
static_assert(std::is_trivially_destructible_v<std::uint32_t>);
static_assert(alignof(std::uint32_t) <= BoundedArena::kMaxAlignment);

void test_string_ref_helper() {
    const StringRef empty_null{nullptr, 12U};
    require(as_string_view(empty_null).empty(), "null StringRef must convert to empty view");

    const char* literal = "kestrel";
    const StringRef valid{literal, 7U};
    const std::string_view sv = as_string_view(valid);
    require(sv.data() == literal && sv.size() == 7U && sv == "kestrel",
            "valid StringRef conversion mismatch");
}

void test_creation_and_backing_alignment() {
    // Default-constructed arena
    {
        BoundedArena arena;
        require(arena.data() == nullptr, "default arena backing must be null");
        require(arena.capacity_bytes() == 0U && arena.used_bytes() == 0U &&
                    arena.high_water_bytes() == 0U && arena.failed_allocations() == 0U,
                "default arena counters must be zero");
    }

    // Zero-capacity create
    {
        auto arena = BoundedArena::create(0U);
        require(arena.has_value(), "create(0) must succeed");
        require(arena->data() == nullptr, "create(0) backing must be null");
        require(arena->capacity_bytes() == 0U && arena->used_bytes() == 0U &&
                    arena->high_water_bytes() == 0U && arena->failed_allocations() == 0U,
                "create(0) counters must be zero");
        require(arena->allocate_bytes(1U, 1U) == nullptr && arena->failed_allocations() == 1U,
                "nonzero alloc on zero-capacity arena must fail safely");
    }

    // Small and normal capacities: verify actual backing address alignment
    const std::size_t capacities[] = {
        1U, 2U, 4U, 8U, 9U, 15U, 16U, 17U, 31U, 32U, 64U, 1024U, 65536U};
    for (const std::size_t cap : capacities) {
        auto arena = BoundedArena::create(cap);
        require(arena.has_value(), "create(cap) must succeed");
        require(arena->data() != nullptr, "backing pointer must be non-null for cap > 0");
        const auto base_addr = reinterpret_cast<std::uintptr_t>(arena->data());
        require((base_addr % BoundedArena::kMaxAlignment) == 0U,
                "backing address itself must be aligned to kMaxAlignment");
        if (alignof(std::max_align_t) <= BoundedArena::kMaxAlignment) {
            require((base_addr % alignof(std::max_align_t)) == 0U,
                    "backing address must satisfy alignof(std::max_align_t)");
        }
        require(arena->capacity_bytes() == cap && arena->used_bytes() <= arena->capacity_bytes(),
                "capacity invariant failed");
    }
}

void test_allocate_bytes() {
    auto arena_opt = BoundedArena::create(128U);
    require(arena_opt.has_value(), "create(128) must succeed");
    BoundedArena& arena = *arena_opt;

    // Invalid alignments (including with zero bytes) must increment failed_allocations_
    require(arena.allocate_bytes(4U, 0U) == nullptr, "align 0 must fail");
    require(arena.allocate_bytes(0U, 0U) == nullptr, "bytes 0 with invalid align 0 must fail");
    require(arena.allocate_bytes(4U, 3U) == nullptr, "non-power-of-two align 3 must fail");
    require(arena.allocate_bytes(4U, 5U) == nullptr, "non-power-of-two align 5 must fail");
    require(arena.allocate_bytes(4U, BoundedArena::kMaxAlignment * 2U) == nullptr,
            "alignment above kMaxAlignment must fail");
    require(arena.used_bytes() == 0U && arena.high_water_bytes() == 0U &&
                arena.failed_allocations() == 5U,
            "invalid alignments must not alter offset or high-water");

    // Zero bytes with valid alignment returns nullptr without bumping counters
    require(arena.allocate_bytes(0U, 1U) == nullptr &&
                arena.allocate_bytes(0U, BoundedArena::kMaxAlignment) == nullptr,
            "zero-byte alloc with valid align must return nullptr");
    require(arena.used_bytes() == 0U && arena.high_water_bytes() == 0U &&
                arena.failed_allocations() == 5U,
            "zero-byte alloc with valid align must not alter counters");

    // Supported power-of-two alignments 1, 2, 4, 8, ..., kMaxAlignment
    for (std::size_t align = 1U; align <= BoundedArena::kMaxAlignment; align *= 2U) {
        void* p = arena.allocate_bytes(1U, align);
        require(p != nullptr, "supported alignment alloc must succeed");
        require((reinterpret_cast<std::uintptr_t>(p) % align) == 0U,
                "allocated pointer must satisfy requested alignment");
        require(arena.used_bytes() <= arena.capacity_bytes(), "used <= capacity invariant");
    }

    // Exact mixed-alignment padding and high-water tracking on a fresh arena
    auto pad_arena_opt = BoundedArena::create(64U);
    require(pad_arena_opt.has_value(), "create(64) must succeed");
    BoundedArena& pad_arena = *pad_arena_opt;

    require(pad_arena.allocate_bytes(1U, 1U) != nullptr && pad_arena.used_bytes() == 1U,
            "1B align-1 alloc");
    void* p4 = pad_arena.allocate_bytes(4U, 4U); // 3B pad + 4B = offset 8
    require(p4 != nullptr && (reinterpret_cast<std::uintptr_t>(p4) % 4U) == 0U &&
                pad_arena.used_bytes() == 8U && pad_arena.high_water_bytes() == 8U,
            "4B align-4 alloc with 3B padding");

    const std::size_t rem = pad_arena.capacity_bytes() - pad_arena.used_bytes();
    require(pad_arena.allocate_bytes(rem + 1U, 1U) == nullptr &&
                pad_arena.used_bytes() == 8U && pad_arena.high_water_bytes() == 8U &&
                pad_arena.failed_allocations() == 1U,
            "1-byte-over-capacity must fail without changing usage");
    require(pad_arena.allocate_bytes(rem, 1U) != nullptr &&
                pad_arena.used_bytes() == pad_arena.capacity_bytes() &&
                pad_arena.high_water_bytes() == pad_arena.capacity_bytes(),
            "exact remaining capacity must succeed");
}

void test_allocate_array() {
    const std::size_t cap = 4U * sizeof(TestAggregate) + alignof(TestAggregate);
    auto arena_opt = BoundedArena::create(cap);
    require(arena_opt.has_value(), "create for TestAggregate must succeed");
    BoundedArena& arena = *arena_opt;

    // count == 0 returns empty span without incrementing failures
    auto zero = arena.allocate_array<TestAggregate>(0U);
    require(zero.empty() && arena.failed_allocations() == 0U && arena.used_bytes() == 0U,
            "allocate_array(0) must return empty span without failure");

    // Multiplication overflow check
    const std::size_t huge_count =
        (std::numeric_limits<std::size_t>::max() / sizeof(TestAggregate)) + 1U;
    auto overflow = arena.allocate_array<TestAggregate>(huge_count);
    require(overflow.empty() && arena.failed_allocations() == 1U && arena.used_bytes() == 0U,
            "allocate_array overflow must fail cleanly");

    // Value-initialization check (semantic null pointer and zero scalars)
    auto items = arena.allocate_array<TestAggregate>(3U);
    require(items.size() == 3U && items.data() != nullptr, "allocate_array(3) must succeed");
    require((reinterpret_cast<std::uintptr_t>(items.data()) % alignof(TestAggregate)) == 0U,
            "returned array pointer must satisfy alignof(TestAggregate)");
    for (const TestAggregate& item : items) {
        require(item.id == 0U && item.delta == 0 && item.gain == 0.0F && !item.enabled &&
                    item.ptr == nullptr,
                "value-initialization must zero scalars and produce semantic null pointers");
    }

    // Insufficient capacity failure
    auto too_many = arena.allocate_array<TestAggregate>(4U);
    require(too_many.empty() && arena.failed_allocations() == 2U,
            "insufficient capacity must return empty span and increment failed_allocations_");

    // uint32_t array allocation
    auto exact_u32 = BoundedArena::create(4U * sizeof(std::uint32_t));
    require(exact_u32.has_value(), "create exact u32 arena");
    auto u32s = exact_u32->allocate_array<std::uint32_t>(4U);
    require(u32s.size() == 4U && exact_u32->used_bytes() == exact_u32->capacity_bytes(),
            "exact uint32_t array must fill arena");
    for (const std::uint32_t v : u32s) {
        require(v == 0U, "uint32_t elements must be value-initialized to zero");
    }
}

void test_move_semantics() {
    // 1. Empty move construction
    {
        BoundedArena empty;
        BoundedArena moved(std::move(empty));
        require(empty.data() == nullptr && empty.capacity_bytes() == 0U &&
                    empty.used_bytes() == 0U && empty.high_water_bytes() == 0U &&
                    empty.failed_allocations() == 0U,
                "moved-from empty arena must stay empty");
        require(moved.data() == nullptr && moved.capacity_bytes() == 0U,
                "moved empty arena must stay empty");
    }

    // 2-9. Populated move ctor, pointer stability, moved-from alloc, self-move,
    //      move assign into populated dst, move assign from moved-from src
    {
        auto src_opt = BoundedArena::create(128U);
        require(src_opt.has_value(), "create src");
        BoundedArena src = std::move(*src_opt);

        auto vals = src.allocate_array<std::uint32_t>(4U);
        require(vals.size() == 4U, "allocate vals");
        vals[0] = 0x12345678U;
        vals[3] = 0xDEADBEEFU;
        const std::byte* orig_base = src.data();
        const std::uint32_t* orig_ptr = vals.data();

        require(src.allocate_bytes(512U, 8U) == nullptr && src.failed_allocations() == 1U,
                "seed failure counter");

        BoundedArena dst(std::move(src));
        require(dst.data() == orig_base && dst.capacity_bytes() == 128U &&
                    dst.used_bytes() == 16U && dst.high_water_bytes() == 16U &&
                    dst.failed_allocations() == 1U,
                "destination must preserve backing and counters");
        require(orig_ptr[0] == 0x12345678U && orig_ptr[3] == 0xDEADBEEFU,
                "interior pointers must remain valid across move construction");

        require(src.data() == nullptr && src.capacity_bytes() == 0U &&
                    src.used_bytes() == 0U && src.high_water_bytes() == 0U &&
                    src.failed_allocations() == 0U,
                "moved-from source must reset to empty");
        require(src.allocate_bytes(8U, 8U) == nullptr && src.failed_allocations() == 1U,
                "nonzero alloc on moved-from arena must fail safely");

        // Self-move assignment
        BoundedArena& self = dst;
        dst = std::move(self);
        require(dst.data() == orig_base && dst.capacity_bytes() == 128U &&
                    orig_ptr[3] == 0xDEADBEEFU,
                "self-move must preserve state");

        // Move assignment into populated destination
        auto other_opt = BoundedArena::create(64U);
        require(other_opt.has_value(), "create other");
        BoundedArena other = std::move(*other_opt);
        require(other.allocate_bytes(16U, 8U) != nullptr, "other alloc");
        other = std::move(dst);
        require(other.data() == orig_base && other.capacity_bytes() == 128U &&
                    other.used_bytes() == 16U && orig_ptr[0] == 0x12345678U,
                "move assign into populated dst must replace backing cleanly");
        require(dst.data() == nullptr && dst.capacity_bytes() == 0U &&
                    dst.used_bytes() == 0U,
                "source after move assign must be empty");

        // Move assignment from moved-from source
        other = std::move(dst);
        require(other.data() == nullptr && other.capacity_bytes() == 0U &&
                    other.used_bytes() == 0U && other.high_water_bytes() == 0U,
                "move assign from empty clears destination");
    }

    // 10. Repeated create/move/destroy cycles
    for (std::size_t i = 1U; i <= 64U; ++i) {
        auto a = BoundedArena::create(i * 8U);
        require(a.has_value(), "cycle create");
        auto arr = a->allocate_array<std::uint32_t>(i);
        require(arr.size() == i, "cycle allocate_array");
        BoundedArena b(std::move(*a));
        require(b.used_bytes() == i * sizeof(std::uint32_t), "cycle moved usage");
    }
}

} // namespace

int main() {
    try {
        test_string_ref_helper();
        test_creation_and_backing_alignment();
        test_allocate_bytes();
        test_allocate_array();
        test_move_semantics();
        std::cout << "kestrel_bounded_arena_tests: ALL PASSED\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_bounded_arena_tests FAILED: " << ex.what() << '\n';
        return 1;
    }
}
