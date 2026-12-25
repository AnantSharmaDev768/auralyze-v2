#include "spectrum_analyzer.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace auralyze::studio
{

namespace
{

constexpr float kAttackCoeff = 0.45f;
constexpr float kDecayCoeff = 0.12f;

void fft_inplace_radix2(std::array<std::complex<double>, SpectrumAnalyzer::kFftSize>& a) noexcept
{
    constexpr std::size_t N = SpectrumAnalyzer::kFftSize;

    // Bit-reversal permutation
    std::size_t j = 0;
    for (std::size_t i = 1; i < N; ++i)
    {
        std::size_t bit = N >> 1;
        while ((j & bit) != 0)
        {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j)
        {
            std::swap(a[i], a[j]);
        }
    }

    // Iterative Cooley-Tukey stages
    for (std::size_t len = 2; len <= N; len <<= 1)
    {
        const double ang = -2.0 * std::numbers::pi / static_cast<double>(len);
        const std::complex<double> wlen(std::cos(ang), std::sin(ang));
        const std::size_t half = len >> 1;

        for (std::size_t i = 0; i < N; i += len)
        {
            std::complex<double> w(1.0, 0.0);
            for (std::size_t k = 0; k < half; ++k)
            {
                const std::complex<double> u = a[i + k];
                const std::complex<double> v = a[i + k + half] * w;
                a[i + k] = u + v;
                a[i + k + half] = u - v;
                w *= wlen;
            }
        }
    }
}

} // namespace

SpectrumAnalyzer::SpectrumAnalyzer() noexcept
{
    double sum_w = 0.0;
    for (std::size_t i = 0; i < kFftSize; ++i)
    {
        const double w =
            0.5 * (1.0 - std::cos((2.0 * std::numbers::pi * static_cast<double>(i)) /
                                  static_cast<double>(kFftSize - 1)));
        hann_window_[i] = w;
        sum_w += w;
    }
    window_norm_ = (sum_w > 0.0) ? (2.0 / sum_w) : 1.0;
    bin_db_.fill(kMinDb);
}

void SpectrumAnalyzer::reset() noexcept
{
    float sample = 0.0f;
    while (queue_.try_pop(sample))
    {
    }
    ring_.fill(0.0f);
    ring_pos_ = 0;
    bin_db_.fill(kMinDb);
    ++spectrum_version_;
    has_spectrum_ = false;
    all_at_floor_ = true;
}

void SpectrumAnalyzer::push_sample(float mono) noexcept
{
    (void)queue_.try_push(mono);
}

void SpectrumAnalyzer::update_spectrum(double sample_rate) noexcept
{
    (void)sample_rate;

    std::size_t popped = 0;
    float s = 0.0f;
    while (queue_.try_pop(s))
    {
        ring_[ring_pos_] = std::isfinite(s) ? s : 0.0f;
        ring_pos_ = (ring_pos_ + 1) & (kFftSize - 1);
        ++popped;
    }

    if (popped == 0)
    {
        if (has_spectrum_ && !all_at_floor_)
        {
            bool still_active = false;
            for (float& db : bin_db_)
            {
                if (db > kMinDb + 0.05f)
                {
                    db += kDecayCoeff * (kMinDb - db);
                    if (db > kMinDb + 0.05f)
                    {
                        still_active = true;
                    }
                    else
                    {
                        db = kMinDb;
                    }
                }
                else
                {
                    db = kMinDb;
                }
            }
            all_at_floor_ = !still_active;
            ++spectrum_version_;
        }
        return;
    }

    for (std::size_t i = 0; i < kFftSize; ++i)
    {
        const std::size_t idx = (ring_pos_ + i) & (kFftSize - 1);
        fft_buf_[i] = std::complex<double>(
            static_cast<double>(ring_[idx]) * hann_window_[i], 0.0);
    }

    fft_inplace_radix2(fft_buf_);

    for (std::size_t b = 0; b < kNumBins; ++b)
    {
        const double scale = (b == 0 || b == kNumBins - 1) ? (window_norm_ * 0.5) : window_norm_;
        const double mag = std::abs(fft_buf_[b]) * scale;
        const double raw_db = 20.0 * std::log10((mag > 1e-6) ? mag : 1e-6);
        const float target_db = std::clamp(static_cast<float>(raw_db), kMinDb, kMaxDb);

        if (!has_spectrum_)
        {
            bin_db_[b] = target_db;
        }
        else
        {
            const float coeff = (target_db > bin_db_[b]) ? kAttackCoeff : kDecayCoeff;
            bin_db_[b] += coeff * (target_db - bin_db_[b]);
        }
    }

    has_spectrum_ = true;
    all_at_floor_ = false;
    ++spectrum_version_;
}

double SpectrumAnalyzer::bin_freq_hz(std::size_t bin, double sample_rate) const noexcept
{
    if (sample_rate <= 0.0)
    {
        return 0.0;
    }
    return (static_cast<double>(bin) * sample_rate) / static_cast<double>(kFftSize);
}

float SpectrumAnalyzer::sample_db_at_freq(double freq_hz, double sample_rate) const noexcept
{
    if (!std::isfinite(freq_hz) || !std::isfinite(sample_rate) || sample_rate <= 0.0)
    {
        return kMinDb;
    }

    const double bin_pos =
        std::clamp((freq_hz * static_cast<double>(kFftSize)) / sample_rate,
                   0.0,
                   static_cast<double>(kNumBins - 1));
    const std::size_t lo = static_cast<std::size_t>(bin_pos);
    const std::size_t hi = std::min(lo + 1, kNumBins - 1);
    if (lo == hi)
    {
        return bin_db_[lo];
    }

    double t = bin_pos - static_cast<double>(lo);
    if (lo >= 1)
    {
        const double f_lo = bin_freq_hz(lo, sample_rate);
        const double f_hi = bin_freq_hz(hi, sample_rate);
        if (f_lo > 0.0 && f_hi > f_lo && freq_hz >= f_lo && freq_hz <= f_hi)
        {
            t = std::log(freq_hz / f_lo) / std::log(f_hi / f_lo);
        }
    }

    return bin_db_[lo] + static_cast<float>(t) * (bin_db_[hi] - bin_db_[lo]);
}

} // namespace auralyze::studio
