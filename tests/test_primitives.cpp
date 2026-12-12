#include "auralyze/audio_buffer_view.hpp"
#include "auralyze/denormal_guard.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <limits>
#include <type_traits>

namespace
{

TEST(AudioBufferViewTest, ReportsDimensionsAndChannelSpans)
{
    std::array<float, 4> ch0{1.0f, 2.0f, 3.0f, 4.0f};
    std::array<float, 4> ch1{-1.0f, -2.0f, -3.0f, -4.0f};
    float* ptrs[2]{ch0.data(), ch1.data()};

    const auralyze::AudioBufferView<float> view(ptrs, 2, 4);
    EXPECT_EQ(view.num_channels(), 2u);
    EXPECT_EQ(view.num_frames(), 4u);

    const auto span0 = view.channel_span(0);
    const auto span1 = view.channel_span(1);
    ASSERT_EQ(span0.size(), 4u);
    ASSERT_EQ(span1.size(), 4u);
    EXPECT_EQ(span0[0], 1.0f);
    EXPECT_EQ(span0[3], 4.0f);
    EXPECT_EQ(span1[0], -1.0f);
    EXPECT_EQ(span1[3], -4.0f);

    EXPECT_TRUE(view.channel_span(2).empty());
}

TEST(AudioBufferViewTest, ClearZerosAllChannelsAndFrames)
{
    std::array<float, 5> ch0{1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::array<float, 5> ch1{-5.0f, -4.0f, -3.0f, -2.0f, -1.0f};
    float* ptrs[2]{ch0.data(), ch1.data()};

    auralyze::AudioBufferView<float> view(ptrs, 2, 5);
    view.clear();

    for (std::size_t i = 0; i < 5; ++i)
    {
        EXPECT_EQ(ch0[i], 0.0f);
        EXPECT_EQ(ch1[i], 0.0f);
    }
}

TEST(AudioBufferViewTest, SliceMutatesExactBackingFramesWithoutAllocations)
{
    std::array<float, 8> ch0{10.0f, 11.0f, 12.0f, 13.0f, 14.0f, 15.0f, 16.0f, 17.0f};
    std::array<float, 8> ch1{20.0f, 21.0f, 22.0f, 23.0f, 24.0f, 25.0f, 26.0f, 27.0f};
    float* ptrs[2]{ch0.data(), ch1.data()};

    const auralyze::AudioBufferView<float> view(ptrs, 2, 8);
    const auto sub = view.slice(2, 4);

    static_assert(noexcept(view.slice(2, 4)));
    static_assert(noexcept(view.channel_span(0)));
    static_assert(noexcept(view.num_channels()));
    static_assert(noexcept(view.num_frames()));

    EXPECT_EQ(sub.num_channels(), 2u);
    EXPECT_EQ(sub.num_frames(), 4u);
    EXPECT_EQ(sub.channel_span(0).data(), ch0.data() + 2);
    EXPECT_EQ(sub.channel_span(1).data(), ch1.data() + 2);

    sub.clear();

    // Frames [0, 1] untouched
    EXPECT_EQ(ch0[0], 10.0f);
    EXPECT_EQ(ch0[1], 11.0f);
    EXPECT_EQ(ch1[0], 20.0f);
    EXPECT_EQ(ch1[1], 21.0f);

    // Frames [2, 5] cleared
    for (std::size_t i = 2; i < 6; ++i)
    {
        EXPECT_EQ(ch0[i], 0.0f);
        EXPECT_EQ(ch1[i], 0.0f);
    }

    // Frames [6, 7] untouched
    EXPECT_EQ(ch0[6], 16.0f);
    EXPECT_EQ(ch0[7], 17.0f);
    EXPECT_EQ(ch1[6], 26.0f);
    EXPECT_EQ(ch1[7], 27.0f);

    // Nested slice mutates exact backing frame
    const auto nested = view.slice(5, 3).slice(1, 1);
    ASSERT_EQ(nested.num_frames(), 1u);
    nested.channel_span(0)[0] = 99.0f;
    nested.channel_span(1)[0] = -99.0f;
    EXPECT_EQ(ch0[6], 99.0f);
    EXPECT_EQ(ch1[6], -99.0f);
    EXPECT_EQ(ch0[7], 17.0f);
    EXPECT_EQ(ch1[7], 27.0f);

    // Clamped out-of-range slice
    const auto empty_tail = view.slice(100, 4);
    EXPECT_EQ(empty_tail.num_frames(), 0u);
    EXPECT_TRUE(empty_tail.channel_span(0).empty());
}

TEST(AudioBufferViewTest, SupportsConstSampleType)
{
    const std::array<float, 3> ch0{0.25f, 0.5f, 0.75f};
    const float* ptrs[1]{ch0.data()};

    const auralyze::AudioBufferView<const float> view(ptrs, 1, 3);
    EXPECT_EQ(view.num_channels(), 1u);
    EXPECT_EQ(view.num_frames(), 3u);
    EXPECT_EQ(view.channel_span(0)[1], 0.5f);
}

TEST(ScopedDenormalGuardTest, FlushesDenormalsToZeroAndRestoresMxcsr)
{
    static_assert(!std::is_copy_constructible_v<auralyze::ScopedDenormalGuard>);
    static_assert(!std::is_copy_assignable_v<auralyze::ScopedDenormalGuard>);
    static_assert(!std::is_move_constructible_v<auralyze::ScopedDenormalGuard>);
    static_assert(!std::is_move_assignable_v<auralyze::ScopedDenormalGuard>);

#if AURALYZE_ARCH_X86
    const unsigned int initial_mxcsr = _mm_getcsr();
    constexpr unsigned int kFtzDazMask =
        auralyze::ScopedDenormalGuard::kFtzMask | auralyze::ScopedDenormalGuard::kDazMask;

    // Ensure FTZ and DAZ start cleared so we verify the guard sets and restores them.
    _mm_setcsr(initial_mxcsr & ~kFtzDazMask);
    const unsigned int before_guard = _mm_getcsr();
    ASSERT_EQ(before_guard & kFtzDazMask, 0u);

    {
        auralyze::ScopedDenormalGuard guard;
        EXPECT_EQ(_mm_getcsr() & kFtzDazMask, kFtzDazMask);

        volatile float denorm = std::numeric_limits<float>::denorm_min();
        volatile float unity = 1.0f;
        const float flushed_mul = denorm * unity;
        EXPECT_EQ(flushed_mul, 0.0f);

        volatile float zero = 0.0f;
        const float flushed_add = denorm + zero;
        EXPECT_EQ(flushed_add, 0.0f);
    }

    EXPECT_EQ(_mm_getcsr(), before_guard);
    _mm_setcsr(initial_mxcsr);
#else
    auralyze::ScopedDenormalGuard guard;
    volatile float denorm = std::numeric_limits<float>::denorm_min();
    volatile float unity = 1.0f;
    const float result = denorm * unity;
    (void)result;
#endif
}

} // namespace
