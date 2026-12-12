#pragma once

#include <cmath>
#include <complex>
#include <cstdint>
#include <span>

namespace auralyze
{

enum class FilterType : std::uint8_t
{
    Bypass,
    Bell,
    LowShelf,
    HighShelf,
    LowPass,
    HighPass,
    Notch,
    BandPass,
    AllPass
};

struct FilterParams
{
    FilterType type = FilterType::Bell;
    double freq_hz = 1000.0;
    double q = 0.7071067811865476;
    double gain_db = 0.0;
};

struct SvfCoefficients
{
    double a1 = 0.0;
    double a2 = 0.0;
    double a3 = 0.0;
    double m0 = 1.0;
    double m1 = 0.0;
    double m2 = 0.0;
};

[[nodiscard]] SvfCoefficients compute_svf_coefficients(double sample_rate,
                                                       const FilterParams& params) noexcept;

[[nodiscard]] std::complex<double> evaluate_svf_response(double sample_rate,
                                                         const FilterParams& params,
                                                         double freq_hz) noexcept;

/**
 * @brief Single-channel 64-bit Cytomic Topology-Preserving Transform (TPT)
 * linear trapezoidal State-Variable Filter.
 */
class TptSvf
{
public:
    TptSvf() noexcept = default;

    void reset() noexcept
    {
        ic1eq_ = 0.0;
        ic2eq_ = 0.0;
    }

    void set_coefficients(const SvfCoefficients& coeffs) noexcept
    {
        coeffs_ = coeffs;
    }

    void configure(double sample_rate, const FilterParams& params) noexcept
    {
        coeffs_ = compute_svf_coefficients(sample_rate, params);
    }

    [[nodiscard]] double process_sample(double v0) noexcept
    {
        const double v3 = v0 - ic2eq_;
        const double v1 = coeffs_.a1 * ic1eq_ + coeffs_.a2 * v3;
        const double v2 = ic2eq_ + coeffs_.a2 * ic1eq_ + coeffs_.a3 * v3;
        ic1eq_ = 2.0 * v1 - ic1eq_;
        ic2eq_ = 2.0 * v2 - ic2eq_;
        // Snap well above DBL_MIN so MXCSR FTZ cannot flush g*state updates to zero
        // and freeze the integrator state just above 2.225e-308.
        if (std::abs(ic1eq_) < 1e-250)
        {
            ic1eq_ = 0.0;
        }
        if (std::abs(ic2eq_) < 1e-250)
        {
            ic2eq_ = 0.0;
        }
        return coeffs_.m0 * v0 + coeffs_.m1 * v1 + coeffs_.m2 * v2;
    }

    void process_block(std::span<float> samples) noexcept;
    void process_block(std::span<double> samples) noexcept;

private:
    SvfCoefficients coeffs_{};
    double ic1eq_{0.0};
    double ic2eq_{0.0};
};

} // namespace auralyze
