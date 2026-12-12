#include "auralyze/crossfeed.hpp"
#include "auralyze/denormal_guard.hpp"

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

TEST(CrossfeedTest, MonoInputIsBitExactTransparentAcrossAllPresets)
{
    const auralyze::CrossfeedPreset presets[] = {
        auralyze::CrossfeedPreset::Subtle,
        auralyze::CrossfeedPreset::Medium,
        auralyze::CrossfeedPreset::Strong,
    };

    constexpr std::size_t kFrames = 4096;

    for (const auto preset : presets)
    {
        auralyze::Crossfeed cf;
        cf.prepare(kSampleRate);
        cf.apply_params_immediate(auralyze::CrossfeedParams::from_preset(preset));

        std::vector<double> mono_ref(kFrames);
        std::vector<double> left(kFrames);
        std::vector<double> right(kFrames);
        for (std::size_t n = 0; n < kFrames; ++n)
        {
            const double t = static_cast<double>(n) / kSampleRate;
            const double s = 0.4 * std::sin(2.0 * std::numbers::pi * 120.0 * t) +
                             0.3 * std::sin(2.0 * std::numbers::pi * 1000.0 * t) +
                             0.2 * std::sin(2.0 * std::numbers::pi * 7500.0 * t);
            mono_ref[n] = s;
            left[n] = s;
            right[n] = s;
        }

        double* ptrs[2]{left.data(), right.data()};
        cf.process(auralyze::AudioBufferView<double>(ptrs, 2, kFrames));

        double max_err = 0.0;
        for (std::size_t n = 0; n < kFrames; ++n)
        {
            max_err = std::max(max_err, std::abs(left[n] - mono_ref[n]));
            max_err = std::max(max_err, std::abs(right[n] - mono_ref[n]));
        }
        EXPECT_LT(max_err, 1e-12);
    }
}

TEST(CrossfeedTest, HardPannedTransferFunctionAndSeparationAccuracy)
{
    const auralyze::CrossfeedPreset presets[] = {
        auralyze::CrossfeedPreset::Strong, // 700 Hz, 4.5 dB
        auralyze::CrossfeedPreset::Subtle, // 650 Hz, 9.5 dB
    };

    constexpr std::size_t kIrLength = 16384;
    const auto freqs = make_log_frequencies(25.0, 18000.0, 20);

    for (const auto preset : presets)
    {
        const auto params = auralyze::CrossfeedParams::from_preset(preset);

        auralyze::Crossfeed cf;
        cf.prepare(kSampleRate);
        cf.apply_params_immediate(params);

        std::vector<double> left(kIrLength, 0.0);
        std::vector<double> right(kIrLength, 0.0);
        left[0] = 1.0; // Hard-panned impulse on L, silence on R
        double* ptrs[2]{left.data(), right.data()};

        cf.process(auralyze::AudioBufferView<double>(ptrs, 2, kIrLength));

        for (const double f : freqs)
        {
            std::complex<double> ref_ipsi{};
            std::complex<double> ref_contra{};
            auralyze::Crossfeed::evaluate_hard_panned_response(
                kSampleRate, params, f, ref_ipsi, ref_contra);

            const double dft_l_mag = std::abs(evaluate_dft(left, f, kSampleRate));
            const double dft_r_mag = std::abs(evaluate_dft(right, f, kSampleRate));
            const double dft_l_db = 20.0 * std::log10((dft_l_mag > 1e-15) ? dft_l_mag : 1e-15);
            const double dft_r_db = 20.0 * std::log10((dft_r_mag > 1e-15) ? dft_r_mag : 1e-15);
            const double ref_l_db = 20.0 * std::log10((std::abs(ref_ipsi) > 1e-15) ? std::abs(ref_ipsi) : 1e-15);
            const double ref_r_db = 20.0 * std::log10((std::abs(ref_contra) > 1e-15) ? std::abs(ref_contra) : 1e-15);

            EXPECT_NEAR(dft_l_db, ref_l_db, 0.01) << "Ipsi mismatch at f=" << f;
            EXPECT_NEAR(dft_r_db, ref_r_db, 0.01) << "Contra mismatch at f=" << f;
        }

        const double l_25 = std::abs(evaluate_dft(left, 25.0, kSampleRate));
        const double r_25 = std::abs(evaluate_dft(right, 25.0, kSampleRate));
        const double sep_25_db = 20.0 * std::log10(l_25 / r_25);
        EXPECT_NEAR(sep_25_db, params.feed_db, 0.05);

        const double l_18k = std::abs(evaluate_dft(left, 18000.0, kSampleRate));
        const double r_18k = std::abs(evaluate_dft(right, 18000.0, kSampleRate));
        const double leak_18k_db = 20.0 * std::log10(r_18k / l_18k);
        EXPECT_LT(leak_18k_db, -25.0);
    }
}

TEST(CrossfeedTest, MonoBufferIsSafelyNoOp)
{
    auralyze::Crossfeed cf;
    cf.prepare(kSampleRate);
    cf.apply_params_immediate(auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Strong));

    std::array<float, 64> ch0{};
    std::array<float, 64> expected{};
    for (std::size_t i = 0; i < ch0.size(); ++i)
    {
        ch0[i] = static_cast<float>(i) * 0.01f - 0.3f;
        expected[i] = ch0[i];
    }

    float* ptrs[1]{ch0.data()};
    cf.process(auralyze::AudioBufferView<float>(ptrs, 1, ch0.size()));

    for (std::size_t i = 0; i < ch0.size(); ++i)
    {
        EXPECT_FLOAT_EQ(ch0[i], expected[i]);
    }
}

TEST(CrossfeedTest, LockFreeBypassRapidModulationAndDenormalDecay)
{
    constexpr std::size_t kBlockSize = 128;
    constexpr std::size_t kNumBlocks = 100;

    auralyze::Crossfeed cf;
    cf.prepare(kSampleRate, 0.015);
    ASSERT_TRUE(cf.set_preset(auralyze::CrossfeedPreset::Strong));

    std::array<double, kBlockSize> buf_l{};
    std::array<double, kBlockSize> buf_r{};
    std::array<double, kBlockSize> dry_l{};
    std::array<double, kBlockSize> dry_r{};
    double* ptrs[2]{buf_l.data(), buf_r.data()};

    std::uint32_t rng = 0x13572468u;
    auto next_unit = [&rng]() -> double {
        rng = rng * 1664525u + 1013904223u;
        return static_cast<double>(rng) / static_cast<double>(0xFFFFFFFFu);
    };

    for (std::size_t blk = 0; blk < kNumBlocks; ++blk)
    {
        if (blk < 50)
        {
            const double fc = 300.0 + 1700.0 * next_unit();
            const double feed = 1.0 + 19.0 * next_unit();
            ASSERT_TRUE(cf.set_params({fc, feed}));
        }
        else if (blk == 50)
        {
            ASSERT_TRUE(cf.set_bypass(true));
        }

        for (std::size_t i = 0; i < kBlockSize; ++i)
        {
            const std::size_t n = blk * kBlockSize + i;
            const double t = static_cast<double>(n) / kSampleRate;
            const double l = 0.6 * std::sin(2.0 * std::numbers::pi * 220.0 * t);
            const double r = 0.5 * std::sin(2.0 * std::numbers::pi * 660.0 * t);
            buf_l[i] = l;
            buf_r[i] = r;
            dry_l[i] = l;
            dry_r[i] = r;
        }

        cf.process(auralyze::AudioBufferView<double>(ptrs, 2, kBlockSize));

        for (std::size_t i = 0; i < kBlockSize; ++i)
        {
            ASSERT_TRUE(std::isfinite(buf_l[i]));
            ASSERT_TRUE(std::isfinite(buf_r[i]));
            EXPECT_LT(std::abs(buf_l[i]), 10.0);
            EXPECT_LT(std::abs(buf_r[i]), 10.0);
        }

        if (blk >= 65)
        {
            for (std::size_t i = 0; i < kBlockSize; ++i)
            {
                EXPECT_NEAR(buf_l[i], dry_l[i], 1e-6);
                EXPECT_NEAR(buf_r[i], dry_r[i], 1e-6);
            }
        }
    }

    // Denormal & silence decay test
    auralyze::ScopedDenormalGuard guard;
    cf.apply_bypass_immediate(false);
    cf.apply_params_immediate(auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Strong));
    cf.reset();

    constexpr std::size_t kSilenceFrames = 48001;
    std::vector<double> imp_l(kSilenceFrames, 0.0);
    std::vector<double> imp_r(kSilenceFrames, 0.0);
    imp_l[0] = 1.0;
    double* imp_ptrs[2]{imp_l.data(), imp_r.data()};

    cf.process(auralyze::AudioBufferView<double>(imp_ptrs, 2, kSilenceFrames));

    for (std::size_t i = 0; i < kSilenceFrames; ++i)
    {
        ASSERT_TRUE(std::isfinite(imp_l[i]));
        ASSERT_TRUE(std::isfinite(imp_r[i]));
    }
    EXPECT_EQ(imp_l.back(), 0.0);
    EXPECT_EQ(imp_r.back(), 0.0);
}

} // namespace
