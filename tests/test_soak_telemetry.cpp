#include "soak_telemetry.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

TEST(SoakTelemetryTest, FirstPacketDiscontinuityIgnoredPostStartupCounted)
{
    auralyze::bridge::SoakCounters counters{};

    // First packet after Start() with DATA_DISCONTINUITY MUST be ignored (MSDN behavior).
    auralyze::bridge::record_capture_packet(
        counters, 480u, auralyze::bridge::kWasapiBufFlagDataDiscontinuity, true);
    EXPECT_EQ(counters.capture_discontinuities.load(), 0u);
    EXPECT_EQ(counters.capture_frames_device.load(), 480u);

    // Every subsequent packet with DATA_DISCONTINUITY MUST be counted.
    auralyze::bridge::record_capture_packet(
        counters, 480u, auralyze::bridge::kWasapiBufFlagDataDiscontinuity, false);
    auralyze::bridge::record_capture_packet(
        counters, 480u, auralyze::bridge::kWasapiBufFlagDataDiscontinuity, false);
    EXPECT_EQ(counters.capture_discontinuities.load(), 2u);
    EXPECT_EQ(counters.capture_frames_device.load(), 1440u);

    // SILENT packet MUST increment capture_silent_packets (even on first packet).
    auralyze::bridge::record_capture_packet(
        counters, 480u, auralyze::bridge::kWasapiBufFlagSilent, false);
    EXPECT_EQ(counters.capture_silent_packets.load(), 1u);
    EXPECT_EQ(counters.capture_discontinuities.load(), 2u);
    EXPECT_EQ(counters.capture_frames_device.load(), 1920u);
}

TEST(SoakTelemetryTest, SilentPushNeverReadsExternalPointerAndProducesExactZeros)
{
    auralyze::bridge::BridgePcmRing ring{};
    ring.init(256u, 2u);

    std::vector<float> seed(256u * 2u, 0.75f);
    ASSERT_EQ(ring.push(seed.data(), 128u), 0u);
    ASSERT_EQ(ring.push_zeros(64u), 0u);

    std::vector<float> out(192u * 2u, -1.0f);
    ASSERT_EQ(ring.pop(out.data(), 192u), 0u);
    for (std::size_t i = 0; i < 128u * 2u; ++i)
    {
        EXPECT_FLOAT_EQ(out[i], 0.75f);
    }
    for (std::size_t i = 128u * 2u; i < 192u * 2u; ++i)
    {
        EXPECT_FLOAT_EQ(out[i], 0.0f);
    }
}

TEST(SoakTelemetryTest, RenderStarvationAndBridgeRingXrunsIncrementCounters)
{
    auralyze::bridge::SoakCounters counters{};
    auralyze::bridge::BridgePcmRing ring{};
    ring.init(256u, 2u);
    const std::size_t cap = ring.capacity_frames();

    // Pre-roll phase: padding == 0 must NOT register false starvation.
    auralyze::bridge::record_render_tick(counters, 0u, false, 0u);
    EXPECT_EQ(counters.render_starvation_events.load(), 0u);

    // Fill ring completely, then push extra frames -> overrun.
    std::vector<float> src(cap * 2u, 0.5f);
    EXPECT_EQ(ring.push(src.data(), cap), 0u);
    const std::size_t dropped = ring.push(src.data(), 64u);
    EXPECT_EQ(dropped, 64u);
    auralyze::bridge::record_capture_overrun(counters, dropped);
    EXPECT_EQ(counters.bridge_ring_overruns.load(), 1u);

    // Drain ring completely and verify unread data was preserved.
    std::vector<float> dst(cap * 2u, -1.0f);
    EXPECT_EQ(ring.pop(dst.data(), cap), 0u);
    EXPECT_FLOAT_EQ(dst.front(), 0.5f);
    EXPECT_FLOAT_EQ(dst.back(), 0.5f);

    // Pop from empty ring -> underrun + zero-padded output.
    std::vector<float> underrun_buf(64u * 2u, 0.99f);
    const std::size_t missing = ring.pop(underrun_buf.data(), 64u);
    EXPECT_EQ(missing, 64u);
    for (float s : underrun_buf)
    {
        EXPECT_FLOAT_EQ(s, 0.0f);
    }

    // Active render tick with padding == 0 and missing ring frames.
    auralyze::bridge::record_render_tick(counters, 0u, true, missing);
    EXPECT_EQ(counters.render_starvation_events.load(), 1u);
    EXPECT_EQ(counters.bridge_ring_underruns.load(), 1u);
}

TEST(SoakTelemetryTest, ClockDriftEstimatorMeasuresPositiveAndNegativePpmAccurately)
{
    // Synthetic +50.0 ppm mismatch over 10 s (100-ns QPC units: 10'000'000 Hz).
    {
        auralyze::bridge::ClockDriftEstimator est(auralyze::bridge::kDefaultWasapiQpcFreqHz, 0.5);
        est.update_capture({0u, 48000u, 0u, 1u});
        est.update_render({0u, 48000u, 0u, 1u});
        // Window too short -> invalid.
        est.update_capture({4800u, 48000u, 1000000u, 1u}); // 0.1 s
        est.update_render({4800u, 48000u, 1000000u, 1u});
        EXPECT_FALSE(est.compute().valid);

        // 10.0 s later: capture advanced +24 frames (+50.0 ppm relative to 480000).
        est.update_capture({480024u, 48000u, 100000000u, 1u});
        est.update_render({480000u, 48000u, 100000000u, 1u});
        const auralyze::bridge::ClockDriftEstimate d = est.compute();
        ASSERT_TRUE(d.valid);
        EXPECT_NEAR(d.cap_ppm, 50.0, 0.05);
        EXPECT_NEAR(d.ren_ppm, 0.0, 0.05);
        EXPECT_NEAR(d.drift_ppm, 50.0, 0.05);
    }

    // Synthetic -50.0 ppm mismatch with asymmetric device frequencies (44.1 kHz vs 48 kHz).
    {
        auralyze::bridge::ClockDriftEstimator est(auralyze::bridge::kDefaultWasapiQpcFreqHz, 0.5);
        est.update_capture({0u, 44100u, 0u, 1u});
        est.update_render({0u, 48000u, 0u, 1u});
        // Over 100 s: capture = 4,410,000 - 220.5 frames (-50.0 ppm), render = 4,800,000 (0.0 ppm).
        est.update_capture({4409780u, 44100u, 1000000000u, 1u});
        est.update_render({4800000u, 48000u, 1000000000u, 1u});
        const auralyze::bridge::ClockDriftEstimate d = est.compute();
        ASSERT_TRUE(d.valid);
        EXPECT_NEAR(d.drift_ppm, -50.0, 0.5);
    }

    // Device counter rollback re-anchors cleanly instead of producing garbage ppm.
    {
        auralyze::bridge::ClockDriftEstimator est(auralyze::bridge::kDefaultWasapiQpcFreqHz, 0.5);
        est.update_capture({100000u, 48000u, 10000000u, 1u});
        est.update_render({100000u, 48000u, 10000000u, 1u});
        est.update_capture({200000u, 48000u, 30000000u, 1u});
        est.update_render({200000u, 48000u, 30000000u, 1u});
        EXPECT_TRUE(est.compute().valid);

        // Capture resets to 0.
        est.update_capture({0u, 48000u, 40000000u, 1u});
        EXPECT_FALSE(est.compute().valid);
    }
}

TEST(SoakTelemetryTest, ConcurrentCountersAndClockTripleBufferTSan)
{
    auralyze::bridge::SoakCounters counters{};
    auralyze::bridge::BridgePcmRing ring{};
    ring.init(1024u, 2u);
    auralyze::ipc::TripleBuffer<auralyze::bridge::ClockSample> cap_tb{};
    auralyze::ipc::TripleBuffer<auralyze::bridge::ClockSample> ren_tb{};
    cap_tb.init();
    ren_tb.init();

    constexpr std::uint64_t kTicks = 5000;
    std::atomic<bool> done{false};

    std::thread cap_thread([&]() {
        std::array<float, 64 * 2> buf{};
        buf.fill(0.1f);
        for (std::uint64_t i = 1; i <= kTicks; ++i)
        {
            const std::uint32_t flags =
                (i == 1u || (i % 500u) == 0u)
                    ? auralyze::bridge::kWasapiBufFlagDataDiscontinuity
                    : 0u;
            auralyze::bridge::record_capture_packet(counters, 64u, flags, i == 1u);
            const std::size_t dropped = ring.push(buf.data(), 64u);
            auralyze::bridge::record_capture_overrun(counters, dropped);
            cap_tb.publish({i * 64u, 48000u, i * 13333u, 1u});
        }
        done.store(true, std::memory_order_release);
    });

    std::thread ren_thread([&]() {
        std::array<float, 64 * 2> buf{};
        for (std::uint64_t i = 1; i <= kTicks; ++i)
        {
            const std::size_t missing = ring.pop(buf.data(), 64u);
            auralyze::bridge::record_render_tick(counters, (i % 700u == 0u) ? 0u : 480u, true, missing);
            ren_tb.publish({i * 64u, 48000u, i * 13333u, 1u});
        }
    });

    std::thread logger_thread([&]() {
        auralyze::bridge::ClockDriftEstimator est{};
        auralyze::bridge::ClockSample cs{};
        auralyze::bridge::ClockSample rs{};
        while (!done.load(std::memory_order_acquire))
        {
            if (cap_tb.consume(cs))
            {
                est.update_capture(cs);
            }
            if (ren_tb.consume(rs))
            {
                est.update_render(rs);
            }
            (void)est.compute();
            (void)counters.capture_discontinuities.load(std::memory_order_relaxed);
            (void)counters.render_starvation_events.load(std::memory_order_relaxed);
            std::this_thread::yield();
        }
    });

    cap_thread.join();
    ren_thread.join();
    logger_thread.join();

    EXPECT_EQ(counters.capture_discontinuities.load(), 10u); // 500, 1000, ..., 5000 (first ignored)
    EXPECT_GT(counters.render_starvation_events.load(), 0u);
}

TEST(SoakTelemetryTest, RenderThreadTrimsExcessRingFillAndAppliesFadeIn)
{
    constexpr std::size_t kChannels = 2u;
    constexpr std::size_t kRingCap = 8192u;
    constexpr std::size_t kPrerollFrames = 1920u; // 40 ms @ 48 kHz
    constexpr std::size_t kPeriodFrames = 480u;   // 10 ms @ 48 kHz
    constexpr std::size_t kFadeFrames = 240u;     // 5 ms @ 48 kHz

    auralyze::bridge::BridgePcmRing ring{};
    ring.init(kRingCap, kChannels);

    // Fill ring completely to 8192 frames with constant +1.0f so fade-in ramp is exact.
    std::vector<float> full_input(kRingCap * kChannels, 1.0f);
    ASSERT_EQ(ring.push(full_input.data(), kRingCap), 0u);
    ASSERT_EQ(ring.available_read(), kRingCap);

    auralyze::bridge::SoakCounters counters{};
    auralyze::bridge::RingTrimState trim_state{};
    trim_state.reset(kFadeFrames);

    std::vector<float> out(kPeriodFrames * kChannels, 0.0f);
    const std::size_t missing = auralyze::bridge::pop_with_trim_and_fade(
        ring, out.data(), kPeriodFrames, kPrerollFrames, kPeriodFrames, true, trim_state, counters);
    ASSERT_EQ(missing, 0u);

    EXPECT_LE(ring.available_read(), kPrerollFrames)
        << "Ring fill exceeded preroll after render step!";
    EXPECT_GE(counters.ring_trims.load(), 1u)
        << "Expected ring_trims >= 1 after excess ring fill!";
    EXPECT_GT(counters.ring_trimmed_frames.load(), 0u)
        << "Expected ring_trimmed_frames > 0 after trim!";

    // Verify 5 ms linear fade-in ramp from 0.0 -> 1.0 across the first 240 frames.
    EXPECT_NEAR(out[0], 0.0f, 1e-5f);
    EXPECT_NEAR(out[(kFadeFrames / 2u) * kChannels], 0.5f, 1e-3f);
    EXPECT_NEAR(out[kFadeFrames * kChannels], 1.0f, 1e-5f);
    EXPECT_EQ(counters.current_ring_fill.load(), ring.available_read());
}

TEST(SoakTelemetryTest, StarvedRenderTrimPreservesPrerollJitterMargin)
{
    constexpr std::size_t kChannels = 2u;
    constexpr std::size_t kRingCap = 8192u;
    constexpr std::size_t kPrerollFrames = 1920u; // 40 ms @ 48 kHz
    constexpr std::size_t kPeriodFrames = 480u;   // 10 ms @ 48 kHz
    constexpr std::size_t kStarvedWrite = 1920u;  // full 40 ms buffer after 250 ms stall
    constexpr std::size_t kFadeFrames = 240u;     // 5 ms @ 48 kHz

    auralyze::bridge::BridgePcmRing ring{};
    ring.init(kRingCap, kChannels);

    std::vector<float> full_input(kRingCap * kChannels, 1.0f);
    ASSERT_EQ(ring.push(full_input.data(), kRingCap), 0u);
    ASSERT_EQ(ring.available_read(), kRingCap);

    auralyze::bridge::SoakCounters counters{};
    auralyze::bridge::RingTrimState trim_state{};
    trim_state.reset(kFadeFrames);

    std::vector<float> out(kStarvedWrite * kChannels, 0.0f);
    const std::size_t missing = auralyze::bridge::pop_with_trim_and_fade(
        ring, out.data(), kStarvedWrite, kPrerollFrames, kPeriodFrames, true, trim_state, counters);
    ASSERT_EQ(missing, 0u);

    EXPECT_EQ(ring.available_read(), kPrerollFrames)
        << "Post-pop ring fill must remain at preroll (1920), not drop to 0!";
    EXPECT_EQ(counters.ring_trims.load(), 1u);
    EXPECT_EQ(counters.ring_trimmed_frames.load(), 4352u);
    EXPECT_EQ(counters.current_ring_fill.load(), kPrerollFrames);

    // Verify 5 ms linear fade-in ramp from 0.0 -> 1.0.
    EXPECT_NEAR(out[0], 0.0f, 1e-5f);
    EXPECT_NEAR(out[(kFadeFrames / 2u) * kChannels], 0.5f, 1e-3f);
    EXPECT_NEAR(out[kFadeFrames * kChannels], 1.0f, 1e-5f);
}
