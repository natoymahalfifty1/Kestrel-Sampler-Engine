#include "kestrel/audio_buffer.hpp"
#include "kestrel/convolution_ir.hpp"
#include "kestrel/global_audio_memory_budget.hpp"
#include "kestrel/instrument_manifest.hpp"
#include "kestrel/midi_file.hpp"
#include "kestrel/offline_renderer.hpp"
#include "kestrel/sample_bank.hpp"
#include "kestrel/wav_reader.hpp"
#include "kestrel/wav_writer.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr std::uint32_t kRate = 48000U;
constexpr double kTargetMatchedDbfs = -20.0;
constexpr double kMaxMatchedRmsDiffDb = 0.1;

void require(const bool ok, const char* msg) {
    if (!ok) {
        throw std::runtime_error(msg);
    }
}

std::vector<std::uint8_t> read_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    require(in.good(), "cannot open generated file");
    const auto sz = in.tellg();
    require(sz >= 0, "cannot size generated file");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(sz));
    in.seekg(0);
    if (!bytes.empty()) {
        in.read(reinterpret_cast<char*>(bytes.data()), sz);
    }
    require(in.good(), "cannot read generated file");
    return bytes;
}

std::string sha256(const std::vector<std::uint8_t>& input) {
    static constexpr std::array<std::uint32_t, 64> k = {
        0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
        0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
        0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
        0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
        0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
        0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
        0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
        0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U};
    auto rotr = [](std::uint32_t x, const std::uint32_t n) { return (x >> n) | (x << (32U - n)); };
    std::vector<std::uint8_t> msg(input);
    const std::uint64_t bits = static_cast<std::uint64_t>(msg.size()) * 8U;
    msg.push_back(0x80U);
    while ((msg.size() % 64U) != 56U) msg.push_back(0U);
    for (int shift = 56; shift >= 0; shift -= 8) msg.push_back(static_cast<std::uint8_t>(bits >> shift));
    std::array<std::uint32_t, 8> h = {
        0x6a09e667U,0xbb67ae85U,0x3c6ef372U,0xa54ff53aU,0x510e527fU,0x9b05688cU,0x1f83d9abU,0x5be0cd19U};
    for (std::size_t off = 0U; off < msg.size(); off += 64U) {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0U; i < 16U; ++i) {
            w[i] = (std::uint32_t(msg[off + i * 4U]) << 24U) | (std::uint32_t(msg[off + i * 4U + 1U]) << 16U) |
                   (std::uint32_t(msg[off + i * 4U + 2U]) << 8U) | msg[off + i * 4U + 3U];
        }
        for (std::size_t i = 16U; i < 64U; ++i) {
            const auto s0 = rotr(w[i - 15U], 7U) ^ rotr(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
            const auto s1 = rotr(w[i - 2U], 17U) ^ rotr(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
            w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
        }
        auto [a, b, c, d, e, f, g, hh] = h;
        for (std::size_t i = 0U; i < 64U; ++i) {
            const auto s1 = rotr(e, 6U) ^ rotr(e, 11U) ^ rotr(e, 25U);
            const auto ch = (e & f) ^ ((~e) & g);
            const auto t1 = hh + s1 + ch + k[i] + w[i];
            const auto s0 = rotr(a, 2U) ^ rotr(a, 13U) ^ rotr(a, 22U);
            const auto maj = (a & b) ^ (a & c) ^ (b & c);
            const auto t2 = s0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (const auto v : h) out << std::setw(8) << v;
    return out.str();
}

struct Metrics final {
    double rms{0.0};
    double peak{0.0};
};

Metrics measure_window(const kestrel::AudioBuffer& buf, const std::size_t start, const std::size_t end) {
    require(end > start && end <= buf.frame_count(), "invalid measurement window");
    double sum_sq = 0.0;
    double peak = 0.0;
    for (std::size_t f = start; f < end; ++f) {
        for (std::size_t c = 0U; c < buf.channel_count(); ++c) {
            const float s = buf.sample(c, f);
            require(std::isfinite(s), "non-finite sample in listening render");
            const double d = static_cast<double>(s);
            sum_sq += d * d;
            peak = std::max(peak, std::fabs(d));
        }
    }
    const double n = static_cast<double>((end - start) * buf.channel_count());
    return Metrics{std::sqrt(sum_sq / n), peak};
}

double to_dbfs(const double linear) {
    return 20.0 * std::log10(std::max(linear, 1e-12));
}

void write_buffer_wav(const std::filesystem::path& path, const kestrel::AudioBuffer& buf) {
    const auto res = kestrel::write_wav_float32_file(path, buf, kRate);
    require(res.ok(), "write_wav_float32_file failed");
}

kestrel::AudioBuffer scale_buffer(const kestrel::AudioBuffer& src, const float gain) {
    kestrel::AudioBuffer dst(src.channel_count(), src.frame_count());
    for (std::size_t c = 0U; c < src.channel_count(); ++c) {
        for (std::size_t f = 0U; f < src.frame_count(); ++f) {
            dst.set_sample(c, f, src.sample(c, f) * gain);
        }
    }
    return dst;
}

std::vector<float> synth_ir_samples(
    const std::size_t frames,
    const kestrel::IrChannelLayout layout,
    const std::uint32_t seed,
    const double decay_rate,
    const bool stereo_asymmetric,
    const bool truestereo_crossfeed) {
    const std::uint16_t ch = (layout == kestrel::IrChannelLayout::Mono) ? 1U :
                             (layout == kestrel::IrChannelLayout::Stereo ? 2U : 4U);
    std::vector<float> out(frames * ch, 0.0F);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> dist(-1.0F, 1.0F);
    for (std::size_t f = 0U; f < frames; ++f) {
        const double t = static_cast<double>(f) / static_cast<double>(kRate);
        const double env = std::exp(-decay_rate * t);
        for (std::uint16_t c = 0U; c < ch; ++c) {
            float v = dist(rng) * static_cast<float>(0.04 * env);
            if (stereo_asymmetric && c == 1U) {
                v *= static_cast<float>(std::exp(-1.5 * t));
            }
            if (truestereo_crossfeed && (c == 1U || c == 2U)) {
                v *= 0.6F; // L->R and R->L crossfeed paths
            }
            out[f * ch + c] = v;
        }
    }
    // Early reflections / direct tap
    if (frames > 0U) {
        out[0] = 0.25F;
        if (ch >= 2U) out[1] = stereo_asymmetric ? 0.1F : 0.22F;
        if (ch == 4U) {
            out[0] = 0.25F; out[1] = 0.1F; out[2] = 0.1F; out[3] = 0.25F;
        }
    }
    return out;
}

struct PackEntry final {
    std::string file;
    std::string scenario;
    std::string layout;
    std::size_t ir_frames{0U};
    std::uint32_t seed{0U};
    std::uint64_t frame_count{0U};
    std::uint64_t eot_frame{0U};
    std::uint64_t tail_frames{0U};
    double rms_dbfs{0.0};
    double peak_dbfs{0.0};
    double matched_gain_db{0.0};
    bool is_matched{false};
    std::string sha256_hex;
};

std::filesystem::path resolve_out_dir() {
#ifdef _MSC_VER
    char* val = nullptr;
    std::size_t len = 0U;
    std::filesystem::path result = std::filesystem::current_path() / "listening_dsp007_convolution";
    if (_dupenv_s(&val, &len, "KESTREL_DSP007_LISTENING_DIR") == 0 && val != nullptr) {
        if (val[0] != '\0') {
            result = std::filesystem::path(val);
        }
        std::free(val);
    }
    return result;
#else
    const char* env_out = std::getenv("KESTREL_DSP007_LISTENING_DIR");
    return (env_out != nullptr && env_out[0] != '\0')
        ? std::filesystem::path(env_out)
        : std::filesystem::current_path() / "listening_dsp007_convolution";
#endif
}

void run() {
    const std::filesystem::path out_dir = resolve_out_dir();
    const std::filesystem::path temp = out_dir / "_tmp_src";
    std::error_code ec;
    std::filesystem::remove_all(out_dir, ec);
    std::filesystem::create_directories(temp);

    // Deterministic harmonic stereo source sample (1.5 s) with 5 ms (240-frame) raised-cosine fade-in
    const std::size_t src_frames = 72000U;
    constexpr std::size_t kFadeInFrames = 240U; // 5 ms at 48 kHz
    kestrel::AudioBuffer src_buf(2U, src_frames);
    for (std::size_t f = 0U; f < src_frames; ++f) {
        const double t = static_cast<double>(f) / static_cast<double>(kRate);
        const double env = std::exp(-3.0 * t);
        const double fade = (f < kFadeInFrames)
            ? (0.5 * (1.0 - std::cos(std::numbers::pi * static_cast<double>(f) / static_cast<double>(kFadeInFrames))))
            : 1.0;
        const float l = static_cast<float>(0.25 * env * fade * (std::sin(2.0 * std::numbers::pi * 220.0 * t) +
                                                                 0.4 * std::sin(2.0 * std::numbers::pi * 440.0 * t)));
        const float r = static_cast<float>(0.25 * env * fade * (std::sin(2.0 * std::numbers::pi * 220.0 * t + 0.5) +
                                                                 0.4 * std::sin(2.0 * std::numbers::pi * 660.0 * t)));
        src_buf.set_sample(0U, f, l);
        src_buf.set_sample(1U, f, r);
    }
    require(src_buf.sample(0U, 0U) == 0.0F && src_buf.sample(1U, 0U) == 0.0F,
            "tone.wav sample 0 must be exactly silent on both channels");
    write_buffer_wav(temp / "tone.wav", src_buf);

    kestrel::InstrumentManifest manifest{};
    manifest.schema_version = kestrel::kCurrentManifestSchemaVersion;
    manifest.instrument.id = "dsp007_listening";
    manifest.instrument.name = "DSP-007 Synthetic Listening";
    kestrel::GroupDefinition grp{};
    grp.id = "g0";
    grp.output_bus = "bus_1";
    manifest.groups.push_back(grp);
    manifest.buses.push_back(kestrel::BusDefinition{"bus_1", 0.0F, 0.0F, false, {}});
    kestrel::ZoneDefinition z{};
    z.id = "z0";
    z.group_id = "g0";
    z.sample_path = "tone.wav";
    z.key_low = 0U; z.key_high = 127U; z.root_key = 60U;
    z.velocity_low = 1U; z.velocity_high = 127U;
    manifest.zones.push_back(z);

    kestrel::GlobalAudioMemoryBudget budget;
    const auto bank_res = kestrel::load_sample_bank(manifest, temp, budget);
    require(bank_res.ok(), "load_sample_bank failed");

    auto make_midi = [](const std::vector<kestrel::MidiEvent>& notes, const std::uint64_t eot_tick) {
        kestrel::MidiSequence mf{};
        mf.ppqn = 480U;
        mf.tempo_events.push_back({0U, 500000U}); // 50 frames/tick at 48 kHz
        mf.events = notes;
        mf.end_tick = eot_tick;
        return mf;
    };

    const auto phrase_midi = make_midi(
        {{0U, 0U, 0U, kestrel::MidiEventType::NoteOn, 0U, 60U, 110U},
         {300U, 0U, 1U, kestrel::MidiEventType::NoteOff, 0U, 60U, 0U},
         {480U, 0U, 2U, kestrel::MidiEventType::NoteOn, 0U, 64U, 100U},
         {780U, 0U, 3U, kestrel::MidiEventType::NoteOff, 0U, 64U, 0U},
         {960U, 0U, 4U, kestrel::MidiEventType::NoteOn, 0U, 67U, 115U},
         {1300U, 0U, 5U, kestrel::MidiEventType::NoteOff, 0U, 67U, 0U}},
        1920U); // EOT at 2.0 s (96,000 frames)

    const auto tail_midi = make_midi(
        {{0U, 0U, 0U, kestrel::MidiEventType::NoteOn, 0U, 60U, 120U},
         {959U, 0U, 1U, kestrel::MidiEventType::NoteOff, 0U, 60U, 0U}},
        960U); // EOT at 1.0 s (48,000 frames)

    kestrel::ConvolutionIrRegistry reg;
    auto prep_ir = [&](std::vector<float> samples, std::uint16_t ch, kestrel::IrChannelLayout layout) {
        kestrel::ConvolutionIrSource s{};
        s.interleaved_samples = std::move(samples);
        s.sample_rate = kRate;
        s.channel_count = ch;
        s.layout = layout;
        const auto r = kestrel::prepare_impulse_response(s, reg);
        require(r.ok(), "IR prep failed");
        return r.ir;
    };

    const auto ir_dirac = prep_ir({1.0F}, 1U, kestrel::IrChannelLayout::Mono);
    const auto ir_short = prep_ir(synth_ir_samples(19200U, kestrel::IrChannelLayout::Stereo, 1002U, 18.0, false, false), 2U, kestrel::IrChannelLayout::Stereo);
    const auto ir_long = prep_ir(synth_ir_samples(120000U, kestrel::IrChannelLayout::Stereo, 1003U, 3.0, false, false), 2U, kestrel::IrChannelLayout::Stereo);
    const auto ir_exp = prep_ir(synth_ir_samples(72000U, kestrel::IrChannelLayout::Mono, 1004U, 4.5, false, false), 1U, kestrel::IrChannelLayout::Mono);
    const auto ir_sep = prep_ir(synth_ir_samples(38400U, kestrel::IrChannelLayout::Stereo, 1005U, 8.0, true, false), 2U, kestrel::IrChannelLayout::Stereo);
    const auto ir_ts4 = prep_ir(synth_ir_samples(38400U, kestrel::IrChannelLayout::TrueStereo4, 1006U, 8.0, false, true), 4U, kestrel::IrChannelLayout::TrueStereo4);
    const auto ir_tail = prep_ir(synth_ir_samples(144000U, kestrel::IrChannelLayout::Stereo, 1008U, 2.5, false, false), 2U, kestrel::IrChannelLayout::Stereo);

    std::vector<PackEntry> entries;

    auto render_and_record = [&](const std::string& base_name,
                                 const std::string& scenario,
                                 const std::string& layout_str,
                                 const std::size_t ir_frames,
                                 const std::uint32_t seed,
                                 const kestrel::MidiSequence& midi,
                                 const kestrel::BusMixerConfig& bus_cfg,
                                 const bool write_native,
                                 const bool write_matched) {
        kestrel::OfflineRenderConfig cfg{};
        cfg.block_size = 512U;
        cfg.max_tail_frames = 200000U;
        cfg.voice_config.sample_rate = static_cast<double>(kRate);
        cfg.voice_config.max_voices = 4U;
        cfg.bus_config = bus_cfg;

        const auto res = kestrel::render_midi_to_buffer(manifest, *bank_res.bank, midi, cfg);
        require(res.ok(), "render_midi_to_buffer failed");
        const std::size_t win_end = static_cast<std::size_t>(std::min<std::uint64_t>(res.report->eot_frame, res.buffer->frame_count()));
        const Metrics m_nat = measure_window(*res.buffer, 0U, win_end);
        require(m_nat.peak <= 0.99, "native peak exceeded 0.99");

        auto save_wav = [&](const std::string& fname, const kestrel::AudioBuffer& buf, const double gain_db, const bool matched) {
            const auto fpath = out_dir / fname;
            write_buffer_wav(fpath, buf);
            const auto bytes = read_bytes(fpath);
            const std::string hash = sha256(bytes);
            const auto dec = kestrel::decode_wav_file(fpath);
            require(dec.ok() && dec.metadata->sample_rate == kRate && dec.metadata->channel_count == 2U &&
                        dec.metadata->frame_count == buf.frame_count(), "WAV readback validation failed");
            const Metrics m_win = measure_window(*dec.buffer, 0U, win_end);
            const double rms_db = to_dbfs(m_win.rms);
            const double peak_db = to_dbfs(m_win.peak);
            if (matched) {
                require(std::fabs(rms_db - kTargetMatchedDbfs) <= kMaxMatchedRmsDiffDb,
                        "matched loudness outside -20.0 dBFS +- 0.1 dB");
                require(m_win.peak <= 0.99, "matched peak exceeded 0.99");
            }
            entries.push_back(PackEntry{
                fname, scenario, layout_str, ir_frames, seed, buf.frame_count(),
                res.report->eot_frame, res.report->tail_frames, rms_db, peak_db, gain_db, matched, hash});
        };

        if (write_native) {
            save_wav(base_name + "_native.wav", *res.buffer, 0.0, false);
        }
        if (write_matched) {
            const double target_lin = std::pow(10.0, kTargetMatchedDbfs / 20.0);
            const double gain = target_lin / std::max(m_nat.rms, 1e-12);
            const double gain_db = 20.0 * std::log10(gain);
            const auto scaled = scale_buffer(*res.buffer, static_cast<float>(gain));
            save_wav(base_name + "_matched.wav", scaled, gain_db, true);
        }
        return *res.report;
    };

    // 00: Dry control (matched) + Option A full-mix reference for Dirac (dry + 512-frame delayed -6 dB dry)
    double dirac_max_abs_err = 0.0;
    double dirac_rms_err = 0.0;
    {
        kestrel::BusMixerConfig b{};
        render_and_record("00_dry_control", "dry_control", "None", 0U, 0U, phrase_midi, b, false, true);

        kestrel::OfflineRenderConfig cfg{};
        cfg.block_size = 512U;
        cfg.max_tail_frames = 200000U;
        cfg.voice_config.sample_rate = static_cast<double>(kRate);
        cfg.voice_config.max_voices = 4U;
        const auto dry_res = kestrel::render_midi_to_buffer(manifest, *bank_res.bank, phrase_midi, cfg);
        require(dry_res.ok(), "dry reference render failed");

        const float wet_trim_lin = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
        const std::size_t ref_frames = dry_res.buffer->frame_count();
        kestrel::AudioBuffer expected_full_mix(2U, ref_frames);
        for (std::size_t f = 0U; f < ref_frames; ++f) {
            for (std::size_t c = 0U; c < 2U; ++c) {
                const float dry_s = dry_res.buffer->sample(c, f);
                const float wet_s = (f >= 512U) ? (dry_res.buffer->sample(c, f - 512U) * wet_trim_lin) : 0.0F;
                expected_full_mix.set_sample(c, f, dry_s + wet_s);
            }
        }
        const auto fpath = out_dir / "01_dirac_expected_full_mix_native.wav";
        write_buffer_wav(fpath, expected_full_mix);
        const auto bytes = read_bytes(fpath);
        const std::string hash = sha256(bytes);
        const auto dec = kestrel::decode_wav_file(fpath);
        require(dec.ok() && dec.metadata->frame_count == ref_frames, "Dirac full-mix ref WAV readback failed");
        const Metrics m_ref = measure_window(*dec.buffer, 0U, ref_frames);
        entries.push_back(PackEntry{
            "01_dirac_expected_full_mix_native.wav", "dirac_expected_full_mix", "None",
            0U, 0U, ref_frames, dry_res.report->eot_frame, 0U,
            to_dbfs(m_ref.rms), to_dbfs(m_ref.peak), 0.0, false, hash});

        // Compare 01_dirac_native.wav sample-by-sample against expected_full_mix
        kestrel::OfflineRenderConfig dirac_cfg = cfg;
        dirac_cfg.bus_config.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux0";
        aux.convolution.enabled = true;
        aux.convolution.ir = ir_dirac;
        aux.convolution.wet_trim_db = -6.0F;
        dirac_cfg.bus_config.aux_buses.push_back(aux);
        dirac_cfg.bus_config.aux_sends.push_back({"s0", "bus_1", "aux0", 0.0F, kestrel::SendTapPoint::PreFader, true});
        const auto dirac_res = kestrel::render_midi_to_buffer(manifest, *bank_res.bank, phrase_midi, dirac_cfg);
        require(dirac_res.ok() && dirac_res.buffer->frame_count() == ref_frames, "Dirac render comparison failed");

        double sq_err = 0.0;
        for (std::size_t f = 0U; f < ref_frames; ++f) {
            for (std::size_t c = 0U; c < 2U; ++c) {
                const double diff = static_cast<double>(dirac_res.buffer->sample(c, f)) -
                                    static_cast<double>(expected_full_mix.sample(c, f));
                dirac_max_abs_err = std::max(dirac_max_abs_err, std::fabs(diff));
                sq_err += diff * diff;
            }
        }
        dirac_rms_err = std::sqrt(sq_err / static_cast<double>(ref_frames * 2U));
        require(dirac_max_abs_err < 1e-5 && dirac_rms_err < 1e-6,
                "01_dirac_native must match dry + 512-delayed -6 dB dry within 1e-5 max / 1e-6 RMS");
        std::cout << "[DIRAC] full-mix ref check: max_abs_err=" << dirac_max_abs_err
                  << ", rms_err=" << dirac_rms_err << "\n";
    }
    // 01..06: Single-return scenarios
    auto make_single_cfg = [](const std::shared_ptr<const kestrel::PreparedImpulseResponse>& ir, const float wet_db = -3.0F) {
        kestrel::BusMixerConfig b{};
        b.enabled = true;
        kestrel::AuxBusDefinition aux{};
        aux.processing.id = "aux0";
        aux.convolution.enabled = true;
        aux.convolution.ir = ir;
        aux.convolution.wet_trim_db = wet_db;
        b.aux_buses.push_back(aux);
        b.aux_sends.push_back({"s0", "bus_1", "aux0", 0.0F, kestrel::SendTapPoint::PreFader, true});
        return b;
    };

    render_and_record("01_dirac", "dirac_identity", "Mono", 1U, 0U, phrase_midi, make_single_cfg(ir_dirac, -6.0F), true, false);
    render_and_record("02_short_room", "short_room", "Stereo", 19200U, 1002U, phrase_midi, make_single_cfg(ir_short), true, true);
    render_and_record("03_long_room", "long_room", "Stereo", 120000U, 1003U, phrase_midi, make_single_cfg(ir_long), true, true);
    render_and_record("04_exp_decay", "exponential_decay", "Mono", 72000U, 1004U, phrase_midi, make_single_cfg(ir_exp), true, true);
    render_and_record("05_stereo_separation", "stereo_separation", "Stereo", 38400U, 1005U, phrase_midi, make_single_cfg(ir_sep), true, true);
    render_and_record("06_truestereo4_crossfeed", "truestereo4_crossfeed", "TrueStereo4", 38400U, 1006U, phrase_midi, make_single_cfg(ir_ts4), true, true);

    // 07: Multi-return convolution (short panned left, long panned right)
    {
        kestrel::BusMixerConfig b{};
        b.enabled = true;
        kestrel::AuxBusDefinition a0{}, a1{};
        a0.processing.id = "aux_short"; a0.processing.pan = -0.5F;
        a0.convolution.enabled = true; a0.convolution.ir = ir_short; a0.convolution.wet_trim_db = -4.0F;
        a1.processing.id = "aux_long"; a1.processing.pan = 0.5F;
        a1.convolution.enabled = true; a1.convolution.ir = ir_long; a1.convolution.wet_trim_db = -4.0F;
        b.aux_buses = {a0, a1};
        b.aux_sends = {{"s0", "bus_1", "aux_short", 0.0F, kestrel::SendTapPoint::PreFader, true},
                       {"s1", "bus_1", "aux_long", 0.0F, kestrel::SendTapPoint::PreFader, true}};
        render_and_record("07_multi_return", "multi_return", "Stereo+Stereo", 120000U, 1003U, phrase_midi, b, true, false);
    }

    // 08: Tail continuation after input ends
    {
        const auto rep = render_and_record("08_tail_continuation", "tail_continuation", "Stereo", 144000U, 1008U,
                                           tail_midi, make_single_cfg(ir_tail), true, false);
        require(rep.tail_frames > 140000U && !rep.tail_budget_exhausted, "tail continuation did not complete cleanly");
    }

    // Write deterministic manifest JSON
    const auto manifest_path = out_dir / "dsp007_convolution_listening_manifest.json";
    {
        std::ofstream mfs(manifest_path, std::ios::trunc);
        require(mfs.good(), "cannot write listening manifest");
        mfs << "{\n  \"sample_rate\": 48000,\n  \"channels\": 2,\n  \"matched_target_dbfs\": -20.0,\n"
            << std::scientific << std::setprecision(6)
            << "  \"dirac_full_mix_max_abs_err\": " << dirac_max_abs_err << ",\n"
            << "  \"dirac_full_mix_rms_err\": " << dirac_rms_err << ",\n"
            << std::fixed << "  \"files\": [\n";
        for (std::size_t i = 0U; i < entries.size(); ++i) {
            const auto& e = entries[i];
            mfs << "    {\n"
                << "      \"file\": \"" << e.file << "\",\n"
                << "      \"scenario\": \"" << e.scenario << "\",\n"
                << "      \"ir_layout\": \"" << e.layout << "\",\n"
                << "      \"ir_frames\": " << e.ir_frames << ",\n"
                << "      \"ir_seed\": " << e.seed << ",\n"
                << "      \"frame_count\": " << e.frame_count << ",\n"
                << "      \"eot_frame\": " << e.eot_frame << ",\n"
                << "      \"tail_frames\": " << e.tail_frames << ",\n"
                << std::fixed << std::setprecision(4)
                << "      \"rms_dbfs\": " << e.rms_dbfs << ",\n"
                << "      \"peak_dbfs\": " << e.peak_dbfs << ",\n"
                << "      \"matched_gain_db\": " << e.matched_gain_db << ",\n"
                << "      \"matched\": " << (e.is_matched ? "true" : "false") << ",\n"
                << "      \"sha256\": \"" << e.sha256_hex << "\"\n"
                << "    }" << (i + 1U < entries.size() ? "," : "") << "\n";
        }
        mfs << "  ]\n}\n";
    }

    // Copy listening instructions and response template
    const std::filesystem::path docs_dir = std::filesystem::path(KESTREL_SOURCE_DIR) / "docs";
    std::filesystem::copy_file(
        docs_dir / "KSE-006_DSP-007_LISTENING_INSTRUCTIONS.md",
        out_dir / "LISTENING_INSTRUCTIONS.md",
        std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(
        docs_dir / "KSE-006_DSP-007_LISTENING_RESPONSE_TEMPLATE.md",
        out_dir / "DSP007_LISTENING_RESPONSE_TEMPLATE.md",
        std::filesystem::copy_options::overwrite_existing);

    std::filesystem::remove_all(temp, ec);
    std::cout << "[PASS] DSP-007e listening pack generated and validated (" << entries.size()
              << " WAV files) in " << out_dir.string() << "\n";
}

} // namespace

int main() {
    try {
        run();
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[FAIL] DSP-007e listening pack: " << ex.what() << "\n";
        return 1;
    }
}
