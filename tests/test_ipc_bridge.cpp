#include "auralyze/auralyze_c_api.h"
#include "shared_ipc.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace
{

std::string make_unique_shm_name(const char* tag)
{
    const auto ticks = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return std::string("Local\\AuralyzeTest_") + tag + "_" + std::to_string(ticks);
}

void fill_deterministic_payload(auralyze::ipc::ControlPayload& tx, std::uint64_t seq)
{
    tx.sequence = seq;
    tx.master_bypass = static_cast<std::uint8_t>(seq & 1u);
    tx.loudness_match_bypass = static_cast<std::uint8_t>((seq >> 1) & 1u);
    tx.crossfeed_mode = static_cast<std::uint8_t>(seq % 4u);
    tx.limiter_ceiling_db = -0.1 - 0.1 * static_cast<double>(seq % 100u);
    tx.limiter_release_ms = 10.0 + static_cast<double>(seq % 490u);
    tx.personal_preamp_db = -6.0 + 0.05 * static_cast<double>(seq % 200u);
    tx.personal_band_count = static_cast<std::uint32_t>(auralyze::ipc::kIpcMaxPersonalBands);

    for (std::size_t b = 0; b < auralyze::ipc::kIpcMaxPersonalBands; ++b)
    {
        tx.personal_bands[b].enabled = static_cast<std::uint8_t>((seq + b) & 1u);
        tx.personal_bands[b].filter_type = static_cast<std::uint8_t>(1u + ((seq + b) % 7u));
        tx.personal_bands[b].freq_hz = 40.0 * static_cast<double>(b + 1) +
                                       static_cast<double>(seq % 500u);
        tx.personal_bands[b].q = 0.5 + 0.01 * static_cast<double>((seq + b) % 100u);
        tx.personal_bands[b].gain_db = -12.0 + 0.1 * static_cast<double>((seq + b * 7u) % 240u);
    }

    const int dummy_len = static_cast<int>(seq % 10u);
    tx.autoeq_preamp_db = -3.0 + 0.02 * static_cast<double>(seq % 150u);
    tx.autoeq_band_count = static_cast<std::uint32_t>(1u + dummy_len);
    for (std::size_t b = 0; b < tx.autoeq_band_count; ++b)
    {
        tx.autoeq_bands[b].enabled = 1u;
        tx.autoeq_bands[b].filter_type = static_cast<std::uint8_t>(1u + ((seq + b) % 3u));
        tx.autoeq_bands[b].freq_hz = 60.0 * static_cast<double>(b + 1) +
                                     static_cast<double>(seq % 200u);
        tx.autoeq_bands[b].q = 0.71 + 0.05 * static_cast<double>(b);
        tx.autoeq_bands[b].gain_db = -6.0 + 0.25 * static_cast<double>((seq + b) % 48u);
    }
}

void verify_deterministic_payload(const auralyze::ipc::ControlPayload& rx)
{
    auralyze::ipc::ControlPayload expected{};
    fill_deterministic_payload(expected, rx.sequence);

    ASSERT_EQ(rx.master_bypass, expected.master_bypass);
    ASSERT_EQ(rx.loudness_match_bypass, expected.loudness_match_bypass);
    ASSERT_EQ(rx.crossfeed_mode, expected.crossfeed_mode);
    ASSERT_DOUBLE_EQ(rx.limiter_ceiling_db, expected.limiter_ceiling_db);
    ASSERT_DOUBLE_EQ(rx.limiter_release_ms, expected.limiter_release_ms);
    ASSERT_DOUBLE_EQ(rx.personal_preamp_db, expected.personal_preamp_db);
    ASSERT_EQ(rx.personal_band_count, expected.personal_band_count);

    for (std::size_t b = 0; b < auralyze::ipc::kIpcMaxPersonalBands; ++b)
    {
        ASSERT_EQ(rx.personal_bands[b].enabled, expected.personal_bands[b].enabled);
        ASSERT_EQ(rx.personal_bands[b].filter_type, expected.personal_bands[b].filter_type);
        ASSERT_DOUBLE_EQ(rx.personal_bands[b].freq_hz, expected.personal_bands[b].freq_hz);
        ASSERT_DOUBLE_EQ(rx.personal_bands[b].q, expected.personal_bands[b].q);
        ASSERT_DOUBLE_EQ(rx.personal_bands[b].gain_db, expected.personal_bands[b].gain_db);
    }

    ASSERT_DOUBLE_EQ(rx.autoeq_preamp_db, expected.autoeq_preamp_db);
    ASSERT_EQ(rx.autoeq_band_count, expected.autoeq_band_count);
    for (std::size_t b = 0; b < rx.autoeq_band_count; ++b)
    {
        ASSERT_EQ(rx.autoeq_bands[b].enabled, expected.autoeq_bands[b].enabled);
        ASSERT_EQ(rx.autoeq_bands[b].filter_type, expected.autoeq_bands[b].filter_type);
        ASSERT_DOUBLE_EQ(rx.autoeq_bands[b].freq_hz, expected.autoeq_bands[b].freq_hz);
        ASSERT_DOUBLE_EQ(rx.autoeq_bands[b].q, expected.autoeq_bands[b].q);
        ASSERT_DOUBLE_EQ(rx.autoeq_bands[b].gain_db, expected.autoeq_bands[b].gain_db);
    }
}

} // namespace

TEST(IpcBridgeTest, SharedControlChannelTripleBufferRoundTripAndTelemetry)
{
    const std::string shm_name = make_unique_shm_name("RoundTrip");
    const std::string mutex_name = make_unique_shm_name("RoundTripMutex");

    auralyze::ipc::SharedControlChannel studio;
    auralyze::ipc::SharedControlChannel bridge;
    ASSERT_TRUE(studio.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(bridge.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(studio.acquire_writer_lock(mutex_name.c_str()));
    EXPECT_TRUE(studio.is_open());
    EXPECT_TRUE(bridge.is_open());

    // Nothing published yet
    auralyze::ipc::ControlPayload rx{};
    EXPECT_FALSE(bridge.poll_control(rx));
    EXPECT_FALSE(bridge.read_latest_control(rx));
    auralyze::ipc::TelemetrySnapshot empty_snap{};
    EXPECT_FALSE(studio.read_telemetry(empty_snap));

    auralyze::ipc::ControlPayload tx{};
    tx.sequence = 42u;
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

    tx.autoeq_preamp_db = -2.0;
    tx.autoeq_band_count = 1;
    tx.autoeq_bands[0].enabled = 1;
    tx.autoeq_bands[0].filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_BELL);
    tx.autoeq_bands[0].freq_hz = 120.0;
    tx.autoeq_bands[0].q = 0.80;
    tx.autoeq_bands[0].gain_db = 2.0;

    studio.publish_control(tx);

    ASSERT_TRUE(bridge.poll_control(rx));
    EXPECT_EQ(rx.sequence, 42u);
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
    EXPECT_DOUBLE_EQ(rx.autoeq_preamp_db, -2.0);
    EXPECT_EQ(rx.autoeq_band_count, 1u);
    EXPECT_DOUBLE_EQ(rx.autoeq_bands[0].freq_hz, 120.0);

    // Polling again without a new publish returns false, while read_latest_control retains state
    EXPECT_FALSE(bridge.poll_control(rx));
    auralyze::ipc::ControlPayload latest_rx{};
    ASSERT_TRUE(bridge.read_latest_control(latest_rx));
    EXPECT_EQ(latest_rx.sequence, 42u);
    EXPECT_EQ(latest_rx.autoeq_band_count, 1u);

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

    // Multiple reads on UI side remain consistent
    auralyze::ipc::TelemetrySnapshot snap_rx2{};
    ASSERT_TRUE(studio.read_telemetry(snap_rx2));
    EXPECT_EQ(snap_rx2.bridge_active, 1u);
    EXPECT_DOUBLE_EQ(snap_rx2.output_peak_dbfs, -1.20);
}

TEST(IpcBridgeTest, SyncPayloadIntoC11HandleProcessesAudioWithinCeiling)
{
    const std::string shm_name = make_unique_shm_name("C11Handle");

    auralyze::ipc::SharedControlChannel studio;
    auralyze::ipc::SharedControlChannel bridge;
    ASSERT_TRUE(studio.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(bridge.open_or_create(shm_name.c_str()));

    auralyze::ipc::ControlPayload tx{};
    tx.sequence = 1u;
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

    tx.autoeq_preamp_db = -1.5;
    tx.autoeq_band_count = 1;
    tx.autoeq_bands[0].enabled = 1;
    tx.autoeq_bands[0].filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_BELL);
    tx.autoeq_bands[0].freq_hz = 150.0;
    tx.autoeq_bands[0].q = 0.71;
    tx.autoeq_bands[0].gain_db = 1.5;

    studio.publish_control(tx);

    auralyze::ipc::ControlPayload rx{};
    ASSERT_TRUE(bridge.poll_control(rx));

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
    const std::string mutex_name = make_unique_shm_name("AudioRingMutex");

    auralyze::ipc::SharedControlChannel bridge;
    auralyze::ipc::SharedControlChannel studio;
    ASSERT_TRUE(bridge.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(studio.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(studio.acquire_writer_lock(mutex_name.c_str()));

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

    std::size_t offset = 0;
    while (offset < kTotalSamples)
    {
        const std::size_t chunk = std::min(kChunkSize, kTotalSamples - offset);
        ASSERT_TRUE(bridge.publish_mono_audio(expected.data() + offset, chunk));
        offset += chunk;

        const std::size_t n = studio.read_mono_audio(read_buf.data(), read_buf.size());
        ASSERT_EQ(n, chunk);
        received.insert(received.end(), read_buf.begin(), read_buf.begin() + static_cast<std::ptrdiff_t>(n));
    }

    EXPECT_EQ(studio.read_mono_audio(read_buf.data(), read_buf.size()), 0u);
    ASSERT_EQ(received.size(), expected.size());
    for (std::size_t i = 0; i < kTotalSamples; ++i)
    {
        EXPECT_EQ(received[i], expected[i]) << "Mismatch at sample index " << i;
    }
}

TEST(IpcBridgeTest, TripleBufferConcurrentStressZeroTearing)
{
    const std::string shm_name = make_unique_shm_name("TripleStress");

    auralyze::ipc::SharedControlChannel studio;
    auralyze::ipc::SharedControlChannel bridge;
    ASSERT_TRUE(studio.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(bridge.open_or_create(shm_name.c_str()));

    constexpr std::uint64_t kNumPublishes = 50000;
    std::atomic<bool> start{false};
    std::atomic<bool> writer_done{false};

    std::thread writer([&]() {
        while (!start.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
        auralyze::ipc::ControlPayload tx{};
        for (std::uint64_t seq = 1; seq <= kNumPublishes; ++seq)
        {
            fill_deterministic_payload(tx, seq);
            studio.publish_control(tx);
        }
        writer_done.store(true, std::memory_order_release);
    });

    std::uint64_t prev_seq = 0;
    std::uint64_t consumed_count = 0;
    auralyze::ipc::ControlPayload rx{};

    start.store(true, std::memory_order_release);

    while (!writer_done.load(std::memory_order_acquire))
    {
        if (bridge.poll_control(rx))
        {
            ASSERT_GE(rx.sequence, prev_seq);
            ASSERT_GT(rx.sequence, 0u);
            verify_deterministic_payload(rx);
            prev_seq = rx.sequence;
            ++consumed_count;
        }
    }

    // Drain any final snapshot published right before writer_done
    while (bridge.poll_control(rx))
    {
        ASSERT_GE(rx.sequence, prev_seq);
        verify_deterministic_payload(rx);
        prev_seq = rx.sequence;
        ++consumed_count;
    }

    writer.join();

    EXPECT_GT(consumed_count, 0u);
    EXPECT_EQ(prev_seq, kNumPublishes);

    auralyze::ipc::ControlPayload final_latest{};
    ASSERT_TRUE(bridge.read_latest_control(final_latest));
    EXPECT_EQ(final_latest.sequence, kNumPublishes);
    verify_deterministic_payload(final_latest);
}

TEST(IpcBridgeTest, SanitizePayloadRejectsNanInfAndExtremeValues)
{
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double pinf = std::numeric_limits<double>::infinity();
    const double ninf = -std::numeric_limits<double>::infinity();

    auralyze::ipc::ControlPayload p{};
    p.master_bypass = 99u;
    p.loudness_match_bypass = 42u;
    p.crossfeed_mode = 255u;
    p.limiter_ceiling_db = pinf;
    p.limiter_release_ms = qnan;
    p.personal_preamp_db = ninf;
    p.personal_band_count = 999u;

    p.personal_bands[0].enabled = 7u;
    p.personal_bands[0].filter_type = 200u;
    p.personal_bands[0].freq_hz = qnan;
    p.personal_bands[0].q = pinf;
    p.personal_bands[0].gain_db = ninf;

    p.personal_bands[1].freq_hz = 1.0;       // below 20 Hz
    p.personal_bands[1].q = 0.001;           // below 0.1
    p.personal_bands[1].gain_db = 999.0;     // above +24 dB

    p.personal_bands[2].freq_hz = 999999.0;  // above 20 kHz
    p.personal_bands[2].q = 999.0;           // above 20.0
    p.personal_bands[2].gain_db = -999.0;    // below -24 dB

    p.autoeq_preamp_db = qnan;
    p.autoeq_band_count = 999u;
    p.autoeq_bands[0].freq_hz = pinf;
    p.autoeq_bands[0].q = ninf;
    p.autoeq_bands[0].gain_db = qnan;

    auralyze::ipc::sanitize_control_payload(p);

    EXPECT_EQ(p.master_bypass, 1u);
    EXPECT_EQ(p.loudness_match_bypass, 1u);
    EXPECT_EQ(p.crossfeed_mode, static_cast<std::uint8_t>(AURALYZE_CROSSFEED_OFF));
    EXPECT_DOUBLE_EQ(p.limiter_ceiling_db, -0.3);
    EXPECT_DOUBLE_EQ(p.limiter_release_ms, 50.0);
    EXPECT_DOUBLE_EQ(p.personal_preamp_db, 0.0);
    EXPECT_EQ(p.personal_band_count, static_cast<std::uint32_t>(auralyze::ipc::kIpcMaxPersonalBands));

    EXPECT_EQ(p.personal_bands[0].enabled, 1u);
    EXPECT_EQ(p.personal_bands[0].filter_type, static_cast<std::uint8_t>(AURALYZE_FILTER_BELL));
    EXPECT_DOUBLE_EQ(p.personal_bands[0].freq_hz, 1000.0);
    EXPECT_DOUBLE_EQ(p.personal_bands[0].q, 0.7071067811865476);
    EXPECT_DOUBLE_EQ(p.personal_bands[0].gain_db, 0.0);

    EXPECT_DOUBLE_EQ(p.personal_bands[1].freq_hz, 20.0);
    EXPECT_DOUBLE_EQ(p.personal_bands[1].q, 0.1);
    EXPECT_DOUBLE_EQ(p.personal_bands[1].gain_db, 24.0);

    EXPECT_DOUBLE_EQ(p.personal_bands[2].freq_hz, 20000.0);
    EXPECT_DOUBLE_EQ(p.personal_bands[2].q, 20.0);
    EXPECT_DOUBLE_EQ(p.personal_bands[2].gain_db, -24.0);

    EXPECT_DOUBLE_EQ(p.autoeq_preamp_db, 0.0);
    EXPECT_EQ(p.autoeq_band_count, static_cast<std::uint32_t>(auralyze::ipc::kIpcMaxAutoEqBands));
    EXPECT_DOUBLE_EQ(p.autoeq_bands[0].freq_hz, 1000.0);
    EXPECT_DOUBLE_EQ(p.autoeq_bands[0].q, 0.7071067811865476);
    EXPECT_DOUBLE_EQ(p.autoeq_bands[0].gain_db, 0.0);

    // Finite extreme values for ceiling/release/preamp
    p.limiter_ceiling_db = 6.0;
    p.limiter_release_ms = 5000.0;
    p.personal_preamp_db = 50.0;
    auralyze::ipc::sanitize_control_payload(p);
    EXPECT_DOUBLE_EQ(p.limiter_ceiling_db, -0.1);
    EXPECT_DOUBLE_EQ(p.limiter_release_ms, 500.0);
    EXPECT_DOUBLE_EQ(p.personal_preamp_db, 12.0);

    p.limiter_ceiling_db = -60.0;
    p.limiter_release_ms = 0.5;
    p.personal_preamp_db = -60.0;
    auralyze::ipc::sanitize_control_payload(p);
    EXPECT_DOUBLE_EQ(p.limiter_ceiling_db, -12.0);
    EXPECT_DOUBLE_EQ(p.limiter_release_ms, 5.0);
    EXPECT_DOUBLE_EQ(p.personal_preamp_db, -24.0);

    // Single-writer mutex exclusion check (Win32 mutexes are recursive on the same thread,
    // so acquire from a second thread to verify cross-thread / cross-process exclusion).
    const std::string writer_mutex = make_unique_shm_name("WriterLock");
    auralyze::ipc::SharedControlChannel w1;
    auralyze::ipc::SharedControlChannel w2;
    EXPECT_TRUE(w1.acquire_writer_lock(writer_mutex.c_str()));
    EXPECT_TRUE(w1.is_writer());

    bool w2_acquired_while_held = true;
    bool w2_is_writer_while_held = true;
    std::thread contender([&]() {
        w2_acquired_while_held = w2.acquire_writer_lock(writer_mutex.c_str());
        w2_is_writer_while_held = w2.is_writer();
    });
    contender.join();
    EXPECT_FALSE(w2_acquired_while_held);
    EXPECT_FALSE(w2_is_writer_while_held);

    w1.release_writer_lock();
    EXPECT_FALSE(w1.is_writer());

    bool w2_acquired_after_release = false;
    std::thread contender2([&]() {
        w2_acquired_after_release = w2.acquire_writer_lock(writer_mutex.c_str());
        w2.release_writer_lock();
    });
    contender2.join();
    EXPECT_TRUE(w2_acquired_after_release);
}

TEST(IpcBridgeTest, SanitizeOutputClampsNanInfAndHardCeiling)
{
    // Clean in-range buffer returns false and stays unmodified
    std::array<float, 4> clean{-0.5f, 0.25f, -0.99f, 0.99f};
    EXPECT_FALSE(auralyze::ipc::sanitize_output_block(clean.data(), 2, 2));
    EXPECT_FLOAT_EQ(clean[0], -0.5f);
    EXPECT_FLOAT_EQ(clean[1], 0.25f);
    EXPECT_FLOAT_EQ(clean[2], -0.99f);
    EXPECT_FLOAT_EQ(clean[3], 0.99f);

    // Over-range finite values clamp to [-1, 1] without triggering non-finite reset
    std::array<float, 4> hot{-3.5f, 2.25f, -1.01f, 1.01f};
    EXPECT_FALSE(auralyze::ipc::sanitize_output_block(hot.data(), 2, 2));
    EXPECT_FLOAT_EQ(hot[0], -1.0f);
    EXPECT_FLOAT_EQ(hot[1], 1.0f);
    EXPECT_FLOAT_EQ(hot[2], -1.0f);
    EXPECT_FLOAT_EQ(hot[3], 1.0f);

    // Non-finite samples become 0.0f and return true
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();
    std::array<float, 6> bad{qnan, pinf, ninf, 4.0f, -4.0f, 0.3f};
    EXPECT_TRUE(auralyze::ipc::sanitize_output_block(bad.data(), 3, 2));
    EXPECT_FLOAT_EQ(bad[0], 0.0f);
    EXPECT_FLOAT_EQ(bad[1], 0.0f);
    EXPECT_FLOAT_EQ(bad[2], 0.0f);
    EXPECT_FLOAT_EQ(bad[3], 1.0f);
    EXPECT_FLOAT_EQ(bad[4], -1.0f);
    EXPECT_FLOAT_EQ(bad[5], 0.3f);

    EXPECT_FALSE(auralyze::ipc::sanitize_output_block(nullptr, 4, 2));
}

// === Phase A Test-First Regression Tests ===

TEST(IpcBridgeTest, NonWriterInstanceCannotConsumeTelemetryOrAudio)
{
    const std::string shm_name = make_unique_shm_name("SingleConsumer");
    const std::string mutex_name = make_unique_shm_name("SingleConsumerMutex");

    auralyze::ipc::SharedControlChannel bridge;
    auralyze::ipc::SharedControlChannel writer_studio;
    auralyze::ipc::SharedControlChannel readonly_studio;

    ASSERT_TRUE(bridge.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(writer_studio.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(readonly_studio.open_or_create(shm_name.c_str()));

    ASSERT_TRUE(writer_studio.acquire_writer_lock(mutex_name.c_str()));
    bool ro_acquired = true;
    std::thread t([&]() { ro_acquired = readonly_studio.acquire_writer_lock(mutex_name.c_str()); });
    t.join();
    ASSERT_FALSE(ro_acquired);

    auralyze::ipc::TelemetrySnapshot snap{};
    snap.bridge_active = 1;
    snap.sample_rate = 48000;
    snap.output_peak_dbfs = -3.0;
    bridge.publish_telemetry(snap);

    std::array<float, 64> tone{};
    tone.fill(0.25f);
    ASSERT_TRUE(bridge.publish_mono_audio(tone.data(), tone.size()));

    // Non-writer Studio can check non-mutating live flag, but MUST NOT consume telemetry or audio ring
    EXPECT_TRUE(readonly_studio.is_bridge_live());
    auralyze::ipc::TelemetrySnapshot ro_snap{};
    EXPECT_FALSE(readonly_studio.read_telemetry(ro_snap));

    std::array<float, 64> ro_audio{};
    EXPECT_EQ(readonly_studio.read_mono_audio(ro_audio.data(), ro_audio.size()), 0u);

    // Writer Studio MUST still consume intact telemetry and audio
    auralyze::ipc::TelemetrySnapshot wr_snap{};
    ASSERT_TRUE(writer_studio.read_telemetry(wr_snap));
    EXPECT_DOUBLE_EQ(wr_snap.output_peak_dbfs, -3.0);

    std::array<float, 64> wr_audio{};
    EXPECT_EQ(writer_studio.read_mono_audio(wr_audio.data(), wr_audio.size()), 64u);
    EXPECT_FLOAT_EQ(wr_audio[0], 0.25f);
}

TEST(IpcBridgeTest, AudioRingDropsIncomingBlockWhenFullWithoutOverwritingUnread)
{
    const std::string shm_name = make_unique_shm_name("DropOnFull");
    const std::string mutex_name = make_unique_shm_name("DropOnFullMutex");

    auralyze::ipc::SharedControlChannel bridge;
    auralyze::ipc::SharedControlChannel studio;
    ASSERT_TRUE(bridge.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(studio.open_or_create(shm_name.c_str()));
    ASSERT_TRUE(studio.acquire_writer_lock(mutex_name.c_str()));

    std::vector<float> full_block(auralyze::ipc::kIpcAudioRingSize, 0.5f);
    ASSERT_TRUE(bridge.publish_mono_audio(full_block.data(), full_block.size()));

    // Ring is full: this block MUST be dropped, NOT overwrite unread 0.5f samples
    std::array<float, 128> overflow_block{};
    overflow_block.fill(-0.9f);
    EXPECT_FALSE(bridge.publish_mono_audio(overflow_block.data(), overflow_block.size()));
    EXPECT_EQ(bridge.dropped_audio_blocks(), 1u);

    std::vector<float> out(auralyze::ipc::kIpcAudioRingSize, 0.0f);
    const std::size_t n = studio.read_mono_audio(out.data(), out.size());
    ASSERT_EQ(n, auralyze::ipc::kIpcAudioRingSize);
    EXPECT_FLOAT_EQ(out[0], 0.5f) << "Unread sample was overwritten when ring was full!";
    EXPECT_FLOAT_EQ(out.back(), 0.5f) << "Unread tail sample was overwritten!";
}

TEST(IpcBridgeTest, TripleBufferCrashBetweenExchangeAndIndexStoreNeverAliases)
{
    auralyze::ipc::TripleBuffer<std::uint64_t> tb{};
    tb.init();

    // Atomic publish updates (ready, dirty, writer) in a single instruction.
    tb.publish(111u);

    // Simulate writer reattaching immediately after crash (and even after consumer reads):
    const std::uint32_t w_before = tb.recover_writer();
    EXPECT_NE(w_before, tb.ready_slot());
    EXPECT_NE(w_before, tb.reader_slot());

    std::uint64_t rx = 0;
    ASSERT_TRUE(tb.consume(rx));
    EXPECT_EQ(rx, 111u);

    const std::uint32_t w_after = tb.recover_writer();
    EXPECT_NE(w_after, tb.ready_slot());
    EXPECT_NE(w_after, tb.reader_slot());
}

TEST(IpcBridgeTest, AutoEqLoadThenClearResetsToFlatUnityResponse)
{
    AuralyzeHandle* handle = auralyze_create();
    ASSERT_NE(handle, nullptr);
    ASSERT_EQ(auralyze_prepare(handle, 48000.0, 2, 0.0), AURALYZE_OK);

    // Load a strong AutoEQ boost/preamp via POD payload (zero string parsing).
    auralyze::ipc::ControlPayload loaded{};
    loaded.autoeq_preamp_db = -3.0;
    loaded.autoeq_band_count = 1;
    loaded.autoeq_bands[0].enabled = 1;
    loaded.autoeq_bands[0].filter_type = static_cast<std::uint8_t>(AURALYZE_FILTER_BELL);
    loaded.autoeq_bands[0].freq_hz = 1000.0;
    loaded.autoeq_bands[0].q = 1.0;
    loaded.autoeq_bands[0].gain_db = 9.0; // Net +6 dB @ 1 kHz
    loaded.limiter_ceiling_db = -0.1;
    loaded.limiter_release_ms = 50.0;

    auralyze::ipc::apply_payload_to_c_handle(handle, loaded, true, true);

    constexpr double kSr = 48000.0;
    constexpr double kTwoPi = 6.28318530717958647692;
    constexpr float kInAmp = 0.1f; // -20 dBFS, well below limiter ceiling
    auto measure_1k_gain_db = [&]() -> double {
        constexpr std::size_t kFrames = 4800; // 100 ms
        std::vector<float> buf(kFrames * 2, 0.0f);
        for (std::size_t n = 0; n < kFrames; ++n)
        {
            const float s = kInAmp * static_cast<float>(std::sin(kTwoPi * 1000.0 * static_cast<double>(n) / kSr));
            buf[n * 2 + 0] = s;
            buf[n * 2 + 1] = s;
        }
        EXPECT_EQ(auralyze_process_f32_interleaved(handle, buf.data(), 2, kFrames), AURALYZE_OK);
        double peak = 0.0;
        for (std::size_t n = kFrames / 2; n < kFrames; ++n)
        {
            peak = std::max(peak, static_cast<double>(std::fabs(buf[n * 2])));
        }
        return 20.0 * std::log10(peak / static_cast<double>(kInAmp));
    };

    const double boosted_db = measure_1k_gain_db();
    EXPECT_NEAR(boosted_db, 6.0, 0.2);

    // Clear AutoEQ (0 bands, 0.0 dB preamp) -> must reset to flat unity response.
    auralyze::ipc::ControlPayload cleared = loaded;
    cleared.autoeq_preamp_db = 0.0;
    cleared.autoeq_band_count = 0;
    std::memset(cleared.autoeq_bands, 0, sizeof(cleared.autoeq_bands));

    ASSERT_NE(auralyze::ipc::compute_autoeq_hash(cleared),
              auralyze::ipc::compute_autoeq_hash(loaded));

    auralyze::ipc::apply_payload_to_c_handle(handle, cleared, true, true);
    ASSERT_EQ(auralyze_reset(handle), AURALYZE_OK);

    const double flat_db = measure_1k_gain_db();
    EXPECT_NEAR(flat_db, 0.0, 0.05);

    auralyze_destroy(handle);
}
