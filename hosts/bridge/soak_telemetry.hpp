#pragma once

#include "ipc_primitives.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

namespace auralyze::bridge
{

inline constexpr std::uint32_t kWasapiBufFlagDataDiscontinuity = 0x1u;
inline constexpr std::uint32_t kWasapiBufFlagSilent = 0x2u;
inline constexpr double kDefaultWasapiQpcFreqHz = 10000000.0; // 100-ns units per MSDN IAudioClock::GetPosition

struct ClockSample
{
    std::uint64_t device_pos{0};
    std::uint64_t device_freq{0};
    std::uint64_t qpc_pos{0};
    std::uint8_t valid{0};
};

static_assert(std::is_trivially_copyable_v<ClockSample>);

struct ClockDriftEstimate
{
    bool valid{false};
    double cap_ppm{0.0};
    double ren_ppm{0.0};
    double drift_ppm{0.0}; // capture rate - render rate (ppm)
    double cap_elapsed_sec{0.0};
    double ren_elapsed_sec{0.0};
};

class ClockDriftEstimator
{
public:
    explicit ClockDriftEstimator(double qpc_freq_hz = kDefaultWasapiQpcFreqHz,
                                 double min_window_sec = 0.5) noexcept
        : qpc_freq_hz_((qpc_freq_hz > 0.0) ? qpc_freq_hz : kDefaultWasapiQpcFreqHz)
        , min_window_sec_((min_window_sec >= 0.0) ? min_window_sec : 0.5)
    {
    }

    void reset() noexcept
    {
        cap_ = EndpointState{};
        ren_ = EndpointState{};
    }

    void update_capture(const ClockSample& sample) noexcept
    {
        update_endpoint(cap_, sample);
    }

    void update_render(const ClockSample& sample) noexcept
    {
        update_endpoint(ren_, sample);
    }

    [[nodiscard]] ClockDriftEstimate compute() const noexcept
    {
        ClockDriftEstimate out{};
        const EndpointEval c = eval_endpoint(cap_);
        const EndpointEval r = eval_endpoint(ren_);
        out.cap_elapsed_sec = c.elapsed_qpc_sec;
        out.ren_elapsed_sec = r.elapsed_qpc_sec;
        out.cap_ppm = c.ppm;
        out.ren_ppm = r.ppm;
        if (c.valid && r.valid)
        {
            out.valid = true;
            out.drift_ppm = c.ppm - r.ppm;
        }
        return out;
    }

private:
    struct EndpointState
    {
        bool anchored{false};
        ClockSample anchor{};
        ClockSample latest{};
    };

    struct EndpointEval
    {
        bool valid{false};
        double ppm{0.0};
        double elapsed_qpc_sec{0.0};
    };

    void update_endpoint(EndpointState& st, const ClockSample& sample) noexcept
    {
        if (sample.valid == 0u || sample.device_freq == 0u)
        {
            return;
        }
        if (!st.anchored ||
            sample.device_freq != st.anchor.device_freq ||
            sample.device_pos < st.latest.device_pos ||
            sample.qpc_pos < st.latest.qpc_pos)
        {
            st.anchored = true;
            st.anchor = sample;
            st.latest = sample;
            return;
        }
        st.latest = sample;
    }

    [[nodiscard]] EndpointEval eval_endpoint(const EndpointState& st) const noexcept
    {
        EndpointEval out{};
        if (!st.anchored || st.anchor.device_freq == 0u)
        {
            return out;
        }
        if (st.latest.qpc_pos <= st.anchor.qpc_pos || st.latest.device_pos < st.anchor.device_pos)
        {
            return out;
        }

        const double dqpc = static_cast<double>(st.latest.qpc_pos - st.anchor.qpc_pos);
        const double dpos = static_cast<double>(st.latest.device_pos - st.anchor.device_pos);
        const double elapsed_qpc_sec = dqpc / qpc_freq_hz_;
        const double elapsed_dev_sec = dpos / static_cast<double>(st.anchor.device_freq);
        out.elapsed_qpc_sec = elapsed_qpc_sec;

        if (elapsed_qpc_sec < min_window_sec_ || elapsed_qpc_sec <= 0.0)
        {
            return out;
        }

        out.ppm = ((elapsed_dev_sec / elapsed_qpc_sec) - 1.0) * 1e6;
        out.valid = true;
        return out;
    }

    double qpc_freq_hz_{kDefaultWasapiQpcFreqHz};
    double min_window_sec_{0.5};
    EndpointState cap_{};
    EndpointState ren_{};
};

/**
 * @brief Lock-free, cache-line aligned SPSC PCM ring buffer between capture & render.
 *
 * Pre-allocated strictly before audio threads start. Zero allocations, zero locks
 * inside push(), push_zeros(), and pop().
 */
class BridgePcmRing
{
public:
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
                  "std::atomic<uint32_t> must be always lock-free");

    BridgePcmRing() noexcept = default;

    void init(std::size_t min_capacity_frames, std::size_t channels = 2u)
    {
        channels_ = std::max<std::size_t>(1u, channels);
        std::size_t cap = 256u;
        while (cap < min_capacity_frames)
        {
            cap *= 2u;
        }
        capacity_frames_ = cap;
        mask_ = static_cast<std::uint32_t>(cap - 1u);
        buffer_.assign(capacity_frames_ * channels_, 0.0f);
        write_idx_.value.store(0u, std::memory_order_relaxed);
        read_idx_.value.store(0u, std::memory_order_relaxed);
    }

    void reset() noexcept
    {
        write_idx_.value.store(0u, std::memory_order_relaxed);
        read_idx_.value.store(0u, std::memory_order_relaxed);
    }

    [[nodiscard]] std::size_t capacity_frames() const noexcept { return capacity_frames_; }
    [[nodiscard]] std::size_t channels() const noexcept { return channels_; }

    [[nodiscard]] std::size_t available_read() const noexcept
    {
        const std::uint32_t r = read_idx_.value.load(std::memory_order_relaxed);
        const std::uint32_t w = write_idx_.value.load(std::memory_order_acquire);
        return static_cast<std::size_t>(w - r);
    }

    // Returns number of dropped frames (0 if all frames fit).
    [[nodiscard]] std::size_t push(const float* interleaved, std::size_t frames) noexcept
    {
        if (interleaved == nullptr || frames == 0u || capacity_frames_ == 0u)
        {
            return 0u;
        }

        const std::uint32_t w = write_idx_.value.load(std::memory_order_relaxed);
        const std::uint32_t r = read_idx_.value.load(std::memory_order_acquire);
        const std::uint32_t used = w - r;
        const std::size_t free_frames = capacity_frames_ - static_cast<std::size_t>(used);
        const std::size_t to_write = std::min(frames, free_frames);
        const std::size_t dropped = frames - to_write;

        if (to_write > 0u)
        {
            const std::size_t start_idx = static_cast<std::size_t>(w & mask_);
            const std::size_t first_part = std::min(to_write, capacity_frames_ - start_idx);
            const std::size_t second_part = to_write - first_part;

            std::memcpy(buffer_.data() + start_idx * channels_,
                        interleaved,
                        first_part * channels_ * sizeof(float));
            if (second_part > 0u)
            {
                std::memcpy(buffer_.data(),
                            interleaved + first_part * channels_,
                            second_part * channels_ * sizeof(float));
            }
            write_idx_.value.store(w + static_cast<std::uint32_t>(to_write),
                                   std::memory_order_release);
        }
        return dropped;
    }

    // Writes explicit zeros without reading any external pointer (for AUDCLNT_BUFFERFLAGS_SILENT).
    // Returns number of dropped frames.
    [[nodiscard]] std::size_t push_zeros(std::size_t frames) noexcept
    {
        if (frames == 0u || capacity_frames_ == 0u)
        {
            return 0u;
        }

        const std::uint32_t w = write_idx_.value.load(std::memory_order_relaxed);
        const std::uint32_t r = read_idx_.value.load(std::memory_order_acquire);
        const std::uint32_t used = w - r;
        const std::size_t free_frames = capacity_frames_ - static_cast<std::size_t>(used);
        const std::size_t to_write = std::min(frames, free_frames);
        const std::size_t dropped = frames - to_write;

        if (to_write > 0u)
        {
            const std::size_t start_idx = static_cast<std::size_t>(w & mask_);
            const std::size_t first_part = std::min(to_write, capacity_frames_ - start_idx);
            const std::size_t second_part = to_write - first_part;

            std::memset(buffer_.data() + start_idx * channels_,
                        0,
                        first_part * channels_ * sizeof(float));
            if (second_part > 0u)
            {
                std::memset(buffer_.data(), 0, second_part * channels_ * sizeof(float));
            }
            write_idx_.value.store(w + static_cast<std::uint32_t>(to_write),
                                   std::memory_order_release);
        }
        return dropped;
    }

    // Zero-pads any deficit frames. Returns number of missing frames (0 if full read).
    [[nodiscard]] std::size_t pop(float* out_interleaved, std::size_t frames) noexcept
    {
        if (out_interleaved == nullptr || frames == 0u)
        {
            return 0u;
        }
        if (capacity_frames_ == 0u)
        {
            std::memset(out_interleaved, 0, frames * channels_ * sizeof(float));
            return frames;
        }

        const std::uint32_t r = read_idx_.value.load(std::memory_order_relaxed);
        const std::uint32_t w = write_idx_.value.load(std::memory_order_acquire);
        const std::size_t avail = static_cast<std::size_t>(w - r);
        const std::size_t to_read = std::min(frames, avail);
        const std::size_t missing = frames - to_read;

        if (to_read > 0u)
        {
            const std::size_t start_idx = static_cast<std::size_t>(r & mask_);
            const std::size_t first_part = std::min(to_read, capacity_frames_ - start_idx);
            const std::size_t second_part = to_read - first_part;

            std::memcpy(out_interleaved,
                        buffer_.data() + start_idx * channels_,
                        first_part * channels_ * sizeof(float));
            if (second_part > 0u)
            {
                std::memcpy(out_interleaved + first_part * channels_,
                            buffer_.data(),
                            second_part * channels_ * sizeof(float));
            }
            read_idx_.value.store(r + static_cast<std::uint32_t>(to_read),
                                  std::memory_order_release);
        }
        if (missing > 0u)
        {
            std::memset(out_interleaved + to_read * channels_,
                        0,
                        missing * channels_ * sizeof(float));
        }
        return missing;
    }

private:
    std::size_t channels_{2u};
    std::size_t capacity_frames_{0u};
    std::uint32_t mask_{0u};
    std::vector<float> buffer_{};
    ipc::detail::CacheLineAtomicU32 write_idx_{};
    ipc::detail::CacheLineAtomicU32 read_idx_{};
};

struct SoakCounters
{
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
                  "std::atomic<uint64_t> must be always lock-free");

    std::atomic<std::uint64_t> capture_callbacks{0};
    std::atomic<std::uint64_t> render_callbacks{0};
    std::atomic<std::uint64_t> capture_frames_device{0};
    std::atomic<std::uint64_t> render_frames_device{0};
    std::atomic<std::uint64_t> capture_discontinuities{0};
    std::atomic<std::uint64_t> capture_silent_packets{0};
    std::atomic<std::uint64_t> render_starvation_events{0};
    std::atomic<std::uint64_t> bridge_ring_underruns{0};
    std::atomic<std::uint64_t> bridge_ring_overruns{0};
    std::atomic<std::uint64_t> max_capture_cb_us{0};
    std::atomic<std::uint64_t> max_render_cb_us{0};
    std::atomic<std::uint64_t> last_control_seq{0};
};

inline void atomic_update_max(std::atomic<std::uint64_t>& target, std::uint64_t value) noexcept
{
    std::uint64_t prev = target.load(std::memory_order_relaxed);
    while (value > prev &&
           !target.compare_exchange_weak(
               prev, value, std::memory_order_relaxed, std::memory_order_relaxed))
    {
    }
}

/**
 * @brief Accounts a single capture packet from IAudioCaptureClient::GetBuffer.
 *
 * Ignores AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY strictly on the very first
 * packet after Start() (per MSDN startup behavior) and counts every subsequent one.
 */
inline void record_capture_packet(SoakCounters& counters,
                                  std::uint64_t num_frames,
                                  std::uint32_t buffer_flags,
                                  bool is_first_packet) noexcept
{
    counters.capture_frames_device.fetch_add(num_frames, std::memory_order_relaxed);
    if ((buffer_flags & kWasapiBufFlagDataDiscontinuity) != 0u && !is_first_packet)
    {
        counters.capture_discontinuities.fetch_add(1u, std::memory_order_relaxed);
    }
    if ((buffer_flags & kWasapiBufFlagSilent) != 0u)
    {
        counters.capture_silent_packets.fetch_add(1u, std::memory_order_relaxed);
    }
}

inline void record_capture_overrun(SoakCounters& counters, std::size_t dropped_frames) noexcept
{
    if (dropped_frames > 0u)
    {
        counters.bridge_ring_overruns.fetch_add(1u, std::memory_order_relaxed);
    }
}

inline void record_render_tick(SoakCounters& counters,
                               std::uint32_t padding_frames,
                               bool preroll_done,
                               std::size_t missing_from_ring) noexcept
{
    if (preroll_done && padding_frames == 0u)
    {
        counters.render_starvation_events.fetch_add(1u, std::memory_order_relaxed);
    }
    if (missing_from_ring > 0u)
    {
        counters.bridge_ring_underruns.fetch_add(1u, std::memory_order_relaxed);
    }
}

} // namespace auralyze::bridge
