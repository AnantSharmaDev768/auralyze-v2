#pragma once

#include "auralyze/spsc_queue.hpp"

#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <span>

namespace auralyze::studio
{

class SpectrumAnalyzer
{
public:
    static constexpr std::size_t kFftSize = 2048;
    static constexpr std::size_t kNumBins = kFftSize / 2 + 1;
    static constexpr float kMinDb = -90.0f;
    static constexpr float kMaxDb = 0.0f;

    SpectrumAnalyzer() noexcept;

    void reset() noexcept;

    // Audio thread (lock-free, zero allocations)
    void push_sample(float mono) noexcept;

    // UI thread
    void update_spectrum(double sample_rate) noexcept;

    [[nodiscard]] std::span<const float> bin_db() const noexcept
    {
        return bin_db_;
    }

    [[nodiscard]] std::uint64_t spectrum_version() const noexcept
    {
        return spectrum_version_;
    }

    [[nodiscard]] double bin_freq_hz(std::size_t bin, double sample_rate) const noexcept;
    [[nodiscard]] float sample_db_at_freq(double freq_hz, double sample_rate) const noexcept;

private:
    SpscQueue<float, 8192> queue_{};
    std::array<float, kFftSize> ring_{};
    std::size_t ring_pos_{0};
    std::array<double, kFftSize> hann_window_{};
    double window_norm_{1.0};
    std::array<std::complex<double>, kFftSize> fft_buf_{};
    std::array<float, kNumBins> bin_db_{};
    std::uint64_t spectrum_version_{1};
    bool has_spectrum_{false};
    bool all_at_floor_{true};
};

} // namespace auralyze::studio
