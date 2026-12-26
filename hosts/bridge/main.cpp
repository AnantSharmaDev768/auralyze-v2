#include "auralyze/auralyze_c_api.h"
#include "shared_ipc.hpp"
#include "soak_telemetry.hpp"
#include "wasapi_duplex.hpp"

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
#include <vector>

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

    auralyze::bridge::SoakCounters counters{};
    auralyze::ipc::TripleBuffer<auralyze::bridge::ClockSample> capture_clock_tb{};
    auralyze::ipc::TripleBuffer<auralyze::bridge::ClockSample> render_clock_tb{};
};

void publish_live_telemetry(BridgeAudioState& state, bool active) noexcept
{
    auralyze::ipc::TelemetrySnapshot snap{};
    snap.bridge_active = active ? 1u : 0u;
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

void render_dsp_callback(float* out_f32, std::size_t frame_count, void* user_data) noexcept
{
    auto* state = static_cast<BridgeAudioState*>(user_data);
    if (state == nullptr || state->handle == nullptr || out_f32 == nullptr || frame_count == 0u)
    {
        return;
    }

    if (state->ipc.poll_control(state->polled_payload))
    {
        auralyze::ipc::sanitize_control_payload(state->polled_payload);

        const std::uint64_t next_seq =
            (state->polled_payload.sequence != 0u)
                ? state->polled_payload.sequence
                : (state->counters.last_control_seq.load(std::memory_order_relaxed) + 1u);
        state->counters.last_control_seq.store(next_seq, std::memory_order_relaxed);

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

    if (auralyze::ipc::sanitize_output_block(out_f32, frame_count, 2))
    {
        (void)auralyze_reset(state->handle);
    }

    float mono_chunk[256]{};
    std::size_t offset = 0u;
    while (offset < frame_count)
    {
        const std::size_t chunk_frames = std::min<std::size_t>(frame_count - offset, 256u);
        const float* src = out_f32 + offset * 2u;
        for (std::size_t i = 0; i < chunk_frames; ++i)
        {
            const std::size_t idx = i * 2u;
            mono_chunk[i] = 0.5f * (src[idx] + src[idx + 1u]);
        }
        (void)state->ipc.publish_mono_audio(mono_chunk, chunk_frames);
        offset += chunk_frames;
    }

    state->telemetry_frame_accum += static_cast<std::uint32_t>(frame_count);
    if (state->telemetry_frame_accum >= state->telemetry_interval_frames)
    {
        state->telemetry_frame_accum = 0u;
        publish_live_telemetry(*state, true);
    }
}

int run_list_devices()
{
    std::vector<auralyze::bridge::AudioDeviceInfo> capture_infos;
    std::vector<auralyze::bridge::AudioDeviceInfo> playback_infos;
    std::string err;
    if (!auralyze::bridge::enumerate_wasapi_devices(capture_infos, playback_infos, err))
    {
        std::fprintf(stderr, "Failed to enumerate WASAPI devices: %s\n", err.c_str());
        return 1;
    }

    std::printf("WASAPI Capture Devices (--in):\n");
    for (std::size_t i = 0; i < capture_infos.size(); ++i)
    {
        std::printf("  [%zu] %s%s\n",
                    i,
                    capture_infos[i].name.c_str(),
                    capture_infos[i].is_default ? " (default)" : "");
    }

    std::printf("\nWASAPI Playback Devices (--out):\n");
    for (std::size_t i = 0; i < playback_infos.size(); ++i)
    {
        std::printf("  [%zu] %s%s\n",
                    i,
                    playback_infos[i].name.c_str(),
                    playback_infos[i].is_default ? " (default)" : "");
    }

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

int run_self_test_faults()
{
    auralyze::bridge::SoakCounters counters{};
    auralyze::bridge::BridgePcmRing ring{};
    ring.init(256u, 2u);

    // 1. First-packet DATA_DISCONTINUITY must be ignored; post-startup must be counted.
    auralyze::bridge::record_capture_packet(
        counters, 480u, auralyze::bridge::kWasapiBufFlagDataDiscontinuity, true);
    if (counters.capture_discontinuities.load() != 0u)
    {
        std::fprintf(stderr, "Fault self-test FAILED: first-packet discontinuity was not ignored.\n");
        return 1;
    }
    auralyze::bridge::record_capture_packet(
        counters, 480u, auralyze::bridge::kWasapiBufFlagDataDiscontinuity, false);
    auralyze::bridge::record_capture_packet(
        counters, 480u, auralyze::bridge::kWasapiBufFlagSilent, false);

    // 2. Capture-to-render ring overrun.
    std::vector<float> big(ring.capacity_frames() * 2u, 0.25f);
    const std::size_t dropped_first = ring.push(big.data(), ring.capacity_frames());
    const std::size_t dropped_over = ring.push(big.data(), 64u);
    auralyze::bridge::record_capture_overrun(counters, dropped_first + dropped_over);

    // 3. Drain ring, then force render ring underrun + hardware padding starvation.
    std::vector<float> scratch(ring.capacity_frames() * 2u, 0.0f);
    (void)ring.pop(scratch.data(), ring.capacity_frames());
    const std::size_t missing = ring.pop(scratch.data(), 64u);
    auralyze::bridge::record_render_tick(counters, 0u, true, missing);

    // 4. Synthetic +50.0 ppm capture-vs-render clock drift over 10 s.
    auralyze::bridge::ClockDriftEstimator est(auralyze::bridge::kDefaultWasapiQpcFreqHz, 0.5);
    est.update_capture({0u, 48000u, 0u, 1u});
    est.update_render({0u, 48000u, 0u, 1u});
    est.update_capture({480024u, 48000u, 100000000u, 1u}); // +50.0 ppm
    est.update_render({480000u, 48000u, 100000000u, 1u});  //   0.0 ppm
    const auralyze::bridge::ClockDriftEstimate drift = est.compute();

    const auto disc = counters.capture_discontinuities.load();
    const auto silent = counters.capture_silent_packets.load();
    const auto starve = counters.render_starvation_events.load();
    const auto underrun = counters.bridge_ring_underruns.load();
    const auto overrun = counters.bridge_ring_overruns.load();

    std::printf(
        "[FAULT-TEST] cap_disc=%llu cap_silent=%llu ren_starve=%llu "
        "ring_underruns=%llu ring_overruns=%llu cap_ppm=%+.2f ren_ppm=%+.2f drift_ppm=%+.2f\n",
        static_cast<unsigned long long>(disc),
        static_cast<unsigned long long>(silent),
        static_cast<unsigned long long>(starve),
        static_cast<unsigned long long>(underrun),
        static_cast<unsigned long long>(overrun),
        drift.cap_ppm,
        drift.ren_ppm,
        drift.drift_ppm);

    if (disc == 0u || silent == 0u || starve == 0u || underrun == 0u || overrun == 0u ||
        !drift.valid || std::fabs(drift.drift_ppm - 50.0) > 0.1)
    {
        std::fprintf(stderr, "Fault self-test FAILED: one or more injected faults did not register.\n");
        return 1;
    }

    std::printf("Bridge fault-injection self-test passed.\n");
    return 0;
}

void print_usage()
{
    std::printf(
        "Auralyze v%s Native WASAPI System-Wide Bridge\n"
        "Usage:\n"
        "  auralyze_bridge --list\n"
        "  auralyze_bridge --self-test\n"
        "  auralyze_bridge --self-test-faults\n"
        "  auralyze_bridge --in <index|substring> --out <index|substring> "
        "[--sr 48000] [--period-ms 20] [--ipc Local\\AuralyzeV2ControlV5] "
        "[--soak] [--soak-interval 10] [--soak-log <filepath>] "
        "[--fault-inject-stall-ms <N>]\n",
        auralyze_version_string());
}

} // namespace

int main(int argc, char** argv)
{
    bool do_list = false;
    bool do_self_test = false;
    bool do_self_test_faults = false;
    bool soak_enabled = false;
    std::uint32_t soak_interval_sec = 10;
    std::string soak_log_path;
    std::string in_selector;
    std::string out_selector;
    std::uint32_t sample_rate = 48000;
    std::uint32_t period_ms = 20;
    std::uint32_t fault_inject_stall_ms = 0;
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
        else if (arg == "--self-test-faults")
        {
            do_self_test_faults = true;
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
        else if (arg == "--fault-inject-stall-ms" && i + 1 < argc)
        {
            const long v = std::strtol(argv[++i], nullptr, 10);
            fault_inject_stall_ms = static_cast<std::uint32_t>(std::clamp(v, 0L, 5000L));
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
    if (do_self_test_faults)
    {
        return run_self_test_faults();
    }

    if (in_selector.empty() || out_selector.empty())
    {
        print_usage();
        return 1;
    }

    BridgeAudioState state{};
    state.sample_rate = sample_rate;
    state.telemetry_interval_frames = std::max<std::uint32_t>(128u, sample_rate / 50u);
    state.capture_clock_tb.init();
    state.render_clock_tb.init();

    state.handle = auralyze_create();
    if (state.handle == nullptr ||
        auralyze_prepare(state.handle, static_cast<double>(sample_rate), 2, 1.5) != AURALYZE_OK)
    {
        auralyze_destroy(state.handle);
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
        state.counters.last_control_seq.store(init_seq, std::memory_order_relaxed);
        auralyze::ipc::apply_payload_to_c_handle(
            state.handle, state.polled_payload, true, true);
        state.last_autoeq_hash = auralyze::ipc::compute_autoeq_hash(state.polled_payload);
        state.last_autoeq_count = state.polled_payload.autoeq_band_count;
        state.has_applied_autoeq = true;
    }

#ifdef _WIN32
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
#else
    std::signal(SIGINT, signal_handler);
#endif

    auralyze::bridge::WasapiDuplexConfig cfg{};
    cfg.capture_selector = in_selector;
    cfg.render_selector = out_selector;
    cfg.sample_rate = sample_rate;
    cfg.period_ms = period_ms;
    cfg.fault_inject_stall_ms = fault_inject_stall_ms;

    auralyze::bridge::WasapiDuplexEngine engine{};
    std::string start_error;
    if (!engine.start(cfg,
                      render_dsp_callback,
                      &state,
                      &state.counters,
                      &state.capture_clock_tb,
                      &state.render_clock_tb,
                      start_error))
    {
        publish_live_telemetry(state, false);
        auralyze_destroy(state.handle);
        std::fprintf(stderr, "Failed to start native WASAPI duplex engine: %s\n", start_error.c_str());
        return 1;
    }

    publish_live_telemetry(state, true);

    const auralyze::bridge::WasapiNegotiatedFormat& fmt = engine.format();
    std::printf(
        "Auralyze Native WASAPI Bridge Active (MMCSS: Pro Audio, Ctrl+C to stop):\n"
        "  Input          : %s\n"
        "  Output         : %s\n"
        "  Format         : %u Hz stereo float32 (requested period: %u ms)\n"
        "  Capture Buffer : %u frames (%.2f ms) | default period: %.2f ms\n"
        "  Render Buffer  : %u frames (%.2f ms) | default period: %.2f ms\n"
        "  Bridge Ring    : %u frames | pre-roll: %u frames\n"
        "  IPC            : %s\n",
        fmt.capture_name.c_str(),
        fmt.render_name.c_str(),
        fmt.sample_rate,
        fmt.requested_period_ms,
        fmt.capture_buffer_frames,
        (1000.0 * static_cast<double>(fmt.capture_buffer_frames)) / static_cast<double>(fmt.sample_rate),
        fmt.capture_default_period_ms,
        fmt.render_buffer_frames,
        (1000.0 * static_cast<double>(fmt.render_buffer_frames)) / static_cast<double>(fmt.sample_rate),
        fmt.render_default_period_ms,
        fmt.bridge_ring_frames,
        fmt.preroll_frames,
        ipc_name.c_str());
    if (fault_inject_stall_ms > 0u)
    {
        std::printf("  Fault Inject   : one-shot %u ms render stall armed (+2s)\n",
                    fault_inject_stall_ms);
    }
    std::fflush(stdout);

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
            std::fprintf(
                soak_csv,
                "elapsed_s,cap_cb,ren_cb,cap_frames,ren_frames,cap_ppm,ren_ppm,drift_ppm,"
                "cap_disc,cap_silent,ren_starve,ring_underruns,ring_overruns,"
                "ring_fill,ring_trims,ring_trimmed_frames,"
                "max_cap_us,max_ren_us,control_seq\n");
            std::fflush(soak_csv);
        }
    }

    auralyze::bridge::ClockDriftEstimator drift_estimator(
        auralyze::bridge::kDefaultWasapiQpcFreqHz, 0.5);
    const auto soak_start = std::chrono::steady_clock::now();
    auto next_soak_tick = soak_start + std::chrono::seconds(soak_interval_sec);

    while (!g_stop_requested.load(std::memory_order_acquire))
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        auralyze::bridge::ClockSample cs{};
        if (state.capture_clock_tb.consume(cs))
        {
            drift_estimator.update_capture(cs);
        }
        auralyze::bridge::ClockSample rs{};
        if (state.render_clock_tb.consume(rs))
        {
            drift_estimator.update_render(rs);
        }

        if (soak_enabled)
        {
            const auto now = std::chrono::steady_clock::now();
            if (now >= next_soak_tick)
            {
                const auto elapsed_s = static_cast<unsigned long long>(
                    std::chrono::duration_cast<std::chrono::seconds>(now - soak_start).count());
                const std::uint64_t cap_cb =
                    state.counters.capture_callbacks.load(std::memory_order_relaxed);
                const std::uint64_t ren_cb =
                    state.counters.render_callbacks.load(std::memory_order_relaxed);
                const std::uint64_t cap_frames =
                    state.counters.capture_frames_device.load(std::memory_order_relaxed);
                const std::uint64_t ren_frames =
                    state.counters.render_frames_device.load(std::memory_order_relaxed);
                const std::uint64_t cap_disc =
                    state.counters.capture_discontinuities.load(std::memory_order_relaxed);
                const std::uint64_t cap_silent =
                    state.counters.capture_silent_packets.load(std::memory_order_relaxed);
                const std::uint64_t ren_starve =
                    state.counters.render_starvation_events.load(std::memory_order_relaxed);
                const std::uint64_t ring_underruns =
                    state.counters.bridge_ring_underruns.load(std::memory_order_relaxed);
                const std::uint64_t ring_overruns =
                    state.counters.bridge_ring_overruns.load(std::memory_order_relaxed);
                const std::uint64_t ring_fill =
                    state.counters.current_ring_fill.load(std::memory_order_relaxed);
                const std::uint64_t ring_trims =
                    state.counters.ring_trims.load(std::memory_order_relaxed);
                const std::uint64_t ring_trimmed_frames =
                    state.counters.ring_trimmed_frames.load(std::memory_order_relaxed);
                const std::uint64_t max_cap_us =
                    state.counters.max_capture_cb_us.exchange(0, std::memory_order_relaxed);
                const std::uint64_t max_ren_us =
                    state.counters.max_render_cb_us.exchange(0, std::memory_order_relaxed);
                const std::uint64_t ctrl_seq =
                    state.counters.last_control_seq.load(std::memory_order_relaxed);

                const auralyze::bridge::ClockDriftEstimate drift = drift_estimator.compute();

                std::printf(
                    "[SOAK t=%llus] cap_cb=%llu ren_cb=%llu cap_frames=%llu ren_frames=%llu "
                    "drift=%+.2fppm (cap=%+.2f ren=%+.2f%s) "
                    "cap_disc=%llu cap_silent=%llu ren_starve=%llu "
                    "ring_ur=%llu ring_or=%llu ring_fill=%llu ring_trims=%llu ring_trimmed=%llu "
                    "max_cap_us=%llu max_ren_us=%llu\n",
                    elapsed_s,
                    static_cast<unsigned long long>(cap_cb),
                    static_cast<unsigned long long>(ren_cb),
                    static_cast<unsigned long long>(cap_frames),
                    static_cast<unsigned long long>(ren_frames),
                    drift.drift_ppm,
                    drift.cap_ppm,
                    drift.ren_ppm,
                    drift.valid ? "" : " warming",
                    static_cast<unsigned long long>(cap_disc),
                    static_cast<unsigned long long>(cap_silent),
                    static_cast<unsigned long long>(ren_starve),
                    static_cast<unsigned long long>(ring_underruns),
                    static_cast<unsigned long long>(ring_overruns),
                    static_cast<unsigned long long>(ring_fill),
                    static_cast<unsigned long long>(ring_trims),
                    static_cast<unsigned long long>(ring_trimmed_frames),
                    static_cast<unsigned long long>(max_cap_us),
                    static_cast<unsigned long long>(max_ren_us));
                std::fflush(stdout);

                if (soak_csv != nullptr)
                {
                    std::fprintf(
                        soak_csv,
                        "%llu,%llu,%llu,%llu,%llu,%.3f,%.3f,%.3f,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                        elapsed_s,
                        static_cast<unsigned long long>(cap_cb),
                        static_cast<unsigned long long>(ren_cb),
                        static_cast<unsigned long long>(cap_frames),
                        static_cast<unsigned long long>(ren_frames),
                        drift.cap_ppm,
                        drift.ren_ppm,
                        drift.drift_ppm,
                        static_cast<unsigned long long>(cap_disc),
                        static_cast<unsigned long long>(cap_silent),
                        static_cast<unsigned long long>(ren_starve),
                        static_cast<unsigned long long>(ring_underruns),
                        static_cast<unsigned long long>(ring_overruns),
                        static_cast<unsigned long long>(ring_fill),
                        static_cast<unsigned long long>(ring_trims),
                        static_cast<unsigned long long>(ring_trimmed_frames),
                        static_cast<unsigned long long>(max_cap_us),
                        static_cast<unsigned long long>(max_ren_us),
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
    engine.stop();
    publish_live_telemetry(state, false);
    state.ipc.close();
    auralyze_destroy(state.handle);
    return 0;
}
