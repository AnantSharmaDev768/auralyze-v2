#include "plugin_entry.hpp"

#ifdef _MSC_VER
    #pragma warning(push, 0)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wall"
    #pragma GCC diagnostic ignored "-Wextra"
    #pragma GCC diagnostic ignored "-Wpedantic"
#endif

#include <clap/clap.h>

#ifdef _MSC_VER
    #pragma warning(pop)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace auralyze::clap_host
{

namespace
{

constexpr std::array<double, kExposedEqBands> kDefaultBandFreqs{
    100.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 12000.0};

constexpr std::uint32_t kStateMagic = 0x41555241u; // "AURA"
constexpr std::uint32_t kStateVersion = 1u;
constexpr std::size_t kMaxAutoEqStateBytes = 1024u * 1024u;

template <typename T>
void append_pod(std::vector<std::uint8_t>& buf, const T& val)
{
    const auto* ptr = reinterpret_cast<const std::uint8_t*>(&val);
    buf.insert(buf.end(), ptr, ptr + sizeof(T));
}

template <typename T>
bool read_pod(const std::uint8_t* data, std::size_t size, std::size_t& offset, T& out)
{
    if (offset + sizeof(T) > size)
    {
        return false;
    }
    std::memcpy(&out, data + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

} // namespace

ClapProcessor::ClapProcessor() noexcept
    : engine_(new (std::nothrow) AuralyzeEngine())
{
    for (std::size_t i = 0; i < kExposedEqBands; ++i)
    {
        personal_bands_[i].enabled = false;
        personal_bands_[i].params.type = FilterType::Bell;
        personal_bands_[i].params.freq_hz = kDefaultBandFreqs[i];
        personal_bands_[i].params.q = 0.7071067811865476;
        personal_bands_[i].params.gain_db = 0.0;
    }
}

void ClapProcessor::activate(double sample_rate,
                             std::uint32_t min_frames,
                             std::uint32_t max_frames) noexcept
{
    (void)min_frames;
    (void)max_frames;
    sample_rate_ = (std::isfinite(sample_rate) && sample_rate > 0.0) ? sample_rate : 48000.0;
    channel_ptrs_scratch_.fill(nullptr);

    if (!engine_)
    {
        return;
    }

    engine_->prepare(sample_rate_, kMaxEngineChannels, 1.5);
    engine_->apply_master_bypass_immediate(bypassed_);
    engine_->apply_loudness_match_bypass_immediate(loudness_match_);
    apply_crossfeed_to_engine(crossfeed_preset_);
    engine_->limiter().apply_params_immediate({ceiling_db_, 50.0});

    for (std::size_t i = 0; i < kExposedEqBands; ++i)
    {
        engine_->personal_eq().apply_band_immediate(i, personal_bands_[i]);
    }

    if (!autoeq_text_.empty())
    {
        (void)engine_->load_headphone_autoeq(autoeq_text_, true);
    }
}

void ClapProcessor::deactivate() noexcept
{
    if (engine_)
    {
        engine_->reset();
    }
}

void ClapProcessor::reset() noexcept
{
    if (engine_)
    {
        engine_->reset();
    }
}

std::uint32_t ClapProcessor::latency_samples() const noexcept
{
    return engine_ ? static_cast<std::uint32_t>(engine_->latency_samples()) : 0u;
}

void ClapProcessor::process_block(float* const* inputs,
                                  float* const* outputs,
                                  std::uint32_t num_channels,
                                  std::uint32_t num_frames) noexcept
{
    if (!engine_ || inputs == nullptr || outputs == nullptr || num_channels == 0 || num_frames == 0)
    {
        return;
    }

    const std::size_t ch_count =
        std::min<std::size_t>(num_channels, kMaxEngineChannels);

    for (std::size_t ch = 0; ch < ch_count; ++ch)
    {
        if (inputs[ch] == nullptr || outputs[ch] == nullptr)
        {
            return;
        }
        if (outputs[ch] != inputs[ch])
        {
            std::memcpy(outputs[ch], inputs[ch], static_cast<std::size_t>(num_frames) * sizeof(float));
        }
        channel_ptrs_scratch_[ch] = outputs[ch];
    }

    const AudioBufferView<float> view(channel_ptrs_scratch_.data(), ch_count, num_frames);
    engine_->process(view);
}

void ClapProcessor::set_bypass(bool bypassed) noexcept
{
    bypassed_ = bypassed;
    if (engine_)
    {
        (void)engine_->set_master_bypass(bypassed);
    }
}

void ClapProcessor::set_loudness_match_bypass(bool enabled) noexcept
{
    loudness_match_ = enabled;
    if (engine_)
    {
        (void)engine_->set_loudness_match_bypass(enabled);
    }
}

void ClapProcessor::apply_crossfeed_to_engine(std::uint32_t preset_index) noexcept
{
    if (!engine_)
    {
        return;
    }

    switch (preset_index)
    {
    case 1:
        (void)engine_->crossfeed().set_bypass(false);
        (void)engine_->crossfeed().set_preset(CrossfeedPreset::Subtle);
        break;
    case 2:
        (void)engine_->crossfeed().set_bypass(false);
        (void)engine_->crossfeed().set_preset(CrossfeedPreset::Medium);
        break;
    case 3:
        (void)engine_->crossfeed().set_bypass(false);
        (void)engine_->crossfeed().set_preset(CrossfeedPreset::Strong);
        break;
    case 0:
    default:
        (void)engine_->crossfeed().set_bypass(true);
        break;
    }
}

void ClapProcessor::set_crossfeed_preset(std::uint32_t preset_index) noexcept
{
    crossfeed_preset_ = std::min<std::uint32_t>(preset_index, 3u);
    apply_crossfeed_to_engine(crossfeed_preset_);
}

void ClapProcessor::set_ceiling_db(double ceiling_db) noexcept
{
    const double safe_ceiling = std::isfinite(ceiling_db) ? std::clamp(ceiling_db, -24.0, 0.0) : -0.3;
    ceiling_db_ = safe_ceiling;
    if (engine_)
    {
        (void)engine_->limiter().set_params({ceiling_db_, 50.0});
    }
}

void ClapProcessor::set_band(std::size_t band_idx,
                             bool enabled,
                             FilterType type,
                             double freq_hz,
                             double q,
                             double gain_db) noexcept
{
    if (band_idx >= kExposedEqBands)
    {
        return;
    }

    EqBandConfig cfg{};
    cfg.enabled = enabled;
    cfg.params.type = type;
    cfg.params.freq_hz = std::isfinite(freq_hz) ? std::clamp(freq_hz, 20.0, 20000.0) : kDefaultBandFreqs[band_idx];
    cfg.params.q = std::isfinite(q) ? std::clamp(q, 0.05, 50.0) : 0.7071067811865476;
    cfg.params.gain_db = std::isfinite(gain_db) ? std::clamp(gain_db, -24.0, 24.0) : 0.0;

    personal_bands_[band_idx] = cfg;
    if (engine_)
    {
        (void)engine_->personal_eq().set_band(band_idx, cfg);
    }
}

bool ClapProcessor::load_autoeq_preset(std::string_view text) noexcept
{
    if (!engine_)
    {
        return false;
    }
    const AutoEqParseResult parsed = parse_autoeq_text(text);
    if (!parsed.ok)
    {
        return false;
    }

    try
    {
        autoeq_text_.assign(text.data(), text.size());
    }
    catch (...)
    {
        return false;
    }

    return apply_autoeq_preset(engine_->headphone_eq(), parsed.preset, false);
}

const EqBandConfig& ClapProcessor::band_config(std::size_t band_idx) const noexcept
{
    const std::size_t safe_idx = (band_idx < kExposedEqBands) ? band_idx : 0;
    return personal_bands_[safe_idx];
}

bool ClapProcessor::save_state(std::vector<std::uint8_t>& out_bytes) const
{
    out_bytes.clear();
    append_pod(out_bytes, kStateMagic);
    append_pod(out_bytes, kStateVersion);

    const std::uint8_t bypass_u8 = bypassed_ ? 1u : 0u;
    const std::uint8_t match_u8 = loudness_match_ ? 1u : 0u;
    append_pod(out_bytes, bypass_u8);
    append_pod(out_bytes, match_u8);
    append_pod(out_bytes, crossfeed_preset_);
    append_pod(out_bytes, ceiling_db_);

    const std::uint32_t band_count = static_cast<std::uint32_t>(kExposedEqBands);
    append_pod(out_bytes, band_count);
    for (std::size_t i = 0; i < kExposedEqBands; ++i)
    {
        const EqBandConfig& b = personal_bands_[i];
        const std::uint8_t en = b.enabled ? 1u : 0u;
        const std::uint8_t tp = static_cast<std::uint8_t>(b.params.type);
        append_pod(out_bytes, en);
        append_pod(out_bytes, tp);
        append_pod(out_bytes, b.params.freq_hz);
        append_pod(out_bytes, b.params.q);
        append_pod(out_bytes, b.params.gain_db);
    }

    const std::uint32_t text_len = static_cast<std::uint32_t>(
        std::min<std::size_t>(autoeq_text_.size(), kMaxAutoEqStateBytes));
    append_pod(out_bytes, text_len);
    if (text_len > 0)
    {
        const auto* ptr = reinterpret_cast<const std::uint8_t*>(autoeq_text_.data());
        out_bytes.insert(out_bytes.end(), ptr, ptr + text_len);
    }
    return true;
}

bool ClapProcessor::load_state(const std::uint8_t* data, std::size_t size)
{
    if (data == nullptr || size < sizeof(std::uint32_t) * 2)
    {
        return false;
    }

    std::size_t offset = 0;
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    if (!read_pod(data, size, offset, magic) || magic != kStateMagic ||
        !read_pod(data, size, offset, version) || version != kStateVersion)
    {
        return false;
    }

    std::uint8_t bypass_u8 = 0;
    std::uint8_t match_u8 = 0;
    std::uint32_t cf_preset = 0;
    double ceil_db = -0.3;
    std::uint32_t band_count = 0;

    if (!read_pod(data, size, offset, bypass_u8) ||
        !read_pod(data, size, offset, match_u8) ||
        !read_pod(data, size, offset, cf_preset) ||
        !read_pod(data, size, offset, ceil_db) ||
        !read_pod(data, size, offset, band_count) ||
        band_count > kExposedEqBands)
    {
        return false;
    }

    std::array<EqBandConfig, kExposedEqBands> loaded_bands = personal_bands_;
    for (std::uint32_t i = 0; i < band_count; ++i)
    {
        std::uint8_t en = 0;
        std::uint8_t tp = 0;
        double f = 1000.0;
        double q = 0.7071;
        double g = 0.0;
        if (!read_pod(data, size, offset, en) ||
            !read_pod(data, size, offset, tp) ||
            !read_pod(data, size, offset, f) ||
            !read_pod(data, size, offset, q) ||
            !read_pod(data, size, offset, g))
        {
            return false;
        }
        if (tp > static_cast<std::uint8_t>(FilterType::AllPass))
        {
            tp = static_cast<std::uint8_t>(FilterType::Bell);
        }
        loaded_bands[i].enabled = (en != 0);
        loaded_bands[i].params.type = static_cast<FilterType>(tp);
        loaded_bands[i].params.freq_hz = f;
        loaded_bands[i].params.q = q;
        loaded_bands[i].params.gain_db = g;
    }

    std::uint32_t text_len = 0;
    if (!read_pod(data, size, offset, text_len) ||
        text_len > kMaxAutoEqStateBytes ||
        offset + text_len > size)
    {
        return false;
    }

    std::string loaded_text;
    if (text_len > 0)
    {
        loaded_text.assign(reinterpret_cast<const char*>(data + offset), text_len);
    }

    set_bypass(bypass_u8 != 0);
    set_loudness_match_bypass(match_u8 != 0);
    set_crossfeed_preset(cf_preset);
    set_ceiling_db(ceil_db);

    for (std::uint32_t i = 0; i < band_count; ++i)
    {
        set_band(i,
                 loaded_bands[i].enabled,
                 loaded_bands[i].params.type,
                 loaded_bands[i].params.freq_hz,
                 loaded_bands[i].params.q,
                 loaded_bands[i].params.gain_db);
    }

    if (!loaded_text.empty())
    {
        (void)load_autoeq_preset(loaded_text);
    }
    else
    {
        autoeq_text_.clear();
        if (engine_)
        {
            AutoEqPreset empty_preset{};
            (void)apply_autoeq_preset(engine_->headphone_eq(), empty_preset, false);
        }
    }

    return true;
}

// -----------------------------------------------------------------------------
// CLAP Plugin ABI Wiring
// -----------------------------------------------------------------------------

namespace
{

enum ParamId : clap_id
{
    kPidMasterBypass = 0,
    kPidLoudnessMatch = 1,
    kPidCrossfeed = 2,
    kPidCeilingDb = 3,
    kPidBandBase = 100
};

constexpr std::uint32_t kFixedParamsCount = 4;
constexpr std::uint32_t kParamsPerBand = 3; // Freq, Gain, Q
constexpr std::uint32_t kTotalParamCount =
    kFixedParamsCount + static_cast<std::uint32_t>(kExposedEqBands) * kParamsPerBand;

struct PluginInstance
{
    clap_plugin_t plugin{};
    const clap_host_t* host{nullptr};
    ClapProcessor processor{};
};

const char* s_features[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_EQUALIZER,
    CLAP_PLUGIN_FEATURE_LIMITER,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr};

const clap_plugin_descriptor_t s_descriptor = {
    CLAP_VERSION_INIT,
    "io.auralyze.dsp.engine",
    "Auralyze DSP",
    "Auralyze Audio",
    "https://auralyze.io",
    "",
    "",
    "2.1.0",
    "64-bit AutoEQ, Spatial Crossfeed, and Lookahead Peak Limiter",
    s_features};

std::uint32_t CLAP_ABI audio_ports_count(const clap_plugin_t* plugin, bool is_input)
{
    (void)plugin;
    (void)is_input;
    return 1u;
}

bool CLAP_ABI audio_ports_get(const clap_plugin_t* plugin,
                              std::uint32_t index,
                              bool is_input,
                              clap_audio_port_info_t* info)
{
    (void)plugin;
    if (index != 0 || info == nullptr)
    {
        return false;
    }

    info->id = 0;
    std::snprintf(info->name, sizeof(info->name), "%s", is_input ? "Stereo In" : "Stereo Out");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = 0;
    return true;
}

const clap_plugin_audio_ports_t s_audio_ports = {
    audio_ports_count,
    audio_ports_get,
};

std::uint32_t CLAP_ABI latency_get(const clap_plugin_t* plugin)
{
    const auto* inst = static_cast<const PluginInstance*>(plugin->plugin_data);
    return inst->processor.latency_samples();
}

const clap_plugin_latency_t s_latency = {
    latency_get,
};

std::uint32_t CLAP_ABI params_count(const clap_plugin_t* plugin)
{
    (void)plugin;
    return kTotalParamCount;
}

bool CLAP_ABI params_get_info(const clap_plugin_t* plugin,
                              std::uint32_t param_index,
                              clap_param_info_t* param_info)
{
    (void)plugin;
    if (param_info == nullptr || param_index >= kTotalParamCount)
    {
        return false;
    }

    std::memset(param_info, 0, sizeof(*param_info));
    param_info->cookie = nullptr;

    switch (param_index)
    {
    case 0:
        param_info->id = kPidMasterBypass;
        std::snprintf(param_info->name, sizeof(param_info->name), "%s", "Master Bypass");
        param_info->min_value = 0.0;
        param_info->max_value = 1.0;
        param_info->default_value = 0.0;
        param_info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED;
        return true;

    case 1:
        param_info->id = kPidLoudnessMatch;
        std::snprintf(param_info->name, sizeof(param_info->name), "%s", "Loudness Match A/B");
        param_info->min_value = 0.0;
        param_info->max_value = 1.0;
        param_info->default_value = 0.0;
        param_info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED;
        return true;

    case 2:
        param_info->id = kPidCrossfeed;
        std::snprintf(param_info->name, sizeof(param_info->name), "%s", "Crossfeed");
        param_info->min_value = 0.0;
        param_info->max_value = 3.0;
        param_info->default_value = 0.0;
        param_info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED;
        return true;

    case 3:
        param_info->id = kPidCeilingDb;
        std::snprintf(param_info->name, sizeof(param_info->name), "%s", "Limiter Ceiling");
        param_info->min_value = -24.0;
        param_info->max_value = 0.0;
        param_info->default_value = -0.3;
        param_info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        return true;

    default:
    {
        const std::uint32_t rel = param_index - kFixedParamsCount;
        const std::uint32_t band = rel / kParamsPerBand;
        const std::uint32_t sub = rel % kParamsPerBand;
        param_info->id = kPidBandBase + band * 10u + sub;
        std::snprintf(param_info->module, sizeof(param_info->module), "EQ/Band %u", band + 1u);
        param_info->flags = CLAP_PARAM_IS_AUTOMATABLE;

        if (sub == 0)
        {
            std::snprintf(param_info->name, sizeof(param_info->name), "Band %u Freq", band + 1u);
            param_info->min_value = 20.0;
            param_info->max_value = 20000.0;
            param_info->default_value = kDefaultBandFreqs[band];
        }
        else if (sub == 1)
        {
            std::snprintf(param_info->name, sizeof(param_info->name), "Band %u Gain", band + 1u);
            param_info->min_value = -18.0;
            param_info->max_value = 18.0;
            param_info->default_value = 0.0;
        }
        else
        {
            std::snprintf(param_info->name, sizeof(param_info->name), "Band %u Q", band + 1u);
            param_info->min_value = 0.1;
            param_info->max_value = 20.0;
            param_info->default_value = 0.7071067811865476;
        }
        return true;
    }
    }
}

bool CLAP_ABI params_get_value(const clap_plugin_t* plugin, clap_id param_id, double* value)
{
    if (value == nullptr)
    {
        return false;
    }
    const auto* inst = static_cast<const PluginInstance*>(plugin->plugin_data);
    const ClapProcessor& p = inst->processor;

    switch (param_id)
    {
    case kPidMasterBypass:
        *value = p.bypassed() ? 1.0 : 0.0;
        return true;
    case kPidLoudnessMatch:
        *value = p.loudness_match_bypass() ? 1.0 : 0.0;
        return true;
    case kPidCrossfeed:
        *value = static_cast<double>(p.crossfeed_preset());
        return true;
    case kPidCeilingDb:
        *value = p.ceiling_db();
        return true;
    default:
        if (param_id >= kPidBandBase)
        {
            const std::uint32_t rel = param_id - kPidBandBase;
            const std::uint32_t band = rel / 10u;
            const std::uint32_t sub = rel % 10u;
            if (band < kExposedEqBands && sub < kParamsPerBand)
            {
                const EqBandConfig& cfg = p.band_config(band);
                if (sub == 0)
                {
                    *value = cfg.params.freq_hz;
                }
                else if (sub == 1)
                {
                    *value = cfg.params.gain_db;
                }
                else
                {
                    *value = cfg.params.q;
                }
                return true;
            }
        }
        return false;
    }
}

bool CLAP_ABI params_value_to_text(const clap_plugin_t* plugin,
                                   clap_id param_id,
                                   double value,
                                   char* display,
                                   std::uint32_t size)
{
    (void)plugin;
    if (display == nullptr || size == 0)
    {
        return false;
    }

    switch (param_id)
    {
    case kPidMasterBypass:
    case kPidLoudnessMatch:
        std::snprintf(display, size, "%s", (value >= 0.5) ? "On" : "Off");
        return true;
    case kPidCrossfeed:
    {
        const int idx = static_cast<int>(std::llround(value));
        const char* names[] = {"Off", "Subtle", "Medium", "Strong"};
        const int clamped = std::clamp(idx, 0, 3);
        std::snprintf(display, size, "%s", names[clamped]);
        return true;
    }
    case kPidCeilingDb:
        std::snprintf(display, size, "%.2f dBFS", value);
        return true;
    default:
        if (param_id >= kPidBandBase)
        {
            const std::uint32_t rel = param_id - kPidBandBase;
            const std::uint32_t sub = rel % 10u;
            if (sub == 0)
            {
                std::snprintf(display, size, "%.1f Hz", value);
                return true;
            }
            if (sub == 1)
            {
                std::snprintf(display, size, "%+.2f dB", value);
                return true;
            }
            if (sub == 2)
            {
                std::snprintf(display, size, "Q %.2f", value);
                return true;
            }
        }
        return false;
    }
}

bool CLAP_ABI params_text_to_value(const clap_plugin_t* plugin,
                                   clap_id param_id,
                                   const char* display,
                                   double* value)
{
    (void)plugin;
    (void)param_id;
    if (display == nullptr || value == nullptr)
    {
        return false;
    }
    char* end = nullptr;
    const double parsed = std::strtod(display, &end);
    if (end == display || !std::isfinite(parsed))
    {
        return false;
    }
    *value = parsed;
    return true;
}

void apply_param_event(PluginInstance* inst, const clap_event_header_t* hdr) noexcept
{
    if (hdr == nullptr || hdr->space_id != CLAP_CORE_EVENT_SPACE_ID ||
        hdr->type != CLAP_EVENT_PARAM_VALUE)
    {
        return;
    }

    const auto* ev = reinterpret_cast<const clap_event_param_value_t*>(hdr);
    ClapProcessor& p = inst->processor;

    switch (ev->param_id)
    {
    case kPidMasterBypass:
        p.set_bypass(ev->value >= 0.5);
        break;
    case kPidLoudnessMatch:
        p.set_loudness_match_bypass(ev->value >= 0.5);
        break;
    case kPidCrossfeed:
        p.set_crossfeed_preset(static_cast<std::uint32_t>(std::clamp<long long>(
            std::llround(ev->value), 0, 3)));
        break;
    case kPidCeilingDb:
        p.set_ceiling_db(ev->value);
        break;
    default:
        if (ev->param_id >= kPidBandBase)
        {
            const std::uint32_t rel = ev->param_id - kPidBandBase;
            const std::uint32_t band = rel / 10u;
            const std::uint32_t sub = rel % 10u;
            if (band < kExposedEqBands && sub < kParamsPerBand)
            {
                EqBandConfig cfg = p.band_config(band);
                if (sub == 0)
                {
                    cfg.params.freq_hz = ev->value;
                }
                else if (sub == 1)
                {
                    cfg.params.gain_db = ev->value;
                    cfg.enabled = (std::abs(cfg.params.gain_db) > 1e-4);
                }
                else
                {
                    cfg.params.q = ev->value;
                }
                p.set_band(band,
                           cfg.enabled,
                           cfg.params.type,
                           cfg.params.freq_hz,
                           cfg.params.q,
                           cfg.params.gain_db);
            }
        }
        break;
    }
}

void CLAP_ABI params_flush(const clap_plugin_t* plugin,
                           const clap_input_events_t* in,
                           const clap_output_events_t* out)
{
    (void)out;
    auto* inst = static_cast<PluginInstance*>(plugin->plugin_data);
    if (in == nullptr)
    {
        return;
    }
    const std::uint32_t count = in->size(in);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        apply_param_event(inst, in->get(in, i));
    }
}

const clap_plugin_params_t s_params = {
    params_count,
    params_get_info,
    params_get_value,
    params_value_to_text,
    params_text_to_value,
    params_flush,
};

bool CLAP_ABI state_save(const clap_plugin_t* plugin, const clap_ostream_t* stream)
{
    const auto* inst = static_cast<const PluginInstance*>(plugin->plugin_data);
    if (stream == nullptr)
    {
        return false;
    }

    std::vector<std::uint8_t> bytes;
    if (!inst->processor.save_state(bytes))
    {
        return false;
    }

    std::size_t written = 0;
    while (written < bytes.size())
    {
        const std::int64_t n =
            stream->write(stream, bytes.data() + written, bytes.size() - written);
        if (n <= 0)
        {
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    return true;
}

bool CLAP_ABI state_load(const clap_plugin_t* plugin, const clap_istream_t* stream)
{
    auto* inst = static_cast<PluginInstance*>(plugin->plugin_data);
    if (stream == nullptr)
    {
        return false;
    }

    std::vector<std::uint8_t> bytes;
    std::array<std::uint8_t, 4096> chunk{};
    for (;;)
    {
        const std::int64_t n = stream->read(stream, chunk.data(), chunk.size());
        if (n < 0)
        {
            return false;
        }
        if (n == 0)
        {
            break;
        }
        bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + n);
        if (bytes.size() > kMaxAutoEqStateBytes + 4096u)
        {
            return false;
        }
    }

    if (!inst->processor.load_state(bytes.data(), bytes.size()))
    {
        return false;
    }

    if (inst->host != nullptr)
    {
        const auto* host_params = static_cast<const clap_host_params_t*>(
            inst->host->get_extension(inst->host, CLAP_EXT_PARAMS));
        if (host_params != nullptr)
        {
            host_params->rescan(inst->host, CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT);
            host_params->request_flush(inst->host);
        }
        inst->host->request_process(inst->host);
    }
    return true;
}

const clap_plugin_state_t s_state = {
    state_save,
    state_load,
};

bool CLAP_ABI plugin_init(const clap_plugin_t* plugin)
{
    (void)plugin;
    return true;
}

void CLAP_ABI plugin_destroy(const clap_plugin_t* plugin)
{
    auto* inst = static_cast<PluginInstance*>(plugin->plugin_data);
    delete inst;
}

bool CLAP_ABI plugin_activate(const clap_plugin_t* plugin,
                              double sample_rate,
                              std::uint32_t min_frames_count,
                              std::uint32_t max_frames_count)
{
    auto* inst = static_cast<PluginInstance*>(plugin->plugin_data);
    inst->processor.activate(sample_rate, min_frames_count, max_frames_count);
    return true;
}

void CLAP_ABI plugin_deactivate(const clap_plugin_t* plugin)
{
    auto* inst = static_cast<PluginInstance*>(plugin->plugin_data);
    inst->processor.deactivate();
}

bool CLAP_ABI plugin_start_processing(const clap_plugin_t* plugin)
{
    (void)plugin;
    return true;
}

void CLAP_ABI plugin_stop_processing(const clap_plugin_t* plugin)
{
    (void)plugin;
}

void CLAP_ABI plugin_reset(const clap_plugin_t* plugin)
{
    auto* inst = static_cast<PluginInstance*>(plugin->plugin_data);
    inst->processor.reset();
}

clap_process_status CLAP_ABI plugin_process(const clap_plugin_t* plugin,
                                          const clap_process_t* process)
{
    auto* inst = static_cast<PluginInstance*>(plugin->plugin_data);
    if (process == nullptr)
    {
        return CLAP_PROCESS_ERROR;
    }

    if (process->in_events != nullptr)
    {
        const std::uint32_t nev = process->in_events->size(process->in_events);
        for (std::uint32_t i = 0; i < nev; ++i)
        {
            apply_param_event(inst, process->in_events->get(process->in_events, i));
        }
    }

    if (process->audio_inputs_count > 0 && process->audio_outputs_count > 0 &&
        process->audio_inputs != nullptr && process->audio_outputs != nullptr)
    {
        const clap_audio_buffer_t& in_buf = process->audio_inputs[0];
        const clap_audio_buffer_t& out_buf = process->audio_outputs[0];
        const std::uint32_t ch_count = std::min(in_buf.channel_count, out_buf.channel_count);
        inst->processor.process_block(
            in_buf.data32, out_buf.data32, ch_count, process->frames_count);
    }

    return CLAP_PROCESS_CONTINUE;
}

const void* CLAP_ABI plugin_get_extension(const clap_plugin_t* plugin, const char* id)
{
    (void)plugin;
    if (id == nullptr)
    {
        return nullptr;
    }
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0)
    {
        return &s_audio_ports;
    }
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)
    {
        return &s_params;
    }
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)
    {
        return &s_state;
    }
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0)
    {
        return &s_latency;
    }
    return nullptr;
}

void CLAP_ABI plugin_on_main_thread(const clap_plugin_t* plugin)
{
    (void)plugin;
}

std::uint32_t CLAP_ABI factory_get_plugin_count(const clap_plugin_factory_t* factory)
{
    (void)factory;
    return 1u;
}

const clap_plugin_descriptor_t* CLAP_ABI factory_get_plugin_descriptor(
    const clap_plugin_factory_t* factory,
    std::uint32_t index)
{
    (void)factory;
    return (index == 0) ? &s_descriptor : nullptr;
}

const clap_plugin_t* CLAP_ABI factory_create_plugin(const clap_plugin_factory_t* factory,
                                                    const clap_host_t* host,
                                                    const char* plugin_id)
{
    (void)factory;
    if (host == nullptr || plugin_id == nullptr || !clap_version_is_compatible(host->clap_version))
    {
        return nullptr;
    }
    if (std::strcmp(plugin_id, s_descriptor.id) != 0)
    {
        return nullptr;
    }

    auto* inst = new (std::nothrow) PluginInstance();
    if (inst == nullptr)
    {
        return nullptr;
    }

    inst->host = host;
    inst->plugin.desc = &s_descriptor;
    inst->plugin.plugin_data = inst;
    inst->plugin.init = plugin_init;
    inst->plugin.destroy = plugin_destroy;
    inst->plugin.activate = plugin_activate;
    inst->plugin.deactivate = plugin_deactivate;
    inst->plugin.start_processing = plugin_start_processing;
    inst->plugin.stop_processing = plugin_stop_processing;
    inst->plugin.reset = plugin_reset;
    inst->plugin.process = plugin_process;
    inst->plugin.get_extension = plugin_get_extension;
    inst->plugin.on_main_thread = plugin_on_main_thread;
    return &inst->plugin;
}

const clap_plugin_factory_t s_factory = {
    factory_get_plugin_count,
    factory_get_plugin_descriptor,
    factory_create_plugin,
};

} // namespace

bool CLAP_ABI clap_entry_init(const char* plugin_path)
{
    (void)plugin_path;
    return true;
}

void CLAP_ABI clap_entry_deinit()
{
}

const void* CLAP_ABI clap_entry_get_factory(const char* factory_id)
{
    if (factory_id == nullptr)
    {
        return nullptr;
    }
    if (std::strcmp(factory_id, CLAP_PLUGIN_FACTORY_ID) == 0)
    {
        return &s_factory;
    }
    return nullptr;
}

} // namespace auralyze::clap_host
