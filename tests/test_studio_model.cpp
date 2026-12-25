#include "file_dialog.hpp"
#include "spectrum_analyzer.hpp"
#include "studio_model.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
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

    // Empty AutoEQ text clears to 0 active bands (flat unity).
    EXPECT_TRUE(model.load_autoeq_from_text(""));
    EXPECT_EQ(model.autoeq_band_count(), 0u);
    EXPECT_DOUBLE_EQ(model.autoeq_preamp_db(), 0.0);

    const std::string autoeq_txt =
        "Preamp: -4.0 dB\n"
        "Filter 1: ON LSC Fc 100 Hz Gain 4.0 dB Q 0.71\n";
    ASSERT_TRUE(model.load_autoeq_from_text(autoeq_txt));
    EXPECT_EQ(model.autoeq_band_count(), 1u);
    EXPECT_DOUBLE_EQ(model.autoeq_preamp_db(), -4.0);

    // Clearing again resets back to 0 active bands and 0.0 dB preamp.
    EXPECT_TRUE(model.load_autoeq_from_text("   \n\t "));
    EXPECT_EQ(model.autoeq_band_count(), 0u);
    EXPECT_DOUBLE_EQ(model.autoeq_preamp_db(), 0.0);

    // Re-load for combined curve verification below.
    ASSERT_TRUE(model.load_autoeq_from_text(autoeq_txt));

    model.set_personal_band(3, true, auralyze::FilterType::Bell, 1000.0, 2.0, 8.0);

    constexpr std::size_t kPoints = 64;
    std::array<double, kPoints> freqs{};
    std::array<double, kPoints> curve_db{};
    for (std::size_t i = 0; i < kPoints; ++i)
    {
        const double t = static_cast<double>(i) / static_cast<double>(kPoints - 1);
        freqs[i] = 20.0 * std::pow(1000.0, t);
    }

    model.sample_combined_eq_curve(freqs, curve_db);

    for (std::size_t i = 0; i < kPoints; ++i)
    {
        EXPECT_TRUE(std::isfinite(curve_db[i]));
    }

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

TEST(StudioUtilsTest, SanitizePathStripsQuotesAndWhitespace)
{
    EXPECT_EQ(auralyze::studio::sanitize_path("  \"C:\\Music\\track.flac\" \r\n "),
              "C:\\Music\\track.flac");
    EXPECT_EQ(auralyze::studio::sanitize_path("\t  \"  D:/Presets/hd600.txt  \"  "),
              "D:/Presets/hd600.txt");
    EXPECT_EQ(auralyze::studio::sanitize_path("C:\\Clean\\song.wav"),
              "C:\\Clean\\song.wav");
    EXPECT_EQ(auralyze::studio::sanitize_path("   \"\"   "), "");
}

TEST(SpectrumAnalyzerTest, Detects1kHzSinePeakAccurately)
{
    constexpr double kSampleRate = 48000.0;
    const double amp = std::pow(10.0, -6.0 / 20.0);

    auralyze::studio::SpectrumAnalyzer analyzer;
    for (std::size_t n = 0; n < 4096; ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        const float sample = static_cast<float>(amp * std::sin(2.0 * std::numbers::pi * 1000.0 * t));
        analyzer.push_sample(sample);
    }

    analyzer.update_spectrum(kSampleRate);

    const auto bins = analyzer.bin_db();
    std::size_t peak_bin = 0;
    float peak_db = -1000.0f;
    for (std::size_t b = 1; b < bins.size(); ++b)
    {
        ASSERT_TRUE(std::isfinite(bins[b]));
        if (bins[b] > peak_db)
        {
            peak_db = bins[b];
            peak_bin = b;
        }
    }

    const double peak_freq = analyzer.bin_freq_hz(peak_bin, kSampleRate);
    EXPECT_NEAR(peak_freq, 1000.0, 25.0);
    EXPECT_GT(peak_db, -12.0f);

    const float off_band_db = analyzer.sample_db_at_freq(5000.0, kSampleRate);
    EXPECT_LT(off_band_db, -40.0f);
}

} // namespace
