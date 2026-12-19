#include "kestrel/wav_writer.hpp"

#include "kestrel/audio_buffer.hpp"
#include "kestrel/wav_reader.hpp"

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::atomic<bool> g_fail_next_alloc{false};
std::atomic<bool> g_fail_after_trigger{false};
std::atomic<std::size_t> g_fail_min_bytes{0U};
std::atomic<std::size_t> g_fail_max_bytes{0U};
std::atomic<bool> g_fail_triggered{false};

struct ScopedFailAlloc final {
    ScopedFailAlloc(
        const std::size_t min_bytes,
        const std::size_t max_bytes,
        const bool keep_failing_after_trigger = false) noexcept {
        g_fail_min_bytes.store(min_bytes, std::memory_order_relaxed);
        g_fail_max_bytes.store(max_bytes, std::memory_order_relaxed);
        g_fail_after_trigger.store(keep_failing_after_trigger, std::memory_order_relaxed);
        g_fail_triggered.store(false, std::memory_order_relaxed);
        g_fail_next_alloc.store(true, std::memory_order_relaxed);
    }
    ~ScopedFailAlloc() noexcept {
        g_fail_next_alloc.store(false, std::memory_order_relaxed);
        g_fail_after_trigger.store(false, std::memory_order_relaxed);
        g_fail_min_bytes.store(0U, std::memory_order_relaxed);
        g_fail_max_bytes.store(0U, std::memory_order_relaxed);
    }
    [[nodiscard]] bool triggered() const noexcept {
        return g_fail_triggered.load(std::memory_order_relaxed);
    }
};

} // namespace

#if defined(__GNUC__) || defined(__clang__)
#define KESTREL_NOINLINE __attribute__((noinline))
#else
#define KESTREL_NOINLINE
#endif

KESTREL_NOINLINE void* operator new(const std::size_t size) {
    if (g_fail_next_alloc.load(std::memory_order_relaxed)) {
        const bool already_triggered = g_fail_triggered.load(std::memory_order_relaxed);
        const bool in_range =
            size >= g_fail_min_bytes.load(std::memory_order_relaxed) &&
            size <= g_fail_max_bytes.load(std::memory_order_relaxed);
        if ((already_triggered && g_fail_after_trigger.load(std::memory_order_relaxed)) ||
            (!already_triggered && in_range)) {
            g_fail_triggered.store(true, std::memory_order_relaxed);
            if (!g_fail_after_trigger.load(std::memory_order_relaxed)) {
                g_fail_next_alloc.store(false, std::memory_order_relaxed);
            }
            throw std::bad_alloc();
        }
    }
    void* ptr = std::malloc(size == 0U ? 1U : size);
    if (ptr == nullptr) {
        throw std::bad_alloc();
    }
    return ptr;
}

KESTREL_NOINLINE void* operator new[](const std::size_t size) {
    return ::operator new(size);
}

KESTREL_NOINLINE void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

KESTREL_NOINLINE void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

KESTREL_NOINLINE void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

KESTREL_NOINLINE void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

namespace {

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct TempDir final {
    std::filesystem::path path;

    explicit TempDir(const char* name) {
        path = std::filesystem::temp_directory_path() / name;
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::vector<std::uint8_t> read_all_bytes(const std::filesystem::path& file_path) {
    std::ifstream ifs(file_path, std::ios::binary | std::ios::ate);
    require(ifs.good(), "failed to open file for reading");
    const std::streamsize size = ifs.tellg();
    require(size >= 0, "tellg failed");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    ifs.seekg(0, std::ios::beg);
    if (!bytes.empty()) {
        ifs.read(reinterpret_cast<char*>(bytes.data()), size);
        require(ifs.good(), "failed to read file bytes");
    }
    return bytes;
}

std::uint16_t read_u16_le(const std::vector<std::uint8_t>& bytes, const std::size_t offset) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[offset]) |
        (static_cast<std::uint16_t>(bytes[offset + 1U]) << 8U));
}

std::uint32_t read_u32_le(const std::vector<std::uint8_t>& bytes, const std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1U]) << 8U) |
           (static_cast<std::uint32_t>(bytes[offset + 2U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 3U]) << 24U);
}

std::string read_fourcc(const std::vector<std::uint8_t>& bytes, const std::size_t offset) {
    return {
        static_cast<char>(bytes[offset]),
        static_cast<char>(bytes[offset + 1U]),
        static_cast<char>(bytes[offset + 2U]),
        static_cast<char>(bytes[offset + 3U]),
    };
}

void verify_header_56(
    const std::vector<std::uint8_t>& bytes,
    const std::uint32_t expected_sample_rate,
    const std::uint16_t expected_channels,
    const std::uint32_t expected_frames) {
    const std::uint32_t block_align = static_cast<std::uint32_t>(expected_channels) * 4U;
    const std::uint32_t byte_rate = expected_sample_rate * block_align;
    const std::uint32_t data_bytes = expected_frames * block_align;
    const std::uint32_t riff_size = 48U + data_bytes;

    require(bytes.size() == 56U + static_cast<std::size_t>(data_bytes), "total file size mismatch");
    require(read_fourcc(bytes, 0U) == "RIFF", "offset 0 must be RIFF");
    require(read_u32_le(bytes, 4U) == riff_size, "offset 4 riff_size mismatch");
    require(read_fourcc(bytes, 8U) == "WAVE", "offset 8 must be WAVE");
    require(read_fourcc(bytes, 12U) == "fmt ", "offset 12 must be fmt ");
    require(read_u32_le(bytes, 16U) == 16U, "offset 16 fmt chunk size must be 16");
    require(read_u16_le(bytes, 20U) == 0x0003U, "offset 20 format tag must be IEEE float (0x0003)");
    require(read_u16_le(bytes, 22U) == expected_channels, "offset 22 channel_count mismatch");
    require(read_u32_le(bytes, 24U) == expected_sample_rate, "offset 24 sample_rate mismatch");
    require(read_u32_le(bytes, 28U) == byte_rate, "offset 28 byte_rate mismatch");
    require(read_u16_le(bytes, 32U) == static_cast<std::uint16_t>(block_align), "offset 32 block_align mismatch");
    require(read_u16_le(bytes, 34U) == 32U, "offset 34 bits_per_sample must be 32");
    require(read_fourcc(bytes, 36U) == "fact", "offset 36 must be fact");
    require(read_u32_le(bytes, 40U) == 4U, "offset 40 fact chunk size must be 4");
    require(read_u32_le(bytes, 44U) == expected_frames, "offset 44 fact dwSampleLength mismatch");
    require(read_fourcc(bytes, 48U) == "data", "offset 48 must be data");
    require(read_u32_le(bytes, 52U) == data_bytes, "offset 52 data_size mismatch");
}

void test_exact_header_and_bit_pattern_payload(const std::filesystem::path& root) {
    const std::filesystem::path out = root / "bit_patterns.wav";
    const std::vector<float> samples = {
        0.0F,
        -0.0F,
        1.0F,
        -1.0F,
        0.5F,
        -0.375F,
        std::bit_cast<float>(0x3F9DF3B6U), // ~1.234F exact bit pattern
        std::bit_cast<float>(0xBF010203U), // sensitive negative pattern
    };

    auto opened = kestrel::WavFloat32StreamWriter::open(out, 48000U, 2U, 4U);
    require(opened.ok(), "open failed");
    require(opened.writer->max_block_frames() == 4U, "max_block_frames mismatch");
    require(opened.writer->staging_capacity_bytes() == 4U * 2U * 4U, "staging_capacity_bytes mismatch");

    const auto append_res = opened.writer->append_interleaved_block(samples);
    require(append_res.ok() && append_res.frames_written == 4U, "append failed");
    require(opened.writer->frames_written() == 4U, "frames_written mismatch");

    const auto fin_res = opened.writer->finalize();
    require(fin_res.ok() && fin_res.frames_written == 4U, "finalize failed");

    // Repeated finalize returns AlreadyFinalized.
    require(
        opened.writer->finalize().error.code == kestrel::WavWriteErrorCode::AlreadyFinalized,
        "second finalize must return AlreadyFinalized");
    require(
        opened.writer->append_interleaved_block({}).error.code == kestrel::WavWriteErrorCode::AlreadyFinalized,
        "append after finalize must return AlreadyFinalized");

    const auto bytes = read_all_bytes(out);
    verify_header_56(bytes, 48000U, 2U, 4U);

    for (std::size_t i = 0U; i < samples.size(); ++i) {
        const std::uint32_t expected_bits = std::bit_cast<std::uint32_t>(samples[i]);
        const std::uint32_t actual_bits = read_u32_le(bytes, 56U + i * 4U);
        require(actual_bits == expected_bits, "IEEE-754 binary32 LE bit pattern mismatch");
    }

    // Round-trip verify with KSE-002 WAV reader.
    const auto decoded = kestrel::decode_wav_file(out);
    require(decoded.ok(), "KSE-002 decode_wav_file round-trip failed");
    require(decoded.metadata->format == kestrel::WavSampleFormat::Float32, "expected Float32 format");
    require(decoded.metadata->sample_rate == 48000U, "round-trip sample_rate mismatch");
    require(decoded.metadata->channel_count == 2U, "round-trip channel_count mismatch");
    require(decoded.metadata->frame_count == 4U, "round-trip frame_count mismatch");
    for (std::size_t f = 0U; f < 4U; ++f) {
        require(
            std::bit_cast<std::uint32_t>(decoded.buffer->sample(0U, f)) ==
                std::bit_cast<std::uint32_t>(samples[f * 2U]),
            "round-trip L sample bit mismatch");
        require(
            std::bit_cast<std::uint32_t>(decoded.buffer->sample(1U, f)) ==
                std::bit_cast<std::uint32_t>(samples[f * 2U + 1U]),
            "round-trip R sample bit mismatch");
    }
}

void test_empty_output_and_mono_round_trip(const std::filesystem::path& root) {
    const std::filesystem::path empty_path = root / "empty.wav";
    auto opened_empty = kestrel::WavFloat32StreamWriter::open(empty_path, 44100U, 1U, 16U);
    require(opened_empty.ok(), "open empty failed");
    require(opened_empty.writer->staging_capacity_bytes() == 16U * 1U * 4U, "mono staging bytes mismatch");
    // Empty append is valid no-op.
    require(opened_empty.writer->append_interleaved_block({}).ok(), "empty append must succeed");
    require(opened_empty.writer->finalize().ok(), "finalize empty failed");
    const auto empty_bytes = read_all_bytes(empty_path);
    verify_header_56(empty_bytes, 44100U, 1U, 0U);

    // Mono convenience API round-trip.
    kestrel::AudioBuffer mono_buf(1U, 5U);
    const std::vector<float> vals = {-0.8F, -0.25F, 0.0F, 0.333F, 0.9F};
    for (std::size_t i = 0U; i < vals.size(); ++i) {
        mono_buf.set_sample(0U, i, vals[i]);
    }
    const std::filesystem::path mono_path = root / "mono.wav";
    const auto wr = kestrel::write_wav_float32_file(mono_path, mono_buf, 48000U);
    require(wr.ok() && wr.frames_written == 5U, "write_wav_float32_file mono failed");
    verify_header_56(read_all_bytes(mono_path), 48000U, 1U, 5U);

    const auto decoded = kestrel::decode_wav_file(mono_path);
    require(decoded.ok(), "mono round-trip decode failed");
    for (std::size_t i = 0U; i < vals.size(); ++i) {
        require(
            std::bit_cast<std::uint32_t>(decoded.buffer->sample(0U, i)) ==
                std::bit_cast<std::uint32_t>(vals[i]),
            "mono round-trip bit mismatch");
    }
}

void test_partition_invariance(const std::filesystem::path& root) {
    // Write 10 stereo frames in one block vs [1, 3, 0, 2, 4] blocks -> byte-identical.
    std::vector<float> stereo(20U);
    for (std::size_t i = 0U; i < stereo.size(); ++i) {
        stereo[i] = static_cast<float>(i) * 0.05F - 0.5F;
    }

    const std::filesystem::path p_single = root / "single.wav";
    auto w1 = kestrel::WavFloat32StreamWriter::open(p_single, 48000U, 2U, 10U);
    require(w1.ok(), "open single failed");
    require(w1.writer->append_interleaved_block(stereo).ok(), "append single failed");
    require(w1.writer->finalize().ok(), "finalize single failed");

    const std::filesystem::path p_part = root / "part.wav";
    auto w2 = kestrel::WavFloat32StreamWriter::open(p_part, 48000U, 2U, 4U);
    require(w2.ok(), "open part failed");
    const std::span<const float> all(stereo);
    const std::size_t splits[] = {1U, 3U, 0U, 2U, 4U};
    std::size_t pos = 0U;
    for (const std::size_t frames : splits) {
        require(
            w2.writer->append_interleaved_block(all.subspan(pos * 2U, frames * 2U)).ok(),
            "partitioned append failed");
        pos += frames;
    }
    require(w2.writer->finalize().ok(), "finalize part failed");

    require(read_all_bytes(p_single) == read_all_bytes(p_part), "partitioned output must be byte-identical");
}

void test_validation_errors(const std::filesystem::path& root) {
    const std::filesystem::path p = root / "valid.wav";
    require(
        kestrel::WavFloat32StreamWriter::open("", 48000U, 2U, 16U).error.code ==
            kestrel::WavWriteErrorCode::IoError,
        "empty path must fail with IoError");
    require(
        kestrel::WavFloat32StreamWriter::open(p, 48000U, 0U, 16U).error.code ==
            kestrel::WavWriteErrorCode::InvalidBuffer,
        "0 channels must fail");
    require(
        kestrel::WavFloat32StreamWriter::open(p, 48000U, 3U, 16U).error.code ==
            kestrel::WavWriteErrorCode::InvalidBuffer,
        "3 channels must fail");
    require(
        kestrel::WavFloat32StreamWriter::open(p, 0U, 2U, 16U).error.code ==
            kestrel::WavWriteErrorCode::InvalidBuffer,
        "0 sample_rate must fail");
    require(
        kestrel::WavFloat32StreamWriter::open(p, 0x80000000U, 2U, 16U).error.code ==
            kestrel::WavWriteErrorCode::InvalidBuffer,
        "overflowing byte_rate must fail");
    require(
        kestrel::WavFloat32StreamWriter::open(p, 48000U, 2U, 0U).error.code ==
            kestrel::WavWriteErrorCode::InvalidBuffer,
        "0 max_block_frames must fail");
    require(
        kestrel::WavFloat32StreamWriter::open(
            p, 48000U, 2U, kestrel::kMaxWavStreamBlockFrames + 1U).error.code ==
            kestrel::WavWriteErrorCode::InvalidBuffer,
        "over-limit max_block_frames must fail");

    // Non-existent parent directory -> open fails cleanly with IoError.
    const std::filesystem::path bad_dir = root / "missing_dir" / "out.wav";
    require(
        kestrel::WavFloat32StreamWriter::open(bad_dir, 48000U, 2U, 16U).error.code ==
            kestrel::WavWriteErrorCode::IoError,
        "missing directory must fail with IoError");

    // R1: Failed open against an existing empty directory must NOT delete the directory.
    const std::filesystem::path existing_dir = root / "existing_dir";
    std::filesystem::create_directories(existing_dir);
    require(
        kestrel::WavFloat32StreamWriter::open(existing_dir, 48000U, 2U, 16U).error.code ==
            kestrel::WavWriteErrorCode::IoError,
        "opening existing directory as WAV file must fail with IoError");
    require(
        std::filesystem::exists(existing_dir) && std::filesystem::is_directory(existing_dir),
        "failed open must not delete existing directory");

    // R2: Misaligned sample count aborts and removes partial file.
    const std::filesystem::path misalign_path = root / "misaligned.wav";
    auto opened_mis = kestrel::WavFloat32StreamWriter::open(misalign_path, 48000U, 2U, 2U);
    require(opened_mis.ok(), "open misaligned failed");
    const float odd[3] = {0.0F, 1.0F, 2.0F};
    require(
        opened_mis.writer->append_interleaved_block(odd).error.code ==
            kestrel::WavWriteErrorCode::InvalidBuffer,
        "misaligned interleaved count must fail with InvalidBuffer");
    require(!std::filesystem::exists(misalign_path), "misaligned append must remove partial file");
    require(
        opened_mis.writer->append_interleaved_block({}).error.code ==
            kestrel::WavWriteErrorCode::IoError,
        "append after misaligned abort must fail safely");
    require(
        opened_mis.writer->finalize().error.code == kestrel::WavWriteErrorCode::IoError,
        "finalize after misaligned abort must fail safely");

    // R2: Over-limit block aborts and removes partial file.
    const std::filesystem::path overlimit_path = root / "overlimit.wav";
    auto opened_ovr = kestrel::WavFloat32StreamWriter::open(overlimit_path, 48000U, 2U, 2U);
    require(opened_ovr.ok(), "open overlimit failed");
    const float too_big[6] = {0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F};
    require(
        opened_ovr.writer->append_interleaved_block(too_big).error.code ==
            kestrel::WavWriteErrorCode::InvalidBuffer,
        "over-limit block must fail with InvalidBuffer");
    require(!std::filesystem::exists(overlimit_path), "over-limit append must remove partial file");
    require(
        opened_ovr.writer->append_interleaved_block({}).error.code ==
            kestrel::WavWriteErrorCode::IoError,
        "append after over-limit abort must fail safely");
    require(
        opened_ovr.writer->finalize().error.code == kestrel::WavWriteErrorCode::IoError,
        "finalize after over-limit abort must fail safely");
}

void test_riff_boundary_arithmetic() {
    constexpr std::uint64_t kMaxU32 = std::numeric_limits<std::uint32_t>::max();
    std::uint64_t total_frames = 0U;
    std::uint64_t data_bytes = 0U;

    // Stereo: 48 + (frames * 8) <= UINT32_MAX => max frames = (4294967295 - 48) / 8 = 536870905
    constexpr std::uint64_t kMaxStereoFrames = (kMaxU32 - 48ULL) / 8ULL;
    require(
        kestrel::detail::check_wav_riff_bounds(kMaxStereoFrames, 0U, 2U, total_frames, data_bytes),
        "exact max stereo frames must pass");
    require(total_frames == kMaxStereoFrames && data_bytes == kMaxStereoFrames * 8ULL,
            "stereo max output values mismatch");
    require(
        !kestrel::detail::check_wav_riff_bounds(kMaxStereoFrames, 1U, 2U, total_frames, data_bytes),
        "max stereo frames + 1 must fail");

    // Mono: 48 + (frames * 4) <= UINT32_MAX => max frames = (4294967295 - 48) / 4 = 1073741811
    constexpr std::uint64_t kMaxMonoFrames = (kMaxU32 - 48ULL) / 4ULL;
    require(
        kestrel::detail::check_wav_riff_bounds(kMaxMonoFrames, 0U, 1U, total_frames, data_bytes),
        "exact max mono frames must pass");
    require(
        !kestrel::detail::check_wav_riff_bounds(kMaxMonoFrames, 1U, 1U, total_frames, data_bytes),
        "max mono frames + 1 must fail");

    // Overflowing uint64_t addition must fail cleanly.
    require(
        !kestrel::detail::check_wav_riff_bounds(
            std::numeric_limits<std::uint64_t>::max(), 1U, 2U, total_frames, data_bytes),
        "uint64 overflow must fail");
    require(
        !kestrel::detail::check_wav_riff_bounds(0U, 1U, 3U, total_frames, data_bytes),
        "invalid channel count must fail");
}

void test_cleanup_abort_and_moves(const std::filesystem::path& root) {
    // 1. Destructor removes unfinalized partial file.
    const std::filesystem::path dtor_path = root / "dtor_cleanup.wav";
    {
        auto opened = kestrel::WavFloat32StreamWriter::open(dtor_path, 48000U, 2U, 4U);
        require(opened.ok(), "open dtor_cleanup failed");
        require(std::filesystem::exists(dtor_path), "file should exist while open");
        const float sample[2] = {0.1F, -0.1F};
        require(opened.writer->append_interleaved_block(sample).ok(), "append dtor_cleanup failed");
    }
    require(!std::filesystem::exists(dtor_path), "unfinalized writer destructor must remove partial file");

    // 2. Explicit abort is safe and idempotent.
    const std::filesystem::path abort_path = root / "abort_cleanup.wav";
    auto aborted = kestrel::WavFloat32StreamWriter::open(abort_path, 48000U, 2U, 4U);
    require(aborted.ok(), "open abort_cleanup failed");
    aborted.writer->abort_and_remove();
    aborted.writer->abort_and_remove(); // idempotent
    require(!std::filesystem::exists(abort_path), "aborted file must be removed");
    require(
        aborted.writer->append_interleaved_block({}).error.code == kestrel::WavWriteErrorCode::IoError,
        "append after abort must fail with IoError");

    // 3. Move construction & move assignment ownership safety.
    const std::filesystem::path move_src_path = root / "move_src.wav";
    const std::filesystem::path move_dst_path = root / "move_dst.wav";
    auto dst = kestrel::WavFloat32StreamWriter::open(move_dst_path, 48000U, 2U, 4U);
    auto src = kestrel::WavFloat32StreamWriter::open(move_src_path, 48000U, 2U, 4U);
    require(dst.ok() && src.ok(), "open move test files failed");

    kestrel::WavFloat32StreamWriter moved_ctor(std::move(*src.writer));
    require(std::filesystem::exists(move_src_path), "move-construct must preserve live file");
    const float block[2] = {0.25F, -0.25F};
    require(moved_ctor.append_interleaved_block(block).ok(), "append to moved-constructed writer failed");

    // Move-assign into populated destination: destination partial file must be cleaned up.
    *dst.writer = std::move(moved_ctor);
    require(!std::filesystem::exists(move_dst_path), "replaced unfinalized destination file must be removed");
    require(std::filesystem::exists(move_src_path), "moved-in source file must remain alive");

    // Self-move safety.
    auto& self_ref = *dst.writer;
    self_ref = std::move(*dst.writer);
    require(dst.writer->finalize().ok(), "finalize after self-move failed");
    verify_header_56(read_all_bytes(move_src_path), 48000U, 2U, 1U);
}

void test_convenience_multi_block(const std::filesystem::path& root) {
    // Larger than kMaxWavStreamBlockFrames (4096) to exercise multi-block chunking.
    constexpr std::size_t kFrames = kestrel::kMaxWavStreamBlockFrames + 123U;
    kestrel::AudioBuffer buf(2U, kFrames);
    for (std::size_t f = 0U; f < kFrames; ++f) {
        buf.set_sample(0U, f, static_cast<float>(f % 97U) * 0.01F);
        buf.set_sample(1U, f, -static_cast<float>(f % 53U) * 0.01F);
    }

    const std::filesystem::path out = root / "multi_block.wav";
    const auto wr = kestrel::write_wav_float32_file(out, buf, 48000U);
    require(wr.ok() && wr.frames_written == kFrames, "multi-block write failed");
    verify_header_56(read_all_bytes(out), 48000U, 2U, static_cast<std::uint32_t>(kFrames));

    const auto decoded = kestrel::decode_wav_file(out);
    require(decoded.ok(), "multi-block round-trip decode failed");
    require(decoded.metadata->frame_count == kFrames, "multi-block frame_count mismatch");
    require(
        std::bit_cast<std::uint32_t>(decoded.buffer->sample(0U, kFrames - 1U)) ==
            std::bit_cast<std::uint32_t>(buf.sample(0U, kFrames - 1U)),
        "multi-block last L sample mismatch");
    require(
        std::bit_cast<std::uint32_t>(decoded.buffer->sample(1U, kFrames - 1U)) ==
            std::bit_cast<std::uint32_t>(buf.sample(1U, kFrames - 1U)),
        "multi-block last R sample mismatch");
}

void test_allocation_failure_handling(const std::filesystem::path& root) {
    // Allow up to +64 B for STL over-aligned big-allocation header padding (e.g. MSVC +39 B).
    constexpr std::size_t kStlPadSlack = 64U;

    // R3: Staging allocation failure (32,768 B) inside open() returns IoError with no further allocs.
    const std::filesystem::path open_fail_path = root / "alloc_fail_open.wav";
    {
        constexpr std::size_t kStagingBytes = kestrel::kMaxWavStreamBlockFrames * 2U * 4U; // 32,768 B
        ScopedFailAlloc fail(kStagingBytes, kStagingBytes + kStlPadSlack, /*keep_failing_after_trigger=*/true);
        const auto res = kestrel::WavFloat32StreamWriter::open(
            open_fail_path, 48000U, 2U, kestrel::kMaxWavStreamBlockFrames);
        require(fail.triggered(), "staging allocation failure must have triggered");
        require(!res.ok(), "open() must fail cleanly when staging allocation throws bad_alloc");
        require(res.error.code == kestrel::WavWriteErrorCode::IoError,
                "expected IoError on staging allocation failure");
    }
    require(!std::filesystem::exists(open_fail_path),
            "staging allocation failure must not create a partial output file");

    // R3-A: Convenience block allocation failure (16,384 B) while 32,768 B staging succeeds,
    // with persistent failure afterward verifying fallback error construction does not allocate.
    const std::filesystem::path conv_fail_path = root / "alloc_fail_conv.wav";
    kestrel::AudioBuffer buf(2U, 2048U);
    {
        constexpr std::size_t kConvenienceBlockBytes = 2048U * 2U * 4U; // 16,384 B
        ScopedFailAlloc fail(kConvenienceBlockBytes, kConvenienceBlockBytes + kStlPadSlack, /*keep_failing_after_trigger=*/true);
        const auto wr = kestrel::write_wav_float32_file(conv_fail_path, buf, 48000U);
        require(fail.triggered(), "16,384 B convenience block allocation failure must have triggered");
        require(!wr.ok(), "write_wav_float32_file() must fail cleanly on block bad_alloc");
        require(wr.error.code == kestrel::WavWriteErrorCode::IoError,
                "expected IoError on convenience block allocation failure");
    }
    require(!std::filesystem::exists(conv_fail_path),
            "convenience block allocation failure must remove partial file");

    // R3-B: Path-copy allocation failure inside open() returns IoError with no further allocs.
    // Use max_block_frames=1 (8 B staging) and a 1,024-char path so only writer.path_ = path matches [512, 8192].
    const std::filesystem::path long_path = root / std::string(1024U, 'p');
    {
        ScopedFailAlloc fail(512U, 8192U, /*keep_failing_after_trigger=*/true);
        const auto res = kestrel::WavFloat32StreamWriter::open(long_path, 48000U, 2U, 1U);
        require(fail.triggered(), "path-copy allocation failure must have triggered");
        require(!res.ok(), "open() must fail cleanly when path copy throws bad_alloc");
        require(res.error.code == kestrel::WavWriteErrorCode::IoError,
                "expected IoError on path-copy allocation failure");
    }
    std::error_code exists_ec;
    require(!std::filesystem::exists(long_path, exists_ec),
            "path-copy allocation failure must not create a partial output file");
}

} // namespace

int main() {
    try {
        TempDir tmp("kestrel-wav-writer-tests");
        test_exact_header_and_bit_pattern_payload(tmp.path);
        test_empty_output_and_mono_round_trip(tmp.path);
        test_partition_invariance(tmp.path);
        test_validation_errors(tmp.path);
        test_riff_boundary_arithmetic();
        test_cleanup_abort_and_moves(tmp.path);
        test_convenience_multi_block(tmp.path);
        test_allocation_failure_handling(tmp.path);
        std::cout << "kestrel_wav_writer_tests: all tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_wav_writer_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}
