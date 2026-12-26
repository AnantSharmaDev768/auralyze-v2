#include "wasapi_duplex.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <mmdeviceapi.h>
    #include <audioclient.h>
    #include <avrt.h>
    #include <functiondiscoverykeys_devpkey.h>
    #include <ks.h>
    #include <ksmedia.h>
#endif

namespace auralyze::bridge
{

namespace
{

[[nodiscard]] bool is_all_digits(std::string_view sv) noexcept
{
    if (sv.empty())
    {
        return false;
    }
    for (char ch : sv)
    {
        if (ch < '0' || ch > '9')
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool contains_icase(std::string_view haystack, std::string_view needle) noexcept
{
    if (needle.empty())
    {
        return true;
    }
    if (needle.size() > haystack.size())
    {
        return false;
    }
    for (std::size_t i = 0; i <= haystack.size() - needle.size(); ++i)
    {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j)
        {
            const auto a = static_cast<unsigned char>(haystack[i + j]);
            const auto b = static_cast<unsigned char>(needle[j]);
            if (std::tolower(a) != std::tolower(b))
            {
                match = false;
                break;
            }
        }
        if (match)
        {
            return true;
        }
    }
    return false;
}

#ifdef _WIN32

template <typename T>
class ComPtr
{
public:
    ComPtr() noexcept = default;
    ~ComPtr() noexcept { reset(); }

    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    void reset() noexcept
    {
        if (ptr_ != nullptr)
        {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

    [[nodiscard]] T* get() const noexcept { return ptr_; }
    [[nodiscard]] T* operator->() const noexcept { return ptr_; }
    [[nodiscard]] T** put() noexcept
    {
        reset();
        return &ptr_;
    }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

private:
    T* ptr_{nullptr};
};

class HandleGuard
{
public:
    explicit HandleGuard(HANDLE h = nullptr) noexcept : h_(h) {}
    ~HandleGuard() noexcept { reset(); }

    HandleGuard(const HandleGuard&) = delete;
    HandleGuard& operator=(const HandleGuard&) = delete;

    HandleGuard(HandleGuard&& other) noexcept : h_(other.h_) { other.h_ = nullptr; }
    HandleGuard& operator=(HandleGuard&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            h_ = other.h_;
            other.h_ = nullptr;
        }
        return *this;
    }

    void reset(HANDLE h = nullptr) noexcept
    {
        if (h_ != nullptr && h_ != INVALID_HANDLE_VALUE)
        {
            CloseHandle(h_);
        }
        h_ = h;
    }

    [[nodiscard]] HANDLE get() const noexcept { return h_; }
    explicit operator bool() const noexcept
    {
        return h_ != nullptr && h_ != INVALID_HANDLE_VALUE;
    }

private:
    HANDLE h_{nullptr};
};

class CoInitGuard
{
public:
    explicit CoInitGuard(DWORD coinit = COINIT_MULTITHREADED) noexcept
    {
        const HRESULT hr = CoInitializeEx(nullptr, coinit);
        should_uninit_ = (hr == S_OK || hr == S_FALSE);
        ok_ = should_uninit_ || (hr == RPC_E_CHANGED_MODE);
    }
    ~CoInitGuard() noexcept
    {
        if (should_uninit_)
        {
            CoUninitialize();
        }
    }

    CoInitGuard(const CoInitGuard&) = delete;
    CoInitGuard& operator=(const CoInitGuard&) = delete;

    [[nodiscard]] bool ok() const noexcept { return ok_; }

private:
    bool ok_{false};
    bool should_uninit_{false};
};

class MmcssGuard
{
public:
    explicit MmcssGuard(const wchar_t* task_name) noexcept
    {
        DWORD task_index = 0;
        handle_ = AvSetMmThreadCharacteristicsW(task_name, &task_index);
    }
    ~MmcssGuard() noexcept
    {
        if (handle_ != nullptr)
        {
            AvRevertMmThreadCharacteristics(handle_);
            handle_ = nullptr;
        }
    }

    MmcssGuard(const MmcssGuard&) = delete;
    MmcssGuard& operator=(const MmcssGuard&) = delete;

private:
    HANDLE handle_{nullptr};
};

[[nodiscard]] std::string wide_to_utf8(const wchar_t* wstr)
{
    if (wstr == nullptr || wstr[0] == L'\0')
    {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1)
    {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

[[nodiscard]] std::wstring utf8_to_wide(std::string_view str)
{
    if (str.empty())
    {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
    if (needed <= 0)
    {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed);
    return out;
}

[[nodiscard]] std::string format_hresult(std::string_view prefix, HRESULT hr)
{
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), " (HRESULT=0x%08lX)", static_cast<unsigned long>(hr));
    return std::string(prefix) + buf;
}

[[nodiscard]] std::string get_device_friendly_name(IMMDevice* device)
{
    ComPtr<IPropertyStore> store;
    if (FAILED(device->OpenPropertyStore(STGM_READ, store.put())) || !store)
    {
        return "Unknown Device";
    }
    PROPVARIANT var{};
    PropVariantInit(&var);
    std::string name = "Unknown Device";
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &var)) && var.vt == VT_LPWSTR)
    {
        name = wide_to_utf8(var.pwszVal);
    }
    PropVariantClear(&var);
    return name;
}

[[nodiscard]] bool enumerate_flow(IMMDeviceEnumerator* enumerator,
                                  EDataFlow flow,
                                  std::vector<AudioDeviceInfo>& out_list,
                                  std::string& out_error)
{
    out_list.clear();

    std::string default_id;
    {
        ComPtr<IMMDevice> def_dev;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, def_dev.put())) && def_dev)
        {
            LPWSTR raw_id = nullptr;
            if (SUCCEEDED(def_dev->GetId(&raw_id)) && raw_id != nullptr)
            {
                default_id = wide_to_utf8(raw_id);
                CoTaskMemFree(raw_id);
            }
        }
    }

    ComPtr<IMMDeviceCollection> coll;
    const HRESULT hr = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, coll.put());
    if (FAILED(hr) || !coll)
    {
        out_error = format_hresult("EnumAudioEndpoints failed", hr);
        return false;
    }

    UINT count = 0;
    coll->GetCount(&count);
    out_list.reserve(count);

    for (UINT i = 0; i < count; ++i)
    {
        ComPtr<IMMDevice> dev;
        if (FAILED(coll->Item(i, dev.put())) || !dev)
        {
            continue;
        }
        AudioDeviceInfo info{};
        LPWSTR raw_id = nullptr;
        if (SUCCEEDED(dev->GetId(&raw_id)) && raw_id != nullptr)
        {
            info.id = wide_to_utf8(raw_id);
            CoTaskMemFree(raw_id);
        }
        info.name = get_device_friendly_name(dev.get());
        info.is_default = (!default_id.empty() && info.id == default_id);
        out_list.push_back(std::move(info));
    }
    return true;
}

[[nodiscard]] bool select_device(const std::vector<AudioDeviceInfo>& list,
                                 std::string_view selector,
                                 AudioDeviceInfo& out_info)
{
    if (list.empty() || selector.empty())
    {
        return false;
    }
    if (is_all_digits(selector))
    {
        std::size_t idx = 0;
        for (char ch : selector)
        {
            idx = idx * 10u + static_cast<std::size_t>(ch - '0');
        }
        if (idx < list.size())
        {
            out_info = list[idx];
            return true;
        }
        return false;
    }
    for (const auto& info : list)
    {
        if (contains_icase(info.name, selector))
        {
            out_info = info;
            return true;
        }
    }
    return false;
}

[[nodiscard]] WAVEFORMATEXTENSIBLE make_f32_stereo_format(std::uint32_t sample_rate) noexcept
{
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = 2;
    wf.Format.nSamplesPerSec = sample_rate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = 8; // 2 * 4 bytes
    wf.Format.nAvgBytesPerSec = sample_rate * 8u;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return wf;
}

[[nodiscard]] ClockSample read_audio_clock_sample(IAudioClock* clock, UINT64 freq) noexcept
{
    ClockSample sample{};
    if (clock == nullptr || freq == 0u)
    {
        return sample;
    }
    UINT64 pos = 0;
    UINT64 qpc_100ns = 0;
    if (SUCCEEDED(clock->GetPosition(&pos, &qpc_100ns)))
    {
        sample.device_pos = static_cast<std::uint64_t>(pos);
        sample.device_freq = static_cast<std::uint64_t>(freq);
        sample.qpc_pos = static_cast<std::uint64_t>(qpc_100ns);
        sample.valid = 1u;
    }
    return sample;
}

#endif // _WIN32

} // namespace

struct WasapiDuplexEngine::Impl
{
#ifdef _WIN32
    ComPtr<IMMDevice> capture_device;
    ComPtr<IMMDevice> render_device;
    ComPtr<IAudioClient> capture_client_base;
    ComPtr<IAudioClient> render_client_base;
    ComPtr<IAudioCaptureClient> capture_client;
    ComPtr<IAudioRenderClient> render_client;
    ComPtr<IAudioClock> capture_clock;
    ComPtr<IAudioClock> render_clock;
    UINT64 capture_clock_freq{0};
    UINT64 render_clock_freq{0};

    HandleGuard capture_event;
    HandleGuard render_event;

    UINT32 capture_buffer_frames{0};
    UINT32 render_buffer_frames{0};
    std::uint32_t period_ms{20};
    std::uint32_t preroll_frames{0};
    std::size_t active_render_period_frames{480u};
    std::uint32_t fault_inject_stall_ms{0};

    BridgePcmRing bridge_ring{};
    RingTrimState trim_state{};
    std::vector<float> render_scratch{}; // pre-allocated before threads start

    RenderProcessFn process_fn{nullptr};
    void* user_data{nullptr};
    SoakCounters* counters{nullptr};
    ipc::TripleBuffer<ClockSample>* capture_clock_tb{nullptr};
    ipc::TripleBuffer<ClockSample>* render_clock_tb{nullptr};

    std::atomic<bool> stop_flag{false};
    std::thread capture_thread;
    std::thread render_thread;

    void capture_thread_main() noexcept
    {
        CoInitGuard com(COINIT_MULTITHREADED);
        MmcssGuard mmcss(L"Pro Audio");

        const DWORD wait_timeout_ms = std::max<DWORD>(20u, static_cast<DWORD>(period_ms * 2u));
        bool is_first_packet = true;

        while (!stop_flag.load(std::memory_order_acquire))
        {
            const DWORD wait_res = WaitForSingleObject(capture_event.get(), wait_timeout_ms);
            if (stop_flag.load(std::memory_order_acquire))
            {
                break;
            }
            if (wait_res != WAIT_OBJECT_0 && wait_res != WAIT_TIMEOUT)
            {
                break;
            }

            const auto cb_start = std::chrono::steady_clock::now();
            if (counters != nullptr)
            {
                counters->capture_callbacks.fetch_add(1u, std::memory_order_relaxed);
            }

            // Drain all available capture packets dynamically.
            UINT32 packet_frames = 0;
            bool got_any_packet = false;
            while (!stop_flag.load(std::memory_order_acquire) &&
                   SUCCEEDED(capture_client->GetNextPacketSize(&packet_frames)) &&
                   packet_frames > 0u)
            {
                BYTE* p_data = nullptr;
                UINT32 num_frames = 0;
                DWORD flags = 0;
                const HRESULT hr = capture_client->GetBuffer(
                    &p_data, &num_frames, &flags, nullptr, nullptr);
                if (FAILED(hr))
                {
                    break;
                }
                got_any_packet = true;

                if (counters != nullptr)
                {
                    record_capture_packet(*counters,
                                          static_cast<std::uint64_t>(num_frames),
                                          static_cast<std::uint32_t>(flags),
                                          is_first_packet);
                }
                is_first_packet = false;

                std::size_t dropped = 0u;
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0u || p_data == nullptr)
                {
                    // Guard #2: NEVER read from pData when AUDCLNT_BUFFERFLAGS_SILENT is set.
                    dropped = bridge_ring.push_zeros(static_cast<std::size_t>(num_frames));
                }
                else
                {
                    dropped = bridge_ring.push(reinterpret_cast<const float*>(p_data),
                                               static_cast<std::size_t>(num_frames));
                }
                if (counters != nullptr)
                {
                    record_capture_overrun(*counters, dropped);
                }

                (void)capture_client->ReleaseBuffer(num_frames);
            }

            if (got_any_packet && capture_clock_tb != nullptr && capture_clock)
            {
                const ClockSample cs =
                    read_audio_clock_sample(capture_clock.get(), capture_clock_freq);
                if (cs.valid != 0u)
                {
                    capture_clock_tb->publish(cs);
                }
            }

            const auto cb_end = std::chrono::steady_clock::now();
            if (counters != nullptr && got_any_packet)
            {
                const auto elapsed_us = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(cb_end - cb_start).count());
                atomic_update_max(counters->max_capture_cb_us, elapsed_us);
            }
        }
    }

    void render_thread_main() noexcept
    {
        CoInitGuard com(COINIT_MULTITHREADED);
        MmcssGuard mmcss(L"Pro Audio");

        const DWORD wait_timeout_ms = std::max<DWORD>(20u, static_cast<DWORD>(period_ms * 2u));
        const auto start_time = std::chrono::steady_clock::now();
        bool stall_injected = false;
        bool preroll_done = false;
        const std::size_t scratch_max_frames = render_scratch.size() / 2u;

        while (!stop_flag.load(std::memory_order_acquire))
        {
            const DWORD wait_res = WaitForSingleObject(render_event.get(), wait_timeout_ms);
            if (stop_flag.load(std::memory_order_acquire))
            {
                break;
            }
            if (wait_res != WAIT_OBJECT_0 && wait_res != WAIT_TIMEOUT)
            {
                break;
            }

            // Optional one-shot hardware soak fault-injection stall (default 0 = off).
            if (fault_inject_stall_ms > 0u && !stall_injected)
            {
                const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start_time).count();
                if (elapsed_ms >= 2000)
                {
                    stall_injected = true;
                    std::this_thread::sleep_for(std::chrono::milliseconds(fault_inject_stall_ms));
                }
            }

            const auto cb_start = std::chrono::steady_clock::now();
            if (counters != nullptr)
            {
                counters->render_callbacks.fetch_add(1u, std::memory_order_relaxed);
            }

            UINT32 padding_frames = 0;
            if (FAILED(render_client_base->GetCurrentPadding(&padding_frames)))
            {
                continue;
            }
            if (padding_frames >= render_buffer_frames)
            {
                continue;
            }
            const UINT32 avail_write = render_buffer_frames - padding_frames;

            if (!preroll_done && bridge_ring.available_read() >= static_cast<std::size_t>(preroll_frames))
            {
                preroll_done = true;
            }

            BYTE* p_data = nullptr;
            if (FAILED(render_client->GetBuffer(avail_write, &p_data)) || p_data == nullptr)
            {
                continue;
            }

            const std::size_t frames = static_cast<std::size_t>(avail_write);
            auto* out_f32 = reinterpret_cast<float*>(p_data);
            std::size_t missing_frames = 0u;

            if (!preroll_done)
            {
                std::memset(out_f32, 0, frames * 2u * sizeof(float));
                if (counters != nullptr)
                {
                    counters->current_ring_fill.store(
                        static_cast<std::uint64_t>(bridge_ring.available_read()),
                        std::memory_order_relaxed);
                }
            }
            else
            {
                // Process in chunks bounded by pre-allocated render_scratch (zero heap allocs).
                std::size_t offset = 0u;
                while (offset < frames)
                {
                    const std::size_t chunk = std::min(frames - offset, scratch_max_frames);
                    if (counters != nullptr)
                    {
                        missing_frames += pop_with_trim_and_fade(
                            bridge_ring,
                            render_scratch.data(),
                            chunk,
                            static_cast<std::size_t>(preroll_frames),
                            active_render_period_frames,
                            preroll_done,
                            trim_state,
                            *counters);
                    }
                    else
                    {
                        missing_frames += bridge_ring.pop(render_scratch.data(), chunk);
                    }
                    if (process_fn != nullptr)
                    {
                        process_fn(render_scratch.data(), chunk, user_data);
                    }
                    std::memcpy(out_f32 + offset * 2u,
                                render_scratch.data(),
                                chunk * 2u * sizeof(float));
                    offset += chunk;
                }
            }

            (void)render_client->ReleaseBuffer(avail_write, 0u);

            if (counters != nullptr)
            {
                counters->render_frames_device.fetch_add(
                    static_cast<std::uint64_t>(avail_write), std::memory_order_relaxed);
                record_render_tick(*counters, padding_frames, preroll_done, missing_frames);
            }

            if (render_clock_tb != nullptr && render_clock)
            {
                const ClockSample rs =
                    read_audio_clock_sample(render_clock.get(), render_clock_freq);
                if (rs.valid != 0u)
                {
                    render_clock_tb->publish(rs);
                }
            }

            const auto cb_end = std::chrono::steady_clock::now();
            if (counters != nullptr)
            {
                const auto elapsed_us = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(cb_end - cb_start).count());
                atomic_update_max(counters->max_render_cb_us, elapsed_us);
            }
        }
    }
#endif // _WIN32
};

bool enumerate_wasapi_devices(std::vector<AudioDeviceInfo>& out_capture,
                              std::vector<AudioDeviceInfo>& out_render,
                              std::string& out_error)
{
#ifdef _WIN32
    CoInitGuard com(COINIT_MULTITHREADED);
    if (!com.ok())
    {
        out_error = "CoInitializeEx failed.";
        return false;
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    const HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator),
                                        nullptr,
                                        CLSCTX_ALL,
                                        __uuidof(IMMDeviceEnumerator),
                                        reinterpret_cast<void**>(enumerator.put()));
    if (FAILED(hr) || !enumerator)
    {
        out_error = format_hresult("CoCreateInstance(MMDeviceEnumerator) failed", hr);
        return false;
    }

    if (!enumerate_flow(enumerator.get(), eCapture, out_capture, out_error))
    {
        return false;
    }
    if (!enumerate_flow(enumerator.get(), eRender, out_render, out_error))
    {
        return false;
    }
    return true;
#else
    out_capture.clear();
    out_render.clear();
    out_error = "Native WASAPI bridge is only supported on Windows.";
    return false;
#endif
}

WasapiDuplexEngine::WasapiDuplexEngine() noexcept = default;

WasapiDuplexEngine::~WasapiDuplexEngine() noexcept
{
    stop();
}

bool WasapiDuplexEngine::start(const WasapiDuplexConfig& config,
                               RenderProcessFn process_fn,
                               void* user_data,
                               SoakCounters* counters,
                               ipc::TripleBuffer<ClockSample>* capture_clock_tb,
                               ipc::TripleBuffer<ClockSample>* render_clock_tb,
                               std::string& out_error)
{
    stop();

#ifdef _WIN32
    CoInitGuard com(COINIT_MULTITHREADED);
    if (!com.ok())
    {
        out_error = "CoInitializeEx failed.";
        return false;
    }

    std::vector<AudioDeviceInfo> cap_list;
    std::vector<AudioDeviceInfo> ren_list;
    if (!enumerate_wasapi_devices(cap_list, ren_list, out_error))
    {
        return false;
    }

    AudioDeviceInfo cap_info{};
    if (!select_device(cap_list, config.capture_selector, cap_info))
    {
        out_error = "Capture device '" + config.capture_selector +
                    "' not found. Run 'auralyze_bridge --list'.";
        return false;
    }

    AudioDeviceInfo ren_info{};
    if (!select_device(ren_list, config.render_selector, ren_info))
    {
        out_error = "Playback device '" + config.render_selector +
                    "' not found. Run 'auralyze_bridge --list'.";
        return false;
    }

    auto* impl = new (std::nothrow) Impl();
    if (impl == nullptr)
    {
        out_error = "Out of memory allocating WASAPI engine state.";
        return false;
    }

    auto cleanup_on_fail = [&]() {
        if (impl->capture_client_base)
        {
            (void)impl->capture_client_base->Stop();
        }
        if (impl->render_client_base)
        {
            (void)impl->render_client_base->Stop();
        }
        delete impl;
    };

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator),
                                  nullptr,
                                  CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(enumerator.put()));
    if (FAILED(hr) || !enumerator)
    {
        out_error = format_hresult("CoCreateInstance(MMDeviceEnumerator) failed", hr);
        cleanup_on_fail();
        return false;
    }

    const std::wstring cap_id_w = utf8_to_wide(cap_info.id);
    const std::wstring ren_id_w = utf8_to_wide(ren_info.id);
    hr = enumerator->GetDevice(cap_id_w.c_str(), impl->capture_device.put());
    if (FAILED(hr) || !impl->capture_device)
    {
        out_error = format_hresult("Failed to open capture IMMDevice", hr);
        cleanup_on_fail();
        return false;
    }
    hr = enumerator->GetDevice(ren_id_w.c_str(), impl->render_device.put());
    if (FAILED(hr) || !impl->render_device)
    {
        out_error = format_hresult("Failed to open render IMMDevice", hr);
        cleanup_on_fail();
        return false;
    }

    hr = impl->capture_device->Activate(
        __uuidof(IAudioClient), CLSCTX_ALL, nullptr,
        reinterpret_cast<void**>(impl->capture_client_base.put()));
    if (FAILED(hr) || !impl->capture_client_base)
    {
        out_error = format_hresult("Capture Activate(IAudioClient) failed", hr);
        cleanup_on_fail();
        return false;
    }
    hr = impl->render_device->Activate(
        __uuidof(IAudioClient), CLSCTX_ALL, nullptr,
        reinterpret_cast<void**>(impl->render_client_base.put()));
    if (FAILED(hr) || !impl->render_client_base)
    {
        out_error = format_hresult("Render Activate(IAudioClient) failed", hr);
        cleanup_on_fail();
        return false;
    }

    // Guard #3: Query default engine periods and size buffers to prevent false starvation.
    REFERENCE_TIME cap_default_hns = 100000; // 10 ms fallback
    REFERENCE_TIME ren_default_hns = 100000;
    (void)impl->capture_client_base->GetDevicePeriod(&cap_default_hns, nullptr);
    (void)impl->render_client_base->GetDevicePeriod(&ren_default_hns, nullptr);

    const REFERENCE_TIME req_period_hns =
        static_cast<REFERENCE_TIME>(std::max<std::uint32_t>(1u, config.period_ms)) * 10000LL;
    const REFERENCE_TIME kMinBufHns = 400000LL; // 40 ms minimum prevents false padding==0 starvation
    const REFERENCE_TIME cap_buf_hns =
        std::max({req_period_hns * 2LL, cap_default_hns * 3LL, kMinBufHns});
    const REFERENCE_TIME ren_buf_hns =
        std::max({req_period_hns * 2LL, ren_default_hns * 3LL, kMinBufHns});

    const WAVEFORMATEXTENSIBLE wf = make_f32_stereo_format(config.sample_rate);
    const DWORD stream_flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                               AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                               AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

    hr = impl->capture_client_base->Initialize(
        AUDCLNT_SHAREMODE_SHARED, stream_flags, cap_buf_hns, 0, &wf.Format, nullptr);
    if (FAILED(hr))
    {
        out_error = format_hresult("Capture IAudioClient::Initialize failed", hr);
        cleanup_on_fail();
        return false;
    }

    hr = impl->render_client_base->Initialize(
        AUDCLNT_SHAREMODE_SHARED, stream_flags, ren_buf_hns, 0, &wf.Format, nullptr);
    if (FAILED(hr))
    {
        out_error = format_hresult("Render IAudioClient::Initialize failed", hr);
        cleanup_on_fail();
        return false;
    }

    impl->capture_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    impl->render_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!impl->capture_event || !impl->render_event)
    {
        out_error = "CreateEventW failed for WASAPI event callbacks.";
        cleanup_on_fail();
        return false;
    }

    hr = impl->capture_client_base->SetEventHandle(impl->capture_event.get());
    if (FAILED(hr))
    {
        out_error = format_hresult("Capture SetEventHandle failed", hr);
        cleanup_on_fail();
        return false;
    }
    hr = impl->render_client_base->SetEventHandle(impl->render_event.get());
    if (FAILED(hr))
    {
        out_error = format_hresult("Render SetEventHandle failed", hr);
        cleanup_on_fail();
        return false;
    }

    hr = impl->capture_client_base->GetBufferSize(&impl->capture_buffer_frames);
    if (FAILED(hr) || impl->capture_buffer_frames == 0u)
    {
        out_error = format_hresult("Capture GetBufferSize failed", hr);
        cleanup_on_fail();
        return false;
    }
    hr = impl->render_client_base->GetBufferSize(&impl->render_buffer_frames);
    if (FAILED(hr) || impl->render_buffer_frames == 0u)
    {
        out_error = format_hresult("Render GetBufferSize failed", hr);
        cleanup_on_fail();
        return false;
    }

    hr = impl->capture_client_base->GetService(
        __uuidof(IAudioCaptureClient), reinterpret_cast<void**>(impl->capture_client.put()));
    if (FAILED(hr) || !impl->capture_client)
    {
        out_error = format_hresult("Capture GetService(IAudioCaptureClient) failed", hr);
        cleanup_on_fail();
        return false;
    }
    hr = impl->render_client_base->GetService(
        __uuidof(IAudioRenderClient), reinterpret_cast<void**>(impl->render_client.put()));
    if (FAILED(hr) || !impl->render_client)
    {
        out_error = format_hresult("Render GetService(IAudioRenderClient) failed", hr);
        cleanup_on_fail();
        return false;
    }

    // IAudioClock for independent device-level hardware clock drift estimation.
    if (SUCCEEDED(impl->capture_client_base->GetService(
            __uuidof(IAudioClock), reinterpret_cast<void**>(impl->capture_clock.put()))) &&
        impl->capture_clock)
    {
        (void)impl->capture_clock->GetFrequency(&impl->capture_clock_freq);
    }
    if (SUCCEEDED(impl->render_client_base->GetService(
            __uuidof(IAudioClock), reinterpret_cast<void**>(impl->render_clock.put()))) &&
        impl->render_clock)
    {
        (void)impl->render_clock->GetFrequency(&impl->render_clock_freq);
    }

    // Guard #4: Pre-allocate bridge ring and RT scratch buffers BEFORE starting threads.
    const std::size_t max_buf_frames = std::max<std::size_t>(
        impl->capture_buffer_frames, impl->render_buffer_frames);
    const std::size_t period_frames =
        (static_cast<std::size_t>(config.sample_rate) * config.period_ms) / 1000u;
    const std::size_t min_ring_frames =
        std::max<std::size_t>(max_buf_frames * 4u, std::max<std::size_t>(period_frames * 6u, 4096u));
    impl->bridge_ring.init(min_ring_frames, 2u);
    impl->render_scratch.assign(max_buf_frames * 2u, 0.0f);
    impl->period_ms = config.period_ms;
    impl->preroll_frames = static_cast<std::uint32_t>(
        std::max<std::size_t>(period_frames * 2u, impl->render_buffer_frames / 2u));
    const std::size_t native_ren_period_frames = static_cast<std::size_t>(
        (static_cast<std::uint64_t>(config.sample_rate) *
         static_cast<std::uint64_t>(std::max<REFERENCE_TIME>(10000LL, ren_default_hns))) /
        10000000ULL);
    impl->active_render_period_frames = std::max<std::size_t>(1u, native_ren_period_frames);
    impl->trim_state.reset((static_cast<std::size_t>(config.sample_rate) * 5u) / 1000u);
    impl->fault_inject_stall_ms = config.fault_inject_stall_ms;

    impl->process_fn = process_fn;
    impl->user_data = user_data;
    impl->counters = counters;
    impl->capture_clock_tb = capture_clock_tb;
    impl->render_clock_tb = render_clock_tb;
    impl->stop_flag.store(false, std::memory_order_release);

    // Guard #3: Pre-fill the render buffer with silence BEFORE calling Start().
    {
        BYTE* p_prefill = nullptr;
        hr = impl->render_client->GetBuffer(impl->render_buffer_frames, &p_prefill);
        if (SUCCEEDED(hr) && p_prefill != nullptr)
        {
            (void)impl->render_client->ReleaseBuffer(
                impl->render_buffer_frames, AUDCLNT_BUFFERFLAGS_SILENT);
        }
    }

    hr = impl->capture_client_base->Start();
    if (FAILED(hr))
    {
        out_error = format_hresult("Capture IAudioClient::Start failed", hr);
        cleanup_on_fail();
        return false;
    }
    hr = impl->render_client_base->Start();
    if (FAILED(hr))
    {
        out_error = format_hresult("Render IAudioClient::Start failed", hr);
        cleanup_on_fail();
        return false;
    }

    try
    {
        impl->capture_thread = std::thread([impl]() { impl->capture_thread_main(); });
        impl->render_thread = std::thread([impl]() { impl->render_thread_main(); });
    }
    catch (...)
    {
        impl->stop_flag.store(true, std::memory_order_release);
        if (impl->capture_event)
        {
            SetEvent(impl->capture_event.get());
        }
        if (impl->capture_thread.joinable())
        {
            impl->capture_thread.join();
        }
        if (impl->render_thread.joinable())
        {
            impl->render_thread.join();
        }
        out_error = "Failed to spawn WASAPI audio threads.";
        cleanup_on_fail();
        return false;
    }

    format_.capture_name = cap_info.name;
    format_.render_name = ren_info.name;
    format_.sample_rate = config.sample_rate;
    format_.requested_period_ms = config.period_ms;
    format_.capture_buffer_frames = impl->capture_buffer_frames;
    format_.render_buffer_frames = impl->render_buffer_frames;
    format_.capture_default_period_ms = static_cast<double>(cap_default_hns) / 10000.0;
    format_.render_default_period_ms = static_cast<double>(ren_default_hns) / 10000.0;
    format_.bridge_ring_frames = static_cast<std::uint32_t>(impl->bridge_ring.capacity_frames());
    format_.preroll_frames = impl->preroll_frames;

    impl_ = impl;
    running_ = true;
    return true;
#else
    (void)config;
    (void)process_fn;
    (void)user_data;
    (void)counters;
    (void)capture_clock_tb;
    (void)render_clock_tb;
    out_error = "Native WASAPI bridge is only supported on Windows.";
    return false;
#endif
}

void WasapiDuplexEngine::stop() noexcept
{
#ifdef _WIN32
    if (impl_ != nullptr)
    {
        impl_->stop_flag.store(true, std::memory_order_release);
        if (impl_->capture_event)
        {
            SetEvent(impl_->capture_event.get());
        }
        if (impl_->render_event)
        {
            SetEvent(impl_->render_event.get());
        }
        if (impl_->capture_thread.joinable())
        {
            impl_->capture_thread.join();
        }
        if (impl_->render_thread.joinable())
        {
            impl_->render_thread.join();
        }
        if (impl_->capture_client_base)
        {
            (void)impl_->capture_client_base->Stop();
        }
        if (impl_->render_client_base)
        {
            (void)impl_->render_client_base->Stop();
        }
        delete impl_;
        impl_ = nullptr;
    }
#endif
    running_ = false;
}

} // namespace auralyze::bridge
