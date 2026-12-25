#include "auralyze/engine.hpp"

#ifdef _MSC_VER
    #pragma warning(push, 0)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wall"
    #pragma GCC diagnostic ignored "-Wextra"
    #pragma GCC diagnostic ignored "-Wpedantic"
#endif

#include <dr_wav.h>

#ifdef _MSC_VER
    #pragma warning(pop)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numbers>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{

enum class OutputFormat
{
    F32,
    Pcm24,
    Pcm16
};

enum class CrossfeedMode
{
    Off,
    Subtle,
    Medium,
    Strong
};

void print_usage()
{
    std::cerr << "Usage:\n"
              << "  auralyze_cli process <input.wav> <output.wav> [options]\n"
              << "    --autoeq <file.txt>                  Load AutoEQ profile\n"
              << "    --crossfeed <off|subtle|medium|strong>  (default: off)\n"
              << "    --ceiling <dB>                       Limiter ceiling (default: -0.3)\n"
              << "    --preamp <dB>                        Extra preamp (default: 0.0)\n"
              << "    --lookahead <ms>                     Limiter lookahead (default: 1.5)\n"
              << "    --format <f32|pcm24|pcm16>           Output WAV format (default: f32)\n\n"
              << "  auralyze_cli bench [--sr 48000] [--block 128] [--seconds 30]\n";
}

bool parse_double_arg(const char* str, double& out)
{
    if (str == nullptr || *str == '\0')
    {
        return false;
    }
    char* end = nullptr;
    const double val = std::strtod(str, &end);
    if (end == str || *end != '\0' || !std::isfinite(val))
    {
        return false;
    }
    out = val;
    return true;
}

bool parse_size_arg(const char* str, std::size_t& out)
{
    if (str == nullptr || *str == '\0' || *str == '-')
    {
        return false;
    }
    char* end = nullptr;
    const unsigned long long val = std::strtoull(str, &end, 10);
    if (end == str || *end != '\0' || val == 0)
    {
        return false;
    }
    out = static_cast<std::size_t>(val);
    return true;
}

bool read_text_file(const std::string& path, std::string& out_text)
{
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open())
    {
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out_text = oss.str();
    return true;
}

void configure_ten_band_eq(auralyze::ParametricEq& eq, double preamp_db)
{
    eq.apply_preamp_db_immediate(preamp_db);
    const std::array<auralyze::EqBandConfig, 10> bands{{
        {true, {auralyze::FilterType::LowShelf, 105.0, 0.71, 4.5}},
        {true, {auralyze::FilterType::Bell, 220.0, 1.2, -2.5}},
        {true, {auralyze::FilterType::Bell, 480.0, 1.8, 1.5}},
        {true, {auralyze::FilterType::Bell, 950.0, 2.0, -1.8}},
        {true, {auralyze::FilterType::Bell, 1800.0, 2.2, 2.8}},
        {true, {auralyze::FilterType::Bell, 3200.0, 2.6, -3.1}},
        {true, {auralyze::FilterType::Bell, 4700.0, 3.0, 1.9}},
        {true, {auralyze::FilterType::Bell, 6200.0, 3.5, -4.0}},
        {true, {auralyze::FilterType::HighShelf, 9500.0, 0.71, 1.5}},
        {true, {auralyze::FilterType::Bell, 14000.0, 1.1, -1.2}},
    }};
    for (std::size_t i = 0; i < bands.size(); ++i)
    {
        eq.apply_band_immediate(i, bands[i]);
    }
}

int run_process(int argc, char** argv)
{
    if (argc < 4)
    {
        print_usage();
        return 1;
    }

    const std::string input_path = argv[2];
    const std::string output_path = argv[3];

    std::string autoeq_path;
    CrossfeedMode crossfeed_mode = CrossfeedMode::Off;
    double ceiling_db = -0.3;
    double preamp_db = 0.0;
    double lookahead_ms = 1.5;
    OutputFormat format = OutputFormat::F32;

    for (int i = 4; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        auto require_value = [&](const char*& val) -> bool {
            if (i + 1 >= argc)
            {
                std::cerr << "Missing value for option: " << arg << '\n';
                return false;
            }
            val = argv[++i];
            return true;
        };

        const char* val = nullptr;
        if (arg == "--autoeq")
        {
            if (!require_value(val))
            {
                return 1;
            }
            autoeq_path = val;
        }
        else if (arg == "--crossfeed")
        {
            if (!require_value(val))
            {
                return 1;
            }
            const std::string_view mode(val);
            if (mode == "off")
            {
                crossfeed_mode = CrossfeedMode::Off;
            }
            else if (mode == "subtle")
            {
                crossfeed_mode = CrossfeedMode::Subtle;
            }
            else if (mode == "medium")
            {
                crossfeed_mode = CrossfeedMode::Medium;
            }
            else if (mode == "strong")
            {
                crossfeed_mode = CrossfeedMode::Strong;
            }
            else
            {
                std::cerr << "Invalid --crossfeed value: " << mode << '\n';
                return 1;
            }
        }
        else if (arg == "--ceiling")
        {
            if (!require_value(val) || !parse_double_arg(val, ceiling_db))
            {
                std::cerr << "Invalid --ceiling value\n";
                return 1;
            }
        }
        else if (arg == "--preamp")
        {
            if (!require_value(val) || !parse_double_arg(val, preamp_db))
            {
                std::cerr << "Invalid --preamp value\n";
                return 1;
            }
        }
        else if (arg == "--lookahead")
        {
            if (!require_value(val) || !parse_double_arg(val, lookahead_ms) || lookahead_ms < 0.0)
            {
                std::cerr << "Invalid --lookahead value\n";
                return 1;
            }
        }
        else if (arg == "--format")
        {
            if (!require_value(val))
            {
                return 1;
            }
            const std::string_view fmt(val);
            if (fmt == "f32")
            {
                format = OutputFormat::F32;
            }
            else if (fmt == "pcm24")
            {
                format = OutputFormat::Pcm24;
            }
            else if (fmt == "pcm16")
            {
                format = OutputFormat::Pcm16;
            }
            else
            {
                std::cerr << "Invalid --format value: " << fmt << '\n';
                return 1;
            }
        }
        else
        {
            std::cerr << "Unknown option: " << arg << '\n';
            return 1;
        }
    }

    unsigned int channels = 0;
    unsigned int sample_rate = 0;
    drwav_uint64 total_frames_u64 = 0;
    float* raw_input = drwav_open_file_and_read_pcm_frames_f32(
        input_path.c_str(), &channels, &sample_rate, &total_frames_u64, nullptr);
    if (raw_input == nullptr)
    {
        std::cerr << "Failed to open or decode input WAV: " << input_path << '\n';
        return 1;
    }

    struct DrWavDeleter
    {
        void operator()(float* p) const noexcept { drwav_free(p, nullptr); }
    };
    std::unique_ptr<float, DrWavDeleter> input_guard(raw_input);

    if (channels == 0 || channels > auralyze::kMaxEngineChannels || sample_rate == 0 ||
        total_frames_u64 == 0)
    {
        std::cerr << "Unsupported WAV geometry (channels=" << channels
                  << ", sr=" << sample_rate << ", frames=" << total_frames_u64 << ")\n";
        return 1;
    }

    const std::size_t total_frames = static_cast<std::size_t>(total_frames_u64);

    auto engine = std::make_unique<auralyze::AuralyzeEngine>();
    engine->prepare(static_cast<double>(sample_rate), channels, lookahead_ms);

    if (!autoeq_path.empty())
    {
        std::string autoeq_text;
        if (!read_text_file(autoeq_path, autoeq_text))
        {
            std::cerr << "Failed to read AutoEQ file: " << autoeq_path << '\n';
            return 1;
        }
        if (!engine->load_headphone_autoeq(autoeq_text, true))
        {
            std::cerr << "Failed to parse AutoEQ file: " << autoeq_path << '\n';
            return 1;
        }
    }

    engine->personal_eq().apply_preamp_db_immediate(preamp_db);

    switch (crossfeed_mode)
    {
    case CrossfeedMode::Off:
        engine->crossfeed().apply_bypass_immediate(true);
        break;
    case CrossfeedMode::Subtle:
        engine->crossfeed().apply_bypass_immediate(false);
        engine->crossfeed().apply_params_immediate(
            auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Subtle));
        break;
    case CrossfeedMode::Medium:
        engine->crossfeed().apply_bypass_immediate(false);
        engine->crossfeed().apply_params_immediate(
            auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Medium));
        break;
    case CrossfeedMode::Strong:
        engine->crossfeed().apply_bypass_immediate(false);
        engine->crossfeed().apply_params_immediate(
            auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Strong));
        break;
    }

    engine->limiter().apply_params_immediate({ceiling_db, 50.0});

    const std::size_t latency = engine->latency_samples();
    const std::size_t padded_frames = total_frames + latency;
    constexpr std::size_t kBlockFrames = 128;

    std::vector<std::array<float, kBlockFrames>> planar_block(channels);
    std::vector<float*> planar_ptrs(channels, nullptr);
    for (unsigned int ch = 0; ch < channels; ++ch)
    {
        planar_ptrs[ch] = planar_block[ch].data();
    }

    std::vector<float> output_interleaved(total_frames * channels, 0.0f);

    double max_input_peak = 0.0;
    double max_output_peak = 0.0;
    double max_limiter_gr_db = 0.0;

    const auto t_start = std::chrono::steady_clock::now();

    std::size_t frame_cursor = 0;
    while (frame_cursor < padded_frames)
    {
        const std::size_t chunk = std::min(kBlockFrames, padded_frames - frame_cursor);

        for (std::size_t i = 0; i < chunk; ++i)
        {
            const std::size_t src_idx = frame_cursor + i;
            if (src_idx < total_frames)
            {
                const float* src_frame = raw_input + src_idx * channels;
                for (unsigned int ch = 0; ch < channels; ++ch)
                {
                    const float s = src_frame[ch];
                    planar_block[ch][i] = s;
                    const double as = std::abs(static_cast<double>(s));
                    if (as > max_input_peak)
                    {
                        max_input_peak = as;
                    }
                }
            }
            else
            {
                for (unsigned int ch = 0; ch < channels; ++ch)
                {
                    planar_block[ch][i] = 0.0f;
                }
            }
        }

        engine->process(auralyze::AudioBufferView<float>(planar_ptrs.data(), channels, chunk));

        const double block_gr = engine->telemetry().limiter_gr_db;
        if (block_gr < max_limiter_gr_db)
        {
            max_limiter_gr_db = block_gr;
        }

        for (std::size_t i = 0; i < chunk; ++i)
        {
            const std::size_t out_timeline_idx = frame_cursor + i;
            if (out_timeline_idx >= latency)
            {
                const std::size_t dst_idx = out_timeline_idx - latency;
                if (dst_idx < total_frames)
                {
                    float* dst_frame = output_interleaved.data() + dst_idx * channels;
                    for (unsigned int ch = 0; ch < channels; ++ch)
                    {
                        const float s = planar_block[ch][i];
                        dst_frame[ch] = s;
                        const double as = std::abs(static_cast<double>(s));
                        if (as > max_output_peak)
                        {
                            max_output_peak = as;
                        }
                    }
                }
            }
        }

        frame_cursor += chunk;
    }

    const auto t_end = std::chrono::steady_clock::now();
    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(t_end - t_start).count();

    drwav_data_format out_fmt{};
    out_fmt.container = drwav_container_riff;
    out_fmt.channels = channels;
    out_fmt.sampleRate = sample_rate;

    if (format == OutputFormat::F32)
    {
        out_fmt.format = DR_WAVE_FORMAT_IEEE_FLOAT;
        out_fmt.bitsPerSample = 32;
    }
    else if (format == OutputFormat::Pcm24)
    {
        out_fmt.format = DR_WAVE_FORMAT_PCM;
        out_fmt.bitsPerSample = 24;
    }
    else
    {
        out_fmt.format = DR_WAVE_FORMAT_PCM;
        out_fmt.bitsPerSample = 16;
    }

    drwav wav_out{};
    if (!drwav_init_file_write(&wav_out, output_path.c_str(), &out_fmt, nullptr))
    {
        std::cerr << "Failed to open output WAV for writing: " << output_path << '\n';
        return 1;
    }

    drwav_uint64 written_frames = 0;
    if (format == OutputFormat::F32)
    {
        written_frames =
            drwav_write_pcm_frames(&wav_out, total_frames, output_interleaved.data());
    }
    else if (format == OutputFormat::Pcm16)
    {
        std::vector<drwav_int16> pcm16(output_interleaved.size());
        drwav_f32_to_s16(pcm16.data(), output_interleaved.data(), output_interleaved.size());
        written_frames = drwav_write_pcm_frames(&wav_out, total_frames, pcm16.data());
    }
    else
    {
        std::vector<std::uint8_t> pcm24(output_interleaved.size() * 3);
        for (std::size_t i = 0; i < output_interleaved.size(); ++i)
        {
            const double clamped =
                std::clamp(static_cast<double>(output_interleaved[i]), -1.0, 1.0);
            const long long scaled = std::llround(clamped * 8388607.0);
            const std::int32_t q = static_cast<std::int32_t>(
                std::clamp<long long>(scaled, -8388608LL, 8388607LL));
            pcm24[i * 3 + 0] = static_cast<std::uint8_t>(q & 0xFF);
            pcm24[i * 3 + 1] = static_cast<std::uint8_t>((q >> 8) & 0xFF);
            pcm24[i * 3 + 2] = static_cast<std::uint8_t>((q >> 16) & 0xFF);
        }
        written_frames = drwav_write_pcm_frames(&wav_out, total_frames, pcm24.data());
    }

    drwav_uninit(&wav_out);

    if (written_frames != total_frames)
    {
        std::cerr << "Failed to write all output WAV frames\n";
        return 1;
    }

    const double duration_sec = static_cast<double>(total_frames) / static_cast<double>(sample_rate);
    const double speed_rt =
        (elapsed_ms > 0.0) ? (duration_sec / (elapsed_ms * 0.001)) : 0.0;
    auto to_dbfs = [](double peak) {
        return (peak > 1e-6) ? std::max(-120.0, 20.0 * std::log10(peak)) : -120.0;
    };

    std::cout << std::fixed << std::setprecision(2)
              << "Auralyze Offline Process Summary\n"
              << "  Sample Rate    : " << sample_rate << " Hz\n"
              << "  Channels       : " << channels << "\n"
              << "  Duration       : " << duration_sec << " s (" << total_frames << " frames)\n"
              << "  Input Peak     : " << to_dbfs(max_input_peak) << " dBFS\n"
              << "  Output Peak    : " << to_dbfs(max_output_peak) << " dBFS\n"
              << "  Max Limiter GR : " << max_limiter_gr_db << " dB\n"
              << "  Elapsed        : " << elapsed_ms << " ms (" << speed_rt << "x real-time)\n";

    return 0;
}

struct BenchMetrics
{
    std::string name;
    double ns_per_sample = 0.0;
    double us_per_block = 0.0;
    double cpu_percent = 0.0;
    double x_realtime = 0.0;
};

BenchMetrics run_bench_scenario(const std::string& name,
                                double sample_rate,
                                std::size_t block_size,
                                std::size_t total_frames,
                                const std::vector<float>& src_l,
                                const std::vector<float>& src_r,
                                const std::function<void(auralyze::AuralyzeEngine&)>& setup_fn)
{
    auto engine = std::make_unique<auralyze::AuralyzeEngine>();
    engine->prepare(sample_rate, 2, 1.5);
    setup_fn(*engine);

    std::vector<float> work_l = src_l;
    std::vector<float> work_r = src_r;
    float* ptrs[2]{work_l.data(), work_r.data()};
    auralyze::AudioBufferView<float> view(ptrs, 2, total_frames);

    // Warmup pass (1 second)
    const std::size_t warmup_frames =
        std::min(total_frames, static_cast<std::size_t>(sample_rate));
    for (std::size_t off = 0; off < warmup_frames; off += block_size)
    {
        const std::size_t chunk = std::min(block_size, warmup_frames - off);
        engine->process(view.slice(off, chunk));
    }

    // Restore clean input buffer for timed run
    std::copy(src_l.begin(), src_l.end(), work_l.begin());
    std::copy(src_r.begin(), src_r.end(), work_r.begin());

    std::size_t num_blocks = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (std::size_t off = 0; off < total_frames; off += block_size)
    {
        const std::size_t chunk = std::min(block_size, total_frames - off);
        engine->process(view.slice(off, chunk));
        ++num_blocks;
    }
    const auto t1 = std::chrono::steady_clock::now();

    const double elapsed_ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    const double elapsed_sec = elapsed_ns * 1e-9;
    const double audio_sec = static_cast<double>(total_frames) / sample_rate;

    BenchMetrics m{};
    m.name = name;
    m.ns_per_sample = elapsed_ns / static_cast<double>(total_frames);
    m.us_per_block = (elapsed_ns * 1e-3) / static_cast<double>(num_blocks);
    m.cpu_percent = (elapsed_sec / audio_sec) * 100.0;
    m.x_realtime = audio_sec / elapsed_sec;
    return m;
}

double measure_coherent_thdn_db(const std::vector<float>& buf,
                                std::size_t start,
                                std::size_t n_eval,
                                double w0)
{
    double sum_cos = 0.0;
    double sum_sin = 0.0;
    for (std::size_t i = 0; i < n_eval; ++i)
    {
        const double y = static_cast<double>(buf[start + i]);
        const double phase = w0 * static_cast<double>(i);
        sum_cos += y * std::cos(phase);
        sum_sin += y * std::sin(phase);
    }

    const double a = (2.0 / static_cast<double>(n_eval)) * sum_cos;
    const double b = (2.0 / static_cast<double>(n_eval)) * sum_sin;

    double fund_pow = 0.0;
    double noise_pow = 0.0;
    for (std::size_t i = 0; i < n_eval; ++i)
    {
        const double y = static_cast<double>(buf[start + i]);
        const double phase = w0 * static_cast<double>(i);
        const double s_fund = a * std::cos(phase) + b * std::sin(phase);
        const double err = y - s_fund;
        fund_pow += s_fund * s_fund;
        noise_pow += err * err;
    }

    const double ratio = noise_pow / std::max(fund_pow, 1e-30);
    return 10.0 * std::log10(std::max(ratio, 1e-18));
}

struct SignalIntegrityBench
{
    double raw_f32_ref_db = 0.0;
    double static_eq_db = 0.0;
    double active_limiter_thdn_db = 0.0;
    double active_limiter_gr_db = 0.0;
    double dynamic_limiter_thdn_db = 0.0;
    double dynamic_limiter_gr_db = 0.0;
};

SignalIntegrityBench measure_signal_integrity(double sample_rate)
{
    SignalIntegrityBench out{};
    const std::size_t n_eval = static_cast<std::size_t>(sample_rate); // 1.0 s -> exact 1 kHz bin
    const double w0 = 2.0 * std::numbers::pi * 1000.0 / sample_rate;
    constexpr std::size_t kBlock = 128;

    // (a) Raw float32 input reference vs static linear 10-band EQ pass-through (1 kHz, -6 dBFS)
    {
        const double amp = std::pow(10.0, -6.0 / 20.0);
        std::vector<float> ref_l(n_eval);
        for (std::size_t n = 0; n < n_eval; ++n)
        {
            ref_l[n] = static_cast<float>(amp * std::sin(w0 * static_cast<double>(n)));
        }
        out.raw_f32_ref_db = measure_coherent_thdn_db(ref_l, 0, n_eval, w0);

        auto engine = std::make_unique<auralyze::AuralyzeEngine>();
        engine->prepare(sample_rate, 2, 1.5);
        configure_ten_band_eq(engine->headphone_eq(), -4.5);
        engine->crossfeed().apply_bypass_immediate(true);
        engine->limiter().apply_bypass_immediate(true);

        const std::size_t latency = engine->latency_samples();
        const std::size_t settle = static_cast<std::size_t>(sample_rate); // 1.0 s settle
        const std::size_t total = settle + n_eval + latency;
        std::vector<float> buf_l(total);
        std::vector<float> buf_r(total);
        for (std::size_t n = 0; n < total; ++n)
        {
            const float s = static_cast<float>(amp * std::sin(w0 * static_cast<double>(n)));
            buf_l[n] = s;
            buf_r[n] = s;
        }
        float* ptrs[2]{buf_l.data(), buf_r.data()};
        auralyze::AudioBufferView<float> view(ptrs, 2, total);
        for (std::size_t off = 0; off < total; off += kBlock)
        {
            engine->process(view.slice(off, std::min(kBlock, total - off)));
        }
        out.static_eq_db = measure_coherent_thdn_db(buf_l, latency + settle, n_eval, w0);
    }

    // (b) Active limiter THD+N (1 kHz, 0 dBFS input, -6.0 dBFS ceiling -> 6 dB active GR)
    {
        auto engine = std::make_unique<auralyze::AuralyzeEngine>();
        engine->prepare(sample_rate, 2, 1.5);
        engine->crossfeed().apply_bypass_immediate(true);
        engine->limiter().apply_bypass_immediate(false);
        engine->limiter().apply_params_immediate({-6.0, 50.0});

        const std::size_t latency = engine->latency_samples();
        const std::size_t settle = static_cast<std::size_t>(sample_rate); // 1.0 s settle
        const std::size_t total = settle + n_eval + latency;
        std::vector<float> buf_l(total);
        std::vector<float> buf_r(total);
        for (std::size_t n = 0; n < total; ++n)
        {
            const float s = static_cast<float>(std::sin(w0 * static_cast<double>(n)));
            buf_l[n] = s;
            buf_r[n] = s;
        }
        float* ptrs[2]{buf_l.data(), buf_r.data()};
        auralyze::AudioBufferView<float> view(ptrs, 2, total);
        for (std::size_t off = 0; off < total; off += kBlock)
        {
            engine->process(view.slice(off, std::min(kBlock, total - off)));
            const double gr = engine->telemetry().limiter_gr_db;
            if (gr < out.active_limiter_gr_db)
            {
                out.active_limiter_gr_db = gr;
            }
        }
        out.active_limiter_thdn_db =
            measure_coherent_thdn_db(buf_l, latency + settle, n_eval, w0);
    }

    // (c) Dynamic active limiter THD+N (100 Hz, 0 dBFS in, -6.0 dBFS ceiling, 50 ms release)
    //     At 100 Hz, half-period is 5.0 ms > 1.5 ms lookahead so release modulation occurs.
    {
        const double w100 = 2.0 * std::numbers::pi * 100.0 / sample_rate;
        auto engine = std::make_unique<auralyze::AuralyzeEngine>();
        engine->prepare(sample_rate, 2, 1.5);
        engine->crossfeed().apply_bypass_immediate(true);
        engine->limiter().apply_bypass_immediate(false);
        engine->limiter().apply_params_immediate({-6.0, 50.0});

        const std::size_t latency = engine->latency_samples();
        const std::size_t settle = static_cast<std::size_t>(sample_rate); // 1.0 s settle
        const std::size_t total = settle + n_eval + latency;
        std::vector<float> buf_l(total);
        std::vector<float> buf_r(total);
        for (std::size_t n = 0; n < total; ++n)
        {
            const float s = static_cast<float>(std::sin(w100 * static_cast<double>(n)));
            buf_l[n] = s;
            buf_r[n] = s;
        }
        float* ptrs[2]{buf_l.data(), buf_r.data()};
        auralyze::AudioBufferView<float> view(ptrs, 2, total);
        for (std::size_t off = 0; off < total; off += kBlock)
        {
            engine->process(view.slice(off, std::min(kBlock, total - off)));
            const double gr = engine->telemetry().limiter_gr_db;
            if (gr < out.dynamic_limiter_gr_db)
            {
                out.dynamic_limiter_gr_db = gr;
            }
        }
        out.dynamic_limiter_thdn_db =
            measure_coherent_thdn_db(buf_l, latency + settle, n_eval, w100);
    }

    return out;
}

const char* compiler_flags_summary()
{
#if defined(_MSC_VER)
    #if defined(NDEBUG)
    return "MSVC Release (/O2 /Ob2 /DNDEBUG /MD /W4 /WX)";
    #else
    return "MSVC Debug (/Od /MDd /W4 /WX)";
    #endif
#elif defined(__clang__)
    #if defined(NDEBUG)
    return "Clang Release (-O2/-O3 -DNDEBUG -Wall -Wextra -Wpedantic -Werror)";
    #else
    return "Clang Debug (-Wall -Wextra -Wpedantic -Werror)";
    #endif
#elif defined(__GNUC__)
    #if defined(NDEBUG)
    return "GCC Release (-O2/-O3 -DNDEBUG -Wall -Wextra -Wpedantic -Werror)";
    #else
    return "GCC Debug (-Wall -Wextra -Wpedantic -Werror)";
    #endif
#else
    return "Unknown compiler";
#endif
}

int run_bench(int argc, char** argv)
{
    std::size_t sr_u = 48000;
    std::size_t block_size = 128;
    std::size_t seconds = 30;

    for (int i = 2; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        auto require_value = [&](const char*& val) -> bool {
            if (i + 1 >= argc)
            {
                std::cerr << "Missing value for option: " << arg << '\n';
                return false;
            }
            val = argv[++i];
            return true;
        };

        const char* val = nullptr;
        if (arg == "--sr")
        {
            if (!require_value(val) || !parse_size_arg(val, sr_u))
            {
                std::cerr << "Invalid --sr value\n";
                return 1;
            }
        }
        else if (arg == "--block")
        {
            if (!require_value(val) || !parse_size_arg(val, block_size))
            {
                std::cerr << "Invalid --block value\n";
                return 1;
            }
        }
        else if (arg == "--seconds")
        {
            if (!require_value(val) || !parse_size_arg(val, seconds))
            {
                std::cerr << "Invalid --seconds value\n";
                return 1;
            }
        }
        else
        {
            std::cerr << "Unknown option: " << arg << '\n';
            return 1;
        }
    }

    const double sample_rate = static_cast<double>(sr_u);
    const std::size_t total_frames = sr_u * seconds;

    std::vector<float> src_l(total_frames);
    std::vector<float> src_r(total_frames);
    std::uint32_t rng = 0x5A17C0DEu;
    for (std::size_t n = 0; n < total_frames; ++n)
    {
        rng = rng * 1664525u + 1013904223u;
        const double noise =
            (static_cast<double>(rng) / static_cast<double>(0xFFFFFFFFu) - 0.5) * 0.05;
        const double t = static_cast<double>(n) / sample_rate;
        src_l[n] = static_cast<float>(0.45 * std::sin(2.0 * std::numbers::pi * 110.0 * t) +
                                      0.35 * std::sin(2.0 * std::numbers::pi * 1000.0 * t) +
                                      noise);
        src_r[n] = static_cast<float>(0.40 * std::sin(2.0 * std::numbers::pi * 220.0 * t) +
                                      0.35 * std::cos(2.0 * std::numbers::pi * 4500.0 * t) -
                                      noise);
    }

    std::vector<BenchMetrics> results;
    results.push_back(run_bench_scenario(
        "10-band AutoEQ only",
        sample_rate,
        block_size,
        total_frames,
        src_l,
        src_r,
        [](auralyze::AuralyzeEngine& eng) {
            configure_ten_band_eq(eng.headphone_eq(), -4.5);
            eng.crossfeed().apply_bypass_immediate(true);
            eng.limiter().apply_bypass_immediate(true);
        }));

    results.push_back(run_bench_scenario(
        "Full Chain (10-band AutoEQ + Crossfeed + 1.5ms Limiter)",
        sample_rate,
        block_size,
        total_frames,
        src_l,
        src_r,
        [](auralyze::AuralyzeEngine& eng) {
            configure_ten_band_eq(eng.headphone_eq(), -4.5);
            eng.crossfeed().apply_bypass_immediate(false);
            eng.crossfeed().apply_params_immediate(
                auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Medium));
            eng.limiter().apply_bypass_immediate(false);
            eng.limiter().apply_params_immediate({-0.3, 50.0});
        }));

    results.push_back(run_bench_scenario(
        "Worst-Case Chain (32-band EQ + Crossfeed + 1.5ms Limiter)",
        sample_rate,
        block_size,
        total_frames,
        src_l,
        src_r,
        [](auralyze::AuralyzeEngine& eng) {
            eng.headphone_eq().apply_preamp_db_immediate(-6.0);
            for (std::size_t b = 0; b < auralyze::kMaxEqBands; ++b)
            {
                const double freq = 40.0 * std::pow(400.0, static_cast<double>(b) / 31.0);
                const double gain = ((b % 2) == 0) ? 1.5 : -1.5;
                eng.headphone_eq().apply_band_immediate(
                    b, {true, {auralyze::FilterType::Bell, freq, 2.0, gain}});
            }
            eng.crossfeed().apply_bypass_immediate(false);
            eng.crossfeed().apply_params_immediate(
                auralyze::CrossfeedParams::from_preset(auralyze::CrossfeedPreset::Strong));
            eng.limiter().apply_bypass_immediate(false);
            eng.limiter().apply_params_immediate({-0.3, 50.0});
        }));

    const double budget_us = (static_cast<double>(block_size) / sample_rate) * 1e6;
    const std::size_t warmup_blocks =
        std::min(total_frames, sr_u) / std::max<std::size_t>(block_size, 1);
    const SignalIntegrityBench sig = measure_signal_integrity(sample_rate);

    std::cout << "Auralyze Benchmark (" << sr_u << " Hz, block=" << block_size
              << ", duration=" << seconds << " s, block budget=" << std::fixed
              << std::setprecision(2) << budget_us << " us)\n";
    std::cout << "Methodology: single-threaded (1 logical core), CPU % = wall_time / audio_duration "
                 "(normalized to block budget), warm-up = " << warmup_blocks
              << " blocks (1.0 s excluded), compiler = " << compiler_flags_summary() << '\n';
    std::cout << std::left << std::setw(58) << "Scenario"
              << std::right << std::setw(12) << "ns/sample"
              << std::setw(14) << "us/block"
              << std::setw(10) << "CPU %"
              << std::setw(14) << "x real-time" << '\n';
    std::cout << std::string(108, '-') << '\n';

    for (const auto& r : results)
    {
        std::cout << std::left << std::setw(58) << r.name
                  << std::right << std::fixed << std::setprecision(2)
                  << std::setw(12) << r.ns_per_sample
                  << std::setw(14) << r.us_per_block
                  << std::setw(9) << r.cpu_percent << '%'
                  << std::setw(13) << r.x_realtime << 'x' << '\n';
    }

    std::cout << std::string(108, '-') << '\n';
    std::cout << std::fixed << std::setprecision(2)
              << "Signal Integrity (coherent least-squares residual, f32 I/O):\n"
              << "  (a) Raw float32 Input Reference Noise Floor (1 kHz, -6 dBFS)     : "
              << sig.raw_f32_ref_db << " dB\n"
              << "  (a) Static Linear 10-Band EQ Pass-Through   (1 kHz, -6 dBFS)     : "
              << sig.static_eq_db << " dB\n"
              << "  (b) Steady-State Limiter THD+N (1 kHz, 0 dBFS in, -6 dBFS ceil,\n"
              << "      1.5 ms lookahead > 0.5 ms half-period, GR="
              << sig.active_limiter_gr_db << " dB)           : "
              << sig.active_limiter_thdn_db << " dB\n"
              << "  (c) Dynamic Active Limiter THD+N (100 Hz, 0 dBFS in, -6 dBFS ceil,\n"
              << "      50 ms rel, 1.5 ms lookahead < 5.0 ms half-period, GR="
              << sig.dynamic_limiter_gr_db << " dB): "
              << sig.dynamic_limiter_thdn_db << " dB\n";

    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        print_usage();
        return 1;
    }

    const std::string_view cmd = argv[1];
    if (cmd == "process")
    {
        return run_process(argc, argv);
    }
    if (cmd == "bench")
    {
        return run_bench(argc, argv);
    }

    std::cerr << "Unknown subcommand: " << cmd << '\n';
    print_usage();
    return 1;
}
