#include "auralyze/personal_calibrator.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <span>

namespace auralyze
{

namespace
{

constexpr std::size_t kLoudnessEvalPoints = 16;
constexpr double kLoudnessMinHz = 40.0;
constexpr double kLoudnessMaxHz = 12000.0;

constexpr std::array<double, 4> kAxisHalfRanges{6.0, 4.0, 4.0, 5.0};

[[nodiscard]] std::uint64_t splitmix64(std::uint64_t& state) noexcept
{
    state += 0x9E3779B97F4A7C15ULL;
    std::uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

[[nodiscard]] double binomial_coeff(std::size_t n, std::size_t k) noexcept
{
    if (k > n)
    {
        return 0.0;
    }
    const std::size_t m = std::min(k, n - k);
    double c = 1.0;
    for (std::size_t i = 1; i <= m; ++i)
    {
        c = (c * static_cast<double>(n - m + i)) / static_cast<double>(i);
    }
    return c;
}

} // namespace

std::array<EqBandConfig, 4> PersonalProfile::to_eq_bands() const noexcept
{
    const double sub = std::clamp(sub_bass_db, -6.0, 6.0);
    const double warm = std::clamp(warmth_db, -4.0, 4.0);
    const double pres = std::clamp(presence_db, -4.0, 4.0);
    const double air = std::clamp(air_db, -5.0, 5.0);

    return {{
        {std::abs(sub) > 1e-6, {FilterType::LowShelf, 65.0, 0.71, sub}},
        {std::abs(warm) > 1e-6, {FilterType::Bell, 160.0, 0.80, warm}},
        {std::abs(pres) > 1e-6, {FilterType::Bell, 2500.0, 1.00, pres}},
        {std::abs(air) > 1e-6, {FilterType::HighShelf, 8500.0, 0.71, air}},
    }};
}

void PersonalProfile::recompute_loudness_compensation(double sample_rate) noexcept
{
    const double sr = (std::isfinite(sample_rate) && sample_rate > 0.0) ? sample_rate : 48000.0;
    const auto bands = to_eq_bands();

    double power_sum = 0.0;
    const double log_span = std::log(kLoudnessMaxHz / kLoudnessMinHz);
    for (std::size_t i = 0; i < kLoudnessEvalPoints; ++i)
    {
        const double t = static_cast<double>(i) / static_cast<double>(kLoudnessEvalPoints - 1);
        const double f = kLoudnessMinHz * std::exp(t * log_span);

        std::complex<double> total{1.0, 0.0};
        for (const auto& band : bands)
        {
            if (band.enabled)
            {
                total *= evaluate_svf_response(sr, band.params, f);
            }
        }
        power_sum += std::norm(total);
    }

    const double avg_power = std::max(power_sum / static_cast<double>(kLoudnessEvalPoints), 1e-12);
    loudness_comp_preamp_db = -10.0 * std::log10(avg_power);
}

void PersonalProfile::apply_to_engine(AuralyzeEngine& engine, bool immediate) const noexcept
{
    const auto bands = to_eq_bands();
    ParametricEq& peq = engine.personal_eq();

    if (immediate)
    {
        peq.apply_preamp_db_immediate(loudness_comp_preamp_db);
        for (std::size_t i = 0; i < bands.size(); ++i)
        {
            peq.apply_band_immediate(i, bands[i]);
        }
        for (std::size_t i = bands.size(); i < kMaxEqBands; ++i)
        {
            peq.apply_band_immediate(i, EqBandConfig{false, {}});
        }

        const int cf = std::clamp(crossfeed_mode, 0, 2);
        if (cf == 0)
        {
            engine.crossfeed().apply_bypass_immediate(true);
        }
        else if (cf == 1)
        {
            engine.crossfeed().apply_bypass_immediate(false);
            engine.crossfeed().apply_params_immediate(
                CrossfeedParams::from_preset(CrossfeedPreset::Subtle));
        }
        else
        {
            engine.crossfeed().apply_bypass_immediate(false);
            engine.crossfeed().apply_params_immediate(
                CrossfeedParams::from_preset(CrossfeedPreset::Medium));
        }
        return;
    }

    (void)peq.set_preamp_db(loudness_comp_preamp_db);
    for (std::size_t i = 0; i < bands.size(); ++i)
    {
        (void)peq.set_band(i, bands[i]);
    }
    for (std::size_t i = bands.size(); i < kMaxEqBands; ++i)
    {
        (void)peq.set_band(i, EqBandConfig{false, {}});
    }

    const int cf = std::clamp(crossfeed_mode, 0, 2);
    if (cf == 0)
    {
        (void)engine.crossfeed().set_bypass(true);
    }
    else if (cf == 1)
    {
        (void)engine.crossfeed().set_bypass(false);
        (void)engine.crossfeed().set_preset(CrossfeedPreset::Subtle);
    }
    else
    {
        (void)engine.crossfeed().set_bypass(false);
        (void)engine.crossfeed().set_preset(CrossfeedPreset::Medium);
    }
}

PreferenceCalibrator::PreferenceCalibrator() noexcept
{
    reset();
}

void PreferenceCalibrator::reset() noexcept
{
    step_index_ = 0;
    for (std::size_t i = 0; i < axes_.size(); ++i)
    {
        axes_[i].midpoint = 0.0;
        axes_[i].half_range = kAxisHalfRanges[i];
    }
    crossfeed_winner_ = 0;
}

std::string_view PreferenceCalibrator::step_title() const noexcept
{
    switch (step_index_)
    {
    case 0:
        return "Sub-Bass (65 Hz) - Coarse";
    case 1:
        return "Sub-Bass (65 Hz) - Fine";
    case 2:
        return "Warmth (160 Hz) - Coarse";
    case 3:
        return "Warmth (160 Hz) - Fine";
    case 4:
        return "Presence (2.5 kHz) - Coarse";
    case 5:
        return "Presence (2.5 kHz) - Fine";
    case 6:
        return "Air (8.5 kHz) - Coarse";
    case 7:
        return "Air (8.5 kHz) - Fine";
    case 8:
        return "Crossfeed - Off vs Subtle";
    case 9:
        return "Crossfeed - Winner vs Medium";
    default:
        return "Calibration Complete";
    }
}

PersonalProfile PreferenceCalibrator::candidate_a() const noexcept
{
    PersonalProfile p{};
    p.sub_bass_db = axes_[0].midpoint;
    p.warmth_db = axes_[1].midpoint;
    p.presence_db = axes_[2].midpoint;
    p.air_db = axes_[3].midpoint;
    p.crossfeed_mode = crossfeed_winner_;

    if (step_index_ < 8)
    {
        const std::size_t axis = step_index_ / 2;
        const bool is_fine = ((step_index_ % 2) == 1);
        const double half_span = axes_[axis].half_range * (is_fine ? 0.25 : 0.5);
        const double val =
            std::clamp(axes_[axis].midpoint - half_span, -axes_[axis].half_range, axes_[axis].half_range);

        if (axis == 0)
        {
            p.sub_bass_db = val;
        }
        else if (axis == 1)
        {
            p.warmth_db = val;
        }
        else if (axis == 2)
        {
            p.presence_db = val;
        }
        else
        {
            p.air_db = val;
        }
    }
    else if (step_index_ == 8)
    {
        p.crossfeed_mode = 0;
    }
    else if (step_index_ == 9)
    {
        p.crossfeed_mode = crossfeed_winner_;
    }

    p.recompute_loudness_compensation();
    return p;
}

PersonalProfile PreferenceCalibrator::candidate_b() const noexcept
{
    PersonalProfile p{};
    p.sub_bass_db = axes_[0].midpoint;
    p.warmth_db = axes_[1].midpoint;
    p.presence_db = axes_[2].midpoint;
    p.air_db = axes_[3].midpoint;
    p.crossfeed_mode = crossfeed_winner_;

    if (step_index_ < 8)
    {
        const std::size_t axis = step_index_ / 2;
        const bool is_fine = ((step_index_ % 2) == 1);
        const double half_span = axes_[axis].half_range * (is_fine ? 0.25 : 0.5);
        const double val =
            std::clamp(axes_[axis].midpoint + half_span, -axes_[axis].half_range, axes_[axis].half_range);

        if (axis == 0)
        {
            p.sub_bass_db = val;
        }
        else if (axis == 1)
        {
            p.warmth_db = val;
        }
        else if (axis == 2)
        {
            p.presence_db = val;
        }
        else
        {
            p.air_db = val;
        }
    }
    else if (step_index_ == 8)
    {
        p.crossfeed_mode = 1;
    }
    else if (step_index_ == 9)
    {
        p.crossfeed_mode = 2;
    }

    p.recompute_loudness_compensation();
    return p;
}

void PreferenceCalibrator::submit_choice(AbChoice choice) noexcept
{
    if (is_complete())
    {
        return;
    }

    if (step_index_ < 8)
    {
        const std::size_t axis = step_index_ / 2;
        const bool is_fine = ((step_index_ % 2) == 1);
        const double half_span = axes_[axis].half_range * (is_fine ? 0.25 : 0.5);
        const double shift = is_fine ? (half_span * 0.5) : half_span;

        if (choice == AbChoice::PreferA)
        {
            axes_[axis].midpoint =
                std::clamp(axes_[axis].midpoint - shift, -axes_[axis].half_range, axes_[axis].half_range);
        }
        else if (choice == AbChoice::PreferB)
        {
            axes_[axis].midpoint =
                std::clamp(axes_[axis].midpoint + shift, -axes_[axis].half_range, axes_[axis].half_range);
        }
    }
    else if (step_index_ == 8)
    {
        crossfeed_winner_ = (choice == AbChoice::PreferB) ? 1 : 0;
    }
    else if (step_index_ == 9)
    {
        if (choice == AbChoice::PreferB)
        {
            crossfeed_winner_ = 2;
        }
    }

    ++step_index_;
}

PersonalProfile PreferenceCalibrator::final_profile() const noexcept
{
    PersonalProfile p{};
    p.sub_bass_db = axes_[0].midpoint;
    p.warmth_db = axes_[1].midpoint;
    p.presence_db = axes_[2].midpoint;
    p.air_db = axes_[3].midpoint;
    p.crossfeed_mode = crossfeed_winner_;
    p.recompute_loudness_compensation();
    return p;
}

void BlindAbSession::start(std::uint64_t seed, std::size_t num_trials) noexcept
{
    total_trials_ = std::clamp<std::size_t>(num_trials, 1, kMaxTrials);
    current_trial_ = 0;
    processed_wins_ = 0;
    active_ = true;
    complete_ = false;

    std::uint64_t state = seed;
    for (std::size_t i = 0; i < total_trials_; ++i)
    {
        slot_x_is_processed_[i] = ((splitmix64(state) >> 63) != 0);
    }
}

bool BlindAbSession::current_trial_x_is_processed() const noexcept
{
    if (total_trials_ == 0)
    {
        return false;
    }
    const std::size_t idx = (current_trial_ < total_trials_) ? current_trial_ : (total_trials_ - 1);
    return slot_x_is_processed_[idx];
}

void BlindAbSession::submit_vote(bool chose_x) noexcept
{
    if (!active_ || complete_)
    {
        return;
    }

    if (chose_x == slot_x_is_processed_[current_trial_])
    {
        ++processed_wins_;
    }

    ++current_trial_;
    if (current_trial_ >= total_trials_)
    {
        active_ = false;
        complete_ = true;
    }
}

double BlindAbSession::one_sided_p_value() const noexcept
{
    if (processed_wins_ == 0)
    {
        return 1.0;
    }
    if (processed_wins_ > total_trials_)
    {
        return 0.0;
    }

    double sum_comb = 0.0;
    for (std::size_t k = processed_wins_; k <= total_trials_; ++k)
    {
        sum_comb += binomial_coeff(total_trials_, k);
    }
    return std::ldexp(sum_comb, -static_cast<int>(total_trials_));
}

} // namespace auralyze
