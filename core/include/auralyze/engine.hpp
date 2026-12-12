#pragma once

#include "auralyze/audio_buffer_view.hpp"
#include "auralyze/autoeq_parser.hpp"
#include "auralyze/crossfeed.hpp"
#include "auralyze/limiter.hpp"
#include "auralyze/parameter_smoother.hpp"
#include "auralyze/parametric_eq.hpp"
#include "auralyze/spsc_queue.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace auralyze
{

inline constexpr std::size_t kMaxEngineChannels = 8;
inline constexpr std::size_t kEngineBlockSize = 256;

struct EngineTelemetry
{
    double input_peak_dbfs = -120.0;
    double output_peak_dbfs = -120.0;
    double limiter_gr_db = 0.0;
    double dry_rms_dbfs = -120.0;
    double wet_rms_dbfs = -120.0;
    double ab_match_gain_db = 0.0;
};

struct EngineCommand
{
    enum class Kind : std::uint8_t
    {
        SetMasterBypass,
        SetLoudnessMatchBypass,
        ResetState
    };

    Kind kind{Kind::SetMasterBypass};
    bool flag{false};
};

static_assert(std::is_trivially_copyable_v<EngineCommand>);

namespace detail
{

template <typename T, std::size_t Remainder = (sizeof(T) % kCacheLineBytes)>
struct EnginePadded
{
    T value{};
    std::array<std::byte, kCacheLineBytes - Remainder> pad{};
};

template <typename T>
struct EnginePadded<T, 0>
{
    T value{};
};

} // namespace detail

/**
 * @brief Unified 4-stage Auralyze audio engine with latency-aligned
 * loudness-matched A/B bypass and lock-free UI telemetry.
 */
class AuralyzeEngine
{
public:
    AuralyzeEngine() noexcept = default;
    ~AuralyzeEngine() noexcept = default;

    AuralyzeEngine(const AuralyzeEngine&) = delete;
    AuralyzeEngine& operator=(const AuralyzeEngine&) = delete;
    AuralyzeEngine(AuralyzeEngine&&) = delete;
    AuralyzeEngine& operator=(AuralyzeEngine&&) = delete;

    void prepare(double sample_rate,
                 std::size_t num_channels,
                 double limiter_lookahead_ms = 1.5) noexcept;

    void reset() noexcept;

    [[nodiscard]] std::size_t latency_samples() const noexcept
    {
        return limiter_.latency_samples();
    }

    // Sub-stage accessors
    [[nodiscard]] ParametricEq& headphone_eq() noexcept { return headphone_eq_; }
    [[nodiscard]] ParametricEq& personal_eq() noexcept { return personal_eq_; }
    [[nodiscard]] Crossfeed& crossfeed() noexcept { return crossfeed_; }
    [[nodiscard]] LookaheadLimiter& limiter() noexcept { return limiter_; }

    [[nodiscard]] bool load_headphone_autoeq(std::string_view autoeq_text,
                                             bool immediate = false) noexcept;

    // Lock-free master A/B controls
    [[nodiscard]] bool set_master_bypass(bool bypassed) noexcept;
    [[nodiscard]] bool set_loudness_match_bypass(bool enabled) noexcept;
    [[nodiscard]] bool post_reset() noexcept;

    // Direct immediate helpers
    void apply_master_bypass_immediate(bool bypassed) noexcept;
    void apply_loudness_match_bypass_immediate(bool enabled) noexcept;

    // Thread-safe UI telemetry snapshot
    [[nodiscard]] EngineTelemetry telemetry() const noexcept;

    // Real-time processing
    void process(AudioBufferView<float> buffer) noexcept;
    void process(AudioBufferView<double> buffer) noexcept;

private:
    struct TelemetryAtomics
    {
        std::atomic<double> input_peak_dbfs{-120.0};
        std::atomic<double> output_peak_dbfs{-120.0};
        std::atomic<double> limiter_gr_db{0.0};
        std::atomic<double> dry_rms_dbfs{-120.0};
        std::atomic<double> wet_rms_dbfs{-120.0};
        std::atomic<double> ab_match_gain_db{0.0};
    };

    static_assert(std::atomic<double>::is_always_lock_free,
                  "std::atomic<double> must be always lock-free");

    struct EngineState
    {
        LinearSmoother<double> master_bypass_smoother{};
        ExponentialSmoother<double> match_gain_smoother{};
        double sample_rate{48000.0};
        double rms_alpha{0.0};
        double p_dry{0.0};
        double p_wet{0.0};
        std::size_t num_channels{2};
        std::size_t dry_delay_samples{0};
        std::size_t dry_delay_pos{0};
        bool master_bypassed{false};
        bool loudness_match_enabled{false};

        std::array<std::array<double, kMaxLookaheadWindow>, kMaxEngineChannels> dry_delay{};
        std::array<std::array<double, kEngineBlockSize>, kMaxEngineChannels> dry_scratch{};
        std::array<std::array<double, kEngineBlockSize>, kMaxEngineChannels> wet_scratch{};
    };

    template <typename SampleType>
    void process_impl(AudioBufferView<SampleType> buffer) noexcept;

    void drain_commands() noexcept;
    void handle_command(const EngineCommand& cmd) noexcept;

    ParametricEq headphone_eq_{};
    ParametricEq personal_eq_{};
    Crossfeed crossfeed_{};
    LookaheadLimiter limiter_{};
    SpscQueue<EngineCommand, 64> command_queue_{};
    detail::EnginePadded<TelemetryAtomics> telemetry_{};
    detail::EnginePadded<EngineState> state_{};
};

} // namespace auralyze
