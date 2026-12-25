#pragma once

#include "audio_player.hpp"
#include "auralyze/autoeq_parser.hpp"
#include "auralyze/engine.hpp"
#include "auralyze/personal_calibrator.hpp"
#include "spectrum_analyzer.hpp"

#if defined(AURALYZE_HAS_IPC)
    #include "shared_ipc.hpp"
#endif

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>

namespace auralyze::studio
{

inline constexpr std::size_t kPersonalBands = 8;

class StudioModel
{
public:
    StudioModel() noexcept;
    ~StudioModel() noexcept;

    StudioModel(const StudioModel&) = delete;
    StudioModel& operator=(const StudioModel&) = delete;
    StudioModel(StudioModel&&) = delete;
    StudioModel& operator=(StudioModel&&) = delete;

    void init(double sample_rate = 48000.0, std::size_t num_channels = 2) noexcept;
    void start_live_audio() noexcept;
    void shutdown() noexcept;

    void set_master_bypass(bool bypassed) noexcept;
    void set_loudness_match_bypass(bool enabled) noexcept;
    void set_crossfeed_mode(int mode) noexcept;
    void set_limiter_params(double ceiling_db, double release_ms) noexcept;
    void set_personal_preamp_db(double preamp_db) noexcept;
    void set_personal_band(std::size_t band_idx,
                           bool enabled,
                           FilterType type,
                           double freq_hz,
                           double q,
                           double gain_db) noexcept;

    [[nodiscard]] bool load_autoeq_from_text(std::string_view autoeq_text) noexcept;
    [[nodiscard]] bool load_autoeq_from_file(std::string_view file_path) noexcept;

    void sample_combined_eq_curve(std::span<const double> freqs_hz,
                                  std::span<double> out_db) const noexcept;

    [[nodiscard]] int find_nearest_band_node(double freq_hz,
                                             double gain_db,
                                             double max_freq_ratio = 1.25,
                                             double max_gain_db = 3.0) const noexcept;

    // Live audio player & spectrum controls
    [[nodiscard]] bool load_audio_file(std::string_view path) noexcept;
    void set_audio_playing(bool playing) noexcept;
    [[nodiscard]] bool is_audio_playing() const noexcept;
    void set_preview_tone(bool enabled) noexcept;
    [[nodiscard]] bool preview_tone_enabled() const noexcept;
    [[nodiscard]] bool is_live_audio_active() const noexcept;
    [[nodiscard]] const std::string& audio_status() const noexcept;

    [[nodiscard]] SpectrumAnalyzer& spectrum_analyzer() noexcept { return spectrum_analyzer_; }
    [[nodiscard]] const SpectrumAnalyzer& spectrum_analyzer() const noexcept
    {
        return spectrum_analyzer_;
    }

    // 10-step Personal Sound Wizard
    void start_calibration() noexcept;
    void audition_calibration_candidate(bool use_b) noexcept;
    void submit_calibration_choice(AbChoice choice) noexcept;
    void apply_calibrated_profile() noexcept;
    [[nodiscard]] const PreferenceCalibrator& calibrator() const noexcept { return calibrator_; }
    [[nodiscard]] bool calibration_audition_b() const noexcept { return calibration_audition_b_; }

    // 8-trial Blind Loudness-Matched A/B
    void start_blind_ab(std::uint64_t seed = 0xA02A17E2026ULL,
                        std::size_t num_trials = 8) noexcept;
    void audition_blind_slot(bool listen_x) noexcept;
    void submit_blind_vote(bool chose_x) noexcept;
    [[nodiscard]] const BlindAbSession& blind_ab() const noexcept { return blind_ab_; }
    [[nodiscard]] bool blind_listening_x() const noexcept { return blind_listening_x_; }

    [[nodiscard]] EngineTelemetry latest_telemetry() const noexcept;

    // System-wide WASAPI bridge sync
    void set_sync_to_bridge(bool enabled) noexcept;
    [[nodiscard]] bool sync_to_bridge() const noexcept { return sync_to_bridge_; }
    [[nodiscard]] bool bridge_active() const noexcept;
    [[nodiscard]] bool bridge_read_only() const noexcept;
    [[nodiscard]] EngineTelemetry active_telemetry() const noexcept;
    void pump_bridge_spectrum() noexcept;
    [[nodiscard]] double spectrum_sample_rate() const noexcept;

    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_; }
    [[nodiscard]] bool master_bypass() const noexcept { return master_bypass_; }
    [[nodiscard]] bool loudness_match_bypass() const noexcept { return loudness_match_bypass_; }
    [[nodiscard]] int crossfeed_mode() const noexcept { return crossfeed_mode_; }
    [[nodiscard]] double limiter_ceiling_db() const noexcept { return ceiling_db_; }
    [[nodiscard]] double limiter_release_ms() const noexcept { return release_ms_; }
    [[nodiscard]] double personal_preamp_db() const noexcept { return personal_preamp_db_; }
    [[nodiscard]] const EqBandConfig& personal_band(std::size_t band_idx) const noexcept;
    [[nodiscard]] std::size_t autoeq_band_count() const noexcept { return autoeq_preset_.band_count; }
    [[nodiscard]] double autoeq_preamp_db() const noexcept { return autoeq_preset_.preamp_db; }
    [[nodiscard]] std::uint64_t eq_curve_version() const noexcept { return eq_curve_version_; }
    [[nodiscard]] const std::string& autoeq_status() const noexcept { return autoeq_status_; }

private:
    void audio_thread_loop() noexcept;
    void stop_headless_thread() noexcept;
    void publish_bridge_state() noexcept;

    std::unique_ptr<AuralyzeEngine> engine_;
    SpectrumAnalyzer spectrum_analyzer_{};
    std::unique_ptr<AudioPlayer> audio_player_;
    std::thread audio_thread_;
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> preview_tone_enabled_{false};
    bool live_audio_active_{false};

    double sample_rate_{48000.0};
    std::size_t num_channels_{2};
    bool master_bypass_{false};
    bool loudness_match_bypass_{false};
    int crossfeed_mode_{0};
    double ceiling_db_{-0.3};
    double release_ms_{50.0};
    double personal_preamp_db_{0.0};

    std::array<EqBandConfig, kPersonalBands> personal_bands_{};
    AutoEqPreset autoeq_preset_{};
    std::uint64_t eq_curve_version_{1};
    std::string autoeq_status_{"No AutoEQ preset loaded"};
    std::string fallback_audio_status_{"Headless preview mode"};

    bool sync_to_bridge_{true};
#if defined(AURALYZE_HAS_IPC)
    auralyze::ipc::SharedControlChannel ipc_channel_{};
    std::uint64_t control_publish_seq_{0};
    std::array<float, 4096> bridge_audio_scratch_{};
#endif

    PreferenceCalibrator calibrator_{};
    bool calibration_audition_b_{false};

    BlindAbSession blind_ab_{};
    bool blind_listening_x_{true};
};

} // namespace auralyze::studio
