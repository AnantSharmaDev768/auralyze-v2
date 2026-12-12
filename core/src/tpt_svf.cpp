#include "auralyze/tpt_svf.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace auralyze
{

namespace
{

struct SvfDesign
{
    double g = 0.0;
    double k = 0.0;
    double m0 = 1.0;
    double m1 = 0.0;
    double m2 = 0.0;
    bool bypass = true;
};

SvfDesign build_svf_design(double sample_rate, const FilterParams& params) noexcept
{
    if (!std::isfinite(sample_rate) || sample_rate <= 0.0 || params.type == FilterType::Bypass)
    {
        return SvfDesign{};
    }

    const double safe_freq = std::isfinite(params.freq_hz) ? params.freq_hz : 1000.0;
    const double max_freq = (0.49 * sample_rate > 10.0) ? (0.49 * sample_rate) : 10.0;
    const double freq_hz = std::clamp(safe_freq, 10.0, max_freq);

    const double safe_q = std::isfinite(params.q) ? params.q : 0.7071067811865476;
    const double q = std::clamp(safe_q, 0.05, 50.0);

    const double gain_db = std::isfinite(params.gain_db) ? params.gain_db : 0.0;

    const double A = std::pow(10.0, gain_db / 40.0);
    const double g0 = std::tan(std::numbers::pi * freq_hz / sample_rate);

    SvfDesign d{};
    d.g = g0;
    d.k = 1.0 / q;
    d.bypass = false;

    switch (params.type)
    {
    case FilterType::Bypass:
        d.bypass = true;
        return d;

    case FilterType::LowPass:
        d.m0 = 0.0;
        d.m1 = 0.0;
        d.m2 = 1.0;
        break;

    case FilterType::HighPass:
        d.m0 = 1.0;
        d.m1 = -d.k;
        d.m2 = -1.0;
        break;

    case FilterType::BandPass:
        d.m0 = 0.0;
        d.m1 = d.k;
        d.m2 = 0.0;
        break;

    case FilterType::Notch:
        d.m0 = 1.0;
        d.m1 = -d.k;
        d.m2 = 0.0;
        break;

    case FilterType::AllPass:
        d.m0 = 1.0;
        d.m1 = -2.0 * d.k;
        d.m2 = 0.0;
        break;

    case FilterType::Bell:
        d.k = 1.0 / (q * A);
        d.m0 = 1.0;
        d.m1 = d.k * (A * A - 1.0);
        d.m2 = 0.0;
        break;

    case FilterType::LowShelf:
        d.g = g0 / std::sqrt(A);
        d.m0 = 1.0;
        d.m1 = d.k * (A - 1.0);
        d.m2 = A * A - 1.0;
        break;

    case FilterType::HighShelf:
        d.g = g0 * std::sqrt(A);
        d.m0 = A * A;
        d.m1 = d.k * (1.0 - A) * A;
        d.m2 = 1.0 - A * A;
        break;
    }

    return d;
}

} // namespace

SvfCoefficients compute_svf_coefficients(double sample_rate, const FilterParams& params) noexcept
{
    const SvfDesign d = build_svf_design(sample_rate, params);
    if (d.bypass)
    {
        return SvfCoefficients{0.0, 0.0, 0.0, 1.0, 0.0, 0.0};
    }

    SvfCoefficients c{};
    c.m0 = d.m0;
    c.m1 = d.m1;
    c.m2 = d.m2;
    c.a1 = 1.0 / (1.0 + d.g * (d.g + d.k));
    c.a2 = d.g * c.a1;
    c.a3 = d.g * c.a2;
    return c;
}

std::complex<double> evaluate_svf_response(double sample_rate,
                                           const FilterParams& params,
                                           double freq_hz) noexcept
{
    if (!std::isfinite(sample_rate) || sample_rate <= 0.0 || !std::isfinite(freq_hz))
    {
        return std::complex<double>{1.0, 0.0};
    }

    const SvfDesign d = build_svf_design(sample_rate, params);
    if (d.bypass || d.g <= 0.0)
    {
        return std::complex<double>{1.0, 0.0};
    }

    const double clamped_freq = std::clamp(freq_hz, 0.0, 0.4999 * sample_rate);
    const std::complex<double> u{0.0, std::tan(std::numbers::pi * clamped_freq / sample_rate) / d.g};
    return d.m0 + (d.m1 * u + d.m2) / (u * u + d.k * u + 1.0);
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
