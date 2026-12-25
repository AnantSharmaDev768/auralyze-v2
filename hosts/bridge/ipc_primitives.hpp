#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace auralyze::ipc
{

inline constexpr std::size_t kIpcCacheLine = 64;
inline constexpr std::size_t kIpcAudioRingSize = 8192;
inline constexpr std::size_t kIpcMaxPersonalBands = 8;
inline constexpr std::size_t kIpcMaxAutoEqBands = 32;

static_assert((kIpcAudioRingSize & (kIpcAudioRingSize - 1)) == 0,
              "kIpcAudioRingSize must be a power of two");
static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
              "std::atomic<uint32_t> must be always lock-free");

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
    double autoeq_preamp_db{0.0};
    std::uint32_t autoeq_band_count{0}; // 0 = disabled / flat unity
    SharedBandParams autoeq_bands[kIpcMaxAutoEqBands]{};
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
    alignas(kIpcCacheLine) std::atomic<std::uint32_t> value{0u};
    std::uint8_t pad[kIpcCacheLine - sizeof(std::atomic<std::uint32_t>)]{};
};

static_assert(sizeof(CacheLineAtomicU32) == kIpcCacheLine);

} // namespace detail

/**
 * @brief Crash-safe, lock-free single-writer / single-reader TripleBuffer.
 *
 * All three slot indices {ready, reader, writer} and the dirty bit are packed
 * into a single lock-free 32-bit atomic word:
 *   bits [1:0] = ready slot  (0..2)
 *   bit  [2]   = dirty flag  (0 or 1)
 *   bits [4:3] = reader slot (0..2)
 *   bits [6:5] = writer slot (0..2)
 *
 * Because writer and ready slots swap in one atomic instruction, there is NO
 * crash window between publishing a slot and updating the writer's back-buffer
 * index. A reattaching writer after WAIT_ABANDONED always reads a guaranteed
 * disjoint back-buffer index from `state`, even while the consumer runs.
 */
template <typename T>
struct TripleBuffer
{
    static_assert(std::is_trivially_copyable_v<T>,
                  "TripleBuffer T must be trivially copyable");
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
                  "std::atomic<uint32_t> must be always lock-free");

    static constexpr std::uint32_t kDirtyBit = 0x4u;
    static constexpr std::uint32_t kSlotMask = 0x3u;
    static constexpr std::uint32_t kReaderShift = 3u;
    static constexpr std::uint32_t kWriterShift = 5u;

    static constexpr std::uint32_t pack_state(std::uint32_t ready,
                                              bool dirty,
                                              std::uint32_t reader,
                                              std::uint32_t writer) noexcept
    {
        return (ready & kSlotMask) |
               (dirty ? kDirtyBit : 0u) |
               ((reader & kSlotMask) << kReaderShift) |
               ((writer & kSlotMask) << kWriterShift);
    }

    static constexpr bool is_valid_state(std::uint32_t s) noexcept
    {
        const std::uint32_t rdy = s & kSlotMask;
        const std::uint32_t rdr = (s >> kReaderShift) & kSlotMask;
        const std::uint32_t wrt = (s >> kWriterShift) & kSlotMask;
        return rdy < 3u && rdr < 3u && wrt < 3u &&
               rdy != rdr && rdy != wrt && rdr != wrt;
    }

    detail::TripleBufferSlots<T> slots{};
    detail::CacheLineAtomicU32 state{};

    void init() noexcept
    {
        state.value.store(pack_state(1u, false, 2u, 0u), std::memory_order_release);
    }

    [[nodiscard]] std::uint32_t ready_slot() const noexcept
    {
        return state.value.load(std::memory_order_acquire) & kSlotMask;
    }

    [[nodiscard]] std::uint32_t reader_slot() const noexcept
    {
        return (state.value.load(std::memory_order_acquire) >> kReaderShift) & kSlotMask;
    }

    [[nodiscard]] std::uint32_t writer_slot() const noexcept
    {
        return (state.value.load(std::memory_order_acquire) >> kWriterShift) & kSlotMask;
    }

    /**
     * @brief Deterministic crash recovery for a reattaching writer.
     *
     * If `state` holds a valid permutation of {0, 1, 2}, the consumer may
     * continue uninterrupted and the writer resumes with its disjoint slot.
     * Otherwise (e.g. corrupted/uninitialized state), resets cleanly.
     */
    [[nodiscard]] std::uint32_t recover_writer() noexcept
    {
        const std::uint32_t s = state.value.load(std::memory_order_acquire);
        if (!is_valid_state(s))
        {
            init();
            return 0u;
        }
        return (s >> kWriterShift) & kSlotMask;
    }

    void publish(const T& value) noexcept
    {
        std::uint32_t expected = state.value.load(std::memory_order_relaxed);
        const std::uint32_t w = (expected >> kWriterShift) & kSlotMask;
        slots.items[w] = value;

        for (;;)
        {
            const std::uint32_t rdy = expected & kSlotMask;
            const std::uint32_t rdr = (expected >> kReaderShift) & kSlotMask;
            const std::uint32_t desired = pack_state(w, true, rdr, rdy);
            if (state.value.compare_exchange_weak(
                    expected, desired, std::memory_order_acq_rel, std::memory_order_relaxed))
            {
                return;
            }
        }
    }

    [[nodiscard]] bool consume(T& out) noexcept
    {
        std::uint32_t expected = state.value.load(std::memory_order_relaxed);
        for (;;)
        {
            if ((expected & kDirtyBit) == 0u)
            {
                return false;
            }
            const std::uint32_t rdy = expected & kSlotMask;
            const std::uint32_t rdr = (expected >> kReaderShift) & kSlotMask;
            const std::uint32_t wrt = (expected >> kWriterShift) & kSlotMask;
            const std::uint32_t desired = pack_state(rdr, false, rdy, wrt);
            if (state.value.compare_exchange_weak(
                    expected, desired, std::memory_order_acq_rel, std::memory_order_relaxed))
            {
                out = slots.items[rdy];
                return true;
            }
        }
    }

    void read_latest(T& out) noexcept
    {
        if (!consume(out))
        {
            const std::uint32_t rdr =
                (state.value.load(std::memory_order_relaxed) >> kReaderShift) & kSlotMask;
            out = slots.items[rdr];
        }
    }
};

/**
 * @brief Strict drop-on-full, lock-free SPSC audio ring buffer.
 *
 * Never overwrites unread slots. Producer and consumer indices live on
 * separate 64-byte cache lines to prevent false sharing.
 */
template <std::size_t Capacity>
struct DropOnFullSpscRing
{
    static_assert(Capacity >= 2, "Ring capacity must be >= 2");
    static_assert((Capacity & (Capacity - 1)) == 0, "Ring capacity must be a power of two");
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
                  "std::atomic<uint32_t> must be always lock-free");

    static constexpr std::uint32_t kMask = static_cast<std::uint32_t>(Capacity - 1);

    detail::CacheLineAtomicU32 write_idx{};
    detail::CacheLineAtomicU32 read_idx{};
    detail::CacheLineAtomicU32 dropped_blocks{};
    alignas(kIpcCacheLine) float data[Capacity]{};

    void init() noexcept
    {
        write_idx.value.store(0u, std::memory_order_relaxed);
        read_idx.value.store(0u, std::memory_order_relaxed);
        dropped_blocks.value.store(0u, std::memory_order_relaxed);
    }

    [[nodiscard]] bool push_block(const float* samples, std::size_t count) noexcept
    {
        if (samples == nullptr || count == 0)
        {
            return true;
        }
        if (count > Capacity)
        {
            dropped_blocks.value.fetch_add(1u, std::memory_order_relaxed);
            return false;
        }

        const std::uint32_t w = write_idx.value.load(std::memory_order_relaxed);
        const std::uint32_t r = read_idx.value.load(std::memory_order_acquire);
        const std::uint32_t used = w - r;
        const std::uint32_t free_space = static_cast<std::uint32_t>(Capacity) - used;
        if (count > static_cast<std::size_t>(free_space))
        {
            dropped_blocks.value.fetch_add(1u, std::memory_order_relaxed);
            return false;
        }

        for (std::size_t i = 0; i < count; ++i)
        {
            data[(w + static_cast<std::uint32_t>(i)) & kMask] = samples[i];
        }

        write_idx.value.store(w + static_cast<std::uint32_t>(count), std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::size_t pop(float* out_samples, std::size_t max_count) noexcept
    {
        if (out_samples == nullptr || max_count == 0)
        {
            return 0;
        }

        const std::uint32_t r = read_idx.value.load(std::memory_order_relaxed);
        const std::uint32_t w = write_idx.value.load(std::memory_order_acquire);
        const std::uint32_t available = w - r;
        if (available == 0u)
        {
            return 0;
        }

        const std::size_t n = std::min<std::size_t>(static_cast<std::size_t>(available), max_count);
        for (std::size_t i = 0; i < n; ++i)
        {
            out_samples[i] = data[(r + static_cast<std::uint32_t>(i)) & kMask];
        }

        read_idx.value.store(r + static_cast<std::uint32_t>(n), std::memory_order_release);
        return n;
    }

    [[nodiscard]] std::uint32_t dropped_block_count() const noexcept
    {
        return dropped_blocks.value.load(std::memory_order_relaxed);
    }
};

} // namespace auralyze::ipc
