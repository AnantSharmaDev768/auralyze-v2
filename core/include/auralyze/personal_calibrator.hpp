#pragma once

#include "auralyze/engine.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace auralyze
{

struct PersonalProfile
{
    double sub_bass_db = 0.0;
    double warmth_db = 0.0;
    double presence_db = 0.0;
    double air_db = 0.0;
    int crossfeed_mode = 0; // 0=Off, 1=Subtle, 2=Medium
    double loudness_comp_preamp_db = 0.0;

    [[nodiscard]] std::array<EqBandConfig, 4> to_eq_bands() const noexcept;
    void recompute_loudness_compensation(double sample_rate = 48000.0) noexcept;
    void apply_to_engine(AuralyzeEngine& engine, bool immediate = false) const noexcept;
};

enum class AbChoice : std::uint8_t
{
    PreferA,
    PreferB,
    NoPreference
};

/**
 * @brief 10-step adaptive A/B preference calibrator (zero heap allocations).
 *
 * Steps 0..7 bracket 4 tonal axes (Sub-Bass, Warmth, Presence, Air) with
 * 2 coarse-to-fine comparisons per axis; steps 8..9 select Crossfeed mode
 * (Off vs Subtle, then winner vs Medium).
 */
class PreferenceCalibrator
{
public:
    static constexpr std::size_t kTotalSteps = 10;

    PreferenceCalibrator() noexcept;

    void reset() noexcept;

    [[nodiscard]] std::size_t step_index() const noexcept { return step_index_; }
    [[nodiscard]] constexpr std::size_t total_steps() const noexcept { return kTotalSteps; }
    [[nodiscard]] bool is_complete() const noexcept { return step_index_ >= kTotalSteps; }
    [[nodiscard]] std::string_view step_title() const noexcept;

    [[nodiscard]] PersonalProfile candidate_a() const noexcept;
    [[nodiscard]] PersonalProfile candidate_b() const noexcept;

    void submit_choice(AbChoice choice) noexcept;

    [[nodiscard]] PersonalProfile final_profile() const noexcept;

private:
    struct AxisState
    {
        double midpoint = 0.0;
        double half_range = 0.0;
    };

    std::size_t step_index_{0};
    std::array<AxisState, 4> axes_{};
    int crossfeed_winner_{0};
};

/**
 * @brief Randomized blind A/B session with exact binomial p-value scoring
 * (zero heap allocations).
 */
class BlindAbSession
{
public:
    static constexpr std::size_t kMaxTrials = 32;

    BlindAbSession() noexcept = default;

    void start(std::uint64_t seed, std::size_t num_trials = 8) noexcept;

    [[nodiscard]] bool is_active() const noexcept { return active_; }
    [[nodiscard]] bool is_complete() const noexcept { return complete_; }
    [[nodiscard]] std::size_t current_trial() const noexcept { return current_trial_; }
    [[nodiscard]] std::size_t total_trials() const noexcept { return total_trials_; }
    [[nodiscard]] bool current_trial_x_is_processed() const noexcept;

    void submit_vote(bool chose_x) noexcept;

    [[nodiscard]] std::size_t processed_wins() const noexcept { return processed_wins_; }
    [[nodiscard]] double one_sided_p_value() const noexcept;

private:
    std::array<bool, kMaxTrials> slot_x_is_processed_{};
    std::size_t total_trials_{8};
    std::size_t current_trial_{0};
    std::size_t processed_wins_{0};
    bool active_{false};
    bool complete_{false};
};

} // namespace auralyze
