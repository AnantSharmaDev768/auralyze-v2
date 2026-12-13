#include "auralyze/auralyze_c_api.h"
#include "shared_ipc.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace
{

std::string make_unique_shm_name(const char* tag)
{
    const auto ticks = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return std::string("Local\\AuralyzeTest_") + tag + "_" + std::to_string(ticks);
}

} // namespace

TEST(IpcBridgeTest, SharedControlChannelSeqlockRoundTripAndTelemetry)
{
    const std::string shm_name = make_unique_shm_name("RoundTrip");

    auralyze::ipc::SharedControlChannel studio;
    auralyze::ipc::SharedControlChannel bridge;
    ASSERT_TRUE(studio.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(bridge.open_or_create(shm_name.c_str()));
    EXPECT_TRUE(studio.is_open());
    EXPECT_TRUE(bridge.is_open());

    // Nothing published yet
    auralyze::ipc::ControlPayload rx{};
    std::uint64_t last_seq = 0;
    EXPECT_FALSE(bridge.poll_control(last_seq, rx));

    auralyze::ipc::ControlPayload tx{};
    tx.master_bypass = 0;
    tx.loudness_match_bypass = 1;
    tx.crossfeed_mode = 2;
    tx.limiter_ceiling_db = -1.2;
    tx.limiter_release_ms = 65.0;
    tx.personal_preamp_db = -2.5;
    tx.personal_band_count = 2;

    tx.personal_bands[0].enabled = 1;
    tx.personal_bands[0].filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_LOW_SHELF);
    tx.personal_bands[0].freq_hz = 85.0;
    tx.personal_bands[0].q = 0.71;
    tx.personal_bands[0].gain_db = 3.0;

    tx.personal_bands[1].enabled = 1;
    tx.personal_bands[1].filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_BELL);
    tx.personal_bands[1].freq_hz = 2500.0;
    tx.personal_bands[1].q = 1.25;
    tx.personal_bands[1].gain_db = -1.5;

    constexpr const char kAutoEq[] =
        "Preamp: -2.0 dB\n"
        "Filter 1: ON PK Fc 120 Hz Gain 2.0 dB Q 0.80\n";
    tx.autoeq_text_len = static_cast<std::uint32_t>(sizeof(kAutoEq) - 1);
    std::memcpy(tx.autoeq_text, kAutoEq, sizeof(kAutoEq));

    studio.publish_control(tx);

    ASSERT_TRUE(bridge.poll_control(last_seq, rx));
    EXPECT_NE(last_seq, 0u);
    EXPECT_EQ(rx.master_bypass, 0u);
    EXPECT_EQ(rx.loudness_match_bypass, 1u);
    EXPECT_EQ(rx.crossfeed_mode, 2u);
    EXPECT_DOUBLE_EQ(rx.limiter_ceiling_db, -1.2);
    EXPECT_DOUBLE_EQ(rx.limiter_release_ms, 65.0);
    EXPECT_DOUBLE_EQ(rx.personal_preamp_db, -2.5);
    EXPECT_EQ(rx.personal_band_count, 2u);
    EXPECT_EQ(rx.personal_bands[0].enabled, 1u);
    EXPECT_DOUBLE_EQ(rx.personal_bands[0].freq_hz, 85.0);
    EXPECT_DOUBLE_EQ(rx.personal_bands[1].gain_db, -1.5);
    EXPECT_EQ(rx.autoeq_text_len, tx.autoeq_text_len);
    EXPECT_STREQ(rx.autoeq_text, kAutoEq);

    // Polling again without a new publish returns false
    EXPECT_FALSE(bridge.poll_control(last_seq, rx));

    auralyze::ipc::TelemetrySnapshot snap_tx{};
    snap_tx.bridge_active = 1;
    snap_tx.sample_rate = 48000;
    snap_tx.input_peak_dbfs = -3.25;
    snap_tx.output_peak_dbfs = -1.20;
    snap_tx.limiter_gr_db = -2.40;
    snap_tx.dry_rms_dbfs = -14.5;
    snap_tx.wet_rms_dbfs = -14.4;
    snap_tx.ab_match_gain_db = -0.10;
    bridge.publish_telemetry(snap_tx);

    auralyze::ipc::TelemetrySnapshot snap_rx{};
    ASSERT_TRUE(studio.read_telemetry(snap_rx));
    EXPECT_EQ(snap_rx.bridge_active, 1u);
    EXPECT_EQ(snap_rx.sample_rate, 48000u);
    EXPECT_DOUBLE_EQ(snap_rx.input_peak_dbfs, -3.25);
    EXPECT_DOUBLE_EQ(snap_rx.output_peak_dbfs, -1.20);
    EXPECT_DOUBLE_EQ(snap_rx.limiter_gr_db, -2.40);
    EXPECT_DOUBLE_EQ(snap_rx.dry_rms_dbfs, -14.5);
    EXPECT_DOUBLE_EQ(snap_rx.wet_rms_dbfs, -14.4);
    EXPECT_DOUBLE_EQ(snap_rx.ab_match_gain_db, -0.10);
}

TEST(IpcBridgeTest, SyncPayloadIntoC11HandleProcessesAudioWithinCeiling)
{
    const std::string shm_name = make_unique_shm_name("C11Handle");

    auralyze::ipc::SharedControlChannel studio;
    auralyze::ipc::SharedControlChannel bridge;
    ASSERT_TRUE(studio.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(bridge.open_or_create(shm_name.c_str()));

    auralyze::ipc::ControlPayload tx{};
    tx.master_bypass = 0;
    tx.loudness_match_bypass = 0;
    tx.crossfeed_mode = 1; // Subtle
    tx.limiter_ceiling_db = -1.0;
    tx.limiter_release_ms = 50.0;
    tx.personal_preamp_db = 0.0;
    tx.personal_band_count = 1;
    tx.personal_bands[0].enabled = 1;
    tx.personal_bands[0].filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_BELL);
    tx.personal_bands[0].freq_hz = 1000.0;
    tx.personal_bands[0].q = 1.0;
    tx.personal_bands[0].gain_db = 2.0;

    constexpr const char kAutoEq[] =
        "Preamp: -1.5 dB\n"
        "Filter 1: ON PK Fc 150 Hz Gain 1.5 dB Q 0.71\n";
    tx.autoeq_text_len = static_cast<std::uint32_t>(sizeof(kAutoEq) - 1);
    std::memcpy(tx.autoeq_text, kAutoEq, sizeof(kAutoEq));

    studio.publish_control(tx);

    auralyze::ipc::ControlPayload rx{};
    std::uint64_t seq = 0;
    ASSERT_TRUE(bridge.poll_control(seq, rx));

    AuralyzeHandle* handle = auralyze_create();
    ASSERT_NE(handle, nullptr);
    ASSERT_EQ(auralyze_prepare(handle, 48000.0, 2, 1.5), AURALYZE_OK);

    auralyze::ipc::apply_payload_to_c_handle(handle, rx, true, true);

    constexpr std::size_t kFrames = 1024;
    constexpr double kTwoPi = 6.28318530717958647692;
    constexpr double kHotAmp = 1.9952623149688795; // +6.0 dBFS
    constexpr float kCeilingLin = 0.8913f;

    std::array<float, kFrames * 2> interleaved{};
    for (std::size_t n = 0; n < kFrames; ++n)
    {
        const double phase = kTwoPi * 997.0 * static_cast<double>(n) / 48000.0;
        interleaved[n * 2 + 0] = static_cast<float>(kHotAmp * std::sin(phase));
        interleaved[n * 2 + 1] = static_cast<float>(kHotAmp * std::sin(phase + 0.3));
    }

    ASSERT_EQ(auralyze_process_f32_interleaved(handle, interleaved.data(), 2, kFrames),
              AURALYZE_OK);

    for (float s : interleaved)
    {
        ASSERT_TRUE(std::isfinite(s));
        EXPECT_LE(std::fabs(s), kCeilingLin);
    }

    AuralyzeTelemetry tel{};
    ASSERT_EQ(auralyze_get_telemetry(handle, &tel), AURALYZE_OK);
    EXPECT_TRUE(std::isfinite(tel.input_peak_dbfs));
    EXPECT_TRUE(std::isfinite(tel.output_peak_dbfs));
    EXPECT_GT(tel.input_peak_dbfs, 5.0);
    EXPECT_LE(tel.output_peak_dbfs, -0.99);
    EXPECT_LT(tel.limiter_gr_db, -1.0);

    auralyze_destroy(handle);
}

TEST(IpcBridgeTest, AudioRingStreamsMonoSamplesAcrossWrapAround)
{
    const std::string shm_name = make_unique_shm_name("AudioRing");

    auralyze::ipc::SharedControlChannel bridge;
    auralyze::ipc::SharedControlChannel studio;
    ASSERT_TRUE(bridge.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(studio.open_or_create(shm_name.c_str()));

    constexpr std::size_t kTotalSamples = 12000;
    constexpr std::size_t kChunkSize = 256;
    static_assert(kTotalSamples > auralyze::ipc::kIpcAudioRingSize);

    std::vector<float> expected(kTotalSamples, 0.0f);
    for (std::size_t i = 0; i < kTotalSamples; ++i)
    {
        expected[i] = static_cast<float>(std::sin(0.017 * static_cast<double>(i)) * 0.75) +
                      static_cast<float>(i % 97) * 0.001f;
    }

    std::vector<float> received;
    received.reserve(kTotalSamples);
    std::array<float, kChunkSize> read_buf{};
    std::uint64_t read_pos = 0;

    std::size_t offset = 0;
    while (offset < kTotalSamples)
    {
        const std::size_t chunk = std::min(kChunkSize, kTotalSamples - offset);
        bridge.publish_mono_audio(expected.data() + offset, chunk);
        offset += chunk;

        const std::size_t n = studio.read_mono_audio(read_pos, read_buf.data(), read_buf.size());
        ASSERT_EQ(n, chunk);
        received.insert(received.end(), read_buf.begin(), read_buf.begin() + static_cast<std::ptrdiff_t>(n));
    }

    EXPECT_EQ(studio.read_mono_audio(read_pos, read_buf.data(), read_buf.size()), 0u);
    ASSERT_EQ(received.size(), expected.size());
    for (std::size_t i = 0; i < kTotalSamples; ++i)
    {
        EXPECT_EQ(received[i], expected[i]) << "Mismatch at sample index " << i;
    }
}
