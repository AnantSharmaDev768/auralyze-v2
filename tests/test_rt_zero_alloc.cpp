#include "auralyze/engine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <numbers>

#if defined(_MSC_VER)
    #include <malloc.h>
#endif

namespace
{

std::atomic<bool> g_forbid_allocs{false};
std::atomic<std::uint64_t> g_rt_alloc_count{0};

void* tracked_malloc(std::size_t size) noexcept
{
    if (g_forbid_allocs.load(std::memory_order_seq_cst))
    {
        g_rt_alloc_count.fetch_add(1, std::memory_order_seq_cst);
    }
    return std::malloc(size == 0 ? 1 : size);
}

void* tracked_aligned_malloc(std::size_t size, std::size_t alignment) noexcept
{
    if (g_forbid_allocs.load(std::memory_order_seq_cst))
    {
        g_rt_alloc_count.fetch_add(1, std::memory_order_seq_cst);
    }
    const std::size_t safe_size = (size == 0) ? 1 : size;
#if defined(_MSC_VER)
    return _aligned_malloc(safe_size, alignment);
#else
    const std::size_t safe_align = std::max(alignment, sizeof(void*));
    const std::size_t rounded = (safe_size + safe_align - 1) & ~(safe_align - 1);
    return std::aligned_alloc(safe_align, rounded);
#endif
}

void tracked_aligned_free(void* ptr) noexcept
{
#if defined(_MSC_VER)
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

} // namespace

void* operator new(std::size_t size)
{
    void* ptr = tracked_malloc(size);
    if (ptr == nullptr)
    {
        throw std::bad_alloc();
    }
    return ptr;
}

void* operator new[](std::size_t size)
{
    void* ptr = tracked_malloc(size);
    if (ptr == nullptr)
    {
        throw std::bad_alloc();
    }
    return ptr;
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    return tracked_malloc(size);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    return tracked_malloc(size);
}

void* operator new(std::size_t size, std::align_val_t align)
{
    void* ptr = tracked_aligned_malloc(size, static_cast<std::size_t>(align));
    if (ptr == nullptr)
    {
        throw std::bad_alloc();
    }
    return ptr;
}

void* operator new[](std::size_t size, std::align_val_t align)
{
    void* ptr = tracked_aligned_malloc(size, static_cast<std::size_t>(align));
    if (ptr == nullptr)
    {
        throw std::bad_alloc();
    }
    return ptr;
}

void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept
{
    return tracked_aligned_malloc(size, static_cast<std::size_t>(align));
}

void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept
{
    return tracked_aligned_malloc(size, static_cast<std::size_t>(align));
}

void operator delete(void* ptr) noexcept
{
    std::free(ptr);
}

void operator delete[](void* ptr) noexcept
{
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept
{
    std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept
{
    std::free(ptr);
}

void operator delete(void* ptr, std::align_val_t) noexcept
{
    tracked_aligned_free(ptr);
}

void operator delete[](void* ptr, std::align_val_t) noexcept
{
    tracked_aligned_free(ptr);
}

void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    tracked_aligned_free(ptr);
}

void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    tracked_aligned_free(ptr);
}

int main()
{
    constexpr double kSampleRate = 48000.0;
    constexpr std::size_t kNumChannels = 2;
    constexpr std::size_t kBlockFrames = 256;
    constexpr std::size_t kNumBlocks = 200;

    auto engine = std::make_unique<auralyze::AuralyzeEngine>();
    engine->prepare(kSampleRate, kNumChannels, 1.5);

    constexpr const char kAutoEq10Band[] =
        "Preamp: -4.2 dB\n"
        "Filter 1: ON LSC Fc 105 Hz Gain 4.0 dB Q 0.70\n"
        "Filter 2: ON PK Fc 180 Hz Gain -1.8 dB Q 1.10\n"
        "Filter 3: ON PK Fc 320 Hz Gain -1.2 dB Q 1.40\n"
        "Filter 4: ON PK Fc 800 Hz Gain 0.9 dB Q 1.80\n"
        "Filter 5: ON PK Fc 1600 Hz Gain 2.1 dB Q 2.00\n"
        "Filter 6: ON PK Fc 2900 Hz Gain -2.5 dB Q 2.80\n"
        "Filter 7: ON PK Fc 4500 Hz Gain 1.4 dB Q 2.20\n"
        "Filter 8: ON PK Fc 6200 Hz Gain -3.2 dB Q 3.50\n"
        "Filter 9: ON PK Fc 8800 Hz Gain 1.6 dB Q 2.40\n"
        "Filter 10: ON HSC Fc 10000 Hz Gain 1.2 dB Q 0.71\n";

    if (!engine->load_headphone_autoeq(kAutoEq10Band, true))
    {
        std::fprintf(stderr, "RtZeroAllocTest FAIL: could not load AutoEQ profile\n");
        return 1;
    }

    for (std::size_t b = 0; b < 4; ++b)
    {
        auralyze::EqBandConfig cfg{};
        cfg.enabled = true;
        cfg.params.type = auralyze::FilterType::Bell;
        cfg.params.freq_hz = 120.0 * static_cast<double>(b + 1);
        cfg.params.q = 1.0 + 0.25 * static_cast<double>(b);
        cfg.params.gain_db = (b % 2 == 0) ? 1.5 : -1.5;
        engine->personal_eq().apply_band_immediate(b, cfg);
    }

    engine->crossfeed().apply_params_immediate(
        auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Medium));
    engine->crossfeed().apply_bypass_immediate(false);
    engine->limiter().apply_params_immediate({-0.3, 50.0});
    engine->apply_loudness_match_bypass_immediate(true);
    engine->apply_master_bypass_immediate(false);

    // Pre-allocate planar audio buffers before enabling allocation trap.
    auto buf_l = std::make_unique<float[]>(kBlockFrames);
    auto buf_r = std::make_unique<float[]>(kBlockFrames);
    for (std::size_t n = 0; n < kBlockFrames; ++n)
    {
        const double t = static_cast<double>(n) / kSampleRate;
        buf_l[n] = static_cast<float>(0.6 * std::sin(2.0 * std::numbers::pi * 440.0 * t));
        buf_r[n] = static_cast<float>(0.6 * std::cos(2.0 * std::numbers::pi * 660.0 * t));
    }
    std::array<float*, kNumChannels> ptrs{buf_l.get(), buf_r.get()};

    // Engage strict real-time zero-allocation trap.
    g_rt_alloc_count.store(0, std::memory_order_seq_cst);
    g_forbid_allocs.store(true, std::memory_order_seq_cst);

    for (std::size_t blk = 0; blk < kNumBlocks; ++blk)
    {
        if (blk % 10 == 0)
        {
            (void)engine->set_master_bypass((blk / 10) % 2 == 1);
            (void)engine->set_loudness_match_bypass((blk / 20) % 2 == 0);
        }

        if (blk % 15 == 0)
        {
            const std::size_t mode = (blk / 15) % 4;
            if (mode == 0)
            {
                (void)engine->crossfeed().set_bypass(true);
            }
            else
            {
                (void)engine->crossfeed().set_bypass(false);
                const auto preset = (mode == 1)
                                        ? auralyze::CrossfeedPreset::Subtle
                                        : ((mode == 2) ? auralyze::CrossfeedPreset::Medium
                                                       : auralyze::CrossfeedPreset::Strong);
                (void)engine->crossfeed().set_preset(preset);
            }
        }

        if (blk % 8 == 0)
        {
            auralyze::EqBandConfig cfg{};
            cfg.enabled = true;
            cfg.params.type = auralyze::FilterType::Bell;
            cfg.params.freq_hz = 250.0 + static_cast<double>(blk * 15);
            cfg.params.q = 0.707 + 0.01 * static_cast<double>(blk % 50);
            cfg.params.gain_db = -3.0 + 0.05 * static_cast<double>(blk % 120);
            (void)engine->personal_eq().set_band(blk % 4, cfg);
        }

        if (blk % 12 == 0)
        {
            const double ceil_db = -1.5 + 0.1 * static_cast<double>(blk % 12);
            const double rel_ms = 25.0 + static_cast<double>(blk % 100);
            (void)engine->limiter().set_params({ceil_db, rel_ms});
        }

        for (std::size_t n = 0; n < kBlockFrames; ++n)
        {
            const double t = static_cast<double>(blk * kBlockFrames + n) / kSampleRate;
            buf_l[n] = static_cast<float>(0.65 * std::sin(2.0 * std::numbers::pi * 440.0 * t));
            buf_r[n] = static_cast<float>(0.65 * std::sin(2.0 * std::numbers::pi * 997.0 * t));
        }

        auralyze::AudioBufferView<float> view(ptrs.data(), kNumChannels, kBlockFrames);
        engine->process(view);
    }

    g_forbid_allocs.store(false, std::memory_order_seq_cst);
    const std::uint64_t allocs = g_rt_alloc_count.load(std::memory_order_seq_cst);
    if (allocs != 0)
    {
        std::fprintf(stderr,
                     "RtZeroAllocTest FAIL: detected %llu heap allocation(s) on RT path!\n",
                     static_cast<unsigned long long>(allocs));
        return 1;
    }

    std::printf("RtZeroAllocTest PASS (%zu blocks, 0 heap allocations)\n", kNumBlocks);
    return 0;
}
