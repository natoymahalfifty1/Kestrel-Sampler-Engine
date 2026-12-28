#include "kestrel/audio_buffer.hpp"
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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {

constexpr std::uint32_t kRate = 48000U;
constexpr std::size_t kSourceFrames = 72000U;
constexpr std::uint64_t kSongFrames = 480000U;
constexpr std::uint64_t kTailCap = 96000U;

void require(const bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::vector<std::uint8_t> read_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    require(in.good(), "cannot open generated WAV/manifest");
    const auto size = in.tellg();
    require(size >= 0, "cannot size generated file");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    in.seekg(0);
    if (!bytes.empty()) in.read(reinterpret_cast<char*>(bytes.data()), size);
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
    std::array<std::uint32_t, 8> h = {0x6a09e667U,0xbb67ae85U,0x3c6ef372U,0xa54ff53aU,0x510e527fU,0x9b05688cU,0x1f83d9abU,0x5be0cd19U};
    for (std::size_t off = 0; off < msg.size(); off += 64U) {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16U; ++i) w[i] = (std::uint32_t(msg[off+i*4])<<24U)|(std::uint32_t(msg[off+i*4+1])<<16U)|(std::uint32_t(msg[off+i*4+2])<<8U)|msg[off+i*4+3];
        for (std::size_t i = 16; i < 64U; ++i) {
            const auto s0 = rotr(w[i-15],7U)^rotr(w[i-15],18U)^(w[i-15]>>3U);
            const auto s1 = rotr(w[i-2],17U)^rotr(w[i-2],19U)^(w[i-2]>>10U);
            w[i] = w[i-16]+s0+w[i-7]+s1;
        }
        auto [a,b,c,d,e,f,g,hh] = h;
        for (std::size_t i = 0; i < 64U; ++i) {
            const auto s1=rotr(e,6U)^rotr(e,11U)^rotr(e,25U), ch=(e&f)^((~e)&g);
            const auto t1=hh+s1+ch+k[i]+w[i];
            const auto s0=rotr(a,2U)^rotr(a,13U)^rotr(a,22U), maj=(a&b)^(a&c)^(b&c);
            const auto t2=s0+maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=hh;
    }
    std::ostringstream out; out<<std::hex<<std::setfill('0');
    for (auto v:h) out<<std::setw(8)<<v;
    return out.str();
}

struct Metrics { double rms{0}; double peak{0}; std::uint64_t over{0}; };
Metrics measure(const kestrel::AudioBuffer& b) {
    Metrics m{}; double sum=0; std::uint64_t n=0;
    for (std::size_t c=0;c<b.channel_count();++c) for (std::size_t f=0;f<b.frame_count();++f) {
        const double x=b.sample(c,f); require(std::isfinite(x), "non-finite rendered sample");
        m.peak=std::max(m.peak,std::abs(x)); sum+=x*x; ++n; if(std::abs(x)>1.0) ++m.over;
    }
    m.rms=std::sqrt(sum/static_cast<double>(std::max<std::uint64_t>(n,1U))); return m;
}
double window_rms(const kestrel::AudioBuffer& b,const std::size_t first,const std::size_t last) {
    require(first<last&&last<=b.frame_count(),"invalid tail measurement range");
    double sum=0.0;for(std::size_t c=0;c<b.channel_count();++c)for(std::size_t f=first;f<last;++f){const double x=b.sample(c,f);sum+=x*x;}
    return std::sqrt(sum/(static_cast<double>(b.channel_count())*static_cast<double>(last-first)));
}
double db(const double x) { return x>0 ? 20.0*std::log10(x) : -144.0; }
std::string q(std::string_view s) { std::string o="\""; for(char c:s){ if(c=='\"'||c=='\\')o+='\\'; o+=c;} return o+'\"'; }

struct Entry {
    std::string scenario,pair,file,kind,description,settings,hash;
    kestrel::AudioBuffer audio;
    kestrel::RenderReport report{};
    Metrics metrics{};
    double gain_db{0};
};

kestrel::InstrumentManifest make_manifest() {
    kestrel::InstrumentManifest m; m.instrument.id="lst001_aux"; m.instrument.name="LST-001 deterministic harmonic ensemble";
    kestrel::GroupDefinition a; a.id="group_a"; a.name=a.id; a.output_bus="source_a";
    kestrel::GroupDefinition b; b.id="group_b"; b.name=b.id; b.output_bus="source_b";
    m.groups={a,b};
    for (const auto& [id,group,path,key]:std::array<std::tuple<const char*,const char*,const char*,std::uint8_t>,3>{{
             {"zone_a","group_a","source_a.wav",std::uint8_t{60U}},
             {"zone_b","group_b","source_b.wav",std::uint8_t{67U}},
             {"zone_tail","group_b","source_tail.wav",std::uint8_t{33U}}}}) {
        kestrel::ZoneDefinition z; z.id=id; z.group_id=group; z.sample_path=path; z.key_low=key; z.key_high=key; z.root_key=key;
        z.velocity_low=1U; z.velocity_high=127U; z.sample_rate=kRate; z.channel_count=std::uint16_t{2U}; z.frame_count=kSourceFrames; m.zones.push_back(z);
    }
    return m;
}

void write_sources(const std::filesystem::path& dir) {
    for (std::size_t which=0;which<3U;++which) {
        kestrel::AudioBuffer b(2U,kSourceFrames);
        const double base=(which==0U)?220.0:((which==1U)?329.6276:55.0);
        for(std::size_t i=0;i<kSourceFrames;++i){
            const double t=static_cast<double>(i)/kRate;
            const double attack=std::min(1.0,t*8.0), release=std::min(1.0,(1.5-t)*5.0);
            const double env=(which==2U)
                ? std::max(0.0, std::min(1.0, t*20.0) * release)
                : std::max(0.0,attack*release)*(0.68+0.32*std::sin(2.0*std::numbers::pi*2.7*t));
            const double fundamental=std::sin(2.0*std::numbers::pi*base*t);
            const double harmonics=(which==2U)
                ? (0.35*std::sin(2.0*std::numbers::pi*base*2.0*t)+0.15*std::sin(2.0*std::numbers::pi*base*3.0*t))
                : (0.48*std::sin(2.0*std::numbers::pi*base*2.0*t+0.2)+0.27*std::sin(2.0*std::numbers::pi*base*3.0*t+0.7)+0.14*std::sin(2.0*std::numbers::pi*base*5.0*t));
            const double amp=(which==2U)?0.25:0.20;
            const double x=amp*env*(fundamental+harmonics);
            b.set_sample(0U,i,static_cast<float>(x)); b.set_sample(1U,i,static_cast<float>(x*(which==0U?0.82:1.0)));
        }
        const char* fname=(which==0U)?"source_a.wav":((which==1U)?"source_b.wav":"source_tail.wav");
        const auto wr=kestrel::write_wav_float32_file(dir/fname,b,kRate);
        require(wr.ok(),"failed to write deterministic source fixture");
    }
}

kestrel::MidiSequence make_sequence(const bool tail=false) {
    kestrel::MidiSequence s; s.ppqn=480U; s.end_tick=kSongFrames; s.tempo_events={{0U,10000U}};
    const std::array<std::uint8_t,8> keys={60U,67U,60U,67U,60U,67U,60U,67U};
    for(std::size_t i=0;i<keys.size();++i){
        const std::uint64_t start=static_cast<std::uint64_t>(i)*60000U;
        if(tail && i>=6U) continue;
        const std::uint8_t vel=static_cast<std::uint8_t>(78U+(i%3U)*18U);
        s.events.push_back({start,0U,static_cast<std::uint64_t>(2U*i),kestrel::MidiEventType::NoteOn,0U,keys[i],vel});
        s.events.push_back({start+52000U,0U,static_cast<std::uint64_t>(2U*i+1U),kestrel::MidiEventType::NoteOff,0U,keys[i],0U});
    }
    if(tail){ s.events.push_back({456000U,0U,30U,kestrel::MidiEventType::NoteOn,0U,33U,116U}); s.events.push_back({480000U,0U,31U,kestrel::MidiEventType::NoteOff,0U,33U,0U}); }
    return s;
}

kestrel::BusMixerConfig base_config() {
    kestrel::BusMixerConfig c; c.enabled=true;
    c.buses={{"source_a",0.0F,-0.15F,false},{"source_b",-2.0F,0.18F,false}};
    c.aux_buses={{kestrel::BusDefinition{"return_a",-5.0F,0.0F,false}}};
    c.aux_sends={{"send_a","source_a","return_a",-3.0F,kestrel::SendTapPoint::PreFader,true},
                 {"send_b","source_b","return_a",-3.0F,kestrel::SendTapPoint::PreFader,true}};
    return c;
}

struct Rendered { kestrel::AudioBuffer audio; kestrel::RenderReport report; };
Rendered render(const kestrel::InstrumentManifest& m,const kestrel::SampleBank& bank,const kestrel::MidiSequence& seq,kestrel::BusMixerConfig c,bool tail=false) {
    kestrel::OfflineRenderConfig cfg; cfg.block_size=256U; cfg.voice_config.default_envelope.release_ms=90.0F;
    cfg.max_tail_frames=tail?kTailCap:0U; cfg.max_render_frames=kSongFrames+kTailCap; cfg.max_buffer_render_frames=kSongFrames+kTailCap;
    cfg.bus_config=std::move(c);
    auto result=kestrel::render_midi_to_buffer(m,bank,seq,cfg);
    if(!result.ok()) throw std::runtime_error("production offline renderer rejected listening scenario: "+result.error.message);
    return {std::move(*result.buffer),*result.report};
}

void assert_same(const kestrel::AudioBuffer& a,const kestrel::AudioBuffer& b) {
    require(a.channel_count()==b.channel_count()&&a.frame_count()==b.frame_count(),"repeat render dimensions differ");
    for(std::size_t c=0;c<a.channel_count();++c)for(std::size_t f=0;f<a.frame_count();++f)
        require(std::bit_cast<std::uint32_t>(a.sample(c,f))==std::bit_cast<std::uint32_t>(b.sample(c,f)),"repeat render not bitwise deterministic");
}

kestrel::AudioBuffer scaled(const kestrel::AudioBuffer& a,const double gain_db) {
    const float g=static_cast<float>(std::pow(10.0,gain_db/20.0)); kestrel::AudioBuffer out(2U,a.frame_count());
    for(std::size_t c=0;c<2U;++c) {
        for(std::size_t f=0;f<a.frame_count();++f) out.set_sample(c,f,a.sample(c,f)*g);
    }
    return out;
}

Entry entry(std::string sc,std::string pair,std::string file,std::string kind,std::string desc,std::string settings,Rendered r) {
    Entry e; e.scenario=std::move(sc);e.pair=std::move(pair);e.file=std::move(file);e.kind=std::move(kind);e.description=std::move(desc);e.settings=std::move(settings);e.audio=std::move(r.audio);e.report=r.report;e.metrics=measure(e.audio);return e;
}

void append_pair(std::vector<Entry>& es,const std::string& sc,const std::string& pair,const std::string& stem,const std::string& desc,
                 kestrel::BusMixerConfig a,kestrel::BusMixerConfig b,const kestrel::InstrumentManifest& m,const kestrel::SampleBank& bank,const kestrel::MidiSequence& seq,
                 const std::string& setting_a,const std::string& setting_b,bool matched=false,bool tail=false) {
    std::cout<<"[LST] rendering "<<pair<<"\n";
    auto ra=render(m,bank,seq,a,tail), rb=render(m,bank,seq,b,tail);
    auto ra2=render(m,bank,seq,a,tail), rb2=render(m,bank,seq,b,tail); assert_same(ra.audio,ra2.audio);assert_same(rb.audio,rb2.audio);
    auto ea=entry(sc,pair,stem+"_a_native.wav","native",desc,setting_a,std::move(ra));
    auto eb=entry(sc,pair,stem+"_b_native.wav","native",desc,setting_b,std::move(rb));
    double delta=0.0; for(std::size_t c=0;c<2U;++c)for(std::size_t f=0;f<ea.audio.frame_count();++f)delta+=std::abs(ea.audio.sample(c,f)-eb.audio.sample(c,f));
    require(delta>1e-4,"scenario pair produced no measurable output difference");
    es.push_back(std::move(ea));es.push_back(std::move(eb));
    if(matched){
        const std::size_t native_end=es.size();
        const double crest=std::max(db(es[native_end-2].metrics.peak)-db(es[native_end-2].metrics.rms),db(es[native_end-1].metrics.peak)-db(es[native_end-1].metrics.rms));
        const double target=std::min(-20.0,-1.2-crest);
        for(std::size_t j=native_end-2;j<native_end;++j){
            auto& n=es[j]; const double gdb=target-db(n.metrics.rms); Entry x=n; x.file=stem+(j==native_end-2?"_a_matched.wav":"_b_matched.wav"); x.kind="matched_loudness";x.gain_db=gdb;x.audio=scaled(n.audio,gdb);x.metrics=measure(x.audio);
            require(db(x.metrics.peak)<=-1.0,"matched file exceeds -1 dBFS"); es.push_back(std::move(x));
        }
        require(std::abs(db(es[native_end].metrics.rms)-db(es[native_end+1U].metrics.rms))<=0.1,"matched pair RMS mismatch");
    }
}

void write_manifest(const std::filesystem::path& dir,const std::vector<Entry>& es) {
    std::ostringstream o;o<<std::fixed<<std::setprecision(8)<<"{\n  \"schema\": \"KSE-DSP006-LST001-v1\",\n  \"sample_rate\": 48000,\n  \"channels\": 2,\n  \"sample_format\": \"IEEE_FLOAT32\",\n  \"recordings\": [\n";
    for(std::size_t i=0;i<es.size();++i){const auto& e=es[i];
        o<<"    {\"scenario_id\":"<<q(e.scenario)<<",\"pair_id\":"<<q(e.pair)<<",\"filename\":"<<q(e.file)<<",\"classification\":"<<q(e.kind)
         <<",\"description\":"<<q(e.description)<<",\"settings\":"<<q(e.settings)<<",\"sample_rate\":48000,\"channels\":2,\"format\":\"IEEE_FLOAT32\",\"frames\":"<<e.audio.frame_count()
         <<",\"duration_seconds\":"<<static_cast<double>(e.audio.frame_count())/48000.0<<",\"rms\":"<<e.metrics.rms<<",\"rms_dbfs\":"<<db(e.metrics.rms)
         <<",\"peak\":"<<e.metrics.peak<<",\"peak_dbfs\":"<<db(e.metrics.peak)<<",\"applied_gain_db\":"<<e.gain_db<<",\"over_range_samples\":"<<e.metrics.over
         <<",\"sha256\":"<<q(e.hash)<<",\"tail_frames\":"<<e.report.tail_frames<<"}"<<(i+1U<es.size()?",":"")<<"\n";
    }
    o<<"  ]\n}\n";std::ofstream f(dir/"dsp006_aux_listening_manifest.json",std::ios::binary|std::ios::trunc);f<<o.str();require(f.good(),"cannot write listening manifest");
}

std::filesystem::path resolve_output_dir() {
#if defined(_MSC_VER)
    char* raw_env = nullptr;
    std::size_t raw_len = 0U;
    std::filesystem::path out = "golden-artifacts/listening_dsp006_aux";
    if (_dupenv_s(&raw_env, &raw_len, "KESTREL_DSP006_AUX_LISTENING_DIR") == 0 && raw_env != nullptr) {
        if (*raw_env != '\0') {
            out = raw_env;
        }
        std::free(raw_env);
    }
    return out;
#else
    const char* env = std::getenv("KESTREL_DSP006_AUX_LISTENING_DIR");
    return (env != nullptr && *env != '\0')
        ? std::filesystem::path(env)
        : std::filesystem::path("golden-artifacts/listening_dsp006_aux");
#endif
}

void run() {
    const std::filesystem::path out=resolve_output_dir();
    std::filesystem::create_directories(out);
    const auto temp=std::filesystem::temp_directory_path()/("kse_lst001_"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temp); write_sources(temp);
    kestrel::GlobalAudioMemoryBudget budget;
    auto manifest=make_manifest();auto bank_result=kestrel::load_sample_bank(manifest,temp,budget);require(bank_result.ok(),"cannot load deterministic source bank");
    const auto& bank=*bank_result.bank;const auto seq=make_sequence();std::vector<Entry> es;es.reserve(22U);
    auto base=base_config();auto pre=base;pre.buses[0].gain_db=-10.0F;pre.buses[0].pan=0.72F;
    auto post=pre;post.aux_sends[0].tap_point=kestrel::SendTapPoint::PostFader;
    append_pair(es,"LST-001-A","A-tap","A_prefader_postfader","PreFader vs PostFader",pre,post,manifest,bank,seq,"PreFader; source -10 dB/+0.72 pan","PostFader; source -10 dB/+0.72 pan");
    auto off=base;auto on=base;on.aux_buses[0].processing.filter={true,kestrel::FilterMode::LowPass,1450.0F,0.85F};
    append_pair(es,"LST-001-B","B-svf","B_aux_svf","Aux SVF bypass vs low-pass",off,on,manifest,bank,seq,"SVF bypass","SVF low-pass 1450 Hz Q 0.85",true);
    off=base;on=base;on.aux_buses[0].processing.eq.enabled=true;on.aux_buses[0].processing.eq.bands[0]={true,kestrel::EqBandType::Peaking,1250.0F,5.0F,1.1F,1.0F};
    append_pair(es,"LST-001-C","C-eq","C_aux_eq","Aux parametric EQ bypass vs peaking band",off,on,manifest,bank,seq,"Parametric EQ bypass","Band 1 peaking 1250 Hz +5 dB Q 1.1",true);
    off=base;on=base;on.aux_buses[0].processing.compressor.enabled=true;on.aux_buses[0].processing.compressor.threshold_db=-24.0F;on.aux_buses[0].processing.compressor.ratio=4.0F;on.aux_buses[0].processing.compressor.attack_ms=8.0F;on.aux_buses[0].processing.compressor.release_ms=120.0F;
    append_pair(es,"LST-001-D","D-comp","D_aux_compressor","Aux compressor bypass vs active",off,on,manifest,bank,seq,"Compressor bypass","Threshold -24 dB; ratio 4:1; attack 8 ms; release 120 ms",true);
    off=base;on=base;on.aux_buses.push_back({kestrel::BusDefinition{"return_b",-3.0F,0.65F,false}});on.aux_sends.push_back({"send_a_b","source_a","return_b",-2.0F,kestrel::SendTapPoint::PostFader,true});on.aux_sends.push_back({"send_b_b","source_b","return_b",-2.0F,kestrel::SendTapPoint::PreFader,true});on.aux_buses[1].processing.filter={true,kestrel::FilterMode::HighPass,700.0F,0.8F};
    append_pair(es,"LST-001-E","E-returns","E_single_multiple_returns","Single return vs two returns",off,on,manifest,bank,seq,"Two sources to return_a","Two sources to return_a and return_b (-3 dB return, -2 dB sends); return_b high-pass 700 Hz, +0.65 pan");
    {
        const auto& ea = es[es.size() - 2U];
        const auto& eb = es[es.size() - 1U];
        double diff_sq = 0.0;
        const std::size_t n_frames = ea.audio.frame_count();
        for (std::size_t c = 0U; c < 2U; ++c) {
            for (std::size_t f = 0U; f < n_frames; ++f) {
                const double d = static_cast<double>(eb.audio.sample(c, f)) - static_cast<double>(ea.audio.sample(c, f));
                diff_sq += d * d;
            }
        }
        const double diff_rms = std::sqrt(diff_sq / (2.0 * static_cast<double>(n_frames)));
        const double rel_diff_db = db(diff_rms) - db(ea.metrics.rms);
        std::cout << "[LST] E-returns diff_rms=" << db(diff_rms) << " dBFS, rel_to_single=" << rel_diff_db
                  << " dB, eb_peak=" << db(eb.metrics.peak) << " dBFS\n";
        require(rel_diff_db >= -22.0, "Scenario E difference signal weaker than -22 dB relative to single return");
        require(db(eb.metrics.peak) <= -3.0, "Scenario E multiple-return peak exceeds -3.0 dBFS ceiling");
    }
    off=base;on=base;on.aux_buses[0].processing.muted=true;
    append_pair(es,"LST-001-F","F-mute","F_return_unmuted_muted","Aux return unmuted vs muted",off,on,manifest,bank,seq,"Return unmuted","Return muted; static mute");
    off=base;on=base;on.aux_buses[0].processing.pan=0.78F;
    append_pair(es,"LST-001-G","G-pan","G_return_center_panned","Aux return center vs panned",off,on,manifest,bank,seq,"Return center pan","Return pan +0.78; no added widening");
    off=base;on=base;off.aux_buses[0].processing.filter={};on.aux_buses[0].processing.filter={true,kestrel::FilterMode::BandPass,55.0F,10.0F};
    auto tail_manifest=manifest;for(auto& z:tail_manifest.zones)z.sample_end=48000U;
    auto tail_bank_result=kestrel::load_sample_bank(tail_manifest,temp,budget);require(tail_bank_result.ok(),"cannot load shortened tail source bank");
    const auto tail_seq=make_sequence(true);append_pair(es,"LST-001-H","H-tail","H_resonant_tail","Resonant auxiliary tail vs bypass",off,on,tail_manifest,*tail_bank_result.bank,tail_seq,"SVF bypass; max tail 2.0 s","Band-pass 55 Hz Q 10; 55 Hz source; max_tail_frames 96000",false,true);
    require(es.size()==22U,"wrong recording count");
    for(auto& e:es){require(e.audio.channel_count()==2U&&e.audio.frame_count()>=480000U,"clip shorter than ten seconds or not stereo");require(e.metrics.over==0U,"native or matched output contains over-range samples");
        const auto wr=kestrel::write_wav_float32_file(out/e.file,e.audio,kRate);require(wr.ok(),"failed to write listening WAV");
        const auto bytes=read_bytes(out/e.file);e.hash=sha256(bytes);
        const auto decoded=kestrel::decode_wav_file(out/e.file);require(decoded.ok(),"generated WAV failed readback");
        require(decoded.metadata->sample_rate==kRate&&decoded.metadata->channel_count==2U&&decoded.metadata->format==kestrel::WavSampleFormat::Float32&&decoded.metadata->frame_count==e.audio.frame_count(),"WAV metadata mismatch");
        const auto actual=measure(*decoded.buffer);require(std::abs(actual.rms-e.metrics.rms)<2e-7&&std::abs(actual.peak-e.metrics.peak)<2e-7&&actual.over==0U,"WAV sample metrics mismatch");
    }
    const auto& resonant_tail=es.back();
    require(resonant_tail.report.tail_frames>0U,"resonant aux scenario reported no tail");
    require(resonant_tail.report.tail_frames<=kTailCap,"resonant aux tail exceeded configured cap");
    const std::size_t tail_start=static_cast<std::size_t>(resonant_tail.report.eot_frame);
    const double w0_rms = window_rms(resonant_tail.audio, tail_start, tail_start + 4800U);          // 0-100 ms post-EOT
    const double w1_rms = window_rms(resonant_tail.audio, tail_start + 4800U, tail_start + 24000U);  // 100-500 ms post-EOT
    const double w2_rms = window_rms(resonant_tail.audio, tail_start + 24000U, tail_start + 48000U); // 500-1000 ms post-EOT
    const double w_end_rms = window_rms(resonant_tail.audio, resonant_tail.audio.frame_count() - 24000U, resonant_tail.audio.frame_count());
    std::cout << "[LST] H-tail windows: W0(0-100ms)=" << db(w0_rms) << " dBFS, W1(100-500ms)=" << db(w1_rms)
              << " dBFS, W2(500-1000ms)=" << db(w2_rms) << " dBFS, W_end=" << db(w_end_rms)
              << " dBFS, tail_frames=" << resonant_tail.report.tail_frames << "\n";
    require(db(w0_rms) >= -60.0, "resonant aux initial 100ms post-EOT tail below -60 dBFS");
    require(w0_rms > w1_rms && w1_rms > w2_rms && w2_rms > w_end_rms,
            "resonant aux tail energy does not decay monotonically across windows");
    require(db(w_end_rms) < -80.0, "resonant tail remains above -80 dBFS silence threshold at tail boundary");
    require(std::abs(resonant_tail.audio.sample(0U, resonant_tail.audio.frame_count() - 1U)) < 1e-4F &&
            std::abs(resonant_tail.audio.sample(1U, resonant_tail.audio.frame_count() - 1U)) < 1e-4F,
            "resonant tail ends with abrupt discontinuity");
    for(std::size_t i=2U;i<es.size()-2U;i+=2U) if(es[i].kind=="matched_loudness") require(std::abs(db(es[i].metrics.rms)-db(es[i+1U].metrics.rms))<=0.1,"matched pair outside RMS tolerance");
    write_manifest(out,es);
    const auto manifest_path=out/"dsp006_aux_listening_manifest.json";
    const auto manifest_bytes=read_bytes(manifest_path);require(!manifest_bytes.empty(),"manifest is empty");
    const std::string manifest_text(manifest_bytes.begin(),manifest_bytes.end());
    for(const auto& e:es){
        const auto b=read_bytes(out/e.file);require(sha256(b)==e.hash,"generated WAV hash changed during verification");
        require(manifest_text.find(e.file)!=std::string::npos&&manifest_text.find(e.hash)!=std::string::npos,"manifest entry missing filename or SHA-256");
    }
    write_manifest(out,es);require(read_bytes(manifest_path)==manifest_bytes,"manifest regeneration is not deterministic");

    const std::filesystem::path docs_dir = std::filesystem::path(KESTREL_SOURCE_DIR) / "docs";
    const std::filesystem::path inst_src = docs_dir / "KSE-006_DSP-006_LST-001_LISTENING_INSTRUCTIONS.md";
    const std::filesystem::path tmpl_src = docs_dir / "KSE-006_DSP-006_LST-001_RESPONSE_TEMPLATE.md";
    const std::filesystem::path inst_dst = out / "LISTENING_INSTRUCTIONS.md";
    const std::filesystem::path tmpl_dst = out / "DSP006_AUX_LISTENING_RESPONSE_TEMPLATE.md";
    require(std::filesystem::exists(inst_src) && std::filesystem::exists(tmpl_src),
            "canonical listening markdown source files missing under docs/");
    std::filesystem::copy_file(inst_src, inst_dst, std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(tmpl_src, tmpl_dst, std::filesystem::copy_options::overwrite_existing);

    const auto inst_bytes = read_bytes(inst_dst);
    const auto tmpl_bytes = read_bytes(tmpl_dst);
    require(!inst_bytes.empty() && !tmpl_bytes.empty(), "packaged listening markdown files must be non-empty");
    const std::string inst_text(inst_bytes.begin(), inst_bytes.end());
    const std::string tmpl_text(tmpl_bytes.begin(), tmpl_bytes.end());
    for (const char* sc : {"LST-001-A", "LST-001-B", "LST-001-C", "LST-001-D",
                           "LST-001-E", "LST-001-F", "LST-001-G", "LST-001-H"}) {
        require(inst_text.find(sc) != std::string::npos, "LISTENING_INSTRUCTIONS.md missing scenario");
        require(tmpl_text.find(sc) != std::string::npos, "RESPONSE_TEMPLATE.md missing scenario");
    }
    for (const char* field : {"Difference heard:", "Clear difference:", "Clicks, pops, or distortion:",
                              "Unexpected pumping or level changes:", "Stereo behavior correct:",
                              "Tail behavior natural:", "Preferred version:", "Human listening acceptance: Pending"}) {
        require(tmpl_text.find(field) != std::string::npos, "RESPONSE_TEMPLATE.md missing required field");
    }

    std::vector<std::string> expected_files;
    expected_files.reserve(25U);
    for (const auto& e : es) {
        expected_files.push_back(e.file);
    }
    expected_files.emplace_back("dsp006_aux_listening_manifest.json");
    expected_files.emplace_back("LISTENING_INSTRUCTIONS.md");
    expected_files.emplace_back("DSP006_AUX_LISTENING_RESPONSE_TEMPLATE.md");

    std::size_t total_package_files = 0U;
    for (const auto& entry_it : std::filesystem::directory_iterator(out)) {
        require(entry_it.is_regular_file(), "unexpected non-regular entry in listening output directory");
        const std::string fname = entry_it.path().filename().string();
        require(std::find(expected_files.begin(), expected_files.end(), fname) != expected_files.end(),
                "unexpected file in listening output directory");
        ++total_package_files;
    }
    require(total_package_files == 25U, "listening package must contain exact 25 expected files");

    std::error_code ec;std::filesystem::remove_all(temp,ec);
    std::cout<<"[PASS] LST-001 generated and validated "<<es.size()<<" production-rendered WAV recordings in "<<out.string()<<"\n";
}

} // namespace

int main() {
    try { run(); return 0; }
    catch(const std::exception& ex) { std::cerr<<"[FAIL] DSP-006 aux listening pack: "<<ex.what()<<'\n'; return 1; }
}
