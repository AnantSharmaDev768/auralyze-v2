#include "auralyze/parametric_eq.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace
{

constexpr double kSampleRate = 48000.0;

std::complex<double> evaluate_dft(const std::vector<double>& ir,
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

std::array<auralyze::EqBandConfig, 5> make_autoeq_bands()
{
    return {{
        {true, {auralyze::FilterType::LowShelf, 105.0, 0.71, 4.5}},
        {true, {auralyze::FilterType::Bell, 280.0, 1.1, -3.2}},
        {true, {auralyze::FilterType::Bell, 1800.0, 2.2, 2.8}},
        {true, {auralyze::FilterType::Bell, 5800.0, 3.5, -4.0}},
        {true, {auralyze::FilterType::HighShelf, 10000.0, 0.71, 1.5}},
    }};
}

TEST(ParametricEqTest, FiveBandHeadphoneCascadeMatchesAnalyticalCurveWithin002Db)
{
    constexpr double kPreampDb = -5.2;
    constexpr std::size_t kIrLength = 16384;

    const auto bands = make_autoeq_bands();

    auralyze::ParametricEq eq;
    eq.prepare(kSampleRate, 2);
    eq.apply_preamp_db_immediate(kPreampDb);
    for (std::size_t i = 0; i < bands.size(); ++i)
    {
        eq.apply_band_immediate(i, bands[i]);
    }

    std::vector<double> left(kIrLength, 0.0);
    std::vector<double> right(kIrLength, 0.0);
    left[0] = 1.0;
    right[0] = 1.0;
    double* channels[2]{left.data(), right.data()};

    eq.process(auralyze::AudioBufferView<double>(channels, 2, kIrLength));

    const auto freqs = make_log_frequencies(25.0, 18000.0, 25);
    for (const double f : freqs)
    {
        const double expected_db = auralyze::ParametricEq::evaluate_magnitude_db(
            kSampleRate, kPreampDb, bands, f);

        const double mag_l = std::abs(evaluate_dft(left, f, kSampleRate));
        const double mag_r = std::abs(evaluate_dft(right, f, kSampleRate));
        const double db_l = 20.0 * std::log10((mag_l > 1e-15) ? mag_l : 1e-15);
        const double db_r = 20.0 * std::log10((mag_r > 1e-15) ? mag_r : 1e-15);

        EXPECT_NEAR(db_l, expected_db, 0.02) << "Left mismatch at f=" << f << " Hz";
        EXPECT_NEAR(db_r, expected_db, 0.02) << "Right mismatch at f=" << f << " Hz";
    }
}

TEST(ParametricEqTest, StereoChannelsAreStrictlyIndependent)
{
    constexpr double kPreampDb = -5.2;
    constexpr std::size_t kFrames = 4096;
    const auto bands = make_autoeq_bands();

    auto configure_eq = [&](auralyze::ParametricEq& eq, std::size_t ch_count) {
        eq.prepare(kSampleRate, ch_count);
        eq.apply_preamp_db_immediate(kPreampDb);
        for (std::size_t i = 0; i < bands.size(); ++i)
        {
            eq.apply_band_immediate(i, bands[i]);
        }
    };

    auralyze::ParametricEq stereo_eq;
    auralyze::ParametricEq mono_left_eq;
    auralyze::ParametricEq mono_right_eq;
    configure_eq(stereo_eq, 2);
    configure_eq(mono_left_eq, 1);
    configure_eq(mono_right_eq, 1);

    std::vector<double> stereo_l(kFrames);
    std::vector<double> stereo_r(kFrames);
    std::vector<double> ref_l(kFrames);
    std::vector<double> ref_r(kFrames);

    for (std::size_t n = 0; n < kFrames; ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        const double s_l = std::sin(2.0 * std::numbers::pi * 440.0 * t);
        const double s_r = std::sin(2.0 * std::numbers::pi * 1200.0 * t);
        stereo_l[n] = s_l;
        ref_l[n] = s_l;
        stereo_r[n] = s_r;
        ref_r[n] = s_r;
    }

    double* stereo_ptrs[2]{stereo_l.data(), stereo_r.data()};
    double* ref_l_ptr[1]{ref_l.data()};
    double* ref_r_ptr[1]{ref_r.data()};

    stereo_eq.process(auralyze::AudioBufferView<double>(stereo_ptrs, 2, kFrames));
    mono_left_eq.process(auralyze::AudioBufferView<double>(ref_l_ptr, 1, kFrames));
    mono_right_eq.process(auralyze::AudioBufferView<double>(ref_r_ptr, 1, kFrames));

    for (std::size_t n = 0; n < kFrames; ++n)
    {
        EXPECT_NEAR(stereo_l[n], ref_l[n], 1e-12);
        EXPECT_NEAR(stereo_r[n], ref_r[n], 1e-12);
    }
}

TEST(ParametricEqTest, LockFreeQueueAndBypassTransitionAreClickFree)
{
    constexpr std::size_t kBlockSize = 128;
    constexpr std::size_t kTotalBlocks = 40; // 5120 samples (~106.7 ms)

    auralyze::ParametricEq eq;
    eq.prepare(kSampleRate, 2, 0.010);

    std::vector<double> out_l;
    std::vector<double> dry_l;
    out_l.reserve(kBlockSize * kTotalBlocks);
    dry_l.reserve(kBlockSize * kTotalBlocks);

    std::array<double, kBlockSize> buf_l{};
    std::array<double, kBlockSize> buf_r{};
    double* ptrs[2]{buf_l.data(), buf_r.data()};

    for (std::size_t blk = 0; blk < kTotalBlocks; ++blk)
    {
        if (blk == 2)
        {
            ASSERT_TRUE(eq.set_band(0, {true, {auralyze::FilterType::Bell, 1000.0, 1.5, 6.0}}));
            ASSERT_TRUE(eq.set_preamp_db(-2.0));
        }
        else if (blk == 18)
        {
            ASSERT_TRUE(eq.set_bypass(true));
        }

        for (std::size_t i = 0; i < kBlockSize; ++i)
        {
            const std::size_t sample_idx = blk * kBlockSize + i;
            const double t = static_cast<double>(sample_idx) / kSampleRate;
            const double s = 0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * t);
            buf_l[i] = s;
            buf_r[i] = s;
            dry_l.push_back(s);
        }

        eq.process(auralyze::AudioBufferView<double>(ptrs, 2, kBlockSize));

        for (std::size_t i = 0; i < kBlockSize; ++i)
        {
            out_l.push_back(buf_l[i]);
        }
    }

    // Check max sample-to-sample delta stays smooth across parameter changes and bypass crossfade.
    double max_delta = 0.0;
    for (std::size_t i = 1; i < out_l.size(); ++i)
    {
        const double delta = std::abs(out_l[i] - out_l[i - 1]);
        if (delta > max_delta)
        {
            max_delta = delta;
        }
    }
    EXPECT_LT(max_delta, 0.25);

    // Bypass queued at blk 18 (sample 2304); after 10 ms (480 samples), settled completely by blk 30.
    for (std::size_t i = 30 * kBlockSize; i < out_l.size(); ++i)
    {
        EXPECT_NEAR(out_l[i], dry_l[i], 1e-6);
    }
}

TEST(ParametricEqTest, SixteenBandRapidAutomationRemainsFiniteAndBounded)
{
    constexpr std::size_t kBlockSize = 64;
    constexpr std::size_t kNumBlocks = 750; // 48,000 stereo frames

    auralyze::ParametricEq eq;
    eq.prepare(kSampleRate, 2, 0.005);

    for (std::size_t b = 0; b < 16; ++b)
    {
        const auralyze::FilterType type =
            (b == 0) ? auralyze::FilterType::LowShelf
                     : ((b == 15) ? auralyze::FilterType::HighShelf : auralyze::FilterType::Bell);
        ASSERT_TRUE(eq.set_band(b, {true, {type, 100.0 + static_cast<double>(b) * 500.0, 1.2, 0.0}}));
    }

    std::array<float, kBlockSize> buf_l{};
    std::array<float, kBlockSize> buf_r{};
    float* ptrs[2]{buf_l.data(), buf_r.data()};

    std::uint32_t rng = 0xCAFEBABEu;
    auto next_unit = [&rng]() -> double {
        rng = rng * 1664525u + 1013904223u;
        return static_cast<double>(rng) / static_cast<double>(0xFFFFFFFFu);
    };

    for (std::size_t blk = 0; blk < kNumBlocks; ++blk)
    {
        for (std::size_t b = 0; b < 16; ++b)
        {
            const double freq = 40.0 * std::pow(400.0, next_unit()); // 40 Hz .. 16 kHz
            const double q = 0.5 + 9.5 * next_unit();
            const double gain = -12.0 + 24.0 * next_unit();
            const auralyze::FilterType type =
                (b == 0) ? auralyze::FilterType::LowShelf
                         : ((b == 15) ? auralyze::FilterType::HighShelf : auralyze::FilterType::Bell);
            ASSERT_TRUE(eq.set_band(b, {true, {type, freq, q, gain}}));
        }

        for (std::size_t i = 0; i < kBlockSize; ++i)
        {
            const std::size_t n = blk * kBlockSize + i;
            const double t = static_cast<double>(n) / kSampleRate;
            const float x = static_cast<float>(
                0.5 * std::sin(2.0 * std::numbers::pi * 110.0 * t) +
                0.3 * std::sin(2.0 * std::numbers::pi * 997.0 * t) +
                0.2 * std::sin(2.0 * std::numbers::pi * 6200.0 * t));
            buf_l[i] = x;
            buf_r[i] = -x;
        }

        eq.process(auralyze::AudioBufferView<float>(ptrs, 2, kBlockSize));

        for (std::size_t i = 0; i < kBlockSize; ++i)
        {
            ASSERT_TRUE(std::isfinite(buf_l[i]));
            ASSERT_TRUE(std::isfinite(buf_r[i]));
            EXPECT_LT(std::abs(buf_l[i]), 1000.0f);
            EXPECT_LT(std::abs(buf_r[i]), 1000.0f);
        }
    }
}

} // namespace
