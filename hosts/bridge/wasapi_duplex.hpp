#pragma once

#include "soak_telemetry.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace auralyze::bridge
{

struct AudioDeviceInfo
{
    std::string id;
    std::string name;
    bool is_default{false};
};

struct WasapiDuplexConfig
{
    std::string capture_selector;
    std::string render_selector;
    std::uint32_t sample_rate{48000};
    std::uint32_t period_ms{20};
    std::uint32_t fault_inject_stall_ms{0};
};

struct WasapiNegotiatedFormat
{
    std::string capture_name;
    std::string render_name;
    std::uint32_t sample_rate{48000};
    std::uint32_t requested_period_ms{20};
    std::uint32_t capture_buffer_frames{0};
    std::uint32_t render_buffer_frames{0};
    double capture_default_period_ms{0.0};
    double render_default_period_ms{0.0};
    std::uint32_t bridge_ring_frames{0};
    std::uint32_t preroll_frames{0};
};

using RenderProcessFn = void (*)(float* interleaved_stereo,
                                 std::size_t frame_count,
                                 void* user_data) noexcept;

[[nodiscard]] bool enumerate_wasapi_devices(std::vector<AudioDeviceInfo>& out_capture,
                                            std::vector<AudioDeviceInfo>& out_render,
                                            std::string& out_error);

class WasapiDuplexEngine
{
public:
    WasapiDuplexEngine() noexcept;
    ~WasapiDuplexEngine() noexcept;

    WasapiDuplexEngine(const WasapiDuplexEngine&) = delete;
    WasapiDuplexEngine& operator=(const WasapiDuplexEngine&) = delete;
    WasapiDuplexEngine(WasapiDuplexEngine&&) = delete;
    WasapiDuplexEngine& operator=(WasapiDuplexEngine&&) = delete;

    [[nodiscard]] bool start(const WasapiDuplexConfig& config,
                             RenderProcessFn process_fn,
                             void* user_data,
                             SoakCounters* counters,
                             ipc::TripleBuffer<ClockSample>* capture_clock_tb,
                             ipc::TripleBuffer<ClockSample>* render_clock_tb,
                             std::string& out_error);

    void stop() noexcept;

    [[nodiscard]] bool is_running() const noexcept { return running_; }
    [[nodiscard]] const WasapiNegotiatedFormat& format() const noexcept { return format_; }

private:
    struct Impl;
    Impl* impl_{nullptr};
    bool running_{false};
    WasapiNegotiatedFormat format_{};
};

} // namespace auralyze::bridge
