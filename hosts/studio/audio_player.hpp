#pragma once

#include "auralyze/engine.hpp"
#include "spectrum_analyzer.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace auralyze::studio
{

class AudioPlayer
{
public:
    explicit AudioPlayer(AuralyzeEngine* engine,
                         SpectrumAnalyzer* spectrum = nullptr) noexcept;
    ~AudioPlayer() noexcept;

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;
    AudioPlayer(AudioPlayer&&) = delete;
    AudioPlayer& operator=(AudioPlayer&&) = delete;

    [[nodiscard]] bool start() noexcept;
    void stop() noexcept;

    [[nodiscard]] bool load_audio_file(std::string_view path) noexcept;

    void set_playing(bool playing) noexcept;
    [[nodiscard]] bool is_playing() const noexcept;

    void set_test_tone(bool enabled) noexcept;
    [[nodiscard]] bool test_tone_enabled() const noexcept;

    [[nodiscard]] bool has_file_loaded() const noexcept;
    [[nodiscard]] bool is_device_running() const noexcept;
    [[nodiscard]] std::uint64_t played_frames() const noexcept;
    [[nodiscard]] const std::string& status_text() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace auralyze::studio
