#pragma once

#include "auralyze/audio_buffer_view.hpp"
#include "auralyze/parameter_smoother.hpp"
#include "auralyze/spsc_queue.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace auralyze
{

inline constexpr std::size_t kMaxLimiterChannels = 8;
inline constexpr std::size_t kMaxLookaheadWindow = 2048;

struct LimiterParams
{
    double ceiling_db = -0.3;
    double release_ms = 50.0;
};

struct LimiterCommand
{
    enum class Kind : std::uint8_t
    {
        SetParams,
        SetBypass,
        ResetState
    };

    Kind kind{Kind::SetParams};
    LimiterParams params{};
    bool flag{false};
};

static_assert(std::is_trivially_copyable_v<LimiterCommand>);

namespace detail
{

template <typename T, std::size_t Remainder = (sizeof(T) % kCacheLineBytes)>
struct LimiterPadded
{
    T value{};
    std::array<std::byte, kCacheLineBytes - Remainder> pad{};
};

template <typename T>
struct LimiterPadded<T, 0>
{
    T value{};
};

} // namespace detail

/**
 * @brief Zero-allocation, zero-overshoot 64-bit lookahead peak limiter.
 *
 * Uses a fixed-size circular monotonic-increasing min-deque, instant-attack /
 * exponential-release envelope, and drift-free boxcar moving-average smoothing
 * aligned to the channel delay lines.
 */
class LookaheadLimiter
{
public:
    LookaheadLimiter() noexcept = default;
    ~LookaheadLimiter() noexcept = default;

    LookaheadLimiter(const LookaheadLimiter&) = delete;
    LookaheadLimiter& operator=(const LookaheadLimiter&) = delete;
    LookaheadLimiter(LookaheadLimiter&&) = delete;
    LookaheadLimiter& operator=(LookaheadLimiter&&) = delete;

    void prepare(double sample_rate,
                 std::size_t num_channels,
                 double lookahead_ms = 1.5) noexcept;

    void reset() noexcept;

    [[nodiscard]] std::size_t latency_samples() const noexcept
    {
        return state_.value.delay_samples;
    }

    [[nodiscard]] double current_gain_reduction_db() const noexcept
    {
        return gain_reduction_db_.value.load(std::memory_order_relaxed);
    }

    // Lock-free UI-thread API
    [[nodiscard]] bool set_params(const LimiterParams& params) noexcept;
    [[nodiscard]] bool set_bypass(bool bypassed) noexcept;
    [[nodiscard]] bool post_reset() noexcept;

    // Direct immediate setup helpers
    void apply_params_immediate(const LimiterParams& params) noexcept;
    void apply_bypass_immediate(bool bypassed) noexcept;

    // Real-time processing
    void process(AudioBufferView<float> buffer) noexcept;
    void process(AudioBufferView<double> buffer) noexcept;

private:
    struct DequeEntry
    {
        std::uint64_t index{0};
        double gain{1.0};
    };

    struct AudioState
    {
        LimiterParams params{};
        LinearSmoother<double> wet_mix_smoother{};
        double sample_rate{48000.0};
        double ceiling_lin{0.9660508789898134}; // 10^(-0.3/20)
        double release_alpha{0.0};
        double env_gain{1.0};
        double boxcar_sum{1.0};
        std::size_t num_channels{2};
        std::size_t delay_samples{0};
        std::size_t window_size{1};
        std::size_t delay_pos{0};
        std::size_t boxcar_pos{0};
        std::size_t deque_head{0};
        std::size_t deque_tail{0};
        std::size_t deque_count{0};
        std::uint64_t sample_counter{0};
        bool bypassed{false};

        std::array<DequeEntry, kMaxLookaheadWindow> deque_entries{};
        std::array<double, kMaxLookaheadWindow> boxcar_ring{};
        std::array<std::array<double, kMaxLookaheadWindow>, kMaxLimiterChannels> delay_lines{};
    };

    static_assert(std::atomic<double>::is_always_lock_free,
                  "std::atomic<double> must be always lock-free");

    template <typename SampleType>
    void process_impl(AudioBufferView<SampleType> buffer) noexcept;

    void drain_commands() noexcept;
    void handle_command(const LimiterCommand& cmd) noexcept;
    void update_params_cache(const LimiterParams& params) noexcept;

    SpscQueue<LimiterCommand, 64> command_queue_{};
    detail::LimiterPadded<std::atomic<double>> gain_reduction_db_{};
    detail::LimiterPadded<AudioState> state_{};
};

} // namespace auralyze
