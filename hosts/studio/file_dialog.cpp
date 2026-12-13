#include "file_dialog.hpp"

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <commdlg.h>
#endif

#include <array>

namespace auralyze::studio
{

namespace
{

constexpr bool is_ascii_space(char c) noexcept
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string_view trim_ascii(std::string_view sv) noexcept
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

} // namespace

std::string sanitize_path(std::string_view raw)
{
    std::string_view sv = trim_ascii(raw);
    if (sv.size() >= 2 && sv.front() == '"' && sv.back() == '"')
    {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
        sv = trim_ascii(sv);
    }
    return std::string(sv);
}

std::string open_file_dialog(const char* title, const char* filter)
{
#ifdef _WIN32
    std::array<char, 4096> file_buf{};
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = nullptr;
    ofn.lpstrFile = file_buf.data();
    ofn.nMaxFile = static_cast<DWORD>(file_buf.size());
    ofn.lpstrFilter = filter;
    ofn.nFilterIndex = 1;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (GetOpenFileNameA(&ofn) != FALSE)
    {
        return std::string(file_buf.data());
    }
    return {};
#else
    (void)title;
    (void)filter;
    return {};
#endif
}

} // namespace auralyze::studio
