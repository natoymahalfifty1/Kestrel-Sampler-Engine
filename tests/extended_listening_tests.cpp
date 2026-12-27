#include "kestrel/audio_analysis.hpp"
#include "kestrel/audio_buffer.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/midi_scheduler.hpp"
#include "kestrel/offline_renderer.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/sample_bank.hpp"
static kestrel::GlobalAudioMemoryBudget& kse_test_budget() { static kestrel::GlobalAudioMemoryBudget b; return b; }
#include "kestrel/wav_reader.hpp"
#include "kestrel/wav_writer.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr std::uint32_t kSampleRate = 48000U;
constexpr std::uint16_t kChannels = 2U;

void require(const bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require_near(
    const double actual,
    const double expected,
    const double tol,
    const char* message) {
    if (!(std::fabs(actual - expected) <= tol)) {
        throw std::runtime_error(
            std::string(message) + " (actual=" + std::to_string(actual) +
            ", expected=" + std::to_string(expected) + ")");
    }
}

// Compact dependency-free FIPS 180-4 SHA-256 implementation.
std::string sha256_hex(const std::vector<std::uint8_t>& data) {
    static constexpr std::array<std::uint32_t, 64> k = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
    };

    auto rotr = [](const std::uint32_t x, const std::uint32_t n) noexcept -> std::uint32_t {
        return (x >> n) | (x << (32U - n));
    };

    std::vector<std::uint8_t> msg = data;
    const std::uint64_t bit_len = static_cast<std::uint64_t>(data.size()) * 8ULL;
    msg.push_back(0x80U);
    while ((msg.size() % 64U) != 56U) {
        msg.push_back(0x00U);
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        msg.push_back(static_cast<std::uint8_t>((bit_len >> shift) & 0xFFULL));
    }

    std::array<std::uint32_t, 8> h = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };

    for (std::size_t off = 0U; off < msg.size(); off += 64U) {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0U; i < 16U; ++i) {
            w[i] = (static_cast<std::uint32_t>(msg[off + i * 4U]) << 24U) |
                   (static_cast<std::uint32_t>(msg[off + i * 4U + 1U]) << 16U) |
                   (static_cast<std::uint32_t>(msg[off + i * 4U + 2U]) << 8U) |
                   static_cast<std::uint32_t>(msg[off + i * 4U + 3U]);
        }
        for (std::size_t i = 16U; i < 64U; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15U], 7U) ^ rotr(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
            const std::uint32_t s1 = rotr(w[i - 2U], 17U) ^ rotr(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
            w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
        }

        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        std::uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (std::size_t i = 0U; i < 64U; ++i) {
            const std::uint32_t S1 = rotr(e, 6U) ^ rotr(e, 11U) ^ rotr(e, 25U);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
            const std::uint32_t S0 = rotr(a, 2U) ^ rotr(a, 13U) ^ rotr(a, 22U);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (const std::uint32_t v : h) {
        oss << std::setw(8) << v;
    }
    return oss.str();
}

std::vector<std::uint8_t> read_all_bytes(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    require(ifs.good(), "failed to open file for reading");
    const std::streamsize sz = ifs.tellg();
    require(sz >= 0, "tellg failed");
    std::vector<std::uint8_t> out(static_cast<std::size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!out.empty()) {
        ifs.read(reinterpret_cast<char*>(out.data()), sz);
        require(ifs.good(), "failed to read file bytes");
    }
    return out;
}

void write_text_file(const std::filesystem::path& path, const std::string& text) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    require(ofs.good(), "failed to open text file for writing");
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    require(ofs.good(), "failed to write text file");
}

struct TempDir final {
    std::filesystem::path path;
    bool keep{false};

    TempDir(const std::filesystem::path& p, const bool keep_dir)
        : path(p), keep(keep_dir) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        if (!keep) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
};

void write_mono_sine_fixture(
    const std::filesystem::path& path,
    const std::size_t period_frames,
    const double amplitude) {
    kestrel::AudioBuffer buf(1U, period_frames);
    for (std::size_t n = 0U; n < period_frames; ++n) {
        const double sample =
            amplitude * std::sin(2.0 * std::numbers::pi * static_cast<double>(n) / static_cast<double>(period_frames));
        buf.set_sample(0U, n, static_cast<float>(sample));
    }
    const auto wr = kestrel::write_wav_float32_file(path, buf, kSampleRate);
    require(wr.ok(), "failed to write synthetic sine fixture WAV");
}

kestrel::InstrumentManifest make_manifest(
    const std::string& id,
    std::vector<kestrel::GroupDefinition> groups,
    std::vector<kestrel::ZoneDefinition> zones) {
    kestrel::InstrumentManifest m;
    m.schema_version = 1U;
    m.instrument.id = id;
    m.groups = std::move(groups);
    m.zones = std::move(zones);
    return m;
}

kestrel::GroupDefinition make_group(
    const std::string& id,
    const kestrel::ArticulationType art = kestrel::ArticulationType::Normal) {
    kestrel::GroupDefinition g;
    g.id = id;
    g.name = id;
    g.articulation = art;
    g.gain_db = 0.0F;
    g.pan = 0.0F;
    return g;
}

kestrel::ZoneDefinition make_looped_zone(
    const std::string& id,
    const std::string& group_id,
    const std::string& sample_path,
    const std::uint8_t key,
    const std::size_t loop_end_frame,
    const std::uint8_t vel_low = 1U,
    const std::uint8_t vel_high = 127U) {
    kestrel::ZoneDefinition z;
    z.id = id;
    z.group_id = group_id;
    z.sample_path = sample_path;
    z.key_low = key;
    z.key_high = key;
    z.root_key = key;
    z.velocity_low = vel_low;
    z.velocity_high = vel_high;
    z.pan = 0.0F;
    z.loop.enabled = true;
    z.loop.start_frame = 0U;
    z.loop.end_frame = loop_end_frame;
    return z;
}

kestrel::MidiEvent ev_note_on(
    const std::uint64_t frame_tick,
    const std::uint64_t seq,
    const std::uint8_t key,
    const std::uint8_t vel) {
    return kestrel::MidiEvent{frame_tick, 0U, seq, kestrel::MidiEventType::NoteOn, 0U, key, vel};
}

kestrel::MidiEvent ev_note_off(
    const std::uint64_t frame_tick,
    const std::uint64_t seq,
    const std::uint8_t key) {
    return kestrel::MidiEvent{frame_tick, 0U, seq, kestrel::MidiEventType::NoteOff, 0U, key, 0U};
}

kestrel::MidiEvent ev_cc64(
    const std::uint64_t frame_tick,
    const std::uint64_t seq,
    const std::uint8_t val) {
    return kestrel::MidiEvent{frame_tick, 0U, seq, kestrel::MidiEventType::SustainPedal, 0U, 64U, val};
}

kestrel::MidiSequence make_midi_1fpt(
    const std::uint64_t end_frame_tick,
    std::vector<kestrel::MidiEvent> events) {
    // ppqn=480, tempo=10,000 us => 48000 * 10000 / (1e6 * 480) = 1 frame/tick exact.
    kestrel::MidiSequence seq;
    seq.ppqn = 480U;
    seq.end_tick = end_frame_tick;
    seq.tempo_events = {kestrel::MidiTempoEvent{0U, 10000U}};
    seq.events = std::move(events);
    return seq;
}

void assert_bit_exact_buffer(
    const kestrel::AudioBuffer& a,
    const kestrel::AudioBuffer& b,
    const char* label) {
    require(a.channel_count() == b.channel_count() && a.frame_count() == b.frame_count(), label);
    for (std::size_t ch = 0U; ch < a.channel_count(); ++ch) {
        for (std::size_t f = 0U; f < a.frame_count(); ++f) {
            require(
                std::bit_cast<std::uint32_t>(a.sample(ch, f)) ==
                    std::bit_cast<std::uint32_t>(b.sample(ch, f)),
                label);
        }
    }
}

kestrel::AudioBuffer apply_uniform_gain(const kestrel::AudioBuffer& src, const double gain_db) {
    const float lin = static_cast<float>(std::pow(10.0, gain_db / 20.0));
    kestrel::AudioBuffer dst(src.channel_count(), src.frame_count());
    for (std::size_t ch = 0U; ch < src.channel_count(); ++ch) {
        for (std::size_t f = 0U; f < src.frame_count(); ++f) {
            dst.set_sample(ch, f, src.sample(ch, f) * lin);
        }
    }
    return dst;
}

double peak_abs_range(const kestrel::AudioBuffer& buf, const std::size_t ch, const std::size_t begin, const std::size_t end) {
    double peak = 0.0;
    for (std::size_t f = begin; f < end; ++f) {
        peak = std::max(peak, static_cast<double>(std::fabs(buf.sample(ch, f))));
    }
    return peak;
}

struct ExtendedEntry final {
    std::string filename;
    std::string pair_id;
    std::string case_id;
    std::string mode;
    double applied_gain_db{0.0};
    std::uint32_t sample_rate{kSampleRate};
    std::uint16_t channel_count{kChannels};
    std::string sample_format{"IEEE_FLOAT32"};
    std::uint64_t frame_count{0U};
    double duration_seconds{0.0};
    std::string sha256;
    std::string safety_note;
    kestrel::RenderAnalysisReport analysis{};
};

struct RenderedExtended final {
    kestrel::AudioBuffer buffer;
    kestrel::RenderReport render_report{};
    kestrel::RenderAnalysisReport analysis{};
    ExtendedEntry entry{};
};

RenderedExtended render_and_verify_extended(
    const std::filesystem::path& out_dir,
    const std::string& filename,
    const std::string& pair_id,
    const std::string& case_id,
    const std::string& mode,
    const kestrel::InstrumentManifest& manifest,
    const kestrel::SampleBank& bank,
    const kestrel::MidiSequence& midi,
    const kestrel::OfflineRenderConfig& cfg,
    const std::uint64_t expected_frames,
    const std::string& safety_note = "") {
    const auto buf_res = kestrel::render_midi_to_buffer(manifest, bank, midi, cfg);
    require(buf_res.ok(), ("buffer render failed for " + filename).c_str());
    require(buf_res.report->rendered_frames == expected_frames, ("frame count mismatch for " + filename).c_str());

    const std::filesystem::path wav_path = out_dir / filename;
    const auto file_res = kestrel::render_midi_to_wav_file(manifest, bank, midi, wav_path, cfg);
    require(file_res.ok(), ("file render failed for " + filename).c_str());
    require(file_res.report->rendered_frames == expected_frames, ("file frame count mismatch for " + filename).c_str());

    const auto decoded = kestrel::decode_wav_file(wav_path);
    require(decoded.ok(), ("WAV round-trip decode failed for " + filename).c_str());
    require(decoded.metadata->format == kestrel::WavSampleFormat::Float32, "expected IEEE float32 WAV");
    require(decoded.metadata->sample_rate == kSampleRate, "expected 48 kHz WAV");
    require(decoded.metadata->channel_count == kChannels, "expected stereo WAV");
    require(decoded.metadata->frame_count == expected_frames, "decoded frame count mismatch");
    assert_bit_exact_buffer(*buf_res.buffer, *decoded.buffer, ("WAV round-trip mismatch for " + filename).c_str());

    const auto analysis = kestrel::analyze_audio_buffer(*buf_res.buffer, kSampleRate);
    require(analysis.valid, ("analysis invalid for " + filename).c_str());
    require(analysis.frame_count == expected_frames, "analysis frame_count mismatch");
    require(analysis.combined.clipped_sample_count == buf_res.report->clipped_sample_count,
            "analysis clipped count must match RenderReport");

    RenderedExtended out;
    out.buffer = *buf_res.buffer;
    out.render_report = *buf_res.report;
    out.analysis = analysis;
    out.entry.filename = filename;
    out.entry.pair_id = pair_id;
    out.entry.case_id = case_id;
    out.entry.mode = mode;
    out.entry.applied_gain_db = 0.0;
    out.entry.sample_rate = kSampleRate;
    out.entry.channel_count = kChannels;
    out.entry.sample_format = "IEEE_FLOAT32";
    out.entry.frame_count = expected_frames;
    out.entry.duration_seconds = static_cast<double>(expected_frames) / static_cast<double>(kSampleRate);
    out.entry.sha256 = sha256_hex(read_all_bytes(wav_path));
    out.entry.safety_note = safety_note;
    out.entry.analysis = analysis;
    return out;
}

ExtendedEntry emit_matched_copy(
    const std::filesystem::path& out_dir,
    const RenderedExtended& src,
    const std::string& filename,
    const std::string& pair_id,
    const double gain_db,
    const double target_rms_dbfs) {
    const kestrel::AudioBuffer norm = apply_uniform_gain(src.buffer, gain_db);
    const std::filesystem::path wav_path = out_dir / filename;
    const auto wr = kestrel::write_wav_float32_file(wav_path, norm, kSampleRate);
    require(wr.ok(), ("failed writing matched WAV " + filename).c_str());

    const auto decoded = kestrel::decode_wav_file(wav_path);
    require(decoded.ok(), ("decoded matched WAV failed for " + filename).c_str());
    require(decoded.metadata->format == kestrel::WavSampleFormat::Float32, "matched WAV must be float32");
    require(decoded.metadata->sample_rate == kSampleRate, "matched WAV must be 48 kHz");
    require(decoded.metadata->channel_count == kChannels, "matched WAV must be stereo");
    require(decoded.metadata->frame_count == src.entry.frame_count, "matched WAV frame count mismatch");
    assert_bit_exact_buffer(norm, *decoded.buffer, ("matched WAV round-trip mismatch for " + filename).c_str());

    const auto analysis = kestrel::analyze_audio_buffer(norm, kSampleRate);
    require(analysis.valid, "matched analysis invalid");
    require(analysis.combined.peak_dbfs <= -1.0F + 0.05F, "matched copy exceeded -1 dBFS ceiling");
    require_near(analysis.combined.rms_dbfs, target_rms_dbfs, 0.05, "matched RMS mismatch");

    ExtendedEntry e;
    e.filename = filename;
    e.pair_id = pair_id;
    e.case_id = src.entry.case_id;
    e.mode = "matched_loudness";
    e.applied_gain_db = gain_db;
    e.sample_rate = kSampleRate;
    e.channel_count = kChannels;
    e.sample_format = "IEEE_FLOAT32";
    e.frame_count = src.entry.frame_count;
    e.duration_seconds = src.entry.duration_seconds;
    e.sha256 = sha256_hex(read_all_bytes(wav_path));
    e.analysis = analysis;
    return e;
}

void emit_matched_pair(
    const std::filesystem::path& out_dir,
    const RenderedExtended& a,
    const std::string& name_a,
    const RenderedExtended& b,
    const std::string& name_b,
    const std::string& pair_id,
    std::vector<ExtendedEntry>& entries) {
    double target_rms_dbfs = -18.0;
    double gain_a = target_rms_dbfs - static_cast<double>(a.analysis.combined.rms_dbfs);
    double gain_b = target_rms_dbfs - static_cast<double>(b.analysis.combined.rms_dbfs);

    const double peak_a = static_cast<double>(a.analysis.combined.peak_dbfs) + gain_a;
    const double peak_b = static_cast<double>(b.analysis.combined.peak_dbfs) + gain_b;
    const double max_peak = std::max(peak_a, peak_b);
    if (max_peak > -1.0) {
        const double drop = max_peak - (-1.0);
        target_rms_dbfs -= drop;
        gain_a = target_rms_dbfs - static_cast<double>(a.analysis.combined.rms_dbfs);
        gain_b = target_rms_dbfs - static_cast<double>(b.analysis.combined.rms_dbfs);
    }

    entries.push_back(emit_matched_copy(out_dir, a, name_a, pair_id, gain_a, target_rms_dbfs));
    entries.push_back(emit_matched_copy(out_dir, b, name_b, pair_id, gain_b, target_rms_dbfs));
}

std::string build_manifest_json(const std::vector<ExtendedEntry>& entries) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(6);
    oss << "{\n";
    oss << "  \"schema_version\": 1,\n";
    oss << "  \"milestone\": \"KSE-005 IMP-011 Extended Listening Fixtures (Pair 3-Pair 7)\",\n";
    oss << "  \"purpose\": \"listening_only\",\n";
    oss << "  \"modifies_original_24_golden_wavs\": false,\n";
    oss << "  \"sample_rate\": 48000,\n";
    oss << "  \"channel_count\": 2,\n";
    oss << "  \"sample_format\": \"IEEE_FLOAT32\",\n";
    oss << "  \"wav_count\": " << entries.size() << ",\n";
    oss << "  \"files\": [\n";
    for (std::size_t i = 0U; i < entries.size(); ++i) {
        const ExtendedEntry& e = entries[i];
        oss << "    {\n";
        oss << "      \"filename\": \"" << e.filename << "\",\n";
        oss << "      \"pair_id\": \"" << e.pair_id << "\",\n";
        oss << "      \"case_id\": \"" << e.case_id << "\",\n";
        oss << "      \"mode\": \"" << e.mode << "\",\n";
        oss << "      \"applied_gain_db\": " << e.applied_gain_db << ",\n";
        oss << "      \"sample_rate\": " << e.sample_rate << ",\n";
        oss << "      \"channel_count\": " << e.channel_count << ",\n";
        oss << "      \"sample_format\": \"" << e.sample_format << "\",\n";
        oss << "      \"frame_count\": " << e.frame_count << ",\n";
        oss << "      \"duration_seconds\": " << e.duration_seconds << ",\n";
        oss << "      \"peak_dbfs\": " << e.analysis.combined.peak_dbfs << ",\n";
        oss << "      \"rms_dbfs\": " << e.analysis.combined.rms_dbfs << ",\n";
        oss << "      \"clipped_sample_count\": " << e.analysis.combined.clipped_sample_count << ",\n";
        oss << "      \"sha256\": \"" << e.sha256 << "\"";
        if (!e.safety_note.empty()) {
            oss << ",\n      \"safety_note\": \"" << e.safety_note << "\"\n";
        } else {
            oss << "\n";
        }
        oss << "    }" << (i + 1U < entries.size() ? "," : "") << "\n";
    }
    oss << "  ]\n}\n";
    return oss.str();
}

std::string build_listening_instructions_md(const std::vector<ExtendedEntry>& entries) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);
    oss << "# KSE-005 IMP-011 — Extended Listening Instructions (Pair 3–Pair 7)\n\n";
    oss << "**Purpose:** Listening-only extended renders (Pair 1 and Pair 2 were already accepted by the user and are unchanged).\n";
    oss << "**Integrity:** The original 24 golden WAV files under `original/` and `listening_normalized/` are **unmodified**.\n";
    oss << "**Format:** 48,000 Hz, Stereo, IEEE-754 float32 (`WAVE_FORMAT_IEEE_FLOAT`).\n\n";
    oss << "## Playback Safety Warning\n\n";
    oss << "- Keep OS/interface volume and headphones/speakers **fixed** across the session (dry playback only; no EQ, limiter, or normalization).\n";
    oss << "- **Pair 7 (`G10_voice_steal_hard_cut_extended.wav`)** intentionally peaks at **`+1.072 dBFS`** (`1.131371F` pre-steal float32 sum) with no clamping or limiting. "
           "Apply **at least `8 dB` of playback attenuation** (to provide approximately `6 dB` of digital headroom below `0 dBFS` full scale) at a conservative fixed volume before playing Pair 7.\n\n";
    oss << "## File Summary\n\n";
    oss << "| Pair | File | Mode | Gain (dB) | Duration (s) | Frames | Peak (dBFS) | RMS (dBFS) | Clipped |\n";
    oss << "|---|---|---|---:|---:|---:|---:|---:|---:|\n";
    for (const ExtendedEntry& e : entries) {
        oss << "| " << e.pair_id
            << " | `" << e.filename << "`"
            << " | " << e.mode
            << " | " << e.applied_gain_db
            << " | " << e.duration_seconds
            << " | " << e.frame_count
            << " | " << e.analysis.combined.peak_dbfs
            << " | " << e.analysis.combined.rms_dbfs
            << " | " << e.analysis.combined.clipped_sample_count
            << " |\n";
    }
    oss << "\n## What to Listen For\n\n";
    oss << "- **Pair 3 (`G05_velocity_layers_extended.wav`, 5.4 s):** Three 400 Hz notes with 0.2 s gaps — low (`0.0–1.6 s`, amp `0.20`), medium (`1.8–3.4 s`, amp `0.50`), high (`3.6–5.2 s`, amp `0.90`). Native 0 dB gain (no per-layer normalization).\n";
    oss << "- **Pair 4 (`G06_note_off_release_extended.wav` vs `G07_sustain_cc64_extended.wav`, 5.0 s each):**\n";
    oss << "  - `G06`: 400 Hz note held `0.0–1.5 s`, NoteOff at `1.5 s`, smooth `1.5 s` release tail `1.5–3.0 s`, silence `3.0–5.0 s`.\n";
    oss << "  - `G07`: 400 Hz note with CC64 ON, NoteOff at `1.5 s` **held** through `1.5–3.0 s`, CC64 OFF at `3.0 s`, `1.5 s` release tail `3.0–4.5 s`, silence `4.5–5.0 s`.\n";
    oss << "- **Pair 5 (`G09_eot_held_extended.wav` vs `G09_eot_deferred_extended.wav`, 4.5 s each — equivalence listening test):** Held and sustain-deferred EOT cases are **expected to sound identical**. Both play a 400 Hz Normal tone until EOT at `3.0 s`, then transition to a 600 Hz Release articulation fading over `3.0–4.5 s`. `G09_eot_deferred_extended.wav` receives NoteOff at `1.0 s` while CC64 is ON, proving sustain-deferred notes remain held until EOT and produce identical output to ordinary held notes.\n";
    oss << "- **Pair 6A (`G08_single_ref_matched_extended.wav` vs `G08_polyphony_chord_matched_extended.wav`, 4.0 s each):** Single 400 Hz tone vs 300/400/500 Hz 3-note chord, matched to `-18 dBFS` RMS (exact applied gain listed in table above).\n";
    oss << "- **Pair 6B (`G08_single_ref_native_extended.wav` vs `G08_polyphony_chord_native_extended.wav`, 4.0 s each):** Same 4.0 s single note vs chord at native `0.0 dB` gain — listen for the natural ~`+4.77 dB` loudness increase from 3-voice summation.\n";
    oss << "- **Pair 7 (`G10_voice_steal_hard_cut_extended.wav`, 4.0 s — 2-voice over-scale math fixture):** Two stacked 400 Hz voices (`+1.072 dBFS` intentional over-scale, no limiting/clamping; apply **at least `8 dB` playback attenuation**) on `0.0–2.0 s`. At `2.0 s`, `V1` (`400 Hz`) is hard-cut and `V3` (`600 Hz` inverted) enters — **note that the second `400 Hz` voice (`V2`) intentionally survives and keeps sounding throughout `2.0–4.0 s`** at `-4.948 dBFS`.\n";
    oss << "- **Pair 7 (`G10_voice_stealing_monophonic_cut_extended.wav`, 4.0 s — isolated hard-cut listening demo, listen here for the clear cut):** Configured with `max_voices = 1` (peak `-4.948 dBFS`, `0` clipped). Plays a single `400 Hz` note on `0.0–2.0 s`; at `2.0 s`, the incoming `600 Hz` note steals the only voice and **immediately terminates the `400 Hz` note with zero fade-out, zero crossfade, and zero residual `400 Hz`**. Native `0.0 dB` gain.\n";
    return oss.str();
}

} // namespace

int main() {
    try {
        std::filesystem::path out_dir;
        bool keep_out = false;
        std::string env_out;
#if defined(_WIN32)
        char* env_buf = nullptr;
        std::size_t env_len = 0U;
        if (_dupenv_s(&env_buf, &env_len, "KESTREL_EXTENDED_LISTENING_DIR") == 0 && env_buf != nullptr) {
            if (env_buf[0] != '\0') {
                env_out = env_buf;
            }
            std::free(env_buf);
        }
#else
        if (const char* env = std::getenv("KESTREL_EXTENDED_LISTENING_DIR"); env != nullptr && env[0] != '\0') {
            env_out = env;
        }
#endif
        if (!env_out.empty()) {
            out_dir = std::filesystem::path(env_out);
            keep_out = true;
        } else {
            out_dir = std::filesystem::temp_directory_path() / "kestrel-imp-011-extended-listening-tmp";
        }

        TempDir out_guard(out_dir, keep_out);
        TempDir fix_guard(std::filesystem::temp_directory_path() / "kestrel-imp-011-extended-fixtures", false);
        const std::filesystem::path fix = fix_guard.path;
        const double kSqrtHalf = std::sqrt(0.5);

        // Seamless integer-period synthetic sine fixtures at 48 kHz:
        //   300 Hz => 160 frames/cycle
        //   400 Hz => 120 frames/cycle
        //   500 Hz =>  96 frames/cycle
        //   600 Hz =>  80 frames/cycle
        write_mono_sine_fixture(fix / "s400_02.wav", 120U, 0.20);
        write_mono_sine_fixture(fix / "s400_05.wav", 120U, 0.50);
        write_mono_sine_fixture(fix / "s400_09.wav", 120U, 0.90);
        write_mono_sine_fixture(fix / "s400_08.wav", 120U, 0.80);
        write_mono_sine_fixture(fix / "s400_04.wav", 120U, 0.40);
        write_mono_sine_fixture(fix / "s300_04.wav", 160U, 0.40);
        write_mono_sine_fixture(fix / "s500_04.wav", 96U, 0.40);
        write_mono_sine_fixture(fix / "s600_m05.wav", 80U, -0.50);
        write_mono_sine_fixture(fix / "s600_m06.wav", 80U, -0.60);

        kestrel::OfflineRenderConfig base_cfg{};
        base_cfg.block_size = 64U;
        base_cfg.max_tail_frames = 0U;
        base_cfg.voice_config.sample_rate = static_cast<double>(kSampleRate);
        base_cfg.voice_config.max_voices = 8U;
        base_cfg.voice_config.default_envelope = {.attack_ms = 5.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 20.0F};

        std::vector<ExtendedEntry> entries;

        // Pair 3 — G05 Velocity Layers (5.4 s = 259,200 frames: 3 layers x 1.8 s slot)
        {
            const auto m = make_manifest(
                "g05_ext",
                {make_group("g")},
                {make_looped_zone("z0", "g", "s400_02.wav", 60U, 120U, 1U, 42U),
                 make_looped_zone("z1", "g", "s400_05.wav", 60U, 120U, 43U, 84U),
                 make_looped_zone("z2", "g", "s400_09.wav", 60U, 120U, 85U, 127U)});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G05 extended bank failed");
            const auto midi = make_midi_1fpt(
                259200U,
                {ev_note_on(0U, 0U, 60U, 30U),
                 ev_note_off(76800U, 1U, 60U),
                 ev_note_on(86400U, 2U, 60U, 64U),
                 ev_note_off(163200U, 3U, 60U),
                 ev_note_on(172800U, 4U, 60U, 110U),
                 ev_note_off(249600U, 5U, 60U)});
            const auto c = render_and_verify_extended(
                out_dir, "G05_velocity_layers_extended.wav", "Pair 3", "G05", "native",
                m, *b.bank, midi, base_cfg, 259200U);
            const double p_low = peak_abs_range(c.buffer, 0U, 2400U, 74400U);
            const double p_mid = peak_abs_range(c.buffer, 0U, 88800U, 160800U);
            const double p_high = peak_abs_range(c.buffer, 0U, 175200U, 247200U);
            require_near(p_low, 0.20 * kSqrtHalf, 1e-3, "G05 extended low peak");
            require_near(p_mid, 0.50 * kSqrtHalf, 1e-3, "G05 extended mid peak");
            require_near(p_high, 0.90 * kSqrtHalf, 1e-3, "G05 extended high peak");
            require(p_low < p_mid && p_mid < p_high, "G05 extended velocity must be monotonic");
            // Gaps must settle to silence after 20 ms release (960 frames).
            require(peak_abs_range(c.buffer, 0U, 80000U, 86400U) < 1e-5, "G05 extended gap 1 silence");
            require(peak_abs_range(c.buffer, 0U, 166400U, 172800U) < 1e-5, "G05 extended gap 2 silence");
            entries.push_back(c.entry);
        }

        // Pair 4 — G06 Note Release vs G07 CC64 Sustain (5.0 s = 240,000 frames each)
        {
            const auto m = make_manifest(
                "g06_g07_ext",
                {make_group("g")},
                {make_looped_zone("z", "g", "s400_08.wav", 60U, 120U)});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G06/G07 extended bank failed");
            auto cfg = base_cfg;
            cfg.voice_config.default_envelope.release_ms = 1500.0F; // 72,000 frames = 1.5 s

            const auto midi_g06 = make_midi_1fpt(
                240000U,
                {ev_note_on(0U, 0U, 60U, 100U),
                 ev_note_off(72000U, 1U, 60U)});
            const auto g06 = render_and_verify_extended(
                out_dir, "G06_note_off_release_extended.wav", "Pair 4", "G06", "native",
                m, *b.bank, midi_g06, cfg, 240000U);

            const auto midi_g07 = make_midi_1fpt(
                240000U,
                {ev_cc64(0U, 0U, 127U),
                 ev_note_on(0U, 1U, 60U, 100U),
                 ev_note_off(72000U, 2U, 60U),
                 ev_cc64(144000U, 3U, 0U)});
            const auto g07 = render_and_verify_extended(
                out_dir, "G07_sustain_cc64_extended.wav", "Pair 4", "G07", "native",
                m, *b.bank, midi_g07, cfg, 240000U);

            // G06: released at 1.5 s (72,000), halfway at 2.25 s (108,000), silent after 3.0 s (144,000).
            require_near(peak_abs_range(g06.buffer, 0U, 2400U, 72000U), 0.80 * kSqrtHalf, 1e-3, "G06 ext sustain");
            require_near(peak_abs_range(g06.buffer, 0U, 107000U, 109000U), 0.40 * kSqrtHalf, 0.02, "G06 ext mid-release");
            require(peak_abs_range(g06.buffer, 0U, 144000U, 240000U) == 0.0, "G06 ext post-release silence");

            // G07: held through [1.5 s, 3.0 s], halfway at 3.75 s (180,000), silent after 4.5 s (216,000).
            require_near(peak_abs_range(g07.buffer, 0U, 72000U, 144000U), 0.80 * kSqrtHalf, 1e-3, "G07 ext CC64 hold");
            require_near(peak_abs_range(g07.buffer, 0U, 179000U, 181000U), 0.40 * kSqrtHalf, 0.02, "G07 ext mid-release");
            require(peak_abs_range(g07.buffer, 0U, 216000U, 240000U) == 0.0, "G07 ext post-release silence");
            require(g06.entry.sha256 != g07.entry.sha256, "G06 and G07 extended WAVs must be distinct");

            entries.push_back(g06.entry);
            entries.push_back(g07.entry);
        }

        // Pair 5 — G09 EOT Held vs Deferred Release (4.5 s = 216,000 frames each)
        {
            const auto m = make_manifest(
                "g09_ext",
                {make_group("gn", kestrel::ArticulationType::Normal),
                 make_group("gr", kestrel::ArticulationType::Release)},
                {make_looped_zone("zn0", "gn", "s400_04.wav", 60U, 120U),
                 make_looped_zone("zn1", "gn", "s400_04.wav", 62U, 120U),
                 make_looped_zone("zr0", "gr", "s600_m06.wav", 60U, 80U),
                 make_looped_zone("zr1", "gr", "s600_m06.wav", 62U, 80U)});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G09 extended bank failed");
            auto cfg = base_cfg;
            cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};
            cfg.max_tail_frames = 72000U; // 1.5 s tail
            cfg.voice_config.trigger_release_articulation = true;
            cfg.voice_config.release_articulation_envelope = {.attack_ms = 0.0F, .release_ms = 1500.0F};

            const auto midi_held = make_midi_1fpt(144000U, {ev_note_on(0U, 0U, 60U, 100U)});
            const auto midi_def = make_midi_1fpt(
                144000U,
                {ev_cc64(0U, 0U, 127U),
                 ev_note_on(0U, 1U, 62U, 100U),
                 ev_note_off(48000U, 2U, 62U)});

            const auto held = render_and_verify_extended(
                out_dir, "G09_eot_held_extended.wav", "Pair 5", "G09_held", "native",
                m, *b.bank, midi_held, cfg, 216000U);
            const auto def = render_and_verify_extended(
                out_dir, "G09_eot_deferred_extended.wav", "Pair 5", "G09_deferred", "native",
                m, *b.bank, midi_def, cfg, 216000U);

            require(held.render_report.eot_frame == 144000U && held.render_report.tail_frames == 72000U, "G09 held ext EOT/tail");
            require(def.render_report.eot_frame == 144000U && def.render_report.tail_frames == 72000U, "G09 def ext EOT/tail");
            require_near(peak_abs_range(held.buffer, 0U, 0U, 144000U), 0.40 * kSqrtHalf, 1e-3, "G09 held ext pre-EOT");
            require_near(peak_abs_range(def.buffer, 0U, 48000U, 144000U), 0.40 * kSqrtHalf, 1e-3, "G09 def ext sustain-deferred hold");
            require_near(peak_abs_range(held.buffer, 0U, 144000U, 146000U), 0.60 * kSqrtHalf, 0.02, "G09 held ext release handoff");
            require_near(peak_abs_range(def.buffer, 0U, 144000U, 146000U), 0.60 * kSqrtHalf, 0.02, "G09 def ext release handoff");
            require(held.buffer.sample(0U, 215999U) == 0.0F && def.buffer.sample(0U, 215999U) == 0.0F,
                    "G09 ext final sample must be 0.0F");
            assert_bit_exact_buffer(held.buffer, def.buffer, "G09 held and deferred extended renders must match");

            entries.push_back(held.entry);
            entries.push_back(def.entry);
        }

        // Pair 6A (matched-loudness) & Pair 6B (native) — G08 Single Ref vs 3-Note Chord (4.0 s = 192,000 frames)
        {
            const auto m = make_manifest(
                "g08_ext",
                {make_group("g")},
                {make_looped_zone("z0", "g", "s300_04.wav", 60U, 160U),
                 make_looped_zone("z1", "g", "s400_04.wav", 61U, 120U),
                 make_looped_zone("z2", "g", "s500_04.wav", 62U, 96U)});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G08 extended bank failed");
            auto cfg = base_cfg;
            cfg.voice_config.default_envelope.release_ms = 100.0F;

            const auto single_native = render_and_verify_extended(
                out_dir, "G08_single_ref_native_extended.wav", "Pair 6B", "G08_single", "native",
                m, *b.bank,
                make_midi_1fpt(192000U, {ev_note_on(0U, 0U, 61U, 100U), ev_note_off(182400U, 1U, 61U)}),
                cfg, 192000U);
            const auto chord_native = render_and_verify_extended(
                out_dir, "G08_polyphony_chord_native_extended.wav", "Pair 6B", "G08_chord", "native",
                m, *b.bank,
                make_midi_1fpt(192000U, {
                    ev_note_on(0U, 0U, 60U, 100U),
                    ev_note_on(0U, 1U, 61U, 100U),
                    ev_note_on(0U, 2U, 62U, 100U),
                    ev_note_off(182400U, 3U, 60U),
                    ev_note_off(182400U, 4U, 61U),
                    ev_note_off(182400U, 5U, 62U),
                }),
                cfg, 192000U);

            require(single_native.render_report.peak_active_voices == 1U, "G08 ext single voice count");
            require(chord_native.render_report.peak_active_voices == 3U, "G08 ext chord voice count");
            require(chord_native.analysis.combined.clipped_sample_count == 0U, "G08 ext chord must not clip");
            const double rms_diff_db =
                static_cast<double>(chord_native.analysis.combined.rms_dbfs) -
                static_cast<double>(single_native.analysis.combined.rms_dbfs);
            require_near(rms_diff_db, 4.771, 0.10, "G08 ext native chord must be ~+4.771 dB louder");

            emit_matched_pair(
                out_dir,
                single_native, "G08_single_ref_matched_extended.wav",
                chord_native, "G08_polyphony_chord_matched_extended.wav",
                "Pair 6A",
                entries);
            entries.push_back(single_native.entry);
            entries.push_back(chord_native.entry);
        }

        // Pair 7 — G10 Hard-Cut Voice Stealing (4.0 s = 192,000 frames, F_steal = 96,000 = 2.0 s)
        {
            const auto m = make_manifest(
                "g10_ext",
                {make_group("g")},
                {make_looped_zone("z1", "g", "s400_08.wav", 60U, 120U),
                 make_looped_zone("z2", "g", "s600_m05.wav", 62U, 80U)});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G10 extended bank failed");
            auto cfg = base_cfg;
            cfg.voice_config.max_voices = 2U;
            cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};

            const auto midi = make_midi_1fpt(
                192000U,
                {ev_note_on(0U, 0U, 60U, 100U),
                 ev_note_on(0U, 1U, 60U, 100U),
                 ev_note_on(96000U, 2U, 62U, 100U)});
            const auto c = render_and_verify_extended(
                out_dir, "G10_voice_steal_hard_cut_extended.wav", "Pair 7", "G10", "native",
                m, *b.bank, midi, cfg, 192000U,
                "Intentional +1.072 dBFS float32 over-scale (no limiting/clamping). Apply at least 8 dB playback attenuation (approximately 6 dB digital headroom below 0 dBFS).");

            require(c.render_report.peak_active_voices == 2U, "G10 ext peak_active_voices");
            require(c.render_report.stolen_voice_count == 1U, "G10 ext stolen_voice_count");
            require_near(peak_abs_range(c.buffer, 0U, 0U, 96000U), 1.131371, 1e-3, "G10 ext pre-steal over-unity peak");
            require(c.analysis.combined.peak_dbfs > 1.0F && c.analysis.combined.peak_dbfs < 1.15F,
                    "G10 ext intentional over-unity peak dBFS");
            require(c.analysis.combined.clipped_sample_count > 0U, "G10 ext must report clipped pre-steal samples");
            require(peak_abs_range(c.buffer, 0U, 96000U, 192000U) < 1.0,
                    "G10 ext post-steal must be strictly below unity");
            entries.push_back(c.entry);
        }

        // Pair 7 (Option A) — Isolated Monophonic Hard-Cut Voice Stealing Demo (max_voices = 1, 4.0 s = 192,000 frames)
        {
            const auto m = make_manifest(
                "g10_mono_ext",
                {make_group("g")},
                {make_looped_zone("z1", "g", "s400_08.wav", 60U, 120U),
                 make_looped_zone("z2", "g", "s600_m05.wav", 62U, 80U)});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G10 mono extended bank failed");
            auto cfg = base_cfg;
            cfg.voice_config.max_voices = 1U;
            cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};

            const auto midi = make_midi_1fpt(
                192000U,
                {ev_note_on(0U, 0U, 60U, 100U),
                 ev_note_on(96000U, 1U, 62U, 100U)});
            const auto c = render_and_verify_extended(
                out_dir, "G10_voice_stealing_monophonic_cut_extended.wav", "Pair 7 (Mono Cut)", "G10_mono", "native",
                m, *b.bank, midi, cfg, 192000U);

            require(c.render_report.peak_active_voices == 1U, "G10 mono ext peak_active_voices must be 1");
            require(c.render_report.stolen_voice_count == 1U, "G10 mono ext stolen_voice_count must be 1");
            require(c.analysis.combined.clipped_sample_count == 0U, "G10 mono ext must not clip");
            require_near(peak_abs_range(c.buffer, 0U, 0U, 96000U), 0.80 * kSqrtHalf, 1e-4, "G10 mono ext pre-steal peak");
            require_near(peak_abs_range(c.buffer, 0U, 96000U, 192000U), 0.50 * kSqrtHalf, 1e-4, "G10 mono ext post-steal peak");
            // Prove [0, 96,000) is pure 400 Hz and [96,000, 192,000) is pure 600 Hz with zero residual 400 Hz.
            for (std::size_t f = 0U; f < 96000U; ++f) {
                const double ref400 =
                    0.80 * kSqrtHalf * std::sin(2.0 * std::numbers::pi * static_cast<double>(f % 120U) / 120.0);
                require_near(c.buffer.sample(0U, f), ref400, 1e-4, "G10 mono ext pure 400 Hz pre-steal");
            }
            for (std::size_t f = 96000U; f < 192000U; ++f) {
                const std::size_t rel = f - 96000U;
                const double ref600 =
                    -0.50 * kSqrtHalf * std::sin(2.0 * std::numbers::pi * static_cast<double>(rel % 80U) / 80.0);
                require_near(c.buffer.sample(0U, f), ref600, 1e-4, "G10 mono ext pure 600 Hz post-steal");
            }
            entries.push_back(c.entry);
        }

        // Write extended metadata files.
        write_text_file(out_dir / "extended_listening_manifest.json", build_manifest_json(entries));
        write_text_file(out_dir / "LISTENING_INSTRUCTIONS.md", build_listening_instructions_md(entries));

        // Verify exact inventory: 11 WAVs + 2 metadata files.
        require(entries.size() == 11U, "expected exactly 11 extended listening WAV entries");
        std::uint64_t total_frames = 0U;
        std::uint64_t total_bytes = 0U;
        for (const ExtendedEntry& e : entries) {
            const std::filesystem::path p = out_dir / e.filename;
            require(std::filesystem::exists(p), ("missing extended WAV: " + e.filename).c_str());
            total_frames += e.frame_count;
            total_bytes += std::filesystem::file_size(p);
        }
        require(std::filesystem::exists(out_dir / "extended_listening_manifest.json"),
                "missing extended_listening_manifest.json");
        require(std::filesystem::exists(out_dir / "LISTENING_INSTRUCTIONS.md"),
                "missing extended LISTENING_INSTRUCTIONS.md");

        std::cout << "kestrel_extended_listening_tests: all 11 extended WAVs ("
                  << total_frames << " frames, " << total_bytes << " bytes) verified\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_extended_listening_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}
