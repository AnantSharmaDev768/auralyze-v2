#include "auralyze/spsc_queue.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <thread>
#include <type_traits>

namespace
{

struct Msg
{
    std::uint64_t seq;
    std::uint64_t tag;
};

static_assert(std::is_trivially_copyable_v<Msg>);

TEST(SpscQueueTest, EmptyPopFullPushAndWrapAroundFifo)
{
    auralyze::SpscQueue<int, 8> queue;
    EXPECT_EQ(queue.capacity(), 8u);
    EXPECT_TRUE(queue.empty());
    EXPECT_EQ(queue.size_approx(), 0u);

    int out = -1;
    EXPECT_FALSE(queue.try_pop(out));
    EXPECT_EQ(out, -1);

    for (int i = 0; i < 8; ++i)
    {
        EXPECT_TRUE(queue.try_push(i));
    }
    EXPECT_FALSE(queue.empty());
    EXPECT_EQ(queue.size_approx(), 8u);
    EXPECT_FALSE(queue.try_push(999));

    for (int i = 0; i < 8; ++i)
    {
        ASSERT_TRUE(queue.try_pop(out));
        EXPECT_EQ(out, i);
    }
    EXPECT_TRUE(queue.empty());
    EXPECT_EQ(queue.size_approx(), 0u);
    EXPECT_FALSE(queue.try_pop(out));

    // Exercise 160+ push/pop cycles with partial fills and wrap-around.
    int next_push = 0;
    int next_pop = 0;
    for (int cycle = 0; cycle < 40; ++cycle)
    {
        for (int k = 0; k < 5; ++k)
        {
            ASSERT_TRUE(queue.try_push(next_push++));
        }
        for (int k = 0; k < 5; ++k)
        {
            ASSERT_TRUE(queue.try_pop(out));
            EXPECT_EQ(out, next_pop++);
        }
    }
    EXPECT_EQ(next_push, 200);
    EXPECT_EQ(next_pop, 200);
    EXPECT_TRUE(queue.empty());
}

TEST(SpscQueueTest, CacheLineAlignmentAndNonCopyableTraits)
{
    using SmallQueue = auralyze::SpscQueue<float, 8>;
    using MsgQueue = auralyze::SpscQueue<Msg, 8>;

    static_assert(!std::is_copy_constructible_v<SmallQueue>);
    static_assert(!std::is_copy_assignable_v<SmallQueue>);
    static_assert(!std::is_move_constructible_v<SmallQueue>);
    static_assert(!std::is_move_assignable_v<SmallQueue>);

    static_assert(alignof(SmallQueue) == 64);
    static_assert(sizeof(SmallQueue) == 192);
    static_assert((sizeof(SmallQueue) % 64) == 0);

    static_assert(alignof(MsgQueue) == 64);
    static_assert(sizeof(MsgQueue) >= 128 + sizeof(Msg) * 8);
    static_assert((sizeof(MsgQueue) % 64) == 0);

    SmallQueue sq;
    MsgQueue mq;
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(&sq) % 64u, 0u);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(&mq) % 64u, 0u);
}

TEST(SpscQueueTest, TwoThreadConcurrencyStressTest)
{
    constexpr std::uint64_t kTotalMessages = 1'000'000;
    constexpr std::uint64_t kTagMask = 0xA5A5A5A5ULL;

    auralyze::SpscQueue<Msg, 1024> queue;

    std::thread producer([&]() {
        for (std::uint64_t seq = 0; seq < kTotalMessages; ++seq)
        {
            const Msg msg{seq, seq ^ kTagMask};
            while (!queue.try_push(msg))
            {
            }
        }
    });

    std::thread consumer([&]() {
        Msg msg{};
        for (std::uint64_t expected = 0; expected < kTotalMessages; ++expected)
        {
            while (!queue.try_pop(msg))
            {
            }
            ASSERT_EQ(msg.seq, expected);
            ASSERT_EQ(msg.tag, expected ^ kTagMask);
        }
    });

    producer.join();
    consumer.join();

    EXPECT_TRUE(queue.empty());
    EXPECT_EQ(queue.size_approx(), 0u);
}

} // namespace
