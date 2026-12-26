#include "kestrel/platform_windows/wasapi_audio_device.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <new>
#include <sstream>

namespace kestrel::platform_windows {

namespace {

[[nodiscard]] std::string wide_to_utf8(const wchar_t* wstr) {
    if (wstr == nullptr || wstr[0] == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    (void)WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

[[nodiscard]] std::string format_hresult_hex(const std::int32_t hr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0')
        << static_cast<std::uint32_t>(hr);
    return oss.str();
}

[[nodiscard]] std::string format_waveformat_summary(const WAVEFORMATEX* const fmt) {
    if (fmt == nullptr) {
        return "<null>";
    }
    std::ostringstream oss;
    oss << fmt->nSamplesPerSec << "Hz " << fmt->nChannels << "ch "
        << fmt->wBitsPerSample << "bit tag=0x"
        << std::hex << fmt->wFormatTag << std::dec;
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        fmt->cbSize >= (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            oss << " subformat=IEEE_FLOAT";
        } else if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            oss << " subformat=PCM";
        } else {
            oss << " subformat=OTHER";
        }
    }
    return oss.str();
}

[[nodiscard]] std::wstring utf8_to_wide(const std::string& str) {
    if (str.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    (void)MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed);
    return out;
}

class WasapiNotificationClient final : public IMMNotificationClient {
public:
    explicit WasapiNotificationClient(IWasapiNotificationSink* sink) noexcept
        : sink_(sink) {}

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(ref_count_.fetch_add(1U, std::memory_order_relaxed) + 1U);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG next =
            static_cast<ULONG>(ref_count_.fetch_sub(1U, std::memory_order_acq_rel) - 1U);
        if (next == 0U) {
            delete this;
        }
        return next;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *ppvObject = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override {
        if (sink_ != nullptr) {
            sink_->on_device_state_changed();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {
        if (sink_ != nullptr) {
            sink_->on_device_state_changed();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {
        if (sink_ != nullptr) {
            sink_->on_device_state_changed();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(
        EDataFlow flow,
        ERole role,
        LPCWSTR) override {
        if (flow == eRender && role == eConsole && sink_ != nullptr) {
            sink_->on_default_device_changed();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
        return S_OK;
    }

private:
    ~WasapiNotificationClient() = default;

    std::atomic<std::uint32_t> ref_count_{1U};
    IWasapiNotificationSink* sink_{nullptr};
};

class RealWasapiBackend final : public IWasapiBackend {
public:
    ~RealWasapiBackend() override {
        release_client_and_events();
    }

    std::int32_t co_initialize_mta() noexcept override {
        return static_cast<std::int32_t>(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    }

    void co_uninitialize() noexcept override {
        CoUninitialize();
    }

    std::vector<AudioDeviceInfo> enumerate_devices() override {
        std::vector<AudioDeviceInfo> out;
        IMMDeviceEnumerator* enumerator = nullptr;
        HRESULT hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr,
            CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator),
            reinterpret_cast<void**>(&enumerator));
        if (FAILED(hr) || enumerator == nullptr) {
            return out;
        }

        std::wstring default_id;
        IMMDevice* def_dev = nullptr;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &def_dev)) &&
            def_dev != nullptr) {
            LPWSTR def_wstr = nullptr;
            if (SUCCEEDED(def_dev->GetId(&def_wstr)) && def_wstr != nullptr) {
                default_id = def_wstr;
                CoTaskMemFree(def_wstr);
            }
            def_dev->Release();
        }

        IMMDeviceCollection* collection = nullptr;
        hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection);
        if (SUCCEEDED(hr) && collection != nullptr) {
            UINT count = 0U;
            if (SUCCEEDED(collection->GetCount(&count))) {
                for (UINT i = 0U; i < count; ++i) {
                    IMMDevice* dev = nullptr;
                    if (FAILED(collection->Item(i, &dev)) || dev == nullptr) {
                        continue;
                    }
                    AudioDeviceInfo info;
                    LPWSTR id_wstr = nullptr;
                    if (SUCCEEDED(dev->GetId(&id_wstr)) && id_wstr != nullptr) {
                        info.id = wide_to_utf8(id_wstr);
                        info.is_default = (default_id == id_wstr);
                        CoTaskMemFree(id_wstr);
                    }
                    IPropertyStore* props = nullptr;
                    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props != nullptr) {
                        PROPVARIANT var;
                        PropVariantInit(&var);
                        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &var)) &&
                            var.vt == VT_LPWSTR && var.pwszVal != nullptr) {
                            info.name = wide_to_utf8(var.pwszVal);
                        }
                        PropVariantClear(&var);
                        props->Release();
                    }
                    if (!info.id.empty()) {
                        out.push_back(std::move(info));
                    }
                    dev->Release();
                }
            }
            collection->Release();
        }
        enumerator->Release();
        return out;
    }

    std::int32_t open_shared_event_client(
        const std::string& device_id,
        IWasapiNotificationSink* const notification_sink,
        std::uint32_t& out_buffer_frames) override {
        release_client_and_events();
        out_buffer_frames = 0U;
        last_open_detail_.clear();

        HRESULT hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr,
            CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator),
            reinterpret_cast<void**>(&enumerator_));
        if (FAILED(hr) || enumerator_ == nullptr) {
            const std::int32_t err_hr = static_cast<std::int32_t>(FAILED(hr) ? hr : E_FAIL);
            last_open_detail_ = "WASAPI stage=CoCreateInstance(MMDeviceEnumerator) failed (hr=" +
                format_hresult_hex(err_hr) + ")";
            return err_hr;
        }

        if (notification_sink != nullptr) {
            notif_client_ = new (std::nothrow) WasapiNotificationClient(notification_sink);
            if (notif_client_ != nullptr) {
                (void)enumerator_->RegisterEndpointNotificationCallback(notif_client_);
            }
        }

        const char* ep_stage = device_id.empty() ? "GetDefaultAudioEndpoint" : "GetDevice";
        if (device_id.empty()) {
            hr = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &device_);
        } else {
            const std::wstring wide_id = utf8_to_wide(device_id);
            hr = enumerator_->GetDevice(wide_id.c_str(), &device_);
        }
        if (FAILED(hr) || device_ == nullptr) {
            const std::int32_t err_hr = static_cast<std::int32_t>(FAILED(hr) ? hr : E_FAIL);
            last_open_detail_ = std::string("WASAPI stage=") + ep_stage +
                " failed (hr=" + format_hresult_hex(err_hr) + ")";
            release_client_and_events();
            return err_hr;
        }

        hr = device_->Activate(
            __uuidof(IAudioClient),
            CLSCTX_ALL,
            nullptr,
            reinterpret_cast<void**>(&audio_client_));
        if (FAILED(hr) || audio_client_ == nullptr) {
            const std::int32_t err_hr = static_cast<std::int32_t>(FAILED(hr) ? hr : E_FAIL);
            last_open_detail_ = "WASAPI stage=Activate(IAudioClient) failed (hr=" +
                format_hresult_hex(err_hr) + ")";
            release_client_and_events();
            return err_hr;
        }

        // Inspect Windows Audio Engine shared mix format and free with CoTaskMemFree.
        WAVEFORMATEX* mix_format = nullptr;
        hr = audio_client_->GetMixFormat(&mix_format);
        if (FAILED(hr) || mix_format == nullptr) {
            const std::int32_t err_hr = static_cast<std::int32_t>(FAILED(hr) ? hr : E_FAIL);
            if (mix_format != nullptr) {
                CoTaskMemFree(mix_format);
            }
            last_open_detail_ = "WASAPI stage=GetMixFormat failed (hr=" +
                format_hresult_hex(err_hr) + ")";
            release_client_and_events();
            return err_hr;
        }
        const std::string mix_fmt_desc = format_waveformat_summary(mix_format);
        CoTaskMemFree(mix_format);

        // Construct Kestrel core engine format: 48 kHz Float32 Stereo WAVE_FORMAT_EXTENSIBLE.
        WAVEFORMATEXTENSIBLE fmt48k{};
        fmt48k.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        fmt48k.Format.nChannels = 2;
        fmt48k.Format.nSamplesPerSec = 48000;
        fmt48k.Format.wBitsPerSample = 32;
        fmt48k.Format.nBlockAlign = 8;
        fmt48k.Format.nAvgBytesPerSec = 48000 * 8;
        fmt48k.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        fmt48k.Samples.wValidBitsPerSample = 32;
        fmt48k.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        fmt48k.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        const std::string req_fmt_desc = format_waveformat_summary(&fmt48k.Format);

        struct RealFormatNegotiationOps final : public IWasapiFormatNegotiationOps {
            IAudioClient* client{nullptr};
            const WAVEFORMATEX* fmt{nullptr};
            std::int32_t support_hr{kHresultOk};
            std::string closest_desc{"<none>"};
            bool init_called{false};
            std::int32_t init_hr{kHresultOk};
            RealFormatNegotiationOps(IAudioClient* const c, const WAVEFORMATEX* const f) noexcept
                : client(c), fmt(f) {}
            std::int32_t is_format_supported_shared(void** out_closest_match) noexcept override {
                WAVEFORMATEX* closest = nullptr;
                const HRESULT res = client->IsFormatSupported(
                    AUDCLNT_SHAREMODE_SHARED, fmt, &closest);
                support_hr = static_cast<std::int32_t>(res);
                if (closest != nullptr) {
                    closest_desc = format_waveformat_summary(closest);
                }
                *out_closest_match = static_cast<void*>(closest);
                return support_hr;
            }
            void co_task_mem_free(void* const ptr) noexcept override {
                if (ptr != nullptr) {
                    CoTaskMemFree(ptr);
                }
            }
            std::int32_t initialize_shared_48k_event_client() noexcept override {
                init_called = true;
                const DWORD stream_flags =
                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                    AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                    AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
                init_hr = static_cast<std::int32_t>(client->Initialize(
                    AUDCLNT_SHAREMODE_SHARED,
                    stream_flags,
                    0,
                    0,
                    fmt,
                    nullptr));
                return init_hr;
            }
        } neg_ops{audio_client_, &fmt48k.Format};

        const std::int32_t neg_hr = negotiate_and_initialize_48k_shared(neg_ops);
        if (neg_hr != kHresultOk) {
            if (!neg_ops.init_called) {
                last_open_detail_ =
                    "WASAPI stage=IsFormatSupported(SHARED) rejected requested=[" + req_fmt_desc +
                    "] (is_format_supported_hr=" + format_hresult_hex(neg_ops.support_hr) +
                    ", returned_hr=" + format_hresult_hex(neg_hr) +
                    ", mix_format=[" + mix_fmt_desc +
                    "], closest_match=[" + neg_ops.closest_desc + "])";
            } else {
                last_open_detail_ =
                    "WASAPI stage=Initialize(SHARED, EVENTCALLBACK|AUTOCONVERTPCM|SRC_DEFAULT_QUALITY) failed for requested=[" +
                    req_fmt_desc + "] (hr=" + format_hresult_hex(neg_ops.init_hr) +
                    ", mix_format=[" + mix_fmt_desc + "])";
            }
            release_client_and_events();
            return neg_hr;
        }

        UINT32 buf_frames = 0U;
        hr = audio_client_->GetBufferSize(&buf_frames);
        if (FAILED(hr) || buf_frames == 0U) {
            const std::int32_t err_hr = static_cast<std::int32_t>(FAILED(hr) ? hr : E_FAIL);
            last_open_detail_ = "WASAPI stage=GetBufferSize failed (hr=" +
                format_hresult_hex(err_hr) + ")";
            release_client_and_events();
            return err_hr;
        }

        audio_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (audio_event_ == nullptr || stop_event_ == nullptr) {
            const DWORD last_err = GetLastError();
            const std::int32_t err_hr = static_cast<std::int32_t>(HRESULT_FROM_WIN32(last_err));
            last_open_detail_ = "WASAPI stage=CreateEventW failed (hr=" +
                format_hresult_hex(err_hr) + ")";
            release_client_and_events();
            return err_hr;
        }

        hr = audio_client_->SetEventHandle(audio_event_);
        if (FAILED(hr)) {
            const std::int32_t err_hr = static_cast<std::int32_t>(hr);
            last_open_detail_ = "WASAPI stage=SetEventHandle failed (hr=" +
                format_hresult_hex(err_hr) + ")";
            release_client_and_events();
            return err_hr;
        }

        hr = audio_client_->GetService(
            __uuidof(IAudioRenderClient),
            reinterpret_cast<void**>(&render_client_));
        if (FAILED(hr) || render_client_ == nullptr) {
            const std::int32_t err_hr = static_cast<std::int32_t>(FAILED(hr) ? hr : E_FAIL);
            last_open_detail_ = "WASAPI stage=GetService(IAudioRenderClient) failed (hr=" +
                format_hresult_hex(err_hr) + ")";
            release_client_and_events();
            return err_hr;
        }

        out_buffer_frames = static_cast<std::uint32_t>(buf_frames);
        return kHresultOk;
    }

    std::string last_open_failure_detail() const override {
        return last_open_detail_;
    }

    std::int32_t get_current_padding(std::uint32_t& out_padding) noexcept override {
        if (audio_client_ == nullptr) {
            return static_cast<std::int32_t>(E_FAIL);
        }
        UINT32 pad = 0U;
        const HRESULT hr = audio_client_->GetCurrentPadding(&pad);
        out_padding = static_cast<std::uint32_t>(pad);
        return static_cast<std::int32_t>(hr);
    }

    std::int32_t get_buffer(
        const std::uint32_t num_frames,
        float*& out_interleaved_stereo) noexcept override {
        out_interleaved_stereo = nullptr;
        if (render_client_ == nullptr) {
            return static_cast<std::int32_t>(E_FAIL);
        }
        BYTE* raw = nullptr;
        const HRESULT hr = render_client_->GetBuffer(static_cast<UINT32>(num_frames), &raw);
        if (SUCCEEDED(hr)) {
            out_interleaved_stereo = reinterpret_cast<float*>(raw);
        }
        return static_cast<std::int32_t>(hr);
    }

    std::int32_t release_buffer(
        const std::uint32_t num_frames,
        const std::uint32_t flags) noexcept override {
        if (render_client_ == nullptr) {
            return static_cast<std::int32_t>(E_FAIL);
        }
        return static_cast<std::int32_t>(
            render_client_->ReleaseBuffer(static_cast<UINT32>(num_frames), static_cast<DWORD>(flags)));
    }

    std::int32_t start_client() noexcept override {
        if (audio_client_ == nullptr) {
            return static_cast<std::int32_t>(E_FAIL);
        }
        if (stop_event_ != nullptr) {
            (void)ResetEvent(stop_event_);
        }
        return static_cast<std::int32_t>(audio_client_->Start());
    }

    std::int32_t stop_client() noexcept override {
        if (audio_client_ != nullptr) {
            return static_cast<std::int32_t>(audio_client_->Stop());
        }
        return kHresultOk;
    }

    void release_client_and_events() noexcept override {
        if (render_client_ != nullptr) {
            render_client_->Release();
            render_client_ = nullptr;
        }
        if (audio_client_ != nullptr) {
            audio_client_->Release();
            audio_client_ = nullptr;
        }
        if (device_ != nullptr) {
            device_->Release();
            device_ = nullptr;
        }
        if (enumerator_ != nullptr) {
            if (notif_client_ != nullptr) {
                (void)enumerator_->UnregisterEndpointNotificationCallback(notif_client_);
                notif_client_->Release();
                notif_client_ = nullptr;
            }
            enumerator_->Release();
            enumerator_ = nullptr;
        }
        if (audio_event_ != nullptr) {
            CloseHandle(audio_event_);
            audio_event_ = nullptr;
        }
        if (stop_event_ != nullptr) {
            CloseHandle(stop_event_);
            stop_event_ = nullptr;
        }
    }

    WasapiEventWaitResult wait_audio_event(const std::uint32_t timeout_ms) noexcept override {
        if (audio_event_ == nullptr || stop_event_ == nullptr) {
            return WasapiEventWaitResult::Failed;
        }
        const HANDLE handles[2] = {stop_event_, audio_event_};
        const DWORD wait_res = WaitForMultipleObjects(2U, handles, FALSE, timeout_ms);
        if (wait_res == WAIT_OBJECT_0) {
            return WasapiEventWaitResult::StopRequested;
        }
        if (wait_res == WAIT_OBJECT_0 + 1U) {
            return WasapiEventWaitResult::Signaled;
        }
        if (wait_res == WAIT_TIMEOUT) {
            return WasapiEventWaitResult::Timeout;
        }
        return WasapiEventWaitResult::Failed;
    }

    void signal_stop_event() noexcept override {
        if (stop_event_ != nullptr) {
            (void)SetEvent(stop_event_);
        }
    }

    bool mmcss_register(
        const wchar_t* const task_name,
        void*& out_handle,
        std::uint32_t& out_last_error) noexcept override {
        DWORD task_index = 0U;
        HANDLE h = AvSetMmThreadCharacteristicsW(task_name, &task_index);
        if (h == nullptr) {
            out_handle = nullptr;
            out_last_error = static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        out_handle = static_cast<void*>(h);
        out_last_error = 0U;
        return true;
    }

    void mmcss_revert(void* const handle) noexcept override {
        if (handle != nullptr) {
            (void)AvRevertMmThreadCharacteristics(static_cast<HANDLE>(handle));
        }
    }

private:
    IMMDeviceEnumerator* enumerator_{nullptr};
    WasapiNotificationClient* notif_client_{nullptr};
    IMMDevice* device_{nullptr};
    IAudioClient* audio_client_{nullptr};
    IAudioRenderClient* render_client_{nullptr};
    HANDLE audio_event_{nullptr};
    HANDLE stop_event_{nullptr};
    std::string last_open_detail_;
};

} // namespace

std::int32_t negotiate_and_initialize_48k_shared(
    IWasapiFormatNegotiationOps& ops) noexcept {
    void* closest_match = nullptr;
    const std::int32_t support_hr = ops.is_format_supported_shared(&closest_match);
    if (closest_match != nullptr) {
        ops.co_task_mem_free(closest_match);
        closest_match = nullptr;
    }
    if (support_hr == kHresultOk) {
        return ops.initialize_shared_48k_event_client();
    }
    if (support_hr == kHresultFalse) {
        // S_FALSE means the exact 48 kHz Float32 stereo format is not directly
        // supported; per policy we reject rather than silently initializing an
        // unsupported format or converting from an arbitrary closest match.
        return kHresultAudclntEUnsupportedFormat;
    }
    return support_hr;
}

WasapiAudioDevice::WasapiAudioDevice()
    : backend_(std::make_unique<RealWasapiBackend>()) {}

WasapiAudioDevice::WasapiAudioDevice(std::unique_ptr<IWasapiBackend> backend)
    : backend_(std::move(backend)) {}

WasapiAudioDevice::~WasapiAudioDevice() {
    close();
}

std::vector<AudioDeviceInfo> WasapiAudioDevice::enumerate_devices() {
    if (!backend_) {
        return {};
    }
    bool temp_com = false;
    if (!control_com_initialized_) {
        const std::int32_t hr = backend_->co_initialize_mta();
        temp_com = (hr == S_OK || hr == S_FALSE);
    }
    std::vector<AudioDeviceInfo> result = backend_->enumerate_devices();
    if (temp_com) {
        backend_->co_uninitialize();
    }
    return result;
}

AudioDeviceError WasapiAudioDevice::open(
    const LiveHostConfig& config,
    SamplerSession& session,
    LiveMidiEventQueue& event_queue) {
    close();

    if (!backend_ || config.max_block_size == 0U ||
        config.max_block_size > kMaxRenderBlockSize ||
        session.max_block_size() == 0U) {
        return AudioDeviceError{
            AudioDeviceErrorCode::InvalidConfig,
            0,
            "Invalid LiveHostConfig or SamplerSession for WasapiAudioDevice"};
    }

    const std::int32_t com_hr = backend_->co_initialize_mta();
    if (com_hr == S_OK || com_hr == S_FALSE) {
        control_com_initialized_ = true;
    } else {
        return AudioDeviceError{
            AudioDeviceErrorCode::InitializationFailed,
            com_hr,
            "WASAPI stage=CoInitializeEx(COINIT_MULTITHREADED) failed (hr=" +
                format_hresult_hex(com_hr) + ")"};
    }

    std::uint32_t negotiated_frames = 0U;
    const std::int32_t open_hr =
        backend_->open_shared_event_client(config.audio_device_id, this, negotiated_frames);
    if (open_hr != kHresultOk || negotiated_frames == 0U) {
        const std::string detail = backend_->last_open_failure_detail();
        close();
        const AudioDeviceErrorCode code =
            (open_hr == static_cast<std::int32_t>(AUDCLNT_E_UNSUPPORTED_FORMAT))
                ? AudioDeviceErrorCode::UnsupportedFormat
                : AudioDeviceErrorCode::InitializationFailed;
        const std::string msg = !detail.empty()
            ? detail
            : ("WASAPI shared-mode initialization failed (hr=" + format_hresult_hex(open_hr) + ")");
        return AudioDeviceError{code, open_hr, msg};
    }

    try {
        planar_left_.assign(session.max_block_size(), 0.0F);
        planar_right_.assign(session.max_block_size(), 0.0F);
    } catch (const std::bad_alloc&) {
        close();
        return AudioDeviceError{
            AudioDeviceErrorCode::InitializationFailed,
            static_cast<std::int32_t>(E_OUTOFMEMORY),
            "Failed to allocate WASAPI staging buffers"};
    }

    config_ = config;
    session_ = &session;
    queue_ = &event_queue;
    buffer_frames_ = negotiated_frames;
    is_open_ = true;
    consumer_quiesced_.store(true, std::memory_order_release);
    last_error_code_.store(static_cast<std::uint8_t>(AudioDeviceErrorCode::None), std::memory_order_relaxed);
    last_platform_error_.store(0, std::memory_order_relaxed);
    device_invalidated_.store(false, std::memory_order_relaxed);
    default_device_changed_.store(false, std::memory_order_relaxed);
    timing_sample_count_.store(0U, std::memory_order_relaxed);
    timing_last_ns_.store(0U, std::memory_order_relaxed);
    timing_min_ns_.store(std::numeric_limits<std::uint64_t>::max(), std::memory_order_relaxed);
    timing_max_ns_.store(0U, std::memory_order_relaxed);
    timing_total_ns_.store(0U, std::memory_order_relaxed);
    timing_last_estimated_packet_duration_ns_.store(0U, std::memory_order_relaxed);
    timing_over_budget_count_.store(0U, std::memory_order_relaxed);
    timing_wait_timeout_count_.store(0U, std::memory_order_relaxed);
    for (auto& b : timing_histogram_) {
        b.store(0U, std::memory_order_relaxed);
    }
    return AudioDeviceError{};
}

AudioDeviceError WasapiAudioDevice::start() {
    if (!is_open_ || !backend_ || session_ == nullptr || queue_ == nullptr) {
        return AudioDeviceError{
            AudioDeviceErrorCode::InvalidConfig,
            0,
            "WasapiAudioDevice must be opened before start()"};
    }
    if (is_running()) {
        return AudioDeviceError{
            AudioDeviceErrorCode::InvalidConfig,
            0,
            "WasapiAudioDevice is already running"};
    }

    // Pre-fill buffer_frames_ silent frames before Start().
    float* prefill_data = nullptr;
    const std::int32_t gb_hr = backend_->get_buffer(buffer_frames_, prefill_data);
    if (gb_hr != kHresultOk) {
        record_platform_error(gb_hr);
        return AudioDeviceError{
            AudioDeviceErrorCode::BufferError,
            gb_hr,
            "WASAPI silent prefill GetBuffer() failed"};
    }
    if (prefill_data != nullptr) {
        std::memset(
            prefill_data,
            0,
            static_cast<std::size_t>(buffer_frames_) * 2U * sizeof(float));
    }
    const std::int32_t rb_hr = backend_->release_buffer(buffer_frames_, kBufferFlagsSilent);
    if (rb_hr != kHresultOk) {
        record_platform_error(rb_hr);
        return AudioDeviceError{
            AudioDeviceErrorCode::BufferError,
            rb_hr,
            "WASAPI silent prefill ReleaseBuffer() failed"};
    }

    stop_requested_.store(false, std::memory_order_release);
    worker_state_.store(WorkerState::Starting, std::memory_order_release);
    activate_granted_.store(false, std::memory_order_release);
    activate_aborted_.store(false, std::memory_order_release);
    startup_ready_.store(false, std::memory_order_release);
    startup_succeeded_.store(false, std::memory_order_release);
    mmcss_status_.store(static_cast<std::uint8_t>(MmcssStatus::NotAttempted), std::memory_order_release);
    mmcss_last_error_.store(0U, std::memory_order_release);
    consumer_quiesced_.store(false, std::memory_order_release);

    try {
        audio_thread_ = std::thread(&WasapiAudioDevice::audio_thread_main, this);
    } catch (...) {
        worker_state_.store(WorkerState::Idle, std::memory_order_release);
        consumer_quiesced_.store(true, std::memory_order_release);
        return AudioDeviceError{
            AudioDeviceErrorCode::ThreadStartFailed,
            0,
            "Failed to spawn WASAPI audio render thread"};
    }

    // Wait for audio thread COM + MMCSS registration before starting IAudioClient.
    while (!startup_ready_.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    if (!startup_succeeded_.load(std::memory_order_acquire)) {
        activate_aborted_.store(true, std::memory_order_release);
        stop_requested_.store(true, std::memory_order_release);
        backend_->signal_stop_event();
        if (audio_thread_.joinable()) {
            audio_thread_.join();
        }
        const auto err_code = static_cast<AudioDeviceErrorCode>(
            last_error_code_.load(std::memory_order_acquire));
        if (err_code == AudioDeviceErrorCode::InitializationFailed) {
            return AudioDeviceError{
                AudioDeviceErrorCode::InitializationFailed,
                last_platform_error_.load(std::memory_order_acquire),
                "Audio-thread CoInitializeEx(COINIT_MULTITHREADED) failed"};
        }
        return AudioDeviceError{
            AudioDeviceErrorCode::MmcssRegistrationFailed,
            static_cast<std::int32_t>(mmcss_last_error_.load(std::memory_order_acquire)),
            "MMCSS registration failed and degraded scheduling is disabled"};
    }

    const std::int32_t start_hr = backend_->start_client();
    if (start_hr < 0) {
        record_platform_error(start_hr);
        activate_aborted_.store(true, std::memory_order_release);
        (void)stop_and_quiesce();
        return AudioDeviceError{
            AudioDeviceErrorCode::InitializationFailed,
            start_hr,
            "IAudioClient::Start() failed (hr=" + format_hresult_hex(start_hr) + ")"};
    }

    activate_granted_.store(true, std::memory_order_release);
    if (on_before_running_publish_for_test_ != nullptr) {
        on_before_running_publish_for_test_(before_running_hook_ud_);
    }

    WorkerState expected = WorkerState::ReadyWaitActivate;
    if (!worker_state_.compare_exchange_strong(
            expected,
            WorkerState::Running,
            std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        (void)stop_and_quiesce();
        const auto err_code = static_cast<AudioDeviceErrorCode>(
            last_error_code_.load(std::memory_order_acquire));
        const std::int32_t plat_hr = last_platform_error_.load(std::memory_order_acquire);
        return AudioDeviceError{
            (err_code != AudioDeviceErrorCode::None)
                ? err_code
                : AudioDeviceErrorCode::InitializationFailed,
            plat_hr,
            "WASAPI audio worker exited before startup completed"};
    }
    return AudioDeviceError{};
}

bool WasapiAudioDevice::stop_and_quiesce() noexcept {
    activate_aborted_.store(true, std::memory_order_release);
    stop_requested_.store(true, std::memory_order_release);
    if (backend_) {
        backend_->signal_stop_event();
    }
    if (audio_thread_.joinable()) {
        audio_thread_.join();
    }
    const WorkerState ws = worker_state_.load(std::memory_order_acquire);
    if (ws == WorkerState::Running || ws == WorkerState::ReadyWaitActivate || ws == WorkerState::Starting) {
        worker_state_.store(WorkerState::Exited, std::memory_order_release);
    }
    const bool thread_quiesced = consumer_quiesced_.load(std::memory_order_acquire);

    std::int32_t stop_hr = kHresultOk;
    if (backend_) {
        stop_hr = backend_->stop_client();
        if (stop_hr < 0) {
            record_platform_error(stop_hr);
        }
    }
    return thread_quiesced && (stop_hr >= 0);
}

void WasapiAudioDevice::close() noexcept {
    const bool quiesced = stop_and_quiesce();
    if (backend_ && quiesced) {
        backend_->release_client_and_events();
        if (control_com_initialized_) {
            backend_->co_uninitialize();
            control_com_initialized_ = false;
        }
    }
    planar_left_.clear();
    planar_right_.clear();
    buffer_frames_ = 0U;
    session_ = nullptr;
    queue_ = nullptr;
    is_open_ = false;
}

bool WasapiAudioDevice::is_running() const noexcept {
    return worker_state_.load(std::memory_order_acquire) == WorkerState::Running;
}

bool WasapiAudioDevice::is_consumer_quiesced() const noexcept {
    return consumer_quiesced_.load(std::memory_order_acquire);
}

std::uint32_t WasapiAudioDevice::negotiated_buffer_frames() const noexcept {
    return buffer_frames_;
}

AudioOutputTelemetry WasapiAudioDevice::telemetry_snapshot() const noexcept {
    AudioOutputTelemetry t;
    t.callback_count = callback_count_.load(std::memory_order_relaxed);
    t.rendered_frames = rendered_frames_.load(std::memory_order_relaxed);
    t.buffer_too_large_count = buffer_too_large_count_.load(std::memory_order_relaxed);
    t.deadline_miss_count = deadline_miss_count_.load(std::memory_order_relaxed);
    t.device_notification_count = device_notification_count_.load(std::memory_order_relaxed);
    t.mmcss_status = static_cast<MmcssStatus>(mmcss_status_.load(std::memory_order_acquire));
    t.mmcss_last_error = mmcss_last_error_.load(std::memory_order_acquire);
    t.last_platform_error = last_platform_error_.load(std::memory_order_acquire);
    t.last_error_code = static_cast<AudioDeviceErrorCode>(last_error_code_.load(std::memory_order_acquire));
    t.device_invalidated = device_invalidated_.load(std::memory_order_acquire);
    t.default_device_changed = default_device_changed_.load(std::memory_order_acquire);
    return t;
}

WasapiCallbackTimingTelemetry WasapiAudioDevice::timing_telemetry_snapshot() const noexcept {
    WasapiCallbackTimingTelemetry tt;
    tt.sample_count = timing_sample_count_.load(std::memory_order_relaxed);
    tt.last_duration_ns = timing_last_ns_.load(std::memory_order_relaxed);
    const std::uint64_t raw_min = timing_min_ns_.load(std::memory_order_relaxed);
    tt.min_duration_ns = (tt.sample_count == 0U || raw_min == std::numeric_limits<std::uint64_t>::max())
        ? 0U
        : raw_min;
    tt.max_duration_ns = timing_max_ns_.load(std::memory_order_relaxed);
    tt.total_duration_ns = timing_total_ns_.load(std::memory_order_relaxed);
    tt.last_estimated_packet_duration_ns = timing_last_estimated_packet_duration_ns_.load(std::memory_order_relaxed);
    tt.over_estimated_packet_budget_count = timing_over_budget_count_.load(std::memory_order_relaxed);
    tt.wait_timeout_count = timing_wait_timeout_count_.load(std::memory_order_relaxed);
    for (std::size_t i = 0U; i < tt.histogram_buckets.size(); ++i) {
        tt.histogram_buckets[i] = timing_histogram_[i].load(std::memory_order_relaxed);
    }
    return tt;
}

void WasapiAudioDevice::on_default_device_changed() noexcept {
    default_device_changed_.store(true, std::memory_order_release);
    device_notification_count_.fetch_add(1U, std::memory_order_relaxed);
}

void WasapiAudioDevice::on_device_state_changed() noexcept {
    device_notification_count_.fetch_add(1U, std::memory_order_relaxed);
}

void WasapiAudioDevice::record_platform_error(const std::int32_t hr) noexcept {
    last_platform_error_.store(hr, std::memory_order_release);
    if (hr == kHresultAudclntEDeviceInvalidated) {
        last_error_code_.store(
            static_cast<std::uint8_t>(AudioDeviceErrorCode::DeviceInvalidated),
            std::memory_order_release);
        device_invalidated_.store(true, std::memory_order_release);
    } else if (hr == kHresultAudclntEServiceNotRunning) {
        last_error_code_.store(
            static_cast<std::uint8_t>(AudioDeviceErrorCode::ServiceNotRunning),
            std::memory_order_release);
        device_invalidated_.store(true, std::memory_order_release);
    } else {
        last_error_code_.store(
            static_cast<std::uint8_t>(AudioDeviceErrorCode::BufferError),
            std::memory_order_release);
    }
}

void WasapiAudioDevice::audio_thread_main() noexcept {
    const std::int32_t com_hr = backend_->co_initialize_mta();
    if (com_hr != kHresultOk && com_hr != kHresultFalse) {
        last_platform_error_.store(com_hr, std::memory_order_release);
        last_error_code_.store(
            static_cast<std::uint8_t>(AudioDeviceErrorCode::InitializationFailed),
            std::memory_order_release);
        worker_state_.store(WorkerState::Exited, std::memory_order_release);
        startup_succeeded_.store(false, std::memory_order_release);
        startup_ready_.store(true, std::memory_order_release);
        consumer_quiesced_.store(true, std::memory_order_release);
        return;
    }
    const bool com_owned = (com_hr == kHresultOk || com_hr == kHresultFalse);

    void* mmcss_handle = nullptr;
    std::uint32_t mmcss_err = 0U;
    if (backend_->mmcss_register(L"Pro Audio", mmcss_handle, mmcss_err)) {
        mmcss_status_.store(
            static_cast<std::uint8_t>(MmcssStatus::ProAudio),
            std::memory_order_release);
    } else if (backend_->mmcss_register(L"Audio", mmcss_handle, mmcss_err)) {
        mmcss_status_.store(
            static_cast<std::uint8_t>(MmcssStatus::AudioFallback),
            std::memory_order_release);
    } else {
        mmcss_last_error_.store(mmcss_err, std::memory_order_release);
        mmcss_status_.store(
            static_cast<std::uint8_t>(MmcssStatus::Degraded),
            std::memory_order_release);
        if (!config_.allow_degraded_scheduling) {
            worker_state_.store(WorkerState::Exited, std::memory_order_release);
            startup_succeeded_.store(false, std::memory_order_release);
            startup_ready_.store(true, std::memory_order_release);
            if (com_owned) {
                backend_->co_uninitialize();
            }
            consumer_quiesced_.store(true, std::memory_order_release);
            return;
        }
    }

    worker_state_.store(WorkerState::ReadyWaitActivate, std::memory_order_release);
    startup_succeeded_.store(true, std::memory_order_release);
    startup_ready_.store(true, std::memory_order_release);

    while (!activate_granted_.load(std::memory_order_acquire)) {
        if (activate_aborted_.load(std::memory_order_acquire) ||
            stop_requested_.load(std::memory_order_acquire)) {
            if (mmcss_handle != nullptr) {
                backend_->mmcss_revert(mmcss_handle);
            }
            if (com_owned) {
                backend_->co_uninitialize();
            }
            worker_state_.store(WorkerState::Exited, std::memory_order_release);
            consumer_quiesced_.store(true, std::memory_order_release);
            return;
        }
        std::this_thread::yield();
    }

    const std::size_t max_chunk = session_->max_block_size();

    while (!stop_requested_.load(std::memory_order_acquire)) {
        const WasapiEventWaitResult wait_res = backend_->wait_audio_event(100U);
        if (wait_res == WasapiEventWaitResult::StopRequested) {
            break;
        }
        if (wait_res == WasapiEventWaitResult::Timeout) {
            timing_wait_timeout_count_.fetch_add(1U, std::memory_order_relaxed);
            continue;
        }
        if (wait_res == WasapiEventWaitResult::Failed) {
            record_platform_error(static_cast<std::int32_t>(E_FAIL));
            break;
        }

        if (stop_requested_.load(std::memory_order_acquire)) {
            break;
        }

        const auto cb_start = std::chrono::steady_clock::now();

        std::uint32_t padding = 0U;
        const std::int32_t pad_hr = backend_->get_current_padding(padding);
        if (pad_hr != kHresultOk) {
            record_platform_error(pad_hr);
            break;
        }

        if (padding >= buffer_frames_) {
            continue;
        }
        const std::uint32_t available = buffer_frames_ - padding;

        float* interleaved = nullptr;
        const std::int32_t gb_hr = backend_->get_buffer(available, interleaved);
        if (gb_hr == kHresultAudclntEBufferTooLarge) {
            buffer_too_large_count_.fetch_add(1U, std::memory_order_relaxed);
            continue;
        }
        if (gb_hr != kHresultOk || interleaved == nullptr) {
            record_platform_error(gb_hr);
            break;
        }

        std::size_t remaining = static_cast<std::size_t>(available);
        std::size_t out_frame_offset = 0U;
        while (remaining > 0U) {
            const std::size_t chunk = std::min(remaining, max_chunk);
            const std::span<float> left_span(planar_left_.data(), chunk);
            const std::span<float> right_span(planar_right_.data(), chunk);
            RenderBlockTelemetry tel{};
            if (!session_->render_block(*queue_, left_span, right_span, tel)) {
                std::fill(left_span.begin(), left_span.end(), 0.0F);
                std::fill(right_span.begin(), right_span.end(), 0.0F);
            }

            float* dst = interleaved + (out_frame_offset * 2U);
            for (std::size_t f = 0U; f < chunk; ++f) {
                dst[f * 2U] = left_span[f];
                dst[f * 2U + 1U] = right_span[f];
            }

            out_frame_offset += chunk;
            remaining -= chunk;
        }

        const std::int32_t rb_hr = backend_->release_buffer(available, 0U);
        if (rb_hr != kHresultOk) {
            record_platform_error(rb_hr);
            break;
        }

        const auto cb_end = std::chrono::steady_clock::now();
        const std::uint64_t cb_ns = static_cast<std::uint64_t>(
            std::max<std::int64_t>(
                0,
                std::chrono::duration_cast<std::chrono::nanoseconds>(cb_end - cb_start).count()));
        const std::uint64_t packet_duration_ns =
            (static_cast<std::uint64_t>(available) * 1000000000ULL) / 48000ULL;

        timing_last_estimated_packet_duration_ns_.store(packet_duration_ns, std::memory_order_relaxed);
        timing_last_ns_.store(cb_ns, std::memory_order_relaxed);
        timing_total_ns_.fetch_add(cb_ns, std::memory_order_relaxed);
        timing_sample_count_.fetch_add(1U, std::memory_order_relaxed);
        if (packet_duration_ns > 0U && cb_ns > packet_duration_ns) {
            timing_over_budget_count_.fetch_add(1U, std::memory_order_relaxed);
        }
        {
            std::uint64_t prev_min = timing_min_ns_.load(std::memory_order_relaxed);
            while (cb_ns < prev_min &&
                   !timing_min_ns_.compare_exchange_weak(
                       prev_min, cb_ns, std::memory_order_relaxed)) {}
            std::uint64_t prev_max = timing_max_ns_.load(std::memory_order_relaxed);
            while (cb_ns > prev_max &&
                   !timing_max_ns_.compare_exchange_weak(
                       prev_max, cb_ns, std::memory_order_relaxed)) {}
        }
        std::size_t bucket = 5U;
        if (cb_ns < 250000ULL) {
            bucket = 0U;
        } else if (cb_ns < 500000ULL) {
            bucket = 1U;
        } else if (cb_ns < 1000000ULL) {
            bucket = 2U;
        } else if (cb_ns < 2000000ULL) {
            bucket = 3U;
        } else if (cb_ns < 5000000ULL) {
            bucket = 4U;
        }
        timing_histogram_[bucket].fetch_add(1U, std::memory_order_relaxed);

        callback_count_.fetch_add(1U, std::memory_order_relaxed);
        rendered_frames_.fetch_add(available, std::memory_order_relaxed);
    }

    if (mmcss_handle != nullptr) {
        backend_->mmcss_revert(mmcss_handle);
    }
    if (com_owned) {
        backend_->co_uninitialize();
    }
    worker_state_.store(WorkerState::Exited, std::memory_order_release);
    consumer_quiesced_.store(true, std::memory_order_release);
}

} // namespace kestrel::platform_windows
