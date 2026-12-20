#pragma once

#include "auralyze/auralyze_c_api.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace auralyze::ipc
{

inline constexpr std::uint32_t kIpcMagic = 0x41555232u; // "AUR2"
inline constexpr std::uint32_t kIpcVersion = 4u;
inline constexpr std::uint32_t kIpcInitStateUninit = 0u;
inline constexpr std::uint32_t kIpcInitStateInitializing = 1u;
inline constexpr std::uint32_t kIpcInitStateReady = 2u;

inline constexpr std::size_t kIpcMaxPersonalBands = 8;
inline constexpr std::size_t kIpcMaxAutoEqBytes = 8192;
inline constexpr std::size_t kIpcAudioRingSize = 8192;
inline constexpr const char* kDefaultSharedMemoryName = "Local\\AuralyzeV2ControlV4";
inline constexpr const char* kDefaultInitMutexName = "Local\\AuralyzeV2InitMutex";
inline constexpr const char* kDefaultWriterMutexName = "Local\\AuralyzeV2StudioWriterMutex";

static_assert((kIpcAudioRingSize & (kIpcAudioRingSize - 1)) == 0,
              "kIpcAudioRingSize must be a power of two");

struct SharedBandParams
{
    std::uint8_t enabled{0};
    std::uint8_t filter_type{1};
    double freq_hz{1000.0};
    double q{0.7071067811865476};
    double gain_db{0.0};
};

struct ControlPayload
{
    std::uint64_t sequence{0};
    std::uint8_t master_bypass{0};
    std::uint8_t loudness_match_bypass{0};
    std::uint8_t crossfeed_mode{0}; // 0=Off, 1=Subtle, 2=Medium, 3=Strong
    double limiter_ceiling_db{-0.3};
    double limiter_release_ms{50.0};
    double personal_preamp_db{0.0};
    std::uint32_t personal_band_count{0};
    SharedBandParams personal_bands[kIpcMaxPersonalBands]{};
    std::uint32_t autoeq_text_len{0};
    char autoeq_text[kIpcMaxAutoEqBytes]{};
};

struct TelemetrySnapshot
{
    std::uint8_t bridge_active{0};
    std::uint32_t sample_rate{48000};
    double input_peak_dbfs{-120.0};
    double output_peak_dbfs{-120.0};
    double limiter_gr_db{0.0};
    double dry_rms_dbfs{-120.0};
    double wet_rms_dbfs{-120.0};
    double ab_match_gain_db{0.0};
};

static_assert(std::is_trivially_copyable_v<SharedBandParams>);
static_assert(std::is_trivially_copyable_v<ControlPayload>);
static_assert(std::is_trivially_copyable_v<TelemetrySnapshot>);

namespace detail
{

inline constexpr std::size_t kIpcCacheLine = 64;

template <typename T, std::size_t Remainder = (sizeof(T[3]) % kIpcCacheLine)>
struct TripleBufferSlots
{
    alignas(kIpcCacheLine) T items[3]{};
    std::uint8_t pad[kIpcCacheLine - Remainder]{};
};

template <typename T>
struct TripleBufferSlots<T, 0>
{
    alignas(kIpcCacheLine) T items[3]{};
};

struct CacheLineAtomicU32
{
    alignas(kIpcCacheLine) std::atomic<std::uint32_t> value{1u};
    std::uint8_t pad[kIpcCacheLine - sizeof(std::atomic<std::uint32_t>)]{};
};

struct CacheLineU32
{
    alignas(kIpcCacheLine) std::uint32_t value{0u};
    std::uint8_t pad[kIpcCacheLine - sizeof(std::uint32_t)]{};
};

struct CacheLineAtomicU64
{
    alignas(kIpcCacheLine) std::atomic<std::uint64_t> value{0u};
    std::uint8_t pad[kIpcCacheLine - sizeof(std::atomic<std::uint64_t>)]{};
};

static_assert(sizeof(CacheLineAtomicU32) == kIpcCacheLine);
static_assert(sizeof(CacheLineU32) == kIpcCacheLine);
static_assert(sizeof(CacheLineAtomicU64) == kIpcCacheLine);

} // namespace detail

template <typename T>
struct TripleBuffer
{
    static_assert(std::is_trivially_copyable_v<T>,
                  "TripleBuffer T must be trivially copyable");
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
                  "std::atomic<uint32_t> must be always lock-free");

    detail::TripleBufferSlots<T> slots{};
    detail::CacheLineAtomicU32 ready_state{}; // bits [1:0] = ready slot, bit 2 (0x4) = dirty
    detail::CacheLineU32 writer_idx{};
    detail::CacheLineU32 reader_idx{};

    void init() noexcept
    {
        writer_idx.value = 0u;
        reader_idx.value = 2u;
        ready_state.value.store(1u, std::memory_order_release);
    }

    void publish(const T& value) noexcept
    {
        slots.items[writer_idx.value] = value;
        const std::uint32_t prev =
            ready_state.value.exchange(writer_idx.value | 0x4u, std::memory_order_acq_rel);
        writer_idx.value = prev & 0x3u;
    }

    [[nodiscard]] bool consume(T& out) noexcept
    {
        if ((ready_state.value.load(std::memory_order_relaxed) & 0x4u) == 0u)
        {
            return false;
        }
        const std::uint32_t prev =
            ready_state.value.exchange(reader_idx.value, std::memory_order_acq_rel);
        reader_idx.value = prev & 0x3u;
        out = slots.items[reader_idx.value];
        return true;
    }

    void read_latest(T& out) noexcept
    {
        if (!consume(out))
        {
            out = slots.items[reader_idx.value];
        }
    }
};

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
    [[nodiscard]] bool read_telemetry(TelemetrySnapshot& out_snap) const noexcept;

    void publish_mono_audio(const float* mono_samples, std::size_t count) noexcept;
    [[nodiscard]] std::size_t read_mono_audio(std::uint64_t& last_read_pos,
                                              float* out_samples,
                                              std::size_t max_count) const noexcept;

private:
    void* mapping_handle_{nullptr};
    void* writer_mutex_handle_{nullptr};
    SharedMemoryBlock* block_{nullptr};
};

void sanitize_control_payload(ControlPayload& payload) noexcept;

[[nodiscard]] bool sanitize_output_block(float* interleaved,
                                         std::size_t frames,
                                         std::size_t channels) noexcept;

void apply_payload_to_c_handle(AuralyzeHandle* handle,
                               const ControlPayload& payload,
                               bool apply_autoeq,
                               bool immediate) noexcept;

[[nodiscard]] std::uint64_t compute_autoeq_hash(const ControlPayload& payload) noexcept;

} // namespace auralyze::ipc
