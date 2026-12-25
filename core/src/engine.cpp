#include "auralyze/engine.hpp"
#include "auralyze/denormal_guard.hpp"

#include <algorithm>
#include <cmath>

namespace auralyze
{

namespace
{

constexpr double kMinDbFloor = -120.0;
constexpr double kBypassRampSec = 0.010;
constexpr double kMatchGainTauSec = 0.15;
constexpr double kRmsTauSec = 0.40;
constexpr double kSilenceGatePower = 1e-6; // -60 dBFS power threshold
constexpr double kMinMatchGain = 0.125;
constexpr double kMaxMatchGain = 4.0;

[[nodiscard]] double linear_to_dbfs(double linear) noexcept
{
    if (!std::isfinite(linear) || linear <= 1e-6)
    {
        return kMinDbFloor;
    }
    return std::max(kMinDbFloor, 20.0 * std::log10(linear));
}

[[nodiscard]] double power_to_dbfs(double power) noexcept
{
    if (!std::isfinite(power) || power <= 1e-12)
    {
        return kMinDbFloor;
    }
    return std::max(kMinDbFloor, 10.0 * std::log10(power));
}

} // namespace

void AuralyzeEngine::prepare(double sample_rate,
                             std::size_t num_channels,
                             double limiter_lookahead_ms) noexcept
{
    EngineState& s = state_.value;
    s.sample_rate = (std::isfinite(sample_rate) && sample_rate > 0.0) ? sample_rate : 48000.0;
    s.num_channels = std::clamp<std::size_t>(num_channels, 1, kMaxEngineChannels);

    headphone_eq_.prepare(s.sample_rate, s.num_channels);
    personal_eq_.prepare(s.sample_rate, s.num_channels);
    crossfeed_.prepare(s.sample_rate);
    limiter_.prepare(s.sample_rate, s.num_channels, limiter_lookahead_ms);

    s.dry_delay_samples = limiter_.latency_samples();
    s.rms_alpha = 1.0 - std::exp(-1.0 / (kRmsTauSec * s.sample_rate));

    s.master_bypass_smoother.reset(s.sample_rate, kBypassRampSec);
    s.master_bypass_smoother.set_current_and_target(s.master_bypassed ? 0.0 : 1.0);

    s.match_gain_smoother.reset(s.sample_rate, kMatchGainTauSec, 1e-6);

    reset();
}

void AuralyzeEngine::reset() noexcept
{
    headphone_eq_.reset();
    personal_eq_.reset();
    crossfeed_.reset();
    limiter_.reset();

    EngineState& s = state_.value;
    for (auto& ring : s.dry_delay)
    {
        ring.fill(0.0);
    }
    s.dry_delay_pos = 0;
    s.p_dry = 0.0;
    s.p_wet = 0.0;
    s.match_gain_smoother.set_current_and_target(1.0);

    telemetry_.value.input_peak_dbfs.store(kMinDbFloor, std::memory_order_relaxed);
    telemetry_.value.output_peak_dbfs.store(kMinDbFloor, std::memory_order_relaxed);
    telemetry_.value.limiter_gr_db.store(0.0, std::memory_order_relaxed);
    telemetry_.value.dry_rms_dbfs.store(kMinDbFloor, std::memory_order_relaxed);
    telemetry_.value.wet_rms_dbfs.store(kMinDbFloor, std::memory_order_relaxed);
    telemetry_.value.ab_match_gain_db.store(0.0, std::memory_order_relaxed);
}

bool AuralyzeEngine::load_headphone_autoeq(std::string_view autoeq_text, bool immediate) noexcept
{
    const AutoEqParseResult parsed = parse_autoeq_text(autoeq_text);
    if (!parsed.ok)
    {
        return false;
    }
    return apply_autoeq_preset(headphone_eq_, parsed.preset, immediate);
}

bool AuralyzeEngine::set_master_bypass(bool bypassed) noexcept
{
    EngineCommand cmd{};
    cmd.kind = EngineCommand::Kind::SetMasterBypass;
    cmd.flag = bypassed;
    return command_queue_.try_push(cmd);
}

bool AuralyzeEngine::set_loudness_match_bypass(bool enabled) noexcept
{
    EngineCommand cmd{};
    cmd.kind = EngineCommand::Kind::SetLoudnessMatchBypass;
    cmd.flag = enabled;
    return command_queue_.try_push(cmd);
}

bool AuralyzeEngine::post_reset() noexcept
{
    EngineCommand cmd{};
    cmd.kind = EngineCommand::Kind::ResetState;
    return command_queue_.try_push(cmd);
}

void AuralyzeEngine::apply_master_bypass_immediate(bool bypassed) noexcept
{
    EngineState& s = state_.value;
    s.master_bypassed = bypassed;
    s.master_bypass_smoother.set_current_and_target(s.master_bypassed ? 0.0 : 1.0);
}

void AuralyzeEngine::apply_loudness_match_bypass_immediate(bool enabled) noexcept
{
    state_.value.loudness_match_enabled = enabled;
}

EngineTelemetry AuralyzeEngine::telemetry() const noexcept
{
    EngineTelemetry snap{};
    snap.input_peak_dbfs = telemetry_.value.input_peak_dbfs.load(std::memory_order_relaxed);
    snap.output_peak_dbfs = telemetry_.value.output_peak_dbfs.load(std::memory_order_relaxed);
    snap.limiter_gr_db = telemetry_.value.limiter_gr_db.load(std::memory_order_relaxed);
    snap.dry_rms_dbfs = telemetry_.value.dry_rms_dbfs.load(std::memory_order_relaxed);
    snap.wet_rms_dbfs = telemetry_.value.wet_rms_dbfs.load(std::memory_order_relaxed);
    snap.ab_match_gain_db = telemetry_.value.ab_match_gain_db.load(std::memory_order_relaxed);
    return snap;
}

void AuralyzeEngine::process(AudioBufferView<float> buffer) noexcept
{
    process_impl(buffer);
}

void AuralyzeEngine::process(AudioBufferView<double> buffer) noexcept
{
    process_impl(buffer);
}

template <typename SampleType>
void AuralyzeEngine::process_impl(AudioBufferView<SampleType> buffer) noexcept
{
    ScopedDenormalGuard guard;

    drain_commands();

    EngineState& s = state_.value;
    const std::size_t channels = std::min(buffer.num_channels(), s.num_channels);
    const std::size_t total_frames = buffer.num_frames();
    if (channels == 0 || total_frames == 0)
    {
        return;
    }

    double input_peak = 0.0;
    double output_peak = 0.0;
    double min_limiter_gr_db = 0.0;
    bool output_had_non_finite = false;

    std::size_t offset = 0;
    while (offset < total_frames)
    {
        const std::size_t chunk_frames = std::min(kEngineBlockSize, total_frames - offset);
        const AudioBufferView<SampleType> chunk = buffer.slice(offset, chunk_frames);

        std::array<SampleType*, kMaxEngineChannels> out_ptrs{};
        std::array<double*, kMaxEngineChannels> wet_ptrs{};
        for (std::size_t ch = 0; ch < channels; ++ch)
        {
            out_ptrs[ch] = chunk.channel_span(ch).data();
            wet_ptrs[ch] = s.wet_scratch[ch].data();
        }

        // 3a. Sanitize non-finite inputs to 0.0 before any filter/RMS stage,
        //     track input peak, and populate aligned dry_scratch & wet_scratch.
        for (std::size_t n = 0; n < chunk_frames; ++n)
        {
            for (std::size_t ch = 0; ch < channels; ++ch)
            {
                const SampleType* src = out_ptrs[ch];
                double x = (src != nullptr) ? static_cast<double>(src[n]) : 0.0;
                if (!std::isfinite(x))
                {
                    x = 0.0;
                }

                const double ax = std::abs(x);
                if (ax > input_peak)
                {
                    input_peak = ax;
                }

                s.dry_scratch[ch][n] = x;
                s.wet_scratch[ch][n] = x;
            }
        }

        // 3b. Run zero-latency DSP stages (Headphone AutoEQ, Personal EQ, Crossfeed)
        //     in 64-bit double precision BEFORE the loudness-matched A/B mix.
        const AudioBufferView<double> wet_view(wet_ptrs.data(), channels, chunk_frames);
        headphone_eq_.process(wet_view);
        personal_eq_.process(wet_view);
        crossfeed_.process(wet_view);

        // 3c. Update sample-aligned leaky RMS trackers and mix dry/wet into wet_scratch
        //     so the lookahead limiter always protects the final output stage.
        const double inv_channels = 1.0 / static_cast<double>(channels);
        const double rms_alpha = s.rms_alpha;

        for (std::size_t n = 0; n < chunk_frames; ++n)
        {
            double dry_sq_sum = 0.0;
            double wet_sq_sum = 0.0;
            for (std::size_t ch = 0; ch < channels; ++ch)
            {
                const double d = s.dry_scratch[ch][n];
                const double w = s.wet_scratch[ch][n];
                dry_sq_sum += d * d;
                wet_sq_sum += w * w;
            }

            s.p_dry += rms_alpha * (dry_sq_sum * inv_channels - s.p_dry);
            s.p_wet += rms_alpha * (wet_sq_sum * inv_channels - s.p_wet);

            if (s.p_dry > kSilenceGatePower && s.p_wet > kSilenceGatePower)
            {
                const double target_match =
                    std::clamp(std::sqrt(s.p_wet / s.p_dry), kMinMatchGain, kMaxMatchGain);
                s.match_gain_smoother.set_target(target_match);
            }

            const double wet_mix = s.master_bypass_smoother.next();
            const double match_gain = s.match_gain_smoother.next();

            for (std::size_t ch = 0; ch < channels; ++ch)
            {
                const double dry = s.dry_scratch[ch][n];
                const double wet = s.wet_scratch[ch][n];
                const double dry_ref = s.loudness_match_enabled ? (dry * match_gain) : dry;

                double mixed = 0.0;
                if (wet_mix >= 1.0)
                {
                    mixed = wet;
                }
                else if (wet_mix <= 0.0)
                {
                    mixed = dry_ref;
                }
                else
                {
                    mixed = wet * wet_mix + dry_ref * (1.0 - wet_mix);
                }

                s.wet_scratch[ch][n] = std::isfinite(mixed) ? mixed : 0.0;
            }
        }

        // 3d. Apply lookahead limiter AFTER loudness-matched A/B mix so no host
        //     or bypass state can exceed the configured ceiling.
        limiter_.process(wet_view);

        const double block_gr_db = limiter_.current_gain_reduction_db();
        if (block_gr_db < min_limiter_gr_db)
        {
            min_limiter_gr_db = block_gr_db;
        }

        // 3e. Output sanitizer: replace any non-finite output with 0.0 (flagging state reset)
        //     and clamp finite samples to [-1.0, 1.0].
        for (std::size_t n = 0; n < chunk_frames; ++n)
        {
            for (std::size_t ch = 0; ch < channels; ++ch)
            {
                SampleType* dst = out_ptrs[ch];
                if (dst == nullptr)
                {
                    continue;
                }

                double out = s.wet_scratch[ch][n];
                if (!std::isfinite(out))
                {
                    out = 0.0;
                    output_had_non_finite = true;
                }
                else if (out > 1.0)
                {
                    out = 1.0;
                }
                else if (out < -1.0)
                {
                    out = -1.0;
                }

                const double aout = std::abs(out);
                if (aout > output_peak)
                {
                    output_peak = aout;
                }

                dst[n] = static_cast<SampleType>(out);
            }
        }

        offset += chunk_frames;
    }

    if (output_had_non_finite)
    {
        reset();
        return;
    }

    // 4. Publish relaxed UI telemetry
    telemetry_.value.input_peak_dbfs.store(linear_to_dbfs(input_peak), std::memory_order_relaxed);
    telemetry_.value.output_peak_dbfs.store(linear_to_dbfs(output_peak), std::memory_order_relaxed);
    telemetry_.value.limiter_gr_db.store(min_limiter_gr_db, std::memory_order_relaxed);
    telemetry_.value.dry_rms_dbfs.store(power_to_dbfs(s.p_dry), std::memory_order_relaxed);
    telemetry_.value.wet_rms_dbfs.store(power_to_dbfs(s.p_wet), std::memory_order_relaxed);
    telemetry_.value.ab_match_gain_db.store(
        s.loudness_match_enabled ? linear_to_dbfs(s.match_gain_smoother.current()) : 0.0,
        std::memory_order_relaxed);
}

void AuralyzeEngine::drain_commands() noexcept
{
    EngineCommand cmd{};
    while (command_queue_.try_pop(cmd))
    {
        handle_command(cmd);
    }
}

void AuralyzeEngine::handle_command(const EngineCommand& cmd) noexcept
{
    EngineState& s = state_.value;
    switch (cmd.kind)
    {
    case EngineCommand::Kind::SetMasterBypass:
        s.master_bypassed = cmd.flag;
        s.master_bypass_smoother.set_target(s.master_bypassed ? 0.0 : 1.0);
        break;

    case EngineCommand::Kind::SetLoudnessMatchBypass:
        s.loudness_match_enabled = cmd.flag;
        break;

    case EngineCommand::Kind::ResetState:
        reset();
        break;
    }
}

} // namespace auralyze
