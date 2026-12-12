#include "auralyze/limiter.hpp"
#include "auralyze/denormal_guard.hpp"

#include <algorithm>
#include <cmath>

namespace auralyze
{

namespace
{

constexpr std::size_t kWindowMask = kMaxLookaheadWindow - 1;
constexpr double kMinCeilingDb = -24.0;
constexpr double kMaxCeilingDb = 0.0;
constexpr double kMinReleaseMs = 5.0;
constexpr double kMaxReleaseMs = 1000.0;
constexpr double kBypassRampSec = 0.010;

static_assert((kMaxLookaheadWindow & kWindowMask) == 0,
              "kMaxLookaheadWindow must be a power of two");

[[nodiscard]] LimiterParams sanitize_limiter_params(const LimiterParams& params) noexcept
{
    LimiterParams out = params;
    const double safe_ceiling = std::isfinite(params.ceiling_db) ? params.ceiling_db : -0.3;
    out.ceiling_db = std::clamp(safe_ceiling, kMinCeilingDb, kMaxCeilingDb);

    const double safe_release = std::isfinite(params.release_ms) ? params.release_ms : 50.0;
    out.release_ms = std::clamp(safe_release, kMinReleaseMs, kMaxReleaseMs);
    return out;
}

} // namespace

void LookaheadLimiter::prepare(double sample_rate,
                               std::size_t num_channels,
                               double lookahead_ms) noexcept
{
    AudioState& s = state_.value;
    s.sample_rate = (std::isfinite(sample_rate) && sample_rate > 0.0) ? sample_rate : 48000.0;
    s.num_channels = std::clamp<std::size_t>(num_channels, 1, kMaxLimiterChannels);

    const double safe_lookahead = (std::isfinite(lookahead_ms) && lookahead_ms >= 0.0)
                                      ? lookahead_ms
                                      : 1.5;
    const long long rounded_delay = std::llround(safe_lookahead * s.sample_rate / 1000.0);
    const std::size_t clamped_delay =
        (rounded_delay > 0)
            ? std::min<std::size_t>(static_cast<std::size_t>(rounded_delay), kMaxLookaheadWindow - 1)
            : 0;

    s.delay_samples = clamped_delay;
    s.window_size = clamped_delay + 1;

    update_params_cache(s.params);

    s.wet_mix_smoother.reset(s.sample_rate, kBypassRampSec);
    s.wet_mix_smoother.set_current_and_target(s.bypassed ? 0.0 : 1.0);

    reset();
}

void LookaheadLimiter::reset() noexcept
{
    AudioState& s = state_.value;
    for (auto& line : s.delay_lines)
    {
        line.fill(0.0);
    }
    s.boxcar_ring.fill(1.0);
    s.delay_pos = 0;
    s.boxcar_pos = 0;
    s.boxcar_sum = static_cast<double>(s.window_size);
    s.env_gain = 1.0;
    s.deque_head = 0;
    s.deque_tail = 0;
    s.deque_count = 0;
    s.sample_counter = 0;
    gain_reduction_db_.value.store(0.0, std::memory_order_relaxed);
}

bool LookaheadLimiter::set_params(const LimiterParams& params) noexcept
{
    LimiterCommand cmd{};
    cmd.kind = LimiterCommand::Kind::SetParams;
    cmd.params = params;
    return command_queue_.try_push(cmd);
}

bool LookaheadLimiter::set_bypass(bool bypassed) noexcept
{
    LimiterCommand cmd{};
    cmd.kind = LimiterCommand::Kind::SetBypass;
    cmd.flag = bypassed;
    return command_queue_.try_push(cmd);
}

bool LookaheadLimiter::post_reset() noexcept
{
    LimiterCommand cmd{};
    cmd.kind = LimiterCommand::Kind::ResetState;
    return command_queue_.try_push(cmd);
}

void LookaheadLimiter::apply_params_immediate(const LimiterParams& params) noexcept
{
    update_params_cache(params);
}

void LookaheadLimiter::apply_bypass_immediate(bool bypassed) noexcept
{
    AudioState& s = state_.value;
    s.bypassed = bypassed;
    s.wet_mix_smoother.set_current_and_target(s.bypassed ? 0.0 : 1.0);
    if (s.bypassed)
    {
        gain_reduction_db_.value.store(0.0, std::memory_order_relaxed);
    }
}

void LookaheadLimiter::process(AudioBufferView<float> buffer) noexcept
{
    process_impl(buffer);
}

void LookaheadLimiter::process(AudioBufferView<double> buffer) noexcept
{
    process_impl(buffer);
}

template <typename SampleType>
void LookaheadLimiter::process_impl(AudioBufferView<SampleType> buffer) noexcept
{
    ScopedDenormalGuard guard;

    drain_commands();

    AudioState& s = state_.value;
    const std::size_t channels = std::min(buffer.num_channels(), s.num_channels);
    const std::size_t frames = buffer.num_frames();
    if (channels == 0 || frames == 0)
    {
        return;
    }

    std::array<SampleType*, kMaxLimiterChannels> channel_ptrs{};
    for (std::size_t ch = 0; ch < channels; ++ch)
    {
        channel_ptrs[ch] = buffer.channel_span(ch).data();
    }

    const double ceiling_lin = s.ceiling_lin;
    const double release_alpha = s.release_alpha;
    const std::size_t delay_samples = s.delay_samples;
    const std::size_t window_size = s.window_size;

    double min_gain_in_block = 1.0;

    for (std::size_t n = 0; n < frames; ++n)
    {
        // 1. Channel-linked instantaneous peak across all active channels
        double peak = 0.0;
        for (std::size_t ch = 0; ch < channels; ++ch)
        {
            const SampleType* samples = channel_ptrs[ch];
            if (samples != nullptr)
            {
                const double abs_val = std::abs(static_cast<double>(samples[n]));
                if (abs_val > peak)
                {
                    peak = abs_val;
                }
            }
        }

        // 2. Required instantaneous gain
        const double g_req = (peak > ceiling_lin) ? std::clamp(ceiling_lin / peak, 0.0, 1.0) : 1.0;

        // 3. Monotonic-increasing deque over [sample_counter - window_size + 1 .. sample_counter]
        while (s.deque_count > 0 &&
               (s.deque_entries[s.deque_head].index + window_size) <= s.sample_counter)
        {
            s.deque_head = (s.deque_head + 1) & kWindowMask;
            --s.deque_count;
        }

        while (s.deque_count > 0)
        {
            const std::size_t back_idx = (s.deque_tail + kMaxLookaheadWindow - 1) & kWindowMask;
            if (s.deque_entries[back_idx].gain >= g_req)
            {
                s.deque_tail = back_idx;
                --s.deque_count;
            }
            else
            {
                break;
            }
        }

        s.deque_entries[s.deque_tail] = DequeEntry{s.sample_counter, g_req};
        s.deque_tail = (s.deque_tail + 1) & kWindowMask;
        ++s.deque_count;
        ++s.sample_counter;

        const double g_min = s.deque_entries[s.deque_head].gain;

        // 4. Instant-attack / smooth exponential-release envelope
        if (g_min < s.env_gain)
        {
            s.env_gain = g_min;
        }
        else
        {
            s.env_gain += release_alpha * (g_min - s.env_gain);
        }

        // 5. Exact window_size boxcar moving average with drift-free periodic resync
        s.boxcar_sum -= s.boxcar_ring[s.boxcar_pos];
        s.boxcar_ring[s.boxcar_pos] = s.env_gain;
        s.boxcar_sum += s.env_gain;
        ++s.boxcar_pos;
        if (s.boxcar_pos >= window_size)
        {
            s.boxcar_pos = 0;
            double exact_sum = 0.0;
            for (std::size_t i = 0; i < window_size; ++i)
            {
                exact_sum += s.boxcar_ring[i];
            }
            s.boxcar_sum = exact_sum;
        }

        const double g_smooth = std::min(s.boxcar_sum / static_cast<double>(window_size), 1.0);
        if (g_smooth < min_gain_in_block)
        {
            min_gain_in_block = g_smooth;
        }

        const double wet_mix = s.wet_mix_smoother.next();

        // 6 & 7. Delay each channel by delay_samples and apply stereo-linked gain + bypass crossfade
        for (std::size_t ch = 0; ch < channels; ++ch)
        {
            SampleType* samples = channel_ptrs[ch];
            if (samples == nullptr)
            {
                continue;
            }

            const double in_sample = static_cast<double>(samples[n]);
            double delayed = in_sample;
            if (delay_samples > 0)
            {
                delayed = s.delay_lines[ch][s.delay_pos];
                s.delay_lines[ch][s.delay_pos] = in_sample;
            }

            double out = delayed;
            if (wet_mix > 0.0)
            {
                const double wet = delayed * g_smooth;
                out = (wet_mix >= 1.0) ? wet : (delayed + wet_mix * (wet - delayed));
            }
            samples[n] = static_cast<SampleType>(out);
        }

        if (delay_samples > 0)
        {
            ++s.delay_pos;
            if (s.delay_pos >= delay_samples)
            {
                s.delay_pos = 0;
            }
        }
    }

    // 8. Update relaxed UI metering atomic
    if (!s.wet_mix_smoother.is_smoothing() && s.wet_mix_smoother.current() == 0.0)
    {
        gain_reduction_db_.value.store(0.0, std::memory_order_relaxed);
    }
    else
    {
        const double gr_db = (min_gain_in_block >= 1.0)
                                 ? 0.0
                                 : (20.0 * std::log10(std::max(min_gain_in_block, 1e-12)));
        gain_reduction_db_.value.store(gr_db, std::memory_order_relaxed);
    }
}

void LookaheadLimiter::drain_commands() noexcept
{
    LimiterCommand cmd{};
    while (command_queue_.try_pop(cmd))
    {
        handle_command(cmd);
    }
}

void LookaheadLimiter::handle_command(const LimiterCommand& cmd) noexcept
{
    switch (cmd.kind)
    {
    case LimiterCommand::Kind::SetParams:
        update_params_cache(cmd.params);
        break;

    case LimiterCommand::Kind::SetBypass:
        state_.value.bypassed = cmd.flag;
        state_.value.wet_mix_smoother.set_target(state_.value.bypassed ? 0.0 : 1.0);
        break;

    case LimiterCommand::Kind::ResetState:
        reset();
        break;
    }
}

void LookaheadLimiter::update_params_cache(const LimiterParams& params) noexcept
{
    AudioState& s = state_.value;
    s.params = sanitize_limiter_params(params);
    s.ceiling_lin = std::pow(10.0, s.params.ceiling_db / 20.0);
    const double release_sec = s.params.release_ms * 0.001;
    s.release_alpha = 1.0 - std::exp(-1.0 / (release_sec * s.sample_rate));
}

} // namespace auralyze
