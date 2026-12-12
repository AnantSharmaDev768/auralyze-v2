#include "auralyze/limiter.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace
{

constexpr double kSampleRate = 48000.0;

TEST(LookaheadLimiterTest, BelowCeilingIsBitCleanTransparentWithExactLatency)
{
    auralyze::LookaheadLimiter limiter;
    limiter.prepare(kSampleRate, 2, 1.5);
    limiter.apply_params_immediate({-0.3, 50.0});

    ASSERT_EQ(limiter.latency_samples(), 72u);

    constexpr std::size_t kFrames = 2048;
    const double amp = std::pow(10.0, -6.0 / 20.0); // -6 dBFS

    std::vector<double> in_l(kFrames);
    std::vector<double> in_r(kFrames);
    std::vector<double> out_l(kFrames);
    std::vector<double> out_r(kFrames);

    for (std::size_t n = 0; n < kFrames; ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        const double s = amp * std::sin(2.0 * std::numbers::pi * 1000.0 * t);
        in_l[n] = s;
        in_r[n] = -0.7 * s;
        out_l[n] = in_l[n];
        out_r[n] = in_r[n];
    }

    double* ptrs[2]{out_l.data(), out_r.data()};
    limiter.process(auralyze::AudioBufferView<double>(ptrs, 2, kFrames));

    const std::size_t latency = limiter.latency_samples();
    for (std::size_t n = 0; n < latency; ++n)
    {
        EXPECT_DOUBLE_EQ(out_l[n], 0.0);
        EXPECT_DOUBLE_EQ(out_r[n], 0.0);
    }

    for (std::size_t n = latency; n < kFrames; ++n)
    {
        EXPECT_NEAR(out_l[n], in_l[n - latency], 1e-12);
        EXPECT_NEAR(out_r[n], in_r[n - latency], 1e-12);
    }

    EXPECT_NEAR(limiter.current_gain_reduction_db(), 0.0, 1e-9);
}

TEST(LookaheadLimiterTest, ZeroOvershootHardCeilingAndStereoLinkPreservation)
{
    constexpr double kCeilingDb = -1.0;
    const double ceiling_lin = std::pow(10.0, kCeilingDb / 20.0);

    auralyze::LookaheadLimiter limiter;
    limiter.prepare(kSampleRate, 2, 1.5);
    limiter.apply_params_immediate({kCeilingDb, 50.0});

    constexpr std::size_t kFrames = 4096;
    std::vector<double> left(kFrames, 0.0);
    std::vector<double> right(kFrames, 0.0);

    // 1) Isolated impulse +12 dBFS (4.0) on L and 2.0 on R
    left[200] = 4.0;
    right[200] = 2.0;

    // 2) Step burst L = 4.0, R = 2.0 from frames 600..800
    for (std::size_t n = 600; n < 800; ++n)
    {
        left[n] = 4.0;
        right[n] = 2.0;
    }

    // 3) Hot multi-tone peaking up to +12 dBFS (4.0) from 1500..3000
    for (std::size_t n = 1500; n < 3000; ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        const double wave = 2.5 * std::sin(2.0 * std::numbers::pi * 330.0 * t) +
                            1.5 * std::sin(2.0 * std::numbers::pi * 4100.0 * t);
        left[n] = wave;
        right[n] = 0.5 * wave;
    }

    double* ptrs[2]{left.data(), right.data()};
    limiter.process(auralyze::AudioBufferView<double>(ptrs, 2, kFrames));

    for (std::size_t n = 0; n < kFrames; ++n)
    {
        ASSERT_TRUE(std::isfinite(left[n]));
        ASSERT_TRUE(std::isfinite(right[n]));
        EXPECT_LE(std::abs(left[n]), ceiling_lin + 1e-9) << "Left overshoot at n=" << n;
        EXPECT_LE(std::abs(right[n]), ceiling_lin + 1e-9) << "Right overshoot at n=" << n;
    }

    // Verify stereo-link L/R ratio == 2.0 on delayed impulse and step burst
    const std::size_t d = limiter.latency_samples();
    EXPECT_GT(left[200 + d], 0.1);
    EXPECT_NEAR(left[200 + d] / right[200 + d], 2.0, 1e-9);
    for (std::size_t n = 600 + d; n < 800 + d; ++n)
    {
        EXPECT_NEAR(left[n] / right[n], 2.0, 1e-9);
    }

    EXPECT_LT(limiter.current_gain_reduction_db(), -10.0);
}

TEST(LookaheadLimiterTest, SmoothLookaheadAttackAndExponentialRelease)
{
    constexpr double kCeilingDb = -0.3;
    const double ceiling_lin = std::pow(10.0, kCeilingDb / 20.0);
    const double quiet_amp = std::pow(10.0, -18.0 / 20.0);
    const double hot_amp = std::pow(10.0, 6.0 / 20.0);

    auralyze::LookaheadLimiter limiter;
    limiter.prepare(kSampleRate, 2, 1.5);
    limiter.apply_params_immediate({kCeilingDb, 50.0});

    constexpr std::size_t kTotalFrames = 19000;
    std::vector<double> left(kTotalFrames);
    std::vector<double> right(kTotalFrames);

    for (std::size_t n = 0; n < kTotalFrames; ++n)
    {
        const double amp = (n >= 1000 && n < 4000) ? hot_amp : quiet_amp;
        const double t = static_cast<double>(n) / kSampleRate;
        const double s = amp * std::sin(2.0 * std::numbers::pi * 1000.0 * t);
        left[n] = s;
        right[n] = s;
    }

    // Process hot section through frame 4224 in 128-sample blocks to confirm active reduction
    double* ptrs[2]{left.data(), right.data()};
    auralyze::AudioBufferView<double> full_view(ptrs, 2, kTotalFrames);
    constexpr std::size_t kBlockSize = 128;
    std::size_t offset = 0;
    while (offset < 4096)
    {
        limiter.process(full_view.slice(offset, kBlockSize));
        offset += kBlockSize;
    }
    EXPECT_LT(limiter.current_gain_reduction_db(), -4.0);

    // Process remaining quiet frames in 128-sample blocks through frame 19,000+
    while (offset < kTotalFrames)
    {
        const std::size_t chunk = std::min(kBlockSize, kTotalFrames - offset);
        limiter.process(full_view.slice(offset, chunk));
        offset += chunk;
    }

    for (std::size_t n = 0; n < kTotalFrames; ++n)
    {
        ASSERT_TRUE(std::isfinite(left[n]));
        ASSERT_TRUE(std::isfinite(right[n]));
        EXPECT_LE(std::abs(left[n]), ceiling_lin + 1e-9);
        EXPECT_LE(std::abs(right[n]), ceiling_lin + 1e-9);
    }

    EXPECT_GT(limiter.current_gain_reduction_db(), -0.05);
}

TEST(LookaheadLimiterTest, LatencyCompensatedBypassAndRapidParameterSweeps)
{
    constexpr std::size_t kBlockSize = 64;
    constexpr std::size_t kNumBlocks = 120;

    auralyze::LookaheadLimiter limiter;
    limiter.prepare(kSampleRate, 2, 1.5);
    const std::size_t latency = limiter.latency_samples();
    ASSERT_EQ(latency, 72u);

    std::vector<double> dry_l(kBlockSize * kNumBlocks);
    std::vector<double> dry_r(kBlockSize * kNumBlocks);
    std::vector<double> wet_l(kBlockSize * kNumBlocks);
    std::vector<double> wet_r(kBlockSize * kNumBlocks);

    for (std::size_t n = 0; n < dry_l.size(); ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        dry_l[n] = 2.0 * std::sin(2.0 * std::numbers::pi * 440.0 * t);
        dry_r[n] = 1.8 * std::sin(2.0 * std::numbers::pi * 880.0 * t);
        wet_l[n] = dry_l[n];
        wet_r[n] = dry_r[n];
    }

    double* ptrs[2]{wet_l.data(), wet_r.data()};
    auralyze::AudioBufferView<double> view(ptrs, 2, dry_l.size());

    std::uint32_t rng = 0xDEADBEEFu;
    auto next_unit = [&rng]() -> double {
        rng = rng * 1664525u + 1013904223u;
        return static_cast<double>(rng) / static_cast<double>(0xFFFFFFFFu);
    };

    for (std::size_t blk = 0; blk < kNumBlocks; ++blk)
    {
        if (blk < 60)
        {
            const double ceiling_db = -12.0 + 12.0 * next_unit();
            const double release_ms = 5.0 + 495.0 * next_unit();
            ASSERT_TRUE(limiter.set_params({ceiling_db, release_ms}));
            if (blk == 20)
            {
                ASSERT_TRUE(limiter.set_bypass(true));
            }
            else if (blk == 40)
            {
                ASSERT_TRUE(limiter.set_bypass(false));
            }
        }
        else if (blk == 60)
        {
            ASSERT_TRUE(limiter.set_bypass(true));
        }

        limiter.process(view.slice(blk * kBlockSize, kBlockSize));
    }

    for (std::size_t n = 0; n < wet_l.size(); ++n)
    {
        ASSERT_TRUE(std::isfinite(wet_l[n]));
        ASSERT_TRUE(std::isfinite(wet_r[n]));
    }

    // After blk 60 (sample 3840) + 10 ms crossfade (480 samples) + delay, settled by blk 85
    for (std::size_t n = 85 * kBlockSize; n < wet_l.size(); ++n)
    {
        EXPECT_NEAR(wet_l[n], dry_l[n - latency], 1e-12);
        EXPECT_NEAR(wet_r[n], dry_r[n - latency], 1e-12);
    }
    EXPECT_DOUBLE_EQ(limiter.current_gain_reduction_db(), 0.0);
}

TEST(LookaheadLimiterTest, ZeroLatencyModeEnforcesHardCeiling)
{
    constexpr double kCeilingDb = -1.0;
    const double ceiling_lin = std::pow(10.0, kCeilingDb / 20.0);

    auralyze::LookaheadLimiter limiter;
    limiter.prepare(kSampleRate, 2, 0.0);
    limiter.apply_params_immediate({kCeilingDb, 50.0});

    ASSERT_EQ(limiter.latency_samples(), 0u);

    constexpr std::size_t kFrames = 1024;
    std::vector<float> left(kFrames, 0.0f);
    std::vector<float> right(kFrames, 0.0f);
    for (std::size_t n = 0; n < kFrames; ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        left[n] = static_cast<float>(4.0 * std::sin(2.0 * std::numbers::pi * 1000.0 * t));
        right[n] = static_cast<float>(2.0 * std::cos(2.0 * std::numbers::pi * 500.0 * t));
    }
    left[50] = 4.0f;
    right[50] = -4.0f;

    float* ptrs[2]{left.data(), right.data()};
    limiter.process(auralyze::AudioBufferView<float>(ptrs, 2, kFrames));

    for (std::size_t n = 0; n < kFrames; ++n)
    {
        ASSERT_TRUE(std::isfinite(left[n]));
        ASSERT_TRUE(std::isfinite(right[n]));
        EXPECT_LE(std::abs(static_cast<double>(left[n])), ceiling_lin + 1e-6);
        EXPECT_LE(std::abs(static_cast<double>(right[n])), ceiling_lin + 1e-6);
    }
}

} // namespace
