#include "auralyze/tpt_svf.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace auralyze
{

SvfCoefficients compute_svf_coefficients(double sample_rate, const FilterParams& params) noexcept
{
    if (!std::isfinite(sample_rate) || sample_rate <= 0.0 || params.type == FilterType::Bypass)
    {
        return SvfCoefficients{0.0, 0.0, 0.0, 1.0, 0.0, 0.0};
    }

    const double safe_freq = std::isfinite(params.freq_hz) ? params.freq_hz : 1000.0;
    const double max_freq = (0.49 * sample_rate > 10.0) ? (0.49 * sample_rate) : 10.0;
    const double freq_hz = std::clamp(safe_freq, 10.0, max_freq);

    const double safe_q = std::isfinite(params.q) ? params.q : 0.7071067811865476;
    const double q = std::clamp(safe_q, 0.05, 50.0);

    const double gain_db = std::isfinite(params.gain_db) ? params.gain_db : 0.0;

    const double A = std::pow(10.0, gain_db / 40.0);
    const double g0 = std::tan(std::numbers::pi * freq_hz / sample_rate);

    double g = g0;
    double k = 1.0 / q;
    SvfCoefficients c{};

    switch (params.type)
    {
    case FilterType::Bypass:
        return c;

    case FilterType::LowPass:
        c.m0 = 0.0;
        c.m1 = 0.0;
        c.m2 = 1.0;
        break;

    case FilterType::HighPass:
        c.m0 = 1.0;
        c.m1 = -k;
        c.m2 = -1.0;
        break;

    case FilterType::BandPass:
        c.m0 = 0.0;
        c.m1 = k;
        c.m2 = 0.0;
        break;

    case FilterType::Notch:
        c.m0 = 1.0;
        c.m1 = -k;
        c.m2 = 0.0;
        break;

    case FilterType::AllPass:
        c.m0 = 1.0;
        c.m1 = -2.0 * k;
        c.m2 = 0.0;
        break;

    case FilterType::Bell:
        k = 1.0 / (q * A);
        c.m0 = 1.0;
        c.m1 = k * (A * A - 1.0);
        c.m2 = 0.0;
        break;

    case FilterType::LowShelf:
        g = g0 / std::sqrt(A);
        c.m0 = 1.0;
        c.m1 = k * (A - 1.0);
        c.m2 = A * A - 1.0;
        break;

    case FilterType::HighShelf:
        g = g0 * std::sqrt(A);
        c.m0 = A * A;
        c.m1 = k * (1.0 - A) * A;
        c.m2 = 1.0 - A * A;
        break;
    }

    c.a1 = 1.0 / (1.0 + g * (g + k));
    c.a2 = g * c.a1;
    c.a3 = g * c.a2;
    return c;
}

void TptSvf::process_block(std::span<float> samples) noexcept
{
    for (float& sample : samples)
    {
        sample = static_cast<float>(process_sample(static_cast<double>(sample)));
    }
}

void TptSvf::process_block(std::span<double> samples) noexcept
{
    for (double& sample : samples)
    {
        sample = process_sample(sample);
    }
}

} // namespace auralyze
