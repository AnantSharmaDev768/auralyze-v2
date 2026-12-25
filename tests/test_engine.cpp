#include "auralyze/engine.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace
{

constexpr double kSampleRate = 48000.0;

double compute_rms_dbfs(const std::vector<double>& samples, std::size_t start, std::size_t count)
{
    double sum_sq = 0.0;
    for (std::size_t i = start; i < start + count; ++i)
    {
        sum_sq += samples[i] * samples[i];
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(count));
    return 20.0 * std::log10((rms > 1e-12) ? rms : 1e-12);
}

TEST(AuralyzeEngineTest, FullChainEndToEndRespectsCeilingAndTelemetry)
{
    auto engine = std::make_unique<auralyze::AuralyzeEngine>();
    engine->prepare(kSampleRate, 2, 1.5);
    ASSERT_EQ(engine->latency_samples(), 72u);

    const std::string autoeq_txt =
        "Preamp: -4.5 dB\n"
        "Filter 1: ON LSC Fc 105 Hz Gain 4.5 dB Q 0.71\n"
        "Filter 2: ON PK Fc 300 Hz Gain -3.0 dB Q 1.2\n"
        "Filter 3: ON PK Fc 1800 Hz Gain 2.5 dB Q 2.0\n"
        "Filter 4: ON PK Fc 5800 Hz Gain -4.0 dB Q 3.2\n"
        "Filter 5: ON HSC Fc 10000 Hz Gain 1.5 dB Q 0.71\n";
    ASSERT_TRUE(engine->load_headphone_autoeq(autoeq_txt, true));

    engine->personal_eq().apply_band_immediate(
        0, {true, {auralyze::FilterType::LowShelf, 100.0, 0.7071, 3.0}});
    engine->crossfeed().apply_params_immediate(
        auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Medium));

    constexpr double kCeilingDb = -0.5;
    const double ceiling_lin = std::pow(10.0, kCeilingDb / 20.0);
    engine->limiter().apply_params_immediate({kCeilingDb, 50.0});

    constexpr std::size_t kBlockSize = 128;
    constexpr std::size_t kNumBlocks = 40; // 5120 frames
    std::vector<double> left(kBlockSize * kNumBlocks);
    std::vector<double> right(kBlockSize * kNumBlocks);

    for (std::size_t n = 0; n < left.size(); ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        left[n] = 1.6 * std::sin(2.0 * std::numbers::pi * 90.0 * t) +
                  1.2 * std::sin(2.0 * std::numbers::pi * 1750.0 * t);
        right[n] = 1.4 * std::sin(2.0 * std::numbers::pi * 110.0 * t) +
                   1.1 * std::sin(2.0 * std::numbers::pi * 3200.0 * t);
    }

    double* ptrs[2]{left.data(), right.data()};
    auralyze::AudioBufferView<double> view(ptrs, 2, left.size());

    for (std::size_t blk = 0; blk < kNumBlocks; ++blk)
    {
        engine->process(view.slice(blk * kBlockSize, kBlockSize));
    }

    for (std::size_t n = 0; n < left.size(); ++n)
    {
        ASSERT_TRUE(std::isfinite(left[n]));
        ASSERT_TRUE(std::isfinite(right[n]));
        EXPECT_LE(std::abs(left[n]), ceiling_lin + 1e-6);
        EXPECT_LE(std::abs(right[n]), ceiling_lin + 1e-6);
    }

    const auralyze::EngineTelemetry tel = engine->telemetry();
    EXPECT_TRUE(std::isfinite(tel.input_peak_dbfs));
    EXPECT_TRUE(std::isfinite(tel.output_peak_dbfs));
    EXPECT_TRUE(std::isfinite(tel.limiter_gr_db));
    EXPECT_TRUE(std::isfinite(tel.dry_rms_dbfs));
    EXPECT_TRUE(std::isfinite(tel.wet_rms_dbfs));
    EXPECT_TRUE(std::isfinite(tel.ab_match_gain_db));
    EXPECT_GT(tel.input_peak_dbfs, 0.0);
    EXPECT_LE(tel.output_peak_dbfs, kCeilingDb + 1e-4);
    EXPECT_LT(tel.limiter_gr_db, 0.0);
}

TEST(AuralyzeEngineTest, LatencyAlignedRawBypassIsExact)
{
    auto engine = std::make_unique<auralyze::AuralyzeEngine>();
    engine->prepare(kSampleRate, 2, 1.5);
    const std::size_t latency = engine->latency_samples();
    ASSERT_EQ(latency, 72u);

    engine->headphone_eq().apply_preamp_db_immediate(-6.0);
    engine->headphone_eq().apply_band_immediate(
        0, {true, {auralyze::FilterType::Bell, 1000.0, 2.0, 9.0}});
    engine->personal_eq().apply_band_immediate(
        0, {true, {auralyze::FilterType::LowShelf, 120.0, 0.7071, 6.0}});
    engine->crossfeed().apply_params_immediate(
        auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Strong));

    engine->apply_loudness_match_bypass_immediate(false);
    engine->apply_master_bypass_immediate(true);

    constexpr std::size_t kFrames = 2048;
    constexpr std::size_t kBlockSize = 128;
    std::vector<double> dry_l(kFrames);
    std::vector<double> dry_r(kFrames);
    std::vector<double> out_l(kFrames);
    std::vector<double> out_r(kFrames);

    for (std::size_t n = 0; n < kFrames; ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        dry_l[n] = 0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * t);
        dry_r[n] = 0.4 * std::cos(2.0 * std::numbers::pi * 1000.0 * t);
        out_l[n] = dry_l[n];
        out_r[n] = dry_r[n];
    }

    double* ptrs[2]{out_l.data(), out_r.data()};
    auralyze::AudioBufferView<double> view(ptrs, 2, kFrames);
    for (std::size_t offset = 0; offset < kFrames; offset += kBlockSize)
    {
        engine->process(view.slice(offset, kBlockSize));
    }

    for (std::size_t n = latency; n < kFrames; ++n)
    {
        EXPECT_NEAR(out_l[n], dry_l[n - latency], 1e-12);
        EXPECT_NEAR(out_r[n], dry_r[n - latency], 1e-12);
    }
}

TEST(AuralyzeEngineTest, TrueLoudnessMatchedAbMatchesWetAndDryRmsWithin025Db)
{
    auto engine = std::make_unique<auralyze::AuralyzeEngine>();
    engine->prepare(kSampleRate, 2, 1.5);

    engine->headphone_eq().apply_preamp_db_immediate(-6.0);
    engine->crossfeed().apply_bypass_immediate(true);
    engine->limiter().apply_params_immediate({0.0, 50.0});
    engine->apply_loudness_match_bypass_immediate(true);
    engine->apply_master_bypass_immediate(false);

    constexpr std::size_t kBlockSize = 128;
    constexpr std::size_t kActiveFrames = 96000; // 2.0 s
    constexpr std::size_t kBypassFrames = 24000; // 0.5 s
    constexpr std::size_t kEvalWindow = 12000;   // 0.25 s

    const double amp = std::pow(10.0, -12.0 / 20.0);

    std::vector<double> active_l(kActiveFrames);
    std::vector<double> active_r(kActiveFrames);
    for (std::size_t n = 0; n < kActiveFrames; ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        const double s = amp * std::sin(2.0 * std::numbers::pi * 1000.0 * t);
        active_l[n] = s;
        active_r[n] = s;
    }

    double* active_ptrs[2]{active_l.data(), active_r.data()};
    auralyze::AudioBufferView<double> active_view(active_ptrs, 2, kActiveFrames);
    for (std::size_t offset = 0; offset < kActiveFrames; offset += kBlockSize)
    {
        engine->process(active_view.slice(offset, kBlockSize));
    }

    const double wet_rms_db = compute_rms_dbfs(active_l, kActiveFrames - kEvalWindow, kEvalWindow);

    ASSERT_TRUE(engine->set_master_bypass(true));

    std::vector<double> bypass_l(kBypassFrames);
    std::vector<double> bypass_r(kBypassFrames);
    for (std::size_t n = 0; n < kBypassFrames; ++n)
    {
        const double t = static_cast<double>(kActiveFrames + n) / kSampleRate;
        const double s = amp * std::sin(2.0 * std::numbers::pi * 1000.0 * t);
        bypass_l[n] = s;
        bypass_r[n] = s;
    }

    double* bypass_ptrs[2]{bypass_l.data(), bypass_r.data()};
    auralyze::AudioBufferView<double> bypass_view(bypass_ptrs, 2, kBypassFrames);
    for (std::size_t offset = 0; offset < kBypassFrames; offset += kBlockSize)
    {
        engine->process(bypass_view.slice(offset, kBlockSize));
    }

    const double bypass_rms_db = compute_rms_dbfs(bypass_l, kBypassFrames - kEvalWindow, kEvalWindow);
    EXPECT_NEAR(bypass_rms_db, wet_rms_db, 0.25);
    EXPECT_NEAR(engine->telemetry().ab_match_gain_db, -6.0, 0.25);
}

TEST(AuralyzeEngineTest, ArbitraryLargeBlockSizeMatchesChunkedProcessingWithin1e12)
{
    constexpr std::size_t kFrames = 4096;
    constexpr std::size_t kSmallBlock = 128;

    auto configure = [](auralyze::AuralyzeEngine& engine) {
        engine.prepare(kSampleRate, 2, 1.5);
        engine.headphone_eq().apply_preamp_db_immediate(-3.0);
        engine.headphone_eq().apply_band_immediate(
            0, {true, {auralyze::FilterType::Bell, 800.0, 1.5, 4.0}});
        engine.personal_eq().apply_band_immediate(
            0, {true, {auralyze::FilterType::HighShelf, 6000.0, 0.7071, -2.0}});
        engine.crossfeed().apply_params_immediate(
            auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Strong));
        engine.limiter().apply_params_immediate({-1.0, 50.0});
        engine.apply_loudness_match_bypass_immediate(true);
        engine.apply_master_bypass_immediate(false);
    };

    auto big_engine = std::make_unique<auralyze::AuralyzeEngine>();
    auto small_engine = std::make_unique<auralyze::AuralyzeEngine>();
    configure(*big_engine);
    configure(*small_engine);

    std::vector<double> big_l(kFrames);
    std::vector<double> big_r(kFrames);
    std::vector<double> small_l(kFrames);
    std::vector<double> small_r(kFrames);

    for (std::size_t n = 0; n < kFrames; ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        const double l = 1.4 * std::sin(2.0 * std::numbers::pi * 240.0 * t) +
                         0.6 * std::cos(2.0 * std::numbers::pi * 3100.0 * t);
        const double r = 1.1 * std::sin(2.0 * std::numbers::pi * 510.0 * t) -
                         0.5 * std::sin(2.0 * std::numbers::pi * 5200.0 * t);
        big_l[n] = l;
        small_l[n] = l;
        big_r[n] = r;
        small_r[n] = r;
    }

    double* big_ptrs[2]{big_l.data(), big_r.data()};
    double* small_ptrs[2]{small_l.data(), small_r.data()};

    big_engine->process(auralyze::AudioBufferView<double>(big_ptrs, 2, kFrames));

    auralyze::AudioBufferView<double> small_view(small_ptrs, 2, kFrames);
    for (std::size_t offset = 0; offset < kFrames; offset += kSmallBlock)
    {
        small_engine->process(small_view.slice(offset, kSmallBlock));
    }

    for (std::size_t n = 0; n < kFrames; ++n)
    {
        EXPECT_NEAR(big_l[n], small_l[n], 1e-12);
        EXPECT_NEAR(big_r[n], small_r[n], 1e-12);
    }
}

TEST(AuralyzeEngineTest, CoreNaNInputRecoveryTest)
{
    auto engine = std::make_unique<auralyze::AuralyzeEngine>();
    engine->prepare(kSampleRate, 2, 1.5);
    engine->headphone_eq().apply_band_immediate(
        0, {true, {auralyze::FilterType::Bell, 1000.0, 1.5, 4.0}});
    engine->personal_eq().apply_band_immediate(
        0, {true, {auralyze::FilterType::LowShelf, 120.0, 0.7071, 3.0}});
    engine->crossfeed().apply_params_immediate(
        auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Medium));
    engine->crossfeed().apply_bypass_immediate(false);
    engine->limiter().apply_params_immediate({-0.5, 50.0});

    constexpr std::size_t kBlockSize = 128;
    std::vector<float> l(kBlockSize, 0.0f);
    std::vector<float> r(kBlockSize, 0.0f);
    float* ptrs[2]{l.data(), r.data()};

    // Inject NaN and +Inf directly into process()
    l[0] = std::numeric_limits<float>::quiet_NaN();
    r[0] = std::numeric_limits<float>::infinity();
    l[1] = std::numeric_limits<float>::infinity();
    r[1] = std::numeric_limits<float>::quiet_NaN();
    engine->process(auralyze::AudioBufferView<float>(ptrs, 2, kBlockSize));

    // Follow with 1,000 blocks of normal finite audio and assert 100% finite outputs
    std::size_t non_finite_count = 0;
    for (std::size_t blk = 0; blk < 1000; ++blk)
    {
        for (std::size_t n = 0; n < kBlockSize; ++n)
        {
            const double t = static_cast<double>(blk * kBlockSize + n) / kSampleRate;
            l[n] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 997.0 * t));
            r[n] = static_cast<float>(0.5 * std::cos(2.0 * std::numbers::pi * 440.0 * t));
        }
        engine->process(auralyze::AudioBufferView<float>(ptrs, 2, kBlockSize));
        for (std::size_t n = 0; n < kBlockSize; ++n)
        {
            if (!std::isfinite(l[n]) || !std::isfinite(r[n]))
            {
                ++non_finite_count;
            }
        }
    }

    EXPECT_EQ(non_finite_count, 0u)
        << "Filter/limiter state remained poisoned after NaN/+Inf input";
}

TEST(AuralyzeEngineTest, LoudnessMatchedBypassLimiterTest)
{
    auto engine = std::make_unique<auralyze::AuralyzeEngine>();
    engine->prepare(kSampleRate, 2, 1.5);

    // +12 dB wet boost forces match_gain toward +12 dB (4.0x) when wet stays below ceiling
    constexpr double kCeilingDb = -1.0;
    const double ceiling_lin = std::pow(10.0, kCeilingDb / 20.0);
    engine->headphone_eq().apply_preamp_db_immediate(12.0);
    engine->crossfeed().apply_bypass_immediate(true);
    engine->limiter().apply_params_immediate({kCeilingDb, 50.0});
    engine->apply_loudness_match_bypass_immediate(true);
    engine->apply_master_bypass_immediate(false);

    constexpr std::size_t kBlockSize = 128;
    std::vector<float> l(kBlockSize);
    std::vector<float> r(kBlockSize);
    float* ptrs[2]{l.data(), r.data()};

    // Prime RMS tracker with -18 dBFS sine so wet is -6 dBFS (well below ceiling) -> +12 dB match gain
    const double quiet_amp = std::pow(10.0, -18.0 / 20.0);
    for (std::size_t blk = 0; blk < 750; ++blk)
    {
        for (std::size_t n = 0; n < kBlockSize; ++n)
        {
            const double t = static_cast<double>(blk * kBlockSize + n) / kSampleRate;
            const float s = static_cast<float>(quiet_amp * std::sin(2.0 * std::numbers::pi * 1000.0 * t));
            l[n] = s;
            r[n] = s;
        }
        engine->process(auralyze::AudioBufferView<float>(ptrs, 2, kBlockSize));
    }

    ASSERT_GT(engine->telemetry().ab_match_gain_db, 10.0);

    // Switch to loudness-matched bypass and drive a full-scale (1.0) sine wave
    engine->apply_master_bypass_immediate(true);

    double max_peak = 0.0;
    for (std::size_t blk = 0; blk < 16; ++blk)
    {
        for (std::size_t n = 0; n < kBlockSize; ++n)
        {
            const double t = static_cast<double>((750 + blk) * kBlockSize + n) / kSampleRate;
            const float s = static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * t));
            l[n] = s;
            r[n] = s;
        }
        engine->process(auralyze::AudioBufferView<float>(ptrs, 2, kBlockSize));
        for (std::size_t n = 0; n < kBlockSize; ++n)
        {
            ASSERT_TRUE(std::isfinite(l[n]));
            ASSERT_TRUE(std::isfinite(r[n]));
            max_peak = std::max(max_peak, std::abs(static_cast<double>(l[n])));
            max_peak = std::max(max_peak, std::abs(static_cast<double>(r[n])));
        }
    }

    EXPECT_LE(max_peak, ceiling_lin + 1e-5)
        << "Loudness-matched bypass exceeded limiter ceiling: max_peak=" << max_peak
        << " > ceiling=" << ceiling_lin;
}

} // namespace
