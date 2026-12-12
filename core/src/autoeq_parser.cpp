#include "auralyze/autoeq_parser.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <string_view>

namespace auralyze
{

namespace
{

constexpr double kDefaultQ = 0.7071067811865476;
constexpr double kMinPreampDb = -48.0;
constexpr double kMaxPreampDb = 24.0;

constexpr bool is_ascii_space(char c) noexcept
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

constexpr bool is_ascii_digit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

constexpr char ascii_tolower(char c) noexcept
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string_view trim(std::string_view sv) noexcept
{
    while (!sv.empty() && is_ascii_space(sv.front()))
    {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_ascii_space(sv.back()))
    {
        sv.remove_suffix(1);
    }
    return sv;
}

bool iequals(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size())
    {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        if (ascii_tolower(a[i]) != ascii_tolower(b[i]))
        {
            return false;
        }
    }
    return true;
}

bool istarts_with(std::string_view sv, std::string_view prefix) noexcept
{
    if (sv.size() < prefix.size())
    {
        return false;
    }
    return iequals(sv.substr(0, prefix.size()), prefix);
}

std::string_view next_token(std::string_view& rest) noexcept
{
    rest = trim(rest);
    if (rest.empty())
    {
        return {};
    }

    std::size_t len = 0;
    while (len < rest.size() && !is_ascii_space(rest[len]))
    {
        ++len;
    }

    const std::string_view token = rest.substr(0, len);
    rest.remove_prefix(len);
    rest = trim(rest);
    return token;
}

bool parse_double_token(std::string_view token, double& out) noexcept
{
    if (token.empty())
    {
        return false;
    }

    if (token.front() == '+')
    {
        token.remove_prefix(1);
        if (token.empty() || (!is_ascii_digit(token.front()) && token.front() != '.'))
        {
            return false;
        }
    }

    double parsed = 0.0;
    const char* begin = token.data();
    const char* end = token.data() + token.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end || !std::isfinite(parsed))
    {
        return false;
    }

    out = parsed;
    return true;
}

bool is_digits_only(std::string_view sv) noexcept
{
    if (sv.empty())
    {
        return false;
    }
    for (const char c : sv)
    {
        if (!is_ascii_digit(c))
        {
            return false;
        }
    }
    return true;
}

bool map_filter_type(std::string_view tok, FilterType& out_type, bool& out_requires_gain) noexcept
{
    if (iequals(tok, "PK"))
    {
        out_type = FilterType::Bell;
        out_requires_gain = true;
        return true;
    }
    if (iequals(tok, "LSC") || iequals(tok, "LS") || iequals(tok, "LSQ"))
    {
        out_type = FilterType::LowShelf;
        out_requires_gain = true;
        return true;
    }
    if (iequals(tok, "HSC") || iequals(tok, "HS") || iequals(tok, "HSQ"))
    {
        out_type = FilterType::HighShelf;
        out_requires_gain = true;
        return true;
    }
    if (iequals(tok, "LP") || iequals(tok, "LPQ"))
    {
        out_type = FilterType::LowPass;
        out_requires_gain = false;
        return true;
    }
    if (iequals(tok, "HP") || iequals(tok, "HPQ"))
    {
        out_type = FilterType::HighPass;
        out_requires_gain = false;
        return true;
    }
    if (iequals(tok, "NO"))
    {
        out_type = FilterType::Notch;
        out_requires_gain = false;
        return true;
    }
    if (iequals(tok, "BP"))
    {
        out_type = FilterType::BandPass;
        out_requires_gain = false;
        return true;
    }
    if (iequals(tok, "AP"))
    {
        out_type = FilterType::AllPass;
        out_requires_gain = false;
        return true;
    }
    return false;
}

bool parse_preamp_line(std::string_view line, double& out_preamp_db) noexcept
{
    if (!istarts_with(line, "Preamp:"))
    {
        return false;
    }

    std::string_view rest = line.substr(7);
    const std::string_view val_tok = next_token(rest);
    if (val_tok.empty())
    {
        return false;
    }

    double val = 0.0;
    if (!parse_double_token(val_tok, val))
    {
        // Support compact "<val>dB" without intervening space
        if (val_tok.size() > 2 && iequals(val_tok.substr(val_tok.size() - 2), "dB"))
        {
            if (!parse_double_token(val_tok.substr(0, val_tok.size() - 2), val))
            {
                return false;
            }
        }
        else
        {
            return false;
        }
    }
    else
    {
        const std::string_view unit_tok = next_token(rest);
        if (!unit_tok.empty() && !iequals(unit_tok, "dB"))
        {
            return false;
        }
    }

    if (!rest.empty())
    {
        return false;
    }

    out_preamp_db = std::clamp(val, kMinPreampDb, kMaxPreampDb);
    return true;
}

bool parse_filter_line(std::string_view line, EqBandConfig& out_band) noexcept
{
    std::string_view rest = line;
    const std::string_view head = next_token(rest);

    if (iequals(head, "Filter:"))
    {
        // "Filter: ON ..."
    }
    else if (iequals(head, "Filter"))
    {
        const std::string_view idx_tok = next_token(rest);
        if (idx_tok.empty())
        {
            return false;
        }

        if (idx_tok.back() == ':')
        {
            const std::string_view digits = idx_tok.substr(0, idx_tok.size() - 1);
            if (!digits.empty() && !is_digits_only(digits))
            {
                return false;
            }
        }
        else if (is_digits_only(idx_tok))
        {
            const std::string_view colon_tok = next_token(rest);
            if (colon_tok != ":")
            {
                return false;
            }
        }
        else
        {
            return false;
        }
    }
    else
    {
        return false;
    }

    const std::string_view state_tok = next_token(rest);
    bool enabled = false;
    if (iequals(state_tok, "ON"))
    {
        enabled = true;
    }
    else if (iequals(state_tok, "OFF"))
    {
        enabled = false;
    }
    else
    {
        return false;
    }

    const std::string_view type_tok = next_token(rest);
    FilterType filter_type = FilterType::Bypass;
    bool requires_gain = false;
    if (!map_filter_type(type_tok, filter_type, requires_gain))
    {
        return false;
    }

    bool has_fc = false;
    bool has_gain = false;
    bool has_q = false;
    double freq_hz = 0.0;
    double gain_db = 0.0;
    double q = kDefaultQ;

    while (!rest.empty())
    {
        const std::string_view key = next_token(rest);
        if (iequals(key, "Fc"))
        {
            if (has_fc)
            {
                return false;
            }
            const std::string_view val_tok = next_token(rest);
            if (!parse_double_token(val_tok, freq_hz) || freq_hz <= 0.0)
            {
                return false;
            }
            const std::string_view peek_rest = rest;
            std::string_view tmp_rest = rest;
            const std::string_view next_tok = next_token(tmp_rest);
            if (iequals(next_tok, "Hz"))
            {
                rest = tmp_rest;
            }
            else if (!next_tok.empty() && !iequals(next_tok, "Gain") && !iequals(next_tok, "Q"))
            {
                return false;
            }
            else
            {
                rest = peek_rest;
            }
            has_fc = true;
        }
        else if (iequals(key, "Gain"))
        {
            if (has_gain)
            {
                return false;
            }
            const std::string_view val_tok = next_token(rest);
            if (!parse_double_token(val_tok, gain_db))
            {
                return false;
            }
            const std::string_view peek_rest = rest;
            std::string_view tmp_rest = rest;
            const std::string_view next_tok = next_token(tmp_rest);
            if (iequals(next_tok, "dB"))
            {
                rest = tmp_rest;
            }
            else if (!next_tok.empty() && !iequals(next_tok, "Fc") && !iequals(next_tok, "Q"))
            {
                return false;
            }
            else
            {
                rest = peek_rest;
            }
            has_gain = true;
        }
        else if (iequals(key, "Q"))
        {
            if (has_q)
            {
                return false;
            }
            const std::string_view val_tok = next_token(rest);
            if (!parse_double_token(val_tok, q) || q <= 0.0)
            {
                return false;
            }
            has_q = true;
        }
        else
        {
            return false;
        }
    }

    if (!has_fc || (requires_gain && !has_gain))
    {
        return false;
    }

    out_band.enabled = enabled;
    out_band.params.type = filter_type;
    out_band.params.freq_hz = freq_hz;
    out_band.params.q = q;
    out_band.params.gain_db = has_gain ? gain_db : 0.0;
    return true;
}

} // namespace

AutoEqParseResult parse_autoeq_text(std::string_view text) noexcept
{
    AutoEqParseResult result{};

    // Strip UTF-8 BOM if present.
    constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";
    if (text.starts_with(kUtf8Bom))
    {
        text.remove_prefix(kUtf8Bom.size());
    }

    bool saw_preamp = false;

    while (!text.empty())
    {
        const std::size_t nl = text.find('\n');
        std::string_view raw_line = (nl == std::string_view::npos) ? text : text.substr(0, nl);
        if (nl == std::string_view::npos)
        {
            text = {};
        }
        else
        {
            text.remove_prefix(nl + 1);
        }

        const std::string_view line = trim(raw_line);
        if (line.empty() || line.front() == '#')
        {
            continue;
        }

        if (istarts_with(line, "Preamp:"))
        {
            double preamp_db = 0.0;
            if (parse_preamp_line(line, preamp_db))
            {
                result.preset.preamp_db = preamp_db;
                saw_preamp = true;
            }
            else
            {
                ++result.skipped_lines;
            }
            continue;
        }

        if (istarts_with(line, "Filter:") || istarts_with(line, "Filter ") || istarts_with(line, "Filter\t"))
        {
            EqBandConfig band{};
            if (parse_filter_line(line, band))
            {
                if (result.preset.band_count < kMaxEqBands)
                {
                    result.preset.bands[result.preset.band_count] = band;
                    ++result.preset.band_count;
                    ++result.parsed_filters;
                }
                else
                {
                    ++result.truncated_filters;
                }
            }
            else
            {
                ++result.skipped_lines;
            }
            continue;
        }

        ++result.skipped_lines;
    }

    result.ok = saw_preamp || (result.parsed_filters > 0);
    return result;
}

bool apply_autoeq_preset(ParametricEq& eq, const AutoEqPreset& preset, bool immediate) noexcept
{
    const std::size_t count = (preset.band_count < kMaxEqBands) ? preset.band_count : kMaxEqBands;

    if (immediate)
    {
        eq.apply_preamp_db_immediate(preset.preamp_db);
        for (std::size_t i = 0; i < count; ++i)
        {
            eq.apply_band_immediate(i, preset.bands[i]);
        }
        for (std::size_t i = count; i < kMaxEqBands; ++i)
        {
            eq.apply_band_immediate(i, EqBandConfig{false, {}});
        }
        return true;
    }

    bool all_ok = eq.set_preamp_db(preset.preamp_db);
    for (std::size_t i = 0; i < count; ++i)
    {
        all_ok = eq.set_band(i, preset.bands[i]) && all_ok;
    }
    for (std::size_t i = count; i < kMaxEqBands; ++i)
    {
        all_ok = eq.set_band(i, EqBandConfig{false, {}}) && all_ok;
    }
    return all_ok;
}

} // namespace auralyze
