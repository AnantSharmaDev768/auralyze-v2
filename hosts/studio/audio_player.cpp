#include "audio_player.hpp"
#include "file_dialog.hpp"

#ifdef _MSC_VER
    #pragma warning(push, 0)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wall"
    #pragma GCC diagnostic ignored "-Wextra"
    #pragma GCC diagnostic ignored "-Wpedantic"
#endif

#include <miniaudio.h>

#ifdef _MSC_VER
    #pragma warning(pop)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <new>
#include <numbers>

namespace auralyze::studio
{

namespace
{

constexpr ma_uint32 kSampleRate = 48000;
constexpr ma_uint32 kChannels = 2;
constexpr std::size_t kScratchFrames = 4096;

} // namespace

struct AudioPlayer::Impl
{
    Impl(AuralyzeEngine* eng, SpectrumAnalyzer* spec) noexcept
        : engine(eng)
        , spectrum(spec)
    {
    }

    static void data_callback(ma_device* device,
                              void* output,
                              const void* input,
                              ma_uint32 frame_count) noexcept
    {
        (void)input;
        auto* self = static_cast<Impl*>(device->pUserData);
        auto* out_f32 = static_cast<float*>(output);
        if (self == nullptr || out_f32 == nullptr)
        {
            return;
        }

        const ma_uint32 total_samples = frame_count * kChannels;
        if (!self->playing.load(std::memory_order_acquire) || self->engine == nullptr)
        {
            std::memset(out_f32, 0, static_cast<std::size_t>(total_samples) * sizeof(float));
            return;
        }

        ma_uint32 processed = 0;
        while (processed < frame_count)
        {
            const ma_uint32 chunk = std::min<ma_uint32>(
                static_cast<ma_uint32>(kScratchFrames), frame_count - processed);

            if (self->has_file.load(std::memory_order_acquire) && self->decoder_initialized)
            {
                ma_uint64 frames_done = 0;
                while (frames_done < chunk)
                {
                    ma_uint64 just_read = 0;
                    const ma_result res = ma_decoder_read_pcm_frames(
                        &self->decoder,
                        self->interleaved_scratch.data() + frames_done * kChannels,
                        chunk - frames_done,
                        &just_read);
                    frames_done += just_read;
                    if (frames_done < chunk)
                    {
                        if (res == MA_AT_END || just_read == 0)
                        {
                            if (ma_decoder_seek_to_pcm_frame(&self->decoder, 0) != MA_SUCCESS)
                            {
                                std::memset(
                                    self->interleaved_scratch.data() + frames_done * kChannels,
                                    0,
                                    static_cast<std::size_t>(chunk - frames_done) * kChannels *
                                        sizeof(float));
                                break;
                            }
                            if (just_read == 0 && res != MA_AT_END)
                            {
                                std::memset(
                                    self->interleaved_scratch.data() + frames_done * kChannels,
                                    0,
                                    static_cast<std::size_t>(chunk - frames_done) * kChannels *
                                        sizeof(float));
                                break;
                            }
                        }
                        else
                        {
                            break;
                        }
                    }
                }

                for (ma_uint32 n = 0; n < chunk; ++n)
                {
                    self->planar_scratch[0][n] = self->interleaved_scratch[n * 2 + 0];
                    self->planar_scratch[1][n] = self->interleaved_scratch[n * 2 + 1];
                }
            }
            else if (self->test_tone.load(std::memory_order_acquire))
            {
                const std::uint64_t base_phase = self->tone_sample_counter;
                for (ma_uint32 n = 0; n < chunk; ++n)
                {
                    const double t = static_cast<double>(base_phase + n) / static_cast<double>(kSampleRate);
                    const double base =
                        0.08 * std::sin(2.0 * std::numbers::pi * 110.0 * t) +
                        0.06 * std::sin(2.0 * std::numbers::pi * 220.0 * t) +
                        0.04 * std::sin(2.0 * std::numbers::pi * 329.63 * t) +
                        0.03 * std::sin(2.0 * std::numbers::pi * 440.0 * t) +
                        0.015 * std::sin(2.0 * std::numbers::pi * 2640.0 * t);

                    self->rng_state = self->rng_state * 1664525u + 1013904223u;
                    const double white =
                        (static_cast<double>(self->rng_state) / static_cast<double>(0xFFFFFFFFu)) -
                        0.5;
                    self->pink_lp += 0.08 * (white - self->pink_lp);
                    const double sheen = self->pink_lp * 0.03;

                    const double side =
                        0.02 * std::sin(2.0 * std::numbers::pi * 659.25 * t);
                    self->planar_scratch[0][n] = static_cast<float>(base + sheen + side);
                    self->planar_scratch[1][n] = static_cast<float>(base + sheen - side);
                }
                self->tone_sample_counter += chunk;
            }
            else
            {
                self->planar_scratch[0].fill(0.0f);
                self->planar_scratch[1].fill(0.0f);
            }

            float* ptrs[2]{self->planar_scratch[0].data(), self->planar_scratch[1].data()};
            const AudioBufferView<float> view(ptrs, kChannels, chunk);
            self->engine->process(view);

            float* dst = out_f32 + static_cast<std::size_t>(processed) * kChannels;
            for (ma_uint32 n = 0; n < chunk; ++n)
            {
                const float l = self->planar_scratch[0][n];
                const float r = self->planar_scratch[1][n];
                dst[n * 2 + 0] = l;
                dst[n * 2 + 1] = r;
                if (self->spectrum != nullptr)
                {
                    self->spectrum->push_sample(0.5f * (l + r));
                }
            }

            processed += chunk;
            self->played_frames_count.fetch_add(chunk, std::memory_order_relaxed);
        }
    }

    AuralyzeEngine* engine{nullptr};
    SpectrumAnalyzer* spectrum{nullptr};
    ma_device device{};
    ma_decoder decoder{};
    bool device_initialized{false};
    bool decoder_initialized{false};

    std::atomic<bool> device_running{false};
    std::atomic<bool> playing{false};
    std::atomic<bool> test_tone{false};
    std::atomic<bool> has_file{false};
    std::atomic<std::uint64_t> played_frames_count{0};

    std::uint64_t tone_sample_counter{0};
    std::uint32_t rng_state{0x9E3779B9u};
    double pink_lp{0.0};

    std::array<std::array<float, kScratchFrames>, kChannels> planar_scratch{};
    std::array<float, kScratchFrames * kChannels> interleaved_scratch{};
    std::string status{"Audio stopped"};
};

AudioPlayer::AudioPlayer(AuralyzeEngine* engine, SpectrumAnalyzer* spectrum) noexcept
    : impl_(new (std::nothrow) Impl(engine, spectrum))
{
}

AudioPlayer::~AudioPlayer() noexcept
{
    stop();
}

bool AudioPlayer::start() noexcept
{
    if (!impl_)
    {
        return false;
    }
    if (impl_->device_running.load(std::memory_order_acquire))
    {
        return true;
    }

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = kChannels;
    cfg.sampleRate = kSampleRate;
    cfg.dataCallback = &Impl::data_callback;
    cfg.pUserData = impl_.get();

    if (ma_device_init(nullptr, &cfg, &impl_->device) != MA_SUCCESS)
    {
        try
        {
            impl_->status = "No audio output device available (headless)";
        }
        catch (...)
        {
        }
        return false;
    }

    impl_->device_initialized = true;
    if (ma_device_start(&impl_->device) != MA_SUCCESS)
    {
        ma_device_uninit(&impl_->device);
        impl_->device_initialized = false;
        try
        {
            impl_->status = "Failed to start WASAPI playback";
        }
        catch (...)
        {
        }
        return false;
    }

    impl_->device_running.store(true, std::memory_order_release);
    try
    {
        impl_->status = "WASAPI 48 kHz Stereo Ready";
    }
    catch (...)
    {
    }
    return true;
}

void AudioPlayer::stop() noexcept
{
    if (!impl_)
    {
        return;
    }

    impl_->playing.store(false, std::memory_order_release);
    if (impl_->device_initialized)
    {
        ma_device_stop(&impl_->device);
        ma_device_uninit(&impl_->device);
        impl_->device_initialized = false;
    }
    impl_->device_running.store(false, std::memory_order_release);

    if (impl_->decoder_initialized)
    {
        ma_decoder_uninit(&impl_->decoder);
        impl_->decoder_initialized = false;
    }
    impl_->has_file.store(false, std::memory_order_release);
}

bool AudioPlayer::load_audio_file(std::string_view path) noexcept
{
    if (!impl_)
    {
        return false;
    }

    std::string clean_path;
    try
    {
        clean_path = sanitize_path(path);
    }
    catch (...)
    {
        return false;
    }
    if (clean_path.empty())
    {
        return false;
    }

    const bool was_running = impl_->device_running.load(std::memory_order_acquire);
    if (was_running && impl_->device_initialized)
    {
        ma_device_stop(&impl_->device);
    }

    impl_->has_file.store(false, std::memory_order_release);
    if (impl_->decoder_initialized)
    {
        ma_decoder_uninit(&impl_->decoder);
        impl_->decoder_initialized = false;
    }

    bool ok = false;
    try
    {
        const ma_decoder_config dec_cfg =
            ma_decoder_config_init(ma_format_f32, kChannels, kSampleRate);
        if (ma_decoder_init_file(clean_path.c_str(), &dec_cfg, &impl_->decoder) == MA_SUCCESS)
        {
            impl_->decoder_initialized = true;
            impl_->has_file.store(true, std::memory_order_release);
            impl_->playing.store(true, std::memory_order_release);
            impl_->status = "Loaded: " + clean_path;
            ok = true;
        }
        else
        {
            impl_->status = "Failed to decode audio file";
        }
    }
    catch (...)
    {
        ok = false;
    }

    if (was_running && impl_->device_initialized)
    {
        (void)ma_device_start(&impl_->device);
    }

    return ok;
}

void AudioPlayer::set_playing(bool playing) noexcept
{
    if (impl_)
    {
        impl_->playing.store(playing, std::memory_order_release);
    }
}

bool AudioPlayer::is_playing() const noexcept
{
    return impl_ ? impl_->playing.load(std::memory_order_acquire) : false;
}

void AudioPlayer::set_test_tone(bool enabled) noexcept
{
    if (impl_)
    {
        impl_->test_tone.store(enabled, std::memory_order_release);
    }
}

bool AudioPlayer::test_tone_enabled() const noexcept
{
    return impl_ ? impl_->test_tone.load(std::memory_order_acquire) : false;
}

bool AudioPlayer::has_file_loaded() const noexcept
{
    return impl_ ? impl_->has_file.load(std::memory_order_acquire) : false;
}

bool AudioPlayer::is_device_running() const noexcept
{
    return impl_ ? impl_->device_running.load(std::memory_order_acquire) : false;
}

std::uint64_t AudioPlayer::played_frames() const noexcept
{
    return impl_ ? impl_->played_frames_count.load(std::memory_order_relaxed) : 0;
}

const std::string& AudioPlayer::status_text() const noexcept
{
    static const std::string kEmpty;
    return impl_ ? impl_->status : kEmpty;
}

} // namespace auralyze::studio
