#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/sample_bank.hpp"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#include <malloc.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace kestrel::detail {
void set_sample_bank_post_preflight_hook_for_test(void (*hook)(void*), void* ctx) noexcept;
void set_sample_bank_post_decode_hook_for_test(void (*hook)(void*), void* ctx) noexcept;
#if defined(_WIN32)
void set_compare_string_ordinal_hook_for_test(int(WINAPI* fn)(LPCWCH, int, LPCWCH, int, BOOL)) noexcept;
#endif
} // namespace kestrel::detail

// Zero-allocation instrumentation for aligned operator new / operator delete
// used strictly by this test TU to verify exact 1:1 allocation/deallocation,
// reverse-order destruction, and genuine BoundedArena::create() failure injection.
// Intentionally omits sized-aligned global delete overload for Clang compatibility.
namespace {

struct TraceEvent final {
    void* ptr{nullptr};
    std::size_t size{0U};
    std::size_t alignment{0U};
    bool is_delete{false};
};

constexpr std::size_t kMaxTraceEvents = 512U;
bool g_trace_enabled = false;
bool g_inject_fail_enabled = false;
std::size_t g_inject_fail_at_alloc_index = 0U;
std::size_t g_current_nothrow_alloc_index = 0U;
bool g_injected_failure_triggered = false;

TraceEvent g_events[kMaxTraceEvents]{};
std::size_t g_event_count = 0U;
std::size_t g_aligned_alloc_count = 0U;
std::size_t g_aligned_free_count = 0U;

void reset_trace() noexcept {
    g_trace_enabled = false;
    g_inject_fail_enabled = false;
    g_inject_fail_at_alloc_index = 0U;
    g_current_nothrow_alloc_index = 0U;
    g_injected_failure_triggered = false;
    g_event_count = 0U;
    g_aligned_alloc_count = 0U;
    g_aligned_free_count = 0U;
}

void record_event(void* ptr, const std::size_t size, const std::size_t alignment, const bool is_delete) noexcept {
    if (!g_trace_enabled || ptr == nullptr) {
        return;
    }
    if (is_delete) {
        ++g_aligned_free_count;
    } else {
        ++g_aligned_alloc_count;
    }
    if (g_event_count < kMaxTraceEvents) {
        g_events[g_event_count++] = TraceEvent{ptr, size, alignment, is_delete};
    }
}

void* aligned_alloc_impl(const std::size_t size, const std::size_t alignment) noexcept {
    const std::size_t alloc_size = (size == 0U) ? 1U : size;
#if defined(_MSC_VER)
    return _aligned_malloc(alloc_size, alignment);
#else
    void* ptr = nullptr;
    if (posix_memalign(&ptr, alignment, alloc_size) != 0) {
        return nullptr;
    }
    return ptr;
#endif
}

void aligned_free_impl(void* ptr) noexcept {
    if (ptr == nullptr) {
        return;
    }
#if defined(_MSC_VER)
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

std::size_t find_free_index(const void* ptr, const std::size_t start_idx = 0U) noexcept {
    for (std::size_t i = start_idx; i < g_event_count; ++i) {
        if (g_events[i].is_delete && g_events[i].ptr == ptr) {
            return i;
        }
    }
    return kMaxTraceEvents;
}

} // namespace

void* operator new(const std::size_t size, const std::align_val_t al, const std::nothrow_t&) noexcept {
    if (g_inject_fail_enabled) {
        const std::size_t idx = g_current_nothrow_alloc_index++;
        if (idx == g_inject_fail_at_alloc_index) {
            g_inject_fail_enabled = false;
            g_injected_failure_triggered = true;
            return nullptr;
        }
    }
    const std::size_t alignment = static_cast<std::size_t>(al);
    void* ptr = aligned_alloc_impl(size, alignment);
    record_event(ptr, size, alignment, false);
    return ptr;
}

void* operator new(const std::size_t size, const std::align_val_t al) {
    const std::size_t alignment = static_cast<std::size_t>(al);
    void* ptr = aligned_alloc_impl(size, alignment);
    if (ptr == nullptr) {
        throw std::bad_alloc();
    }
    record_event(ptr, size, alignment, false);
    return ptr;
}

void operator delete(void* ptr, const std::align_val_t al) noexcept {
    record_event(ptr, 0U, static_cast<std::size_t>(al), true);
    aligned_free_impl(ptr);
}

void operator delete(void* ptr, const std::align_val_t al, const std::nothrow_t&) noexcept {
    record_event(ptr, 0U, static_cast<std::size_t>(al), true);
    aligned_free_impl(ptr);
}

namespace {

using namespace kestrel;

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void append_u16_le(std::vector<std::uint8_t>& out, const std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void append_u32_le(std::vector<std::uint8_t>& out, const std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

void append_tag(std::vector<std::uint8_t>& out, const char (&tag)[5]) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(tag[i]));
    }
}

std::vector<std::uint8_t> make_float32_wav(
    const std::uint32_t sample_rate,
    const std::uint16_t channels,
    const std::vector<float>& interleaved_samples) {
    std::vector<std::uint8_t> chunks;
    const std::uint16_t block_align = static_cast<std::uint16_t>(channels * 4U);
    append_tag(chunks, "fmt ");
    append_u32_le(chunks, 16U);
    append_u16_le(chunks, 3U); // IEEE float
    append_u16_le(chunks, channels);
    append_u32_le(chunks, sample_rate);
    append_u32_le(chunks, sample_rate * block_align);
    append_u16_le(chunks, block_align);
    append_u16_le(chunks, 32U);

    append_tag(chunks, "data");
    append_u32_le(chunks, static_cast<std::uint32_t>(interleaved_samples.size() * 4U));
    for (const float s : interleaved_samples) {
        append_u32_le(chunks, std::bit_cast<std::uint32_t>(s));
    }

    std::vector<std::uint8_t> wav;
    append_tag(wav, "RIFF");
    append_u32_le(wav, static_cast<std::uint32_t>(4U + chunks.size()));
    append_tag(wav, "WAVE");
    wav.insert(wav.end(), chunks.begin(), chunks.end());
    return wav;
}

void write_bytes(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    require(static_cast<bool>(f), "failed to create test fixture file");
    if (!bytes.empty()) {
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    require(static_cast<bool>(f), "failed to write test fixture bytes");
}

struct TempDirGuard final {
    std::filesystem::path path;
    explicit TempDirGuard(const std::string& name)
        : path(std::filesystem::temp_directory_path() / name) {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path);
    }
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

InstrumentManifest make_basic_manifest(const std::string& id = "test_inst") {
    InstrumentManifest m;
    m.instrument.id = id;
    GroupDefinition g;
    g.id = "g0";
    g.name = "Main";
    m.groups.push_back(g);
    return m;
}

ZoneDefinition make_zone(const std::string& id, const std::string& path) {
    ZoneDefinition z;
    z.id = id;
    z.group_id = "g0";
    z.sample_path = path;
    return z;
}

void test_successful_loading_and_planar_layout() {
    TempDirGuard tmp("kestrel_sb_basic");
    write_bytes(tmp.path / "mono.wav", make_float32_wav(48000U, 1U, {0.25F, -0.5F, 0.75F, 1.0F}));
    write_bytes(tmp.path / "stereo.wav", make_float32_wav(44100U, 2U, {0.1F, -0.1F, 0.2F, -0.2F, 0.3F, -0.3F}));

    InstrumentManifest m = make_basic_manifest("basic");
    m.zones.push_back(make_zone("z_mono", "mono.wav"));
    ZoneDefinition zs = make_zone("z_stereo", "stereo.wav");
    zs.sample_start = 1U;
    zs.sample_end = 3U;
    zs.loop = LoopDefinition{true, 1U, 3U};
    m.zones.push_back(zs);

    GlobalAudioMemoryBudget budget;
    {
        const auto res = load_sample_bank(m, tmp.path, budget);
        require(res.ok() && res.error.code == SampleBankErrorCode::None, "basic load must succeed");
        const SampleBank& bank = *res.bank;
        require(bank.instrument_id() == "basic", "instrument_id mismatch");
        require(bank.asset_count() == 2U && bank.zone_count() == 2U, "count mismatch");
        require(bank.total_decoded_bytes() == (4U + 6U) * sizeof(float), "decoded bytes mismatch");
        require(bank.total_metadata_bytes() > 0U &&
                    bank.metadata_high_water_bytes() <= bank.total_metadata_bytes(),
                "metadata byte accounting invalid");
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == bank.total_decoded_bytes(),
                "budget SampleRamAndPreload must equal total_decoded_bytes");
        require(budget.reserved_bytes(AudioMemoryPool::MetadataAndSelector) == bank.total_metadata_bytes(),
                "budget MetadataAndSelector must equal total_metadata_bytes");
        require(budget.reserved_bytes(AudioMemoryPool::DecoderScratch) == 0U,
                "DecoderScratch must be released after load");

        // Sorted order: "mono.wav" (0), "stereo.wav" (1)
        require(bank.asset_path(0U) == "mono.wav" && bank.asset_path(1U) == "stereo.wav",
                "deterministic asset path ordering mismatch");
        const float* mono_ch0 = bank.asset_channel_data(0U, 0U);
        require(mono_ch0 != nullptr && mono_ch0[0] == 0.25F && mono_ch0[3] == 1.0F, "mono samples mismatch");
        require(bank.asset_channel_data(0U, 1U) == nullptr, "mono ch1 must be nullptr");

        const float* st_l = bank.asset_channel_data(1U, 0U);
        const float* st_r = bank.asset_channel_data(1U, 1U);
        require(st_l != nullptr && st_r != nullptr, "stereo channel pointers must be non-null");
        require(std::abs(st_l[0] - 0.1F) < 1e-6F && std::abs(st_l[2] - 0.3F) < 1e-6F, "stereo L mismatch");
        require(std::abs(st_r[0] + 0.1F) < 1e-6F && std::abs(st_r[2] + 0.3F) < 1e-6F, "stereo R mismatch");

        // Invalid indices return nullptr
        require(bank.asset(2U) == nullptr && bank.asset_channel_data(2U, 0U) == nullptr &&
                    bank.zone_binding(2U) == nullptr,
                "out-of-range accessors must return nullptr");
    }
    require(budget.total_reserved_bytes() == 0U, "budget must be zero after SampleBank destruction");
}

void test_deduplication_and_independent_bounds() {
    TempDirGuard tmp("kestrel_sb_dedup");
    write_bytes(tmp.path / "shared.wav", make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
    write_bytes(tmp.path / "other.wav", make_float32_wav(48000U, 1U, {0.5F, 0.6F}));

    InstrumentManifest m = make_basic_manifest("dedup");
    ZoneDefinition z0 = make_zone("z0", "shared.wav");
    z0.sample_start = 0U;
    z0.sample_end = 2U;
    ZoneDefinition z1 = make_zone("z1", "other.wav");
    ZoneDefinition z2 = make_zone("z2", "shared.wav");
    z2.sample_start = 1U;
    z2.sample_end = 4U;
    z2.loop = LoopDefinition{true, 2U, 4U};
    m.zones.push_back(z0);
    m.zones.push_back(z1);
    m.zones.push_back(z2);

    GlobalAudioMemoryBudget budget;
    const auto res = load_sample_bank(m, tmp.path, budget);
    require(res.ok(), "dedup load must succeed");
    const SampleBank& bank = *res.bank;
    require(bank.asset_count() == 2U && bank.zone_count() == 3U, "shared path must deduplicate");
    require(bank.zone_binding(0U)->asset_index == bank.zone_binding(2U)->asset_index,
            "duplicate paths must map to same asset_index");
    require(bank.zone_binding(0U)->sample_start == 0U && bank.zone_binding(0U)->effective_end == 2U,
            "z0 bounds mismatch");
    require(bank.zone_binding(2U)->sample_start == 1U && bank.zone_binding(2U)->effective_end == 4U &&
                bank.zone_binding(2U)->loop_enabled && bank.zone_binding(2U)->loop_start_frame == 2U,
            "z2 independent bounds/loop mismatch");
}

void test_limits_and_config() {
    TempDirGuard tmp("kestrel_sb_limits");
    write_bytes(tmp.path / "a.wav", make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
    InstrumentManifest m = make_basic_manifest("limits");
    m.zones.push_back(make_zone("z0", "a.wav"));

    GlobalAudioMemoryBudget budget;

    // Invalid configs
    SampleBankConfig bad;
    bad.max_groups = kMaxSampleBankGroups + 1U;
    require(load_sample_bank(m, tmp.path, budget, bad).error.code == SampleBankErrorCode::InvalidConfig, "max_groups");
    bad = {};
    bad.max_zones = kMaxSampleBankZones + 1U;
    require(load_sample_bank(m, tmp.path, budget, bad).error.code == SampleBankErrorCode::InvalidConfig, "max_zones");
    bad = {};
    bad.max_assets = kMaxSampleBankAssets + 1U;
    require(load_sample_bank(m, tmp.path, budget, bad).error.code == SampleBankErrorCode::InvalidConfig, "max_assets");
    bad = {};
    bad.max_wav_file_bytes = 0U;
    require(load_sample_bank(m, tmp.path, budget, bad).error.code == SampleBankErrorCode::InvalidConfig, "wav 0");
    bad = {};
    bad.max_decoded_bytes = kMaxAllowedDecodedBytes + 1U;
    require(load_sample_bank(m, tmp.path, budget, bad).error.code == SampleBankErrorCode::InvalidConfig, "decoded > max");
    bad = {};
    bad.max_metadata_bytes = 0U;
    require(load_sample_bank(m, tmp.path, budget, bad).error.code == SampleBankErrorCode::InvalidConfig, "meta 0");

    // Exact metadata budget succeeds; 1-byte-under fails
    const auto full = load_sample_bank(m, tmp.path, budget);
    require(full.ok(), "baseline load");
    const std::size_t exact_meta = full.bank->total_metadata_bytes();
    SampleBankConfig meta_ok;
    meta_ok.max_metadata_bytes = exact_meta;
    require(load_sample_bank(m, tmp.path, budget, meta_ok).ok(), "exact metadata budget must succeed");
    SampleBankConfig meta_short;
    meta_short.max_metadata_bytes = exact_meta - 1U;
    require(load_sample_bank(m, tmp.path, budget, meta_short).error.code == SampleBankErrorCode::MetadataLimitExceeded,
            "1-byte-under metadata budget must fail");

    // Exact decoded budget succeeds; 1-byte-under fails
    SampleBankConfig dec_ok;
    dec_ok.max_decoded_bytes = 16U;
    require(load_sample_bank(m, tmp.path, budget, dec_ok).ok(), "exact decoded budget must succeed");
    SampleBankConfig dec_short;
    dec_short.max_decoded_bytes = 15U;
    require(load_sample_bank(m, tmp.path, budget, dec_short).error.code == SampleBankErrorCode::MemoryBudgetExceeded,
            "1-byte-under decoded budget must fail");

    // String length ceiling check
    InstrumentManifest long_id = m;
    long_id.instrument.id.assign(kMaxInstrumentIdBytes + 1U, 'x');
    require(load_sample_bank(long_id, tmp.path, budget).error.code == SampleBankErrorCode::MetadataLimitExceeded,
            "oversized instrument.id must fail");
    InstrumentManifest long_sha = m;
    long_sha.zones[0].sha256.assign(kMaxZoneSha256Bytes + 1U, 'a');
    require(load_sample_bank(long_sha, tmp.path, budget).error.code == SampleBankErrorCode::MetadataLimitExceeded,
            "oversized zone.sha256 must fail");
}

void test_filesystem_safety() {
    TempDirGuard tmp("kestrel_sb_fs");
    TempDirGuard sibling("kestrel_sb_fs-evil");
    write_bytes(tmp.path / "ok.wav", make_float32_wav(48000U, 1U, {0.1F}));
    write_bytes(sibling.path / "secret.wav", make_float32_wav(48000U, 1U, {0.2F}));

    InstrumentManifest m = make_basic_manifest("fs");
    m.zones.push_back(make_zone("z0", "ok.wav"));

    GlobalAudioMemoryBudget budget;

    // Invalid roots
    require(load_sample_bank(m, tmp.path / "missing_dir", budget).error.code == SampleBankErrorCode::InvalidAssetRoot,
            "missing root must fail");
    require(load_sample_bank(m, tmp.path / "ok.wav", budget).error.code == SampleBankErrorCode::InvalidAssetRoot,
            "file root must fail");

    // Unsafe paths
    const char* bad_paths[] = {
        "",
        "/abs.wav",
        "C:\\abs.wav",
        "\\\\server\\share\\x.wav",
        "../kestrel_sb_fs-evil/secret.wav",
        "sub/../ok.wav",
        "./ok.wav",
        "ok.wav/",
        "bad\x01name.wav",
    };
    for (const char* p : bad_paths) {
        InstrumentManifest bad = make_basic_manifest("fs_bad");
        bad.zones.push_back(make_zone("z0", p));
        const auto res = load_sample_bank(bad, tmp.path, budget);
        require(!res.ok() && res.error.code == SampleBankErrorCode::UnsafeAssetPath,
                "unsafe path must be rejected with UnsafeAssetPath");
    }

    // Attempt symlink test (skip explicitly if OS privilege prevents symlink creation)
    std::error_code ec;
    const auto link_path = tmp.path / "link.wav";
    std::filesystem::create_symlink(sibling.path / "secret.wav", link_path, ec);
    if (!ec) {
        InstrumentManifest sym = make_basic_manifest("fs_sym");
        sym.zones.push_back(make_zone("z0", "link.wav"));
        const auto res = load_sample_bank(sym, tmp.path, budget);
        require(!res.ok() && res.error.code == SampleBankErrorCode::UnsafeAssetPath,
                "symlink escape must be rejected with UnsafeAssetPath");
    } else {
        std::cout << "  [SKIP] symlink test skipped (insufficient privilege: " << ec.message() << ")\n";
    }
}

void test_wav_failures_and_bounds_and_identity() {
    TempDirGuard tmp("kestrel_sb_wav");
    write_bytes(tmp.path / "valid.wav", make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
    write_bytes(tmp.path / "quad.wav", make_float32_wav(48000U, 4U, {0.1F, 0.2F, 0.3F, 0.4F}));
    write_bytes(tmp.path / "zero.wav", make_float32_wav(48000U, 1U, {}));
    write_bytes(tmp.path / "nan.wav", make_float32_wav(48000U, 1U, {std::bit_cast<float>(0x7FC00000U)}));
    write_bytes(tmp.path / "bad.wav", {0x01, 0x02, 0x03});

    GlobalAudioMemoryBudget budget;

    // Missing / corrupt / zero / >2ch / non-finite
    auto check_err = [&](const std::string& p, const SampleBankErrorCode expected, const char* msg) {
        InstrumentManifest m = make_basic_manifest("wav_err");
        m.zones.push_back(make_zone("z0", p));
        const auto res = load_sample_bank(m, tmp.path, budget);
        require(!res.ok() && res.error.code == expected, msg);
        require(budget.total_reserved_bytes() == 0U, "failed load must leave zero budget reserved");
    };
    check_err("missing.wav", SampleBankErrorCode::WavLoadFailed, "missing WAV");
    check_err("bad.wav", SampleBankErrorCode::WavLoadFailed, "corrupt WAV");
    check_err("zero.wav", SampleBankErrorCode::WavLoadFailed, "zero-frame WAV");
    check_err("quad.wav", SampleBankErrorCode::UnsupportedChannelCount, "4ch WAV");
    check_err("nan.wav", SampleBankErrorCode::WavLoadFailed, "NaN WAV");

    // Optional metadata mismatch
    {
        InstrumentManifest m = make_basic_manifest("mm");
        ZoneDefinition z = make_zone("z0", "valid.wav");
        z.sample_rate = 44100U;
        m.zones.push_back(z);
        require(load_sample_bank(m, tmp.path, budget).error.code == SampleBankErrorCode::MetadataMismatch, "sr mismatch");
    }
    // Invalid sample & loop bounds
    {
        InstrumentManifest m = make_basic_manifest("b");
        ZoneDefinition z = make_zone("z0", "valid.wav");
        z.sample_start = 4U;
        m.zones.push_back(z);
        require(load_sample_bank(m, tmp.path, budget).error.code == SampleBankErrorCode::InvalidSampleBounds, "start == frames");
    }
    {
        InstrumentManifest m = make_basic_manifest("b");
        ZoneDefinition z = make_zone("z0", "valid.wav");
        z.sample_start = 1U;
        z.sample_end = 3U;
        z.loop = LoopDefinition{true, 0U, 2U};
        m.zones.push_back(z);
        require(load_sample_bank(m, tmp.path, budget).error.code == SampleBankErrorCode::InvalidSampleBounds, "loop < start");
    }

    // matches_manifest()
    InstrumentManifest base = make_basic_manifest("id_check");
    base.zones.push_back(make_zone("z0", "valid.wav"));
    const auto loaded = load_sample_bank(base, tmp.path, budget);
    require(loaded.ok(), "identity load");
    require(loaded.bank->matches_manifest(base), "same manifest must match");

    InstrumentManifest wrong = base;
    wrong.instrument.id = "other";
    require(!loaded.bank->matches_manifest(wrong), "wrong instrument_id");
    wrong = base;
    wrong.zones[0].id = "z9";
    require(!loaded.bank->matches_manifest(wrong), "wrong zone_id");
    wrong = base;
    wrong.zones[0].sample_path = "other.wav";
    require(!loaded.bank->matches_manifest(wrong), "wrong path");
    wrong = base;
    wrong.zones[0].sample_start = 1U;
    require(!loaded.bank->matches_manifest(wrong), "wrong sample_start");
    wrong = base;
    wrong.zones[0].loop.enabled = true;
    require(!loaded.bank->matches_manifest(wrong), "wrong loop");
}

void test_moves_and_failure_injection() {
    TempDirGuard tmp("kestrel_sb_life");
    write_bytes(tmp.path / "a.wav", make_float32_wav(48000U, 1U, {1.0F, 2.0F}));
    write_bytes(tmp.path / "b.wav", make_float32_wav(48000U, 1U, {3.0F, 4.0F}));

    InstrumentManifest m = make_basic_manifest("life");
    m.zones.push_back(make_zone("z0", "a.wav"));
    m.zones.push_back(make_zone("z1", "b.wav"));

    GlobalAudioMemoryBudget budget;

    // Genuine aligned nothrow failure injection at successive allocation indices
    for (std::size_t fail_idx = 0U; fail_idx < 5U; ++fail_idx) {
        reset_trace();
        g_trace_enabled = true;
        g_inject_fail_enabled = true;
        g_inject_fail_at_alloc_index = fail_idx;
        {
            const auto res = load_sample_bank(m, tmp.path, budget);
            require(!res.ok(), "injected allocation failure must fail load_sample_bank");
            require(g_injected_failure_triggered, "injected failure must actually trigger");
        }
        g_trace_enabled = false;
        require(g_aligned_alloc_count == g_aligned_free_count,
                "exact 1:1 aligned allocation/deallocation required after injected failure");
        require(budget.total_reserved_bytes() == 0U,
                "injected allocation failure must roll back all budget reservations");
    }

    // Move construction, self-move, move assign into populated, move assign from empty, pointer stability
    reset_trace();
    g_trace_enabled = true;
    {
        auto b1_res = load_sample_bank(m, tmp.path, budget);
        require(b1_res.ok(), "load b1");
        SampleBank b1 = std::move(*b1_res.bank);
        const float* a_ptr = b1.asset_channel_data(0U, 0U);
        const float* b_ptr = b1.asset_channel_data(1U, 0U);
        const std::uint64_t b1_reserved = budget.total_reserved_bytes();

        SampleBank b2(std::move(b1));
        require(b1.asset_count() == 0U && b1.zone_count() == 0U && b1.total_decoded_bytes() == 0U,
                "moved-from b1 must be empty");
        require(budget.total_reserved_bytes() == b1_reserved,
                "move construction must preserve budget reservation");
        require(b2.asset_channel_data(0U, 0U) == a_ptr && b2.asset_channel_data(1U, 0U) == b_ptr &&
                    a_ptr[0] == 1.0F && b_ptr[1] == 4.0F,
                "decoded sample pointers must stay stable after move construction");

        // Self-move
        SampleBank& self = b2;
        b2 = std::move(self);
        require(b2.asset_channel_data(0U, 0U) == a_ptr, "self-move must preserve state");
        require(budget.total_reserved_bytes() == b1_reserved, "self-move must preserve budget");

        // Move assign into populated destination — verify exact reverse handle free order + metadata last
        const std::size_t event_before_b3 = g_event_count;
        auto b3_res = load_sample_bank(m, tmp.path, budget);
        require(b3_res.ok(), "load b3");
        const std::size_t event_after_b3 = g_event_count;
        SampleBank b3 = std::move(*b3_res.bank);

        // Identify the 3 retained allocations owned by b3 (allocated in [event_before_b3, event_after_b3)
        // and not yet freed before move assignment).
        void* b3_live_ptrs[3]{};
        std::size_t b3_live_count = 0U;
        for (std::size_t e = event_before_b3; e < event_after_b3; ++e) {
            if (g_events[e].is_delete) {
                continue;
            }
            if (find_free_index(g_events[e].ptr, e + 1U) >= event_after_b3) {
                require(b3_live_count < 3U, "expected at most 3 live allocations for b3");
                b3_live_ptrs[b3_live_count++] = g_events[e].ptr;
            }
        }
        require(b3_live_count == 3U, "expected exactly 3 live allocations for b3");
        void* const b3_meta_ptr = b3_live_ptrs[0];
        void* const b3_handle0_ptr = b3_live_ptrs[1];
        void* const b3_handle1_ptr = b3_live_ptrs[2];

        // Cross-check sample arena base pointers against decoded channel pointers
        require(b3_handle0_ptr == static_cast<const void*>(b3.asset_channel_data(0U, 0U)),
                "b3 handle 0 backing must match decoded asset 0 planar_samples");
        require(b3_handle1_ptr == static_cast<const void*>(b3.asset_channel_data(1U, 0U)),
                "b3 handle 1 backing must match decoded asset 1 planar_samples");

        const std::size_t frees_before = g_aligned_free_count;
        const std::size_t event_before_assign = g_event_count;
        b3 = std::move(b2);
        const std::size_t event_after_assign = g_event_count;
        require(g_aligned_free_count == frees_before + 3U,
                "move assign must release destination's 2 sample handles + 1 metadata arena");

        const std::size_t b3_h1_free = find_free_index(b3_handle1_ptr, event_before_assign);
        const std::size_t b3_h0_free = find_free_index(b3_handle0_ptr, event_before_assign);
        const std::size_t b3_meta_free = find_free_index(b3_meta_ptr, event_before_assign);
        require(b3_h1_free < event_after_assign &&
                    b3_h0_free < event_after_assign &&
                    b3_meta_free < event_after_assign,
                "all 3 b3 backing pointers must be freed inside move-assignment window");
        require(b3_h1_free < b3_h0_free,
                "sample arena handle 1 must be destroyed before sample arena handle 0");
        require(b3_h0_free < b3_meta_free,
                "sample arena handle 0 must be destroyed before metadata arena backing");

        std::cout << "  [R1-2] b3 live ptrs: meta=" << b3_meta_ptr
                  << " handle0=" << b3_handle0_ptr
                  << " handle1=" << b3_handle1_ptr << '\n';
        std::cout << "  [R1-2] observed delete order (event idx): handle1=" << b3_h1_free
                  << " -> handle0=" << b3_h0_free
                  << " -> meta=" << b3_meta_free << '\n';

        require(b3.asset_channel_data(0U, 0U) == a_ptr, "pointer stability on move assign");

        // Move assign from moved-from source
        const std::size_t frees_before_empty = g_aligned_free_count;
        b3 = std::move(b2);
        require(g_aligned_free_count == frees_before_empty + 3U && b3.asset_count() == 0U,
                "move assign from empty clears destination");
        require(budget.total_reserved_bytes() == 0U, "move assign from empty must release all budget");
    }
    g_trace_enabled = false;
    require(g_aligned_alloc_count == g_aligned_free_count, "all allocations freed after move tests");
    require(budget.total_reserved_bytes() == 0U, "budget must be zero after move tests");
}

void test_budget_accounting_and_pool_limits() {
    static_assert(kMaxAllowedDecodedBytes == kSingleInstrumentPreloadMaxBytes);
    static_assert(kSingleInstrumentPreloadMaxBytes == 256ULL * 1024ULL * 1024ULL);

    TempDirGuard tmp("kestrel_sb_budget");
    write_bytes(tmp.path / "a.wav", make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
    write_bytes(tmp.path / "b.wav", make_float32_wav(48000U, 1U, {0.5F, 0.6F, 0.7F, 0.8F}));

    InstrumentManifest m1 = make_basic_manifest("inst1");
    m1.zones.push_back(make_zone("z0", "a.wav"));
    InstrumentManifest m2 = make_basic_manifest("inst2");
    m2.zones.push_back(make_zone("z0", "b.wav"));

    GlobalAudioMemoryBudget budget;
    {
        auto r1 = load_sample_bank(m1, tmp.path, budget);
        require(r1.ok(), "inst1 load");
        const std::size_t dec1 = r1.bank->total_decoded_bytes();
        const std::size_t meta1 = r1.bank->total_metadata_bytes();
        require(dec1 == 16U, "inst1 decoded bytes");
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == dec1, "dec1 reserved");
        require(budget.reserved_bytes(AudioMemoryPool::MetadataAndSelector) == meta1, "meta1 reserved");
        require(budget.reserved_bytes(AudioMemoryPool::DecoderScratch) == 0U, "scratch 0 after inst1");

        {
            auto r2 = load_sample_bank(m2, tmp.path, budget);
            require(r2.ok(), "inst2 load");
            const std::size_t dec2 = r2.bank->total_decoded_bytes();
            const std::size_t meta2 = r2.bank->total_metadata_bytes();
            require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == dec1 + dec2,
                    "two simultaneous banks decoded sum");
            require(budget.reserved_bytes(AudioMemoryPool::MetadataAndSelector) == meta1 + meta2,
                    "two simultaneous banks metadata sum");
        }
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == dec1,
                "destroying inst2 must release inst2 decoded bytes");
        require(budget.reserved_bytes(AudioMemoryPool::MetadataAndSelector) == meta1,
                "destroying inst2 must release inst2 metadata bytes");
    }
    require(budget.total_reserved_bytes() == 0U, "destroying both banks must release all budget");

    // 384 MiB shared SampleRamAndPreload pool cap
    {
        BudgetReservationGuard preload_filler(budget);
        require(preload_filler.try_reserve(AudioMemoryPool::SampleRamAndPreload,
                                           kSampleRamAndPreloadCapBytes - 16U),
                "pre-reserve SampleRamAndPreload");
        auto ok_res = load_sample_bank(m1, tmp.path, budget);
        require(ok_res.ok(), "16B bank should fit in remaining 16B of SampleRamAndPreload");
        auto fail_res = load_sample_bank(m2, tmp.path, budget);
        require(!fail_res.ok() && fail_res.error.code == SampleBankErrorCode::MemoryBudgetExceeded,
                "exceeding 384 MiB shared pool must fail with MemoryBudgetExceeded");
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == kSampleRamAndPreloadCapBytes,
                "failed load must not alter SampleRamAndPreload");
        require(budget.reserved_bytes(AudioMemoryPool::DecoderScratch) == 0U,
                "failed load must release DecoderScratch");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after preload cap test");

    // 24 MiB MetadataAndSelector pool cap
    {
        BudgetReservationGuard meta_filler(budget);
        require(meta_filler.try_reserve(AudioMemoryPool::MetadataAndSelector,
                                        kMetadataAndSelectorCapBytes - 16U),
                "pre-reserve MetadataAndSelector");
        auto fail_res = load_sample_bank(m1, tmp.path, budget);
        require(!fail_res.ok() && fail_res.error.code == SampleBankErrorCode::MemoryBudgetExceeded,
                "exceeding 24 MiB MetadataAndSelector pool must fail with MemoryBudgetExceeded");
        require(budget.reserved_bytes(AudioMemoryPool::MetadataAndSelector) ==
                    kMetadataAndSelectorCapBytes - 16U,
                "failed load must not alter MetadataAndSelector");
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == 0U,
                "failed metadata reservation must leave SampleRamAndPreload at 0");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after metadata cap test");
}

void test_partial_load_rollback() {
    TempDirGuard tmp("kestrel_sb_rollback");
    write_bytes(tmp.path / "good.wav", make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
    write_bytes(tmp.path / "bad.wav", {0x01, 0x02, 0x03});

    InstrumentManifest m = make_basic_manifest("rollback");
    m.zones.push_back(make_zone("z0", "good.wav"));
    m.zones.push_back(make_zone("z1", "bad.wav"));

    GlobalAudioMemoryBudget budget;
    const auto res = load_sample_bank(m, tmp.path, budget);
    require(!res.ok() && res.error.code == SampleBankErrorCode::WavLoadFailed,
            "partial load with corrupt second asset must fail");
    require(budget.total_reserved_bytes() == 0U,
            "partial load failure must roll back 100% of budget reservations");
}

void test_large_wav_bounded_decoder_scratch() {
    TempDirGuard tmp("kestrel_sb_large_wav");
    constexpr std::size_t kFrameCount = 1'100'000U; // 4,400,000 bytes > 4 MiB DecoderScratch cap
    std::vector<float> samples(kFrameCount, 0.0F);
    for (std::size_t i = 0U; i < kFrameCount; ++i) {
        samples[i] = static_cast<float>(i % 1000U) * 0.0005F;
    }
    write_bytes(tmp.path / "large.wav", make_float32_wav(48000U, 1U, samples));

    InstrumentManifest m = make_basic_manifest("large_wav");
    m.zones.push_back(make_zone("z0", "large.wav"));

    GlobalAudioMemoryBudget budget;
    {
        static_assert(kSampleBankDecoderScratchBytes <= kDecoderScratchCapBytes);
        BudgetReservationGuard scratch_filler(budget);
        require(scratch_filler.try_reserve(AudioMemoryPool::DecoderScratch,
                                           kDecoderScratchCapBytes - kSampleBankDecoderScratchBytes),
                "pre-reserve DecoderScratch leaving exactly kSampleBankDecoderScratchBytes");
        const auto res = load_sample_bank(m, tmp.path, budget);
        require(res.ok(), "> 4 MiB WAV file must load within bounded DecoderScratch");
        require(budget.reserved_bytes(AudioMemoryPool::DecoderScratch) ==
                    kDecoderScratchCapBytes - kSampleBankDecoderScratchBytes,
                "DecoderScratch must be released back to pre-reserved baseline after load");
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == kFrameCount * sizeof(float),
                "SampleRamAndPreload must equal decoded size");
        const float* ch0 = res.bank->asset_channel_data(0U, 0U);
        require(ch0 != nullptr, "large.wav channel data non-null");
        require(std::abs(ch0[0] - 0.0F) < 1e-6F &&
                    std::abs(ch0[524288U] - static_cast<float>(524288U % 1000U) * 0.0005F) < 1e-6F &&
                    std::abs(ch0[kFrameCount - 1U] - static_cast<float>((kFrameCount - 1U) % 1000U) * 0.0005F) < 1e-6F,
                "large.wav decoded samples mismatch");
    }
    require(budget.total_reserved_bytes() == 0U, "large.wav budget must be zero after destruction");
}

void test_concurrent_budget_loading() {
    TempDirGuard tmp("kestrel_sb_concurrent");
    write_bytes(tmp.path / "tone.wav", make_float32_wav(48000U, 2U, {0.1F, -0.1F, 0.2F, -0.2F, 0.3F, -0.3F}));

    InstrumentManifest m = make_basic_manifest("concurrent");
    m.zones.push_back(make_zone("z0", "tone.wav"));

    GlobalAudioMemoryBudget budget;
    constexpr std::size_t kThreadCount = 4U;
    constexpr std::size_t kIterations = 5U;
    std::atomic<std::size_t> failures{0U};
    std::vector<std::thread> threads;
    threads.reserve(kThreadCount);
    for (std::size_t t = 0U; t < kThreadCount; ++t) {
        threads.emplace_back([&]() {
            for (std::size_t i = 0U; i < kIterations; ++i) {
                auto res = load_sample_bank(m, tmp.path, budget);
                if (!res.ok() || res.bank->total_decoded_bytes() != 24U) {
                    failures.fetch_add(1U, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    require(failures.load(std::memory_order_relaxed) == 0U, "concurrent load_sample_bank must succeed");
    require(budget.total_reserved_bytes() == 0U, "budget must be zero after concurrent loads finish");
}

SampleBank helper_return_bank(
    const InstrumentManifest& manifest,
    const std::filesystem::path& dir,
    GlobalAudioMemoryBudget& out_budget) {
    auto res = load_sample_bank(manifest, dir, out_budget);
    require(res.ok(), "helper_return_bank load must succeed");
    return std::move(*res.bank);
}

void test_returned_bank_budget_lifetime() {
    TempDirGuard tmp("kestrel_sb_lifetime");
    write_bytes(tmp.path / "a.wav", make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
    InstrumentManifest m = make_basic_manifest("lifetime");
    m.zones.push_back(make_zone("z0", "a.wav"));

    GlobalAudioMemoryBudget budget;
    {
        SampleBank bank = helper_return_bank(m, tmp.path, budget);
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == bank.total_decoded_bytes(),
                "returned SampleBank must keep SampleRamAndPreload reserved");
        require(budget.reserved_bytes(AudioMemoryPool::MetadataAndSelector) == bank.total_metadata_bytes(),
                "returned SampleBank must keep MetadataAndSelector reserved");
        require(bank.asset_channel_data(0U, 0U)[0] == 0.1F, "returned SampleBank samples valid");
    }
    require(budget.total_reserved_bytes() == 0U,
            "destroying returned SampleBank must release all reservations");
}

void test_file_mutation_detection() {
    TempDirGuard tmp("kestrel_sb_mutate");
    const auto grow_path = tmp.path / "grow.wav";
    const auto trunc_path = tmp.path / "trunc.wav";
    write_bytes(grow_path, make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
    write_bytes(trunc_path, make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));

    struct HookGuard final {
        ~HookGuard() {
            detail::set_sample_bank_post_preflight_hook_for_test(nullptr, nullptr);
            detail::set_sample_bank_post_decode_hook_for_test(nullptr, nullptr);
        }
    } hook_guard;

    // 1. File grows between preflight and decode
    {
        struct GrowCtx final {
            std::filesystem::path path;
        } ctx{grow_path};

        detail::set_sample_bank_post_preflight_hook_for_test(
            [](void* raw) {
                const auto* c = static_cast<const GrowCtx*>(raw);
                std::ofstream out(c->path, std::ios::binary | std::ios::app);
                const char extra[4]{1, 2, 3, 4};
                out.write(extra, 4);
            },
            &ctx);

        InstrumentManifest m = make_basic_manifest("mut_grow");
        m.zones.push_back(make_zone("z0", "grow.wav"));
        GlobalAudioMemoryBudget budget;
        const auto res = load_sample_bank(m, tmp.path, budget);
        detail::set_sample_bank_post_preflight_hook_for_test(nullptr, nullptr);
        require(!res.ok() && res.error.code == SampleBankErrorCode::WavLoadFailed,
                "file growth between preflight and decode must fail");
        require(budget.total_reserved_bytes() == 0U, "file growth failure must release all budget");
    }

    // 2. File shrinks/truncates between preflight and decode
    {
        struct TruncCtx final {
            std::filesystem::path path;
        } ctx{trunc_path};

        detail::set_sample_bank_post_preflight_hook_for_test(
            [](void* raw) {
                const auto* c = static_cast<const TruncCtx*>(raw);
                std::error_code ec;
                std::filesystem::resize_file(c->path, 48U, ec);
            },
            &ctx);

        InstrumentManifest m = make_basic_manifest("mut_trunc");
        m.zones.push_back(make_zone("z0", "trunc.wav"));
        GlobalAudioMemoryBudget budget;
        const auto res = load_sample_bank(m, tmp.path, budget);
        detail::set_sample_bank_post_preflight_hook_for_test(nullptr, nullptr);
        require(!res.ok() && res.error.code == SampleBankErrorCode::WavLoadFailed,
                "file truncation between preflight and decode must fail");
        require(budget.total_reserved_bytes() == 0U, "file truncation failure must release all budget");
    }

    // 3. File grows AFTER successful stream decoding, before final post-decode verification
    {
        const auto post_grow_path = tmp.path / "post_grow.wav";
        write_bytes(post_grow_path, make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
        struct PostGrowCtx final {
            std::filesystem::path path;
        } ctx{post_grow_path};

        detail::set_sample_bank_post_decode_hook_for_test(
            [](void* raw) {
                const auto* c = static_cast<const PostGrowCtx*>(raw);
                std::ofstream out(c->path, std::ios::binary | std::ios::app);
                const char extra[4]{9, 8, 7, 6};
                out.write(extra, 4);
            },
            &ctx);

        InstrumentManifest m = make_basic_manifest("post_mut_grow");
        m.zones.push_back(make_zone("z0", "post_grow.wav"));
        GlobalAudioMemoryBudget budget;
        const auto res = load_sample_bank(m, tmp.path, budget);
        detail::set_sample_bank_post_decode_hook_for_test(nullptr, nullptr);
        require(!res.ok() && !res.bank.has_value() && res.error.code == SampleBankErrorCode::WavLoadFailed,
                "post-decode file growth must fail with WavLoadFailed");
        require(budget.total_reserved_bytes() == 0U, "post-decode growth failure must release all budget");
    }

    // 4. File truncates AFTER successful stream decoding, before final post-decode verification
    {
        const auto post_trunc_path = tmp.path / "post_trunc.wav";
        write_bytes(post_trunc_path, make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
        struct PostTruncCtx final {
            std::filesystem::path path;
        } ctx{post_trunc_path};

        detail::set_sample_bank_post_decode_hook_for_test(
            [](void* raw) {
                const auto* c = static_cast<const PostTruncCtx*>(raw);
                std::error_code ec;
                std::filesystem::resize_file(c->path, 40U, ec);
            },
            &ctx);

        InstrumentManifest m = make_basic_manifest("post_mut_trunc");
        m.zones.push_back(make_zone("z0", "post_trunc.wav"));
        GlobalAudioMemoryBudget budget;
        const auto res = load_sample_bank(m, tmp.path, budget);
        detail::set_sample_bank_post_decode_hook_for_test(nullptr, nullptr);
        require(!res.ok() && !res.bank.has_value() && res.error.code == SampleBankErrorCode::WavLoadFailed,
                "post-decode file truncation must fail with WavLoadFailed");
        require(budget.total_reserved_bytes() == 0U, "post-decode truncation failure must release all budget");
    }
}

void test_256mib_single_instrument_rejection_before_retained_alloc() {
    TempDirGuard tmp("kestrel_sb_256mib");
    // PCM16 mono WAV: data = (256 MiB / 2) + 2 = 134,217,730 bytes (~128 MiB < 256 MiB max_wav_file_bytes)
    // Decoded Float32 size = 67,108,865 frames * 4 bytes = 268,435,460 bytes = 256 MiB + 4 bytes.
    const std::uint64_t pcm16_data_bytes = (static_cast<std::uint64_t>(kSingleInstrumentPreloadMaxBytes) / 2ULL) + 2ULL;
    const std::uint64_t total_file_bytes = 44ULL + pcm16_data_bytes;
    static_assert(((kSingleInstrumentPreloadMaxBytes / 2ULL) + 2ULL + 44ULL) < kMaxAllowedWavFileBytes);

    const std::uint32_t data_u32 = static_cast<std::uint32_t>(pcm16_data_bytes);
    const std::uint32_t riff_u32 = 36U + data_u32;

    std::vector<std::uint8_t> hdr;
    hdr.reserve(44U);
    auto push_u16 = [&](const std::uint16_t v) {
        hdr.push_back(static_cast<std::uint8_t>(v & 0xFFU));
        hdr.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    };
    auto push_u32 = [&](const std::uint32_t v) {
        hdr.push_back(static_cast<std::uint8_t>(v & 0xFFU));
        hdr.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
        hdr.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
        hdr.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
    };
    hdr.insert(hdr.end(), {'R', 'I', 'F', 'F'});
    push_u32(riff_u32);
    hdr.insert(hdr.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    push_u32(16U);
    push_u16(1U); // PCM16
    push_u16(1U); // Mono
    push_u32(48000U);
    push_u32(48000U * 2U);
    push_u16(2U);
    push_u16(16U);
    hdr.insert(hdr.end(), {'d', 'a', 't', 'a'});
    push_u32(data_u32);

    const auto sparse_path = tmp.path / "over_256mib_pcm16.wav";
    {
        std::ofstream out(sparse_path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
        out.seekp(static_cast<std::streamoff>(total_file_bytes - 1ULL), std::ios::beg);
        out.put('\0');
        require(static_cast<bool>(out), "sparse PCM16 WAV fixture creation must succeed");
    }

    InstrumentManifest m = make_basic_manifest("over_256");
    m.zones.push_back(make_zone("z0", "over_256mib_pcm16.wav"));

    GlobalAudioMemoryBudget budget;
    reset_trace();
    g_trace_enabled = true;
    const auto res = load_sample_bank(m, tmp.path, budget);
    g_trace_enabled = false;

    require(!res.ok() && res.error.code == SampleBankErrorCode::MemoryBudgetExceeded,
            "> 256 MiB single instrument must fail with MemoryBudgetExceeded");
    require(res.error.message.find("max_decoded_bytes") != std::string::npos,
            "rejection must come from decoded-memory cap, not max_wav_file_bytes");
    require(g_aligned_alloc_count == 2U && g_aligned_free_count == 2U,
            "> 256 MiB rejection must occur in preflight before any retained allocations (only 2 temp arenas)");
    require(budget.total_reserved_bytes() == 0U, "budget must be zero after > 256 MiB rejection");
}

void test_reservation_failures_and_concurrency_caps() {
    TempDirGuard tmp("kestrel_sb_res_fail");
    write_bytes(tmp.path / "a.wav", make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F}));
    write_bytes(tmp.path / "b.wav", make_float32_wav(48000U, 1U, {0.5F, 0.6F, 0.7F, 0.8F}));

    InstrumentManifest m_two = make_basic_manifest("two_assets");
    m_two.zones.push_back(make_zone("z0", "a.wav"));
    m_two.zones.push_back(make_zone("z1", "b.wav"));

    InstrumentManifest m_one = make_basic_manifest("one_asset");
    m_one.zones.push_back(make_zone("z0", "a.wav"));

    GlobalAudioMemoryBudget budget;

    // 1. Aggregate multi-asset decoded reservation failure before any retained allocation
    {
        BudgetReservationGuard filler(budget);
        require(filler.try_reserve(AudioMemoryPool::SampleRamAndPreload,
                                   kSampleRamAndPreloadCapBytes - 16U),
                "pre-reserve leaving 16B");
        reset_trace();
        g_trace_enabled = true;
        const auto res = load_sample_bank(m_two, tmp.path, budget);
        g_trace_enabled = false;
        require(!res.ok() && res.error.code == SampleBankErrorCode::MemoryBudgetExceeded,
                "32B multi-asset bank must fail when only 16B remains");
        require(g_aligned_alloc_count == 2U && g_aligned_free_count == 2U,
                "aggregate decoded reservation failure must occur before retained allocations");
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == kSampleRamAndPreloadCapBytes - 16U,
                "SampleRamAndPreload must remain unchanged");
        require(budget.reserved_bytes(AudioMemoryPool::MetadataAndSelector) == 0U,
                "MetadataAndSelector must be rolled back");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after aggregate failure");

    // 2. Decoder scratch reservation failure before ANY temporary or retained allocation
    {
        BudgetReservationGuard scratch_filler(budget);
        require(scratch_filler.try_reserve(AudioMemoryPool::DecoderScratch,
                                           kDecoderScratchCapBytes - kSampleBankDecoderScratchBytes + 1U),
                "pre-reserve DecoderScratch");
        reset_trace();
        g_trace_enabled = true;
        const auto res = load_sample_bank(m_one, tmp.path, budget);
        g_trace_enabled = false;
        require(!res.ok() && res.error.code == SampleBankErrorCode::MemoryBudgetExceeded,
                "DecoderScratch reservation failure must fail");
        require(g_aligned_alloc_count == 0U && g_aligned_free_count == 0U,
                "DecoderScratch reservation failure must make zero arena allocations");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after scratch failure");

    // 3. Temporary dedup reservation failure before ANY allocation
    {
        BudgetReservationGuard meta_filler(budget);
        require(meta_filler.try_reserve(AudioMemoryPool::MetadataAndSelector, kMetadataAndSelectorCapBytes),
                "pre-reserve full MetadataAndSelector");
        reset_trace();
        g_trace_enabled = true;
        const auto res = load_sample_bank(m_one, tmp.path, budget);
        g_trace_enabled = false;
        require(!res.ok() && res.error.code == SampleBankErrorCode::MemoryBudgetExceeded,
                "temp dedup reservation failure must fail");
        require(g_aligned_alloc_count == 0U && g_aligned_free_count == 0U,
                "temp dedup reservation failure must make zero arena allocations");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after temp dedup failure");

    // 4. Previously loaded SampleBank remains valid when another load fails
    {
        auto b1_res = load_sample_bank(m_one, tmp.path, budget);
        require(b1_res.ok(), "load b1");
        const std::size_t b1_dec = b1_res.bank->total_decoded_bytes();
        const std::size_t b1_meta = b1_res.bank->total_metadata_bytes();

        BudgetReservationGuard filler(budget);
        require(filler.try_reserve(AudioMemoryPool::SampleRamAndPreload,
                                   kSampleRamAndPreloadCapBytes - b1_dec - 8U),
                "leave 8B free");
        const auto b2_res = load_sample_bank(m_two, tmp.path, budget);
        require(!b2_res.ok() && b2_res.error.code == SampleBankErrorCode::MemoryBudgetExceeded,
                "b2 must fail");
        require(b1_res.bank->asset_channel_data(0U, 0U)[0] == 0.1F,
                "previously loaded b1 must remain valid");
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) ==
                    kSampleRamAndPreloadCapBytes - 8U,
                "b1 + filler reservations must remain intact");
        require(budget.reserved_bytes(AudioMemoryPool::MetadataAndSelector) == b1_meta,
                "b1 metadata reservation must remain intact");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after b1 + failed b2");

    // 5. Concurrent loaders competing for a single remaining 16B slot never oversubscribe
    {
        BudgetReservationGuard filler(budget);
        require(filler.try_reserve(AudioMemoryPool::SampleRamAndPreload,
                                   kSampleRamAndPreloadCapBytes - 16U),
                "leave exactly one 16B slot");

        constexpr std::size_t kThreads = 4U;
        std::atomic<std::size_t> ready{0U};
        std::atomic<bool> go{false};
        std::atomic<std::size_t> successes{0U};
        std::atomic<std::size_t> unexpected_failures{0U};
        std::atomic<std::size_t> oversubscribed{0U};

        std::vector<std::thread> threads;
        threads.reserve(kThreads);
        for (std::size_t t = 0U; t < kThreads; ++t) {
            threads.emplace_back([&]() {
                ready.fetch_add(1U, std::memory_order_release);
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (std::size_t i = 0U; i < 10U; ++i) {
                    auto res = load_sample_bank(m_one, tmp.path, budget);
                    if (budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) > kSampleRamAndPreloadCapBytes ||
                        budget.total_reserved_bytes() > kGlobalAudioMemoryCeilingBytes) {
                        oversubscribed.fetch_add(1U, std::memory_order_relaxed);
                    }
                    if (res.ok()) {
                        successes.fetch_add(1U, std::memory_order_relaxed);
                    } else if (res.error.code != SampleBankErrorCode::MemoryBudgetExceeded) {
                        unexpected_failures.fetch_add(1U, std::memory_order_relaxed);
                    }
                }
            });
        }
        while (ready.load(std::memory_order_acquire) < kThreads) {
            std::this_thread::yield();
        }
        go.store(true, std::memory_order_release);
        for (auto& th : threads) {
            th.join();
        }

        require(oversubscribed.load(std::memory_order_relaxed) == 0U,
                "concurrent loaders must never oversubscribe shared pool");
        require(unexpected_failures.load(std::memory_order_relaxed) == 0U,
                "concurrent contention may only fail with MemoryBudgetExceeded");
        require(successes.load(std::memory_order_relaxed) > 0U,
                "at least one concurrent loader must succeed");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after concurrent cap test");
}

void test_physical_asset_key_deduplication_and_aliases() {
    TempDirGuard tmp("kestrel_sb_physkey");
    std::filesystem::create_directories(tmp.path / "Samples");
    const auto wav_bytes = make_float32_wav(48000U, 1U, {0.1F, 0.2F, 0.3F, 0.4F});
    write_bytes(tmp.path / "Samples" / "Piano.wav", wav_bytes);
    write_bytes(tmp.path / "Samples" / "PianoCopy.wav", wav_bytes);

    GlobalAudioMemoryBudget budget;

    // 1. Equivalent separator spellings normalize to the same PhysicalAssetKey on all platforms
    {
        InstrumentManifest m = make_basic_manifest("sep_norm");
        m.zones.push_back(make_zone("z0", "Samples\\Piano.wav"));
        m.zones.push_back(make_zone("z1", "Samples/Piano.wav"));
        m.zones.push_back(make_zone("z2", "Samples//Piano.wav"));

        const auto res = load_sample_bank(m, tmp.path, budget);
        require(res.ok(), "equivalent separator aliases must load");
        const SampleBank& bank = *res.bank;
        require(bank.asset_count() == 1U && bank.zone_count() == 3U,
                "equivalent separator aliases must deduplicate to 1 asset");
        require(bank.total_decoded_bytes() == 16U, "only 1 decoded allocation reserved");
        require(budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == 16U,
                "budget must charge only 16B for aliased asset");
        require(bank.zone_binding(0U)->asset_index == 0U &&
                    bank.zone_binding(1U)->asset_index == 0U &&
                    bank.zone_binding(2U)->asset_index == 0U,
                "all aliased zones must share asset_index 0");
        require(bank.asset_path(0U) == "Samples\\Piano.wav",
                "representative asset_path must preserve first zone original spelling");
        require(bank.zone_sample_path(0U) == "Samples\\Piano.wav" &&
                    bank.zone_sample_path(1U) == "Samples/Piano.wav" &&
                    bank.zone_sample_path(2U) == "Samples//Piano.wav",
                "per-zone original sample_path provenance must be preserved");

        // matches_manifest succeeds for valid aliases and rejects genuinely different key
        InstrumentManifest alias_m = m;
        alias_m.zones[0].sample_path = "Samples//Piano.wav";
        alias_m.zones[1].sample_path = "Samples\\Piano.wav";
        require(bank.matches_manifest(alias_m), "matches_manifest must succeed for valid separator aliases");

        InstrumentManifest diff_m = m;
        diff_m.zones[1].sample_path = "Samples/PianoCopy.wav";
        require(!bank.matches_manifest(diff_m),
                "matches_manifest must reject genuinely different PhysicalAssetKey");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after separator alias test");

    // 2. Two different physical paths with identical bytes must remain distinct (no content-hash dedup)
    {
        InstrumentManifest m = make_basic_manifest("no_hash_dedup");
        m.zones.push_back(make_zone("z0", "Samples/Piano.wav"));
        m.zones.push_back(make_zone("z1", "Samples/PianoCopy.wav"));
        const auto res = load_sample_bank(m, tmp.path, budget);
        require(res.ok(), "identical-byte distinct paths must load");
        require(res.bank->asset_count() == 2U && res.bank->total_decoded_bytes() == 32U,
                "different physical paths with identical bytes must remain 2 distinct assets");
        require(res.bank->zone_binding(0U)->asset_index != res.bank->zone_binding(1U)->asset_index,
                "distinct physical paths must not share asset_index");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after no-hash-dedup test");

    // 3. Platform-specific case sensitivity
#if defined(_WIN32)
    {
        InstrumentManifest m = make_basic_manifest("win_case");
        m.zones.push_back(make_zone("z0", "Samples/Piano.wav"));
        m.zones.push_back(make_zone("z1", "samples/PIANO.WAV"));

        const auto res = load_sample_bank(m, tmp.path, budget);
        require(res.ok(), "Windows case variants resolving to same file must load");
        const SampleBank& bank = *res.bank;
        require(bank.asset_count() == 1U && bank.total_decoded_bytes() == 16U,
                "Windows case variants must deduplicate to 1 asset");
        require(bank.zone_binding(0U)->asset_index == bank.zone_binding(1U)->asset_index,
                "Windows case variants must share asset_index");
        require(bank.zone_sample_path(0U) == "Samples/Piano.wav" &&
                    bank.zone_sample_path(1U) == "samples/PIANO.WAV",
                "Windows case variant aliases must be preserved");

        InstrumentManifest alias_m = m;
        alias_m.zones[0].sample_path = "samples\\piano.wav";
        require(bank.matches_manifest(alias_m),
                "matches_manifest on Windows must accept case-folded alias");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after Windows case test");
#else
    {
        std::filesystem::create_directories(tmp.path / "samples");
        write_bytes(tmp.path / "samples" / "PIANO.WAV", wav_bytes);

        InstrumentManifest m = make_basic_manifest("posix_case");
        m.zones.push_back(make_zone("z0", "Samples/Piano.wav"));
        m.zones.push_back(make_zone("z1", "samples/PIANO.WAV"));

        const auto res = load_sample_bank(m, tmp.path, budget);
        require(res.ok(), "POSIX distinct case files must load");
        require(res.bank->asset_count() == 2U && res.bank->total_decoded_bytes() == 32U,
                "POSIX distinct case-sensitive physical paths must remain distinct");
        require(res.bank->zone_binding(0U)->asset_index != res.bank->zone_binding(1U)->asset_index,
                "POSIX distinct case paths must have distinct asset_index");

        InstrumentManifest wrong_case = m;
        wrong_case.zones[0].sample_path = "samples/PIANO.WAV";
        require(!res.bank->matches_manifest(wrong_case),
                "matches_manifest on POSIX must reject mismatched case");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after POSIX case test");
#endif

#if defined(_WIN32)
    // 3b. Windows Unicode filename case-folding via CompareStringOrdinal (UTF-8 -> UTF-16)
    {
        const std::filesystem::path unicode_file =
            tmp.path / "Samples" / std::filesystem::path(L"\u00C5ngstr\u00F6m.wav");
        write_bytes(unicode_file, wav_bytes);

        const std::string upper_utf8 = "Samples/\xC3\x85ngstr\xC3\xB6m.wav"; // Samples/Ångström.wav
        const std::string lower_utf8 = "samples/\xC3\xA5ngstr\xC3\xB6m.wav"; // samples/ångström.wav

        InstrumentManifest m = make_basic_manifest("win_unicode_case");
        m.zones.push_back(make_zone("z0", upper_utf8));
        m.zones.push_back(make_zone("z1", lower_utf8));

        const auto res = load_sample_bank(m, tmp.path, budget);
        require(res.ok(), "Windows Unicode case variants resolving to same file must load");
        const SampleBank& bank = *res.bank;
        require(bank.asset_count() == 1U, "Windows Unicode case variants must deduplicate to 1 asset");
        require(bank.zone_binding(0U)->asset_index == 0U &&
                    bank.zone_binding(1U)->asset_index == 0U,
                "Windows Unicode case variants must share asset_index");
        require(bank.total_decoded_bytes() == 16U &&
                    budget.reserved_bytes(AudioMemoryPool::SampleRamAndPreload) == 16U,
                "Windows Unicode alias must reserve decoded sample memory only once");
        require(bank.zone_sample_path(0U) == upper_utf8 &&
                    bank.zone_sample_path(1U) == lower_utf8,
                "zone_sample_path must preserve both original UTF-8 spellings");

        InstrumentManifest alias_m = m;
        alias_m.zones[0].sample_path = "samples\\\xC3\xA5NGSTR\xC3\x96M.WAV";
        require(bank.matches_manifest(alias_m),
                "matches_manifest must succeed for Windows Unicode case alias");
    }
    require(budget.total_reserved_bytes() == 0U, "budget zero after Windows Unicode case test");

    // 3c. CompareStringOrdinal API failure (return 0) must never equate paths or leak
    {
        struct CompareHookGuard final {
            ~CompareHookGuard() {
                detail::set_compare_string_ordinal_hook_for_test(nullptr);
            }
        } compare_guard;

        InstrumentManifest m = make_basic_manifest("win_cmp_fail");
        m.zones.push_back(make_zone("z0", "Samples/Piano.wav"));
        m.zones.push_back(make_zone("z1", "Samples/PianoCopy.wav"));

        auto valid_res = load_sample_bank(m, tmp.path, budget);
        require(valid_res.ok(), "baseline load before CompareStringOrdinal failure");
        require(valid_res.bank->matches_manifest(m), "baseline matches_manifest");

        struct FailCmp final {
            static int WINAPI call(LPCWCH, int, LPCWCH, int, BOOL) noexcept {
                return 0; // Simulate CompareStringOrdinal API failure
            }
        };
        detail::set_compare_string_ordinal_hook_for_test(&FailCmp::call);

        require(!valid_res.bank->matches_manifest(m),
                "CompareStringOrdinal failure (0) must never be treated as CSTR_EQUAL in matches_manifest");
        valid_res.bank.reset();
        require(budget.total_reserved_bytes() == 0U, "baseline budget released");

        reset_trace();
        g_trace_enabled = true;
        const auto fail_res = load_sample_bank(m, tmp.path, budget);
        g_trace_enabled = false;
        require(!fail_res.ok() && fail_res.error.code == SampleBankErrorCode::UnsafeAssetPath,
                "CompareStringOrdinal failure (0) must fail load_sample_bank before deduplication");
        require(g_aligned_alloc_count <= 2U && g_aligned_alloc_count == g_aligned_free_count,
                "CompareStringOrdinal failure must abort before retained allocations and leak zero arenas");
        require(budget.total_reserved_bytes() == 0U,
                "CompareStringOrdinal failure must release all reservations");
    }
#endif

    // 4. Unsafe paths and malformed UTF-8 rejected BEFORE retained allocations and with full rollback
    const char* bad_paths[] = {
        "/abs.wav",
        "C:\\abs.wav",
        "../escape.wav",
        "Samples/../Piano.wav",
        "\xFF\xFE.wav",
        "Samples/\xC3.wav",
        "Samples/\xC0\xAF.wav",
        "Samples/\xED\xA0\x80.wav"
    };
    for (const char* bad_p : bad_paths) {
        InstrumentManifest m = make_basic_manifest("unsafe_before_retained");
        m.zones.push_back(make_zone("z0", bad_p));
        reset_trace();
        g_trace_enabled = true;
        const auto res = load_sample_bank(m, tmp.path, budget);
        g_trace_enabled = false;
        require(!res.ok() && res.error.code == SampleBankErrorCode::UnsafeAssetPath,
                "unsafe path must fail with UnsafeAssetPath");
        require(g_aligned_alloc_count <= 2U && g_aligned_alloc_count == g_aligned_free_count,
                "unsafe path must be rejected before retained allocations and leak zero arenas");
        require(budget.total_reserved_bytes() == 0U,
                "unsafe path failure must release all reservations");
    }
}

} // namespace

int main() {
    try {
        test_successful_loading_and_planar_layout();
        test_deduplication_and_independent_bounds();
        test_limits_and_config();
        test_filesystem_safety();
        test_wav_failures_and_bounds_and_identity();
        test_moves_and_failure_injection();
        test_budget_accounting_and_pool_limits();
        test_partial_load_rollback();
        test_large_wav_bounded_decoder_scratch();
        test_concurrent_budget_loading();
        test_returned_bank_budget_lifetime();
        test_file_mutation_detection();
        test_256mib_single_instrument_rejection_before_retained_alloc();
        test_reservation_failures_and_concurrency_caps();
        test_physical_asset_key_deduplication_and_aliases();
        std::cout << "kestrel_sample_bank_tests: ALL PASSED\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_sample_bank_tests FAILED: " << ex.what() << '\n';
        return 1;
    }
}
