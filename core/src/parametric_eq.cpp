#include "auralyze/parametric_eq.hpp"
#include "auralyze/denormal_guard.hpp"

#include <algorithm>
#include <cmath>
#include <complex>

namespace auralyze
{

namespace
{

constexpr double kDefaultFreqHz = 1000.0;
constexpr double kDefaultQ = 0.7071067811865476;
constexpr double kBypassRampSec = 0.010;

[[nodiscard]] bool is_gain_ramped_type(FilterType type) noexcept
{
    return type == FilterType::Bell || type == FilterType::LowShelf || type == FilterType::HighShelf;
}

[[nodiscard]] FilterParams sanitize_params(double sample_rate, const FilterParams& params) noexcept
{
    FilterParams out = params;
    const double safe_freq = std::isfinite(params.freq_hz) ? params.freq_hz : kDefaultFreqHz;
    const double max_freq = (0.49 * sample_rate > 10.0) ? (0.49 * sample_rate) : 10.0;
    out.freq_hz = std::clamp(safe_freq, 10.0, max_freq);

    const double safe_q = std::isfinite(params.q) ? params.q : kDefaultQ;
    out.q = std::clamp(safe_q, 0.05, 50.0);

    out.gain_db = std::isfinite(params.gain_db) ? params.gain_db : 0.0;
    return out;
}

[[nodiscard]] double db_to_linear(double db) noexcept
{
    const double safe_db = std::isfinite(db) ? db : 0.0;
    return std::pow(10.0, safe_db / 20.0);
}

} // namespace

void ParametricEq::prepare(double sample_rate,
                           std::size_t num_channels,
                           double smoothing_tau_sec) noexcept
{
    AudioState& s = state_.value;
    s.sample_rate = (std::isfinite(sample_rate) && sample_rate > 0.0) ? sample_rate : 48000.0;
    s.num_channels = std::clamp<std::size_t>(num_channels, 1, kMaxEqChannels);
    s.smoothing_tau_sec = (std::isfinite(smoothing_tau_sec) && smoothing_tau_sec >= 0.0)
                              ? smoothing_tau_sec
                              : 0.010;

    for (BandState& band : s.bands)
    {
        band.freq_smoother.reset(s.sample_rate, s.smoothing_tau_sec, 1e-4);
        band.q_smoother.reset(s.sample_rate, s.smoothing_tau_sec, 1e-6);
        band.gain_smoother.reset(s.sample_rate, s.smoothing_tau_sec, 1e-6);

        const FilterParams sanitized = sanitize_params(s.sample_rate, band.config.params);
        band.config.params = sanitized;

        band.freq_smoother.set_current_and_target(sanitized.freq_hz);
        band.q_smoother.set_current_and_target(sanitized.q);
        const double active_gain =
            (!band.config.enabled && is_gain_ramped_type(sanitized.type)) ? 0.0 : sanitized.gain_db;
        band.gain_smoother.set_current_and_target(active_gain);

        sync_band_coefficients(band);
        reset_band_filters(band);
    }

    s.preamp_gain_smoother.reset(s.sample_rate, s.smoothing_tau_sec, 1e-7);
    s.preamp_gain_smoother.set_current_and_target(db_to_linear(s.preamp_db));

    s.wet_mix_smoother.reset(s.sample_rate, kBypassRampSec);
    s.wet_mix_smoother.set_current_and_target(s.bypassed ? 0.0 : 1.0);
}

void ParametricEq::reset() noexcept
{
    for (BandState& band : state_.value.bands)
    {
        reset_band_filters(band);
    }
}

bool ParametricEq::set_band(std::size_t band_index, const EqBandConfig& config) noexcept
{
    if (band_index >= kMaxEqBands)
    {
        return false;
    }

    EqCommand cmd{};
    cmd.kind = EqCommand::Kind::SetBand;
    cmd.band_index = static_cast<std::uint8_t>(band_index);
    cmd.band = config;
    return command_queue_.try_push(cmd);
}

bool ParametricEq::set_preamp_db(double preamp_db) noexcept
{
    EqCommand cmd{};
    cmd.kind = EqCommand::Kind::SetPreampDb;
    cmd.scalar_value = preamp_db;
    return command_queue_.try_push(cmd);
}

bool ParametricEq::set_bypass(bool bypassed) noexcept
{
    EqCommand cmd{};
    cmd.kind = EqCommand::Kind::SetBypass;
    cmd.flag = bypassed;
    return command_queue_.try_push(cmd);
}

bool ParametricEq::post_reset() noexcept
{
    EqCommand cmd{};
    cmd.kind = EqCommand::Kind::ResetState;
    return command_queue_.try_push(cmd);
}

void ParametricEq::apply_band_immediate(std::size_t band_index, const EqBandConfig& config) noexcept
{
    if (band_index >= kMaxEqBands)
    {
        return;
    }

    AudioState& s = state_.value;
    BandState& band = s.bands[band_index];
    const bool type_changed = (band.config.params.type != config.params.type);

    band.config.enabled = config.enabled;
    band.config.params = sanitize_params(s.sample_rate, config.params);

    if (type_changed)
    {
        reset_band_filters(band);
    }

    band.freq_smoother.set_current_and_target(band.config.params.freq_hz);
    band.q_smoother.set_current_and_target(band.config.params.q);
    const double target_gain = (!band.config.enabled && is_gain_ramped_type(band.config.params.type))
                                   ? 0.0
                                   : band.config.params.gain_db;
    band.gain_smoother.set_current_and_target(target_gain);

    sync_band_coefficients(band);
}

void ParametricEq::apply_preamp_db_immediate(double preamp_db) noexcept
{
    AudioState& s = state_.value;
    s.preamp_db = std::isfinite(preamp_db) ? preamp_db : 0.0;
    s.preamp_gain_smoother.set_current_and_target(db_to_linear(s.preamp_db));
}

void ParametricEq::apply_bypass_immediate(bool bypassed) noexcept
{
    AudioState& s = state_.value;
    s.bypassed = bypassed;
    s.wet_mix_smoother.set_current_and_target(s.bypassed ? 0.0 : 1.0);
}

void ParametricEq::process(AudioBufferView<float> buffer) noexcept
{
    process_impl(buffer);
}

void ParametricEq::process(AudioBufferView<double> buffer) noexcept
{
    process_impl(buffer);
}

double ParametricEq::evaluate_magnitude_db(double sample_rate,
                                           double preamp_db,
                                           std::span<const EqBandConfig> bands,
                                           double freq_hz) noexcept
{
    std::complex<double> total{1.0, 0.0};
    const std::size_t count = (bands.size() < kMaxEqBands) ? bands.size() : kMaxEqBands;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (bands[i].enabled && bands[i].params.type != FilterType::Bypass)
        {
            total *= evaluate_svf_response(sample_rate, bands[i].params, freq_hz);
        }
    }

    const double mag = std::abs(total);
    const double safe_mag = (mag > 1e-15) ? mag : 1e-15;
    const double safe_preamp = std::isfinite(preamp_db) ? preamp_db : 0.0;
    return 20.0 * std::log10(safe_mag) + safe_preamp;
}

template <typename SampleType>
void ParametricEq::process_impl(AudioBufferView<SampleType> buffer) noexcept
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

    if (!s.wet_mix_smoother.is_smoothing() && s.wet_mix_smoother.current() == 0.0)
    {
        return;
    }

    std::array<SampleType*, kMaxEqChannels> channel_ptrs{};
    for (std::size_t ch = 0; ch < channels; ++ch)
    {
        channel_ptrs[ch] = buffer.channel_span(ch).data();
    }

    bool any_band_smoothing = false;
    for (const BandState& band : s.bands)
    {
        if (band.freq_smoother.is_smoothing() ||
            band.q_smoother.is_smoothing() ||
            band.gain_smoother.is_smoothing())
        {
            any_band_smoothing = true;
            break;
        }
    }

    const bool steady_state = !any_band_smoothing &&
                              !s.preamp_gain_smoother.is_smoothing() &&
                              !s.wet_mix_smoother.is_smoothing();

    if (steady_state)
    {
        for (BandState& band : s.bands)
        {
            if (!band.config.enabled || band.config.params.type == FilterType::Bypass)
            {
                continue;
            }

            for (std::size_t ch = 0; ch < channels; ++ch)
            {
                SampleType* samples = channel_ptrs[ch];
                if (samples == nullptr)
                {
                    continue;
                }
                TptSvf& filter = band.filters[ch];
                for (std::size_t n = 0; n < frames; ++n)
                {
                    samples[n] = static_cast<SampleType>(
                        filter.process_sample(static_cast<double>(samples[n])));
                }
            }
        }

        const double preamp_gain = s.preamp_gain_smoother.current();
        if (preamp_gain != 1.0)
        {
            for (std::size_t ch = 0; ch < channels; ++ch)
            {
                SampleType* samples = channel_ptrs[ch];
                if (samples == nullptr)
                {
                    continue;
                }
                for (std::size_t n = 0; n < frames; ++n)
                {
                    samples[n] = static_cast<SampleType>(static_cast<double>(samples[n]) * preamp_gain);
                }
            }
        }
        return;
    }

    for (std::size_t n = 0; n < frames; ++n)
    {
        const double wet_mix = s.wet_mix_smoother.next();
        const double preamp_gain = s.preamp_gain_smoother.next();

        for (BandState& band : s.bands)
        {
            if (band.config.params.type == FilterType::Bypass)
            {
                continue;
            }

            const bool smoothing = band.freq_smoother.is_smoothing() ||
                                   band.q_smoother.is_smoothing() ||
                                   band.gain_smoother.is_smoothing();
            if (!band.config.enabled && !smoothing)
            {
                continue;
            }

            if (smoothing)
            {
                (void)band.freq_smoother.next();
                (void)band.q_smoother.next();
                (void)band.gain_smoother.next();
                sync_band_coefficients(band);
            }
        }

        for (std::size_t ch = 0; ch < channels; ++ch)
        {
            SampleType* samples = channel_ptrs[ch];
            if (samples == nullptr)
            {
                continue;
            }

            const double dry = static_cast<double>(samples[n]);
            double wet = dry;

            for (BandState& band : s.bands)
            {
                if (band.config.params.type == FilterType::Bypass)
                {
                    continue;
                }

                const bool band_active = band.config.enabled || band.gain_smoother.is_smoothing();
                if (!band_active)
                {
                    continue;
                }

                wet = band.filters[ch].process_sample(wet);
            }

            wet *= preamp_gain;
            const double out = (wet_mix >= 1.0) ? wet : (dry + wet_mix * (wet - dry));
            samples[n] = static_cast<SampleType>(out);
        }
    }
}

void ParametricEq::drain_commands() noexcept
{
    EqCommand cmd{};
    while (command_queue_.try_pop(cmd))
    {
        handle_command(cmd);
    }
}

void ParametricEq::handle_command(const EqCommand& cmd) noexcept
{
    AudioState& s = state_.value;

    switch (cmd.kind)
    {
    case EqCommand::Kind::SetBand:
    {
        if (cmd.band_index >= kMaxEqBands)
        {
            return;
        }

        BandState& band = s.bands[cmd.band_index];
        const bool was_enabled = band.config.enabled;
        const bool type_changed = (band.config.params.type != cmd.band.params.type);
        const FilterParams sanitized = sanitize_params(s.sample_rate, cmd.band.params);

        band.config.enabled = cmd.band.enabled;
        band.config.params = sanitized;

        if (type_changed)
        {
            reset_band_filters(band);
        }

        if (!cmd.band.enabled)
        {
            if (is_gain_ramped_type(sanitized.type))
            {
                if (was_enabled || band.gain_smoother.is_smoothing())
                {
                    band.freq_smoother.set_target(sanitized.freq_hz);
                    band.q_smoother.set_target(sanitized.q);
                    band.gain_smoother.set_target(0.0);
                }
                else
                {
                    band.freq_smoother.set_current_and_target(sanitized.freq_hz);
                    band.q_smoother.set_current_and_target(sanitized.q);
                    band.gain_smoother.set_current_and_target(0.0);
                    sync_band_coefficients(band);
                }
            }
            else
            {
                band.freq_smoother.set_current_and_target(sanitized.freq_hz);
                band.q_smoother.set_current_and_target(sanitized.q);
                band.gain_smoother.set_current_and_target(sanitized.gain_db);
                reset_band_filters(band);
                sync_band_coefficients(band);
            }
            return;
        }

        if (!was_enabled && !band.gain_smoother.is_smoothing())
        {
            // Newly enabled from an inactive state: snap freq/Q so the filter doesn't sweep
            // from stale idle parameters, and ramp gain in from 0 dB for shelf/bell types.
            band.freq_smoother.set_current_and_target(sanitized.freq_hz);
            band.q_smoother.set_current_and_target(sanitized.q);
            if (is_gain_ramped_type(sanitized.type))
            {
                band.gain_smoother.set_current_and_target(0.0);
                band.gain_smoother.set_target(sanitized.gain_db);
            }
            else
            {
                band.gain_smoother.set_current_and_target(sanitized.gain_db);
            }
            sync_band_coefficients(band);
        }
        else
        {
            band.freq_smoother.set_target(sanitized.freq_hz);
            band.q_smoother.set_target(sanitized.q);
            band.gain_smoother.set_target(sanitized.gain_db);
        }
        break;
    }

    case EqCommand::Kind::SetPreampDb:
        s.preamp_db = std::isfinite(cmd.scalar_value) ? cmd.scalar_value : 0.0;
        s.preamp_gain_smoother.set_target(db_to_linear(s.preamp_db));
        break;

    case EqCommand::Kind::SetBypass:
        s.bypassed = cmd.flag;
        s.wet_mix_smoother.set_target(s.bypassed ? 0.0 : 1.0);
        break;

    case EqCommand::Kind::ResetState:
        reset();
        break;
    }
}

void ParametricEq::sync_band_coefficients(BandState& band) noexcept
{
    FilterParams effective = band.config.params;
    effective.freq_hz = band.freq_smoother.current();
    effective.q = band.q_smoother.current();
    effective.gain_db = band.gain_smoother.current();

    band.coeffs = compute_svf_coefficients(state_.value.sample_rate, effective);
    for (std::size_t ch = 0; ch < state_.value.num_channels; ++ch)
    {
        band.filters[ch].set_coefficients(band.coeffs);
    }
}

void ParametricEq::reset_band_filters(BandState& band) noexcept
{
    for (TptSvf& filter : band.filters)
    {
        filter.reset();
    }
}

} // namespace auralyze
