#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <type_traits>

namespace auralyze
{

/**
 * @brief Non-owning view over deinterleaved planar audio channels.
 *
 * Designed for hard real-time audio processing: all operations are
 * noexcept, allocate zero memory, and support O(1) sub-range slicing via
 * an internal frame offset.
 */
template <typename SampleType>
class AudioBufferView
{
public:
    constexpr AudioBufferView() noexcept = default;

    constexpr AudioBufferView(SampleType* const* channels,
                              std::size_t num_channels,
                              std::size_t num_frames) noexcept
        : channels_(channels)
        , num_channels_(channels != nullptr ? num_channels : 0)
        , num_frames_(channels != nullptr ? num_frames : 0)
        , frame_offset_(0)
    {
    }

    [[nodiscard]] constexpr std::size_t num_channels() const noexcept
    {
        return num_channels_;
    }

    [[nodiscard]] constexpr std::size_t num_frames() const noexcept
    {
        return num_frames_;
    }

    [[nodiscard]] constexpr std::span<SampleType> channel_span(std::size_t ch) const noexcept
    {
        if (channels_ == nullptr || ch >= num_channels_ || num_frames_ == 0 || channels_[ch] == nullptr)
        {
            return {};
        }
        return std::span<SampleType>(channels_[ch] + frame_offset_, num_frames_);
    }

    [[nodiscard]] constexpr AudioBufferView slice(std::size_t offset, std::size_t count) const noexcept
    {
        const std::size_t clamped_offset = (offset < num_frames_) ? offset : num_frames_;
        const std::size_t remaining = num_frames_ - clamped_offset;
        const std::size_t clamped_count = (count < remaining) ? count : remaining;
        return AudioBufferView(channels_, num_channels_, clamped_count, frame_offset_ + clamped_offset);
    }

    constexpr void clear() const noexcept
        requires (!std::is_const_v<SampleType>)
    {
        for (std::size_t ch = 0; ch < num_channels_; ++ch)
        {
            const auto span = channel_span(ch);
            std::fill(span.begin(), span.end(), SampleType{0});
        }
    }

private:
    constexpr AudioBufferView(SampleType* const* channels,
                              std::size_t num_channels,
                              std::size_t num_frames,
                              std::size_t frame_offset) noexcept
        : channels_(channels)
        , num_channels_(channels != nullptr ? num_channels : 0)
        , num_frames_(channels != nullptr ? num_frames : 0)
        , frame_offset_(frame_offset)
    {
    }

    SampleType* const* channels_{nullptr};
    std::size_t num_channels_{0};
    std::size_t num_frames_{0};
    std::size_t frame_offset_{0};
};

} // namespace auralyze
