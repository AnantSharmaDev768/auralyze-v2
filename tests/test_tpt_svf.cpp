#include "auralyze/tpt_svf.hpp"
#include "auralyze/denormal_guard.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <vector>

namespace
{

constexpr double kSampleRate = 48000.0;

struct BiquadCoeffs
{
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a0 = 1.0;
    double a1 = 0.0;
    double a2 = 0.0;
};

BiquadCoeffs compute_rbj_reference(const auralyze::FilterParams& params, double sample_rate)
{
    const double A = std::pow(10.0, params.gain_db / 40.0);
    const double w0 = 2.0 * std::numbers::pi * params.freq_hz / sample_rate;
    const double cos_w0 = std::cos(w0);
    const double sin_w0 = std::sin(w0);
    const double alpha = sin_w0 / (2.0 * params.q);

    BiquadCoeffs c{};
    switch (params.type)
    {
    case auralyze::FilterType::Bell:
        c.b0 = 1.0 + alpha * A;
        c.b1 = -2.0 * cos_w0;
        c.b2 = 1.0 - alpha * A;
        c.a0 = 1.0 + alpha / A;
        c.a1 = -2.0 * cos_w0;
        c.a2 = 1.0 - alpha / A;
        break;

    case auralyze::FilterType::LowShelf:
    {
        const double two_sqrt_a_alpha = 2.0 * std::sqrt(A) * alpha;
        c.b0 = A * ((A + 1.0) - (A - 1.0) * cos_w0 + two_sqrt_a_alpha);
        c.b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cos_w0);
        c.b2 = A * ((A + 1.0) - (A - 1.0) * cos_w0 - two_sqrt_a_alpha);
        c.a0 = (A + 1.0) + (A - 1.0) * cos_w0 + two_sqrt_a_alpha;
        c.a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cos_w0);
        c.a2 = (A + 1.0) + (A - 1.0) * cos_w0 - two_sqrt_a_alpha;
        break;
    }

    case auralyze::FilterType::HighShelf:
    {
        const double two_sqrt_a_alpha = 2.0 * std::sqrt(A) * alpha;
        c.b0 = A * ((A + 1.0) + (A - 1.0) * cos_w0 + two_sqrt_a_alpha);
        c.b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cos_w0);
        c.b2 = A * ((A + 1.0) + (A - 1.0) * cos_w0 - two_sqrt_a_alpha);
        c.a0 = (A + 1.0) - (A - 1.0) * cos_w0 + two_sqrt_a_alpha;
        c.a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cos_w0);
        c.a2 = (A + 1.0) - (A - 1.0) * cos_w0 - two_sqrt_a_alpha;
        break;
    }

    case auralyze::FilterType::LowPass:
        c.b0 = (1.0 - cos_w0) * 0.5;
        c.b1 = 1.0 - cos_w0;
        c.b2 = (1.0 - cos_w0) * 0.5;
        c.a0 = 1.0 + alpha;
        c.a1 = -2.0 * cos_w0;
        c.a2 = 1.0 - alpha;
        break;

    case auralyze::FilterType::HighPass:
        c.b0 = (1.0 + cos_w0) * 0.5;
        c.b1 = -(1.0 + cos_w0);
        c.b2 = (1.0 + cos_w0) * 0.5;
        c.a0 = 1.0 + alpha;
        c.a1 = -2.0 * cos_w0;
        c.a2 = 1.0 - alpha;
        break;

    case auralyze::FilterType::Notch:
        c.b0 = 1.0;
        c.b1 = -2.0 * cos_w0;
        c.b2 = 1.0;
        c.a0 = 1.0 + alpha;
        c.a1 = -2.0 * cos_w0;
        c.a2 = 1.0 - alpha;
        break;

    default:
        break;
    }

    return c;
}

double rbj_magnitude_db(const BiquadCoeffs& c, double freq_hz, double sample_rate)
{
    const double w = 2.0 * std::numbers::pi * freq_hz / sample_rate;
    const std::complex<double> z_inv1 = std::polar(1.0, -w);
    const std::complex<double> z_inv2 = std::polar(1.0, -2.0 * w);
    const std::complex<double> num = c.b0 + c.b1 * z_inv1 + c.b2 * z_inv2;
    const std::complex<double> den = c.a0 + c.a1 * z_inv1 + c.a2 * z_inv2;
    const double mag = std::abs(num / den);
    return 20.0 * std::log10((mag > 1e-15) ? mag : 1e-15);
}

std::complex<double> evaluate_impulse_dft(const std::vector<double>& ir,
                                          double freq_hz,
                                          double sample_rate)
{
    const double w = 2.0 * std::numbers::pi * freq_hz / sample_rate;
    std::complex<double> sum{0.0, 0.0};
    for (std::size_t n = 0; n < ir.size(); ++n)
    {
        const double angle = -w * static_cast<double>(n);
        sum += ir[n] * std::complex<double>(std::cos(angle), std::sin(angle));
    }
    return sum;
}

std::vector<double> make_log_frequencies(double min_hz, double max_hz, std::size_t count)
{
    std::vector<double> freqs;
    freqs.reserve(count);
    const double ratio = std::log(max_hz / min_hz);
    for (std::size_t i = 0; i < count; ++i)
    {
        const double t = static_cast<double>(i) / static_cast<double>(count - 1);
        freqs.push_back(min_hz * std::exp(t * ratio));
    }
    return freqs;
}

std::vector<double> capture_impulse_response(const auralyze::FilterParams& params,
                                             std::size_t num_samples)
{
    auralyze::TptSvf svf;
    svf.configure(kSampleRate, params);

    std::vector<double> ir(num_samples, 0.0);
    ir[0] = 1.0;
    svf.process_block(ir);
    return ir;
}

void verify_against_rbj(const auralyze::FilterParams& params)
{
    constexpr std::size_t kIrLength = 16384;
    const auto ir = capture_impulse_response(params, kIrLength);
    const auto rbj = compute_rbj_reference(params, kSampleRate);
    const auto freqs = make_log_frequencies(25.0, 18000.0, 25);

    for (const double f : freqs)
    {
        const double ref_db = rbj_magnitude_db(rbj, f, kSampleRate);
        const double mag = std::abs(evaluate_impulse_dft(ir, f, kSampleRate));
        const double dft_db = 20.0 * std::log10((mag > 1e-15) ? mag : 1e-15);

        if (ref_db > -60.0)
        {
            EXPECT_NEAR(dft_db, ref_db, 0.01) << "Mismatch at f=" << f << " Hz";
        }
        else
        {
            EXPECT_LT(dft_db, -60.0) << "Expected deep attenuation at f=" << f << " Hz";
        }
    }
}

TEST(TptSvfTest, MatchesRbjBellBoostAndCutWithin001Db)
{
    verify_against_rbj({auralyze::FilterType::Bell, 1000.0, 1.4, 6.0});
    verify_against_rbj({auralyze::FilterType::Bell, 3500.0, 3.0, -9.0});
}

TEST(TptSvfTest, MatchesRbjShelvesWithin001Db)
{
    verify_against_rbj({auralyze::FilterType::LowShelf, 120.0, 0.7071067811865476, 6.0});
    verify_against_rbj({auralyze::FilterType::HighShelf, 6000.0, 0.7071067811865476, -4.5});
}

TEST(TptSvfTest, MatchesRbjLowPassHighPassAndNotchWithin001Db)
{
    verify_against_rbj({auralyze::FilterType::LowPass, 2000.0, 0.7071067811865476, 0.0});
    verify_against_rbj({auralyze::FilterType::HighPass, 150.0, 0.7071067811865476, 0.0});
    verify_against_rbj({auralyze::FilterType::Notch, 1000.0, 4.0, 0.0});

    // Explicitly verify notch depth at fc = 1000 Hz
    const auto ir = capture_impulse_response({auralyze::FilterType::Notch, 1000.0, 4.0, 0.0}, 16384);
    const double mag_fc = std::abs(evaluate_impulse_dft(ir, 1000.0, kSampleRate));
    const double db_fc = 20.0 * std::log10((mag_fc > 1e-15) ? mag_fc : 1e-15);
    EXPECT_LT(db_fc, -60.0);
}

TEST(TptSvfTest, AllPassHasUnityMagnitudeAndShiftsPhase)
{
    const auralyze::FilterParams params{auralyze::FilterType::AllPass, 1000.0, 0.7071067811865476, 0.0};
    const auto ir = capture_impulse_response(params, 16384);
    const auto freqs = make_log_frequencies(25.0, 18000.0, 25);

    for (const double f : freqs)
    {
        const double mag = std::abs(evaluate_impulse_dft(ir, f, kSampleRate));
        const double db = 20.0 * std::log10((mag > 1e-15) ? mag : 1e-15);
        EXPECT_NEAR(db, 0.0, 0.01) << "AllPass magnitude error at f=" << f << " Hz";
    }

    // At fc, 2nd-order all-pass exhibits ~180 degree phase shift (H(j*wc) == -1).
    const std::complex<double> h_fc = evaluate_impulse_dft(ir, 1000.0, kSampleRate);
    EXPECT_NEAR(h_fc.real(), -1.0, 1e-3);
    EXPECT_NEAR(h_fc.imag(), 0.0, 1e-3);
}

TEST(TptSvfTest, ZeroDbShelvesBellAndBypassAreTransparentIdentity)
{
    const auralyze::FilterType types[] = {
        auralyze::FilterType::Bypass,
        auralyze::FilterType::Bell,
        auralyze::FilterType::LowShelf,
        auralyze::FilterType::HighShelf,
    };

    constexpr std::size_t kNumSamples = 4096;
    const double w = 2.0 * std::numbers::pi * 1000.0 / kSampleRate;

    for (const auto type : types)
    {
        auralyze::TptSvf svf;
        svf.configure(kSampleRate, {type, 1000.0, 1.4, 0.0});

        double max_err = 0.0;
        for (std::size_t n = 0; n < kNumSamples; ++n)
        {
            const double in = std::sin(w * static_cast<double>(n));
            const double out = svf.process_sample(in);
            const double err = std::abs(out - in);
            if (err > max_err)
            {
                max_err = err;
            }
        }
        EXPECT_LT(max_err, 1e-12);
    }
}

TEST(TptSvfTest, RapidRealTimeModulationSweepIsStableWithZeroNanInf)
{
    const auralyze::FilterType types[] = {
        auralyze::FilterType::Bell,
        auralyze::FilterType::LowShelf,
        auralyze::FilterType::HighShelf,
        auralyze::FilterType::LowPass,
        auralyze::FilterType::HighPass,
    };

    constexpr std::size_t kTotalSamples = 48000;

    for (const auto type : types)
    {
        auralyze::TptSvf svf;
        double max_abs = 0.0;

        for (std::size_t n = 0; n < kTotalSamples; ++n)
        {
            const double t = static_cast<double>(n) / static_cast<double>(kTotalSamples - 1);
            const double sweep = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * 7.0 * t);
            const double freq = 40.0 * std::pow(400.0, sweep); // 40 Hz .. 16 kHz
            const double q = 0.5 + 11.5 * (0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * 11.0 * t));
            const double gain = 12.0 * std::sin(2.0 * std::numbers::pi * 5.0 * t);

            svf.configure(kSampleRate, {type, freq, q, gain});

            const double dt = static_cast<double>(n) / kSampleRate;
            const double x = (std::sin(2.0 * std::numbers::pi * 110.0 * dt) +
                              std::sin(2.0 * std::numbers::pi * 997.0 * dt) +
                              std::sin(2.0 * std::numbers::pi * 6500.0 * dt)) /
                             3.0;

            const double y = svf.process_sample(x);
            ASSERT_TRUE(std::isfinite(y));
            const double ay = std::abs(y);
            if (ay > max_abs)
            {
                max_abs = ay;
            }
        }

        EXPECT_LT(max_abs, 100.0);
    }
}

TEST(TptSvfTest, ImpulseFollowedBySilenceDecaysToExactZeroUnderDenormalGuard)
{
    auralyze::ScopedDenormalGuard guard;

    auralyze::TptSvf svf;
    svf.configure(kSampleRate, {auralyze::FilterType::LowPass, 1000.0, 1.0, 0.0});

    double y = svf.process_sample(1.0);
    ASSERT_TRUE(std::isfinite(y));

    for (std::size_t n = 0; n < 48000; ++n)
    {
        y = svf.process_sample(0.0);
        ASSERT_TRUE(std::isfinite(y));
    }

    EXPECT_EQ(y, 0.0);

    // Also verify float block processing path
    svf.reset();
    std::vector<float> block(48000, 0.0f);
    block[0] = 1.0f;
    svf.process_block(block);
    for (const float s : block)
    {
        ASSERT_TRUE(std::isfinite(s));
    }
    EXPECT_EQ(block.back(), 0.0f);
}

} // namespace
