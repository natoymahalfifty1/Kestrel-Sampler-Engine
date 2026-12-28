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

// Compact dependency-free FIPS 180-4 SHA-256 implementation for manifest hashes.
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

void write_fixture_wav(
    const std::filesystem::path& path,
    const std::uint32_t sample_rate,
    const std::uint16_t channels,
    const std::size_t frames,
    const std::vector<float>& planar) {
    kestrel::AudioBuffer buf(channels, frames);
    for (std::size_t ch = 0U; ch < channels; ++ch) {
        for (std::size_t f = 0U; f < frames; ++f) {
            buf.set_sample(ch, f, planar[ch * frames + f]);
        }
    }
    const auto wr = kestrel::write_wav_float32_file(path, buf, sample_rate);
    require(wr.ok(), "failed to write synthetic fixture WAV");
}

std::vector<float> make_sine(const std::size_t frames, const double bin, const double amp = 1.0) {
    std::vector<float> out(frames);
    for (std::size_t n = 0U; n < frames; ++n) {
        out[n] = static_cast<float>(
            amp * std::sin(2.0 * std::numbers::pi * bin * static_cast<double>(n) / static_cast<double>(frames)));
    }
    return out;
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
    const kestrel::ArticulationType art = kestrel::ArticulationType::Normal,
    const float gain_db = 0.0F,
    const float pan = 0.0F) {
    kestrel::GroupDefinition g;
    g.id = id;
    g.name = id;
    g.articulation = art;
    g.gain_db = gain_db;
    g.pan = pan;
    return g;
}

kestrel::ZoneDefinition make_zone(
    const std::string& id,
    const std::string& group_id,
    const std::string& sample_path,
    const std::uint8_t key_low,
    const std::uint8_t key_high,
    const std::uint8_t root_key,
    const std::uint8_t vel_low = 1U,
    const std::uint8_t vel_high = 127U,
    const float pan = 0.0F) {
    kestrel::ZoneDefinition z;
    z.id = id;
    z.group_id = group_id;
    z.sample_path = sample_path;
    z.key_low = key_low;
    z.key_high = key_high;
    z.root_key = root_key;
    z.velocity_low = vel_low;
    z.velocity_high = vel_high;
    z.pan = pan;
    return z;
}

kestrel::MidiEvent ev_note_on(
    const std::uint64_t tick,
    const std::uint16_t track,
    const std::uint64_t seq,
    const std::uint8_t ch,
    const std::uint8_t key,
    const std::uint8_t vel) {
    return kestrel::MidiEvent{tick, track, seq, kestrel::MidiEventType::NoteOn, ch, key, vel};
}

kestrel::MidiEvent ev_note_off(
    const std::uint64_t tick,
    const std::uint16_t track,
    const std::uint64_t seq,
    const std::uint8_t ch,
    const std::uint8_t key) {
    return kestrel::MidiEvent{tick, track, seq, kestrel::MidiEventType::NoteOff, ch, key, 0U};
}

kestrel::MidiEvent ev_cc64(
    const std::uint64_t tick,
    const std::uint16_t track,
    const std::uint64_t seq,
    const std::uint8_t ch,
    const std::uint8_t val) {
    return kestrel::MidiEvent{tick, track, seq, kestrel::MidiEventType::SustainPedal, ch, 64U, val};
}

kestrel::MidiSequence make_midi_32fpt(
    const std::uint64_t end_tick,
    std::vector<kestrel::MidiEvent> events) {
    // ppqn=480, tempo=320,000 us => 48000 * 320000 / (1e6 * 480) = 32 frames/tick exact!
    kestrel::MidiSequence seq;
    seq.ppqn = 480U;
    seq.end_tick = end_tick;
    seq.tempo_events = {kestrel::MidiTempoEvent{0U, 320000U}};
    seq.events = std::move(events);
    return seq;
}

struct ManifestEntry final {
    std::string filename;
    std::string case_id;
    std::string kind;
    std::string source_original;
    std::string listening_pair;
    double applied_gain_db{0.0};
    std::uint32_t sample_rate{48000U};
    std::uint16_t channel_count{2U};
    std::uint64_t frame_count{0U};
    std::string sha256;
    kestrel::RenderAnalysisReport analysis{};
    double repeat_max_diff{0.0};
};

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

struct RenderedCase final {
    kestrel::AudioBuffer buffer;
    kestrel::RenderReport render_report{};
    kestrel::RenderAnalysisReport analysis{};
    ManifestEntry entry{};
};

RenderedCase render_and_verify_case(
    const std::filesystem::path& out_dir,
    const std::string& filename,
    const std::string& case_id,
    const std::string& listening_pair,
    const kestrel::InstrumentManifest& manifest,
    const kestrel::SampleBank& bank,
    const kestrel::MidiSequence& midi,
    const kestrel::OfflineRenderConfig& cfg,
    const std::uint64_t expected_frames) {
    const auto r1 = kestrel::render_midi_to_buffer(manifest, bank, midi, cfg);
    require(r1.ok(), ("buffer render failed for " + filename).c_str());
    const auto r2 = kestrel::render_midi_to_buffer(manifest, bank, midi, cfg);
    require(r2.ok(), ("repeat buffer render failed for " + filename).c_str());
    assert_bit_exact_buffer(*r1.buffer, *r2.buffer, ("repeat diff != 0 for " + filename).c_str());
    require(r1.report->rendered_frames == expected_frames, ("frame count mismatch for " + filename).c_str());

    const std::filesystem::path rel = std::filesystem::path("original") / filename;
    const std::filesystem::path wav_path = out_dir / rel;
    const auto rf = kestrel::render_midi_to_wav_file(manifest, bank, midi, wav_path, cfg);
    require(rf.ok(), ("file render failed for " + filename).c_str());
    require(rf.report->rendered_frames == expected_frames, ("file frame count mismatch for " + filename).c_str());

    const auto decoded = kestrel::decode_wav_file(wav_path);
    require(decoded.ok(), ("WAV round-trip decode failed for " + filename).c_str());
    require(decoded.metadata->format == kestrel::WavSampleFormat::Float32, "expected float32 WAV");
    require(decoded.metadata->sample_rate == 48000U, "expected 48 kHz WAV");
    require(decoded.metadata->channel_count == 2U, "expected stereo WAV");
    require(decoded.metadata->frame_count == expected_frames, "decoded frame count mismatch");
    assert_bit_exact_buffer(*r1.buffer, *decoded.buffer, ("WAV round-trip mismatch for " + filename).c_str());

    const auto analysis = kestrel::analyze_audio_buffer(*r1.buffer, 48000U);
    require(analysis.valid, ("analysis invalid for " + filename).c_str());
    require(analysis.frame_count == expected_frames, "analysis frame_count mismatch");
    require(analysis.combined.clipped_sample_count == r1.report->clipped_sample_count,
            "analysis clipped count must match RenderReport");

    const auto decoded_analysis = kestrel::analyze_audio_buffer(*decoded.buffer, 48000U);
    require(decoded_analysis.combined.clipped_sample_count == analysis.combined.clipped_sample_count,
            "decoded analysis clipped count mismatch");
    require(
        std::bit_cast<std::uint32_t>(decoded_analysis.combined.peak_dbfs) ==
            std::bit_cast<std::uint32_t>(analysis.combined.peak_dbfs),
        "decoded analysis peak_dbfs must be bit-exact");

    const std::string hash = sha256_hex(read_all_bytes(wav_path));

    RenderedCase out;
    out.buffer = *r1.buffer;
    out.render_report = *r1.report;
    out.analysis = analysis;
    out.entry.filename = "original/" + filename;
    out.entry.case_id = case_id;
    out.entry.kind = "original";
    out.entry.listening_pair = listening_pair;
    out.entry.applied_gain_db = 0.0;
    out.entry.sample_rate = 48000U;
    out.entry.channel_count = 2U;
    out.entry.frame_count = expected_frames;
    out.entry.sha256 = hash;
    out.entry.analysis = analysis;
    out.entry.repeat_max_diff = 0.0;
    return out;
}

void write_normalized_pair(
    const std::filesystem::path& out_dir,
    const RenderedCase& a,
    const std::string& norm_name_a,
    const RenderedCase& b,
    const std::string& norm_name_b,
    const std::string& pair_label,
    std::vector<ManifestEntry>& entries) {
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

    auto emit = [&](const RenderedCase& src, const std::string& norm_name, const double gain_db) {
        const kestrel::AudioBuffer norm = apply_uniform_gain(src.buffer, gain_db);
        const std::filesystem::path rel = std::filesystem::path("listening_normalized") / norm_name;
        const std::filesystem::path wav_path = out_dir / rel;
        const auto wr = kestrel::write_wav_float32_file(wav_path, norm, 48000U);
        require(wr.ok(), ("failed writing normalized WAV " + norm_name).c_str());

        const auto norm_analysis = kestrel::analyze_audio_buffer(norm, 48000U);
        require(norm_analysis.valid, "normalized analysis invalid");
        require(norm_analysis.combined.peak_dbfs <= -1.0F + 0.05F, "normalized copy exceeded -1 dBFS ceiling");
        require_near(norm_analysis.combined.rms_dbfs, target_rms_dbfs, 0.05, "normalized RMS mismatch");

        ManifestEntry e;
        e.filename = "listening_normalized/" + norm_name;
        e.case_id = src.entry.case_id;
        e.kind = "normalized_copy";
        e.source_original = src.entry.filename;
        e.listening_pair = pair_label;
        e.applied_gain_db = gain_db;
        e.sample_rate = 48000U;
        e.channel_count = 2U;
        e.frame_count = src.entry.frame_count;
        e.sha256 = sha256_hex(read_all_bytes(wav_path));
        e.analysis = norm_analysis;
        entries.push_back(std::move(e));
    };

    emit(a, norm_name_a, gain_a);
    emit(b, norm_name_b, gain_b);
}

std::string build_manifest_json(const std::vector<ManifestEntry>& entries) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(6);
    oss << "{\n  \"schema_version\": 1,\n  \"milestone\": \"KSE-005 IMP-011\",\n";
    oss << "  \"sample_rate\": 48000,\n  \"channel_count\": 2,\n  \"wav_count\": " << entries.size() << ",\n";
    oss << "  \"files\": [\n";
    for (std::size_t i = 0U; i < entries.size(); ++i) {
        const ManifestEntry& e = entries[i];
        oss << "    {\n";
        oss << "      \"filename\": \"" << e.filename << "\",\n";
        oss << "      \"case_id\": \"" << e.case_id << "\",\n";
        oss << "      \"kind\": \"" << e.kind << "\",\n";
        if (e.source_original.empty()) {
            oss << "      \"source_original\": null,\n";
        } else {
            oss << "      \"source_original\": \"" << e.source_original << "\",\n";
        }
        if (e.listening_pair.empty()) {
            oss << "      \"listening_pair\": null,\n";
        } else {
            oss << "      \"listening_pair\": \"" << e.listening_pair << "\",\n";
        }
        oss << "      \"applied_gain_db\": " << e.applied_gain_db << ",\n";
        oss << "      \"sample_rate\": " << e.sample_rate << ",\n";
        oss << "      \"channel_count\": " << e.channel_count << ",\n";
        oss << "      \"frame_count\": " << e.frame_count << ",\n";
        oss << "      \"sha256\": \"" << e.sha256 << "\"\n";
        oss << "    }" << (i + 1U < entries.size() ? "," : "") << "\n";
    }
    oss << "  ]\n}\n";
    return oss.str();
}

std::string build_analysis_summary_md(const std::vector<ManifestEntry>& originals) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);
    oss << "# KSE-005 IMP-011 — Golden Reference Analysis Summary\n\n";
    oss << "| Case | File | Frames | Peak L (dBFS) | Peak R (dBFS) | RMS Comb (dBFS) | Crest (dB) | Centroid (Hz) | Clipped | Repeat Diff |\n";
    oss << "|---|---|---:|---:|---:|---:|---:|---:|---:|---:|\n";
    for (const ManifestEntry& e : originals) {
        oss << "| " << e.case_id
            << " | `" << e.filename << "`"
            << " | " << e.frame_count
            << " | " << e.analysis.left.peak_dbfs
            << " | " << e.analysis.right.peak_dbfs
            << " | " << e.analysis.combined.rms_dbfs
            << " | " << e.analysis.combined.crest_factor_db
            << " | " << e.analysis.spectral_centroid_hz
            << " | " << e.analysis.combined.clipped_sample_count
            << " | " << e.repeat_max_diff
            << " |\n";
    }
    oss << "\n## G10 Intentional Over-Scale Note\n\n";
    oss << "Intentional test-fixture over-scale (+1.072 dBFS pre-steal float32 sum): "
           "Verifies that KSE-005 applies no implicit limiter/clamping and accurately counts samples with |x| > 1.0F. "
           "Not an unexpected renderer defect.\n";
    return oss.str();
}

std::string build_listening_instructions_md() {
    return
        "# KSE-005 IMP-011 — Matched-Loudness Listening Instructions\n\n"
        "**Status:** `PENDING USER LISTENING` (do not mark complete until executed by the user).\n\n"
        "## Setup\n"
        "- Dry playback only (no EQ, compression, reverb, limiting, or KSE-006 DSP).\n"
        "- Keep OS/interface volume and headphones/speakers **fixed** across the entire session.\n"
        "- For **Pair 7 (`G10_voice_steal_hard_cut.wav`)**, set a conservative fixed playback volume with at least ~6 dB output headroom because the untouched float32 file intentionally peaks at `+1.072 dBFS`.\n\n"
        "## Controlled Listening Matrix\n\n"
        "| Pair ID | Case | Files Compared | Mode | Applied Gain | Objective | Status |\n"
        "|---|---|---|---|---|---|---|\n"
        "| Pair 1 | G04 | `listening_normalized/G04_pitch_root_norm.wav` vs `G04_pitch_oct_norm.wav` | Matched (`-18 dBFS` RMS) | `-11.979 dB` each | Pitch doubling & baseline linear-interp aliasing | PENDING |\n"
        "| Pair 2 | G02 | `original/G02_mono_pan_lcr.wav` (`pan = -1, 0, +1`) | Native | `0.0 dB` (no normalization) | Constant-power pan law & center imaging | PENDING |\n"
        "| Pair 3 | G05 | `original/G05_velocity_layers.wav` (`vel 1,42 / 43,84 / 85,127`) | Native | `0.0 dB` (no per-layer norm) | Monotonic velocity dynamics | PENDING |\n"
        "| Pair 4 | G06/G07 | `original/G06_note_off_release.wav` (`note_off @ 480`, release `[480,960)`) vs `G07_sustain_cc64.wav` (`note_off @ 100` deferred, `CC64=0 @ 300`, release `[300,780)`, silence `[780,960)`) | Native | `0.0 dB` (no tail norm) | Release timing & CC64 sustain hold | PENDING |\n"
        "| Pair 5 | G09 | `listening_normalized/G09_eot_held_norm.wav` vs `G09_eot_deferred_norm.wav` | Matched (`-18 dBFS` RMS) | `-6.922 dB` each | EOT Release-articulation handoff timing | PENDING |\n"
        "| Pair 6A | G08 | `listening_normalized/G08_single_ref_norm.wav` vs `G08_polyphony_chord_norm.wav` | Matched (`-18 dBFS` RMS) | `-4.021 dB` / `-8.792 dB` | Timbre, clarity, note separation without loudness bias | PENDING |\n"
        "| Pair 6B | G08 | `original/G08_single_ref.wav` vs `original/G08_polyphony_chord.wav` | Native | `0.0 dB` / `0.0 dB` | Real polyphonic summation (`+4.771 dB` RMS increase) | PENDING |\n"
        "| Pair 7 | G10 | `original/G10_voice_steal_hard_cut.wav` (`[0,512)` vs `[512,1024)`) | Native | `0.0 dB` (fixed ~6 dB OS headroom) | Document expected hard-cut steal discontinuity | PENDING |\n\n"
        "## User Listening Record\n\n"
        "| Pair ID | Mode | Clicks/Glitches? | Pitch/Pan/Level OK? | Notes | Reviewer & Date |\n"
        "|---|---|---|---|---|---|\n"
        "| Pair 1 | Matched | PENDING | PENDING | | |\n"
        "| Pair 2 | Native | PENDING | PENDING | | |\n"
        "| Pair 3 | Native | PENDING | PENDING | | |\n"
        "| Pair 4 | Native | PENDING | PENDING | | |\n"
        "| Pair 5 | Matched | PENDING | PENDING | | |\n"
        "| Pair 6A | Matched | PENDING | PENDING | | |\n"
        "| Pair 6B | Native | PENDING | PENDING | | |\n"
        "| Pair 7 | Native | PENDING | PENDING | | |\n";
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
        if (_dupenv_s(&env_buf, &env_len, "KESTREL_GOLDEN_OUT_DIR") == 0 && env_buf != nullptr) {
            if (env_buf[0] != '\0') {
                env_out = env_buf;
            }
            std::free(env_buf);
        }
#else
        if (const char* env = std::getenv("KESTREL_GOLDEN_OUT_DIR"); env != nullptr && env[0] != '\0') {
            env_out = env;
        }
#endif
        if (!env_out.empty()) {
            out_dir = std::filesystem::path(env_out);
            keep_out = true;
        } else {
            out_dir = std::filesystem::temp_directory_path() / "kestrel-imp-011-golden-tmp";
        }
        TempDir out_guard(out_dir, keep_out);
        TempDir fix_guard(std::filesystem::temp_directory_path() / "kestrel-imp-011-fixtures", false);
        std::filesystem::create_directories(out_dir / "original");
        std::filesystem::create_directories(out_dir / "listening_normalized");

        const std::filesystem::path fix = fix_guard.path;
        const double kSqrtHalf = std::sqrt(0.5);

        // Synthetic fixtures (100% generated, zero proprietary assets).
        std::vector<float> imp(128U, 0.0F);
        imp[0] = 1.0F; imp[1] = 0.0F; imp[2] = 0.25F; imp[3] = 0.5F; imp[4] = 0.75F; imp[5] = 1.0F;
        write_fixture_wav(fix / "imp.wav", 48000U, 1U, 128U, imp);

        const auto sine100 = make_sine(4096U, 100.0, 1.0);
        write_fixture_wav(fix / "sine100.wav", 48000U, 1U, 4096U, sine100);

        const auto sine64 = make_sine(4096U, 64.0, 1.0);
        write_fixture_wav(fix / "sine64.wav", 48000U, 1U, 4096U, sine64);

        const auto sine100_04 = make_sine(4096U, 100.0, 0.4);
        const auto sine64_04 = make_sine(4096U, 64.0, 0.4);
        const auto sine150_04 = make_sine(4096U, 150.0, 0.4);
        write_fixture_wav(fix / "s64_04.wav", 48000U, 1U, 4096U, sine64_04);
        write_fixture_wav(fix / "s100_04.wav", 48000U, 1U, 4096U, sine100_04);
        write_fixture_wav(fix / "s150_04.wav", 48000U, 1U, 4096U, sine150_04);

        // Stereo G03: L k=100 (-6 dBFS), R k=200 (-12 dBFS).
        const double aL = std::pow(10.0, -6.0 / 20.0);
        const double aR = std::pow(10.0, -12.0 / 20.0);
        const auto stL = make_sine(4096U, 100.0, aL);
        const auto stR = make_sine(4096U, 200.0, aR);
        std::vector<float> st_planar(8192U);
        std::copy(stL.begin(), stL.end(), st_planar.begin());
        std::copy(stR.begin(), stR.end(), st_planar.begin() + 4096U);
        write_fixture_wav(fix / "stereo_g03.wav", 48000U, 2U, 4096U, st_planar);

        // Velocity / constant levels
        write_fixture_wav(fix / "c02.wav", 48000U, 1U, 16U, std::vector<float>(16U, 0.20F));
        write_fixture_wav(fix / "c04.wav", 48000U, 1U, 16U, std::vector<float>(16U, 0.40F));
        write_fixture_wav(fix / "c05.wav", 48000U, 1U, 16U, std::vector<float>(16U, 0.50F));
        write_fixture_wav(fix / "c08.wav", 48000U, 1U, 16U, std::vector<float>(16U, 0.80F));
        write_fixture_wav(fix / "c09.wav", 48000U, 1U, 16U, std::vector<float>(16U, 0.90F));
        write_fixture_wav(fix / "c10.wav", 48000U, 1U, 16U, std::vector<float>(16U, 1.00F));
        write_fixture_wav(fix / "cm05.wav", 48000U, 1U, 16U, std::vector<float>(16U, -0.50F));
        write_fixture_wav(fix / "cm06.wav", 48000U, 1U, 16U, std::vector<float>(16U, -0.60F));
        write_fixture_wav(fix / "loop2.wav", 48000U, 1U, 2U, {0.25F, 0.75F});

        kestrel::OfflineRenderConfig base_cfg{};
        base_cfg.block_size = 16U;
        base_cfg.max_tail_frames = 0U;
        base_cfg.voice_config.sample_rate = 48000.0;
        base_cfg.voice_config.max_voices = 8U;
        base_cfg.voice_config.default_envelope = {.attack_ms = 0.0F, .decay_ms = 0.0F, .sustain_level = 1.0F, .release_ms = 0.0F};

        std::vector<ManifestEntry> originals;

        // G01 — Impulse / ramp (128 frames)
        {
            const auto m = make_manifest("g01", {make_group("g")}, {make_zone("z", "g", "imp.wav", 60U, 60U, 60U)});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G01 bank failed");
            const auto midi = make_midi_32fpt(4U, {ev_note_on(0U, 0U, 0U, 0U, 60U, 100U)});
            const auto c = render_and_verify_case(out_dir, "G01_impulse_ramp.wav", "G01", "", m, *b.bank, midi, base_cfg, 128U);
            require_near(c.analysis.left.peak_linear, kSqrtHalf, 1e-5, "G01 L peak");
            require_near(c.analysis.right.peak_linear, kSqrtHalf, 1e-5, "G01 R peak");
            require_near(c.analysis.combined.peak_linear, kSqrtHalf, 1e-5, "G01 combined peak");
            for (std::size_t f = 0U; f < 6U; ++f) {
                require_near(c.buffer.sample(0U, f), imp[f] * kSqrtHalf, 1e-5, "G01 ramp sample");
            }
            originals.push_back(c.entry);
        }

        // G02 — Mono-to-stereo pan L/C/R (12,288 frames)
        {
            const auto m = make_manifest(
                "g02",
                {make_group("g")},
                {make_zone("zl", "g", "sine100.wav", 60U, 60U, 60U, 1U, 127U, -1.0F),
                 make_zone("zc", "g", "sine100.wav", 61U, 61U, 61U, 1U, 127U, 0.0F),
                 make_zone("zr", "g", "sine100.wav", 62U, 62U, 62U, 1U, 127U, 1.0F)});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G02 bank failed");
            const auto midi = make_midi_32fpt(
                384U,
                {ev_note_on(0U, 0U, 0U, 0U, 60U, 100U), ev_note_off(128U, 0U, 1U, 0U, 60U),
                 ev_note_on(128U, 0U, 2U, 0U, 61U, 100U), ev_note_off(256U, 0U, 3U, 0U, 61U),
                 ev_note_on(256U, 0U, 4U, 0U, 62U, 100U)});
            const auto c = render_and_verify_case(out_dir, "G02_mono_pan_lcr.wav", "G02", "Pair 2", m, *b.bank, midi, base_cfg, 12288U);
            auto peak_range = [&](const std::size_t ch, const std::size_t start, const std::size_t end) {
                float p = 0.0F;
                for (std::size_t f = start; f < end; ++f) {
                    p = std::max(p, std::fabs(c.buffer.sample(ch, f)));
                }
                return p;
            };
            require_near(peak_range(0U, 0U, 4096U), 1.0, 1e-4, "G02 hard-left L");
            require(peak_range(1U, 0U, 4096U) <= 1e-6F, "G02 hard-left R near zero");
            require_near(peak_range(0U, 4096U, 8192U), kSqrtHalf, 1e-4, "G02 center L");
            require_near(peak_range(1U, 4096U, 8192U), kSqrtHalf, 1e-4, "G02 center R");
            // R2-01: cos(pi/2) ≈ 6.12e-17F, do not assert exact 0.0F.
            require(peak_range(0U, 8192U, 12288U) <= 1e-6F, "G02 hard-right L near zero");
            require_near(peak_range(1U, 8192U, 12288U), 1.0, 1e-4, "G02 hard-right R");
            originals.push_back(c.entry);
        }

        // G03 — Stereo unity (4,096 frames)
        {
            const auto m = make_manifest("g03", {make_group("g")}, {make_zone("z", "g", "stereo_g03.wav", 60U, 60U, 60U)});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G03 bank failed");
            const auto midi = make_midi_32fpt(128U, {ev_note_on(0U, 0U, 0U, 0U, 60U, 100U)});
            const auto c = render_and_verify_case(out_dir, "G03_stereo_unity.wav", "G03", "", m, *b.bank, midi, base_cfg, 4096U);
            require_near(c.analysis.left.peak_dbfs, -6.0, 0.05, "G03 L peak dBFS");
            require_near(c.analysis.right.peak_dbfs, -12.0, 0.05, "G03 R peak dBFS");
            require_near(c.analysis.combined.rms_dbfs, -11.047, 0.05, "G03 combined rms dBFS");
            require_near(c.analysis.combined.crest_factor_db, 5.047, 0.05, "G03 crest factor");
            require_near(c.analysis.bands[3].energy_dbfs, -9.286, 0.2, "G03 mid band 3 dBFS");
            require_near(c.analysis.spectral_centroid_hz, 1407.14, 2.0, "G03 mid centroid");
            originals.push_back(c.entry);
        }

        // G04 — Pitch / root-key (+12 semitones = 2x phase)
        RenderedCase g04_root, g04_oct;
        {
            auto z = make_zone("z", "g", "sine64.wav", 60U, 72U, 60U);
            z.loop.enabled = true; z.loop.start_frame = 0U; z.loop.end_frame = 4096U;
            const auto m = make_manifest("g04", {make_group("g")}, {z});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G04 bank failed");
            g04_root = render_and_verify_case(out_dir, "G04_pitch_root.wav", "G04", "Pair 1", m, *b.bank,
                make_midi_32fpt(128U, {ev_note_on(0U, 0U, 0U, 0U, 60U, 100U)}), base_cfg, 4096U);
            g04_oct = render_and_verify_case(out_dir, "G04_pitch_oct.wav", "G04", "Pair 1", m, *b.bank,
                make_midi_32fpt(128U, {ev_note_on(0U, 0U, 0U, 0U, 72U, 100U)}), base_cfg, 4096U);
            for (std::size_t f = 0U; f < 4096U; ++f) {
                const double expected = std::sin(2.0 * std::numbers::pi * 128.0 * static_cast<double>(f) / 4096.0) * kSqrtHalf;
                require_near(g04_oct.buffer.sample(0U, f), expected, 1e-4, "G04 octave time-domain phase");
            }
            require_near(g04_root.analysis.spectral_centroid_hz, 750.0, 2.0, "G04 root centroid");
            require_near(g04_oct.analysis.spectral_centroid_hz, 1500.0, 2.0, "G04 octave centroid");
            originals.push_back(g04_root.entry);
            originals.push_back(g04_oct.entry);
        }

        // G05 — Velocity layers (6,144 frames)
        {
            auto z0 = make_zone("z0", "g", "c02.wav", 60U, 60U, 60U, 1U, 42U);
            auto z1 = make_zone("z1", "g", "c05.wav", 60U, 60U, 60U, 43U, 84U);
            auto z2 = make_zone("z2", "g", "c09.wav", 60U, 60U, 60U, 85U, 127U);
            z0.loop.enabled = z1.loop.enabled = z2.loop.enabled = true;
            z0.loop.end_frame = z1.loop.end_frame = z2.loop.end_frame = 16U;
            const auto m = make_manifest("g05", {make_group("g")}, {z0, z1, z2});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G05 bank failed");
            const std::uint8_t vels[6] = {1U, 42U, 43U, 84U, 85U, 127U};
            const float amps[6] = {0.20F, 0.20F, 0.50F, 0.50F, 0.90F, 0.90F};
            std::vector<kestrel::MidiEvent> evs;
            for (std::size_t i = 0U; i < 6U; ++i) {
                if (i > 0U) evs.push_back(ev_note_off(i * 32U, 0U, i * 2U - 1U, 0U, 60U));
                evs.push_back(ev_note_on(i * 32U, 0U, i * 2U, 0U, 60U, vels[i]));
            }
            const auto c = render_and_verify_case(out_dir, "G05_velocity_layers.wav", "G05", "Pair 3", m, *b.bank,
                make_midi_32fpt(192U, std::move(evs)), base_cfg, 6144U);
            for (std::size_t i = 0U; i < 6U; ++i) {
                for (std::size_t f = i * 1024U; f < (i + 1U) * 1024U; ++f) {
                    require_near(c.buffer.sample(0U, f), amps[i] * kSqrtHalf, 1e-5, "G05 velocity segment");
                }
            }
            originals.push_back(c.entry);
        }

        // G06 — Note-off release alignment (960 frames)
        {
            auto z = make_zone("z", "g", "c10.wav", 60U, 60U, 60U);
            z.loop.enabled = true; z.loop.end_frame = 16U;
            const auto m = make_manifest("g06", {make_group("g")}, {z});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G06 bank failed");
            auto cfg = base_cfg;
            cfg.voice_config.default_envelope.release_ms = 10.0F; // 480 frames
            const auto midi = make_midi_32fpt(30U, {ev_note_on(0U, 0U, 0U, 0U, 60U, 100U), ev_note_off(15U, 0U, 1U, 0U, 60U)});
            const auto c = render_and_verify_case(out_dir, "G06_note_off_release.wav", "G06", "Pair 4", m, *b.bank, midi, cfg, 960U);
            for (std::size_t f = 0U; f < 480U; ++f) {
                require_near(c.buffer.sample(0U, f), kSqrtHalf, 1e-5, "G06 sustain");
            }
            for (std::size_t k = 0U; k < 479U; ++k) {
                const double env = 1.0 - static_cast<double>(k + 1U) / 480.0;
                require_near(c.buffer.sample(0U, 480U + k), kSqrtHalf * env, 1e-5, "G06 release ramp");
            }
            require(c.buffer.sample(0U, 959U) == 0.0F, "G06 final frame must be 0.0F");
            originals.push_back(c.entry);
        }

        // G07 — CC64 sustain (960 frames: ppqn=480, tempo=10,000 us => 1 frame/tick exact)
        {
            auto z = make_zone("z", "g", "c10.wav", 60U, 60U, 60U);
            z.loop.enabled = true; z.loop.end_frame = 16U;
            const auto m = make_manifest("g07", {make_group("g")}, {z});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G07 bank failed");
            auto cfg = base_cfg;
            cfg.voice_config.default_envelope.release_ms = 10.0F; // 480 frames
            kestrel::MidiSequence midi;
            midi.ppqn = 480U;
            midi.end_tick = 960U;
            midi.tempo_events = {kestrel::MidiTempoEvent{0U, 10000U}};
            midi.events = {
                ev_cc64(0U, 0U, 0U, 0U, 127U),
                ev_note_on(0U, 0U, 1U, 0U, 60U, 100U),
                ev_note_off(100U, 0U, 2U, 0U, 60U),
                ev_cc64(300U, 0U, 3U, 0U, 0U),
            };
            const auto sched = kestrel::schedule_midi_sequence(midi, cfg.max_render_frames);
            require(sched.ok() &&
                    sched.schedule->events[2].frame == 100U &&
                    sched.schedule->events[3].frame == 300U &&
                    sched.schedule->eot_frame == 960U,
                    "G07 exact frame schedule mismatch");
            const auto c = render_and_verify_case(out_dir, "G07_sustain_cc64.wav", "G07", "Pair 4", m, *b.bank, midi, cfg, 960U);
            // Frames [0, 100): before note-off.
            for (std::size_t f = 0U; f < 100U; ++f) {
                require_near(c.buffer.sample(0U, f), kSqrtHalf, 1e-5, "G07 pre-note-off");
            }
            // Frames [100, 300): sustain pedal defers release.
            for (std::size_t f = 100U; f < 300U; ++f) {
                require_near(c.buffer.sample(0U, f), kSqrtHalf, 1e-5, "G07 sustain hold");
            }
            // Frames [300, 780): 480-frame linear release (reaches 0.0F at frame 779).
            for (std::size_t k = 0U; k < 479U; ++k) {
                const double env = 1.0 - static_cast<double>(k + 1U) / 480.0;
                require_near(c.buffer.sample(0U, 300U + k), kSqrtHalf * env, 1e-5, "G07 pedal-up release");
            }
            require(c.buffer.sample(0U, 779U) == 0.0F, "G07 frame 779 must reach 0.0F");
            // Frames [780, 960): silence after release completion.
            for (std::size_t f = 780U; f < 960U; ++f) {
                require(c.buffer.sample(0U, f) == 0.0F, "G07 post-release tail must be silent");
            }
            originals.push_back(c.entry);
        }

        // G08 — Single reference & 3-note overlapping polyphony chord (4,096 frames each)
        RenderedCase g08_single, g08_chord;
        {
            auto z0 = make_zone("z0", "g", "s64_04.wav", 60U, 60U, 60U);
            auto z1 = make_zone("z1", "g", "s100_04.wav", 61U, 61U, 61U);
            auto z2 = make_zone("z2", "g", "s150_04.wav", 62U, 62U, 62U);
            const auto m = make_manifest("g08", {make_group("g")}, {z0, z1, z2});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G08 bank failed");
            g08_single = render_and_verify_case(out_dir, "G08_single_ref.wav", "G08", "Pair 6B", m, *b.bank,
                make_midi_32fpt(128U, {ev_note_on(0U, 0U, 0U, 0U, 61U, 100U)}), base_cfg, 4096U);
            g08_chord = render_and_verify_case(out_dir, "G08_polyphony_chord.wav", "G08", "Pair 6B", m, *b.bank,
                make_midi_32fpt(128U, {
                    ev_note_on(0U, 0U, 0U, 0U, 60U, 100U),
                    ev_note_on(0U, 0U, 1U, 0U, 61U, 100U),
                    ev_note_on(0U, 0U, 2U, 0U, 62U, 100U),
                }), base_cfg, 4096U);
            require(g08_single.render_report.peak_active_voices == 1U, "G08 single voice count");
            require(g08_chord.render_report.peak_active_voices == 3U, "G08 chord voice count");
            require_near(g08_single.analysis.combined.rms_dbfs, -13.979, 0.05, "G08 single RMS dBFS");
            require_near(g08_chord.analysis.combined.rms_dbfs, -9.208, 0.05, "G08 chord RMS dBFS");
            require(g08_chord.analysis.combined.clipped_sample_count == 0U, "G08 chord must not clip");
            for (std::size_t f = 0U; f < 4096U; ++f) {
                const double exp = (sine64_04[f] + sine100_04[f] + sine150_04[f]) * kSqrtHalf;
                require_near(g08_chord.buffer.sample(0U, f), exp, 1e-4, "G08 superposition");
            }
            originals.push_back(g08_single.entry);
            originals.push_back(g08_chord.entry);
        }

        // G09 — EOT held, sustain-deferred, and combined Release-articulation renders (528 frames each)
        RenderedCase g09_held, g09_deferred, g09_combined;
        {
            auto zn0 = make_zone("zn0", "gn", "c04.wav", 60U, 60U, 60U);
            auto zn1 = make_zone("zn1", "gn", "c04.wav", 62U, 62U, 62U);
            auto zr0 = make_zone("zr0", "gr", "cm06.wav", 60U, 60U, 60U);
            auto zr1 = make_zone("zr1", "gr", "cm06.wav", 62U, 62U, 62U);
            zn0.loop.enabled = zn1.loop.enabled = zr0.loop.enabled = zr1.loop.enabled = true;
            zn0.loop.end_frame = zn1.loop.end_frame = zr0.loop.end_frame = zr1.loop.end_frame = 16U;
            const auto m = make_manifest(
                "g09",
                {make_group("gn", kestrel::ArticulationType::Normal),
                 make_group("gr", kestrel::ArticulationType::Release)},
                {zn0, zn1, zr0, zr1});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G09 bank failed");
            auto cfg = base_cfg;
            cfg.max_tail_frames = 48U;
            cfg.voice_config.trigger_release_articulation = true;
            cfg.voice_config.release_articulation_envelope = {.attack_ms = 0.0F, .release_ms = 1.0F}; // 48 frames

            g09_held = render_and_verify_case(out_dir, "G09_eot_held.wav", "G09", "Pair 5", m, *b.bank,
                make_midi_32fpt(15U, {ev_note_on(0U, 0U, 0U, 0U, 60U, 100U)}), cfg, 528U);
            g09_deferred = render_and_verify_case(out_dir, "G09_eot_deferred.wav", "G09", "Pair 5", m, *b.bank,
                make_midi_32fpt(15U, {
                    ev_cc64(0U, 0U, 0U, 0U, 127U),
                    ev_note_on(0U, 0U, 1U, 0U, 62U, 100U),
                    ev_note_off(5U, 0U, 2U, 0U, 62U),
                }), cfg, 528U);
            g09_combined = render_and_verify_case(out_dir, "G09_eot_combined.wav", "G09", "", m, *b.bank,
                make_midi_32fpt(15U, {
                    ev_cc64(0U, 0U, 0U, 0U, 127U),
                    ev_note_on(0U, 0U, 1U, 0U, 60U, 100U),
                    ev_note_on(0U, 0U, 2U, 0U, 62U, 100U),
                    ev_note_off(5U, 0U, 3U, 0U, 62U),
                }), cfg, 528U);

            auto verify_g09 = [&](const RenderedCase& rc, const double mult) {
                for (std::size_t f = 0U; f < 480U; ++f) {
                    require_near(rc.buffer.sample(0U, f), mult * 0.4 * kSqrtHalf, 1e-5, "G09 pre-EOT");
                }
                for (std::size_t k = 0U; k < 47U; ++k) {
                    const double env = 1.0 - static_cast<double>(k + 1U) / 48.0;
                    require_near(rc.buffer.sample(0U, 480U + k), mult * (-0.6) * kSqrtHalf * env, 1e-5, "G09 EOT release");
                }
                require(rc.buffer.sample(0U, 527U) == 0.0F, "G09 final frame must be 0.0F");
            };
            verify_g09(g09_held, 1.0);
            verify_g09(g09_deferred, 1.0);
            verify_g09(g09_combined, 2.0);
            originals.push_back(g09_held.entry);
            originals.push_back(g09_deferred.entry);
            originals.push_back(g09_combined.entry);
        }

        // G10 — Hard-cut voice steal (R6-C1 exact full-segment assertions, 1,024 frames, F_steal = 512)
        {
            auto z1 = make_zone("z1", "g", "c08.wav", 60U, 60U, 60U);
            auto z2 = make_zone("z2", "g", "cm05.wav", 62U, 62U, 62U);
            z1.loop.enabled = z2.loop.enabled = true;
            z1.loop.end_frame = z2.loop.end_frame = 16U;
            const auto m = make_manifest("g10", {make_group("g")}, {z1, z2});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G10 bank failed");
            auto cfg = base_cfg;
            cfg.voice_config.max_voices = 2U;
            const auto midi = make_midi_32fpt(32U, {
                ev_note_on(0U, 0U, 0U, 0U, 60U, 100U),
                ev_note_on(0U, 0U, 1U, 0U, 60U, 100U),
                ev_note_on(16U, 0U, 2U, 0U, 62U, 100U),
            });
            const auto sched = kestrel::schedule_midi_sequence(midi, cfg.max_render_frames);
            require(sched.ok(), "G10 schedule failed");
            require(sched.schedule->events[2].frame == 512U && sched.schedule->eot_frame == 1024U,
                    "G10 deterministic F_steal must be 512 and EOT 1024");

            const auto c = render_and_verify_case(out_dir, "G10_voice_steal_hard_cut.wav", "G10", "Pair 7", m, *b.bank, midi, cfg, 1024U);
            require(c.render_report.eot_frame == 1024U && c.render_report.tail_frames == 0U, "G10 EOT/tail");
            require(c.render_report.peak_active_voices == 2U, "G10 peak_active_voices");
            require(c.render_report.stolen_voice_count == 1U, "G10 stolen_voice_count");
            require(c.render_report.clipped_sample_count == 1024U, "G10 RenderReport clipped_sample_count");
            require(c.analysis.left.clipped_sample_count == 512U &&
                    c.analysis.right.clipped_sample_count == 512U &&
                    c.analysis.combined.clipped_sample_count == 1024U,
                    "G10 analysis clipping counts");
            require_near(c.analysis.combined.peak_dbfs, 1.072, 0.05, "G10 intentional over-unity peak dBFS");
            for (std::size_t f = 0U; f < 512U; ++f) {
                require(c.buffer.sample(0U, f) > 1.0F && c.buffer.sample(1U, f) > 1.0F, "G10 pre-steal > 1.0F");
                require_near(c.buffer.sample(0U, f), 1.131371, 1e-5, "G10 pre-steal L");
                require_near(c.buffer.sample(1U, f), 1.131371, 1e-5, "G10 pre-steal R");
            }
            for (std::size_t f = 512U; f < 1024U; ++f) {
                require_near(c.buffer.sample(0U, f), 0.212132, 1e-5, "G10 post-steal L");
                require_near(c.buffer.sample(1U, f), 0.212132, 1e-5, "G10 post-steal R");
            }
            originals.push_back(c.entry);
        }

        // G11 — O(1) short-loop at high transposition (+48 st and +37 st, no wall-clock gate)
        {
            auto z = make_zone("z", "g", "loop2.wav", 0U, 127U, 12U);
            z.loop.enabled = true; z.loop.start_frame = 0U; z.loop.end_frame = 2U;
            const auto m = make_manifest("g11", {make_group("g")}, {z});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G11 bank failed");
            const auto c48 = render_and_verify_case(out_dir, "G11_short_loop_48st.wav", "G11", "", m, *b.bank,
                make_midi_32fpt(128U, {ev_note_on(0U, 0U, 0U, 0U, 60U, 100U)}), base_cfg, 4096U);
            const auto c37 = render_and_verify_case(out_dir, "G11_short_loop_37st.wav", "G11", "", m, *b.bank,
                make_midi_32fpt(128U, {ev_note_on(0U, 0U, 0U, 0U, 49U, 100U)}), base_cfg, 4096U);
            for (std::size_t f = 0U; f < 4096U; ++f) {
                require(std::isfinite(c48.buffer.sample(0U, f)), "G11 +48 finite");
                require_near(c48.buffer.sample(0U, f), 0.25 * kSqrtHalf, 1e-5, "G11 +48 value");
            }
            const double inc37 = std::exp2(37.0 / 12.0);
            for (std::size_t f = 0U; f < 4096U; ++f) {
                const double s = c37.buffer.sample(0U, f);
                require(std::isfinite(s), "G11 +37 finite");
                const double pos = std::fmod(static_cast<double>(f) * inc37, 2.0);
                const std::size_t i0 = static_cast<std::size_t>(pos);
                const std::size_t i1 = (i0 + 1U) % 2U;
                const double frac = pos - static_cast<double>(i0);
                const double ref = ((i0 == 0U ? 0.25 : 0.75) + frac * ((i1 == 0U ? 0.25 : 0.75) - (i0 == 0U ? 0.25 : 0.75))) * kSqrtHalf;
                require_near(s, ref, 1e-4, "G11 +37 lerp reference");
            }
            originals.push_back(c48.entry);
            originals.push_back(c37.entry);
        }

        // G12 — Tempo changes (256 frames: carried remainder 0 -> 33 -> 100 -> 256 exact)
        {
            auto z0 = make_zone("z0", "g", "c02.wav", 60U, 60U, 60U);
            auto z1 = make_zone("z1", "g", "c05.wav", 61U, 61U, 61U);
            auto z2 = make_zone("z2", "g", "c09.wav", 62U, 62U, 62U);
            z0.loop.enabled = z1.loop.enabled = z2.loop.enabled = true;
            z0.loop.end_frame = z1.loop.end_frame = z2.loop.end_frame = 16U;
            const auto m = make_manifest("g12", {make_group("g")}, {z0, z1, z2});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G12 bank failed");
            kestrel::MidiSequence midi;
            midi.ppqn = 480U;
            midi.end_tick = 3U;
            midi.tempo_events = {{0U, 333333U}, {1U, 666667U}, {2U, 1560000U}};
            midi.events = {
                ev_note_on(0U, 0U, 0U, 0U, 60U, 100U),
                ev_note_off(1U, 0U, 1U, 0U, 60U),
                ev_note_on(1U, 0U, 2U, 0U, 61U, 100U),
                ev_note_off(2U, 0U, 3U, 0U, 61U),
                ev_note_on(2U, 0U, 4U, 0U, 62U, 100U),
            };
            const auto c = render_and_verify_case(out_dir, "G12_tempo_change.wav", "G12", "", m, *b.bank, midi, base_cfg, 256U);
            require_near(c.buffer.sample(0U, 0U), 0.20 * kSqrtHalf, 1e-5, "G12 frame 0");
            require_near(c.buffer.sample(0U, 32U), 0.20 * kSqrtHalf, 1e-5, "G12 frame 32");
            require_near(c.buffer.sample(0U, 33U), 0.50 * kSqrtHalf, 1e-5, "G12 frame 33");
            require_near(c.buffer.sample(0U, 99U), 0.50 * kSqrtHalf, 1e-5, "G12 frame 99");
            require_near(c.buffer.sample(0U, 100U), 0.90 * kSqrtHalf, 1e-5, "G12 frame 100");
            require_near(c.buffer.sample(0U, 255U), 0.90 * kSqrtHalf, 1e-5, "G12 frame 255");
            originals.push_back(c.entry);
        }

        // G13 — Real Format 1 SMF parsed through parse_midi_bytes() (Sustain -> NoteOff -> NoteOn, 256 frames)
        {
            auto z = make_zone("z", "g", "c04.wav", 60U, 60U, 60U);
            z.loop.enabled = true; z.loop.end_frame = 16U;
            const auto m = make_manifest("g13", {make_group("g")}, {z});
            const auto b = kestrel::load_sample_bank(m, fix, kse_test_budget());
            require(b.ok(), "G13 bank failed");

            auto append_u32_be = [](std::vector<std::uint8_t>& out, const std::uint32_t v) {
                out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
                out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
                out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
                out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
            };
            auto append_u16_be = [](std::vector<std::uint8_t>& out, const std::uint16_t v) {
                out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
                out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
            };
            auto append_chunk = [&](std::vector<std::uint8_t>& out, const char id[4], const std::vector<std::uint8_t>& payload) {
                out.insert(out.end(), id, id + 4);
                append_u32_be(out, static_cast<std::uint32_t>(payload.size()));
                out.insert(out.end(), payload.begin(), payload.end());
            };

            // Track 0: Set Tempo 320,000 us (0x04E200 = 32 frames/tick @ ppqn=480), NoteOn(0), NoteOn(1), EOT(8).
            const std::vector<std::uint8_t> trk0 = {
                0x00U, 0xFFU, 0x51U, 0x03U, 0x04U, 0xE2U, 0x00U,
                0x00U, 0x90U, 0x3CU, 0x64U,
                0x01U, 0x90U, 0x3CU, 0x64U,
                0x07U, 0xFFU, 0x2FU, 0x00U,
            };
            // Track 1: CC64=127 (tick 1), NoteOff(tick 1), EOT(8).
            const std::vector<std::uint8_t> trk1 = {
                0x01U, 0xB0U, 0x40U, 0x7FU,
                0x00U, 0x80U, 0x3CU, 0x00U,
                0x07U, 0xFFU, 0x2FU, 0x00U,
            };
            std::vector<std::uint8_t> smf;
            smf.insert(smf.end(), {'M', 'T', 'h', 'd'});
            append_u32_be(smf, 6U);
            append_u16_be(smf, 1U);   // Format 1
            append_u16_be(smf, 2U);   // 2 tracks
            append_u16_be(smf, 480U); // PPQN = 480
            append_chunk(smf, "MTrk", trk0);
            append_chunk(smf, "MTrk", trk1);

            const auto parsed = kestrel::parse_midi_bytes(smf);
            require(parsed.ok(), "G13 parse_midi_bytes failed");
            require(parsed.stats.format == 1U && parsed.stats.track_count == 2U, "G13 SMF format/track count");
            require(parsed.sequence->end_tick == 8U && parsed.sequence->events.size() == 4U, "G13 parsed end_tick/events");
            const auto& evs = parsed.sequence->events;
            // Verify production parser cross-track same-tick order: Sustain(trk1) -> NoteOff(trk1) -> NoteOn(trk0).
            require(evs[0].tick == 0U && evs[0].track_index == 0U && evs[0].type == kestrel::MidiEventType::NoteOn,
                    "G13 ev[0] must be tick 0 track 0 NoteOn");
            require(evs[1].tick == 1U && evs[1].track_index == 1U && evs[1].type == kestrel::MidiEventType::SustainPedal && evs[1].data2 == 127U,
                    "G13 ev[1] must be tick 1 track 1 Sustain ON");
            require(evs[2].tick == 1U && evs[2].track_index == 1U && evs[2].type == kestrel::MidiEventType::NoteOff,
                    "G13 ev[2] must be tick 1 track 1 NoteOff");
            require(evs[3].tick == 1U && evs[3].track_index == 0U && evs[3].type == kestrel::MidiEventType::NoteOn,
                    "G13 ev[3] must be tick 1 track 0 NoteOn");

            const auto c = render_and_verify_case(out_dir, "G13_cross_track_same_tick.wav", "G13", "", m, *b.bank, *parsed.sequence, base_cfg, 256U);
            require(c.render_report.peak_active_voices == 2U, "G13 must sustain-defer then overlap");
            for (std::size_t f = 0U; f < 32U; ++f) {
                require_near(c.buffer.sample(0U, f), 0.40 * kSqrtHalf, 1e-5, "G13 pre-tick1");
            }
            for (std::size_t f = 32U; f < 256U; ++f) {
                require_near(c.buffer.sample(0U, f), 0.80 * kSqrtHalf, 1e-5, "G13 post-tick1 overlap");
            }
            originals.push_back(c.entry);
        }

        // Write 6 normalized listening copies for Pairs 1, 5, and 6A.
        std::vector<ManifestEntry> all_entries = originals;
        write_normalized_pair(out_dir, g04_root, "G04_pitch_root_norm.wav", g04_oct, "G04_pitch_oct_norm.wav", "Pair 1", all_entries);
        write_normalized_pair(out_dir, g08_single, "G08_single_ref_norm.wav", g08_chord, "G08_polyphony_chord_norm.wav", "Pair 6A", all_entries);
        write_normalized_pair(out_dir, g09_held, "G09_eot_held_norm.wav", g09_deferred, "G09_eot_deferred_norm.wav", "Pair 5", all_entries);

        // Emit 3 mandatory metadata files.
        write_text_file(out_dir / "golden_manifest.json", build_manifest_json(all_entries));
        write_text_file(out_dir / "analysis_summary.md", build_analysis_summary_md(originals));
        write_text_file(out_dir / "LISTENING_INSTRUCTIONS.md", build_listening_instructions_md());

        // Self-verify exact authorized inventory totals: 24 WAVs, 69,712 frames, 559,040 bytes.
        require(originals.size() == 18U, "expected exactly 18 original WAV entries");
        require(all_entries.size() == 24U, "expected exactly 24 total WAV entries");
        std::uint64_t total_frames = 0U;
        std::uint64_t total_bytes = 0U;
        for (const ManifestEntry& e : all_entries) {
            const std::filesystem::path p = out_dir / e.filename;
            require(std::filesystem::exists(p), ("missing WAV file: " + e.filename).c_str());
            total_frames += e.frame_count;
            total_bytes += std::filesystem::file_size(p);
        }
        require(total_frames == 69712U, "total frames across 24 WAVs must equal 69,712");
        require(total_bytes == 559040U, "total byte size across 24 WAVs must equal 559,040");
        require(std::filesystem::exists(out_dir / "golden_manifest.json"), "missing golden_manifest.json");
        require(std::filesystem::exists(out_dir / "analysis_summary.md"), "missing analysis_summary.md");
        require(std::filesystem::exists(out_dir / "LISTENING_INSTRUCTIONS.md"), "missing LISTENING_INSTRUCTIONS.md");

        std::cout << "kestrel_golden_reference_tests: all 24 WAVs (69712 frames, 559040 bytes) verified\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "kestrel_golden_reference_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}
