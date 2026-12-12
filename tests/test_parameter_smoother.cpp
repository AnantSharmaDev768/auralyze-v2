#include "auralyze/parameter_smoother.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace
{

TEST(LinearSmootherTest, ReachesExactTargetMonotonicallyInExactRampSteps)
{
    constexpr double kSampleRate = 48000.0;
    constexpr double kRampTimeSec = 0.01; // 480 samples
    constexpr std::size_t kExpectedSteps = 480;

    auralyze::LinearSmoother<double> smoother;
    smoother.reset(kSampleRate, kRampTimeSec);
    smoother.set_current_and_target(0.0);

    EXPECT_FALSE(smoother.is_smoothing());
    EXPECT_DOUBLE_EQ(smoother.current(), 0.0);
    EXPECT_DOUBLE_EQ(smoother.target(), 0.0);

    smoother.set_target(1.0);
    EXPECT_TRUE(smoother.is_smoothing());
    EXPECT_DOUBLE_EQ(smoother.target(), 1.0);

    double prev = smoother.current();
    for (std::size_t i = 0; i < kExpectedSteps; ++i)
    {
        const double val = smoother.next();
        EXPECT_GE(val, prev);
        EXPECT_LE(val, 1.0);
        prev = val;

        if (i + 1 < kExpectedSteps)
        {
            EXPECT_TRUE(smoother.is_smoothing());
        }
    }

    EXPECT_FALSE(smoother.is_smoothing());
    EXPECT_DOUBLE_EQ(smoother.current(), 1.0);
    EXPECT_DOUBLE_EQ(smoother.next(), 1.0);
}

TEST(LinearSmootherTest, RetargetMidRampIsContinuousWithoutJump)
{
    auralyze::LinearSmoother<double> smoother;
    smoother.reset(1000.0, 0.01); // 10 samples
    smoother.set_current_and_target(0.0);
    smoother.set_target(10.0);

    for (int i = 0; i < 4; ++i)
    {
        (void)smoother.next();
    }
    const double mid_value = smoother.current();
    EXPECT_NEAR(mid_value, 4.0, 1e-12);

    smoother.set_target(-6.0);
    EXPECT_TRUE(smoother.is_smoothing());
    EXPECT_DOUBLE_EQ(smoother.current(), mid_value);

    const double first_after_retarget = smoother.next();
    // Expected step = (-6.0 - 4.0) / 10 = -1.0 -> 3.0
    EXPECT_NEAR(first_after_retarget, 3.0, 1e-12);

    for (int i = 1; i < 10; ++i)
    {
        const double prev = smoother.current();
        const double next = smoother.next();
        EXPECT_LE(next, prev);
        EXPECT_GE(next, -6.0);
    }

    EXPECT_FALSE(smoother.is_smoothing());
    EXPECT_DOUBLE_EQ(smoother.current(), -6.0);
}

TEST(LinearSmootherTest, SkipMatchesSteppingSampleBySample)
{
    auralyze::LinearSmoother<double> stepped;
    auralyze::LinearSmoother<double> skipped;

    stepped.reset(48000.0, 0.02); // 960 samples
    skipped.reset(48000.0, 0.02);

    stepped.set_current_and_target(-0.5);
    skipped.set_current_and_target(-0.5);

    stepped.set_target(2.25);
    skipped.set_target(2.25);

    constexpr std::size_t kSkipSamples = 333;
    for (std::size_t i = 0; i < kSkipSamples; ++i)
    {
        (void)stepped.next();
    }
    skipped.skip(kSkipSamples);

    EXPECT_NEAR(skipped.current(), stepped.current(), 1e-12);
    EXPECT_EQ(skipped.is_smoothing(), stepped.is_smoothing());

    stepped.skip(1000);
    skipped.skip(1000);
    EXPECT_DOUBLE_EQ(stepped.current(), 2.25);
    EXPECT_DOUBLE_EQ(skipped.current(), 2.25);
    EXPECT_FALSE(stepped.is_smoothing());
    EXPECT_FALSE(skipped.is_smoothing());
}

TEST(LinearSmootherTest, ZeroOrNegativeRampSnapsImmediately)
{
    auralyze::LinearSmoother<double> zero_ramp;
    zero_ramp.reset(48000.0, 0.0);
    zero_ramp.set_current_and_target(0.0);
    zero_ramp.set_target(3.5);
    EXPECT_FALSE(zero_ramp.is_smoothing());
    EXPECT_DOUBLE_EQ(zero_ramp.current(), 3.5);

    auralyze::LinearSmoother<double> neg_ramp;
    neg_ramp.reset(48000.0, -0.05);
    neg_ramp.set_current_and_target(1.0);
    neg_ramp.set_target(-2.0);
    EXPECT_FALSE(neg_ramp.is_smoothing());
    EXPECT_DOUBLE_EQ(neg_ramp.current(), -2.0);
}

TEST(ExponentialSmootherTest, MatchesOneTimeConstantAnalyticalDecay)
{
    constexpr double kSampleRate = 48000.0;
    constexpr double kTauSec = 0.025; // 1200 samples
    const std::size_t one_tau_samples = static_cast<std::size_t>(kSampleRate * kTauSec);

    auralyze::ExponentialSmoother<double> smoother;
    smoother.reset(kSampleRate, kTauSec, 1e-9);
    smoother.set_current_and_target(0.0);
    smoother.set_target(1.0);

    for (std::size_t i = 0; i < one_tau_samples; ++i)
    {
        (void)smoother.next();
    }

    const double expected = 1.0 - std::exp(-1.0); // ~0.6321205588
    EXPECT_NEAR(smoother.current(), expected, 1e-4);
    EXPECT_TRUE(smoother.is_smoothing());
}

TEST(ExponentialSmootherTest, SnapsCleanlyWithinEpsilonAndStopsSmoothing)
{
    auralyze::ExponentialSmoother<double> smoother;
    smoother.reset(48000.0, 0.005, 1e-6);
    smoother.set_current_and_target(0.0);
    smoother.set_target(1.0);

    std::size_t steps = 0;
    while (smoother.is_smoothing() && steps < 100000)
    {
        (void)smoother.next();
        ++steps;
    }

    EXPECT_LT(steps, 10000u);
    EXPECT_FALSE(smoother.is_smoothing());
    EXPECT_DOUBLE_EQ(smoother.current(), 1.0);
    EXPECT_DOUBLE_EQ(smoother.next(), 1.0);
}

TEST(ExponentialSmootherTest, SkipMatchesSteppingSampleBySample)
{
    auralyze::ExponentialSmoother<double> stepped;
    auralyze::ExponentialSmoother<double> skipped;

    stepped.reset(48000.0, 0.02, 1e-9);
    skipped.reset(48000.0, 0.02, 1e-9);

    stepped.set_current_and_target(0.25);
    skipped.set_current_and_target(0.25);

    stepped.set_target(-1.75);
    skipped.set_target(-1.75);

    constexpr std::size_t kSkipSamples = 750;
    for (std::size_t i = 0; i < kSkipSamples; ++i)
    {
        (void)stepped.next();
    }
    skipped.skip(kSkipSamples);

    EXPECT_NEAR(skipped.current(), stepped.current(), 1e-10);
    EXPECT_EQ(skipped.is_smoothing(), stepped.is_smoothing());

    stepped.skip(50000);
    skipped.skip(50000);
    EXPECT_DOUBLE_EQ(stepped.current(), -1.75);
    EXPECT_DOUBLE_EQ(skipped.current(), -1.75);
    EXPECT_FALSE(stepped.is_smoothing());
    EXPECT_FALSE(skipped.is_smoothing());
}

TEST(ExponentialSmootherTest, RapidRandomRetargetingRemainsFiniteAndBounded)
{
    auralyze::ExponentialSmoother<float> smoother;
    smoother.reset(48000.0, 0.01, 1e-6f);
    smoother.set_current_and_target(0.0f);

    // Deterministic LCG PRNG in [-1.0f, 1.0f]
    std::uint32_t state = 0x12345678u;
    for (int i = 0; i < 10000; ++i)
    {
        if ((i % 7) == 0)
        {
            state = state * 1664525u + 1013904223u;
            const float unit = static_cast<float>(state) / static_cast<float>(0xFFFFFFFFu);
            const float target = (unit * 2.0f) - 1.0f;
            smoother.set_target(target);
        }

        const float y = smoother.next();
        ASSERT_TRUE(std::isfinite(y));
        EXPECT_GE(y, -1.0001f);
        EXPECT_LE(y, 1.0001f);
    }
}

} // namespace
