#pragma once

#include "auralyze/audio_buffer_view.hpp"
#include "auralyze/parameter_smoother.hpp"
#include "auralyze/spsc_queue.hpp"
#include "auralyze/tpt_svf.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

namespace auralyze
{

inline constexpr std::size_t kMaxEqBands = 32;
inline constexpr std::size_t kMaxEqChannels = 8;

struct EqBandConfig
{
    bool enabled = false;
    FilterParams params{};
};

struct EqCommand
{
    enum class Kind : std::uint8_t
    {
        SetBand,
        SetPreampDb,
        SetBypass,
        ResetState
    };

    Kind kind{Kind::SetBand};
    std::uint8_t band_index{0};
    EqBandConfig band{};
    double scalar_value{0.0};
    bool flag{false};
};

static_assert(std::is_trivially_copyable_v<EqCommand>);

namespace detail
{

template <typename T, std::size_t Remainder = (sizeof(T) % kCacheLineBytes)>
struct CacheLinePadded
{
    T value{};
    std::array<std::byte, kCacheLineBytes - Remainder> pad{};
};

template <typename T>
struct CacheLinePadded<T, 0>
{
    T value{};
};

} // namespace detail

/**
 * @brief 32-band, up to 8-channel real-time Parametric EQ engine.
 *
 * Lock-free UI parameter updates flow through an internal SPSC ring buffer,
 * per-band parameters are smoothed on the audio thread with zero-trig steady
 * state, and master bypass crossfades cleanly over 10 ms.
 */
class ParametricEq
{
public:
    ParametricEq() noexcept = default;
    ~ParametricEq() noexcept = default;

    ParametricEq(const ParametricEq&) = delete;
    ParametricEq& operator=(const ParametricEq&) = delete;
    ParametricEq(ParametricEq&&) = delete;
    ParametricEq& operator=(ParametricEq&&) = delete;

    void prepare(double sample_rate,
                 std::size_t num_channels,
                 double smoothing_tau_sec = 0.010) noexcept;

    void reset() noexcept;

    // Lock-free UI-thread API
    [[nodiscard]] bool set_band(std::size_t band_index, const EqBandConfig& config) noexcept;
    [[nodiscard]] bool set_preamp_db(double preamp_db) noexcept;
    [[nodiscard]] bool set_bypass(bool bypassed) noexcept;
    [[nodiscard]] bool post_reset() noexcept;

    // Direct audio-thread / offline setup helpers
    void apply_band_immediate(std::size_t band_index, const EqBandConfig& config) noexcept;
    void apply_preamp_db_immediate(double preamp_db) noexcept;
    void apply_bypass_immediate(bool bypassed) noexcept;

    // Real-time processing
    void process(AudioBufferView<float> buffer) noexcept;
    void process(AudioBufferView<double> buffer) noexcept;

    // Analytical magnitude evaluator
    [[nodiscard]] static double evaluate_magnitude_db(double sample_rate,
                                                      double preamp_db,
                                                      std::span<const EqBandConfig> bands,
                                                      double freq_hz) noexcept;

private:
    struct BandState
    {
        EqBandConfig config{};
        ExponentialSmoother<double> freq_smoother{};
        ExponentialSmoother<double> q_smoother{};
        ExponentialSmoother<double> gain_smoother{};
        SvfCoefficients coeffs{};
        std::array<TptSvf, kMaxEqChannels> filters{};
    };

    struct AudioState
    {
        std::array<BandState, kMaxEqBands> bands{};
        ExponentialSmoother<double> preamp_gain_smoother{};
        LinearSmoother<double> wet_mix_smoother{};
        double sample_rate{48000.0};
        double smoothing_tau_sec{0.010};
        double preamp_db{0.0};
        std::size_t num_channels{2};
        bool bypassed{false};
    };

    template <typename SampleType>
    void process_impl(AudioBufferView<SampleType> buffer) noexcept;

    void drain_commands() noexcept;
    void handle_command(const EqCommand& cmd) noexcept;
    void sync_band_coefficients(BandState& band) noexcept;
    void reset_band_filters(BandState& band) noexcept;

    SpscQueue<EqCommand, 256> command_queue_{};
    detail::CacheLinePadded<AudioState> state_{};
};

} // namespace auralyze
