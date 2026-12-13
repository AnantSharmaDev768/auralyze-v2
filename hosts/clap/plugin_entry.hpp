#pragma once

#include "auralyze/engine.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace auralyze::clap_host
{

inline constexpr std::size_t kExposedEqBands = 8;

class ClapProcessor
{
public:
    ClapProcessor() noexcept;
    ~ClapProcessor() noexcept = default;

    ClapProcessor(const ClapProcessor&) = delete;
    ClapProcessor& operator=(const ClapProcessor&) = delete;
    ClapProcessor(ClapProcessor&&) = delete;
    ClapProcessor& operator=(ClapProcessor&&) = delete;

    void activate(double sample_rate,
                  std::uint32_t min_frames,
                  std::uint32_t max_frames) noexcept;
    void deactivate() noexcept;
    void reset() noexcept;

    [[nodiscard]] std::uint32_t latency_samples() const noexcept;

    void process_block(float* const* inputs,
                       float* const* outputs,
                       std::uint32_t num_channels,
                       std::uint32_t num_frames) noexcept;

    void set_bypass(bool bypassed) noexcept;
    void set_loudness_match_bypass(bool enabled) noexcept;
    void set_crossfeed_preset(std::uint32_t preset_index) noexcept;
    void set_ceiling_db(double ceiling_db) noexcept;
    void set_band(std::size_t band_idx,
                  bool enabled,
                  FilterType type,
                  double freq_hz,
                  double q,
                  double gain_db) noexcept;
    [[nodiscard]] bool load_autoeq_preset(std::string_view text) noexcept;

    [[nodiscard]] bool bypassed() const noexcept { return bypassed_; }
    [[nodiscard]] bool loudness_match_bypass() const noexcept { return loudness_match_; }
    [[nodiscard]] std::uint32_t crossfeed_preset() const noexcept { return crossfeed_preset_; }
    [[nodiscard]] double ceiling_db() const noexcept { return ceiling_db_; }
    [[nodiscard]] const EqBandConfig& band_config(std::size_t band_idx) const noexcept;
    [[nodiscard]] const std::string& autoeq_text() const noexcept { return autoeq_text_; }

    [[nodiscard]] bool save_state(std::vector<std::uint8_t>& out_bytes) const;
    [[nodiscard]] bool load_state(const std::uint8_t* data, std::size_t size);

private:
    void apply_crossfeed_to_engine(std::uint32_t preset_index) noexcept;

    std::unique_ptr<AuralyzeEngine> engine_;
    std::array<float*, kMaxEngineChannels> channel_ptrs_scratch_{};

    double sample_rate_{48000.0};
    bool bypassed_{false};
    bool loudness_match_{false};
    std::uint32_t crossfeed_preset_{0};
    double ceiling_db_{-0.3};
    std::array<EqBandConfig, kExposedEqBands> personal_bands_{};
    std::string autoeq_text_{};
};

} // namespace auralyze::clap_host
