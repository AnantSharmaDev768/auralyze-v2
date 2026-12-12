#include "auralyze/crossfeed.hpp"
#include "auralyze/denormal_guard.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace auralyze
{

namespace
{

constexpr double kMinCutoffHz = 300.0;
constexpr double kMaxCutoffHz = 2000.0;
constexpr double kMinFeedDb = 1.0;
constexpr double kMaxFeedDb = 20.0;
constexpr double kBypassRampSec = 0.010;

[[nodiscard]] CrossfeedParams sanitize_crossfeed_params(double sample_rate,
                                                        const CrossfeedParams& params) noexcept
{
    CrossfeedParams out = params;
    const double nyquist_limit = (sample_rate > 0.0) ? (0.45 * sample_rate) : kMaxCutoffHz;
    const double upper_cutoff = std::min(kMaxCutoffHz, nyquist_limit);
    const double lower_cutoff = std::min(kMinCutoffHz, upper_cutoff);
    const double safe_cutoff = std::isfinite(params.cutoff_hz) ? params.cutoff_hz : 700.0;
    out.cutoff_hz = std::clamp(safe_cutoff, lower_cutoff, upper_cutoff);

    const double safe_feed = std::isfinite(params.feed_db) ? params.feed_db : 6.0;
    out.feed_db = std::clamp(safe_feed, kMinFeedDb, kMaxFeedDb);
    return out;
}

[[nodiscard]] double compute_crossfeed_fraction(double feed_db) noexcept
{
    return 1.0 / (1.0 + std::pow(10.0, feed_db / 20.0));
}

[[nodiscard]] double compute_tpt_one_pole_g(double sample_rate, double cutoff_hz) noexcept
{
    const double g = std::tan(std::numbers::pi * cutoff_hz / sample_rate);
    return g / (1.0 + g);
}

} // namespace

void Crossfeed::prepare(double sample_rate, double smoothing_tau_sec) noexcept
{
    AudioState& s = state_.value;
    s.sample_rate = (std::isfinite(sample_rate) && sample_rate > 0.0) ? sample_rate : 48000.0;
    s.smoothing_tau_sec = (std::isfinite(smoothing_tau_sec) && smoothing_tau_sec >= 0.0)
                              ? smoothing_tau_sec
                              : 0.015;

    s.params = sanitize_crossfeed_params(s.sample_rate, s.params);

    s.cutoff_smoother.reset(s.sample_rate, s.smoothing_tau_sec, 1e-4);
    s.cutoff_smoother.set_current_and_target(s.params.cutoff_hz);
    update_one_pole_gain(s.params.cutoff_hz);

    s.fraction_smoother.reset(s.sample_rate, s.smoothing_tau_sec, 1e-7);
    s.fraction_smoother.set_current_and_target(compute_crossfeed_fraction(s.params.feed_db));

    s.wet_mix_smoother.reset(s.sample_rate, kBypassRampSec);
    s.wet_mix_smoother.set_current_and_target(s.bypassed ? 0.0 : 1.0);

    reset();
}

void Crossfeed::reset() noexcept
{
    state_.value.lp_state = 0.0;
}

bool Crossfeed::set_params(const CrossfeedParams& params) noexcept
{
    CrossfeedCommand cmd{};
    cmd.kind = CrossfeedCommand::Kind::SetParams;
    cmd.params = params;
    return command_queue_.try_push(cmd);
}

bool Crossfeed::set_preset(CrossfeedPreset preset) noexcept
{
    return set_params(CrossfeedParams::from_preset(preset));
}

bool Crossfeed::set_bypass(bool bypassed) noexcept
{
    CrossfeedCommand cmd{};
    cmd.kind = CrossfeedCommand::Kind::SetBypass;
    cmd.flag = bypassed;
    return command_queue_.try_push(cmd);
}

bool Crossfeed::post_reset() noexcept
{
    CrossfeedCommand cmd{};
    cmd.kind = CrossfeedCommand::Kind::ResetState;
    return command_queue_.try_push(cmd);
}

void Crossfeed::apply_params_immediate(const CrossfeedParams& params) noexcept
{
    AudioState& s = state_.value;
    s.params = sanitize_crossfeed_params(s.sample_rate, params);
    s.cutoff_smoother.set_current_and_target(s.params.cutoff_hz);
    update_one_pole_gain(s.params.cutoff_hz);
    s.fraction_smoother.set_current_and_target(compute_crossfeed_fraction(s.params.feed_db));
}

void Crossfeed::apply_bypass_immediate(bool bypassed) noexcept
{
    AudioState& s = state_.value;
    s.bypassed = bypassed;
    s.wet_mix_smoother.set_current_and_target(s.bypassed ? 0.0 : 1.0);
}

void Crossfeed::process(AudioBufferView<float> buffer) noexcept
{
    process_impl(buffer);
}

void Crossfeed::process(AudioBufferView<double> buffer) noexcept
{
    process_impl(buffer);
}

void Crossfeed::evaluate_hard_panned_response(double sample_rate,
                                              const CrossfeedParams& params,
                                              double freq_hz,
                                              std::complex<double>& out_ipsi,
                                              std::complex<double>& out_contra) noexcept
{
    if (!std::isfinite(sample_rate) || sample_rate <= 0.0 || !std::isfinite(freq_hz))
    {
        out_ipsi = std::complex<double>{1.0, 0.0};
        out_contra = std::complex<double>{0.0, 0.0};
        return;
    }

    const CrossfeedParams p = sanitize_crossfeed_params(sample_rate, params);
    const double c = compute_crossfeed_fraction(p.feed_db);
    const double g = std::tan(std::numbers::pi * p.cutoff_hz / sample_rate);
    const double clamped_freq = std::clamp(freq_hz, 0.0, 0.4999 * sample_rate);
    const double w = std::tan(std::numbers::pi * clamped_freq / sample_rate) / g;

    const std::complex<double> h_lp = 1.0 / std::complex<double>{1.0, w};
    out_contra = c * h_lp;
    out_ipsi = 1.0 - out_contra;
}

template <typename SampleType>
void Crossfeed::process_impl(AudioBufferView<SampleType> buffer) noexcept
{
    ScopedDenormalGuard guard;

    drain_commands();

    AudioState& s = state_.value;
    const std::size_t frames = buffer.num_frames();
    if (buffer.num_channels() < 2 || frames == 0)
    {
        return;
    }

    SampleType* left = buffer.channel_span(0).data();
    SampleType* right = buffer.channel_span(1).data();
    if (left == nullptr || right == nullptr)
    {
        return;
    }

    if (!s.wet_mix_smoother.is_smoothing() && s.wet_mix_smoother.current() == 0.0)
    {
        return;
    }

    const bool steady_state = !s.cutoff_smoother.is_smoothing() &&
                              !s.fraction_smoother.is_smoothing() &&
                              !s.wet_mix_smoother.is_smoothing();

    if (steady_state)
    {
        const double G = s.one_pole_g;
        const double c = s.fraction_smoother.current();
        double lp_state = s.lp_state;

        for (std::size_t n = 0; n < frames; ++n)
        {
            const double l_in = static_cast<double>(left[n]);
            const double r_in = static_cast<double>(right[n]);
            const double diff = l_in - r_in;

            const double v = (diff - lp_state) * G;
            const double lp_diff = v + lp_state;
            lp_state = lp_diff + v;
            if (std::abs(lp_state) < 1e-250)
            {
                lp_state = 0.0;
            }

            left[n] = static_cast<SampleType>(l_in - c * lp_diff);
            right[n] = static_cast<SampleType>(r_in + c * lp_diff);
        }

        s.lp_state = lp_state;
        return;
    }

    double lp_state = s.lp_state;
    for (std::size_t n = 0; n < frames; ++n)
    {
        const double wet_mix = s.wet_mix_smoother.next();
        if (s.cutoff_smoother.is_smoothing())
        {
            const double fc = s.cutoff_smoother.next();
            update_one_pole_gain(fc);
        }
        const double G = s.one_pole_g;
        const double c = s.fraction_smoother.next();

        const double l_dry = static_cast<double>(left[n]);
        const double r_dry = static_cast<double>(right[n]);
        const double diff = l_dry - r_dry;

        const double v = (diff - lp_state) * G;
        const double lp_diff = v + lp_state;
        lp_state = lp_diff + v;
        if (std::abs(lp_state) < 1e-250)
        {
            lp_state = 0.0;
        }

        const double l_wet = l_dry - c * lp_diff;
        const double r_wet = r_dry + c * lp_diff;

        const double l_out = (wet_mix >= 1.0) ? l_wet : (l_dry + wet_mix * (l_wet - l_dry));
        const double r_out = (wet_mix >= 1.0) ? r_wet : (r_dry + wet_mix * (r_wet - r_dry));

        left[n] = static_cast<SampleType>(l_out);
        right[n] = static_cast<SampleType>(r_out);
    }

    s.lp_state = lp_state;
}

void Crossfeed::drain_commands() noexcept
{
    CrossfeedCommand cmd{};
    while (command_queue_.try_pop(cmd))
    {
        handle_command(cmd);
    }
}

void Crossfeed::handle_command(const CrossfeedCommand& cmd) noexcept
{
    AudioState& s = state_.value;
    switch (cmd.kind)
    {
    case CrossfeedCommand::Kind::SetParams:
        s.params = sanitize_crossfeed_params(s.sample_rate, cmd.params);
        s.cutoff_smoother.set_target(s.params.cutoff_hz);
        s.fraction_smoother.set_target(compute_crossfeed_fraction(s.params.feed_db));
        break;

    case CrossfeedCommand::Kind::SetBypass:
        s.bypassed = cmd.flag;
        s.wet_mix_smoother.set_target(s.bypassed ? 0.0 : 1.0);
        break;

    case CrossfeedCommand::Kind::ResetState:
        reset();
        break;
    }
}

void Crossfeed::update_one_pole_gain(double cutoff_hz) noexcept
{
    state_.value.one_pole_g = compute_tpt_one_pole_g(state_.value.sample_rate, cutoff_hz);
}

} // namespace auralyze
