#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <vector>

namespace
{

struct WavData
{
    std::uint16_t format_tag = 0;
    std::uint16_t channels = 0;
    std::uint32_t sample_rate = 0;
    std::uint16_t bits_per_sample = 0;
    std::vector<float> samples;
};

void write_u16_le(std::ofstream& out, std::uint16_t v)
{
    const char buf[2]{static_cast<char>(v & 0xFFu), static_cast<char>((v >> 8) & 0xFFu)};
    out.write(buf, 2);
}

void write_u32_le(std::ofstream& out, std::uint32_t v)
{
    const char buf[4]{
        static_cast<char>(v & 0xFFu),
        static_cast<char>((v >> 8) & 0xFFu),
        static_cast<char>((v >> 16) & 0xFFu),
        static_cast<char>((v >> 24) & 0xFFu),
    };
    out.write(buf, 4);
}

std::uint16_t read_u16_le(const std::uint8_t* p)
{
    return static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t read_u32_le(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

bool write_pcm16_wav(const std::filesystem::path& path,
                     std::uint32_t sample_rate,
                     std::uint16_t channels,
                     const std::vector<std::int16_t>& interleaved)
{
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open())
    {
        return false;
    }

    const std::uint32_t data_bytes = static_cast<std::uint32_t>(interleaved.size() * 2);
    const std::uint32_t riff_size = 36u + data_bytes;

    out.write("RIFF", 4);
    write_u32_le(out, riff_size);
    out.write("WAVE", 4);

    out.write("fmt ", 4);
    write_u32_le(out, 16u);
    write_u16_le(out, 1u); // PCM
    write_u16_le(out, channels);
    write_u32_le(out, sample_rate);
    write_u32_le(out, sample_rate * channels * 2u);
    write_u16_le(out, static_cast<std::uint16_t>(channels * 2u));
    write_u16_le(out, 16u);

    out.write("data", 4);
    write_u32_le(out, data_bytes);
    out.write(reinterpret_cast<const char*>(interleaved.data()),
              static_cast<std::streamsize>(data_bytes));

    return out.good();
}

bool read_f32_wav(const std::filesystem::path& path, WavData& out_wav)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open())
    {
        return false;
    }
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0)
    {
        return false;
    }

    bool got_fmt = false;
    bool got_data = false;
    std::size_t pos = 12;
    while (pos + 8 <= bytes.size())
    {
        const std::uint32_t chunk_size = read_u32_le(bytes.data() + pos + 4);
        const std::size_t payload = pos + 8;
        if (payload + chunk_size > bytes.size())
        {
            return false;
        }

        if (std::memcmp(bytes.data() + pos, "fmt ", 4) == 0 && chunk_size >= 16)
        {
            out_wav.format_tag = read_u16_le(bytes.data() + payload);
            out_wav.channels = read_u16_le(bytes.data() + payload + 2);
            out_wav.sample_rate = read_u32_le(bytes.data() + payload + 4);
            out_wav.bits_per_sample = read_u16_le(bytes.data() + payload + 14);
            got_fmt = true;
        }
        else if (std::memcmp(bytes.data() + pos, "data", 4) == 0)
        {
            if (chunk_size % 4 != 0)
            {
                return false;
            }
            const std::size_t count = chunk_size / 4;
            out_wav.samples.resize(count);
            std::memcpy(out_wav.samples.data(), bytes.data() + payload, chunk_size);
            got_data = true;
        }

        pos = payload + chunk_size + (chunk_size & 1u);
    }

    return got_fmt && got_data;
}

TEST(CliE2ETest, ProcessSubcommandPreservesExactFrameCountAndProducesValidAudio)
{
    const auto temp_dir = std::filesystem::temp_directory_path();
    const auto in_wav = temp_dir / "auralyze_cli_test_in.wav";
    const auto out_wav = temp_dir / "auralyze_cli_test_out.wav";
    const auto autoeq_file = temp_dir / "auralyze_cli_test_autoeq.txt";

    constexpr std::uint32_t kSampleRate = 48000;
    constexpr std::uint16_t kChannels = 2;
    constexpr std::size_t kFrames = 48000; // 1 second

    std::vector<std::int16_t> pcm_in(kFrames * kChannels);
    for (std::size_t n = 0; n < kFrames; ++n)
    {
        const double t = static_cast<double>(n) / static_cast<double>(kSampleRate);
        const double l = 0.5 * std::sin(2.0 * std::numbers::pi * 440.0 * t);
        const double r = 0.5 * std::sin(2.0 * std::numbers::pi * 880.0 * t);
        pcm_in[n * 2 + 0] = static_cast<std::int16_t>(l * 32767.0);
        pcm_in[n * 2 + 1] = static_cast<std::int16_t>(r * 32767.0);
    }
    ASSERT_TRUE(write_pcm16_wav(in_wav, kSampleRate, kChannels, pcm_in));

    {
        std::ofstream eq_out(autoeq_file, std::ios::binary);
        ASSERT_TRUE(eq_out.is_open());
        eq_out << "Preamp: -3.5 dB\n"
               << "Filter 1: ON LSC Fc 105 Hz Gain 3.5 dB Q 0.71\n"
               << "Filter 2: ON PK Fc 1800 Hz Gain 2.0 dB Q 1.5\n";
    }

    const std::string cmd =
#ifdef _WIN32
        "\"\"" + std::string(AURALYZE_CLI_PATH) + "\" process \"" +
        in_wav.string() + "\" \"" + out_wav.string() + "\" --autoeq \"" +
        autoeq_file.string() + "\" --crossfeed medium --ceiling -0.3 --format f32\"";
#else
        "\"" + std::string(AURALYZE_CLI_PATH) + "\" process \"" +
        in_wav.string() + "\" \"" + out_wav.string() + "\" --autoeq \"" +
        autoeq_file.string() + "\" --crossfeed medium --ceiling -0.3 --format f32";
#endif

    const int exit_code = std::system(cmd.c_str());
    EXPECT_EQ(exit_code, 0);

    WavData wav_out{};
    ASSERT_TRUE(read_f32_wav(out_wav, wav_out));
    EXPECT_EQ(wav_out.format_tag, 3u); // IEEE float
    EXPECT_EQ(wav_out.channels, kChannels);
    EXPECT_EQ(wav_out.sample_rate, kSampleRate);
    EXPECT_EQ(wav_out.bits_per_sample, 32u);
    ASSERT_EQ(wav_out.samples.size(), kFrames * kChannels);

    double sum_sq = 0.0;
    for (const float s : wav_out.samples)
    {
        ASSERT_TRUE(std::isfinite(s));
        sum_sq += static_cast<double>(s) * static_cast<double>(s);
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(wav_out.samples.size()));
    EXPECT_GT(rms, 0.05);

    std::error_code ec;
    std::filesystem::remove(in_wav, ec);
    std::filesystem::remove(out_wav, ec);
    std::filesystem::remove(autoeq_file, ec);
}

} // namespace
