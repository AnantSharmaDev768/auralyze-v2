#pragma once

#include "auralyze/audio_buffer_view.hpp"
#include "auralyze/parameter_smoother.hpp"
#include "auralyze/spsc_queue.hpp"

#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace auralyze
{

enum class CrossfeedPreset : std::uint8_t
{
    Subtle,
    Medium,
    Strong
};

struct CrossfeedParams
{
    double cutoff_hz = 700.0;
    double feed_db = 6.0;

    [[nodiscard]] static constexpr CrossfeedParams from_preset(CrossfeedPreset preset) noexcept
    {
        switch (preset)
        {
        case CrossfeedPreset::Subtle:
            return CrossfeedParams{650.0, 9.5};
        case CrossfeedPreset::Medium:
            return CrossfeedParams{700.0, 6.0};
        case CrossfeedPreset::Strong:
            return CrossfeedParams{700.0, 4.5};
        }
        return CrossfeedParams{700.0, 6.0};
    }
};

struct CrossfeedCommand
{
    enum class Kind : std::uint8_t
    {
        SetParams,
        SetBypass,
        ResetState
    };

    Kind kind{Kind::SetParams};
    CrossfeedParams params{};
    bool flag{false};
};

static_assert(std::is_trivially_copyable_v<CrossfeedCommand>);

namespace detail
{

template <typename T, std::size_t Remainder = (sizeof(T) % kCacheLineBytes)>
struct CrossfeedPadded
{
    T value{};
    std::array<std::byte, kCacheLineBytes - Remainder> pad{};
};

template <typename T>
struct CrossfeedPadded<T, 0>
{
    T value{};
};

} // namespace detail

/**
 * @brief Clean-room 64-bit complementary TPT Bauer spatial crossfeed processor.
 *
 * Uses a single 1-pole TPT low-pass on (L - R) to inject subtle low-frequency
 * contralateral bleed while keeping mono (L == R) signals bit-exact transparent.
 */
class Crossfeed
{
public:
    Crossfeed() noexcept = default;
    ~Crossfeed() noexcept = default;

    Crossfeed(const Crossfeed&) = delete;
    Crossfeed& operator=(const Crossfeed&) = delete;
    Crossfeed(Crossfeed&&) = delete;
    Crossfeed& operator=(Crossfeed&&) = delete;

    void prepare(double sample_rate, double smoothing_tau_sec = 0.015) noexcept;
    void reset() noexcept;

    // Lock-free UI-thread API
    [[nodiscard]] bool set_params(const CrossfeedParams& params) noexcept;
    [[nodiscard]] bool set_preset(CrossfeedPreset preset) noexcept;
    [[nodiscard]] bool set_bypass(bool bypassed) noexcept;
    [[nodiscard]] bool post_reset() noexcept;

    // Direct immediate setup helpers
    void apply_params_immediate(const CrossfeedParams& params) noexcept;
    void apply_bypass_immediate(bool bypassed) noexcept;

    // Real-time processing
    void process(AudioBufferView<float> buffer) noexcept;
    void process(AudioBufferView<double> buffer) noexcept;

    static void evaluate_hard_panned_response(double sample_rate,
                                              const CrossfeedParams& params,
                                              double freq_hz,
                                              std::complex<double>& out_ipsi,
                                              std::complex<double>& out_contra) noexcept;

private:
    struct AudioState
    {
        CrossfeedParams params{};
        ExponentialSmoother<double> cutoff_smoother{};
        ExponentialSmoother<double> fraction_smoother{};
        LinearSmoother<double> wet_mix_smoother{};
        double sample_rate{48000.0};
        double smoothing_tau_sec{0.015};
        double one_pole_g{0.0};
        double lp_state{0.0};
        bool bypassed{false};
    };

    template <typename SampleType>
    void process_impl(AudioBufferView<SampleType> buffer) noexcept;

    void drain_commands() noexcept;
    void handle_command(const CrossfeedCommand& cmd) noexcept;
    void update_one_pole_gain(double cutoff_hz) noexcept;

    SpscQueue<CrossfeedCommand, 64> command_queue_{};
    detail::CrossfeedPadded<AudioState> state_{};
};

} // namespace auralyze
