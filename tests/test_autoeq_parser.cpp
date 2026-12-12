#include "auralyze/autoeq_parser.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <span>
#include <string>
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

TEST(AutoEqParserTest, ParsesStandardTenBandProfileWithBomCrlfCommentsAndOffBand)
{
    const std::string text =
        "\xEF\xBB\xBF"
        "# AutoEQ ParametricEQ.txt\r\n"
        "\r\n"
        "Preamp: -6.4 dB\r\n"
        "Filter 1: ON LSC Fc 105 Hz Gain 5.8 dB Q 0.70\r\n"
        "Filter 2: ON PK Fc 198 Hz Gain -2.9 dB Q 1.12\r\n"
        "Filter 3: ON PK Fc 485 Hz Gain 1.6 dB Q 1.85\r\n"
        "Filter 4: ON PK Fc 1250 Hz Gain -1.8 dB Q 2.40\r\n"
        "Filter 5: ON PK Fc 2750 Hz Gain 3.4 dB Q 1.75\r\n"
        "Filter 6: OFF PK Fc 4100 Hz Gain -5.0 dB Q 3.10\r\n"
        "Filter 7: ON PK Fc 5900 Hz Gain -4.2 dB Q 3.80\r\n"
        "Filter 8: ON PK Fc 7800 Hz Gain 2.1 dB Q 2.50\r\n"
        "Filter 9: ON HSC Fc 10000 Hz Gain -1.5 dB Q 0.71\r\n"
        "Filter 10: ON PK Fc 14500 Hz Gain 1.2 dB Q 1.10\r\n";

    const auto res = auralyze::parse_autoeq_text(text);
    ASSERT_TRUE(res.ok);
    EXPECT_EQ(res.skipped_lines, 0u);
    EXPECT_EQ(res.truncated_filters, 0u);
    EXPECT_EQ(res.parsed_filters, 10u);
    ASSERT_EQ(res.preset.band_count, 10u);
    EXPECT_DOUBLE_EQ(res.preset.preamp_db, -6.4);

    EXPECT_TRUE(res.preset.bands[0].enabled);
    EXPECT_EQ(res.preset.bands[0].params.type, auralyze::FilterType::LowShelf);
    EXPECT_DOUBLE_EQ(res.preset.bands[0].params.freq_hz, 105.0);
    EXPECT_DOUBLE_EQ(res.preset.bands[0].params.gain_db, 5.8);
    EXPECT_DOUBLE_EQ(res.preset.bands[0].params.q, 0.70);

    EXPECT_TRUE(res.preset.bands[1].enabled);
    EXPECT_EQ(res.preset.bands[1].params.type, auralyze::FilterType::Bell);
    EXPECT_DOUBLE_EQ(res.preset.bands[1].params.freq_hz, 198.0);
    EXPECT_DOUBLE_EQ(res.preset.bands[1].params.gain_db, -2.9);
    EXPECT_DOUBLE_EQ(res.preset.bands[1].params.q, 1.12);

    EXPECT_FALSE(res.preset.bands[5].enabled);
    EXPECT_EQ(res.preset.bands[5].params.type, auralyze::FilterType::Bell);
    EXPECT_DOUBLE_EQ(res.preset.bands[5].params.freq_hz, 4100.0);
    EXPECT_DOUBLE_EQ(res.preset.bands[5].params.gain_db, -5.0);
    EXPECT_DOUBLE_EQ(res.preset.bands[5].params.q, 3.10);

    EXPECT_TRUE(res.preset.bands[8].enabled);
    EXPECT_EQ(res.preset.bands[8].params.type, auralyze::FilterType::HighShelf);
    EXPECT_DOUBLE_EQ(res.preset.bands[8].params.freq_hz, 10000.0);
    EXPECT_DOUBLE_EQ(res.preset.bands[8].params.gain_db, -1.5);
    EXPECT_DOUBLE_EQ(res.preset.bands[8].params.q, 0.71);
}

TEST(AutoEqParserTest, ParsesOptionalQVariantsAndCaseInsensitiveTokens)
{
    constexpr double kExpectedDefaultQ = 0.7071067811865476;
    const std::string text =
        "preamp: +1.5 db\n"
        "Filter 1: ON LS Fc 80 Hz Gain 4.0 dB\n"
        "Filter 2: ON HS Fc 8000 Hz Gain -2.5 dB\n"
        "Filter 3: ON LP Fc 16000 Hz\n"
        "Filter 4: ON HP Fc 30 Hz\n"
        "Filter 5: ON NO Fc 1000 Hz Q 5.0\n"
        "Filter 6: ON BP Fc 1500 Hz Q 2.0\n"
        "Filter 7: ON AP Fc 500 Hz Q 0.8\n"
        "filter 8: on pk fc 1000 hz gain 3.5 db q 1.41\n";

    const auto res = auralyze::parse_autoeq_text(text);
    ASSERT_TRUE(res.ok);
    EXPECT_EQ(res.skipped_lines, 0u);
    ASSERT_EQ(res.preset.band_count, 8u);
    EXPECT_DOUBLE_EQ(res.preset.preamp_db, 1.5);

    EXPECT_EQ(res.preset.bands[0].params.type, auralyze::FilterType::LowShelf);
    EXPECT_DOUBLE_EQ(res.preset.bands[0].params.q, kExpectedDefaultQ);
    EXPECT_DOUBLE_EQ(res.preset.bands[0].params.gain_db, 4.0);

    EXPECT_EQ(res.preset.bands[1].params.type, auralyze::FilterType::HighShelf);
    EXPECT_DOUBLE_EQ(res.preset.bands[1].params.q, kExpectedDefaultQ);

    EXPECT_EQ(res.preset.bands[2].params.type, auralyze::FilterType::LowPass);
    EXPECT_DOUBLE_EQ(res.preset.bands[2].params.q, kExpectedDefaultQ);
    EXPECT_DOUBLE_EQ(res.preset.bands[2].params.gain_db, 0.0);

    EXPECT_EQ(res.preset.bands[3].params.type, auralyze::FilterType::HighPass);
    EXPECT_DOUBLE_EQ(res.preset.bands[3].params.q, kExpectedDefaultQ);
    EXPECT_DOUBLE_EQ(res.preset.bands[3].params.gain_db, 0.0);

    EXPECT_EQ(res.preset.bands[4].params.type, auralyze::FilterType::Notch);
    EXPECT_DOUBLE_EQ(res.preset.bands[4].params.q, 5.0);

    EXPECT_EQ(res.preset.bands[5].params.type, auralyze::FilterType::BandPass);
    EXPECT_DOUBLE_EQ(res.preset.bands[5].params.q, 2.0);

    EXPECT_EQ(res.preset.bands[6].params.type, auralyze::FilterType::AllPass);
    EXPECT_DOUBLE_EQ(res.preset.bands[6].params.q, 0.8);

    EXPECT_TRUE(res.preset.bands[7].enabled);
    EXPECT_EQ(res.preset.bands[7].params.type, auralyze::FilterType::Bell);
    EXPECT_DOUBLE_EQ(res.preset.bands[7].params.freq_hz, 1000.0);
    EXPECT_DOUBLE_EQ(res.preset.bands[7].params.gain_db, 3.5);
    EXPECT_DOUBLE_EQ(res.preset.bands[7].params.q, 1.41);
}

TEST(AutoEqParserTest, RejectsMalformedAndTruncatesBeyondMaxBands)
{
    EXPECT_FALSE(auralyze::parse_autoeq_text("").ok);
    EXPECT_FALSE(auralyze::parse_autoeq_text("# comment only\n   \r\n# another\n").ok);

    std::string garbage =
        "Preamp: NaN dB\n"
        "Preamp: inf dB\n"
        "Filter 1: ON PK Fc 1000 Hz Q 1.0\n"             // Missing Gain on PK
        "Filter 2: ON LSC Fc 100 Hz\n"                   // Missing Gain on LSC
        "Filter 3: ON PK Fc -50 Hz Gain 3.0 dB Q 1.0\n"  // Negative freq
        "Filter 4: ON PK Fc 0 Hz Gain 3.0 dB Q 1.0\n"    // Zero freq
        "Filter 5: ON PK Fc 1000 Hz Gain 3.0 dB Q 0\n"   // Zero Q
        "Filter 6: ON PK Fc inf Hz Gain 3.0 dB Q 1.0\n"  // Inf freq
        "Filter 7: ON UNKNOWN Fc 1000 Hz\n"              // Unknown type
        "Unrecognized Directive: 123\n";
    garbage.append("\xFF\xFE\x00\x80\x99\n", 6);

    const auto bad_res = auralyze::parse_autoeq_text(garbage);
    EXPECT_FALSE(bad_res.ok);
    EXPECT_EQ(bad_res.parsed_filters, 0u);
    EXPECT_EQ(bad_res.preset.band_count, 0u);
    EXPECT_EQ(bad_res.skipped_lines, 11u);

    // 40 valid filters (> kMaxEqBands = 32)
    std::string forty = "Preamp: -3.0 dB\n";
    for (int i = 1; i <= 40; ++i)
    {
        forty += "Filter " + std::to_string(i) + ": ON PK Fc " +
                 std::to_string(100 + i * 100) + " Hz Gain 1.0 dB Q 1.5\n";
    }

    const auto big_res = auralyze::parse_autoeq_text(forty);
    ASSERT_TRUE(big_res.ok);
    EXPECT_EQ(big_res.skipped_lines, 0u);
    EXPECT_EQ(big_res.parsed_filters, auralyze::kMaxEqBands);
    EXPECT_EQ(big_res.preset.band_count, auralyze::kMaxEqBands);
    EXPECT_EQ(big_res.truncated_filters, 8u);
    for (std::size_t i = 0; i < big_res.preset.band_count; ++i)
    {
        EXPECT_TRUE(std::isfinite(big_res.preset.bands[i].params.freq_hz));
        EXPECT_TRUE(std::isfinite(big_res.preset.bands[i].params.q));
        EXPECT_TRUE(std::isfinite(big_res.preset.bands[i].params.gain_db));
    }
}

TEST(AutoEqParserTest, EndToEndIntegrationAndPresetSwitchingDisablesStaleBands)
{
    const std::string five_band_txt =
        "Preamp: -5.2 dB\n"
        "Filter 1: ON LSC Fc 105 Hz Gain 4.5 dB Q 0.71\n"
        "Filter 2: ON PK Fc 280 Hz Gain -3.2 dB Q 1.1\n"
        "Filter 3: ON PK Fc 1800 Hz Gain 2.8 dB Q 2.2\n"
        "Filter 4: ON PK Fc 5800 Hz Gain -4.0 dB Q 3.5\n"
        "Filter 5: ON HSC Fc 10000 Hz Gain 1.5 dB Q 0.71\n";

    const auto res5 = auralyze::parse_autoeq_text(five_band_txt);
    ASSERT_TRUE(res5.ok);
    ASSERT_EQ(res5.preset.band_count, 5u);

    auralyze::ParametricEq eq;
    eq.prepare(kSampleRate, 2);
    ASSERT_TRUE(auralyze::apply_autoeq_preset(eq, res5.preset, true));

    constexpr std::size_t kIrLength = 16384;
    const auto freqs = make_log_frequencies(25.0, 18000.0, 25);

    {
        std::vector<double> left(kIrLength, 0.0);
        std::vector<double> right(kIrLength, 0.0);
        left[0] = 1.0;
        right[0] = 1.0;
        double* ptrs[2]{left.data(), right.data()};
        eq.process(auralyze::AudioBufferView<double>(ptrs, 2, kIrLength));

        const std::span<const auralyze::EqBandConfig> band_span(
            res5.preset.bands.data(), res5.preset.band_count);

        for (const double f : freqs)
        {
            const double expected_db = auralyze::ParametricEq::evaluate_magnitude_db(
                kSampleRate, res5.preset.preamp_db, band_span, f);
            const double mag_l = std::abs(evaluate_dft(left, f, kSampleRate));
            const double db_l = 20.0 * std::log10((mag_l > 1e-15) ? mag_l : 1e-15);
            EXPECT_NEAR(db_l, expected_db, 0.02) << "5-band mismatch at f=" << f;
        }
    }

    // Apply smaller 2-band preset and verify bands 2..4 are disabled (no stale boost/cut).
    const std::string two_band_txt =
        "Preamp: -1.0 dB\n"
        "Filter 1: ON PK Fc 250 Hz Gain 3.0 dB Q 1.0\n"
        "Filter 2: ON PK Fc 4000 Hz Gain -2.0 dB Q 1.5\n";

    const auto res2 = auralyze::parse_autoeq_text(two_band_txt);
    ASSERT_TRUE(res2.ok);
    ASSERT_EQ(res2.preset.band_count, 2u);

    eq.reset();
    ASSERT_TRUE(auralyze::apply_autoeq_preset(eq, res2.preset, true));

    {
        std::vector<double> left(kIrLength, 0.0);
        std::vector<double> right(kIrLength, 0.0);
        left[0] = 1.0;
        right[0] = 1.0;
        double* ptrs[2]{left.data(), right.data()};
        eq.process(auralyze::AudioBufferView<double>(ptrs, 2, kIrLength));

        const std::span<const auralyze::EqBandConfig> band_span(
            res2.preset.bands.data(), res2.preset.band_count);

        for (const double f : freqs)
        {
            const double expected_db = auralyze::ParametricEq::evaluate_magnitude_db(
                kSampleRate, res2.preset.preamp_db, band_span, f);
            const double mag_l = std::abs(evaluate_dft(left, f, kSampleRate));
            const double db_l = 20.0 * std::log10((mag_l > 1e-15) ? mag_l : 1e-15);
            EXPECT_NEAR(db_l, expected_db, 0.02) << "2-band mismatch at f=" << f;
        }
    }
}

} // namespace
