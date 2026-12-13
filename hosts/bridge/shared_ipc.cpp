#include "shared_ipc.hpp"

#include <algorithm>
#include <atomic>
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
    std::atomic<std::uint32_t> magic;
    std::atomic<std::uint32_t> version;
    std::atomic<std::uint64_t> control_seq;
    ControlPayload control;
    std::atomic<std::uint64_t> telemetry_seq;
    TelemetrySnapshot telemetry;
    std::atomic<std::uint64_t> audio_write_pos;
    float audio_ring[kIpcAudioRingSize];
};

static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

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

    const DWORD size_low = static_cast<DWORD>(sizeof(SharedMemoryBlock));
    HANDLE handle = CreateFileMappingA(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size_low, mapping_name);
    if (handle == nullptr)
    {
        return false;
    }

    const bool already_exists = (GetLastError() == ERROR_ALREADY_EXISTS);
    void* mapped = MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedMemoryBlock));
    if (mapped == nullptr)
    {
        CloseHandle(handle);
        return false;
    }

    auto* block = static_cast<SharedMemoryBlock*>(mapped);
    if (!already_exists)
    {
        std::memset(mapped, 0, sizeof(SharedMemoryBlock));
        block->version.store(kIpcVersion, std::memory_order_relaxed);
        block->magic.store(kIpcMagic, std::memory_order_release);
    }
    else
    {
        const std::uint32_t m = block->magic.load(std::memory_order_acquire);
        const std::uint32_t v = block->version.load(std::memory_order_relaxed);
        if (m != 0u && (m != kIpcMagic || v != kIpcVersion))
        {
            UnmapViewOfFile(mapped);
            CloseHandle(handle);
            return false;
        }
        if (m == 0u)
        {
            block->version.store(kIpcVersion, std::memory_order_relaxed);
            block->magic.store(kIpcMagic, std::memory_order_release);
        }
    }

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

void SharedControlChannel::publish_control(const ControlPayload& payload) noexcept
{
    if (block_ == nullptr)
    {
        return;
    }

    const std::uint64_t seq = block_->control_seq.load(std::memory_order_relaxed);
    const std::uint64_t odd_seq = ((seq & 1ULL) != 0ULL) ? seq : (seq + 1ULL);
    block_->control_seq.store(odd_seq, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_acq_rel);

    block_->control = payload;
    if (block_->control.autoeq_text_len >= kIpcMaxAutoEqBytes)
    {
        block_->control.autoeq_text_len = static_cast<std::uint32_t>(kIpcMaxAutoEqBytes - 1);
    }
    block_->control.autoeq_text[block_->control.autoeq_text_len] = '\0';

    block_->control_seq.store(odd_seq + 1ULL, std::memory_order_release);
}

bool SharedControlChannel::poll_control(std::uint64_t& last_seen_seq,
                                        ControlPayload& out_payload) const noexcept
{
    if (block_ == nullptr)
    {
        return false;
    }
    if (block_->magic.load(std::memory_order_acquire) != kIpcMagic ||
        block_->version.load(std::memory_order_relaxed) != kIpcVersion)
    {
        return false;
    }

    const std::uint64_t s1 = block_->control_seq.load(std::memory_order_acquire);
    if ((s1 & 1ULL) != 0ULL || s1 == last_seen_seq || s1 == 0ULL)
    {
        return false;
    }

    const ControlPayload copy = block_->control;
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint64_t s2 = block_->control_seq.load(std::memory_order_relaxed);
    if (s1 != s2)
    {
        return false;
    }

    last_seen_seq = s1;
    out_payload = copy;
    return true;
}

void SharedControlChannel::publish_telemetry(const TelemetrySnapshot& snap) noexcept
{
    if (block_ == nullptr)
    {
        return;
    }

    const std::uint64_t seq = block_->telemetry_seq.load(std::memory_order_relaxed);
    const std::uint64_t odd_seq = ((seq & 1ULL) != 0ULL) ? seq : (seq + 1ULL);
    block_->telemetry_seq.store(odd_seq, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_acq_rel);

    block_->telemetry = snap;

    block_->telemetry_seq.store(odd_seq + 1ULL, std::memory_order_release);
}

bool SharedControlChannel::read_telemetry(TelemetrySnapshot& out_snap) const noexcept
{
    if (block_ == nullptr)
    {
        return false;
    }
    if (block_->magic.load(std::memory_order_acquire) != kIpcMagic ||
        block_->version.load(std::memory_order_relaxed) != kIpcVersion)
    {
        return false;
    }

    const std::uint64_t s1 = block_->telemetry_seq.load(std::memory_order_acquire);
    if ((s1 & 1ULL) != 0ULL || s1 == 0ULL)
    {
        return false;
    }

    const TelemetrySnapshot copy = block_->telemetry;
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint64_t s2 = block_->telemetry_seq.load(std::memory_order_relaxed);
    if (s1 != s2)
    {
        return false;
    }

    out_snap = copy;
    return true;
}

void SharedControlChannel::publish_mono_audio(const float* mono_samples, std::size_t count) noexcept
{
    if (block_ == nullptr || mono_samples == nullptr || count == 0)
    {
        return;
    }

    const std::uint64_t pos = block_->audio_write_pos.load(std::memory_order_relaxed);
    constexpr std::uint64_t kMask = static_cast<std::uint64_t>(kIpcAudioRingSize - 1);
    for (std::size_t i = 0; i < count; ++i)
    {
        const std::size_t idx =
            static_cast<std::size_t>((pos + static_cast<std::uint64_t>(i)) & kMask);
        block_->audio_ring[idx] = mono_samples[i];
    }

    block_->audio_write_pos.store(pos + static_cast<std::uint64_t>(count),
                                  std::memory_order_release);
}

std::size_t SharedControlChannel::read_mono_audio(std::uint64_t& last_read_pos,
                                                  float* out_samples,
                                                  std::size_t max_count) const noexcept
{
    if (block_ == nullptr || out_samples == nullptr || max_count == 0)
    {
        return 0;
    }
    if (block_->magic.load(std::memory_order_acquire) != kIpcMagic ||
        block_->version.load(std::memory_order_relaxed) != kIpcVersion)
    {
        return 0;
    }

    const std::uint64_t write_pos = block_->audio_write_pos.load(std::memory_order_acquire);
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
