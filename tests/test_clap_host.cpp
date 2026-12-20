#include "plugin_entry.hpp"

#ifdef _MSC_VER
    #pragma warning(push, 0)
#endif
#include <clap/clap.h>
#ifdef _MSC_VER
    #pragma warning(pop)
#endif

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace auralyze::clap_host
{
const void* CLAP_ABI clap_entry_get_factory(const char* factory_id);
}

namespace
{

constexpr double kSampleRate = 48000.0;

TEST(ClapHostTest, ActivatesProcessesBlocksRespectsCeilingAndRoundTripsState)
{
    auto proc = std::make_unique<auralyze::clap_host::ClapProcessor>();

    const std::string autoeq_txt =
        "Preamp: -4.0 dB\n"
        "Filter 1: ON LSC Fc 105 Hz Gain 4.0 dB Q 0.71\n"
        "Filter 2: ON PK Fc 1500 Hz Gain 3.0 dB Q 1.8\n";
    ASSERT_TRUE(proc->load_autoeq_preset(autoeq_txt));
    proc->set_band(0, true, auralyze::FilterType::Bell, 250.0, 1.5, 4.0);
    proc->set_crossfeed_preset(2); // Medium
    proc->set_ceiling_db(-0.5);
    proc->set_loudness_match_bypass(true);
    proc->set_bypass(false);

    proc->activate(kSampleRate, 64, 512);
    ASSERT_EQ(proc->latency_samples(), 72u);

    constexpr std::uint32_t kBlockFrames = 128;
    constexpr std::uint32_t kNumBlocks = 24;
    const double ceiling_lin = std::pow(10.0, -0.5 / 20.0);

    std::array<float, kBlockFrames> in_l{};
    std::array<float, kBlockFrames> in_r{};
    std::array<float, kBlockFrames> out_l{};
    std::array<float, kBlockFrames> out_r{};

    float* in_ptrs[2]{in_l.data(), in_r.data()};
    float* out_ptrs[2]{out_l.data(), out_r.data()};

    for (std::uint32_t blk = 0; blk < kNumBlocks; ++blk)
    {
        for (std::uint32_t n = 0; n < kBlockFrames; ++n)
        {
            const std::size_t idx = static_cast<std::size_t>(blk) * kBlockFrames + n;
            const double t = static_cast<double>(idx) / kSampleRate;
            in_l[n] = static_cast<float>(1.5 * std::sin(2.0 * std::numbers::pi * 120.0 * t) +
                                         0.8 * std::sin(2.0 * std::numbers::pi * 1500.0 * t));
            in_r[n] = static_cast<float>(1.2 * std::cos(2.0 * std::numbers::pi * 250.0 * t));
        }

        proc->process_block(in_ptrs, out_ptrs, 2, kBlockFrames);

        for (std::uint32_t n = 0; n < kBlockFrames; ++n)
        {
            ASSERT_TRUE(std::isfinite(out_l[n]));
            ASSERT_TRUE(std::isfinite(out_r[n]));
            EXPECT_LE(std::abs(static_cast<double>(out_l[n])), ceiling_lin + 1e-5);
            EXPECT_LE(std::abs(static_cast<double>(out_r[n])), ceiling_lin + 1e-5);
        }
    }

    // State save / load round-trip
    std::vector<std::uint8_t> saved;
    ASSERT_TRUE(proc->save_state(saved));
    ASSERT_FALSE(saved.empty());

    auto restored = std::make_unique<auralyze::clap_host::ClapProcessor>();
    ASSERT_TRUE(restored->load_state(saved.data(), saved.size()));
    restored->activate(kSampleRate, 64, 512);

    EXPECT_FALSE(restored->bypassed());
    EXPECT_TRUE(restored->loudness_match_bypass());
    EXPECT_EQ(restored->crossfeed_preset(), 2u);
    EXPECT_DOUBLE_EQ(restored->ceiling_db(), -0.5);
    EXPECT_TRUE(restored->band_config(0).enabled);
    EXPECT_DOUBLE_EQ(restored->band_config(0).params.freq_hz, 250.0);
    EXPECT_DOUBLE_EQ(restored->band_config(0).params.q, 1.5);
    EXPECT_DOUBLE_EQ(restored->band_config(0).params.gain_db, 4.0);
    EXPECT_EQ(restored->autoeq_text(), autoeq_txt);

    restored->deactivate();
    proc->deactivate();

    // Verify CLAP_EXT_LATENCY plugin delay compensation (PDC) reporting
    const auto* factory = static_cast<const clap_plugin_factory_t*>(
        auralyze::clap_host::clap_entry_get_factory(CLAP_PLUGIN_FACTORY_ID));
    ASSERT_NE(factory, nullptr);
    const clap_plugin_descriptor_t* desc = factory->get_plugin_descriptor(factory, 0);
    ASSERT_NE(desc, nullptr);

    clap_host_t dummy_host{};
    dummy_host.clap_version = CLAP_VERSION_INIT;
    dummy_host.get_extension = [](const clap_host_t*, const char*) -> const void* { return nullptr; };
    dummy_host.request_restart = [](const clap_host_t*) {};
    dummy_host.request_process = [](const clap_host_t*) {};
    dummy_host.request_callback = [](const clap_host_t*) {};

    const clap_plugin_t* plugin = factory->create_plugin(factory, &dummy_host, desc->id);
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->init(plugin));
    ASSERT_TRUE(plugin->activate(plugin, kSampleRate, 64, 512));

    const auto* latency = static_cast<const clap_plugin_latency_t*>(
        plugin->get_extension(plugin, CLAP_EXT_LATENCY));
    ASSERT_NE(latency, nullptr);
    ASSERT_NE(latency->get, nullptr);
    EXPECT_EQ(latency->get(plugin), 72u);

    plugin->deactivate(plugin);
    plugin->destroy(plugin);
}

} // namespace
