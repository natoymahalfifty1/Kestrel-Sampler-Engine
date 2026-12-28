#include "kestrel/sample_bank.hpp"

#include "kestrel/wav_reader.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace kestrel {

namespace detail {
namespace {
void (*g_post_preflight_hook)(void*) = nullptr;
void* g_post_preflight_hook_ctx = nullptr;
void (*g_post_decode_hook)(void*) = nullptr;
void* g_post_decode_hook_ctx = nullptr;
#if defined(_WIN32)
using CompareStringOrdinalFn = int(WINAPI*)(LPCWCH, int, LPCWCH, int, BOOL);
CompareStringOrdinalFn g_compare_string_ordinal_fn = ::CompareStringOrdinal;
#endif
} // namespace

void set_sample_bank_post_preflight_hook_for_test(void (*hook)(void*), void* ctx) noexcept {
    g_post_preflight_hook = hook;
    g_post_preflight_hook_ctx = ctx;
}

void set_sample_bank_post_decode_hook_for_test(void (*hook)(void*), void* ctx) noexcept {
    g_post_decode_hook = hook;
    g_post_decode_hook_ctx = ctx;
}

#if defined(_WIN32)
void set_compare_string_ordinal_hook_for_test(int(WINAPI* fn)(LPCWCH, int, LPCWCH, int, BOOL)) noexcept {
    g_compare_string_ordinal_fn = (fn != nullptr) ? fn : ::CompareStringOrdinal;
}
#endif
} // namespace detail

namespace {

struct ZonePathRef final {
    kestrel::StringRef canonical_key;
    kestrel::StringRef original_path;
    std::size_t zone_index;
};

struct UniqueAssetPreflight final {
    std::uint32_t sample_rate;
    std::uint16_t channel_count;
    std::uint16_t bits_per_sample;
    std::uint16_t block_align;
    WavSampleFormat format;
    std::uint64_t frame_count;
    std::size_t data_offset;
    std::size_t data_size;
    std::uint64_t initial_file_size;
    std::size_t run_start;
    std::size_t run_end;
    std::size_t sample_count;
    std::size_t exact_bytes;

    [[nodiscard]] WavMetadata to_wav_metadata() const noexcept {
        return WavMetadata{
            sample_rate,
            channel_count,
            bits_per_sample,
            block_align,
            format,
            frame_count,
            data_offset,
            data_size
        };
    }
};

static_assert(std::is_trivially_default_constructible_v<ZonePathRef>);
static_assert(std::is_trivially_copyable_v<ZonePathRef>);
static_assert(std::is_trivially_destructible_v<ZonePathRef>);
static_assert(std::is_aggregate_v<ZonePathRef>);
static_assert(alignof(ZonePathRef) <= kestrel::BoundedArena::kMaxAlignment);

static_assert(std::is_trivially_default_constructible_v<UniqueAssetPreflight>);
static_assert(std::is_trivially_copyable_v<UniqueAssetPreflight>);
static_assert(std::is_trivially_destructible_v<UniqueAssetPreflight>);
static_assert(alignof(UniqueAssetPreflight) <= kestrel::BoundedArena::kMaxAlignment);

[[nodiscard]] SampleBankLoadResult make_error(
    const SampleBankErrorCode code,
    std::string message) {
    return SampleBankLoadResult{std::nullopt, SampleBankError{code, std::move(message)}};
}

[[nodiscard]] bool checked_add(
    const std::size_t a,
    const std::size_t b,
    std::size_t& out) noexcept {
    if (b > std::numeric_limits<std::size_t>::max() - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] bool checked_mul(
    const std::size_t a,
    const std::size_t b,
    std::size_t& out) noexcept {
    if (a != 0U && b > std::numeric_limits<std::size_t>::max() / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] bool checked_align_add(
    std::size_t& offset,
    const std::size_t alignment,
    const std::size_t count,
    const std::size_t elem_size) noexcept {
    if (alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
        return false;
    }
    const std::size_t rem = offset % alignment;
    const std::size_t pad = (rem == 0U) ? 0U : (alignment - rem);
    std::size_t bytes = 0U;
    if (!checked_mul(count, elem_size, bytes)) {
        return false;
    }
    std::size_t next = 0U;
    if (!checked_add(offset, pad, next) || !checked_add(next, bytes, next)) {
        return false;
    }
    offset = next;
    return true;
}

[[nodiscard]] bool validate_config(
    const SampleBankConfig& config,
    SampleBankError& error) {
    if (config.max_groups > kMaxSampleBankGroups ||
        config.max_zones > kMaxSampleBankZones ||
        config.max_assets > kMaxSampleBankAssets ||
        config.max_wav_file_bytes == 0U ||
        config.max_wav_file_bytes > kMaxAllowedWavFileBytes ||
        config.max_decoded_bytes == 0U ||
        config.max_decoded_bytes > kMaxAllowedDecodedBytes ||
        config.max_metadata_bytes == 0U ||
        config.max_metadata_bytes > kMaxSampleBankMetadataBytes) {
        error = SampleBankError{
            SampleBankErrorCode::InvalidConfig,
            "SampleBankConfig value is outside published hard limits"
        };
        return false;
    }
    return true;
}

[[nodiscard]] bool validate_manifest_limits(
    const InstrumentManifest& manifest,
    const SampleBankConfig& config,
    SampleBankError& error) {
    if (manifest.groups.size() > config.max_groups) {
        error = SampleBankError{
            SampleBankErrorCode::MetadataLimitExceeded,
            "manifest group count exceeds configured limit"
        };
        return false;
    }
    if (manifest.zones.size() > config.max_zones) {
        error = SampleBankError{
            SampleBankErrorCode::MetadataLimitExceeded,
            "manifest zone count exceeds configured limit"
        };
        return false;
    }
    if (manifest.instrument.id.size() > kMaxInstrumentIdBytes) {
        error = SampleBankError{
            SampleBankErrorCode::MetadataLimitExceeded,
            "instrument.id exceeds maximum byte length"
        };
        return false;
    }
    for (const GroupDefinition& group : manifest.groups) {
        if (group.id.size() > kMaxGroupIdBytes ||
            group.name.size() > kMaxGroupNameBytes ||
            group.output_bus.size() > kMaxOutputBusBytes) {
            error = SampleBankError{
                SampleBankErrorCode::MetadataLimitExceeded,
                "group string field exceeds maximum byte length"
            };
            return false;
        }
    }
    for (const ZoneDefinition& zone : manifest.zones) {
        if (zone.id.size() > kMaxZoneIdBytes ||
            zone.group_id.size() > kMaxGroupIdBytes ||
            zone.sample_path.size() > kMaxSamplePathBytes ||
            zone.sha256.size() > kMaxZoneSha256Bytes) {
            error = SampleBankError{
                SampleBankErrorCode::MetadataLimitExceeded,
                "zone string field exceeds maximum byte length"
            };
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool path_components_equal(
    const std::filesystem::path& lhs,
    const std::filesystem::path& rhs) noexcept {
#if defined(_WIN32)
    const std::wstring a = lhs.native();
    const std::wstring b = rhs.native();
    if (a.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        b.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    return CompareStringOrdinal(
               a.c_str(),
               static_cast<int>(a.size()),
               b.c_str(),
               static_cast<int>(b.size()),
               TRUE) == CSTR_EQUAL;
#else
    return lhs == rhs;
#endif
}

[[nodiscard]] bool is_strict_child_of_root(
    const std::filesystem::path& canonical_root,
    const std::filesystem::path& canonical_candidate) noexcept {
    auto root_it = canonical_root.begin();
    const auto root_end = canonical_root.end();
    auto cand_it = canonical_candidate.begin();
    const auto cand_end = canonical_candidate.end();

    for (; root_it != root_end; ++root_it, ++cand_it) {
        if (cand_it == cand_end) {
            return false;
        }
        if (!path_components_equal(*root_it, *cand_it)) {
            return false;
        }
    }
    return cand_it != cand_end;
}

[[nodiscard]] bool is_windows_reparse_point(const std::filesystem::path& path) noexcept {
#if defined(_WIN32)
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0U;
#else
    (void)path;
    return false;
#endif
}

[[nodiscard]] bool validate_asset_root(
    const std::filesystem::path& asset_root,
    std::filesystem::path& out_canonical_root,
    SampleBankError& error) {
    if (asset_root.empty()) {
        error = SampleBankError{
            SampleBankErrorCode::InvalidAssetRoot,
            "asset root path is empty"
        };
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(asset_root, ec) || ec) {
        error = SampleBankError{
            SampleBankErrorCode::InvalidAssetRoot,
            "asset root does not exist"
        };
        return false;
    }
    if (!std::filesystem::is_directory(asset_root, ec) || ec) {
        error = SampleBankError{
            SampleBankErrorCode::InvalidAssetRoot,
            "asset root is not a directory"
        };
        return false;
    }
    out_canonical_root = std::filesystem::weakly_canonical(asset_root, ec);
    if (ec || out_canonical_root.empty()) {
        error = SampleBankError{
            SampleBankErrorCode::InvalidAssetRoot,
            "failed to canonicalize asset root"
        };
        return false;
    }
    return true;
}

[[nodiscard]] bool is_valid_utf8(const std::string_view s) noexcept {
    std::size_t i = 0U;
    while (i < s.size()) {
        const std::uint8_t b0 = static_cast<std::uint8_t>(s[i]);
        if (b0 <= 0x7FU) {
            ++i;
        } else if (b0 >= 0xC2U && b0 <= 0xDFU) {
            if (i + 1U >= s.size()) {
                return false;
            }
            const std::uint8_t b1 = static_cast<std::uint8_t>(s[i + 1U]);
            if ((b1 & 0xC0U) != 0x80U) {
                return false;
            }
            i += 2U;
        } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
            if (i + 2U >= s.size()) {
                return false;
            }
            const std::uint8_t b1 = static_cast<std::uint8_t>(s[i + 1U]);
            const std::uint8_t b2 = static_cast<std::uint8_t>(s[i + 2U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) {
                return false;
            }
            if (b0 == 0xE0U && b1 < 0xA0U) {
                return false; // Overlong
            }
            if (b0 == 0xEDU && b1 >= 0xA0U) {
                return false; // UTF-16 surrogate
            }
            i += 3U;
        } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
            if (i + 3U >= s.size()) {
                return false;
            }
            const std::uint8_t b1 = static_cast<std::uint8_t>(s[i + 1U]);
            const std::uint8_t b2 = static_cast<std::uint8_t>(s[i + 2U]);
            const std::uint8_t b3 = static_cast<std::uint8_t>(s[i + 3U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) {
                return false;
            }
            if (b0 == 0xF0U && b1 < 0x90U) {
                return false; // Overlong
            }
            if (b0 == 0xF4U && b1 > 0x8FU) {
                return false; // > U+10FFFF
            }
            i += 4U;
        } else {
            return false;
        }
    }
    return true;
}

#if defined(_WIN32)
[[nodiscard]] bool utf8_to_utf16_bounded(
    const std::string_view utf8,
    const std::span<wchar_t> out_wide,
    int& out_len) noexcept {
    out_len = 0;
    if (utf8.empty() ||
        utf8.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        out_wide.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        utf8.data(),
        static_cast<int>(utf8.size()),
        out_wide.data(),
        static_cast<int>(out_wide.size()));
    if (needed <= 0) {
        return false;
    }
    out_len = needed;
    return true;
}
#endif

[[nodiscard]] bool normalize_physical_asset_key(
    const std::string_view raw_path,
    const std::span<char> out_buf,
    std::size_t& out_len) noexcept {
    out_len = 0U;
    if (!is_safe_relative_asset_path(raw_path) ||
        raw_path.size() > out_buf.size() ||
        !is_valid_utf8(raw_path)) {
        return false;
    }

    bool prev_sep = false;
    std::size_t write_idx = 0U;
    for (const char raw_ch : raw_path) {
        if (raw_ch == '/' || raw_ch == '\\') {
            if (!prev_sep) {
                out_buf[write_idx++] = '/';
                prev_sep = true;
            }
            continue;
        }
        prev_sep = false;
        out_buf[write_idx++] = raw_ch;
    }

    if (write_idx == 0U) {
        return false;
    }
    out_len = write_idx;
    return true;
}

enum class PhysicalKeyCompareResult : std::uint8_t {
    Less,
    Equal,
    Greater,
    Error,
};

[[nodiscard]] PhysicalKeyCompareResult compare_normalized_physical_keys(
    const std::string_view lhs_norm,
    const std::string_view rhs_norm) noexcept {
#if defined(_WIN32)
    std::array<wchar_t, kMaxSamplePathBytes> w_lhs{};
    std::array<wchar_t, kMaxSamplePathBytes> w_rhs{};
    int len_lhs = 0;
    int len_rhs = 0;
    if (!utf8_to_utf16_bounded(lhs_norm, w_lhs, len_lhs) ||
        !utf8_to_utf16_bounded(rhs_norm, w_rhs, len_rhs)) {
        return PhysicalKeyCompareResult::Error;
    }
    const int cmp = detail::g_compare_string_ordinal_fn(
        w_lhs.data(),
        len_lhs,
        w_rhs.data(),
        len_rhs,
        TRUE);
    switch (cmp) {
    case CSTR_LESS_THAN:
        return PhysicalKeyCompareResult::Less;
    case CSTR_EQUAL:
        return PhysicalKeyCompareResult::Equal;
    case CSTR_GREATER_THAN:
        return PhysicalKeyCompareResult::Greater;
    default:
        return PhysicalKeyCompareResult::Error;
    }
#else
    if (lhs_norm < rhs_norm) {
        return PhysicalKeyCompareResult::Less;
    }
    if (lhs_norm > rhs_norm) {
        return PhysicalKeyCompareResult::Greater;
    }
    return PhysicalKeyCompareResult::Equal;
#endif
}

[[nodiscard]] bool compare_zone_refs_less(
    const ZonePathRef& a,
    const ZonePathRef& b,
    bool& out_less) noexcept {
    const PhysicalKeyCompareResult cmp = compare_normalized_physical_keys(
        as_string_view(a.canonical_key),
        as_string_view(b.canonical_key));
    if (cmp == PhysicalKeyCompareResult::Error) {
        return false;
    }
    if (cmp == PhysicalKeyCompareResult::Less) {
        out_less = true;
        return true;
    }
    if (cmp == PhysicalKeyCompareResult::Greater) {
        out_less = false;
        return true;
    }
    out_less = (a.zone_index < b.zone_index);
    return true;
}

[[nodiscard]] bool sort_zone_refs_checked(const std::span<ZonePathRef> refs) noexcept {
    const std::size_t n = refs.size();
    if (n <= 1U) {
        if (n == 1U) {
            const std::string_view key0 = as_string_view(refs[0U].canonical_key);
            return compare_normalized_physical_keys(key0, key0) == PhysicalKeyCompareResult::Equal;
        }
        return true;
    }

    auto sift_down = [&](std::size_t start, const std::size_t end) noexcept -> bool {
        std::size_t root = start;
        while ((root * 2U) + 1U < end) {
            const std::size_t left = (root * 2U) + 1U;
            std::size_t swap_idx = root;

            bool root_less_left = false;
            if (!compare_zone_refs_less(refs[swap_idx], refs[left], root_less_left)) {
                return false;
            }
            if (root_less_left) {
                swap_idx = left;
            }
            if (left + 1U < end) {
                bool swap_less_right = false;
                if (!compare_zone_refs_less(refs[swap_idx], refs[left + 1U], swap_less_right)) {
                    return false;
                }
                if (swap_less_right) {
                    swap_idx = left + 1U;
                }
            }
            if (swap_idx == root) {
                return true;
            }
            std::swap(refs[root], refs[swap_idx]);
            root = swap_idx;
        }
        return true;
    };

    for (std::size_t start = (n - 2U) / 2U;; --start) {
        if (!sift_down(start, n)) {
            return false;
        }
        if (start == 0U) {
            break;
        }
    }
    for (std::size_t end = n - 1U; end > 0U; --end) {
        std::swap(refs[0U], refs[end]);
        if (!sift_down(0U, end)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool canonical_asset_paths_equal(
    const std::string_view lhs,
    const std::string_view rhs) noexcept {
    std::array<char, kMaxSamplePathBytes> lhs_buf{};
    std::array<char, kMaxSamplePathBytes> rhs_buf{};
    std::size_t lhs_len = 0U;
    std::size_t rhs_len = 0U;
    if (!normalize_physical_asset_key(lhs, lhs_buf, lhs_len) ||
        !normalize_physical_asset_key(rhs, rhs_buf, rhs_len)) {
        return false;
    }
    return compare_normalized_physical_keys(
               std::string_view{lhs_buf.data(), lhs_len},
               std::string_view{rhs_buf.data(), rhs_len}) == PhysicalKeyCompareResult::Equal;
}

[[nodiscard]] bool resolve_and_verify_asset_path(
    const std::filesystem::path& canonical_root,
    const std::string_view relative_path,
    std::filesystem::path& out_candidate,
    SampleBankError& error) {
    std::array<char, kMaxSamplePathBytes> slash_buf{};
    std::size_t slash_len = 0U;
    if (!normalize_physical_asset_key(relative_path, slash_buf, slash_len)) {
        error = SampleBankError{
            SampleBankErrorCode::UnsafeAssetPath,
            "sample path failed relative path safety or UTF-8 validation"
        };
        return false;
    }

#if defined(_WIN32)
    std::array<wchar_t, kMaxSamplePathBytes> wide_buf{};
    int wide_len = 0;
    if (!utf8_to_utf16_bounded(
            std::string_view{slash_buf.data(), slash_len},
            wide_buf,
            wide_len)) {
        error = SampleBankError{
            SampleBankErrorCode::UnsafeAssetPath,
            "sample path failed UTF-8 to UTF-16 conversion"
        };
        return false;
    }
    const std::filesystem::path rel_fs(
        std::wstring_view{wide_buf.data(), static_cast<std::size_t>(wide_len)});
#else
    const std::filesystem::path rel_fs(std::string_view{slash_buf.data(), slash_len});
#endif
    if (rel_fs.is_absolute() || rel_fs.has_root_name() || rel_fs.has_root_directory()) {
        error = SampleBankError{
            SampleBankErrorCode::UnsafeAssetPath,
            "sample path is not strictly relative"
        };
        return false;
    }

    std::filesystem::path current = canonical_root;
    std::error_code ec;
    for (const std::filesystem::path& part : rel_fs) {
        if (part.empty() || part == "." || part == "..") {
            error = SampleBankError{
                SampleBankErrorCode::UnsafeAssetPath,
                "sample path contains forbidden navigation component"
            };
            return false;
        }
        current /= part;

        if (is_windows_reparse_point(current)) {
            error = SampleBankError{
                SampleBankErrorCode::UnsafeAssetPath,
                "sample path traverses a Windows reparse point or junction"
            };
            return false;
        }
        const std::filesystem::file_status st = std::filesystem::symlink_status(current, ec);
        if (!ec && std::filesystem::is_symlink(st)) {
            error = SampleBankError{
                SampleBankErrorCode::UnsafeAssetPath,
                "sample path traverses a symbolic link"
            };
            return false;
        }
        ec.clear();
    }

    const std::filesystem::path canonical_candidate =
        std::filesystem::weakly_canonical(current, ec);
    if (ec || canonical_candidate.empty()) {
        error = SampleBankError{
            SampleBankErrorCode::UnsafeAssetPath,
            "failed to canonicalize candidate sample path"
        };
        return false;
    }
    if (!is_strict_child_of_root(canonical_root, canonical_candidate)) {
        error = SampleBankError{
            SampleBankErrorCode::UnsafeAssetPath,
            "candidate sample path escapes asset root"
        };
        return false;
    }

    out_candidate = canonical_candidate;
    return true;
}

[[nodiscard]] bool validate_zone_against_wav(
    const ZoneDefinition& zone,
    const WavMetadata& meta,
    SampleBankError& error) {
    if (zone.sample_rate.has_value() && *zone.sample_rate != meta.sample_rate) {
        error = SampleBankError{
            SampleBankErrorCode::MetadataMismatch,
            "zone sample_rate does not match WAV metadata"
        };
        return false;
    }
    if (zone.channel_count.has_value() && *zone.channel_count != meta.channel_count) {
        error = SampleBankError{
            SampleBankErrorCode::MetadataMismatch,
            "zone channel_count does not match WAV metadata"
        };
        return false;
    }
    if (zone.frame_count.has_value() && *zone.frame_count != meta.frame_count) {
        error = SampleBankError{
            SampleBankErrorCode::MetadataMismatch,
            "zone frame_count does not match WAV metadata"
        };
        return false;
    }

    const std::uint64_t decoded_frames = meta.frame_count;
    const std::uint64_t effective_end = zone.sample_end.value_or(decoded_frames);
    if (zone.sample_start >= decoded_frames ||
        effective_end > decoded_frames ||
        zone.sample_start >= effective_end) {
        error = SampleBankError{
            SampleBankErrorCode::InvalidSampleBounds,
            "zone sample_start/sample_end bounds are invalid for decoded WAV"
        };
        return false;
    }

    if (zone.loop.enabled) {
        if (zone.loop.start_frame < zone.sample_start ||
            zone.loop.end_frame > effective_end ||
            zone.loop.start_frame >= zone.loop.end_frame) {
            error = SampleBankError{
                SampleBankErrorCode::InvalidSampleBounds,
                "zone loop bounds are invalid for effective sample range"
            };
            return false;
        }
    }
    return true;
}

} // namespace

SampleBank::SampleBank(SampleBank&& other) noexcept
    : budget_guard_(std::move(other.budget_guard_)),
      metadata_arena_(std::move(other.metadata_arena_)),
      instrument_id_(other.instrument_id_),
      zone_id_slices_(other.zone_id_slices_),
      zone_sample_path_slices_(other.zone_sample_path_slices_),
      asset_path_slices_(other.asset_path_slices_),
      assets_(other.assets_),
      zone_bindings_(other.zone_bindings_),
      sample_arena_storage_(other.sample_arena_storage_),
      sample_arena_capacity_(other.sample_arena_capacity_),
      constructed_sample_arena_count_(other.constructed_sample_arena_count_),
      total_decoded_bytes_(other.total_decoded_bytes_) {
    other.budget_guard_.reset();
    other.clear_owning_view();
}

SampleBank& SampleBank::operator=(SampleBank&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    release_live_handles();
    metadata_arena_ = BoundedArena{};
    clear_owning_view();
    budget_guard_.reset();

    budget_guard_ = std::move(other.budget_guard_);
    metadata_arena_ = std::move(other.metadata_arena_);
    instrument_id_ = other.instrument_id_;
    zone_id_slices_ = other.zone_id_slices_;
    zone_sample_path_slices_ = other.zone_sample_path_slices_;
    asset_path_slices_ = other.asset_path_slices_;
    assets_ = other.assets_;
    zone_bindings_ = other.zone_bindings_;
    sample_arena_storage_ = other.sample_arena_storage_;
    sample_arena_capacity_ = other.sample_arena_capacity_;
    constructed_sample_arena_count_ = other.constructed_sample_arena_count_;
    total_decoded_bytes_ = other.total_decoded_bytes_;

    other.budget_guard_.reset();
    other.clear_owning_view();
    return *this;
}

SampleBank::~SampleBank() {
    release_live_handles();
    metadata_arena_ = BoundedArena{};
    clear_owning_view();
    budget_guard_.reset();
}

void* SampleBank::raw_handle_slot(const std::size_t index) noexcept {
    if (sample_arena_storage_ == nullptr || index >= sample_arena_capacity_) {
        return nullptr;
    }
    return sample_arena_storage_ + (index * sizeof(BoundedArena));
}

BoundedArena* SampleBank::live_handle_slot(const std::size_t index) noexcept {
    if (sample_arena_storage_ == nullptr || index >= constructed_sample_arena_count_) {
        return nullptr;
    }
    return std::launder(reinterpret_cast<BoundedArena*>(
        sample_arena_storage_ + (index * sizeof(BoundedArena))));
}

void SampleBank::release_live_handles() noexcept {
    while (constructed_sample_arena_count_ != 0U) {
        const std::size_t index = constructed_sample_arena_count_ - 1U;
        std::destroy_at(live_handle_slot(index));
        --constructed_sample_arena_count_;
    }
}

void SampleBank::clear_owning_view() noexcept {
    instrument_id_ = StringSlice{0U, 0U};
    zone_id_slices_ = {};
    zone_sample_path_slices_ = {};
    asset_path_slices_ = {};
    assets_ = {};
    zone_bindings_ = {};
    sample_arena_storage_ = nullptr;
    sample_arena_capacity_ = 0U;
    constructed_sample_arena_count_ = 0U;
    total_decoded_bytes_ = 0U;
}

std::string_view SampleBank::instrument_id() const noexcept {
    if (metadata_arena_.data() == nullptr || instrument_id_.length == 0U) {
        return {};
    }
    return std::string_view{
        reinterpret_cast<const char*>(metadata_arena_.data() + instrument_id_.offset),
        instrument_id_.length
    };
}

std::size_t SampleBank::asset_count() const noexcept {
    return assets_.size();
}

std::size_t SampleBank::zone_count() const noexcept {
    return zone_bindings_.size();
}

std::size_t SampleBank::total_decoded_bytes() const noexcept {
    return total_decoded_bytes_;
}

std::size_t SampleBank::total_metadata_bytes() const noexcept {
    return metadata_arena_.capacity_bytes();
}

std::size_t SampleBank::metadata_high_water_bytes() const noexcept {
    return metadata_arena_.high_water_bytes();
}

const BoundedSampleAsset* SampleBank::asset(const std::size_t asset_index) const noexcept {
    if (asset_index >= assets_.size()) {
        return nullptr;
    }
    return &assets_[asset_index];
}

const float* SampleBank::asset_channel_data(
    const std::size_t asset_index,
    const std::size_t channel) const noexcept {
    const BoundedSampleAsset* info = asset(asset_index);
    if (info == nullptr || info->planar_samples == nullptr ||
        channel >= static_cast<std::size_t>(info->channel_count)) {
        return nullptr;
    }
    return info->planar_samples + (channel * static_cast<std::size_t>(info->frame_count));
}

std::string_view SampleBank::asset_path(const std::size_t asset_index) const noexcept {
    if (metadata_arena_.data() == nullptr || asset_index >= asset_path_slices_.size()) {
        return {};
    }
    const StringSlice& slice = asset_path_slices_[asset_index];
    if (slice.length == 0U) {
        return {};
    }
    return std::string_view{
        reinterpret_cast<const char*>(metadata_arena_.data() + slice.offset),
        slice.length
    };
}

const ZoneAssetBinding* SampleBank::zone_binding(const std::size_t zone_index) const noexcept {
    if (zone_index >= zone_bindings_.size()) {
        return nullptr;
    }
    return &zone_bindings_[zone_index];
}

std::string_view SampleBank::zone_id(const std::size_t zone_index) const noexcept {
    if (metadata_arena_.data() == nullptr || zone_index >= zone_id_slices_.size()) {
        return {};
    }
    const StringSlice& slice = zone_id_slices_[zone_index];
    if (slice.length == 0U) {
        return {};
    }
    return std::string_view{
        reinterpret_cast<const char*>(metadata_arena_.data() + slice.offset),
        slice.length
    };
}

std::string_view SampleBank::zone_sample_path(const std::size_t zone_index) const noexcept {
    if (metadata_arena_.data() == nullptr || zone_index >= zone_sample_path_slices_.size()) {
        return {};
    }
    const StringSlice& slice = zone_sample_path_slices_[zone_index];
    if (slice.length == 0U) {
        return {};
    }
    return std::string_view{
        reinterpret_cast<const char*>(metadata_arena_.data() + slice.offset),
        slice.length
    };
}

bool SampleBank::matches_manifest(const InstrumentManifest& manifest) const noexcept {
    if (instrument_id() != manifest.instrument.id) {
        return false;
    }
    if (zone_count() != manifest.zones.size()) {
        return false;
    }
    for (std::size_t i = 0U; i < manifest.zones.size(); ++i) {
        const ZoneDefinition& zone = manifest.zones[i];
        if (zone_id(i) != zone.id) {
            return false;
        }
        const ZoneAssetBinding* binding = zone_binding(i);
        if (binding == nullptr) {
            return false;
        }
        const BoundedSampleAsset* info = asset(binding->asset_index);
        if (info == nullptr) {
            return false;
        }
        if (!canonical_asset_paths_equal(asset_path(binding->asset_index), zone.sample_path)) {
            return false;
        }
        const std::uint64_t expected_end = zone.sample_end.value_or(info->frame_count);
        if (binding->sample_start != zone.sample_start ||
            binding->effective_end != expected_end ||
            binding->loop_enabled != zone.loop.enabled ||
            binding->loop_start_frame != zone.loop.start_frame ||
            binding->loop_end_frame != zone.loop.end_frame) {
            return false;
        }
    }
    return true;
}

SampleBankLoadResult load_sample_bank(
    const InstrumentManifest& manifest,
    const std::filesystem::path& asset_root,
    GlobalAudioMemoryBudget& budget,
    const SampleBankConfig& config) {
    SampleBankError error;
    if (!validate_config(config, error)) {
        return SampleBankLoadResult{std::nullopt, std::move(error)};
    }
    if (!validate_manifest_limits(manifest, config, error)) {
        return SampleBankLoadResult{std::nullopt, std::move(error)};
    }

    std::filesystem::path canonical_root;
    if (!validate_asset_root(asset_root, canonical_root, error)) {
        return SampleBankLoadResult{std::nullopt, std::move(error)};
    }

    const std::size_t zone_count = manifest.zones.size();

    // Temporary reservations for deduplication, preflight records, and bounded
    // WAV decoder scratch. Declared BEFORE temporary arenas so every arena is
    // destroyed before temp_guard releases its reservations.
    BudgetReservationGuard temp_guard(budget);
    BoundedArena dedup_arena;
    BoundedArena scratch_arena;
    std::span<ZonePathRef> dedup_refs;
    std::span<UniqueAssetPreflight> preflight_records;
    std::span<std::uint8_t> scratch_bytes;
    std::size_t unique_asset_count = 0U;
    std::size_t unique_path_bytes = 0U;
    std::size_t zone_id_bytes = 0U;
    std::size_t zone_sample_path_bytes = 0U;
    std::size_t total_decoded_bytes = 0U;

    if (zone_count > 0U) {
        for (std::size_t i = 0U; i < zone_count; ++i) {
            if (!checked_add(zone_id_bytes, manifest.zones[i].id.size(), zone_id_bytes) ||
                !checked_add(zone_sample_path_bytes, manifest.zones[i].sample_path.size(), zone_sample_path_bytes)) {
                return make_error(
                    SampleBankErrorCode::MetadataLimitExceeded,
                    "zone string byte total overflows size_t");
            }
        }

        std::size_t temp_meta_bytes = 0U;
        if (!checked_align_add(temp_meta_bytes, alignof(ZonePathRef), zone_count, sizeof(ZonePathRef)) ||
            !checked_align_add(temp_meta_bytes, alignof(UniqueAssetPreflight), zone_count, sizeof(UniqueAssetPreflight)) ||
            !checked_align_add(temp_meta_bytes, alignof(char), zone_sample_path_bytes, sizeof(char))) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "temporary preflight arena size overflows size_t");
        }

        // Reserve ALL temporary pools before allocating any temporary arena.
        if (!temp_guard.try_reserve(AudioMemoryPool::MetadataAndSelector, temp_meta_bytes) ||
            !temp_guard.try_reserve(AudioMemoryPool::DecoderScratch, kSampleBankDecoderScratchBytes)) {
            return make_error(
                SampleBankErrorCode::MemoryBudgetExceeded,
                "temporary deduplication or decoder scratch exceeds global budget");
        }

        auto dedup_opt = BoundedArena::create(temp_meta_bytes);
        if (!dedup_opt.has_value()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate bounded deduplication arena");
        }
        dedup_arena = std::move(*dedup_opt);
        dedup_refs = dedup_arena.allocate_array<ZonePathRef>(zone_count);
        if (dedup_refs.empty()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate ZonePathRef array");
        }
        preflight_records = dedup_arena.allocate_array<UniqueAssetPreflight>(zone_count);
        if (preflight_records.empty()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate UniqueAssetPreflight array");
        }
        std::span<char> temp_key_buf;
        if (zone_sample_path_bytes > 0U) {
            temp_key_buf = dedup_arena.allocate_array<char>(zone_sample_path_bytes);
            if (temp_key_buf.size() != zone_sample_path_bytes) {
                return make_error(
                    SampleBankErrorCode::MetadataLimitExceeded,
                    "failed to allocate temporary canonical key storage");
            }
        }

        auto scratch_opt = BoundedArena::create(kSampleBankDecoderScratchBytes);
        if (!scratch_opt.has_value()) {
            return make_error(
                SampleBankErrorCode::MemoryBudgetExceeded,
                "failed to allocate bounded decoder scratch arena");
        }
        scratch_arena = std::move(*scratch_opt);
        scratch_bytes = scratch_arena.allocate_array<std::uint8_t>(kSampleBankDecoderScratchBytes);
        if (scratch_bytes.size() != kSampleBankDecoderScratchBytes) {
            return make_error(
                SampleBankErrorCode::MemoryBudgetExceeded,
                "failed to reserve decoder scratch byte span");
        }

        std::size_t key_cursor = 0U;
        for (std::size_t i = 0U; i < zone_count; ++i) {
            const std::string& path = manifest.zones[i].sample_path;
            std::size_t norm_len = 0U;
            if (!normalize_physical_asset_key(
                    path,
                    temp_key_buf.subspan(key_cursor, path.size()),
                    norm_len)) {
                return make_error(
                    SampleBankErrorCode::UnsafeAssetPath,
                    "sample path failed canonical PhysicalAssetKey normalization");
            }
            dedup_refs[i] = ZonePathRef{
                StringRef{temp_key_buf.data() + key_cursor, norm_len},
                StringRef{path.data(), path.size()},
                i
            };
            key_cursor += norm_len;
        }

        if (!sort_zone_refs_checked(dedup_refs)) {
            return make_error(
                SampleBankErrorCode::UnsafeAssetPath,
                "physical asset key ordinal comparison failed");
        }

        for (std::size_t i = 0U; i < zone_count; ++i) {
            bool is_new_asset = (i == 0U);
            if (!is_new_asset) {
                const PhysicalKeyCompareResult cmp = compare_normalized_physical_keys(
                    as_string_view(dedup_refs[i].canonical_key),
                    as_string_view(dedup_refs[i - 1U].canonical_key));
                if (cmp == PhysicalKeyCompareResult::Error) {
                    return make_error(
                        SampleBankErrorCode::UnsafeAssetPath,
                        "physical asset key ordinal comparison failed during grouping");
                }
                is_new_asset = (cmp != PhysicalKeyCompareResult::Equal);
            }
            if (is_new_asset) {
                ++unique_asset_count;
                if (!checked_add(unique_path_bytes, dedup_refs[i].original_path.size, unique_path_bytes)) {
                    return make_error(
                        SampleBankErrorCode::MetadataLimitExceeded,
                        "unique asset path byte total overflows size_t");
                }
            }
        }

        if (unique_asset_count > config.max_assets) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "unique asset count exceeds configured limit");
        }
    }

    // Compute exact aligned metadata_arena_ size using checked arithmetic.
    std::size_t total_char_bytes = 0U;
    if (!checked_add(manifest.instrument.id.size(), zone_id_bytes, total_char_bytes) ||
        !checked_add(total_char_bytes, zone_sample_path_bytes, total_char_bytes) ||
        !checked_add(total_char_bytes, unique_path_bytes, total_char_bytes)) {
        return make_error(
            SampleBankErrorCode::MetadataLimitExceeded,
            "metadata string byte count overflows size_t");
    }

    std::size_t required_metadata_bytes = total_char_bytes;
    if (!checked_align_add(required_metadata_bytes, alignof(SampleBank::StringSlice), zone_count, sizeof(SampleBank::StringSlice)) ||
        !checked_align_add(required_metadata_bytes, alignof(SampleBank::StringSlice), zone_count, sizeof(SampleBank::StringSlice)) ||
        !checked_align_add(required_metadata_bytes, alignof(SampleBank::StringSlice), unique_asset_count, sizeof(SampleBank::StringSlice)) ||
        !checked_align_add(required_metadata_bytes, alignof(ZoneAssetBinding), zone_count, sizeof(ZoneAssetBinding)) ||
        !checked_align_add(required_metadata_bytes, alignof(BoundedSampleAsset), unique_asset_count, sizeof(BoundedSampleAsset)) ||
        !checked_align_add(required_metadata_bytes, alignof(BoundedArena), unique_asset_count, sizeof(BoundedArena))) {
        return make_error(
            SampleBankErrorCode::MetadataLimitExceeded,
            "metadata arena size calculation overflows size_t");
    }

    if (required_metadata_bytes > config.max_metadata_bytes) {
        return make_error(
            SampleBankErrorCode::MetadataLimitExceeded,
            "required metadata arena bytes exceed configured max_metadata_bytes");
    }

    // Phase A: Preflight every unique WAV asset (metadata + zone bounds + exact decoded bytes)
    // BEFORE reserving or allocating any retained SampleBank storage.
    {
        std::size_t ref_cursor = 0U;
        std::size_t asset_index = 0U;
        while (ref_cursor < zone_count) {
            const std::string_view canonical_key = as_string_view(dedup_refs[ref_cursor].canonical_key);
            const std::string_view rel_path = as_string_view(dedup_refs[ref_cursor].original_path);
            std::size_t run_end = ref_cursor + 1U;
            while (run_end < zone_count) {
                const PhysicalKeyCompareResult cmp = compare_normalized_physical_keys(
                    as_string_view(dedup_refs[run_end].canonical_key),
                    canonical_key);
                if (cmp == PhysicalKeyCompareResult::Error) {
                    return make_error(
                        SampleBankErrorCode::UnsafeAssetPath,
                        "physical asset key ordinal comparison failed during preflight");
                }
                if (cmp != PhysicalKeyCompareResult::Equal) {
                    break;
                }
                ++run_end;
            }

            std::filesystem::path candidate;
            if (!resolve_and_verify_asset_path(canonical_root, rel_path, candidate, error)) {
                return SampleBankLoadResult{std::nullopt, std::move(error)};
            }

            std::ifstream file(candidate, std::ios::binary | std::ios::ate);
            if (!file) {
                return make_error(
                    SampleBankErrorCode::WavLoadFailed,
                    "failed to open WAV asset file");
            }
            const std::ifstream::pos_type end_pos = file.tellg();
            if (end_pos < 0) {
                return make_error(
                    SampleBankErrorCode::WavLoadFailed,
                    "failed to determine WAV asset file size");
            }
            const std::uint64_t file_size_u64 = static_cast<std::uint64_t>(end_pos);
            if (file_size_u64 > static_cast<std::uint64_t>(config.max_wav_file_bytes)) {
                return make_error(
                    SampleBankErrorCode::MemoryBudgetExceeded,
                    "WAV file exceeds configured max_wav_file_bytes");
            }
            if (file_size_u64 == 0ULL) {
                return make_error(
                    SampleBankErrorCode::WavLoadFailed,
                    "WAV asset file is empty");
            }

            const WavMetadataResult meta_res =
                parse_wav_metadata_stream(file, file_size_u64, scratch_bytes);
            if (!meta_res.ok()) {
                return make_error(
                    SampleBankErrorCode::WavLoadFailed,
                    meta_res.error.message);
            }

            std::error_code fs_ec;
            const std::uint64_t fs_size_after_meta = std::filesystem::file_size(candidate, fs_ec);
            if (fs_ec || fs_size_after_meta != file_size_u64) {
                return make_error(
                    SampleBankErrorCode::WavLoadFailed,
                    "WAV asset file size mutated during metadata parsing");
            }

            const WavMetadata& meta = *meta_res.metadata;
            if (meta.channel_count != 1U && meta.channel_count != 2U) {
                return make_error(
                    SampleBankErrorCode::UnsupportedChannelCount,
                    "SampleBank supports only mono (1) or stereo (2) WAV assets");
            }
            if (meta.frame_count == 0U) {
                return make_error(
                    SampleBankErrorCode::WavLoadFailed,
                    "WAV asset contains zero frames");
            }

            for (std::size_t r = ref_cursor; r < run_end; ++r) {
                const ZoneDefinition& zone = manifest.zones[dedup_refs[r].zone_index];
                if (!validate_zone_against_wav(zone, meta, error)) {
                    return SampleBankLoadResult{std::nullopt, std::move(error)};
                }
            }

            if (meta.frame_count > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
                return make_error(
                    SampleBankErrorCode::MemoryBudgetExceeded,
                    "decoded frame count exceeds size_t");
            }
            std::size_t sample_count = 0U;
            std::size_t exact_bytes = 0U;
            std::size_t projected_decoded = 0U;
            if (!checked_mul(static_cast<std::size_t>(meta.channel_count),
                             static_cast<std::size_t>(meta.frame_count),
                             sample_count) ||
                !checked_mul(sample_count, sizeof(float), exact_bytes) ||
                !checked_add(total_decoded_bytes, exact_bytes, projected_decoded)) {
                return make_error(
                    SampleBankErrorCode::MemoryBudgetExceeded,
                    "decoded sample byte calculation overflows size_t");
            }
            if (projected_decoded > config.max_decoded_bytes) {
                return make_error(
                    SampleBankErrorCode::MemoryBudgetExceeded,
                    "cumulative decoded sample bytes exceed configured max_decoded_bytes");
            }

            preflight_records[asset_index] = UniqueAssetPreflight{
                meta.sample_rate,
                meta.channel_count,
                meta.bits_per_sample,
                meta.block_align,
                meta.format,
                meta.frame_count,
                meta.data_offset,
                meta.data_size,
                file_size_u64,
                ref_cursor,
                run_end,
                sample_count,
                exact_bytes
            };
            total_decoded_bytes = projected_decoded;
            ref_cursor = run_end;
            ++asset_index;
        }
    }

    if (detail::g_post_preflight_hook != nullptr) {
        detail::g_post_preflight_hook(detail::g_post_preflight_hook_ctx);
    }

    // Phase B: Reserve ALL retained pools BEFORE any retained allocation.
    // Once both reservations succeed, no further try_reserve() calls occur on bank.budget_guard_.
    SampleBank bank;
    bank.budget_guard_.emplace(budget);

    if (required_metadata_bytes > 0U &&
        !bank.budget_guard_->try_reserve(
            AudioMemoryPool::MetadataAndSelector,
            required_metadata_bytes)) {
        return make_error(
            SampleBankErrorCode::MemoryBudgetExceeded,
            "retained metadata arena exceeds MetadataAndSelector global budget");
    }
    if (total_decoded_bytes > 0U &&
        !bank.budget_guard_->try_reserve(
            AudioMemoryPool::SampleRamAndPreload,
            total_decoded_bytes)) {
        return make_error(
            SampleBankErrorCode::MemoryBudgetExceeded,
            "aggregate decoded sample bytes exceed SampleRamAndPreload global budget");
    }

    if (required_metadata_bytes > 0U) {
        auto meta_opt = BoundedArena::create(required_metadata_bytes);
        if (!meta_opt.has_value()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate bounded metadata arena");
        }
        bank.metadata_arena_ = std::move(*meta_opt);
    }

    // Allocate string storage and copy strings into metadata_arena_.
    std::span<char> str_buf;
    if (total_char_bytes > 0U) {
        str_buf = bank.metadata_arena_.allocate_array<char>(total_char_bytes);
        if (str_buf.empty()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate metadata string storage");
        }
    }

    std::size_t str_cursor = 0U;
    auto copy_string_slice = [&](const std::string_view sv) -> SampleBank::StringSlice {
        const std::uint32_t offset = static_cast<std::uint32_t>(str_cursor);
        const std::uint32_t length = static_cast<std::uint32_t>(sv.size());
        if (!sv.empty()) {
            std::memcpy(str_buf.data() + str_cursor, sv.data(), sv.size());
            str_cursor += sv.size();
        }
        return SampleBank::StringSlice{offset, length};
    };

    bank.instrument_id_ = copy_string_slice(manifest.instrument.id);

    if (zone_count > 0U) {
        bank.zone_id_slices_ = bank.metadata_arena_.allocate_array<SampleBank::StringSlice>(zone_count);
        if (bank.zone_id_slices_.empty()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate zone ID slices");
        }
        bank.zone_sample_path_slices_ = bank.metadata_arena_.allocate_array<SampleBank::StringSlice>(zone_count);
        if (bank.zone_sample_path_slices_.empty()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate zone sample path slices");
        }
        bank.asset_path_slices_ = bank.metadata_arena_.allocate_array<SampleBank::StringSlice>(unique_asset_count);
        if (bank.asset_path_slices_.empty()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate asset path slices");
        }
        bank.zone_bindings_ = bank.metadata_arena_.allocate_array<ZoneAssetBinding>(zone_count);
        if (bank.zone_bindings_.empty()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate zone bindings");
        }
        bank.assets_ = bank.metadata_arena_.allocate_array<BoundedSampleAsset>(unique_asset_count);
        if (bank.assets_.empty()) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate sample asset records");
        }

        std::size_t handle_bytes = 0U;
        if (!checked_mul(unique_asset_count, sizeof(BoundedArena), handle_bytes)) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "sample arena handle storage overflows size_t");
        }
        void* handles_raw = bank.metadata_arena_.allocate_bytes(handle_bytes, alignof(BoundedArena));
        if (handles_raw == nullptr) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "failed to allocate raw sample arena handle slots");
        }
        bank.sample_arena_storage_ = static_cast<std::byte*>(handles_raw);
        bank.sample_arena_capacity_ = unique_asset_count;

        for (std::size_t i = 0U; i < zone_count; ++i) {
            bank.zone_id_slices_[i] = copy_string_slice(manifest.zones[i].id);
            bank.zone_sample_path_slices_[i] = copy_string_slice(manifest.zones[i].sample_path);
        }
    }

    // Allocate and decode each unique asset using pre-reserved SampleRamAndPreload budget.
    for (std::size_t asset_index = 0U; asset_index < unique_asset_count; ++asset_index) {
        const UniqueAssetPreflight& pf = preflight_records[asset_index];
        const std::string_view rel_path = as_string_view(dedup_refs[pf.run_start].original_path);
        bank.asset_path_slices_[asset_index] = copy_string_slice(rel_path);

        std::filesystem::path candidate;
        if (!resolve_and_verify_asset_path(canonical_root, rel_path, candidate, error)) {
            return SampleBankLoadResult{std::nullopt, std::move(error)};
        }

        auto created_opt = BoundedArena::create(pf.exact_bytes);
        if (!created_opt.has_value()) {
            return make_error(
                SampleBankErrorCode::MemoryBudgetExceeded,
                "failed to allocate per-asset decoded sample arena");
        }

        void* raw_slot = bank.raw_handle_slot(asset_index);
        if (raw_slot == nullptr) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "raw sample arena handle slot is out of bounds");
        }
        ::new (raw_slot) BoundedArena(std::move(*created_opt));
        ++bank.constructed_sample_arena_count_;

        BoundedArena* live_handle = bank.live_handle_slot(asset_index);
        if (live_handle == nullptr) {
            return make_error(
                SampleBankErrorCode::MetadataLimitExceeded,
                "live sample arena handle slot is invalid");
        }

        std::span<float> out_planar = live_handle->allocate_array<float>(pf.sample_count);
        if (out_planar.size() != pf.sample_count) {
            return make_error(
                SampleBankErrorCode::MemoryBudgetExceeded,
                "failed to allocate decoded float array in sample arena");
        }

        std::ifstream file(candidate, std::ios::binary | std::ios::ate);
        if (!file) {
            return make_error(
                SampleBankErrorCode::WavLoadFailed,
                "failed to reopen WAV asset file for decoding");
        }
        const std::ifstream::pos_type pre_decode_end = file.tellg();
        if (pre_decode_end < 0 ||
            static_cast<std::uint64_t>(pre_decode_end) != pf.initial_file_size) {
            return make_error(
                SampleBankErrorCode::WavLoadFailed,
                "WAV asset file mutated before streaming decode");
        }

        const WavMetadata pf_meta = pf.to_wav_metadata();
        const WavDecodeSpanResult decode_res =
            decode_wav_stream_into(file, pf_meta, scratch_bytes, out_planar);
        if (!decode_res.ok()) {
            return make_error(
                SampleBankErrorCode::WavLoadFailed,
                decode_res.error.message);
        }

        if (detail::g_post_decode_hook != nullptr) {
            detail::g_post_decode_hook(detail::g_post_decode_hook_ctx);
        }

        file.clear();
        file.seekg(0, std::ios::end);
        const std::ifstream::pos_type post_decode_end = file.tellg();
        std::error_code fs_ec;
        const std::uint64_t fs_size_after_decode = std::filesystem::file_size(candidate, fs_ec);
        if (!file || post_decode_end < 0 ||
            static_cast<std::uint64_t>(post_decode_end) != pf.initial_file_size ||
            fs_ec || fs_size_after_decode != pf.initial_file_size) {
            return make_error(
                SampleBankErrorCode::WavLoadFailed,
                "WAV asset file mutated during streaming decode");
        }
        file.close();

        bank.assets_[asset_index] = BoundedSampleAsset{
            pf_meta.sample_rate,
            pf_meta.channel_count,
            pf_meta.frame_count,
            pf.sample_count,
            out_planar.data()
        };

        for (std::size_t r = pf.run_start; r < pf.run_end; ++r) {
            const std::size_t z_idx = dedup_refs[r].zone_index;
            const ZoneDefinition& zone = manifest.zones[z_idx];
            bank.zone_bindings_[z_idx] = ZoneAssetBinding{
                asset_index,
                zone.sample_start,
                zone.sample_end.value_or(pf_meta.frame_count),
                zone.loop.enabled,
                zone.loop.start_frame,
                zone.loop.end_frame
            };
        }

        bank.total_decoded_bytes_ += pf.exact_bytes;
    }

    return SampleBankLoadResult{std::move(bank), SampleBankError{SampleBankErrorCode::None, ""}};
}

} // namespace kestrel
