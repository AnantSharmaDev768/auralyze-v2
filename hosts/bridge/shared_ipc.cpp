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
    std::atomic<std::uint32_t> bridge_active_flag;
    std::uint8_t pad_header[32];

    TripleBuffer<ControlPayload> control_tb;
    TripleBuffer<TelemetrySnapshot> telemetry_tb;
    DropOnFullSpscRing<kIpcAudioRingSize> audio_ring;
};

static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
static_assert((alignof(SharedMemoryBlock) % kIpcCacheLine) == 0);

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

void sanitize_band_array(SharedBandParams* bands, std::size_t count) noexcept
{
    for (std::size_t i = 0; i < count; ++i)
    {
        SharedBandParams& b = bands[i];
        b.enabled = (b.enabled != 0u) ? 1u : 0u;
        if (b.filter_type > static_cast<std::uint8_t>(AURALYZE_FILTER_ALL_PASS))
        {
            b.filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_BELL);
        }
        b.freq_hz = std::isfinite(b.freq_hz) ? std::clamp(b.freq_hz, 20.0, 20000.0) : 1000.0;
        b.q = std::isfinite(b.q) ? std::clamp(b.q, 0.1, 20.0) : 0.7071067811865476;
        b.gain_db = std::isfinite(b.gain_db) ? std::clamp(b.gain_db, -24.0, 24.0) : 0.0;
    }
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
        block->bridge_active_flag.store(0u, std::memory_order_relaxed);
        block->control_tb.init();
        block->telemetry_tb.init();
        block->audio_ring.init();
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
        if (is_block_ready(block_))
        {
            // Guaranteed-disjoint slot recovery if previous writer crashed mid-flight.
            (void)block_->control_tb.recover_writer();
        }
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
    payload.autoeq_preamp_db = std::isfinite(payload.autoeq_preamp_db)
                                   ? std::clamp(payload.autoeq_preamp_db, -24.0, 12.0)
                                   : 0.0;

    if (payload.personal_band_count > static_cast<std::uint32_t>(kIpcMaxPersonalBands))
    {
        payload.personal_band_count = static_cast<std::uint32_t>(kIpcMaxPersonalBands);
    }
    if (payload.autoeq_band_count > static_cast<std::uint32_t>(kIpcMaxAutoEqBands))
    {
        payload.autoeq_band_count = static_cast<std::uint32_t>(kIpcMaxAutoEqBands);
    }

    sanitize_band_array(payload.personal_bands, kIpcMaxPersonalBands);
    sanitize_band_array(payload.autoeq_bands, kIpcMaxAutoEqBands);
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

    block_->bridge_active_flag.store((snap.bridge_active != 0u) ? 1u : 0u,
                                     std::memory_order_release);
    block_->telemetry_tb.publish(snap);
    block_->telemetry_initialized.store(1u, std::memory_order_release);
}

bool SharedControlChannel::is_bridge_live() const noexcept
{
    if (!is_block_ready(block_))
    {
        return false;
    }
    return block_->bridge_active_flag.load(std::memory_order_acquire) != 0u;
}

bool SharedControlChannel::read_telemetry(TelemetrySnapshot& out_snap) const noexcept
{
    // Single-consumer invariant: non-writer Studio instances MUST NOT call consume().
    if (!is_writer() || !is_block_ready(block_))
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

bool SharedControlChannel::publish_mono_audio(const float* mono_samples, std::size_t count) noexcept
{
    if (!is_block_ready(block_))
    {
        return false;
    }
    return block_->audio_ring.push_block(mono_samples, count);
}

std::size_t SharedControlChannel::read_mono_audio(float* out_samples,
                                                  std::size_t max_count) const noexcept
{
    // Single-consumer invariant: non-writer Studio instances MUST NOT touch read_idx.
    if (!is_writer() || !is_block_ready(block_))
    {
        return 0;
    }
    return block_->audio_ring.pop(out_samples, max_count);
}

std::uint32_t SharedControlChannel::dropped_audio_blocks() const noexcept
{
    if (!is_block_ready(block_))
    {
        return 0u;
    }
    return block_->audio_ring.dropped_block_count();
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

    if (apply_autoeq)
    {
        const std::size_t autoeq_count =
            std::min<std::size_t>(payload.autoeq_band_count, kIpcMaxAutoEqBands);
        if (autoeq_count == 0u && payload.autoeq_preamp_db == 0.0)
        {
            (void)auralyze_clear_headphone_eq(handle, imm);
        }
        else
        {
            (void)auralyze_set_headphone_preamp_db(handle, payload.autoeq_preamp_db, imm);
            for (std::size_t i = 0; i < autoeq_count; ++i)
            {
                const SharedBandParams& src = payload.autoeq_bands[i];
                AuralyzeBandParams bp{};
                bp.enabled = (src.enabled != 0u);
                bp.type = to_c_filter_type(src.filter_type);
                bp.freq_hz = src.freq_hz;
                bp.q = src.q;
                bp.gain_db = src.gain_db;
                (void)auralyze_set_headphone_band(handle, i, &bp, imm);
            }
            AuralyzeBandParams disabled{};
            disabled.enabled = false;
            disabled.type = AURALYZE_FILTER_BYPASS;
            disabled.freq_hz = 1000.0;
            disabled.q = 0.7071067811865476;
            disabled.gain_db = 0.0;
            for (std::size_t i = autoeq_count; i < kIpcMaxAutoEqBands; ++i)
            {
                (void)auralyze_set_headphone_band(handle, i, &disabled, imm);
            }
        }
    }

    (void)auralyze_set_personal_preamp_db(handle, payload.personal_preamp_db, imm);

    const std::size_t count =
        std::min<std::size_t>(payload.personal_band_count, kIpcMaxPersonalBands);
    for (std::size_t i = 0; i < count; ++i)
    {
        const SharedBandParams& src = payload.personal_bands[i];
        AuralyzeBandParams bp{};
        bp.enabled = (src.enabled != 0u);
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
    (void)auralyze_set_master_bypass(handle, payload.master_bypass != 0u, imm);
    (void)auralyze_set_loudness_match_bypass(
        handle, payload.loudness_match_bypass != 0u, imm);
}

std::uint64_t compute_autoeq_hash(const ControlPayload& payload) noexcept
{
    auto mix = [](std::uint64_t& h, const void* ptr, std::size_t len) noexcept {
        const auto* bytes = static_cast<const std::uint8_t*>(ptr);
        for (std::size_t i = 0; i < len; ++i)
        {
            h ^= bytes[i];
            h *= 1099511628211ULL;
        }
    };

    std::uint64_t hash = 14695981039346656037ULL;
    const std::uint32_t count =
        std::min<std::uint32_t>(payload.autoeq_band_count,
                                static_cast<std::uint32_t>(kIpcMaxAutoEqBands));
    mix(hash, &payload.autoeq_preamp_db, sizeof(payload.autoeq_preamp_db));
    mix(hash, &count, sizeof(count));
    for (std::uint32_t i = 0; i < count; ++i)
    {
        const SharedBandParams& b = payload.autoeq_bands[i];
        mix(hash, &b.enabled, sizeof(b.enabled));
        mix(hash, &b.filter_type, sizeof(b.filter_type));
        mix(hash, &b.freq_hz, sizeof(b.freq_hz));
        mix(hash, &b.q, sizeof(b.q));
        mix(hash, &b.gain_db, sizeof(b.gain_db));
    }
    return hash;
}

} // namespace auralyze::ipc
