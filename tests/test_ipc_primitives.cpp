#include "ipc_primitives.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

namespace
{

void fill_pod_payload(auralyze::ipc::ControlPayload& tx, std::uint64_t seq)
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

    tx.autoeq_preamp_db = -3.0 + 0.02 * static_cast<double>(seq % 150u);
    tx.autoeq_band_count = static_cast<std::uint32_t>(1u + (seq % 10u));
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

void verify_pod_payload(const auralyze::ipc::ControlPayload& rx)
{
    auralyze::ipc::ControlPayload expected{};
    fill_pod_payload(expected, rx.sequence);

    ASSERT_EQ(rx.master_bypass, expected.master_bypass);
    ASSERT_EQ(rx.loudness_match_bypass, expected.loudness_match_bypass);
    ASSERT_EQ(rx.crossfeed_mode, expected.crossfeed_mode);
    ASSERT_DOUBLE_EQ(rx.limiter_ceiling_db, expected.limiter_ceiling_db);
    ASSERT_DOUBLE_EQ(rx.limiter_release_ms, expected.limiter_release_ms);
    ASSERT_DOUBLE_EQ(rx.personal_preamp_db, expected.personal_preamp_db);
    ASSERT_EQ(rx.personal_band_count, expected.personal_band_count);
    ASSERT_DOUBLE_EQ(rx.autoeq_preamp_db, expected.autoeq_preamp_db);
    ASSERT_EQ(rx.autoeq_band_count, expected.autoeq_band_count);

    for (std::size_t b = 0; b < auralyze::ipc::kIpcMaxPersonalBands; ++b)
    {
        ASSERT_EQ(rx.personal_bands[b].enabled, expected.personal_bands[b].enabled);
        ASSERT_EQ(rx.personal_bands[b].filter_type, expected.personal_bands[b].filter_type);
        ASSERT_DOUBLE_EQ(rx.personal_bands[b].freq_hz, expected.personal_bands[b].freq_hz);
        ASSERT_DOUBLE_EQ(rx.personal_bands[b].q, expected.personal_bands[b].q);
        ASSERT_DOUBLE_EQ(rx.personal_bands[b].gain_db, expected.personal_bands[b].gain_db);
    }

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

TEST(IpcPrimitivesTest, SingleConsumerTelemetryAndAudioTwoStudioSimulationTSan)
{
    struct SharedState
    {
        std::atomic<bool> writer_held{false};
        std::atomic<std::uint32_t> bridge_live{0u};
        std::atomic<std::uint32_t> tel_init{0u};
        auralyze::ipc::TripleBuffer<auralyze::ipc::TelemetrySnapshot> telemetry_tb{};
        auralyze::ipc::DropOnFullSpscRing<auralyze::ipc::kIpcAudioRingSize> audio_ring{};
    };

    SharedState shm{};
    shm.telemetry_tb.init();
    shm.audio_ring.init();

    // Writer Studio claims the single-writer role (models Local\AuralyzeV2StudioWriterMutex).
    bool expected_false = false;
    const bool writer_is_owner = shm.writer_held.compare_exchange_strong(expected_false, true);
    ASSERT_TRUE(writer_is_owner);

    // Non-writer Studio fails to claim the lock and MUST stay read-only.
    expected_false = false;
    const bool readonly_is_owner = shm.writer_held.compare_exchange_strong(expected_false, true);
    ASSERT_FALSE(readonly_is_owner);

    constexpr int kIterations = 25000;
    std::atomic<int> ready_count{0};
    std::atomic<bool> start{false};
    std::atomic<bool> done{false};
    std::uint64_t readonly_live_seen = 0;
    std::uint64_t writer_tel_consumed = 0;
    std::uint64_t writer_audio_samples = 0;

    std::thread bridge([&]() {
        while (!start.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
        std::array<float, 64> chunk{};
        for (int i = 1; i <= kIterations; ++i)
        {
            auralyze::ipc::TelemetrySnapshot snap{};
            snap.bridge_active = 1u;
            snap.sample_rate = 48000u;
            snap.input_peak_dbfs = -static_cast<double>(i % 60);
            snap.output_peak_dbfs = -1.0;
            shm.bridge_live.store(1u, std::memory_order_release);
            shm.telemetry_tb.publish(snap);
            shm.tel_init.store(1u, std::memory_order_release);

            chunk.fill(static_cast<float>(i % 100) * 0.005f);
            (void)shm.audio_ring.push_block(chunk.data(), chunk.size());
        }
        done.store(true, std::memory_order_release);
    });

    std::thread writer_studio([&]() {
        ready_count.fetch_add(1, std::memory_order_release);
        while (!start.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
        std::array<float, 256> audio_buf{};
        auralyze::ipc::TelemetrySnapshot snap{};
        while (!done.load(std::memory_order_acquire))
        {
            if (writer_is_owner && shm.tel_init.load(std::memory_order_acquire) != 0u)
            {
                if (shm.telemetry_tb.consume(snap))
                {
                    EXPECT_EQ(snap.bridge_active, 1u);
                    EXPECT_EQ(snap.sample_rate, 48000u);
                    ++writer_tel_consumed;
                }
            }
            if (writer_is_owner)
            {
                writer_audio_samples += shm.audio_ring.pop(audio_buf.data(), audio_buf.size());
            }
        }
        if (writer_is_owner && shm.tel_init.load(std::memory_order_acquire) != 0u &&
            shm.telemetry_tb.consume(snap))
        {
            ++writer_tel_consumed;
        }
        writer_audio_samples += shm.audio_ring.pop(audio_buf.data(), audio_buf.size());
    });

    std::thread readonly_studio([&]() {
        ready_count.fetch_add(1, std::memory_order_release);
        while (!start.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
        while (!done.load(std::memory_order_acquire))
        {
            // Non-writer Studio NEVER calls consume() or pop()!
            if (!readonly_is_owner && shm.bridge_live.load(std::memory_order_acquire) != 0u)
            {
                ++readonly_live_seen;
            }
            std::this_thread::yield();
        }
        if (!readonly_is_owner && shm.bridge_live.load(std::memory_order_acquire) != 0u)
        {
            ++readonly_live_seen;
        }
    });

    while (ready_count.load(std::memory_order_acquire) < 2)
    {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);

    bridge.join();
    writer_studio.join();
    readonly_studio.join();

    EXPECT_GT(writer_tel_consumed, 0u);
    EXPECT_GT(writer_audio_samples, 0u);
    EXPECT_GT(readonly_live_seen, 0u);
}

TEST(IpcPrimitivesTest, DropOnFullAudioRingNeverOverwritesAndZeroRacesTSan)
{
    auralyze::ipc::DropOnFullSpscRing<auralyze::ipc::kIpcAudioRingSize> ring{};
    ring.init();

    // Fill entire capacity with 0.5f.
    std::vector<float> full_block(auralyze::ipc::kIpcAudioRingSize, 0.5f);
    ASSERT_TRUE(ring.push_block(full_block.data(), full_block.size()));
    EXPECT_EQ(ring.dropped_block_count(), 0u);

    // Incoming block MUST be dropped rather than overwriting unread slots.
    std::array<float, 128> overflow{};
    overflow.fill(-0.9f);
    EXPECT_FALSE(ring.push_block(overflow.data(), overflow.size()));
    EXPECT_EQ(ring.dropped_block_count(), 1u);

    std::vector<float> drained(auralyze::ipc::kIpcAudioRingSize, 0.0f);
    ASSERT_EQ(ring.pop(drained.data(), drained.size()), auralyze::ipc::kIpcAudioRingSize);
    for (float s : drained)
    {
        EXPECT_FLOAT_EQ(s, 0.5f);
    }
    EXPECT_EQ(ring.pop(drained.data(), 16), 0u);

    // Multi-threaded producer/consumer stress test (drop-on-full under TSan).
    ring.init();
    constexpr std::size_t kChunk = 256;
    constexpr std::size_t kBlocks = 2000;
    std::atomic<bool> producer_done{false};
    std::uint64_t pushed_blocks = 0;

    std::thread producer([&]() {
        std::array<float, kChunk> buf{};
        for (std::size_t b = 1; b <= kBlocks; ++b)
        {
            buf.fill(static_cast<float>(b));
            if (ring.push_block(buf.data(), buf.size()))
            {
                ++pushed_blocks;
            }
        }
        producer_done.store(true, std::memory_order_release);
    });

    std::uint64_t popped_blocks = 0;
    float prev_tag = 0.0f;
    std::array<float, kChunk> out{};
    while (!producer_done.load(std::memory_order_acquire) || true)
    {
        const std::size_t n = ring.pop(out.data(), out.size());
        if (n == 0)
        {
            if (producer_done.load(std::memory_order_acquire))
            {
                break;
            }
            std::this_thread::yield();
            continue;
        }
        ASSERT_EQ(n, kChunk);
        const float tag = out[0];
        EXPECT_GT(tag, prev_tag);
        for (std::size_t i = 0; i < n; ++i)
        {
            EXPECT_FLOAT_EQ(out[i], tag);
        }
        prev_tag = tag;
        ++popped_blocks;
    }

    producer.join();
    EXPECT_EQ(popped_blocks, pushed_blocks);
    EXPECT_EQ(pushed_blocks + ring.dropped_block_count(), kBlocks);
}

TEST(IpcPrimitivesTest, TripleBufferCrashAliasingImpossibleOnReattach)
{
    auralyze::ipc::TripleBuffer<std::uint64_t> tb{};
    tb.init();
    ASSERT_TRUE(tb.is_valid_state(tb.state.value.load(std::memory_order_acquire)));

    // Publish completes its atomic (ready, dirty, writer) swap in a single instruction.
    tb.publish(111u);

    // Simulate writer crash immediately after publish swap, BEFORE any external bookkeeping,
    // and verify a reattaching writer always gets a guaranteed-disjoint slot.
    const std::uint32_t recovered_before_consume = tb.recover_writer();
    EXPECT_NE(recovered_before_consume, tb.ready_slot());
    EXPECT_NE(recovered_before_consume, tb.reader_slot());

    // Even if the consumer runs consume() BEFORE the new writer reattaches:
    std::uint64_t rx = 0;
    ASSERT_TRUE(tb.consume(rx));
    EXPECT_EQ(rx, 111u);

    const std::uint32_t recovered_after_consume = tb.recover_writer();
    EXPECT_EQ(recovered_after_consume, recovered_before_consume);
    EXPECT_NE(recovered_after_consume, tb.ready_slot());
    EXPECT_NE(recovered_after_consume, tb.reader_slot());

    // Corrupted state (aliased slots) triggers clean reset.
    const std::uint32_t bad_state =
        auralyze::ipc::TripleBuffer<std::uint64_t>::pack_state(0u, true, 0u, 1u);
    tb.state.value.store(bad_state, std::memory_order_release);
    (void)tb.recover_writer();
    EXPECT_TRUE(auralyze::ipc::TripleBuffer<std::uint64_t>::is_valid_state(
        tb.state.value.load(std::memory_order_acquire)));
}

TEST(IpcPrimitivesTest, TripleBufferConcurrentStressZeroTearingTSan)
{
    auralyze::ipc::TripleBuffer<auralyze::ipc::ControlPayload> tb{};
    tb.init();

    constexpr std::uint64_t kNumPublishes = 25000;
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
            fill_pod_payload(tx, seq);
            tb.publish(tx);
        }
        writer_done.store(true, std::memory_order_release);
    });

    std::uint64_t prev_seq = 0;
    std::uint64_t consumed = 0;
    auralyze::ipc::ControlPayload rx{};
    start.store(true, std::memory_order_release);

    while (!writer_done.load(std::memory_order_acquire))
    {
        if (tb.consume(rx))
        {
            ASSERT_GE(rx.sequence, prev_seq);
            verify_pod_payload(rx);
            prev_seq = rx.sequence;
            ++consumed;
        }
    }
    while (tb.consume(rx))
    {
        ASSERT_GE(rx.sequence, prev_seq);
        verify_pod_payload(rx);
        prev_seq = rx.sequence;
        ++consumed;
    }

    writer.join();
    EXPECT_GT(consumed, 0u);
    EXPECT_EQ(prev_seq, kNumPublishes);
}
