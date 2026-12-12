#pragma once

#include "auralyze/parametric_eq.hpp"

#include <array>
#include <cstddef>
#include <string_view>

namespace auralyze
{

struct AutoEqPreset
{
    double preamp_db = 0.0;
    std::array<EqBandConfig, kMaxEqBands> bands{};
    std::size_t band_count = 0;
};

struct AutoEqParseResult
{
    bool ok = false;
    AutoEqPreset preset{};
    std::size_t parsed_filters = 0;
    std::size_t skipped_lines = 0;
    std::size_t truncated_filters = 0;
};

[[nodiscard]] AutoEqParseResult parse_autoeq_text(std::string_view text) noexcept;

[[nodiscard]] bool apply_autoeq_preset(ParametricEq& eq,
                                       const AutoEqPreset& preset,
                                       bool immediate = false) noexcept;

} // namespace auralyze
