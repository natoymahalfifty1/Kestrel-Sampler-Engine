#include "kestrel/sample_bank.hpp"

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
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#include <malloc.h>
#endif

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

    const auto res = load_sample_bank(m, tmp.path);
    require(res.ok() && res.error.code == SampleBankErrorCode::None, "basic load must succeed");
    const SampleBank& bank = *res.bank;
    require(bank.instrument_id() == "basic", "instrument_id mismatch");
    require(bank.asset_count() == 2U && bank.zone_count() == 2U, "count mismatch");
    require(bank.total_decoded_bytes() == (4U + 6U) * sizeof(float), "decoded bytes mismatch");
    require(bank.total_metadata_bytes() > 0U &&
                bank.metadata_high_water_bytes() <= bank.total_metadata_bytes(),
            "metadata byte accounting invalid");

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

    const auto res = load_sample_bank(m, tmp.path);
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

    // Invalid configs
    SampleBankConfig bad;
    bad.max_groups = kMaxSampleBankGroups + 1U;
    require(load_sample_bank(m, tmp.path, bad).error.code == SampleBankErrorCode::InvalidConfig, "max_groups");
    bad = {};
    bad.max_zones = kMaxSampleBankZones + 1U;
    require(load_sample_bank(m, tmp.path, bad).error.code == SampleBankErrorCode::InvalidConfig, "max_zones");
    bad = {};
    bad.max_assets = kMaxSampleBankAssets + 1U;
    require(load_sample_bank(m, tmp.path, bad).error.code == SampleBankErrorCode::InvalidConfig, "max_assets");
    bad = {};
    bad.max_wav_file_bytes = 0U;
    require(load_sample_bank(m, tmp.path, bad).error.code == SampleBankErrorCode::InvalidConfig, "wav 0");
    bad = {};
    bad.max_decoded_bytes = kMaxAllowedDecodedBytes + 1U;
    require(load_sample_bank(m, tmp.path, bad).error.code == SampleBankErrorCode::InvalidConfig, "decoded > max");
    bad = {};
    bad.max_metadata_bytes = 0U;
    require(load_sample_bank(m, tmp.path, bad).error.code == SampleBankErrorCode::InvalidConfig, "meta 0");

    // Exact metadata budget succeeds; 1-byte-under fails
    const auto full = load_sample_bank(m, tmp.path);
    require(full.ok(), "baseline load");
    const std::size_t exact_meta = full.bank->total_metadata_bytes();
    SampleBankConfig meta_ok;
    meta_ok.max_metadata_bytes = exact_meta;
    require(load_sample_bank(m, tmp.path, meta_ok).ok(), "exact metadata budget must succeed");
    SampleBankConfig meta_short;
    meta_short.max_metadata_bytes = exact_meta - 1U;
    require(load_sample_bank(m, tmp.path, meta_short).error.code == SampleBankErrorCode::MetadataLimitExceeded,
            "1-byte-under metadata budget must fail");

    // Exact decoded budget succeeds; 1-byte-under fails
    SampleBankConfig dec_ok;
    dec_ok.max_decoded_bytes = 16U;
    require(load_sample_bank(m, tmp.path, dec_ok).ok(), "exact decoded budget must succeed");
    SampleBankConfig dec_short;
    dec_short.max_decoded_bytes = 15U;
    require(load_sample_bank(m, tmp.path, dec_short).error.code == SampleBankErrorCode::MemoryBudgetExceeded,
            "1-byte-under decoded budget must fail");

    // String length ceiling check
    InstrumentManifest long_id = m;
    long_id.instrument.id.assign(kMaxInstrumentIdBytes + 1U, 'x');
    require(load_sample_bank(long_id, tmp.path).error.code == SampleBankErrorCode::MetadataLimitExceeded,
            "oversized instrument.id must fail");
    InstrumentManifest long_sha = m;
    long_sha.zones[0].sha256.assign(kMaxZoneSha256Bytes + 1U, 'a');
    require(load_sample_bank(long_sha, tmp.path).error.code == SampleBankErrorCode::MetadataLimitExceeded,
            "oversized zone.sha256 must fail");
}

void test_filesystem_safety() {
    TempDirGuard tmp("kestrel_sb_fs");
    TempDirGuard sibling("kestrel_sb_fs-evil");
    write_bytes(tmp.path / "ok.wav", make_float32_wav(48000U, 1U, {0.1F}));
    write_bytes(sibling.path / "secret.wav", make_float32_wav(48000U, 1U, {0.2F}));

    InstrumentManifest m = make_basic_manifest("fs");
    m.zones.push_back(make_zone("z0", "ok.wav"));

    // Invalid roots
    require(load_sample_bank(m, tmp.path / "missing_dir").error.code == SampleBankErrorCode::InvalidAssetRoot,
            "missing root must fail");
    require(load_sample_bank(m, tmp.path / "ok.wav").error.code == SampleBankErrorCode::InvalidAssetRoot,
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
        const auto res = load_sample_bank(bad, tmp.path);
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
        const auto res = load_sample_bank(sym, tmp.path);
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

    // Missing / corrupt / zero / >2ch / non-finite
    auto check_err = [&](const std::string& p, const SampleBankErrorCode expected, const char* msg) {
        InstrumentManifest m = make_basic_manifest("wav_err");
        m.zones.push_back(make_zone("z0", p));
        const auto res = load_sample_bank(m, tmp.path);
        require(!res.ok() && res.error.code == expected, msg);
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
        require(load_sample_bank(m, tmp.path).error.code == SampleBankErrorCode::MetadataMismatch, "sr mismatch");
    }
    // Invalid sample & loop bounds
    {
        InstrumentManifest m = make_basic_manifest("b");
        ZoneDefinition z = make_zone("z0", "valid.wav");
        z.sample_start = 4U;
        m.zones.push_back(z);
        require(load_sample_bank(m, tmp.path).error.code == SampleBankErrorCode::InvalidSampleBounds, "start == frames");
    }
    {
        InstrumentManifest m = make_basic_manifest("b");
        ZoneDefinition z = make_zone("z0", "valid.wav");
        z.sample_start = 1U;
        z.sample_end = 3U;
        z.loop = LoopDefinition{true, 0U, 2U};
        m.zones.push_back(z);
        require(load_sample_bank(m, tmp.path).error.code == SampleBankErrorCode::InvalidSampleBounds, "loop < start");
    }

    // matches_manifest()
    InstrumentManifest base = make_basic_manifest("id_check");
    base.zones.push_back(make_zone("z0", "valid.wav"));
    const auto loaded = load_sample_bank(base, tmp.path);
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

    // Genuine aligned nothrow failure injection at successive allocation indices
    for (std::size_t fail_idx = 0U; fail_idx < 6U; ++fail_idx) {
        reset_trace();
        g_trace_enabled = true;
        g_inject_fail_enabled = true;
        g_inject_fail_at_alloc_index = fail_idx;
        {
            const auto res = load_sample_bank(m, tmp.path);
            require(!res.ok(), "injected allocation failure must fail load_sample_bank");
            require(g_injected_failure_triggered, "injected failure must actually trigger");
        }
        g_trace_enabled = false;
        require(g_aligned_alloc_count == g_aligned_free_count,
                "exact 1:1 aligned allocation/deallocation required after injected failure");
    }

    // Move construction, self-move, move assign into populated, move assign from empty, pointer stability
    reset_trace();
    g_trace_enabled = true;
    {
        auto b1_res = load_sample_bank(m, tmp.path);
        require(b1_res.ok(), "load b1");
        SampleBank b1 = std::move(*b1_res.bank);
        const float* a_ptr = b1.asset_channel_data(0U, 0U);
        const float* b_ptr = b1.asset_channel_data(1U, 0U);

        SampleBank b2(std::move(b1));
        require(b1.asset_count() == 0U && b1.zone_count() == 0U && b1.total_decoded_bytes() == 0U,
                "moved-from b1 must be empty");
        require(b2.asset_channel_data(0U, 0U) == a_ptr && b2.asset_channel_data(1U, 0U) == b_ptr &&
                    a_ptr[0] == 1.0F && b_ptr[1] == 4.0F,
                "decoded sample pointers must stay stable after move construction");

        // Self-move
        SampleBank& self = b2;
        b2 = std::move(self);
        require(b2.asset_channel_data(0U, 0U) == a_ptr, "self-move must preserve state");

        // Move assign into populated destination — verify exact reverse handle free order + metadata last
        const std::size_t event_before_b3 = g_event_count;
        auto b3_res = load_sample_bank(m, tmp.path);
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
    }
    g_trace_enabled = false;
    require(g_aligned_alloc_count == g_aligned_free_count, "all allocations freed after move tests");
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
        std::cout << "kestrel_sample_bank_tests: ALL PASSED\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_sample_bank_tests FAILED: " << ex.what() << '\n';
        return 1;
    }
}
