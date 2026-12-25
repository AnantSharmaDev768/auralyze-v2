#include "file_dialog.hpp"
#include "studio_model.hpp"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>

namespace
{

constexpr double kMinFreqHz = 20.0;
constexpr double kMaxFreqHz = 20000.0;
constexpr double kMinPlotDb = -18.0;
constexpr double kMaxPlotDb = 18.0;
constexpr std::size_t kCurvePoints = 128;

constexpr char kAudioFileFilter[] =
    "Audio Files (*.wav;*.mp3;*.flac)\0*.wav;*.mp3;*.flac\0All Files (*.*)\0*.*\0";
constexpr char kAutoEqFileFilter[] =
    "AutoEQ Text (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";

struct DropContext
{
    auralyze::studio::StudioModel* model{nullptr};
    std::array<char, 512>* audio_path_buf{nullptr};
    std::array<char, 512>* autoeq_path_buf{nullptr};
};

void copy_to_path_buf(std::array<char, 512>& dst, std::string_view src)
{
    const std::string tmp(src);
    std::snprintf(dst.data(), dst.size(), "%s", tmp.c_str());
}

bool ends_with_icase(std::string_view sv, std::string_view suffix)
{
    if (sv.size() < suffix.size())
    {
        return false;
    }
    const std::size_t offset = sv.size() - suffix.size();
    for (std::size_t i = 0; i < suffix.size(); ++i)
    {
        char a = sv[offset + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z')
        {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z')
        {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b)
        {
            return false;
        }
    }
    return true;
}

void glfw_drop_callback(GLFWwindow* window, int count, const char** paths)
{
    auto* ctx = static_cast<DropContext*>(glfwGetWindowUserPointer(window));
    if (ctx == nullptr || ctx->model == nullptr || paths == nullptr || count <= 0)
    {
        return;
    }

    for (int i = 0; i < count; ++i)
    {
        if (paths[i] == nullptr)
        {
            continue;
        }
        const std::string clean = auralyze::studio::sanitize_path(paths[i]);
        if (ends_with_icase(clean, ".wav") || ends_with_icase(clean, ".mp3") ||
            ends_with_icase(clean, ".flac"))
        {
            copy_to_path_buf(*ctx->audio_path_buf, clean);
            if (ctx->model->load_audio_file(clean))
            {
                ctx->model->set_audio_playing(true);
            }
        }
        else if (ends_with_icase(clean, ".txt"))
        {
            copy_to_path_buf(*ctx->autoeq_path_buf, clean);
            (void)ctx->model->load_autoeq_from_file(clean);
        }
    }
}

float freq_to_x(double freq_hz, float left, float width)
{
    const double clamped = std::clamp(freq_hz, kMinFreqHz, kMaxFreqHz);
    const double t = std::log(clamped / kMinFreqHz) / std::log(kMaxFreqHz / kMinFreqHz);
    return left + static_cast<float>(t) * width;
}

double x_to_freq(float x, float left, float width)
{
    const double t = std::clamp(static_cast<double>(x - left) / static_cast<double>(width), 0.0, 1.0);
    return kMinFreqHz * std::pow(kMaxFreqHz / kMinFreqHz, t);
}

float db_to_y(double db, float top, float height)
{
    const double clamped = std::clamp(db, kMinPlotDb, kMaxPlotDb);
    const double t = (kMaxPlotDb - clamped) / (kMaxPlotDb - kMinPlotDb);
    return top + static_cast<float>(t) * height;
}

double y_to_db(float y, float top, float height)
{
    const double t = std::clamp(static_cast<double>(y - top) / static_cast<double>(height), 0.0, 1.0);
    return kMaxPlotDb - t * (kMaxPlotDb - kMinPlotDb);
}

float spectrum_db_to_y(float db, float top, float height)
{
    constexpr float kSpecMin = auralyze::studio::SpectrumAnalyzer::kMinDb;
    constexpr float kSpecMax = auralyze::studio::SpectrumAnalyzer::kMaxDb;
    const float norm = std::clamp((db - kSpecMin) / (kSpecMax - kSpecMin), 0.0f, 1.0f);
    return top + (1.0f - norm) * height;
}

void draw_peak_meter_bar(const char* label, double dbfs, float bar_width)
{
    ImGui::Text("%s", label);
    ImGui::SameLine();

    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float bar_height = 14.0f;
    const float y_offset = 2.0f;
    const ImVec2 p0(pos.x, pos.y + y_offset);
    const ImVec2 p1(pos.x + bar_width, pos.y + y_offset + bar_height);

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p0, p1, IM_COL32(28, 32, 40, 255), 3.0f);

    const double clamped = std::clamp(dbfs, -60.0, 0.0);
    const float frac = static_cast<float>((clamped + 60.0) / 60.0);
    if (frac > 0.0f)
    {
        ImU32 col = IM_COL32(55, 200, 115, 255); // Green
        if (dbfs > -3.0)
        {
            col = IM_COL32(235, 70, 70, 255); // Red
        }
        else if (dbfs > -12.0)
        {
            col = IM_COL32(240, 185, 55, 255); // Amber
        }
        draw->AddRectFilled(p0, ImVec2(p0.x + bar_width * frac, p1.y), col, 3.0f);
    }
    draw->AddRect(p0, p1, IM_COL32(65, 72, 85, 255), 3.0f);

    ImGui::Dummy(ImVec2(bar_width, bar_height + 2.0f));
    ImGui::SameLine();
    ImGui::Text("%6.1f dBFS", dbfs);
}

void draw_gr_meter_bar(const char* label, double gr_db, float bar_width)
{
    ImGui::Text("%s", label);
    ImGui::SameLine();

    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float bar_height = 14.0f;
    const float y_offset = 2.0f;
    const ImVec2 p0(pos.x, pos.y + y_offset);
    const ImVec2 p1(pos.x + bar_width, pos.y + y_offset + bar_height);

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p0, p1, IM_COL32(28, 32, 40, 255), 3.0f);

    const double reduction = std::clamp(-gr_db, 0.0, 24.0);
    const float frac = static_cast<float>(reduction / 24.0);
    if (frac > 0.0f)
    {
        // Grows from right to left in red
        draw->AddRectFilled(ImVec2(p1.x - bar_width * frac, p0.y),
                            p1,
                            IM_COL32(235, 70, 75, 255),
                            3.0f);
    }
    draw->AddRect(p0, p1, IM_COL32(65, 72, 85, 255), 3.0f);

    ImGui::Dummy(ImVec2(bar_width, bar_height + 2.0f));
    ImGui::SameLine();
    ImGui::Text("%5.2f dB", gr_db);
}

int filter_type_to_index(auralyze::FilterType type)
{
    switch (type)
    {
    case auralyze::FilterType::Bell:
        return 0;
    case auralyze::FilterType::LowShelf:
        return 1;
    case auralyze::FilterType::HighShelf:
        return 2;
    case auralyze::FilterType::LowPass:
        return 3;
    case auralyze::FilterType::HighPass:
        return 4;
    case auralyze::FilterType::Notch:
        return 5;
    case auralyze::FilterType::BandPass:
        return 6;
    case auralyze::FilterType::AllPass:
        return 7;
    case auralyze::FilterType::Bypass:
    default:
        return 0;
    }
}

auralyze::FilterType index_to_filter_type(int idx)
{
    switch (idx)
    {
    case 1:
        return auralyze::FilterType::LowShelf;
    case 2:
        return auralyze::FilterType::HighShelf;
    case 3:
        return auralyze::FilterType::LowPass;
    case 4:
        return auralyze::FilterType::HighPass;
    case 5:
        return auralyze::FilterType::Notch;
    case 6:
        return auralyze::FilterType::BandPass;
    case 7:
        return auralyze::FilterType::AllPass;
    case 0:
    default:
        return auralyze::FilterType::Bell;
    }
}

void apply_dark_theme()
{
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.WindowPadding = ImVec2(12.0f, 12.0f);
    style.FramePadding = ImVec2(8.0f, 5.0f);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.09f, 0.11f, 1.00f);
    colors[ImGuiCol_ChildBg] = ImVec4(0.11f, 0.12f, 0.15f, 1.00f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.18f, 0.22f, 1.00f);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.22f, 0.25f, 0.30f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.18f, 0.42f, 0.56f, 1.00f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.24f, 0.52f, 0.68f, 1.00f);
    colors[ImGuiCol_SliderGrab] = ImVec4(0.20f, 0.72f, 0.85f, 1.00f);
    colors[ImGuiCol_CheckMark] = ImVec4(0.20f, 0.82f, 0.90f, 1.00f);
}

} // namespace

int main()
{
    if (!glfwInit())
    {
        std::fprintf(stderr, "Failed to initialize GLFW\n");
        return 1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#ifdef __APPLE__
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#endif

    GLFWwindow* window = glfwCreateWindow(1280, 840, "Auralyze Studio v2.0", nullptr, nullptr);
    if (window == nullptr)
    {
        std::fprintf(stderr, "Failed to create GLFW window\n");
        glfwTerminate();
        return 1;
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    apply_dark_theme();

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 330");

    auralyze::studio::StudioModel model;
    model.init(48000.0, 2);
    model.start_live_audio();

    std::array<double, kCurvePoints> curve_freqs{};
    std::array<double, kCurvePoints> curve_dbs{};
    std::array<float, kCurvePoints> spec_dbs{};
    std::uint64_t cached_eq_version = 0;
    std::uint64_t cached_spec_version = 0;
    double cached_spec_sr = 0.0;
    for (std::size_t i = 0; i < kCurvePoints; ++i)
    {
        const double t = static_cast<double>(i) / static_cast<double>(kCurvePoints - 1);
        curve_freqs[i] = kMinFreqHz * std::pow(kMaxFreqHz / kMinFreqHz, t);
    }

    int selected_band = 0;
    int dragging_band = -1;
    std::array<char, 512> audio_path_buf{};
    std::array<char, 512> autoeq_path_buf{};
    std::array<char, 4096> autoeq_text_buf{};
    std::snprintf(autoeq_text_buf.data(),
                  autoeq_text_buf.size(),
                  "Preamp: -4.5 dB\n"
                  "Filter 1: ON LSC Fc 105 Hz Gain 4.5 dB Q 0.71\n"
                  "Filter 2: ON PK Fc 280 Hz Gain -3.0 dB Q 1.20\n"
                  "Filter 3: ON PK Fc 1800 Hz Gain 2.5 dB Q 2.10\n"
                  "Filter 4: ON PK Fc 5800 Hz Gain -4.0 dB Q 3.20\n"
                  "Filter 5: ON HSC Fc 10000 Hz Gain 1.5 dB Q 0.71\n");

    DropContext drop_ctx{&model, &audio_path_buf, &autoeq_path_buf};
    glfwSetWindowUserPointer(window, &drop_ctx);
    glfwSetDropCallback(window, glfw_drop_callback);

    constexpr auto kTargetFrameDuration = std::chrono::microseconds(16667); // ~60 FPS

    while (!glfwWindowShouldClose(window))
    {
        const auto frame_start = std::chrono::steady_clock::now();

        if (glfwGetWindowAttrib(window, GLFW_ICONIFIED) != 0)
        {
            // Minimized: sleep in OS event wait (~10 Hz) instead of burning CPU.
            glfwWaitEventsTimeout(0.1);
            continue;
        }

        glfwPollEvents();

        const double spec_sr = model.spectrum_sample_rate();
        model.pump_bridge_spectrum();
        model.spectrum_analyzer().update_spectrum(spec_sr);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::Begin("Auralyze Studio",
                     nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoBringToFrontOnFocus);

        // 0. Persistent Live Audio Bar
        {
            ImGui::BeginChild("LiveAudioBar", ImVec2(0.0f, 46.0f), true);

            ImGui::SetNextItemWidth(320.0f);
            ImGui::InputTextWithHint(
                "##AudioFilePath",
                "Audio file (.wav, .mp3, .flac) or drag & drop...",
                audio_path_buf.data(),
                audio_path_buf.size());
            ImGui::SameLine();

            if (ImGui::Button("Browse...##AudioBrowse"))
            {
                const std::string picked =
                    auralyze::studio::open_file_dialog("Select Audio File", kAudioFileFilter);
                if (!picked.empty())
                {
                    copy_to_path_buf(audio_path_buf, picked);
                    if (model.load_audio_file(picked))
                    {
                        model.set_audio_playing(true);
                    }
                }
            }
            ImGui::SameLine();

            if (ImGui::Button("Load"))
            {
                (void)model.load_audio_file(audio_path_buf.data());
            }
            ImGui::SameLine();

            const bool playing = model.is_audio_playing();
            if (ImGui::Button(playing ? "Pause" : "Play"))
            {
                model.set_audio_playing(!playing);
            }
            ImGui::SameLine();

            bool audition_tone = model.preview_tone_enabled();
            if (ImGui::Checkbox("Built-in Audition Tone", &audition_tone))
            {
                model.set_preview_tone(audition_tone);
            }
            ImGui::SameLine();

            ImGui::TextDisabled("[%s]", model.audio_status().c_str());

            ImGui::EndChild();
        }

        // 1. Top Control & Telemetry Strip
        {
            ImGui::BeginChild("TopBar", ImVec2(0.0f, 84.0f), true);

            bool master_bypass = model.master_bypass();
            if (ImGui::Checkbox("Master Bypass", &master_bypass))
            {
                model.set_master_bypass(master_bypass);
            }
            ImGui::SameLine();

            bool loudness_ab = model.loudness_match_bypass();
            if (ImGui::Checkbox("Loudness-Matched A/B", &loudness_ab))
            {
                model.set_loudness_match_bypass(loudness_ab);
            }
            ImGui::SameLine();

            ImGui::SetNextItemWidth(120.0f);
            int cf_mode = model.crossfeed_mode();
            const char* cf_items[] = {"Off", "Subtle", "Medium", "Strong"};
            if (ImGui::Combo("Crossfeed", &cf_mode, cf_items, 4))
            {
                model.set_crossfeed_mode(cf_mode);
            }
            ImGui::SameLine();

            float ceiling = static_cast<float>(model.limiter_ceiling_db());
            float release = static_cast<float>(model.limiter_release_ms());
            ImGui::SetNextItemWidth(130.0f);
            if (ImGui::SliderFloat("Ceiling (dB)", &ceiling, -24.0f, 0.0f, "%.1f"))
            {
                model.set_limiter_params(static_cast<double>(ceiling), static_cast<double>(release));
            }
            ImGui::SameLine();

            ImGui::SetNextItemWidth(130.0f);
            if (ImGui::SliderFloat("Release (ms)", &release, 5.0f, 500.0f, "%.0f"))
            {
                model.set_limiter_params(static_cast<double>(ceiling), static_cast<double>(release));
            }
            ImGui::SameLine();

            bool sync_bridge = model.sync_to_bridge();
            if (ImGui::Checkbox("System-Wide Sync", &sync_bridge))
            {
                model.set_sync_to_bridge(sync_bridge);
            }
            ImGui::SameLine();
            if (model.bridge_active())
            {
                if (model.bridge_read_only())
                {
                    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.25f, 1.0f),
                                       "[Bridge Live - Read Only]");
                }
                else
                {
                    ImGui::TextColored(ImVec4(0.30f, 0.90f, 0.45f, 1.0f), "[Bridge Live]");
                }
            }
            else
            {
                ImGui::TextColored(ImVec4(0.60f, 0.63f, 0.68f, 1.0f), "[Bridge Offline]");
            }

            const auralyze::EngineTelemetry tel = model.active_telemetry();
            draw_peak_meter_bar("In:", tel.input_peak_dbfs, 110.0f);
            ImGui::SameLine(0.0f, 16.0f);
            draw_peak_meter_bar("Out:", tel.output_peak_dbfs, 110.0f);
            ImGui::SameLine(0.0f, 16.0f);
            draw_gr_meter_bar("GR:", tel.limiter_gr_db, 95.0f);
            ImGui::SameLine(0.0f, 16.0f);
            ImGui::Text("RMS: %6.1f / %6.1f dBFS  |  A/B Match: %+5.2f dB",
                        tel.dry_rms_dbfs,
                        tel.wet_rms_dbfs,
                        tel.ab_match_gain_db);

            ImGui::EndChild();
        }

        // 2. Main Workspace Tabs
        if (ImGui::BeginTabBar("MainWorkspace"))
        {
            if (ImGui::BeginTabItem("Studio EQ & Spatial"))
            {
                const float avail_w = ImGui::GetContentRegionAvail().x;
                const float right_panel_w = 370.0f;
                const float canvas_panel_w = std::max(300.0f, avail_w - right_panel_w - 8.0f);

                {
                    ImGui::BeginChild("EqCanvasPanel", ImVec2(canvas_panel_w, 0.0f), true);

                    const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
                    const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
                    const float pad_l = 42.0f;
                    const float pad_r = 16.0f;
                    const float pad_t = 16.0f;
                    const float pad_b = 28.0f;
                    const float plot_x = canvas_pos.x + pad_l;
                    const float plot_y = canvas_pos.y + pad_t;
                    const float plot_w = std::max(100.0f, canvas_size.x - pad_l - pad_r);
                    const float plot_h = std::max(100.0f, canvas_size.y - pad_t - pad_b);

                    ImGui::InvisibleButton("EqPlotCanvas", canvas_size);
                    const bool is_hovered = ImGui::IsItemHovered();
                    const ImVec2 mouse = ImGui::GetIO().MousePos;

                    if (is_hovered)
                    {
                        const double mouse_f = x_to_freq(mouse.x, plot_x, plot_w);
                        const double mouse_g = y_to_db(mouse.y, plot_y, plot_h);

                        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                        {
                            const int hit = model.find_nearest_band_node(mouse_f, mouse_g, 1.30, 3.5);
                            if (hit >= 0)
                            {
                                selected_band = hit;
                                dragging_band = hit;
                                const auto& cfg =
                                    model.personal_band(static_cast<std::size_t>(hit));
                                model.set_personal_band(static_cast<std::size_t>(hit),
                                                        true,
                                                        cfg.params.type,
                                                        cfg.params.freq_hz,
                                                        cfg.params.q,
                                                        cfg.params.gain_db);
                            }
                        }
                        else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                        {
                            const int hit = model.find_nearest_band_node(mouse_f, mouse_g, 1.30, 3.5);
                            if (hit >= 0)
                            {
                                selected_band = hit;
                                const auto& cfg =
                                    model.personal_band(static_cast<std::size_t>(hit));
                                model.set_personal_band(static_cast<std::size_t>(hit),
                                                        !cfg.enabled,
                                                        cfg.params.type,
                                                        cfg.params.freq_hz,
                                                        cfg.params.q,
                                                        cfg.params.gain_db);
                            }
                        }

                        const float wheel = ImGui::GetIO().MouseWheel;
                        if (wheel != 0.0f)
                        {
                            const int hit = model.find_nearest_band_node(mouse_f, mouse_g, 1.30, 3.5);
                            const int target_band = (hit >= 0) ? hit : selected_band;
                            const auto& cfg =
                                model.personal_band(static_cast<std::size_t>(target_band));
                            const double next_q = std::clamp(
                                cfg.params.q * std::pow(1.12, static_cast<double>(wheel)),
                                0.1,
                                20.0);
                            model.set_personal_band(static_cast<std::size_t>(target_band),
                                                    cfg.enabled,
                                                    cfg.params.type,
                                                    cfg.params.freq_hz,
                                                    next_q,
                                                    cfg.params.gain_db);
                        }
                    }

                    if (dragging_band >= 0)
                    {
                        if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                        {
                            const double new_f = x_to_freq(mouse.x, plot_x, plot_w);
                            const double new_g = y_to_db(mouse.y, plot_y, plot_h);
                            const auto& cfg =
                                model.personal_band(static_cast<std::size_t>(dragging_band));
                            model.set_personal_band(static_cast<std::size_t>(dragging_band),
                                                    true,
                                                    cfg.params.type,
                                                    new_f,
                                                    cfg.params.q,
                                                    new_g);
                        }
                        else
                        {
                            dragging_band = -1;
                        }
                    }

                    ImDrawList* draw = ImGui::GetWindowDrawList();
                    draw->AddRectFilled(ImVec2(plot_x, plot_y),
                                        ImVec2(plot_x + plot_w, plot_y + plot_h),
                                        IM_COL32(18, 21, 26, 255),
                                        4.0f);

                    const double grid_freqs[] = {
                        20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0, 20000.0};
                    const char* grid_freq_labels[] = {
                        "20", "50", "100", "200", "500", "1k", "2k", "5k", "10k", "20k"};
                    for (std::size_t i = 0; i < 10; ++i)
                    {
                        const float gx = freq_to_x(grid_freqs[i], plot_x, plot_w);
                        draw->AddLine(ImVec2(gx, plot_y),
                                      ImVec2(gx, plot_y + plot_h),
                                      IM_COL32(45, 50, 60, 180));
                        draw->AddText(ImVec2(gx - 8.0f, plot_y + plot_h + 6.0f),
                                      IM_COL32(160, 170, 185, 255),
                                      grid_freq_labels[i]);
                    }

                    const double grid_dbs[] = {-18.0, -12.0, -6.0, 0.0, 6.0, 12.0, 18.0};
                    for (const double gdb : grid_dbs)
                    {
                        const float gy = db_to_y(gdb, plot_y, plot_h);
                        const ImU32 col = (gdb == 0.0) ? IM_COL32(100, 115, 135, 220)
                                                       : IM_COL32(45, 50, 60, 180);
                        draw->AddLine(ImVec2(plot_x, gy), ImVec2(plot_x + plot_w, gy), col);
                        char label[16]{};
                        std::snprintf(label, sizeof(label), "%+.0f", gdb);
                        draw->AddText(ImVec2(canvas_pos.x + 4.0f, gy - 7.0f),
                                      IM_COL32(160, 170, 185, 255),
                                      label);
                    }

                    // Real-time FFT spectrum analyzer behind EQ curve (-90 dBFS .. 0 dBFS)
                    const std::uint64_t cur_spec_ver = model.spectrum_analyzer().spectrum_version();
                    if (cur_spec_ver != cached_spec_version || spec_sr != cached_spec_sr)
                    {
                        for (std::size_t i = 0; i < kCurvePoints; ++i)
                        {
                            spec_dbs[i] = model.spectrum_analyzer().sample_db_at_freq(
                                curve_freqs[i], spec_sr);
                        }
                        cached_spec_version = cur_spec_ver;
                        cached_spec_sr = spec_sr;
                    }
                    std::array<ImVec2, kCurvePoints> spec_pts{};
                    const float plot_bottom = plot_y + plot_h;
                    for (std::size_t i = 0; i < kCurvePoints; ++i)
                    {
                        spec_pts[i] = ImVec2(freq_to_x(curve_freqs[i], plot_x, plot_w),
                                             spectrum_db_to_y(spec_dbs[i], plot_y, plot_h));
                    }
                    for (std::size_t i = 0; i + 1 < kCurvePoints; ++i)
                    {
                        draw->AddQuadFilled(spec_pts[i],
                                            spec_pts[i + 1],
                                            ImVec2(spec_pts[i + 1].x, plot_bottom),
                                            ImVec2(spec_pts[i].x, plot_bottom),
                                            IM_COL32(45, 165, 215, 48));
                    }
                    draw->AddPolyline(spec_pts.data(),
                                      static_cast<int>(kCurvePoints),
                                      IM_COL32(75, 200, 240, 175),
                                      ImDrawFlags_None,
                                      1.5f);

                    // Combined EQ curve (cached; recomputed only when EQ/AutoEQ parameters change)
                    const std::uint64_t cur_eq_ver = model.eq_curve_version();
                    if (cur_eq_ver != cached_eq_version)
                    {
                        model.sample_combined_eq_curve(curve_freqs, curve_dbs);
                        cached_eq_version = cur_eq_ver;
                    }
                    std::array<ImVec2, kCurvePoints> poly_pts{};
                    for (std::size_t i = 0; i < kCurvePoints; ++i)
                    {
                        poly_pts[i] = ImVec2(freq_to_x(curve_freqs[i], plot_x, plot_w),
                                             db_to_y(curve_dbs[i], plot_y, plot_h));
                    }
                    draw->AddPolyline(poly_pts.data(),
                                      static_cast<int>(kCurvePoints),
                                      IM_COL32(60, 230, 255, 255),
                                      ImDrawFlags_None,
                                      2.5f);

                    // 8 draggable band nodes
                    for (std::size_t i = 0; i < auralyze::studio::kPersonalBands; ++i)
                    {
                        const auto& cfg = model.personal_band(i);
                        const float nx = freq_to_x(cfg.params.freq_hz, plot_x, plot_w);
                        const float ny = db_to_y(cfg.params.gain_db, plot_y, plot_h);
                        const bool is_sel = (static_cast<int>(i) == selected_band);

                        const ImU32 fill_col = cfg.enabled
                                                   ? IM_COL32(255, 185, 65, 255)
                                                   : IM_COL32(110, 120, 135, 200);
                        const ImU32 ring_col = is_sel
                                                   ? IM_COL32(255, 255, 255, 255)
                                                   : IM_COL32(30, 35, 42, 255);

                        draw->AddCircleFilled(ImVec2(nx, ny), is_sel ? 8.0f : 6.5f, fill_col);
                        draw->AddCircle(ImVec2(nx, ny), is_sel ? 9.5f : 7.5f, ring_col, 0, 2.0f);

                        char num[8]{};
                        std::snprintf(num, sizeof(num), "%zu", i + 1);
                        draw->AddText(
                            ImVec2(nx - 3.0f, ny - 21.0f), IM_COL32(230, 235, 245, 230), num);
                    }

                    ImGui::EndChild();
                }

                ImGui::SameLine();

                {
                    ImGui::BeginChild("SidePanel", ImVec2(right_panel_w, 0.0f), true);

                    ImGui::Text("Personal Band Inspector");
                    ImGui::Separator();

                    for (int b = 0; b < static_cast<int>(auralyze::studio::kPersonalBands); ++b)
                    {
                        if (b > 0)
                        {
                            ImGui::SameLine();
                        }
                        char label[8]{};
                        std::snprintf(label, sizeof(label), "%d", b + 1);
                        const bool is_sel = (b == selected_band);
                        if (is_sel)
                        {
                            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.62f, 0.78f, 1.0f));
                        }
                        if (ImGui::Button(label, ImVec2(32.0f, 0.0f)))
                        {
                            selected_band = b;
                        }
                        if (is_sel)
                        {
                            ImGui::PopStyleColor();
                        }
                    }

                    auto cfg = model.personal_band(static_cast<std::size_t>(selected_band));
                    bool enabled = cfg.enabled;
                    int type_idx = filter_type_to_index(cfg.params.type);
                    float freq_f = static_cast<float>(cfg.params.freq_hz);
                    float gain_f = static_cast<float>(cfg.params.gain_db);
                    float q_f = static_cast<float>(cfg.params.q);

                    bool changed = false;
                    changed |= ImGui::Checkbox("Band Enabled", &enabled);

                    const char* type_names[] = {
                        "Bell", "LowShelf", "HighShelf", "LowPass", "HighPass", "Notch", "BandPass", "AllPass"};
                    changed |= ImGui::Combo("Filter Type", &type_idx, type_names, 8);
                    changed |= ImGui::SliderFloat(
                        "Freq (Hz)", &freq_f, 20.0f, 20000.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
                    changed |= ImGui::SliderFloat("Gain (dB)", &gain_f, -18.0f, 18.0f, "%+.2f");
                    changed |= ImGui::SliderFloat(
                        "Q", &q_f, 0.1f, 20.0f, "%.2f", ImGuiSliderFlags_Logarithmic);

                    if (changed)
                    {
                        model.set_personal_band(static_cast<std::size_t>(selected_band),
                                                enabled,
                                                index_to_filter_type(type_idx),
                                                static_cast<double>(freq_f),
                                                static_cast<double>(q_f),
                                                static_cast<double>(gain_f));
                    }

                    float pers_preamp = static_cast<float>(model.personal_preamp_db());
                    if (ImGui::SliderFloat("Personal Preamp (dB)", &pers_preamp, -18.0f, 18.0f, "%+.1f"))
                    {
                        model.set_personal_preamp_db(static_cast<double>(pers_preamp));
                    }

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Text("AutoEQ Preset Loader");

                    ImGui::SetNextItemWidth(200.0f);
                    ImGui::InputTextWithHint("##AutoEqPath",
                                             "AutoEQ .txt path...",
                                             autoeq_path_buf.data(),
                                             autoeq_path_buf.size());
                    ImGui::SameLine();
                    if (ImGui::Button("Browse...##AutoEqBrowse"))
                    {
                        const std::string picked =
                            auralyze::studio::open_file_dialog("Select AutoEQ Preset", kAutoEqFileFilter);
                        if (!picked.empty())
                        {
                            copy_to_path_buf(autoeq_path_buf, picked);
                            (void)model.load_autoeq_from_file(picked);
                        }
                    }

                    if (ImGui::Button("Load AutoEQ File"))
                    {
                        (void)model.load_autoeq_from_file(autoeq_path_buf.data());
                    }

                    ImGui::InputTextMultiline("##AutoEqText",
                                              autoeq_text_buf.data(),
                                              autoeq_text_buf.size(),
                                              ImVec2(-1.0f, 150.0f));
                    if (ImGui::Button("Apply AutoEQ Text"))
                    {
                        (void)model.load_autoeq_from_text(autoeq_text_buf.data());
                    }

                    ImGui::TextWrapped("Status: %s", model.autoeq_status().c_str());

                    ImGui::EndChild();
                }

                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Personal Sound & Blind A/B"))
            {
                const float avail_w = ImGui::GetContentRegionAvail().x;
                const float half_w = std::max(280.0f, (avail_w - 8.0f) * 0.5f);

                {
                    ImGui::BeginChild("WizardPanel", ImVec2(half_w, 0.0f), true);

                    ImGui::Text("10-Step Personal Sound Wizard");
                    ImGui::Separator();

                    if (ImGui::Button("Start / Restart Wizard"))
                    {
                        model.start_calibration();
                    }
                    ImGui::Spacing();

                    const auto& cal = model.calibrator();
                    const float progress =
                        static_cast<float>(cal.step_index()) / static_cast<float>(cal.total_steps());
                    char prog_label[32]{};
                    std::snprintf(prog_label,
                                  sizeof(prog_label),
                                  "Step %zu / %zu",
                                  std::min(cal.step_index() + 1, cal.total_steps()),
                                  cal.total_steps());
                    ImGui::ProgressBar(
                        progress, ImVec2(-1.0f, 0.0f), cal.is_complete() ? "Complete" : prog_label);
                    ImGui::Spacing();

                    const std::string title(cal.step_title());
                    ImGui::Text("Current Step: %s", title.c_str());
                    ImGui::Spacing();

                    if (!cal.is_complete())
                    {
                        const bool is_b = model.calibration_audition_b();
                        if (!is_b)
                        {
                            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.62f, 0.78f, 1.0f));
                        }
                        if (ImGui::Button("Listen A", ImVec2(140.0f, 36.0f)))
                        {
                            model.audition_calibration_candidate(false);
                        }
                        if (!is_b)
                        {
                            ImGui::PopStyleColor();
                        }

                        ImGui::SameLine();

                        if (is_b)
                        {
                            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.62f, 0.78f, 1.0f));
                        }
                        if (ImGui::Button("Listen B", ImVec2(140.0f, 36.0f)))
                        {
                            model.audition_calibration_candidate(true);
                        }
                        if (is_b)
                        {
                            ImGui::PopStyleColor();
                        }

                        ImGui::Spacing();
                        ImGui::Separator();
                        ImGui::Spacing();

                        if (ImGui::Button("Prefer A", ImVec2(120.0f, 34.0f)))
                        {
                            model.submit_calibration_choice(auralyze::AbChoice::PreferA);
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("No Difference", ImVec2(130.0f, 34.0f)))
                        {
                            model.submit_calibration_choice(auralyze::AbChoice::NoPreference);
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("Prefer B", ImVec2(120.0f, 34.0f)))
                        {
                            model.submit_calibration_choice(auralyze::AbChoice::PreferB);
                        }
                    }
                    else
                    {
                        const auto final_prof = cal.final_profile();
                        const char* cf_names[] = {"Off", "Subtle", "Medium"};
                        const int cf_idx = std::clamp(final_prof.crossfeed_mode, 0, 2);
                        ImGui::Text("Sub-Bass (65 Hz)   : %+.2f dB", final_prof.sub_bass_db);
                        ImGui::Text("Warmth (160 Hz)    : %+.2f dB", final_prof.warmth_db);
                        ImGui::Text("Presence (2.5 kHz) : %+.2f dB", final_prof.presence_db);
                        ImGui::Text("Air (8.5 kHz)      : %+.2f dB", final_prof.air_db);
                        ImGui::Text("Crossfeed          : %s", cf_names[cf_idx]);
                        ImGui::Text("Loudness Comp      : %+.2f dB", final_prof.loudness_comp_preamp_db);
                        ImGui::Spacing();

                        if (ImGui::Button("Apply Final Profile", ImVec2(200.0f, 38.0f)))
                        {
                            model.apply_calibrated_profile();
                        }
                    }

                    ImGui::EndChild();
                }

                ImGui::SameLine();

                {
                    ImGui::BeginChild("BlindAbPanel", ImVec2(half_w, 0.0f), true);

                    ImGui::Text("8-Trial Blind Loudness-Matched A/B Test");
                    ImGui::Separator();

                    if (ImGui::Button("Start Blind Test"))
                    {
                        const auto now_ns = static_cast<std::uint64_t>(
                            std::chrono::steady_clock::now().time_since_epoch().count());
                        model.start_blind_ab(now_ns ^ 0xA02A17EULL, 8);
                    }
                    ImGui::Spacing();

                    const auto& ab = model.blind_ab();
                    if (ab.is_active())
                    {
                        ImGui::Text("Trial %zu of %zu (Loudness Match ON - Blind)",
                                    ab.current_trial() + 1,
                                    ab.total_trials());
                        ImGui::Spacing();

                        const bool listening_x = model.blind_listening_x();
                        if (listening_x)
                        {
                            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.62f, 0.78f, 1.0f));
                        }
                        if (ImGui::Button("Listen X", ImVec2(140.0f, 36.0f)))
                        {
                            model.audition_blind_slot(true);
                        }
                        if (listening_x)
                        {
                            ImGui::PopStyleColor();
                        }

                        ImGui::SameLine();

                        if (!listening_x)
                        {
                            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.62f, 0.78f, 1.0f));
                        }
                        if (ImGui::Button("Listen Y", ImVec2(140.0f, 36.0f)))
                        {
                            model.audition_blind_slot(false);
                        }
                        if (!listening_x)
                        {
                            ImGui::PopStyleColor();
                        }

                        ImGui::Spacing();
                        ImGui::Separator();
                        ImGui::Spacing();

                        if (ImGui::Button("X Sounds Better", ImVec2(160.0f, 36.0f)))
                        {
                            model.submit_blind_vote(true);
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("Y Sounds Better", ImVec2(160.0f, 36.0f)))
                        {
                            model.submit_blind_vote(false);
                        }
                    }
                    else if (ab.is_complete())
                    {
                        const std::size_t wins = ab.processed_wins();
                        const std::size_t total = ab.total_trials();
                        const double p_val = ab.one_sided_p_value();

                        ImGui::Text("Blind A/B Results Revealed!");
                        ImGui::Spacing();
                        ImGui::Text("Processed Wins : %zu / %zu", wins, total);
                        ImGui::Text("One-sided p    : %.6f", p_val);
                        ImGui::Spacing();
                        if (p_val < 0.05)
                        {
                            ImGui::TextColored(ImVec4(0.30f, 0.90f, 0.55f, 1.0f),
                                               "Statistically significant preference (p < 0.05)!");
                        }
                        else
                        {
                            ImGui::TextWrapped(
                                "Result within random chance (p >= 0.05). Try more trials or stronger targets.");
                        }
                    }
                    else
                    {
                        ImGui::TextWrapped(
                            "Click 'Start Blind Test' to run an 8-trial randomized, loudness-matched "
                            "blind comparison between Processed and Bypassed sound.");
                    }

                    ImGui::EndChild();
                }

                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }

        ImGui::End();

        ImGui::Render();
        int display_w = 0;
        int display_h = 0;
        glfwGetFramebufferSize(window, &display_w, &display_h);
        glViewport(0, 0, display_w, display_h);
        glClearColor(0.08f, 0.09f, 0.11f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        glfwSwapBuffers(window);

        // Software 60 FPS cap in case GPU driver / DWM bypasses glfwSwapInterval(1).
        const auto frame_elapsed = std::chrono::steady_clock::now() - frame_start;
        if (frame_elapsed < kTargetFrameDuration)
        {
            std::this_thread::sleep_for(kTargetFrameDuration - frame_elapsed);
        }
    }

    model.shutdown();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
