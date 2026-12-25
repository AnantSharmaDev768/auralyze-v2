#pragma once

#include "auralyze/auralyze_c_api.h"
#include "ipc_primitives.hpp"

#include <cstddef>
#include <cstdint>

namespace auralyze::ipc
{

inline constexpr std::uint32_t kIpcMagic = 0x41555233u; // "AUR3"
inline constexpr std::uint32_t kIpcVersion = 5u;
inline constexpr std::uint32_t kIpcInitStateUninit = 0u;
inline constexpr std::uint32_t kIpcInitStateInitializing = 1u;
inline constexpr std::uint32_t kIpcInitStateReady = 2u;

inline constexpr const char* kDefaultSharedMemoryName = "Local\\AuralyzeV2ControlV5";
inline constexpr const char* kDefaultInitMutexName = "Local\\AuralyzeV2InitMutex";
inline constexpr const char* kDefaultWriterMutexName = "Local\\AuralyzeV2StudioWriterMutex";

struct SharedMemoryBlock;

class SharedControlChannel
{
public:
    SharedControlChannel() noexcept = default;
    ~SharedControlChannel() noexcept;

    SharedControlChannel(const SharedControlChannel&) = delete;
    SharedControlChannel& operator=(const SharedControlChannel&) = delete;
    SharedControlChannel(SharedControlChannel&&) = delete;
    SharedControlChannel& operator=(SharedControlChannel&&) = delete;

    [[nodiscard]] bool open_or_create(
        const char* mapping_name = kDefaultSharedMemoryName) noexcept;
    void close() noexcept;
    [[nodiscard]] bool is_open() const noexcept;

    [[nodiscard]] bool acquire_writer_lock(
        const char* mutex_name = kDefaultWriterMutexName) noexcept;
    void release_writer_lock() noexcept;
    [[nodiscard]] bool is_writer() const noexcept;

    void publish_control(const ControlPayload& payload) noexcept;
    [[nodiscard]] bool poll_control(ControlPayload& out_payload) const noexcept;
    [[nodiscard]] bool read_latest_control(ControlPayload& out_payload) const noexcept;

    void publish_telemetry(const TelemetrySnapshot& snap) noexcept;
    // Non-mutating live indicator safe for ANY instance (including non-writer Studio).
    [[nodiscard]] bool is_bridge_live() const noexcept;
    // Single-consumer only: returns false without calling consume() if !is_writer().
    [[nodiscard]] bool read_telemetry(TelemetrySnapshot& out_snap) const noexcept;

    // Strict drop-on-full SPSC FFT audio ring. Returns false if block was dropped.
    [[nodiscard]] bool publish_mono_audio(const float* mono_samples, std::size_t count) noexcept;
    // Single-consumer only: returns 0 without touching read_idx if !is_writer().
    [[nodiscard]] std::size_t read_mono_audio(float* out_samples,
                                              std::size_t max_count) const noexcept;
    [[nodiscard]] std::uint32_t dropped_audio_blocks() const noexcept;

private:
    void* mapping_handle_{nullptr};
    void* writer_mutex_handle_{nullptr};
    SharedMemoryBlock* block_{nullptr};
};

void sanitize_control_payload(ControlPayload& payload) noexcept;

[[nodiscard]] bool sanitize_output_block(float* interleaved,
                                         std::size_t frames,
                                         std::size_t channels) noexcept;

// Zero-parsing RT-safe application of pre-parsed AutoEQ POD bands and controls.
void apply_payload_to_c_handle(AuralyzeHandle* handle,
                               const ControlPayload& payload,
                               bool apply_autoeq,
                               bool immediate) noexcept;

[[nodiscard]] std::uint64_t compute_autoeq_hash(const ControlPayload& payload) noexcept;

} // namespace auralyze::ipc
