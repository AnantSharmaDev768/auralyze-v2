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
    std::uint64_t last_control_seq{0};
    std::uint64_t last_autoeq_hash{0};
    std::uint32_t last_autoeq_len{0};
    std::uint32_t sample_rate{48000};
    std::uint32_t telemetry_frame_accum{0};
    std::uint32_t telemetry_interval_frames{960}; // ~20 ms at 48 kHz
};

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
    auto* state = static_cast<BridgeAudioState*>(device->pUserData);
    auto* out_f32 = static_cast<float*>(output);
    const auto* in_f32 = static_cast<const float*>(input);

    if (out_f32 == nullptr || frame_count == 0)
    {
        return;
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

    if (state->ipc.poll_control(state->last_control_seq, state->polled_payload))
    {
        const std::uint64_t new_hash = auralyze::ipc::compute_autoeq_hash(state->polled_payload);
        const bool apply_autoeq =
            (state->polled_payload.autoeq_text_len > 0) &&
            (new_hash != state->last_autoeq_hash ||
             state->polled_payload.autoeq_text_len != state->last_autoeq_len);

        auralyze::ipc::apply_payload_to_c_handle(
            state->handle, state->polled_payload, apply_autoeq, false);

        if (apply_autoeq)
        {
            state->last_autoeq_hash = new_hash;
            state->last_autoeq_len = state->polled_payload.autoeq_text_len;
        }
    }

    (void)auralyze_process_f32_interleaved(state->handle, out_f32, 2, frame_count);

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
        state->ipc.publish_mono_audio(mono_chunk, static_cast<std::size_t>(chunk_frames));
        offset += chunk_frames;
    }

    state->telemetry_frame_accum += frame_count;
    if (state->telemetry_frame_accum >= state->telemetry_interval_frames)
    {
        state->telemetry_frame_accum = 0;
        publish_live_telemetry(*state, true);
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

    constexpr const char kAutoEq[] =
        "Preamp: -1.5 dB\n"
        "Filter 1: ON PK Fc 105 Hz Gain 1.5 dB Q 0.71\n";
    tx.autoeq_text_len = static_cast<std::uint32_t>(sizeof(kAutoEq) - 1);
    std::memcpy(tx.autoeq_text, kAutoEq, sizeof(kAutoEq));

    studio_side.publish_control(tx);

    auralyze::ipc::ControlPayload rx{};
    std::uint64_t last_seq = 0;
    if (!bridge_side.poll_control(last_seq, rx))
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
    if (!studio_side.read_telemetry(snap_rx) || snap_rx.bridge_active != 1 ||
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
        "[--sr 48000] [--period-ms 10] [--ipc Local\\AuralyzeV2ControlV2]\n",
        auralyze_version_string());
}

} // namespace

int main(int argc, char** argv)
{
    bool do_list = false;
    bool do_self_test = false;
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
    else if (state.ipc.poll_control(state.last_control_seq, state.polled_payload))
    {
        const bool has_autoeq = state.polled_payload.autoeq_text_len > 0;
        auralyze::ipc::apply_payload_to_c_handle(
            state.handle, state.polled_payload, has_autoeq, true);
        if (has_autoeq)
        {
            state.last_autoeq_hash = auralyze::ipc::compute_autoeq_hash(state.polled_payload);
            state.last_autoeq_len = state.polled_payload.autoeq_text_len;
        }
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

    while (!g_stop_requested.load(std::memory_order_acquire))
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    std::printf("\nStopping Auralyze Bridge...\n");
    ma_device_uninit(&device);
    publish_live_telemetry(state, false);
    state.ipc.close();
    auralyze_destroy(state.handle);
    ma_context_uninit(&ctx);
    return 0;
}
