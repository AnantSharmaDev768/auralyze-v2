#include "studio_model.hpp"
#include "file_dialog.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <numbers>
#include <sstream>

namespace auralyze::studio
{

namespace
{

constexpr std::array<double, kPersonalBands> kDefaultBandFreqs{
    60.0, 150.0, 400.0, 1000.0, 2400.0, 5000.0, 9000.0, 14000.0};

} // namespace

StudioModel::StudioModel() noexcept
{
    for (std::size_t i = 0; i < kPersonalBands; ++i)
    {
        personal_bands_[i].enabled = false;
        personal_bands_[i].params.type = FilterType::Bell;
        personal_bands_[i].params.freq_hz = kDefaultBandFreqs[i];
        personal_bands_[i].params.q = 0.7071067811865476;
        personal_bands_[i].params.gain_db = 0.0;
    }
}

StudioModel::~StudioModel() noexcept
{
    shutdown();
}

void StudioModel::init(double sample_rate, std::size_t num_channels) noexcept
{
    shutdown();

    sample_rate_ = (std::isfinite(sample_rate) && sample_rate > 0.0) ? sample_rate : 48000.0;
    ++eq_curve_version_;
    num_channels_ = std::clamp<std::size_t>(num_channels, 1, kMaxEngineChannels);

    if (!engine_)
    {
        engine_.reset(new (std::nothrow) AuralyzeEngine());
    }
    if (!engine_)
    {
        return;
    }

    spectrum_analyzer_.reset();

    engine_->prepare(sample_rate_, num_channels_, 1.5);
    engine_->apply_master_bypass_immediate(master_bypass_);
    engine_->apply_loudness_match_bypass_immediate(loudness_match_bypass_);
    engine_->limiter().apply_params_immediate({ceiling_db_, release_ms_});
    engine_->personal_eq().apply_preamp_db_immediate(personal_preamp_db_);

    for (std::size_t i = 0; i < kPersonalBands; ++i)
    {
        engine_->personal_eq().apply_band_immediate(i, personal_bands_[i]);
    }

    if (autoeq_preset_.band_count > 0 || autoeq_preset_.preamp_db != 0.0)
    {
        (void)apply_autoeq_preset(engine_->headphone_eq(), autoeq_preset_, true);
    }

    switch (crossfeed_mode_)
    {
    case 1:
        engine_->crossfeed().apply_bypass_immediate(false);
        engine_->crossfeed().apply_params_immediate(
            CrossfeedParams::from_preset(CrossfeedPreset::Subtle));
        break;
    case 2:
        engine_->crossfeed().apply_bypass_immediate(false);
        engine_->crossfeed().apply_params_immediate(
            CrossfeedParams::from_preset(CrossfeedPreset::Medium));
        break;
    case 3:
        engine_->crossfeed().apply_bypass_immediate(false);
        engine_->crossfeed().apply_params_immediate(
            CrossfeedParams::from_preset(CrossfeedPreset::Strong));
        break;
    case 0:
    default:
        engine_->crossfeed().apply_bypass_immediate(true);
        break;
    }

    stop_requested_.store(false, std::memory_order_release);
    try
    {
        audio_thread_ = std::thread([this]() { audio_thread_loop(); });
    }
    catch (...)
    {
    }

#if defined(AURALYZE_HAS_IPC)
    if (ipc_channel_.open_or_create())
    {
        (void)ipc_channel_.acquire_writer_lock();
        if (sync_to_bridge_ && ipc_channel_.is_writer())
        {
            publish_bridge_state();
        }
    }
#endif
}

void StudioModel::start_live_audio() noexcept
{
    if (!engine_)
    {
        init(sample_rate_, num_channels_);
    }
    if (!engine_)
    {
        return;
    }

    stop_headless_thread();

    if (!audio_player_)
    {
        audio_player_.reset(new (std::nothrow) AudioPlayer(engine_.get(), &spectrum_analyzer_));
    }
    if (audio_player_ && audio_player_->start())
    {
        live_audio_active_ = true;
        audio_player_->set_test_tone(preview_tone_enabled_.load(std::memory_order_relaxed));
        return;
    }

    live_audio_active_ = false;
    stop_requested_.store(false, std::memory_order_release);
    try
    {
        audio_thread_ = std::thread([this]() { audio_thread_loop(); });
    }
    catch (...)
    {
    }
}

void StudioModel::stop_headless_thread() noexcept
{
    stop_requested_.store(true, std::memory_order_release);
    if (audio_thread_.joinable())
    {
        audio_thread_.join();
    }
}

void StudioModel::shutdown() noexcept
{
    if (audio_player_)
    {
        audio_player_->stop();
        audio_player_.reset();
    }
    live_audio_active_ = false;
    stop_headless_thread();
#if defined(AURALYZE_HAS_IPC)
    ipc_channel_.release_writer_lock();
    ipc_channel_.close();
#endif
}

void StudioModel::audio_thread_loop() noexcept
{
    constexpr std::size_t kBlockFrames = 128;
    std::array<std::array<float, kBlockFrames>, kMaxEngineChannels> buffers{};
    std::array<float*, kMaxEngineChannels> ptrs{};
    for (std::size_t ch = 0; ch < kMaxEngineChannels; ++ch)
    {
        ptrs[ch] = buffers[ch].data();
    }

    std::size_t phase_sample = 0;
    while (!stop_requested_.load(std::memory_order_acquire))
    {
        const bool tone_on = preview_tone_enabled_.load(std::memory_order_relaxed);
        if (tone_on)
        {
            for (std::size_t n = 0; n < kBlockFrames; ++n)
            {
                const double t = static_cast<double>(phase_sample + n) / sample_rate_;
                const float l = static_cast<float>(
                    0.25 * std::sin(2.0 * std::numbers::pi * 220.0 * t) +
                    0.15 * std::sin(2.0 * std::numbers::pi * 1000.0 * t));
                const float r = static_cast<float>(
                    0.25 * std::sin(2.0 * std::numbers::pi * 220.0 * t) +
                    0.15 * std::cos(2.0 * std::numbers::pi * 1500.0 * t));
                buffers[0][n] = l;
                if (num_channels_ > 1)
                {
                    buffers[1][n] = r;
                }
                for (std::size_t ch = 2; ch < num_channels_; ++ch)
                {
                    buffers[ch][n] = 0.0f;
                }
            }
            phase_sample += kBlockFrames;
        }
        else
        {
            for (std::size_t ch = 0; ch < num_channels_; ++ch)
            {
                buffers[ch].fill(0.0f);
            }
        }

        if (engine_)
        {
            const AudioBufferView<float> view(ptrs.data(), num_channels_, kBlockFrames);
            engine_->process(view);
            if (tone_on)
            {
                for (std::size_t n = 0; n < kBlockFrames; ++n)
                {
                    const float l = buffers[0][n];
                    const float r = (num_channels_ > 1) ? buffers[1][n] : l;
                    spectrum_analyzer_.push_sample(0.5f * (l + r));
                }
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
}

void StudioModel::set_master_bypass(bool bypassed) noexcept
{
    master_bypass_ = bypassed;
    if (engine_)
    {
        (void)engine_->set_master_bypass(bypassed);
    }
    publish_bridge_state();
}

void StudioModel::set_loudness_match_bypass(bool enabled) noexcept
{
    loudness_match_bypass_ = enabled;
    if (engine_)
    {
        (void)engine_->set_loudness_match_bypass(enabled);
    }
    publish_bridge_state();
}

void StudioModel::set_crossfeed_mode(int mode) noexcept
{
    crossfeed_mode_ = std::clamp(mode, 0, 3);
    if (engine_)
    {
        switch (crossfeed_mode_)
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
    publish_bridge_state();
}

void StudioModel::set_limiter_params(double ceiling_db, double release_ms) noexcept
{
    ceiling_db_ = std::isfinite(ceiling_db) ? std::clamp(ceiling_db, -24.0, 0.0) : -0.3;
    release_ms_ = std::isfinite(release_ms) ? std::clamp(release_ms, 5.0, 1000.0) : 50.0;
    if (engine_)
    {
        (void)engine_->limiter().set_params({ceiling_db_, release_ms_});
    }
    publish_bridge_state();
}

void StudioModel::set_personal_preamp_db(double preamp_db) noexcept
{
    personal_preamp_db_ = std::isfinite(preamp_db) ? std::clamp(preamp_db, -24.0, 24.0) : 0.0;
    ++eq_curve_version_;
    if (engine_)
    {
        (void)engine_->personal_eq().set_preamp_db(personal_preamp_db_);
    }
    publish_bridge_state();
}

void StudioModel::set_personal_band(std::size_t band_idx,
                                    bool enabled,
                                    FilterType type,
                                    double freq_hz,
                                    double q,
                                    double gain_db) noexcept
{
    if (band_idx >= kPersonalBands)
    {
        return;
    }

    EqBandConfig cfg{};
    cfg.enabled = enabled;
    cfg.params.type = type;
    cfg.params.freq_hz =
        std::isfinite(freq_hz) ? std::clamp(freq_hz, 20.0, 20000.0) : kDefaultBandFreqs[band_idx];
    cfg.params.q = std::isfinite(q) ? std::clamp(q, 0.05, 50.0) : 0.7071067811865476;
    cfg.params.gain_db = std::isfinite(gain_db) ? std::clamp(gain_db, -24.0, 24.0) : 0.0;

    personal_bands_[band_idx] = cfg;
    ++eq_curve_version_;
    if (engine_)
    {
        (void)engine_->personal_eq().set_band(band_idx, cfg);
    }
    publish_bridge_state();
}

bool StudioModel::load_autoeq_from_text(std::string_view autoeq_text) noexcept
{
    bool all_whitespace = true;
    for (char ch : autoeq_text)
    {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
        {
            all_whitespace = false;
            break;
        }
    }

    if (all_whitespace)
    {
        autoeq_preset_ = AutoEqPreset{};
        ++eq_curve_version_;
        bool applied = true;
        if (engine_)
        {
            applied = apply_autoeq_preset(engine_->headphone_eq(), autoeq_preset_, false);
        }
        try
        {
            autoeq_status_ = "AutoEQ cleared (flat unity)";
        }
        catch (...)
        {
        }
        publish_bridge_state();
        return applied;
    }

    const AutoEqParseResult res = parse_autoeq_text(autoeq_text);
    if (!res.ok)
    {
        try
        {
            autoeq_status_ = "Invalid AutoEQ text";
        }
        catch (...)
        {
        }
        return false;
    }

    autoeq_preset_ = res.preset;
    ++eq_curve_version_;
    bool applied = true;
    if (engine_)
    {
        applied = apply_autoeq_preset(engine_->headphone_eq(), autoeq_preset_, false);
    }

    try
    {
        char buf[128]{};
        std::snprintf(buf,
                      sizeof(buf),
                      "Loaded %zu bands (Preamp %+.1f dB)",
                      autoeq_preset_.band_count,
                      autoeq_preset_.preamp_db);
        autoeq_status_ = buf;
    }
    catch (...)
    {
    }
    publish_bridge_state();
    return applied;
}

bool StudioModel::load_autoeq_from_file(std::string_view file_path) noexcept
{
    try
    {
        const std::string clean_path = sanitize_path(file_path);
        if (clean_path.empty())
        {
            autoeq_status_ = "Failed to open AutoEQ file";
            return false;
        }
        std::ifstream ifs(clean_path, std::ios::binary);
        if (!ifs.is_open())
        {
            autoeq_status_ = "Failed to open AutoEQ file";
            return false;
        }
        std::ostringstream oss;
        oss << ifs.rdbuf();
        return load_autoeq_from_text(oss.str());
    }
    catch (...)
    {
        return false;
    }
}

void StudioModel::sample_combined_eq_curve(std::span<const double> freqs_hz,
                                           std::span<double> out_db) const noexcept
{
    const std::size_t count = std::min(freqs_hz.size(), out_db.size());
    const std::span<const EqBandConfig> hp_bands(
        autoeq_preset_.bands.data(), autoeq_preset_.band_count);
    const std::span<const EqBandConfig> pers_bands(
        personal_bands_.data(), personal_bands_.size());

    for (std::size_t i = 0; i < count; ++i)
    {
        const double f = freqs_hz[i];
        const double hp_db = ParametricEq::evaluate_magnitude_db(
            sample_rate_, autoeq_preset_.preamp_db, hp_bands, f);
        const double pers_db = ParametricEq::evaluate_magnitude_db(
            sample_rate_, personal_preamp_db_, pers_bands, f);
        out_db[i] = hp_db + pers_db;
    }
}

int StudioModel::find_nearest_band_node(double freq_hz,
                                        double gain_db,
                                        double max_freq_ratio,
                                        double max_gain_db) const noexcept
{
    if (!std::isfinite(freq_hz) || freq_hz <= 0.0 || !std::isfinite(gain_db) ||
        max_freq_ratio <= 1.0 || max_gain_db <= 0.0)
    {
        return -1;
    }

    const double log_max_ratio = std::log(max_freq_ratio);
    int best_idx = -1;
    double best_dist_sq = std::numeric_limits<double>::max();

    for (std::size_t i = 0; i < kPersonalBands; ++i)
    {
        const double band_f = personal_bands_[i].params.freq_hz;
        const double band_g = personal_bands_[i].params.gain_db;
        const double ratio = (freq_hz >= band_f) ? (freq_hz / band_f) : (band_f / freq_hz);
        const double dg = std::abs(gain_db - band_g);

        if (ratio <= max_freq_ratio && dg <= max_gain_db)
        {
            const double norm_f = std::log(ratio) / log_max_ratio;
            const double norm_g = dg / max_gain_db;
            const double dist_sq = norm_f * norm_f + norm_g * norm_g;
            if (dist_sq < best_dist_sq)
            {
                best_dist_sq = dist_sq;
                best_idx = static_cast<int>(i);
            }
        }
    }

    return best_idx;
}

bool StudioModel::load_audio_file(std::string_view path) noexcept
{
    if (!audio_player_)
    {
        return false;
    }
    try
    {
        const std::string clean_path = sanitize_path(path);
        return audio_player_->load_audio_file(clean_path);
    }
    catch (...)
    {
        return false;
    }
}

void StudioModel::set_audio_playing(bool playing) noexcept
{
    if (audio_player_)
    {
        audio_player_->set_playing(playing);
    }
}

bool StudioModel::is_audio_playing() const noexcept
{
    return audio_player_ ? audio_player_->is_playing() : false;
}

void StudioModel::set_preview_tone(bool enabled) noexcept
{
    preview_tone_enabled_.store(enabled, std::memory_order_relaxed);
    if (audio_player_)
    {
        audio_player_->set_test_tone(enabled);
        if (enabled && !audio_player_->has_file_loaded())
        {
            audio_player_->set_playing(true);
        }
    }
}

bool StudioModel::preview_tone_enabled() const noexcept
{
    return preview_tone_enabled_.load(std::memory_order_relaxed);
}

bool StudioModel::is_live_audio_active() const noexcept
{
    return live_audio_active_ && audio_player_ && audio_player_->is_device_running();
}

const std::string& StudioModel::audio_status() const noexcept
{
    return audio_player_ ? audio_player_->status_text() : fallback_audio_status_;
}

void StudioModel::start_calibration() noexcept
{
    calibrator_.reset();
    audition_calibration_candidate(false);
}

void StudioModel::audition_calibration_candidate(bool use_b) noexcept
{
    calibration_audition_b_ = use_b;
    if (!engine_)
    {
        return;
    }

    const PersonalProfile cand = use_b ? calibrator_.candidate_b() : calibrator_.candidate_a();
    set_master_bypass(false);
    cand.apply_to_engine(*engine_, false);
}

void StudioModel::submit_calibration_choice(AbChoice choice) noexcept
{
    calibrator_.submit_choice(choice);
    if (!calibrator_.is_complete())
    {
        audition_calibration_candidate(false);
    }
}

void StudioModel::apply_calibrated_profile() noexcept
{
    const PersonalProfile prof = calibrator_.final_profile();
    const auto bands = prof.to_eq_bands();

    personal_preamp_db_ = prof.loudness_comp_preamp_db;
    for (std::size_t i = 0; i < bands.size(); ++i)
    {
        personal_bands_[i] = bands[i];
    }
    for (std::size_t i = bands.size(); i < kPersonalBands; ++i)
    {
        personal_bands_[i].enabled = false;
        personal_bands_[i].params.gain_db = 0.0;
    }
    crossfeed_mode_ = prof.crossfeed_mode;
    ++eq_curve_version_;

    if (engine_)
    {
        set_master_bypass(false);
        prof.apply_to_engine(*engine_, false);
    }
    publish_bridge_state();
}

void StudioModel::start_blind_ab(std::uint64_t seed, std::size_t num_trials) noexcept
{
    blind_ab_.start(seed, num_trials);
    set_loudness_match_bypass(true);
    audition_blind_slot(true);
}

void StudioModel::audition_blind_slot(bool listen_x) noexcept
{
    blind_listening_x_ = listen_x;
    const bool x_is_proc = blind_ab_.current_trial_x_is_processed();
    const bool want_processed = listen_x ? x_is_proc : !x_is_proc;
    set_master_bypass(!want_processed);
}

void StudioModel::submit_blind_vote(bool chose_x) noexcept
{
    blind_ab_.submit_vote(chose_x);
    if (!blind_ab_.is_complete())
    {
        audition_blind_slot(true);
    }
}

EngineTelemetry StudioModel::latest_telemetry() const noexcept
{
    return engine_ ? engine_->telemetry() : EngineTelemetry{};
}

void StudioModel::set_sync_to_bridge(bool enabled) noexcept
{
    sync_to_bridge_ = enabled;
#if defined(AURALYZE_HAS_IPC)
    if (sync_to_bridge_)
    {
        if (!ipc_channel_.is_open())
        {
            (void)ipc_channel_.open_or_create();
        }
        if (!ipc_channel_.is_writer())
        {
            (void)ipc_channel_.acquire_writer_lock();
        }
        publish_bridge_state();
    }
#endif
}

bool StudioModel::bridge_active() const noexcept
{
#if defined(AURALYZE_HAS_IPC)
    return ipc_channel_.is_bridge_live();
#else
    return false;
#endif
}

bool StudioModel::bridge_read_only() const noexcept
{
#if defined(AURALYZE_HAS_IPC)
    return ipc_channel_.is_open() && !ipc_channel_.is_writer();
#else
    return false;
#endif
}

EngineTelemetry StudioModel::active_telemetry() const noexcept
{
#if defined(AURALYZE_HAS_IPC)
    // Single-consumer enforcement: only writer Studio calls read_telemetry().
    if (sync_to_bridge_ && ipc_channel_.is_writer() && ipc_channel_.is_bridge_live())
    {
        auralyze::ipc::TelemetrySnapshot snap{};
        if (ipc_channel_.read_telemetry(snap) && snap.bridge_active != 0)
        {
            EngineTelemetry tel{};
            tel.input_peak_dbfs = snap.input_peak_dbfs;
            tel.output_peak_dbfs = snap.output_peak_dbfs;
            tel.limiter_gr_db = snap.limiter_gr_db;
            tel.dry_rms_dbfs = snap.dry_rms_dbfs;
            tel.wet_rms_dbfs = snap.wet_rms_dbfs;
            tel.ab_match_gain_db = snap.ab_match_gain_db;
            return tel;
        }
    }
#endif
    return latest_telemetry();
}

void StudioModel::pump_bridge_spectrum() noexcept
{
#if defined(AURALYZE_HAS_IPC)
    // Single-consumer enforcement: only writer Studio consumes SPSC audio ring.
    if (!sync_to_bridge_ || !ipc_channel_.is_writer() || !bridge_active())
    {
        return;
    }

    while (true)
    {
        const std::size_t n = ipc_channel_.read_mono_audio(
            bridge_audio_scratch_.data(),
            bridge_audio_scratch_.size());
        if (n == 0)
        {
            break;
        }
        for (std::size_t i = 0; i < n; ++i)
        {
            spectrum_analyzer_.push_sample(bridge_audio_scratch_[i]);
        }
        if (n < bridge_audio_scratch_.size())
        {
            break;
        }
    }
#endif
}

double StudioModel::spectrum_sample_rate() const noexcept
{
#if defined(AURALYZE_HAS_IPC)
    if (sync_to_bridge_ && ipc_channel_.is_writer() && ipc_channel_.is_bridge_live())
    {
        auralyze::ipc::TelemetrySnapshot snap{};
        if (ipc_channel_.read_telemetry(snap) && snap.bridge_active != 0 && snap.sample_rate > 0)
        {
            return static_cast<double>(snap.sample_rate);
        }
    }
#endif
    return sample_rate_;
}

void StudioModel::publish_bridge_state() noexcept
{
#if defined(AURALYZE_HAS_IPC)
    if (!sync_to_bridge_)
    {
        return;
    }
    if (!ipc_channel_.is_open() && !ipc_channel_.open_or_create())
    {
        return;
    }
    if (!ipc_channel_.is_writer())
    {
        return;
    }

    auralyze::ipc::ControlPayload payload{};
    payload.sequence = ++control_publish_seq_;
    payload.master_bypass = master_bypass_ ? 1 : 0;
    payload.loudness_match_bypass = loudness_match_bypass_ ? 1 : 0;
    payload.crossfeed_mode = static_cast<std::uint8_t>(crossfeed_mode_);
    payload.limiter_ceiling_db = ceiling_db_;
    payload.limiter_release_ms = release_ms_;
    payload.personal_preamp_db = personal_preamp_db_;
    payload.personal_band_count = static_cast<std::uint32_t>(kPersonalBands);

    for (std::size_t i = 0; i < kPersonalBands; ++i)
    {
        payload.personal_bands[i].enabled = personal_bands_[i].enabled ? 1 : 0;
        payload.personal_bands[i].filter_type =
            static_cast<std::uint8_t>(personal_bands_[i].params.type);
        payload.personal_bands[i].freq_hz = personal_bands_[i].params.freq_hz;
        payload.personal_bands[i].q = personal_bands_[i].params.q;
        payload.personal_bands[i].gain_db = personal_bands_[i].params.gain_db;
    }

    payload.autoeq_preamp_db = autoeq_preset_.preamp_db;
    const std::size_t autoeq_count =
        std::min<std::size_t>(autoeq_preset_.band_count, auralyze::ipc::kIpcMaxAutoEqBands);
    payload.autoeq_band_count = static_cast<std::uint32_t>(autoeq_count);
    for (std::size_t i = 0; i < autoeq_count; ++i)
    {
        payload.autoeq_bands[i].enabled = autoeq_preset_.bands[i].enabled ? 1u : 0u;
        payload.autoeq_bands[i].filter_type =
            static_cast<std::uint8_t>(autoeq_preset_.bands[i].params.type);
        payload.autoeq_bands[i].freq_hz = autoeq_preset_.bands[i].params.freq_hz;
        payload.autoeq_bands[i].q = autoeq_preset_.bands[i].params.q;
        payload.autoeq_bands[i].gain_db = autoeq_preset_.bands[i].params.gain_db;
    }

    ipc_channel_.publish_control(payload);
#endif
}

const EqBandConfig& StudioModel::personal_band(std::size_t band_idx) const noexcept
{
    const std::size_t safe_idx = (band_idx < kPersonalBands) ? band_idx : 0;
    return personal_bands_[safe_idx];
}

} // namespace auralyze::studio
