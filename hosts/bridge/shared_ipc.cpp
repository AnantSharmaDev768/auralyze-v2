#include "shared_ipc.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#endif

namespace auralyze::ipc
{

struct SharedMemoryBlock
{
    std::uint32_t init_magic;
    std::uint32_t ipc_version;
    std::uint64_t layout_bytes;
    std::atomic<std::uint32_t> init_state; // 0=uninit, 1=initializing, 2=ready
    std::atomic<std::uint32_t> control_initialized;
    std::atomic<std::uint32_t> telemetry_initialized;
    std::uint8_t pad_header[36];

    TripleBuffer<ControlPayload> control_tb;
    TripleBuffer<TelemetrySnapshot> telemetry_tb;

    detail::CacheLineAtomicU64 audio_write_pos;
    alignas(detail::kIpcCacheLine) float audio_ring[kIpcAudioRingSize];
};

static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert((alignof(SharedMemoryBlock) % detail::kIpcCacheLine) == 0);

namespace
{

[[nodiscard]] AuralyzeFilterType to_c_filter_type(std::uint8_t value) noexcept
{
    if (value <= static_cast<std::uint8_t>(AURALYZE_FILTER_ALL_PASS))
    {
        return static_cast<AuralyzeFilterType>(value);
    }
    return AURALYZE_FILTER_BELL;
}

[[nodiscard]] AuralyzeCrossfeedPreset to_c_crossfeed_preset(std::uint8_t mode) noexcept
{
    switch (mode)
    {
    case 1:
        return AURALYZE_CROSSFEED_SUBTLE;
    case 2:
        return AURALYZE_CROSSFEED_MEDIUM;
    case 3:
        return AURALYZE_CROSSFEED_STRONG;
    case 0:
    default:
        return AURALYZE_CROSSFEED_OFF;
    }
}

[[nodiscard]] bool is_block_ready(const SharedMemoryBlock* block) noexcept
{
    return block != nullptr &&
           block->init_state.load(std::memory_order_acquire) == kIpcInitStateReady &&
           block->init_magic == kIpcMagic &&
           block->ipc_version == kIpcVersion &&
           block->layout_bytes == static_cast<std::uint64_t>(sizeof(SharedMemoryBlock));
}

} // namespace

SharedControlChannel::~SharedControlChannel() noexcept
{
    close();
}

bool SharedControlChannel::open_or_create(const char* mapping_name) noexcept
{
    close();

#ifdef _WIN32
    if (mapping_name == nullptr || mapping_name[0] == '\0')
    {
        return false;
    }

    HANDLE init_mutex = CreateMutexA(nullptr, FALSE, kDefaultInitMutexName);
    if (init_mutex == nullptr)
    {
        return false;
    }

    const DWORD wait_res = WaitForSingleObject(init_mutex, 5000);
    if (wait_res != WAIT_OBJECT_0 && wait_res != WAIT_ABANDONED)
    {
        CloseHandle(init_mutex);
        return false;
    }

    const DWORD size_low = static_cast<DWORD>(sizeof(SharedMemoryBlock));
    HANDLE handle = CreateFileMappingA(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size_low, mapping_name);
    if (handle == nullptr)
    {
        ReleaseMutex(init_mutex);
        CloseHandle(init_mutex);
        return false;
    }

    const bool already_exists = (GetLastError() == ERROR_ALREADY_EXISTS);
    void* mapped = MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedMemoryBlock));
    if (mapped == nullptr)
    {
        CloseHandle(handle);
        ReleaseMutex(init_mutex);
        CloseHandle(init_mutex);
        return false;
    }

    auto* block = static_cast<SharedMemoryBlock*>(mapped);
    const bool abandoned_init = (wait_res == WAIT_ABANDONED);
    const std::uint32_t cur_state = block->init_state.load(std::memory_order_acquire);
    if (!already_exists ||
        cur_state == kIpcInitStateUninit ||
        (abandoned_init && cur_state != kIpcInitStateReady))
    {
        std::memset(mapped, 0, sizeof(SharedMemoryBlock));
        block->init_state.store(kIpcInitStateInitializing, std::memory_order_relaxed);
        block->init_magic = kIpcMagic;
        block->ipc_version = kIpcVersion;
        block->layout_bytes = static_cast<std::uint64_t>(sizeof(SharedMemoryBlock));
        block->control_tb.init();
        block->telemetry_tb.init();
        block->init_state.store(kIpcInitStateReady, std::memory_order_release);
    }
    else if (!is_block_ready(block))
    {
        UnmapViewOfFile(mapped);
        CloseHandle(handle);
        ReleaseMutex(init_mutex);
        CloseHandle(init_mutex);
        return false;
    }

    ReleaseMutex(init_mutex);
    CloseHandle(init_mutex);

    mapping_handle_ = handle;
    block_ = block;
    return true;
#else
    (void)mapping_name;
    return false;
#endif
}

void SharedControlChannel::close() noexcept
{
    release_writer_lock();

#ifdef _WIN32
    if (block_ != nullptr)
    {
        UnmapViewOfFile(block_);
        block_ = nullptr;
    }
    if (mapping_handle_ != nullptr)
    {
        CloseHandle(static_cast<HANDLE>(mapping_handle_));
        mapping_handle_ = nullptr;
    }
#else
    block_ = nullptr;
    mapping_handle_ = nullptr;
#endif
}

bool SharedControlChannel::is_open() const noexcept
{
    return block_ != nullptr;
}

bool SharedControlChannel::acquire_writer_lock(const char* mutex_name) noexcept
{
#ifdef _WIN32
    if (writer_mutex_handle_ != nullptr)
    {
        return true;
    }
    if (mutex_name == nullptr || mutex_name[0] == '\0')
    {
        return false;
    }

    HANDLE mutex = CreateMutexA(nullptr, FALSE, mutex_name);
    if (mutex == nullptr)
    {
        return false;
    }

    const DWORD wait_res = WaitForSingleObject(mutex, 0);
    if (wait_res == WAIT_OBJECT_0 || wait_res == WAIT_ABANDONED)
    {
        writer_mutex_handle_ = mutex;
        return true;
    }

    CloseHandle(mutex);
    return false;
#else
    (void)mutex_name;
    return false;
#endif
}

void SharedControlChannel::release_writer_lock() noexcept
{
#ifdef _WIN32
    if (writer_mutex_handle_ != nullptr)
    {
        HANDLE mutex = static_cast<HANDLE>(writer_mutex_handle_);
        ReleaseMutex(mutex);
        CloseHandle(mutex);
        writer_mutex_handle_ = nullptr;
    }
#else
    writer_mutex_handle_ = nullptr;
#endif
}

bool SharedControlChannel::is_writer() const noexcept
{
    return writer_mutex_handle_ != nullptr;
}

void sanitize_control_payload(ControlPayload& payload) noexcept
{
    payload.master_bypass = (payload.master_bypass != 0u) ? 1u : 0u;
    payload.loudness_match_bypass = (payload.loudness_match_bypass != 0u) ? 1u : 0u;
    if (payload.crossfeed_mode > static_cast<std::uint8_t>(AURALYZE_CROSSFEED_STRONG))
    {
        payload.crossfeed_mode = static_cast<std::uint8_t>(AURALYZE_CROSSFEED_OFF);
    }

    payload.limiter_ceiling_db = std::isfinite(payload.limiter_ceiling_db)
                                     ? std::clamp(payload.limiter_ceiling_db, -12.0, -0.1)
                                     : -0.3;
    payload.limiter_release_ms = std::isfinite(payload.limiter_release_ms)
                                     ? std::clamp(payload.limiter_release_ms, 5.0, 500.0)
                                     : 50.0;
    payload.personal_preamp_db = std::isfinite(payload.personal_preamp_db)
                                     ? std::clamp(payload.personal_preamp_db, -24.0, 12.0)
                                     : 0.0;

    if (payload.personal_band_count > static_cast<std::uint32_t>(kIpcMaxPersonalBands))
    {
        payload.personal_band_count = static_cast<std::uint32_t>(kIpcMaxPersonalBands);
    }

    for (std::size_t i = 0; i < kIpcMaxPersonalBands; ++i)
    {
        SharedBandParams& b = payload.personal_bands[i];
        b.enabled = (b.enabled != 0u) ? 1u : 0u;
        if (b.filter_type > static_cast<std::uint8_t>(AURALYZE_FILTER_ALL_PASS))
        {
            b.filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_BELL);
        }
        b.freq_hz = std::isfinite(b.freq_hz) ? std::clamp(b.freq_hz, 20.0, 20000.0) : 1000.0;
        b.q = std::isfinite(b.q) ? std::clamp(b.q, 0.1, 20.0) : 0.7071067811865476;
        b.gain_db = std::isfinite(b.gain_db) ? std::clamp(b.gain_db, -24.0, 24.0) : 0.0;
    }

    if (payload.autoeq_text_len >= kIpcMaxAutoEqBytes)
    {
        payload.autoeq_text_len = static_cast<std::uint32_t>(kIpcMaxAutoEqBytes - 1);
    }
    payload.autoeq_text[payload.autoeq_text_len] = '\0';
}

bool sanitize_output_block(float* interleaved,
                           std::size_t frames,
                           std::size_t channels) noexcept
{
    if (interleaved == nullptr || frames == 0 || channels == 0)
    {
        return false;
    }

    bool caught_non_finite = false;
    const std::size_t total_samples = frames * channels;
    for (std::size_t i = 0; i < total_samples; ++i)
    {
        const float s = interleaved[i];
        if (!std::isfinite(s))
        {
            interleaved[i] = 0.0f;
            caught_non_finite = true;
        }
        else if (s > 1.0f)
        {
            interleaved[i] = 1.0f;
        }
        else if (s < -1.0f)
        {
            interleaved[i] = -1.0f;
        }
    }
    return caught_non_finite;
}

void SharedControlChannel::publish_control(const ControlPayload& payload) noexcept
{
    if (!is_block_ready(block_))
    {
        return;
    }

    ControlPayload sanitized = payload;
    sanitize_control_payload(sanitized);
    block_->control_tb.publish(sanitized);
    block_->control_initialized.store(1u, std::memory_order_release);
}

bool SharedControlChannel::poll_control(ControlPayload& out_payload) const noexcept
{
    if (!is_block_ready(block_))
    {
        return false;
    }
    if (block_->control_initialized.load(std::memory_order_acquire) == 0u)
    {
        return false;
    }
    return block_->control_tb.consume(out_payload);
}

bool SharedControlChannel::read_latest_control(ControlPayload& out_payload) const noexcept
{
    if (!is_block_ready(block_))
    {
        return false;
    }
    if (block_->control_initialized.load(std::memory_order_acquire) == 0u)
    {
        return false;
    }
    block_->control_tb.read_latest(out_payload);
    return true;
}

void SharedControlChannel::publish_telemetry(const TelemetrySnapshot& snap) noexcept
{
    if (!is_block_ready(block_))
    {
        return;
    }

    block_->telemetry_tb.publish(snap);
    block_->telemetry_initialized.store(1u, std::memory_order_release);
}

bool SharedControlChannel::read_telemetry(TelemetrySnapshot& out_snap) const noexcept
{
    if (!is_block_ready(block_))
    {
        return false;
    }
    if (block_->telemetry_initialized.load(std::memory_order_acquire) == 0u)
    {
        return false;
    }
    block_->telemetry_tb.read_latest(out_snap);
    return true;
}

void SharedControlChannel::publish_mono_audio(const float* mono_samples, std::size_t count) noexcept
{
    if (!is_block_ready(block_) || mono_samples == nullptr || count == 0)
    {
        return;
    }

    const std::uint64_t pos = block_->audio_write_pos.value.load(std::memory_order_relaxed);
    constexpr std::uint64_t kMask = static_cast<std::uint64_t>(kIpcAudioRingSize - 1);
    for (std::size_t i = 0; i < count; ++i)
    {
        const std::size_t idx =
            static_cast<std::size_t>((pos + static_cast<std::uint64_t>(i)) & kMask);
        block_->audio_ring[idx] = mono_samples[i];
    }

    block_->audio_write_pos.value.store(pos + static_cast<std::uint64_t>(count),
                                        std::memory_order_release);
}

std::size_t SharedControlChannel::read_mono_audio(std::uint64_t& last_read_pos,
                                                  float* out_samples,
                                                  std::size_t max_count) const noexcept
{
    if (!is_block_ready(block_) || out_samples == nullptr || max_count == 0)
    {
        return 0;
    }

    const std::uint64_t write_pos = block_->audio_write_pos.value.load(std::memory_order_acquire);
    if (write_pos <= last_read_pos)
    {
        return 0;
    }

    constexpr std::uint64_t kRingSize64 = static_cast<std::uint64_t>(kIpcAudioRingSize);
    if (write_pos - last_read_pos > kRingSize64)
    {
        last_read_pos = write_pos - kRingSize64;
    }

    const std::size_t available = static_cast<std::size_t>(write_pos - last_read_pos);
    const std::size_t n = std::min<std::size_t>(available, max_count);
    constexpr std::uint64_t kMask = static_cast<std::uint64_t>(kIpcAudioRingSize - 1);
    for (std::size_t i = 0; i < n; ++i)
    {
        const std::size_t idx =
            static_cast<std::size_t>((last_read_pos + static_cast<std::uint64_t>(i)) & kMask);
        out_samples[i] = block_->audio_ring[idx];
    }

    last_read_pos += static_cast<std::uint64_t>(n);
    return n;
}

void apply_payload_to_c_handle(AuralyzeHandle* handle,
                               const ControlPayload& payload,
                               bool apply_autoeq,
                               bool immediate) noexcept
{
    if (handle == nullptr)
    {
        return;
    }

    const bool imm = immediate;

    if (apply_autoeq && payload.autoeq_text_len > 0)
    {
        const std::size_t safe_len =
            std::min<std::size_t>(payload.autoeq_text_len, kIpcMaxAutoEqBytes - 1);
        if (payload.autoeq_text[safe_len] == '\0')
        {
            (void)auralyze_load_headphone_autoeq(handle, payload.autoeq_text, imm);
        }
        else
        {
            char safe_text[kIpcMaxAutoEqBytes]{};
            std::memcpy(safe_text, payload.autoeq_text, safe_len);
            safe_text[safe_len] = '\0';
            (void)auralyze_load_headphone_autoeq(handle, safe_text, imm);
        }
    }

    (void)auralyze_set_personal_preamp_db(handle, payload.personal_preamp_db, imm);

    const std::size_t count =
        std::min<std::size_t>(payload.personal_band_count, kIpcMaxPersonalBands);
    for (std::size_t i = 0; i < count; ++i)
    {
        const SharedBandParams& src = payload.personal_bands[i];
        AuralyzeBandParams bp{};
        bp.enabled = (src.enabled != 0);
        bp.type = to_c_filter_type(src.filter_type);
        bp.freq_hz = src.freq_hz;
        bp.q = src.q;
        bp.gain_db = src.gain_db;
        (void)auralyze_set_personal_band(handle, i, &bp, imm);
    }

    (void)auralyze_set_crossfeed(
        handle, to_c_crossfeed_preset(payload.crossfeed_mode), imm);
    (void)auralyze_set_limiter(
        handle, payload.limiter_ceiling_db, payload.limiter_release_ms, imm);
    (void)auralyze_set_master_bypass(handle, payload.master_bypass != 0, imm);
    (void)auralyze_set_loudness_match_bypass(
        handle, payload.loudness_match_bypass != 0, imm);
}

std::uint64_t compute_autoeq_hash(const ControlPayload& payload) noexcept
{
    // 64-bit FNV-1a over autoeq_text_len bytes
    const std::size_t len =
        std::min<std::size_t>(payload.autoeq_text_len, kIpcMaxAutoEqBytes);
    std::uint64_t hash = 14695981039346656037ULL;
    for (std::size_t i = 0; i < len; ++i)
    {
        hash ^= static_cast<std::uint8_t>(payload.autoeq_text[i]);
        hash *= 1099511628211ULL;
    }
    hash ^= static_cast<std::uint64_t>(len);
    return hash;
}

} // namespace auralyze::ipc
