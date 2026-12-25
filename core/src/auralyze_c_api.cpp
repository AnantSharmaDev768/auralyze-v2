#include "auralyze/auralyze_c_api.h"

#include "auralyze/autoeq_parser.hpp"
#include "auralyze/crossfeed.hpp"
#include "auralyze/engine.hpp"
#include "auralyze/limiter.hpp"
#include "auralyze/parametric_eq.hpp"
#include "auralyze/tpt_svf.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <new>
#include <string_view>

struct AuralyzeHandle
{
    auralyze::AuralyzeEngine engine{};
    std::array<std::array<float, auralyze::kEngineBlockSize>, auralyze::kMaxEngineChannels>
        interleaved_scratch{};
    std::array<float*, auralyze::kMaxEngineChannels> interleaved_ptrs{};
};

namespace
{

[[nodiscard]] bool map_filter_type(AuralyzeFilterType type, auralyze::FilterType& out) noexcept
{
    switch (type)
    {
    case AURALYZE_FILTER_BYPASS:
        out = auralyze::FilterType::Bypass;
        return true;
    case AURALYZE_FILTER_BELL:
        out = auralyze::FilterType::Bell;
        return true;
    case AURALYZE_FILTER_LOW_SHELF:
        out = auralyze::FilterType::LowShelf;
        return true;
    case AURALYZE_FILTER_HIGH_SHELF:
        out = auralyze::FilterType::HighShelf;
        return true;
    case AURALYZE_FILTER_LOW_PASS:
        out = auralyze::FilterType::LowPass;
        return true;
    case AURALYZE_FILTER_HIGH_PASS:
        out = auralyze::FilterType::HighPass;
        return true;
    case AURALYZE_FILTER_NOTCH:
        out = auralyze::FilterType::Notch;
        return true;
    case AURALYZE_FILTER_BAND_PASS:
        out = auralyze::FilterType::BandPass;
        return true;
    case AURALYZE_FILTER_ALL_PASS:
        out = auralyze::FilterType::AllPass;
        return true;
    }
    return false;
}

} // namespace

extern "C"
{

uint32_t auralyze_abi_version(void) noexcept
{
    try
    {
        return AURALYZE_C_ABI_VERSION;
    }
    catch (...)
    {
        return 0u;
    }
}

const char* auralyze_version_string(void) noexcept
{
    try
    {
        return "2.1.0";
    }
    catch (...)
    {
        return nullptr;
    }
}

AuralyzeHandle* auralyze_create(void) noexcept
{
    try
    {
        AuralyzeHandle* handle = new (std::nothrow) AuralyzeHandle();
        if (handle == nullptr)
        {
            return nullptr;
        }
        for (std::size_t ch = 0; ch < auralyze::kMaxEngineChannels; ++ch)
        {
            handle->interleaved_ptrs[ch] = handle->interleaved_scratch[ch].data();
        }
        return handle;
    }
    catch (...)
    {
        return nullptr;
    }
}

void auralyze_destroy(AuralyzeHandle* handle) noexcept
{
    try
    {
        delete handle;
    }
    catch (...)
    {
    }
}

AuralyzeStatus auralyze_prepare(AuralyzeHandle* handle,
                                double sample_rate,
                                size_t num_channels,
                                double limiter_lookahead_ms) noexcept
{
    if (handle == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }
    if (!std::isfinite(sample_rate) || sample_rate <= 0.0 ||
        num_channels == 0 || num_channels > auralyze::kMaxEngineChannels ||
        !std::isfinite(limiter_lookahead_ms) || limiter_lookahead_ms < 0.0)
    {
        return AURALYZE_ERR_INVALID_ARG;
    }

    try
    {
        handle->engine.prepare(sample_rate, num_channels, limiter_lookahead_ms);
        return AURALYZE_OK;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_reset(AuralyzeHandle* handle) noexcept
{
    if (handle == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }

    try
    {
        handle->engine.reset();
        return AURALYZE_OK;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

size_t auralyze_latency_samples(const AuralyzeHandle* handle) noexcept
{
    if (handle == nullptr)
    {
        return 0;
    }

    try
    {
        return handle->engine.latency_samples();
    }
    catch (...)
    {
        return 0;
    }
}

AuralyzeStatus auralyze_load_headphone_autoeq(AuralyzeHandle* handle,
                                              const char* autoeq_text,
                                              bool immediate) noexcept
{
    if (handle == nullptr || autoeq_text == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }

    try
    {
        const auralyze::AutoEqParseResult parsed =
            auralyze::parse_autoeq_text(std::string_view{autoeq_text});
        if (!parsed.ok)
        {
            return AURALYZE_ERR_PARSE_FAILED;
        }
        const bool ok =
            auralyze::apply_autoeq_preset(handle->engine.headphone_eq(), parsed.preset, immediate);
        return ok ? AURALYZE_OK : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_set_headphone_preamp_db(AuralyzeHandle* handle,
                                                double preamp_db,
                                                bool immediate) noexcept
{
    if (handle == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }
    if (!std::isfinite(preamp_db))
    {
        return AURALYZE_ERR_INVALID_ARG;
    }

    try
    {
        if (immediate)
        {
            handle->engine.headphone_eq().apply_preamp_db_immediate(preamp_db);
            return AURALYZE_OK;
        }
        return handle->engine.headphone_eq().set_preamp_db(preamp_db)
                   ? AURALYZE_OK
                   : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_set_headphone_band(AuralyzeHandle* handle,
                                           size_t band_index,
                                           const AuralyzeBandParams* params,
                                           bool immediate) noexcept
{
    if (handle == nullptr || params == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }
    if (band_index >= auralyze::kMaxEqBands ||
        !std::isfinite(params->freq_hz) || params->freq_hz <= 0.0 ||
        !std::isfinite(params->q) || params->q <= 0.0 ||
        !std::isfinite(params->gain_db))
    {
        return AURALYZE_ERR_INVALID_ARG;
    }

    auralyze::FilterType filter_type = auralyze::FilterType::Bell;
    if (!map_filter_type(params->type, filter_type))
    {
        return AURALYZE_ERR_INVALID_ARG;
    }

    try
    {
        auralyze::EqBandConfig config{};
        config.enabled = params->enabled;
        config.params.type = filter_type;
        config.params.freq_hz = params->freq_hz;
        config.params.q = params->q;
        config.params.gain_db = params->gain_db;

        if (immediate)
        {
            handle->engine.headphone_eq().apply_band_immediate(band_index, config);
            return AURALYZE_OK;
        }
        return handle->engine.headphone_eq().set_band(band_index, config)
                   ? AURALYZE_OK
                   : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_clear_headphone_eq(AuralyzeHandle* handle,
                                           bool immediate) noexcept
{
    if (handle == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }

    try
    {
        const auralyze::AutoEqPreset empty_preset{};
        const bool ok =
            auralyze::apply_autoeq_preset(handle->engine.headphone_eq(), empty_preset, immediate);
        return ok ? AURALYZE_OK : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_set_personal_band(AuralyzeHandle* handle,
                                          size_t band_index,
                                          const AuralyzeBandParams* params,
                                          bool immediate) noexcept
{
    if (handle == nullptr || params == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }
    if (band_index >= auralyze::kMaxEqBands ||
        !std::isfinite(params->freq_hz) || params->freq_hz <= 0.0 ||
        !std::isfinite(params->q) || params->q <= 0.0 ||
        !std::isfinite(params->gain_db))
    {
        return AURALYZE_ERR_INVALID_ARG;
    }

    auralyze::FilterType filter_type = auralyze::FilterType::Bell;
    if (!map_filter_type(params->type, filter_type))
    {
        return AURALYZE_ERR_INVALID_ARG;
    }

    try
    {
        auralyze::EqBandConfig config{};
        config.enabled = params->enabled;
        config.params.type = filter_type;
        config.params.freq_hz = params->freq_hz;
        config.params.q = params->q;
        config.params.gain_db = params->gain_db;

        if (immediate)
        {
            handle->engine.personal_eq().apply_band_immediate(band_index, config);
            return AURALYZE_OK;
        }
        return handle->engine.personal_eq().set_band(band_index, config)
                   ? AURALYZE_OK
                   : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_set_personal_preamp_db(AuralyzeHandle* handle,
                                               double preamp_db,
                                               bool immediate) noexcept
{
    if (handle == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }
    if (!std::isfinite(preamp_db))
    {
        return AURALYZE_ERR_INVALID_ARG;
    }

    try
    {
        if (immediate)
        {
            handle->engine.personal_eq().apply_preamp_db_immediate(preamp_db);
            return AURALYZE_OK;
        }
        return handle->engine.personal_eq().set_preamp_db(preamp_db)
                   ? AURALYZE_OK
                   : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_set_crossfeed(AuralyzeHandle* handle,
                                      AuralyzeCrossfeedPreset preset,
                                      bool immediate) noexcept
{
    if (handle == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }

    try
    {
        if (preset == AURALYZE_CROSSFEED_OFF)
        {
            if (immediate)
            {
                handle->engine.crossfeed().apply_bypass_immediate(true);
                return AURALYZE_OK;
            }
            return handle->engine.crossfeed().set_bypass(true)
                       ? AURALYZE_OK
                       : AURALYZE_ERR_QUEUE_FULL;
        }

        auralyze::CrossfeedPreset cpp_preset = auralyze::CrossfeedPreset::Medium;
        switch (preset)
        {
        case AURALYZE_CROSSFEED_SUBTLE:
            cpp_preset = auralyze::CrossfeedPreset::Subtle;
            break;
        case AURALYZE_CROSSFEED_MEDIUM:
            cpp_preset = auralyze::CrossfeedPreset::Medium;
            break;
        case AURALYZE_CROSSFEED_STRONG:
            cpp_preset = auralyze::CrossfeedPreset::Strong;
            break;
        case AURALYZE_CROSSFEED_OFF:
        default:
            return AURALYZE_ERR_INVALID_ARG;
        }

        if (immediate)
        {
            handle->engine.crossfeed().apply_params_immediate(
                auralyze::CrossfeedParams::from_preset(cpp_preset));
            handle->engine.crossfeed().apply_bypass_immediate(false);
            return AURALYZE_OK;
        }

        const bool ok_preset = handle->engine.crossfeed().set_preset(cpp_preset);
        const bool ok_bypass = handle->engine.crossfeed().set_bypass(false);
        return (ok_preset && ok_bypass) ? AURALYZE_OK : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_set_limiter(AuralyzeHandle* handle,
                                    double ceiling_db,
                                    double release_ms,
                                    bool immediate) noexcept
{
    if (handle == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }
    if (!std::isfinite(ceiling_db) || !std::isfinite(release_ms) || release_ms <= 0.0)
    {
        return AURALYZE_ERR_INVALID_ARG;
    }

    try
    {
        auralyze::LimiterParams params{};
        params.ceiling_db = ceiling_db;
        params.release_ms = release_ms;

        if (immediate)
        {
            handle->engine.limiter().apply_params_immediate(params);
            return AURALYZE_OK;
        }
        return handle->engine.limiter().set_params(params)
                   ? AURALYZE_OK
                   : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_set_master_bypass(AuralyzeHandle* handle,
                                          bool bypassed,
                                          bool immediate) noexcept
{
    if (handle == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }

    try
    {
        if (immediate)
        {
            handle->engine.apply_master_bypass_immediate(bypassed);
            return AURALYZE_OK;
        }
        return handle->engine.set_master_bypass(bypassed)
                   ? AURALYZE_OK
                   : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_set_loudness_match_bypass(AuralyzeHandle* handle,
                                                  bool enabled,
                                                  bool immediate) noexcept
{
    if (handle == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }

    try
    {
        if (immediate)
        {
            handle->engine.apply_loudness_match_bypass_immediate(enabled);
            return AURALYZE_OK;
        }
        return handle->engine.set_loudness_match_bypass(enabled)
                   ? AURALYZE_OK
                   : AURALYZE_ERR_QUEUE_FULL;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

/*
 * Audio process() boundary: AuralyzeEngine::process() and all DSP sub-stages are
 * strictly noexcept / non-throwing by construction.
 * Note: try/catch(...) in lifecycle/configuration calls acts as a boundary guard,
 * whereas any exception escaping a noexcept call terminates before catch(...) runs.
 */
AuralyzeStatus auralyze_process_f32_planar(AuralyzeHandle* handle,
                                           float* const* channels,
                                           size_t num_channels,
                                           size_t num_frames) noexcept
{
    if (handle == nullptr || channels == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }
    if (num_channels == 0 || num_channels > auralyze::kMaxEngineChannels)
    {
        return AURALYZE_ERR_INVALID_ARG;
    }
    if (num_frames == 0)
    {
        return AURALYZE_OK;
    }

    for (std::size_t ch = 0; ch < num_channels; ++ch)
    {
        if (channels[ch] == nullptr)
        {
            return AURALYZE_ERR_NULL_ARG;
        }
    }

    try
    {
        auralyze::AudioBufferView<float> view(channels, num_channels, num_frames);
        handle->engine.process(view);
        return AURALYZE_OK;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_process_f32_interleaved(AuralyzeHandle* handle,
                                                float* interleaved,
                                                size_t num_channels,
                                                size_t num_frames) noexcept
{
    if (handle == nullptr || interleaved == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }
    if (num_channels == 0 || num_channels > auralyze::kMaxEngineChannels)
    {
        return AURALYZE_ERR_INVALID_ARG;
    }
    if (num_frames == 0)
    {
        return AURALYZE_OK;
    }

    try
    {
        std::size_t offset = 0;
        while (offset < num_frames)
        {
            const std::size_t chunk =
                std::min(auralyze::kEngineBlockSize, num_frames - offset);

            for (std::size_t n = 0; n < chunk; ++n)
            {
                const std::size_t frame_base = (offset + n) * num_channels;
                for (std::size_t ch = 0; ch < num_channels; ++ch)
                {
                    handle->interleaved_scratch[ch][n] = interleaved[frame_base + ch];
                }
            }

            auralyze::AudioBufferView<float> view(handle->interleaved_ptrs.data(),
                                                  num_channels,
                                                  chunk);
            handle->engine.process(view);

            for (std::size_t n = 0; n < chunk; ++n)
            {
                const std::size_t frame_base = (offset + n) * num_channels;
                for (std::size_t ch = 0; ch < num_channels; ++ch)
                {
                    interleaved[frame_base + ch] = handle->interleaved_scratch[ch][n];
                }
            }

            offset += chunk;
        }

        return AURALYZE_OK;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

AuralyzeStatus auralyze_get_telemetry(const AuralyzeHandle* handle,
                                      AuralyzeTelemetry* out_telemetry) noexcept
{
    if (handle == nullptr || out_telemetry == nullptr)
    {
        return AURALYZE_ERR_NULL_ARG;
    }

    try
    {
        const auralyze::EngineTelemetry snap = handle->engine.telemetry();
        out_telemetry->input_peak_dbfs = snap.input_peak_dbfs;
        out_telemetry->output_peak_dbfs = snap.output_peak_dbfs;
        out_telemetry->limiter_gr_db = snap.limiter_gr_db;
        out_telemetry->dry_rms_dbfs = snap.dry_rms_dbfs;
        out_telemetry->wet_rms_dbfs = snap.wet_rms_dbfs;
        out_telemetry->ab_match_gain_db = snap.ab_match_gain_db;
        return AURALYZE_OK;
    }
    catch (...)
    {
        return AURALYZE_ERR_INTERNAL;
    }
}

} // extern "C"
