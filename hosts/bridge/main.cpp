#include "auralyze/auralyze_c_api.h"
#include "shared_ipc.hpp"

#ifdef _MSC_VER
    #pragma warning(push, 0)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wall"
    #pragma GCC diagnostic ignored "-Wextra"
    #pragma GCC diagnostic ignored "-Wpedantic"
#endif

#include <miniaudio.h>

#ifdef _MSC_VER
    #pragma warning(pop)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

namespace
{

std::atomic<bool> g_stop_requested{false};

#ifdef _WIN32
BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) noexcept
{
    switch (ctrl_type)
    {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
        g_stop_requested.store(true, std::memory_order_release);
        return TRUE;
    default:
        return FALSE;
    }
}
#else
void signal_handler(int) noexcept
{
    g_stop_requested.store(true, std::memory_order_release);
}
#endif

struct BridgeAudioState
{
    AuralyzeHandle* handle{nullptr};
    auralyze::ipc::SharedControlChannel ipc{};
    auralyze::ipc::ControlPayload polled_payload{};
    std::uint64_t last_autoeq_hash{0};
    std::uint32_t last_autoeq_count{0};
    bool has_applied_autoeq{false};
    std::uint32_t sample_rate{48000};
    std::uint32_t telemetry_frame_accum{0};
    std::uint32_t telemetry_interval_frames{960}; // ~20 ms at 48 kHz

    std::atomic<std::uint64_t> callbacks_total{0};
    std::atomic<std::uint64_t> capture_frames_total{0};
    std::atomic<std::uint64_t> render_frames_total{0};
    std::atomic<std::uint64_t> underrun_count{0};
    std::atomic<std::uint64_t> overrun_count{0};
    std::atomic<std::uint64_t> max_callback_us{0};
    std::atomic<std::uint64_t> last_control_seq{0};
};

static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

void publish_live_telemetry(BridgeAudioState& state, bool active) noexcept
{
    auralyze::ipc::TelemetrySnapshot snap{};
    snap.bridge_active = active ? 1 : 0;
    snap.sample_rate = state.sample_rate;

    if (state.handle != nullptr)
    {
        AuralyzeTelemetry tel{};
        if (auralyze_get_telemetry(state.handle, &tel) == AURALYZE_OK)
        {
            snap.input_peak_dbfs = tel.input_peak_dbfs;
            snap.output_peak_dbfs = tel.output_peak_dbfs;
            snap.limiter_gr_db = tel.limiter_gr_db;
            snap.dry_rms_dbfs = tel.dry_rms_dbfs;
            snap.wet_rms_dbfs = tel.wet_rms_dbfs;
            snap.ab_match_gain_db = tel.ab_match_gain_db;
        }
    }

    state.ipc.publish_telemetry(snap);
}

void duplex_audio_callback(ma_device* device,
                           void* output,
                           const void* input,
                           ma_uint32 frame_count)
{
    const auto cb_start = std::chrono::steady_clock::now();
    auto* state = static_cast<BridgeAudioState*>(device->pUserData);
    auto* out_f32 = static_cast<float*>(output);
    const auto* in_f32 = static_cast<const float*>(input);

    if (out_f32 == nullptr || frame_count == 0)
    {
        return;
    }

    if (state != nullptr)
    {
        state->callbacks_total.fetch_add(1, std::memory_order_relaxed);
        state->render_frames_total.fetch_add(frame_count, std::memory_order_relaxed);

        bool capture_ok = (in_f32 != nullptr);
        if (device->type == ma_device_type_duplex &&
            device->duplexRB.rb.rb.subbufferSizeInBytes > 0)
        {
            const ma_uint32 avail_read = ma_pcm_rb_available_read(&device->duplexRB.rb);
            const ma_uint32 avail_write = ma_pcm_rb_available_write(&device->duplexRB.rb);
            if (avail_read < frame_count)
            {
                capture_ok = false;
            }
            if (avail_write == 0u)
            {
                state->overrun_count.fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (capture_ok)
        {
            state->capture_frames_total.fetch_add(frame_count, std::memory_order_relaxed);
        }
        else
        {
            state->underrun_count.fetch_add(1, std::memory_order_relaxed);
        }
    }

    const std::size_t sample_count = static_cast<std::size_t>(frame_count) * 2u;
    if (in_f32 != nullptr)
    {
        std::memcpy(out_f32, in_f32, sample_count * sizeof(float));
    }
    else
    {
        std::memset(out_f32, 0, sample_count * sizeof(float));
    }

    if (state == nullptr || state->handle == nullptr)
    {
        return;
    }

    if (state->ipc.poll_control(state->polled_payload))
    {
        auralyze::ipc::sanitize_control_payload(state->polled_payload);

        const std::uint64_t next_seq =
            (state->polled_payload.sequence != 0u)
                ? state->polled_payload.sequence
                : (state->last_control_seq.load(std::memory_order_relaxed) + 1u);
        state->last_control_seq.store(next_seq, std::memory_order_relaxed);

        const std::uint64_t new_hash = auralyze::ipc::compute_autoeq_hash(state->polled_payload);
        const std::uint32_t new_count = state->polled_payload.autoeq_band_count;
        const bool apply_autoeq =
            !state->has_applied_autoeq ||
            new_hash != state->last_autoeq_hash ||
            new_count != state->last_autoeq_count;

        auralyze::ipc::apply_payload_to_c_handle(
            state->handle, state->polled_payload, apply_autoeq, false);

        if (apply_autoeq)
        {
            state->last_autoeq_hash = new_hash;
            state->last_autoeq_count = new_count;
            state->has_applied_autoeq = true;
        }
    }

    (void)auralyze_process_f32_interleaved(state->handle, out_f32, 2, frame_count);

    if (auralyze::ipc::sanitize_output_block(out_f32, static_cast<std::size_t>(frame_count), 2))
    {
        (void)auralyze_reset(state->handle);
    }

    float mono_chunk[256]{};
    ma_uint32 offset = 0;
    while (offset < frame_count)
    {
        const ma_uint32 chunk_frames = std::min<ma_uint32>(frame_count - offset, 256u);
        const float* src = out_f32 + static_cast<std::size_t>(offset) * 2u;
        for (ma_uint32 i = 0; i < chunk_frames; ++i)
        {
            const std::size_t idx = static_cast<std::size_t>(i) * 2u;
            mono_chunk[i] = 0.5f * (src[idx] + src[idx + 1u]);
        }
        (void)state->ipc.publish_mono_audio(mono_chunk, static_cast<std::size_t>(chunk_frames));
        offset += chunk_frames;
    }

    state->telemetry_frame_accum += frame_count;
    if (state->telemetry_frame_accum >= state->telemetry_interval_frames)
    {
        state->telemetry_frame_accum = 0;
        publish_live_telemetry(*state, true);
    }

    const auto cb_end = std::chrono::steady_clock::now();
    const auto elapsed_us = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(cb_end - cb_start).count());
    std::uint64_t prev_max = state->max_callback_us.load(std::memory_order_relaxed);
    while (elapsed_us > prev_max &&
           !state->max_callback_us.compare_exchange_weak(
               prev_max, elapsed_us, std::memory_order_relaxed, std::memory_order_relaxed))
    {
    }
}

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

[[nodiscard]] bool resolve_device(const ma_device_info* infos,
                                  ma_uint32 count,
                                  std::string_view selector,
                                  ma_device_id& out_id,
                                  std::string& out_name)
{
    if (infos == nullptr || count == 0 || selector.empty())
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
        if (idx < count)
        {
            out_id = infos[idx].id;
            out_name = infos[idx].name;
            return true;
        }
        return false;
    }

    for (ma_uint32 i = 0; i < count; ++i)
    {
        if (contains_icase(infos[i].name, selector))
        {
            out_id = infos[i].id;
            out_name = infos[i].name;
            return true;
        }
    }
    return false;
}

int run_list_devices()
{
    ma_context ctx{};
#ifdef _WIN32
    const ma_backend backends[] = {ma_backend_wasapi};
    if (ma_context_init(backends, 1, nullptr, &ctx) != MA_SUCCESS)
#else
    if (ma_context_init(nullptr, 0, nullptr, &ctx) != MA_SUCCESS)
#endif
    {
        std::fprintf(stderr, "Failed to initialize miniaudio context.\n");
        return 1;
    }

    ma_device_info* playback_infos = nullptr;
    ma_uint32 playback_count = 0;
    ma_device_info* capture_infos = nullptr;
    ma_uint32 capture_count = 0;

    if (ma_context_get_devices(
            &ctx, &playback_infos, &playback_count, &capture_infos, &capture_count) != MA_SUCCESS)
    {
        ma_context_uninit(&ctx);
        std::fprintf(stderr, "Failed to enumerate audio devices.\n");
        return 1;
    }

    std::printf("WASAPI Capture Devices (--in):\n");
    for (ma_uint32 i = 0; i < capture_count; ++i)
    {
        std::printf("  [%u] %s%s\n",
                    i,
                    capture_infos[i].name,
                    capture_infos[i].isDefault ? " (default)" : "");
    }

    std::printf("\nWASAPI Playback Devices (--out):\n");
    for (ma_uint32 i = 0; i < playback_count; ++i)
    {
        std::printf("  [%u] %s%s\n",
                    i,
                    playback_infos[i].name,
                    playback_infos[i].isDefault ? " (default)" : "");
    }

    ma_context_uninit(&ctx);
    return 0;
}

int run_self_test()
{
    std::string shm_name = "Local\\AuralyzeBridgeSelfTest_";
#ifdef _WIN32
    shm_name += std::to_string(static_cast<unsigned long>(GetCurrentProcessId()));
#else
    shm_name += "POSIX";
#endif

    auralyze::ipc::SharedControlChannel studio_side;
    auralyze::ipc::SharedControlChannel bridge_side;
    if (!studio_side.open_or_create(shm_name.c_str()) ||
        !bridge_side.open_or_create(shm_name.c_str()))
    {
        std::fprintf(stderr, "Self-test failed: could not open shared control channel.\n");
        return 1;
    }

    auralyze::ipc::ControlPayload tx{};
    tx.master_bypass = 0;
    tx.loudness_match_bypass = 0;
    tx.crossfeed_mode = 2; // Medium
    tx.limiter_ceiling_db = -1.0;
    tx.limiter_release_ms = 50.0;
    tx.personal_preamp_db = 0.0;
    tx.personal_band_count = 1;
    tx.personal_bands[0].enabled = 1;
    tx.personal_bands[0].filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_BELL);
    tx.personal_bands[0].freq_hz = 1000.0;
    tx.personal_bands[0].q = 1.0;
    tx.personal_bands[0].gain_db = 2.0;

    tx.autoeq_preamp_db = -1.5;
    tx.autoeq_band_count = 1;
    tx.autoeq_bands[0].enabled = 1;
    tx.autoeq_bands[0].filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_BELL);
    tx.autoeq_bands[0].freq_hz = 105.0;
    tx.autoeq_bands[0].q = 0.71;
    tx.autoeq_bands[0].gain_db = 1.5;

    studio_side.publish_control(tx);

    auralyze::ipc::ControlPayload rx{};
    if (!bridge_side.poll_control(rx))
    {
        std::fprintf(stderr, "Self-test failed: poll_control did not receive published payload.\n");
        return 1;
    }

    AuralyzeHandle* handle = auralyze_create();
    if (handle == nullptr)
    {
        std::fprintf(stderr, "Self-test failed: auralyze_create returned null.\n");
        return 1;
    }

    constexpr double kSampleRate = 48000.0;
    if (auralyze_prepare(handle, kSampleRate, 2, 1.5) != AURALYZE_OK)
    {
        auralyze_destroy(handle);
        std::fprintf(stderr, "Self-test failed: auralyze_prepare failed.\n");
        return 1;
    }

    auralyze::ipc::apply_payload_to_c_handle(handle, rx, true, true);

    constexpr std::size_t kBlockFrames = 128;
    constexpr std::size_t kTotalFrames = 48000;
    constexpr double kTwoPi = 6.28318530717958647692;
    constexpr double kHotAmp = 1.9952623149688795; // +6.0 dBFS
    constexpr float kCeilingLin = 0.8913f;         // -1.0 dBFS + 5e-5 tolerance

    std::array<float, kBlockFrames * 2> interleaved{};
    std::size_t frame_cursor = 0;
    while (frame_cursor < kTotalFrames)
    {
        const std::size_t block = std::min(kBlockFrames, kTotalFrames - frame_cursor);
        for (std::size_t n = 0; n < block; ++n)
        {
            const double phase =
                kTwoPi * 997.0 * static_cast<double>(frame_cursor + n) / kSampleRate;
            interleaved[n * 2 + 0] = static_cast<float>(kHotAmp * std::sin(phase));
            interleaved[n * 2 + 1] = static_cast<float>(kHotAmp * std::sin(phase + 0.4));
        }

        if (auralyze_process_f32_interleaved(handle, interleaved.data(), 2, block) != AURALYZE_OK)
        {
            auralyze_destroy(handle);
            std::fprintf(stderr, "Self-test failed: process_f32_interleaved error.\n");
            return 1;
        }

        for (std::size_t i = 0; i < block * 2; ++i)
        {
            const float s = interleaved[i];
            if (!std::isfinite(s) || std::fabs(s) > kCeilingLin)
            {
                auralyze_destroy(handle);
                std::fprintf(stderr,
                             "Self-test failed: sample %.6f exceeded ceiling %.6f.\n",
                             static_cast<double>(s),
                             static_cast<double>(kCeilingLin));
                return 1;
            }
        }

        frame_cursor += block;
    }

    AuralyzeTelemetry tel{};
    if (auralyze_get_telemetry(handle, &tel) != AURALYZE_OK)
    {
        auralyze_destroy(handle);
        std::fprintf(stderr, "Self-test failed: auralyze_get_telemetry error.\n");
        return 1;
    }

    auralyze::ipc::TelemetrySnapshot snap_tx{};
    snap_tx.bridge_active = 1;
    snap_tx.sample_rate = 48000;
    snap_tx.input_peak_dbfs = tel.input_peak_dbfs;
    snap_tx.output_peak_dbfs = tel.output_peak_dbfs;
    snap_tx.limiter_gr_db = tel.limiter_gr_db;
    snap_tx.dry_rms_dbfs = tel.dry_rms_dbfs;
    snap_tx.wet_rms_dbfs = tel.wet_rms_dbfs;
    snap_tx.ab_match_gain_db = tel.ab_match_gain_db;
    bridge_side.publish_telemetry(snap_tx);

    auralyze::ipc::TelemetrySnapshot snap_rx{};
    if (!studio_side.acquire_writer_lock("Local\\AuralyzeBridgeSelfTestWriter") ||
        !studio_side.read_telemetry(snap_rx) || snap_rx.bridge_active != 1 ||
        !std::isfinite(snap_rx.output_peak_dbfs) || snap_rx.limiter_gr_db >= -1.0)
    {
        auralyze_destroy(handle);
        std::fprintf(stderr, "Self-test failed: invalid telemetry snapshot.\n");
        return 1;
    }

    snap_tx.bridge_active = 0;
    bridge_side.publish_telemetry(snap_tx);

    auralyze_destroy(handle);
    std::printf("Bridge self-test passed (1s @ 48kHz, output peak %.2f dBFS, GR %.2f dB).\n",
                snap_rx.output_peak_dbfs,
                snap_rx.limiter_gr_db);
    return 0;
}

void print_usage()
{
    std::printf(
        "Auralyze v%s System-Wide WASAPI Bridge\n"
        "Usage:\n"
        "  auralyze_bridge --list\n"
        "  auralyze_bridge --self-test\n"
        "  auralyze_bridge --in <index|substring> --out <index|substring> "
        "[--sr 48000] [--period-ms 10] [--ipc Local\\AuralyzeV2ControlV5] "
        "[--soak] [--soak-interval 10] [--soak-log <filepath>]\n",
        auralyze_version_string());
}

} // namespace

int main(int argc, char** argv)
{
    bool do_list = false;
    bool do_self_test = false;
    bool soak_enabled = false;
    std::uint32_t soak_interval_sec = 10;
    std::string soak_log_path;
    std::string in_selector;
    std::string out_selector;
    std::uint32_t sample_rate = 48000;
    std::uint32_t period_ms = 10;
    std::string ipc_name = auralyze::ipc::kDefaultSharedMemoryName;

    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg(argv[i]);
        if (arg == "--list")
        {
            do_list = true;
        }
        else if (arg == "--self-test")
        {
            do_self_test = true;
        }
        else if (arg == "--soak")
        {
            soak_enabled = true;
        }
        else if (arg == "--soak-interval" && i + 1 < argc)
        {
            const long v = std::strtol(argv[++i], nullptr, 10);
            soak_interval_sec = static_cast<std::uint32_t>(std::clamp(v, 1L, 86400L));
        }
        else if (arg == "--soak-log" && i + 1 < argc)
        {
            soak_log_path = argv[++i];
        }
        else if (arg == "--in" && i + 1 < argc)
        {
            in_selector = argv[++i];
        }
        else if (arg == "--out" && i + 1 < argc)
        {
            out_selector = argv[++i];
        }
        else if (arg == "--sr" && i + 1 < argc)
        {
            const long v = std::strtol(argv[++i], nullptr, 10);
            sample_rate = static_cast<std::uint32_t>(std::clamp(v, 8000L, 384000L));
        }
        else if (arg == "--period-ms" && i + 1 < argc)
        {
            const long v = std::strtol(argv[++i], nullptr, 10);
            period_ms = static_cast<std::uint32_t>(std::clamp(v, 1L, 100L));
        }
        else if (arg == "--ipc" && i + 1 < argc)
        {
            ipc_name = argv[++i];
        }
        else if (arg == "--help" || arg == "-h")
        {
            print_usage();
            return 0;
        }
        else
        {
            std::fprintf(stderr, "Unknown or incomplete argument: %s\n", argv[i]);
            print_usage();
            return 1;
        }
    }

    if (do_list)
    {
        return run_list_devices();
    }
    if (do_self_test)
    {
        return run_self_test();
    }

    if (in_selector.empty() || out_selector.empty())
    {
        print_usage();
        return 1;
    }

    ma_context ctx{};
#ifdef _WIN32
    const ma_backend backends[] = {ma_backend_wasapi};
    if (ma_context_init(backends, 1, nullptr, &ctx) != MA_SUCCESS)
#else
    if (ma_context_init(nullptr, 0, nullptr, &ctx) != MA_SUCCESS)
#endif
    {
        std::fprintf(stderr, "Failed to initialize audio context.\n");
        return 1;
    }

    ma_device_info* playback_infos = nullptr;
    ma_uint32 playback_count = 0;
    ma_device_info* capture_infos = nullptr;
    ma_uint32 capture_count = 0;

    if (ma_context_get_devices(
            &ctx, &playback_infos, &playback_count, &capture_infos, &capture_count) != MA_SUCCESS)
    {
        ma_context_uninit(&ctx);
        std::fprintf(stderr, "Failed to enumerate audio devices.\n");
        return 1;
    }

    ma_device_id in_id{};
    std::string in_name;
    if (!resolve_device(capture_infos, capture_count, in_selector, in_id, in_name))
    {
        ma_context_uninit(&ctx);
        std::fprintf(stderr,
                     "Capture device '%s' not found. Run 'auralyze_bridge --list'.\n",
                     in_selector.c_str());
        return 1;
    }

    ma_device_id out_id{};
    std::string out_name;
    if (!resolve_device(playback_infos, playback_count, out_selector, out_id, out_name))
    {
        ma_context_uninit(&ctx);
        std::fprintf(stderr,
                     "Playback device '%s' not found. Run 'auralyze_bridge --list'.\n",
                     out_selector.c_str());
        return 1;
    }

    BridgeAudioState state{};
    state.sample_rate = sample_rate;
    state.telemetry_interval_frames = std::max<std::uint32_t>(128u, sample_rate / 50u);

    state.handle = auralyze_create();
    if (state.handle == nullptr ||
        auralyze_prepare(state.handle, static_cast<double>(sample_rate), 2, 1.5) != AURALYZE_OK)
    {
        auralyze_destroy(state.handle);
        ma_context_uninit(&ctx);
        std::fprintf(stderr, "Failed to initialize Auralyze C engine.\n");
        return 1;
    }

    if (!state.ipc.open_or_create(ipc_name.c_str()))
    {
        std::fprintf(stderr, "Warning: failed to open shared memory '%s'.\n", ipc_name.c_str());
    }
    else if (state.ipc.read_latest_control(state.polled_payload))
    {
        auralyze::ipc::sanitize_control_payload(state.polled_payload);
        const std::uint64_t init_seq =
            (state.polled_payload.sequence != 0u) ? state.polled_payload.sequence : 1u;
        state.last_control_seq.store(init_seq, std::memory_order_relaxed);
        auralyze::ipc::apply_payload_to_c_handle(
            state.handle, state.polled_payload, true, true);
        state.last_autoeq_hash = auralyze::ipc::compute_autoeq_hash(state.polled_payload);
        state.last_autoeq_count = state.polled_payload.autoeq_band_count;
        state.has_applied_autoeq = true;
    }

    ma_device_config dev_cfg = ma_device_config_init(ma_device_type_duplex);
    dev_cfg.capture.pDeviceID = &in_id;
    dev_cfg.capture.format = ma_format_f32;
    dev_cfg.capture.channels = 2;
    dev_cfg.capture.shareMode = ma_share_mode_shared;
    dev_cfg.playback.pDeviceID = &out_id;
    dev_cfg.playback.format = ma_format_f32;
    dev_cfg.playback.channels = 2;
    dev_cfg.playback.shareMode = ma_share_mode_shared;
    dev_cfg.sampleRate = sample_rate;
    dev_cfg.periodSizeInMilliseconds = period_ms;
    dev_cfg.dataCallback = duplex_audio_callback;
    dev_cfg.pUserData = &state;

    ma_device device{};
    if (ma_device_init(&ctx, &dev_cfg, &device) != MA_SUCCESS)
    {
        auralyze_destroy(state.handle);
        ma_context_uninit(&ctx);
        std::fprintf(stderr,
                     "Failed to initialize duplex WASAPI stream (%s -> %s @ %u Hz).\n",
                     in_name.c_str(),
                     out_name.c_str(),
                     sample_rate);
        return 1;
    }

#ifdef _WIN32
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
#else
    std::signal(SIGINT, signal_handler);
#endif

    publish_live_telemetry(state, true);

    if (ma_device_start(&device) != MA_SUCCESS)
    {
        publish_live_telemetry(state, false);
        ma_device_uninit(&device);
        auralyze_destroy(state.handle);
        ma_context_uninit(&ctx);
        std::fprintf(stderr, "Failed to start duplex WASAPI stream.\n");
        return 1;
    }

    std::printf("Auralyze Bridge Active (Ctrl+C to stop):\n"
                "  Input : %s\n"
                "  Output: %s\n"
                "  Format: %u Hz stereo, %u ms period\n"
                "  IPC   : %s\n",
                in_name.c_str(),
                out_name.c_str(),
                sample_rate,
                period_ms,
                ipc_name.c_str());

    std::FILE* soak_csv = nullptr;
    if (soak_enabled && !soak_log_path.empty())
    {
#ifdef _MSC_VER
        if (fopen_s(&soak_csv, soak_log_path.c_str(), "a") != 0)
        {
            soak_csv = nullptr;
        }
#else
        soak_csv = std::fopen(soak_log_path.c_str(), "a");
#endif
        if (soak_csv == nullptr)
        {
            std::fprintf(stderr,
                         "Warning: failed to open soak CSV log '%s'.\n",
                         soak_log_path.c_str());
        }
        else if (std::ftell(soak_csv) == 0)
        {
            std::fprintf(soak_csv,
                         "elapsed_s,callbacks,cap_frames,ren_frames,drift_frames,drift_ppm,"
                         "underruns,overruns,max_cb_us,control_seq\n");
            std::fflush(soak_csv);
        }
    }

    const auto soak_start = std::chrono::steady_clock::now();
    auto next_soak_tick = soak_start + std::chrono::seconds(soak_interval_sec);

    while (!g_stop_requested.load(std::memory_order_acquire))
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        if (soak_enabled)
        {
            const auto now = std::chrono::steady_clock::now();
            if (now >= next_soak_tick)
            {
                const auto elapsed_s = static_cast<unsigned long long>(
                    std::chrono::duration_cast<std::chrono::seconds>(now - soak_start).count());
                const std::uint64_t cb = state.callbacks_total.load(std::memory_order_relaxed);
                const std::uint64_t cap = state.capture_frames_total.load(std::memory_order_relaxed);
                const std::uint64_t ren = state.render_frames_total.load(std::memory_order_relaxed);
                const std::uint64_t underruns = state.underrun_count.load(std::memory_order_relaxed);
                const std::uint64_t overruns = state.overrun_count.load(std::memory_order_relaxed);
                const std::uint64_t max_cb_us =
                    state.max_callback_us.exchange(0, std::memory_order_relaxed);
                const std::uint64_t ctrl_seq =
                    state.last_control_seq.load(std::memory_order_relaxed);
                const std::int64_t drift_frames =
                    static_cast<std::int64_t>(cap) - static_cast<std::int64_t>(ren);
                const double drift_ppm =
                    (ren > 0)
                        ? (1e6 * static_cast<double>(drift_frames) / static_cast<double>(ren))
                        : 0.0;

                std::printf(
                    "[SOAK t=%llus] cb=%llu cap_frames=%llu ren_frames=%llu "
                    "drift_frames=%lld (%.1f ppm) underruns=%llu overruns=%llu max_cb_us=%llu\n",
                    elapsed_s,
                    static_cast<unsigned long long>(cb),
                    static_cast<unsigned long long>(cap),
                    static_cast<unsigned long long>(ren),
                    static_cast<long long>(drift_frames),
                    drift_ppm,
                    static_cast<unsigned long long>(underruns),
                    static_cast<unsigned long long>(overruns),
                    static_cast<unsigned long long>(max_cb_us));
                std::fflush(stdout);

                if (soak_csv != nullptr)
                {
                    std::fprintf(soak_csv,
                                 "%llu,%llu,%llu,%llu,%lld,%.3f,%llu,%llu,%llu,%llu\n",
                                 elapsed_s,
                                 static_cast<unsigned long long>(cb),
                                 static_cast<unsigned long long>(cap),
                                 static_cast<unsigned long long>(ren),
                                 static_cast<long long>(drift_frames),
                                 drift_ppm,
                                 static_cast<unsigned long long>(underruns),
                                 static_cast<unsigned long long>(overruns),
                                 static_cast<unsigned long long>(max_cb_us),
                                 static_cast<unsigned long long>(ctrl_seq));
                    std::fflush(soak_csv);
                }

                next_soak_tick += std::chrono::seconds(soak_interval_sec);
            }
        }
    }

    if (soak_csv != nullptr)
    {
        std::fclose(soak_csv);
        soak_csv = nullptr;
    }

    std::printf("\nStopping Auralyze Bridge...\n");
    ma_device_uninit(&device);
    publish_live_telemetry(state, false);
    state.ipc.close();
    auralyze_destroy(state.handle);
    ma_context_uninit(&ctx);
    return 0;
}
