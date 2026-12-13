#include "studio_model.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <string>

namespace
{

TEST(StudioModelTest, InitializesLoadsAutoEqAndSamplesAccurateCombinedCurve)
{
    auralyze::studio::StudioModel model;
    model.init(48000.0, 2);

    const auralyze::EngineTelemetry initial_tel = model.latest_telemetry();
    EXPECT_TRUE(std::isfinite(initial_tel.input_peak_dbfs));
    EXPECT_TRUE(std::isfinite(initial_tel.output_peak_dbfs));

    EXPECT_FALSE(model.load_autoeq_from_text(""));

    const std::string autoeq_txt =
        "Preamp: -4.0 dB\n"
        "Filter 1: ON LSC Fc 100 Hz Gain 4.0 dB Q 0.71\n";
    ASSERT_TRUE(model.load_autoeq_from_text(autoeq_txt));
    EXPECT_EQ(model.autoeq_band_count(), 1u);
    EXPECT_DOUBLE_EQ(model.autoeq_preamp_db(), -4.0);

    // Add +8.0 dB Bell at 1000 Hz on personal band 3
    model.set_personal_band(3, true, auralyze::FilterType::Bell, 1000.0, 2.0, 8.0);

    constexpr std::size_t kPoints = 64;
    std::array<double, kPoints> freqs{};
    std::array<double, kPoints> curve_db{};
    for (std::size_t i = 0; i < kPoints; ++i)
    {
        const double t = static_cast<double>(i) / static_cast<double>(kPoints - 1);
        freqs[i] = 20.0 * std::pow(1000.0, t); // 20 Hz .. 20 kHz
    }

    model.sample_combined_eq_curve(freqs, curve_db);

    for (std::size_t i = 0; i < kPoints; ++i)
    {
        EXPECT_TRUE(std::isfinite(curve_db[i]));
    }

    // At 1000 Hz: headphone EQ (-4.0 dB preamp, 100 Hz shelf negligible) + personal (+8.0 dB) ~ +4.0 dB
    std::array<double, 1> probe_f{1000.0};
    std::array<double, 1> probe_db{0.0};
    model.sample_combined_eq_curve(probe_f, probe_db);
    EXPECT_NEAR(probe_db[0], 4.0, 0.15);

    model.shutdown();
}

TEST(StudioModelTest, FindNearestBandNodeSelectsClosestAndRejectsDistant)
{
    auralyze::studio::StudioModel model;
    model.init(48000.0, 2);

    model.set_personal_band(2, true, auralyze::FilterType::Bell, 420.0, 1.5, -5.0);
    model.set_personal_band(4, true, auralyze::FilterType::Bell, 2500.0, 1.8, 6.0);

    EXPECT_EQ(model.find_nearest_band_node(430.0, -4.5, 1.25, 3.0), 2);
    EXPECT_EQ(model.find_nearest_band_node(2450.0, 5.2, 1.25, 3.0), 4);
    EXPECT_EQ(model.find_nearest_band_node(100.0, 15.0, 1.25, 3.0), -1);

    model.shutdown();
}

} // namespace
