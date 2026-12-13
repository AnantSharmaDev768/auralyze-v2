#include "auralyze/personal_calibrator.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace
{

double mean_analytical_energy_db(const auralyze::PersonalProfile& profile)
{
    constexpr double kSampleRate = 48000.0;
    constexpr std::size_t kPoints = 16;
    const auto bands = profile.to_eq_bands();

    double power_sum = 0.0;
    for (std::size_t i = 0; i < kPoints; ++i)
    {
        const double t = static_cast<double>(i) / static_cast<double>(kPoints - 1);
        const double f = 40.0 * std::exp(t * std::log(12000.0 / 40.0));
        const double db = auralyze::ParametricEq::evaluate_magnitude_db(
            kSampleRate, profile.loudness_comp_preamp_db, bands, f);
        power_sum += std::pow(10.0, db / 10.0);
    }

    return 10.0 * std::log10(power_sum / static_cast<double>(kPoints));
}

TEST(PersonalCalibratorTest, ConvergesWithin075DbAndBalancedLoudnessInTenSteps)
{
    constexpr double kTargetSubBass = 3.5;
    constexpr double kTargetWarmth = -1.5;
    constexpr double kTargetPresence = 2.0;
    constexpr double kTargetAir = -2.5;
    constexpr int kTargetCrossfeed = 2; // Medium

    auralyze::PreferenceCalibrator cal;
    EXPECT_EQ(cal.total_steps(), 10u);
    EXPECT_FALSE(cal.is_complete());

    for (std::size_t step = 0; step < cal.total_steps(); ++step)
    {
        EXPECT_EQ(cal.step_index(), step);
        EXPECT_FALSE(cal.step_title().empty());

        const auto a = cal.candidate_a();
        const auto b = cal.candidate_b();

        EXPECT_NEAR(mean_analytical_energy_db(a), 0.0, 0.15);
        EXPECT_NEAR(mean_analytical_energy_db(b), 0.0, 0.15);

        auralyze::AbChoice choice = auralyze::AbChoice::NoPreference;
        if (step < 2)
        {
            const double da = std::abs(a.sub_bass_db - kTargetSubBass);
            const double db = std::abs(b.sub_bass_db - kTargetSubBass);
            choice = (std::abs(da - db) < 1e-9) ? auralyze::AbChoice::NoPreference
                                                : ((da < db) ? auralyze::AbChoice::PreferA
                                                             : auralyze::AbChoice::PreferB);
        }
        else if (step < 4)
        {
            const double da = std::abs(a.warmth_db - kTargetWarmth);
            const double db = std::abs(b.warmth_db - kTargetWarmth);
            choice = (std::abs(da - db) < 1e-9) ? auralyze::AbChoice::NoPreference
                                                : ((da < db) ? auralyze::AbChoice::PreferA
                                                             : auralyze::AbChoice::PreferB);
        }
        else if (step < 6)
        {
            const double da = std::abs(a.presence_db - kTargetPresence);
            const double db = std::abs(b.presence_db - kTargetPresence);
            choice = (std::abs(da - db) < 1e-9) ? auralyze::AbChoice::NoPreference
                                                : ((da < db) ? auralyze::AbChoice::PreferA
                                                             : auralyze::AbChoice::PreferB);
        }
        else if (step < 8)
        {
            const double da = std::abs(a.air_db - kTargetAir);
            const double db = std::abs(b.air_db - kTargetAir);
            choice = (std::abs(da - db) < 1e-9) ? auralyze::AbChoice::NoPreference
                                                : ((da < db) ? auralyze::AbChoice::PreferA
                                                             : auralyze::AbChoice::PreferB);
        }
        else
        {
            const int da = std::abs(a.crossfeed_mode - kTargetCrossfeed);
            const int db = std::abs(b.crossfeed_mode - kTargetCrossfeed);
            choice = (da < db) ? auralyze::AbChoice::PreferA : auralyze::AbChoice::PreferB;
        }

        cal.submit_choice(choice);
    }

    EXPECT_TRUE(cal.is_complete());
    const auto final_prof = cal.final_profile();
    EXPECT_NEAR(final_prof.sub_bass_db, kTargetSubBass, 0.75);
    EXPECT_NEAR(final_prof.warmth_db, kTargetWarmth, 0.75);
    EXPECT_NEAR(final_prof.presence_db, kTargetPresence, 0.75);
    EXPECT_NEAR(final_prof.air_db, kTargetAir, 0.75);
    EXPECT_EQ(final_prof.crossfeed_mode, kTargetCrossfeed);
    EXPECT_NEAR(mean_analytical_energy_db(final_prof), 0.0, 0.15);
}

TEST(PersonalCalibratorTest, ApplyToEnginePreservesHeadphoneAutoEqStage)
{
    auto engine = std::make_unique<auralyze::AuralyzeEngine>();
    engine->prepare(48000.0, 2, 1.5);

    const std::string autoeq_txt =
        "Preamp: -5.0 dB\n"
        "Filter 1: ON LSC Fc 105 Hz Gain 4.5 dB Q 0.71\n"
        "Filter 2: ON PK Fc 280 Hz Gain -3.2 dB Q 1.1\n"
        "Filter 3: ON PK Fc 1800 Hz Gain 2.8 dB Q 2.2\n"
        "Filter 4: ON PK Fc 5800 Hz Gain -4.0 dB Q 3.5\n"
        "Filter 5: ON HSC Fc 10000 Hz Gain 1.5 dB Q 0.71\n";
    ASSERT_TRUE(engine->load_headphone_autoeq(autoeq_txt, true));
    engine->crossfeed().apply_bypass_immediate(true);

    // Measure impulse response with AutoEQ only
    auto capture_ir_at_1khz = [&](auralyze::AuralyzeEngine& eng) {
        eng.reset();
        constexpr std::size_t kFrames = 4096;
        std::vector<double> l(kFrames, 0.0);
        std::vector<double> r(kFrames, 0.0);
        l[0] = 1.0;
        r[0] = 0.0;
        double* ptrs[2]{l.data(), r.data()};
        eng.process(auralyze::AudioBufferView<double>(ptrs, 2, kFrames));
        return std::pair<double, double>{l[eng.latency_samples()], r[eng.latency_samples()]};
    };

    const auto before_pair = capture_ir_at_1khz(*engine);

    auralyze::PersonalProfile prof{};
    prof.sub_bass_db = 4.0;
    prof.presence_db = 3.0;
    prof.crossfeed_mode = 2; // Medium
    prof.recompute_loudness_compensation();
    prof.apply_to_engine(*engine, true);

    // Crossfeed should now bleed into contralateral R channel on a L-only impulse,
    // while headphone_eq stays active and intact when comparing against a clean reference engine.
    const auto after_pair = capture_ir_at_1khz(*engine);
    EXPECT_NE(after_pair.first, before_pair.first);
    EXPECT_GT(std::abs(after_pair.second), 1e-4);

    // Verify headphone_eq alone still produces exact AutoEQ output if personal_eq & crossfeed reset to flat
    engine->personal_eq().apply_preamp_db_immediate(0.0);
    for (std::size_t i = 0; i < 4; ++i)
    {
        engine->personal_eq().apply_band_immediate(i, {false, {}});
    }
    engine->crossfeed().apply_bypass_immediate(true);
    const auto restored_pair = capture_ir_at_1khz(*engine);
    EXPECT_NEAR(restored_pair.first, before_pair.first, 1e-12);
    EXPECT_NEAR(restored_pair.second, 0.0, 1e-12);
}

TEST(BlindAbSessionTest, ExactBinomialPValuesAndTrialScoring)
{
    auralyze::BlindAbSession session;

    // 8/8 wins -> 1 / 256 = 0.00390625
    session.start(0x123456789ABCDEF0ULL, 8);
    EXPECT_TRUE(session.is_active());
    EXPECT_FALSE(session.is_complete());
    EXPECT_EQ(session.total_trials(), 8u);
    for (std::size_t i = 0; i < 8; ++i)
    {
        session.submit_vote(session.current_trial_x_is_processed());
    }
    EXPECT_FALSE(session.is_active());
    EXPECT_TRUE(session.is_complete());
    EXPECT_EQ(session.processed_wins(), 8u);
    EXPECT_NEAR(session.one_sided_p_value(), 0.00390625, 1e-12);

    // 7/8 wins -> 9 / 256 = 0.03515625
    session.start(0x123456789ABCDEF0ULL, 8);
    for (std::size_t i = 0; i < 8; ++i)
    {
        const bool x_is_proc = session.current_trial_x_is_processed();
        session.submit_vote((i == 0) ? !x_is_proc : x_is_proc);
    }
    EXPECT_EQ(session.processed_wins(), 7u);
    EXPECT_NEAR(session.one_sided_p_value(), 0.03515625, 1e-12);

    // 4/8 wins -> 163 / 256 = 0.63671875
    session.start(0x123456789ABCDEF0ULL, 8);
    for (std::size_t i = 0; i < 8; ++i)
    {
        const bool x_is_proc = session.current_trial_x_is_processed();
        session.submit_vote((i < 4) ? x_is_proc : !x_is_proc);
    }
    EXPECT_EQ(session.processed_wins(), 4u);
    EXPECT_NEAR(session.one_sided_p_value(), 0.63671875, 1e-12);
}

} // namespace
