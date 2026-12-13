#pragma once

#include <string>
#include <string_view>

namespace auralyze::studio
{

[[nodiscard]] std::string sanitize_path(std::string_view raw);

[[nodiscard]] std::string open_file_dialog(const char* title, const char* filter);

} // namespace auralyze::studio
