// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
// Native cross-platform (Windows + Linux x64) pre-launch configuration UI for Gintama Rumble
// using SDL3 + SDL_Renderer + Dear ImGui. Supports CUSA08278 (JP) and CUSA08279 (Asia/EN).
#include "gintama_launcher.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

void SetEnvVar(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty()) {
        unsetenv(name);
    } else {
        setenv(name, value.c_str(), 1);
    }
#endif
}

struct ControlRow {
    const char* ini_key;
    const char* label;
    const char* default_musou;
    const char* default_mouse;
};

constexpr ControlRow kControls[] = {
    {"cross", "Cross (X) — Confirm / Jump", "K, Return", "F, Return"},
    {"circle", "Circle (O) — Cancel / Dash", "L, Space", "Space"},
    {"square", "Square ([]) — Light Attack", "J", "Tab, R"},
    {"triangle", "Triangle (/\\) — Heavy Attack", "I", "Q"},
    {"l1", "L1 — Guard / Lock-On", "U, Left Shift", "E, Mouse X2"},
    {"r1", "R1 — Awakening / Rumble", "O", "Mouse Left"},
    {"l2", "L2 — Assist 1", "Q", "Mouse Right"},
    {"r2", "R2 — Assist 2", "E", "Left Shift+Mouse Left, Mouse X1"},
    {"l3", "L3 — Left Stick Click", "Left Ctrl", "Left Ctrl"},
    {"r3", "R3 — Camera Reset / Lock", "C", "C, Mouse Middle"},
    {"options", "Options — Pause / Menu", "Escape", "Escape"},
    {"touchpad", "Touchpad — Map / Info", "Tab, G", "G"},
    {"up", "D-Pad Up", "Up, 1", "Up, 3"},
    {"down", "D-Pad Down", "Down, 2", "Down, 4"},
    {"left", "D-Pad Left", "Left, 3", "Left, 1"},
    {"right", "D-Pad Right", "Right, 4", "Right, 2"},
    {"move_up", "Move Forward (L-Stick Up)", "W", "W"},
    {"move_down", "Move Back (L-Stick Down)", "S", "S"},
    {"move_left", "Move Left (L-Stick Left)", "A", "A"},
    {"move_right", "Move Right (L-Stick Right)", "D", "D"},
    {"look_up", "Camera Up (R-Stick Up)", "T", "I"},
    {"look_down", "Camera Down (R-Stick Down)", "G", "K"},
    {"look_left", "Camera Left (R-Stick Left)", "F", "J"},
    {"look_right", "Camera Right (R-Stick Right)", "H", "L"},
};
constexpr int kControlCount = int(sizeof(kControls) / sizeof(kControls[0]));

struct ResPreset {
    const char* label;
    int w;
    int h;
};
constexpr ResPreset kResPresets[] = {
    {"1280 x 720 (HD)", 1280, 720},
    {"1366 x 768", 1366, 768},
    {"1440 x 900", 1440, 900},
    {"1600 x 900", 1600, 900},
    {"1920 x 1080 (Full HD)", 1920, 1080},
    {"2560 x 1440 (2K QHD)", 2560, 1440},
    {"3840 x 2160 (4K UHD)", 3840, 2160},
};
constexpr int kResCount = int(sizeof(kResPresets) / sizeof(kResPresets[0]));

struct LangOption {
    int code;
    const char* label;
};
constexpr LangOption kLanguages[] = {
    {1, "English (US)"},
    {0, "Japanese (日本語)"},
    {10, "Traditional Chinese (繁體中文)"},
    {11, "Simplified Chinese (简体中文)"},
    {9, "Korean (한국어)"},
    {18, "English (UK)"},
};
constexpr int kLangCount = int(sizeof(kLanguages) / sizeof(kLanguages[0]));

constexpr int kFpsValues[] = {0, 30, 60, 90, 120, 144};
constexpr const char* kFpsLabels[] = {"Uncapped (0)", "30 FPS", "60 FPS", "90 FPS", "120 FPS", "144 FPS"};
constexpr int kFpsCount = 6;

constexpr int kAnisoValues[] = {1, 2, 4, 8, 16};
constexpr const char* kAnisoLabels[] = {"Off (1x)", "2x", "4x", "8x", "16x"};
constexpr int kAnisoCount = 5;

constexpr const char* kLowLatencyValues[] = {"off", "on", "boost"};
constexpr const char* kLowLatencyLabels[] = {"Off", "On (Anti-Lag / Reflex)", "Boost"};

constexpr const char* kUpscalerValues[] = {"none", "fsr3", "fsr4"};
constexpr const char* kUpscalerLabels[] = {"None (Native — Recommended)", "FSR 3.1", "FSR 4"};

struct SfoInfo {
    bool valid = false;
    bool eboot_found = false;
    bool supported = false;
    std::string title_id;
    std::string title;
    std::string app_ver;
};

SfoInfo InspectGameDir(const std::string& dir) {
    SfoInfo info{};
    if (dir.empty()) return info;
    fs::path root(dir);
    info.eboot_found = fs::is_regular_file(root / "eboot.bin");
    fs::path sfo_path = root / "sce_sys" / "param.sfo";
    std::ifstream f(sfo_path, std::ios::binary);
    if (!f) return info;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (data.size() < 20 || std::memcmp(data.data(), "\0PSF", 4) != 0) return info;
    uint32_t keys = 0, values = 0, count = 0;
    std::memcpy(&keys, data.data() + 8, 4);
    std::memcpy(&values, data.data() + 12, 4);
    std::memcpy(&count, data.data() + 16, 4);
    for (uint32_t i = 0; i < count && 20 + i * 16 + 16 <= data.size(); ++i) {
        const uint8_t* e = data.data() + 20 + i * 16;
        uint16_t k_off = 0, fmt = 0;
        uint32_t len = 0, v_off = 0;
        std::memcpy(&k_off, e, 2);
        std::memcpy(&fmt, e + 2, 2);
        std::memcpy(&len, e + 4, 4);
        std::memcpy(&v_off, e + 12, 4);
        if (keys + k_off >= data.size() || values + v_off + len > data.size()) continue;
        std::string key(reinterpret_cast<const char*>(data.data() + keys + k_off));
        if (fmt == 0x0204) {
            std::string val(reinterpret_cast<const char*>(data.data() + values + v_off), len);
            while (!val.empty() && val.back() == '\0') val.pop_back();
            if (key == "TITLE_ID") info.title_id = val;
            else if (key == "TITLE") info.title = val;
            else if (key == "APP_VER") info.app_ver = val;
        }
    }
    info.valid = !info.title_id.empty();
    info.supported = (info.title_id == "CUSA08278" || info.title_id == "CUSA08279");
    return info;
}

struct LauncherState {
    char game_dir[1024] = "";
    char user_dir[1024] = "";
    char user_name[64] = "Gintoki";
    int language_idx = 0;

    int display_idx = 0; // 0 = Primary (auto), 1..N = specific display
    int fullscreen = 0;  // 0 = Windowed, 1 = Fullscreen
    int res_idx = 0;     // 1280x720 default
    int fps_idx = 2;     // 60 FPS default
    int aniso_idx = 4;   // 16x
    int low_latency_idx = 1; // on
    int upscaler_idx = 0;    // none
    bool fast_memory = true; // BB_LAYER_MEMORY=0
    bool show_fps = false;

    bool audio_enabled = true;
    bool mouse_look = false; // off by default for Musou action games
    int pad_deadzone = 5;
    bool save_log = false;
    bool skip_cpu_check = false;

    std::string key_binds[kControlCount];
    std::map<std::string, std::string> extra_ini;

    void LoadDefaults(const GintamaLaunchConfig* cfg) {
        std::snprintf(game_dir, sizeof(game_dir), "%s",
                      (cfg && cfg->game_dir[0]) ? cfg->game_dir : "D:\\ps4\\gintama");
        std::snprintf(user_dir, sizeof(user_dir), "%s",
                      (cfg && cfg->user_dir[0]) ? cfg->user_dir : "out\\gintama-user");
        std::snprintf(user_name, sizeof(user_name), "Gintoki");
        language_idx = 0;
        display_idx = 0;
        fullscreen = 0;
        res_idx = 0;
        fps_idx = 2; // 60 FPS
        aniso_idx = 4;
        low_latency_idx = 1;
        upscaler_idx = 0;
        fast_memory = true;
        show_fps = false;
        audio_enabled = true;
        mouse_look = false;
        pad_deadzone = 5;
        save_log = false;
        skip_cpu_check = false;
        for (int i = 0; i < kControlCount; ++i) {
            key_binds[i] = kControls[i].default_musou;
        }
    }

    void ApplyPreset(bool musou) {
        for (int i = 0; i < kControlCount; ++i) {
            key_binds[i] = musou ? kControls[i].default_musou : kControls[i].default_mouse;
        }
        mouse_look = !musou;
    }

    void LoadIni(const std::string& path) {
        std::ifstream f(path);
        if (!f) return;
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (line.empty() || line[0] == '#' || line[0] == ';') continue;
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            if (k == "launcher.game_dir") std::snprintf(game_dir, sizeof(game_dir), "%s", v.c_str());
            else if (k == "launcher.user_dir") std::snprintf(user_dir, sizeof(user_dir), "%s", v.c_str());
            else if (k == "launcher.user_name") std::snprintf(user_name, sizeof(user_name), "%s", v.c_str());
            else if (k == "launcher.language") {
                int code = std::atoi(v.c_str());
                for (int i = 0; i < kLangCount; ++i) if (kLanguages[i].code == code) language_idx = i;
            } else if (k == "launcher.display") display_idx = std::max(0, std::atoi(v.c_str()));
            else if (k == "launcher.fullscreen") fullscreen = std::clamp(std::atoi(v.c_str()), 0, 1);
            else if (k == "launcher.res_w") {
                int w = std::atoi(v.c_str());
                for (int i = 0; i < kResCount; ++i) if (kResPresets[i].w == w) res_idx = i;
            } else if (k == "launcher.fps_limit") {
                int fps = std::atoi(v.c_str());
                for (int i = 0; i < kFpsCount; ++i) if (kFpsValues[i] == fps) fps_idx = i;
            } else if (k == "launcher.aniso") {
                int an = std::atoi(v.c_str());
                for (int i = 0; i < kAnisoCount; ++i) if (kAnisoValues[i] == an) aniso_idx = i;
            } else if (k == "low_latency") {
                for (int i = 0; i < 3; ++i) if (v == kLowLatencyValues[i]) low_latency_idx = i;
            } else if (k == "upscaler") {
                for (int i = 0; i < 3; ++i) if (v == kUpscalerValues[i]) upscaler_idx = i;
            } else if (k == "launcher.fast_memory") fast_memory = std::atoi(v.c_str()) != 0;
            else if (k == "show_fps") show_fps = std::atoi(v.c_str()) != 0;
            else if (k == "launcher.audio") audio_enabled = std::atoi(v.c_str()) != 0;
            else if (k == "mouse_look") mouse_look = std::atoi(v.c_str()) != 0;
            else if (k == "launcher.pad_deadzone") pad_deadzone = std::clamp(std::atoi(v.c_str()), 0, 50);
            else if (k == "launcher.save_log") save_log = std::atoi(v.c_str()) != 0;
            else if (k == "launcher.skip_cpu_check") skip_cpu_check = std::atoi(v.c_str()) != 0;
            else if (k.rfind("key.", 0) == 0) {
                std::string iname = k.substr(4);
                bool matched = false;
                for (int i = 0; i < kControlCount; ++i) {
                    if (iname == kControls[i].ini_key) {
                        key_binds[i] = v;
                        matched = true;
                        break;
                    }
                }
                if (!matched) extra_ini[k] = v;
            } else {
                extra_ini[k] = v;
            }
        }
    }

    bool SaveIni(const std::string& path) const {
        fs::path p(path);
        if (p.has_parent_path()) {
            std::error_code ec;
            fs::create_directories(p.parent_path(), ec);
        }
        std::ofstream f(path, std::ios::trunc);
        if (!f) return false;
        f << "# Gintama Rumble (CUSA08278 / CUSA08279) Configuration\n";
        f << "launcher.game_dir=" << game_dir << "\n";
        f << "launcher.user_dir=" << user_dir << "\n";
        f << "launcher.user_name=" << user_name << "\n";
        f << "launcher.language=" << kLanguages[language_idx].code << "\n";
        f << "launcher.display=" << display_idx << "\n";
        f << "launcher.fullscreen=" << fullscreen << "\n";
        f << "launcher.res_w=" << kResPresets[res_idx].w << "\n";
        f << "launcher.res_h=" << kResPresets[res_idx].h << "\n";
        f << "launcher.fps_limit=" << kFpsValues[fps_idx] << "\n";
        f << "launcher.aniso=" << kAnisoValues[aniso_idx] << "\n";
        f << "launcher.fast_memory=" << (fast_memory ? 1 : 0) << "\n";
        f << "launcher.audio=" << (audio_enabled ? 1 : 0) << "\n";
        f << "launcher.pad_deadzone=" << pad_deadzone << "\n";
        f << "launcher.save_log=" << (save_log ? 1 : 0) << "\n";
        f << "launcher.skip_cpu_check=" << (skip_cpu_check ? 1 : 0) << "\n";
        f << "upscaler=" << kUpscalerValues[upscaler_idx] << "\n";
        f << "low_latency=" << kLowLatencyValues[low_latency_idx] << "\n";
        f << "show_fps=" << (show_fps ? 1 : 0) << "\n";
        f << "mouse_look=" << (mouse_look ? 1 : 0) << "\n";
        for (int i = 0; i < kControlCount; ++i) {
            f << "key." << kControls[i].ini_key << "=" << key_binds[i] << "\n";
        }
        for (const auto& [k, v] : extra_ini) {
            f << k << "=" << v << "\n";
        }
        return true;
    }

    void ApplyToEnvAndConfig(GintamaLaunchConfig* cfg) const {
        if (cfg) {
            std::snprintf(cfg->game_dir, sizeof(cfg->game_dir), "%s", game_dir);
            std::snprintf(cfg->user_dir, sizeof(cfg->user_dir), "%s", user_dir);
            cfg->win_width = kResPresets[res_idx].w;
            cfg->win_height = kResPresets[res_idx].h;
        }
        if (cfg && cfg->config_path[0]) SetEnvVar("BB_CONFIG", cfg->config_path);
        SetEnvVar("BB_GPU_USER_DIR", user_dir);
        SetEnvVar("BB_USER_NAME", user_name[0] ? user_name : "Gintoki");
        SetEnvVar("BB_LANGUAGE", std::to_string(kLanguages[language_idx].code));
        if (display_idx > 0) SetEnvVar("BB_DISPLAY", std::to_string(display_idx));
        SetEnvVar("BB_FULLSCREEN", fullscreen ? "1" : "0");
        SetEnvVar("BB_FPS_LIMIT", std::to_string(kFpsValues[fps_idx]));
        SetEnvVar("BB_ANISO", std::to_string(kAnisoValues[aniso_idx]));
        SetEnvVar("BB_LOW_LATENCY", kLowLatencyValues[low_latency_idx]);
        SetEnvVar("BB_UPSCALER", kUpscalerValues[upscaler_idx]);
        SetEnvVar("BB_LAYER_MEMORY", fast_memory ? "0" : "1");
        SetEnvVar("BB_PAD_DEADZONE", std::to_string(pad_deadzone));
        if (!audio_enabled) SetEnvVar("BB_AUDIO", "none");
        if (save_log) SetEnvVar("BB_SAVE_LOG", "1");
        if (skip_cpu_check) SetEnvVar("BB_SKIP_CPU_CHECK", "1");
    }
};

struct FolderPickResult {
    std::mutex mu;
    bool pending = false;
    bool ready = false;
    int target = 0; // 0 = game_dir, 1 = user_dir
    std::string chosen;
};

void SDLCALL OnFolderPicked(void* userdata, const char* const* filelist, int filter) {
    (void)filter;
    auto* res = static_cast<FolderPickResult*>(userdata);
    std::scoped_lock lock(res->mu);
    res->pending = false;
    if (filelist && filelist[0] && filelist[0][0]) {
        res->chosen = filelist[0];
        res->ready = true;
    }
}

std::string QuoteArg(const std::string& s) {
    return "\"" + s + "\"";
}

bool EnsurePrepared(GintamaLaunchConfig* cfg, std::string& status_err) {
    fs::path out_dir = cfg->out_dir[0] ? fs::path(cfg->out_dir) : fs::path("out/gintama-run");
    fs::path boot_path = out_dir / "boot-linked.bin";
    fs::path content_path = out_dir / "content.bin";
    fs::path marker_path = out_dir / "game_dir.txt";
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    if (cfg->user_dir[0]) fs::create_directories(cfg->user_dir, ec);

    std::string prev_dir;
    if (std::ifstream mf(marker_path); mf) {
        std::getline(mf, prev_dir);
        while (!prev_dir.empty() && (prev_dir.back() == '\r' || prev_dir.back() == '\n')) prev_dir.pop_back();
    }

    const bool need_prepare = (prev_dir != cfg->game_dir) || !fs::is_regular_file(boot_path) ||
                              !fs::is_regular_file(content_path);
    if (need_prepare) {
        // Locate scripts/ relative to CWD or executable parent
        fs::path scripts_dir = "scripts";
        if (!fs::is_directory(scripts_dir)) {
            scripts_dir = "../../scripts";
        }
        if (!fs::is_regular_file(scripts_dir / "prepare.py")) {
            status_err = "scripts/prepare.py not found (run from workspace root or pre-generate boot-linked.bin).";
            return false;
        }
#ifdef _WIN32
        const std::string py = "python";
#else
        const std::string py = "python3";
#endif
        const std::string g = QuoteArg(cfg->game_dir);
        const std::string o = QuoteArg(out_dir.string());
        std::string cmd1 = py + " " + QuoteArg((scripts_dir / "prepare.py").string()) + " " + g + " --out " + o;
        std::string cmd2 = py + " " + QuoteArg((scripts_dir / "link_modules.py").string()) + " " + g + " --out " + o;
        std::string cmd3 = py + " " + QuoteArg((scripts_dir / "content_profile.py").string()) + " " + g + " --out " + o + " --sku full";
        if (std::system(cmd1.c_str()) != 0 || std::system(cmd2.c_str()) != 0 || std::system(cmd3.c_str()) != 0) {
            status_err = "Failed to prepare PS4 dump (check eboot.bin & sce_module/libc.prx).";
            return false;
        }
        std::ofstream mf(marker_path, std::ios::trunc);
        mf << cfg->game_dir << "\n";
    }

    std::snprintf(cfg->boot_file, sizeof(cfg->boot_file), "%s", boot_path.string().c_str());
    std::snprintf(cfg->content_file, sizeof(cfg->content_file), "%s", content_path.string().c_str());
    return true;
}

void ApplyGintamaStyle() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.FrameRounding = 5.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 5.0f;
    style.ChildRounding = 6.0f;
    style.WindowPadding = ImVec2(16.0f, 14.0f);
    style.FramePadding = ImVec2(10.0f, 6.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);

    ImVec4* c = style.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.09f, 0.10f, 0.13f, 1.00f);
    c[ImGuiCol_ChildBg] = ImVec4(0.12f, 0.14f, 0.18f, 1.00f);
    c[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.19f, 0.25f, 1.00f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.22f, 0.27f, 0.36f, 1.00f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.26f, 0.34f, 0.46f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.19f, 0.35f, 0.56f, 1.00f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.25f, 0.46f, 0.72f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.15f, 0.30f, 0.49f, 1.00f);
    c[ImGuiCol_Tab] = ImVec4(0.14f, 0.17f, 0.22f, 1.00f);
    c[ImGuiCol_TabHovered] = ImVec4(0.24f, 0.44f, 0.68f, 1.00f);
    c[ImGuiCol_TabSelected] = ImVec4(0.20f, 0.39f, 0.62f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.20f, 0.38f, 0.60f, 0.75f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.26f, 0.48f, 0.74f, 0.90f);
    c[ImGuiCol_CheckMark] = ImVec4(0.45f, 0.80f, 1.00f, 1.00f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.36f, 0.68f, 0.95f, 1.00f);
    c[ImGuiCol_Border] = ImVec4(0.24f, 0.28f, 0.36f, 0.65f);
}

std::string MouseButtonName(uint8_t button) {
    switch (button) {
    case SDL_BUTTON_LEFT: return "Mouse Left";
    case SDL_BUTTON_RIGHT: return "Mouse Right";
    case SDL_BUTTON_MIDDLE: return "Mouse Middle";
    case SDL_BUTTON_X1: return "Mouse X1";
    case SDL_BUTTON_X2: return "Mouse X2";
    default: return "";
    }
}

} // namespace

extern "C" void gintama_launcher_apply_saved(GintamaLaunchConfig* cfg) {
    if (!cfg) return;
    LauncherState st;
    st.LoadDefaults(cfg);
    if (cfg->config_path[0]) st.LoadIni(cfg->config_path);
    st.ApplyToEnvAndConfig(cfg);
}

extern "C" int gintama_launcher_run(GintamaLaunchConfig* cfg) {
    if (!cfg) return 0;

    LauncherState st;
    st.LoadDefaults(cfg);
    if (cfg->config_path[0]) {
        st.LoadIni(cfg->config_path);
    }

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "Launcher: SDL_Init failed: %s\n", SDL_GetError());
        return 0;
    }

    // Enumerate displays for the Graphics dropdown
    std::vector<std::string> display_labels;
    display_labels.push_back("Primary Display (Auto)");
    int disp_count = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&disp_count)) {
        for (int i = 0; i < disp_count; ++i) {
            const char* name = SDL_GetDisplayName(ids[i]);
            const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(ids[i]);
            char buf[160];
            std::snprintf(buf, sizeof(buf), "Display %d: %s (%dx%d)", i + 1, name ? name : "Monitor",
                          mode ? mode->w : 0, mode ? mode->h : 0);
            display_labels.push_back(buf);
        }
        SDL_free(ids);
    }
    if (st.display_idx >= int(display_labels.size())) st.display_idx = 0;

    SDL_Window* window = SDL_CreateWindow("Gintama Rumble — PC Launcher & Settings", 860, 600,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        std::fprintf(stderr, "Launcher: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 0;
    }
    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) {
        std::fprintf(stderr, "Launcher: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 0;
    }
    SDL_SetRenderVSync(renderer, 1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ApplyGintamaStyle();

#ifdef BB_FONT_PATH
    if (fs::is_regular_file(BB_FONT_PATH)) {
        io.Fonts->AddFontFromFileTTF(BB_FONT_PATH, 16.0f);
    }
#endif

    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    SfoInfo sfo = InspectGameDir(st.game_dir);
    FolderPickResult pick;
    int rebind_index = -1;
    std::string status_msg;
    bool status_is_error = false;
    bool launch_play = false;
    bool running = true;

    while (running) {
        // Apply folder picker result if ready
        {
            std::scoped_lock lock(pick.mu);
            if (pick.ready) {
                if (pick.target == 0) {
                    std::snprintf(st.game_dir, sizeof(st.game_dir), "%s", pick.chosen.c_str());
                    sfo = InspectGameDir(st.game_dir);
                } else {
                    std::snprintf(st.user_dir, sizeof(st.user_dir), "%s", pick.chosen.c_str());
                }
                pick.ready = false;
            }
        }

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                running = false;
                break;
            }
            // Capture live key/mouse rebind before ImGui consumes it
            if (rebind_index >= 0) {
                if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
                    if (ev.key.scancode == SDL_SCANCODE_ESCAPE) {
                        rebind_index = -1;
                        continue;
                    }
                    if (ev.key.scancode == SDL_SCANCODE_DELETE) {
                        st.key_binds[rebind_index].clear();
                        rebind_index = -1;
                        continue;
                    }
                    const char* kname = SDL_GetScancodeName(ev.key.scancode);
                    if (kname && kname[0]) {
                        st.key_binds[rebind_index] = kname;
                        rebind_index = -1;
                        continue;
                    }
                } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                    std::string mname = MouseButtonName(ev.button.button);
                    if (!mname.empty()) {
                        st.key_binds[rebind_index] = mname;
                        rebind_index = -1;
                        continue;
                    }
                } else if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                    if (ev.wheel.y > 0) st.key_binds[rebind_index] = "Wheel Up";
                    else if (ev.wheel.y < 0) st.key_binds[rebind_index] = "Wheel Down";
                    rebind_index = -1;
                    continue;
                }
            }
            ImGui_ImplSDL3_ProcessEvent(&ev);
        }

        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();

        int ww = 0, wh = 0;
        SDL_GetWindowSize(window, &ww, &wh);
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(float(ww), float(wh)));
        ImGui::Begin("##GintamaLauncher", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus);

        // Header
        ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.00f, 1.00f), "GINTAMA RUMBLE — PC x64 Native Runtime");
        ImGui::SameLine();
        ImGui::TextDisabled("  (Supports CUSA08278 JP & CUSA08279 Asia/EN)");
        ImGui::Separator();

        // Main content area leaving room for footer
        const float footer_h = 56.0f;
        ImGui::BeginChild("##TabsArea", ImVec2(0, -footer_h), false);
        if (ImGui::BeginTabBar("##MainTabs")) {
            // ================= TAB 1: GAME =================
            if (ImGui::BeginTabItem("  Game  ")) {
                ImGui::Spacing();
                ImGui::Text("PS4 Game Dump Folder (contains eboot.bin & sce_sys/param.sfo):");
                ImGui::SetNextItemWidth(-115.0f);
                if (ImGui::InputText("##GameDir", st.game_dir, sizeof(st.game_dir))) {
                    sfo = InspectGameDir(st.game_dir);
                }
                ImGui::SameLine();
                if (ImGui::Button("Browse...##Game", ImVec2(105, 0))) {
                    std::scoped_lock lock(pick.mu);
                    if (!pick.pending) {
                        pick.pending = true;
                        pick.target = 0;
                        SDL_ShowOpenFolderDialog(OnFolderPicked, &pick, window, st.game_dir, false);
                    }
                }

                // Live Title ID status badge
                if (sfo.eboot_found && sfo.supported) {
                    const char* region = (sfo.title_id == "CUSA08278") ? "Japan" : "Asia / English";
                    ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.50f, 1.0f),
                                       "Detected: %s [%s — %s, v%s] (Ready)", sfo.title.c_str(),
                                       sfo.title_id.c_str(), region, sfo.app_ver.c_str());
                } else if (sfo.eboot_found) {
                    ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.30f, 1.0f),
                                       "Warning: Found eboot.bin (%s), expected CUSA08278 or CUSA08279.",
                                       sfo.title_id.empty() ? "unknown ID" : sfo.title_id.c_str());
                } else {
                    ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1.0f),
                                       "eboot.bin not found in this folder. Please select your decrypted dump.");
                }

                ImGui::Spacing();
                ImGui::Text("Saves & Shader Cache Folder:");
                ImGui::SetNextItemWidth(-115.0f);
                ImGui::InputText("##UserDir", st.user_dir, sizeof(st.user_dir));
                ImGui::SameLine();
                if (ImGui::Button("Browse...##User", ImVec2(105, 0))) {
                    std::scoped_lock lock(pick.mu);
                    if (!pick.pending) {
                        pick.pending = true;
                        pick.target = 1;
                        SDL_ShowOpenFolderDialog(OnFolderPicked, &pick, window, st.user_dir, false);
                    }
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                ImGui::SetNextItemWidth(280.0f);
                if (ImGui::BeginCombo("Console Language", kLanguages[st.language_idx].label)) {
                    for (int i = 0; i < kLangCount; ++i) {
                        if (ImGui::Selectable(kLanguages[i].label, i == st.language_idx)) st.language_idx = i;
                    }
                    ImGui::EndCombo();
                }

                ImGui::SetNextItemWidth(280.0f);
                ImGui::InputText("Player Name", st.user_name, sizeof(st.user_name));

                ImGui::Spacing();
                ImGui::TextDisabled("Tip: Press [Insert] or hold [L3+R3] in-game to open the live overlay menu.");
                ImGui::EndTabItem();
            }

            // ================= TAB 2: GRAPHICS =================
            if (ImGui::BeginTabItem("  Graphics  ")) {
                ImGui::Spacing();
                ImGui::SetNextItemWidth(380.0f);
                if (ImGui::BeginCombo("Monitor / Display", display_labels[st.display_idx].c_str())) {
                    for (int i = 0; i < int(display_labels.size()); ++i) {
                        if (ImGui::Selectable(display_labels[i].c_str(), i == st.display_idx)) st.display_idx = i;
                    }
                    ImGui::EndCombo();
                }

                ImGui::SetNextItemWidth(280.0f);
                const char* win_modes[] = {"Windowed", "Borderless Fullscreen"};
                ImGui::Combo("Window Mode", &st.fullscreen, win_modes, 2);

                ImGui::SetNextItemWidth(280.0f);
                if (ImGui::BeginCombo("Window Resolution", kResPresets[st.res_idx].label)) {
                    for (int i = 0; i < kResCount; ++i) {
                        if (ImGui::Selectable(kResPresets[i].label, i == st.res_idx)) st.res_idx = i;
                    }
                    ImGui::EndCombo();
                }

                ImGui::SetNextItemWidth(280.0f);
                ImGui::Combo("FPS Limit", &st.fps_idx, kFpsLabels, kFpsCount);

                ImGui::SetNextItemWidth(280.0f);
                ImGui::Combo("Anisotropic Filtering", &st.aniso_idx, kAnisoLabels, kAnisoCount);

                ImGui::SetNextItemWidth(280.0f);
                ImGui::Combo("Low Latency", &st.low_latency_idx, kLowLatencyLabels, 3);

                ImGui::SetNextItemWidth(280.0f);
                ImGui::Combo("Upscaler", &st.upscaler_idx, kUpscalerLabels, 3);

                ImGui::Spacing();
                ImGui::Checkbox("Fast Boot & Direct Memory Chunking (BB_LAYER_MEMORY=0, Recommended)", &st.fast_memory);
                ImGui::Checkbox("Show FPS Counter Overlay", &st.show_fps);

                ImGui::EndTabItem();
            }

            // ================= TAB 3: CONTROLS =================
            if (ImGui::BeginTabItem("  Controls  ")) {
                ImGui::Spacing();
                if (ImGui::Button("Preset: Gintama Musou (WASD + J/K/L/I)")) st.ApplyPreset(true);
                ImGui::SameLine();
                if (ImGui::Button("Preset: Mouse + WASD")) st.ApplyPreset(false);
                ImGui::SameLine();
                ImGui::Checkbox("Mouse Look", &st.mouse_look);

                ImGui::SetNextItemWidth(220.0f);
                ImGui::SliderInt("Gamepad Stick Deadzone", &st.pad_deadzone, 0, 35);

                // Show connected gamepads
                int gp_count = 0;
                if (SDL_JoystickID* jids = SDL_GetGamepads(&gp_count)) {
                    if (gp_count > 0) {
                        ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.55f, 1.0f), "Connected Gamepad(s): %d (%s)", gp_count,
                                           SDL_GetGamepadNameForID(jids[0]) ? SDL_GetGamepadNameForID(jids[0]) : "Gamepad");
                    } else {
                        ImGui::TextDisabled("Connected Gamepad(s): None (Keyboard & Mouse active)");
                    }
                    SDL_free(jids);
                }

                if (rebind_index >= 0) {
                    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f),
                                       "Listening for [%s]... Press any key or mouse button (Esc = cancel, Del = unbind)",
                                       kControls[rebind_index].label);
                } else {
                    ImGui::TextDisabled("Click any binding button to remap (comma-separated aliases supported in gintama.ini).");
                }

                ImGui::BeginChild("##KeyTable", ImVec2(0, 0), true);
                if (ImGui::BeginTable("##BindTbl", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
                    ImGui::TableSetupColumn("PS4 Input", ImGuiTableColumnFlags_WidthStretch, 0.58f);
                    ImGui::TableSetupColumn("Keyboard / Mouse Binding", ImGuiTableColumnFlags_WidthStretch, 0.42f);
                    ImGui::TableHeadersRow();
                    for (int i = 0; i < kControlCount; ++i) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(kControls[i].label);
                        ImGui::TableSetColumnIndex(1);
                        std::string btn_txt = (rebind_index == i)
                                                  ? ">>> Press Key... <<<"
                                                  : (st.key_binds[i].empty() ? "(Unbound)" : st.key_binds[i]);
                        btn_txt += "##bind_" + std::to_string(i);
                        if (ImGui::Button(btn_txt.c_str(), ImVec2(-1, 0))) {
                            rebind_index = (rebind_index == i) ? -1 : i;
                        }
                    }
                    ImGui::EndTable();
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            // ================= TAB 4: AUDIO & ADVANCED =================
            if (ImGui::BeginTabItem("  Audio & Advanced  ")) {
                ImGui::Spacing();
                ImGui::Checkbox("Enable Audio Output (WASAPI / PulseAudio)", &st.audio_enabled);
                ImGui::Checkbox("Save Frame Stats & Debug Logs", &st.save_log);
                ImGui::Checkbox("Skip CPU Instruction Check (BB_SKIP_CPU_CHECK)", &st.skip_cpu_check);
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                ImGui::Text("Config File: %s", cfg->config_path[0] ? cfg->config_path : "gintama.ini");
                ImGui::Spacing();
                if (ImGui::Button("Reset All Settings to Default")) {
                    st.LoadDefaults(cfg);
                    sfo = InspectGameDir(st.game_dir);
                    status_msg = "Defaults restored (click Save or Play to write gintama.ini).";
                    status_is_error = false;
                }
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }
        ImGui::EndChild();

        // Footer bar
        ImGui::Separator();
        if (!status_msg.empty()) {
            ImGui::TextColored(status_is_error ? ImVec4(1.0f, 0.42f, 0.42f, 1.0f) : ImVec4(0.45f, 0.90f, 0.55f, 1.0f),
                               "%s", status_msg.c_str());
        } else {
            ImGui::TextDisabled("Config: %s", cfg->config_path[0] ? cfg->config_path : "gintama.ini");
        }

        const float btn_w = 110.0f;
        const float play_w = 190.0f;
        const float total_w = btn_w * 2 + play_w + 20.0f;
        ImGui::SameLine(std::max(10.0f, float(ww) - total_w - 16.0f));

        if (ImGui::Button("Save", ImVec2(btn_w, 34))) {
            if (st.SaveIni(cfg->config_path[0] ? cfg->config_path : "gintama.ini")) {
                status_msg = "Settings saved.";
                status_is_error = false;
            } else {
                status_msg = "Failed to save config file.";
                status_is_error = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Exit", ImVec2(btn_w, 34))) {
            running = false;
        }
        ImGui::SameLine();

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.56f, 0.34f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.68f, 0.42f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.12f, 0.45f, 0.27f, 1.0f));
        ImGui::BeginDisabled(!sfo.eboot_found);
        if (ImGui::Button("PLAY GINTAMA", ImVec2(play_w, 34))) {
            st.SaveIni(cfg->config_path[0] ? cfg->config_path : "gintama.ini");
            st.ApplyToEnvAndConfig(cfg);
            std::string err;
            if (EnsurePrepared(cfg, err)) {
                launch_play = true;
                running = false;
            } else {
                status_msg = err;
                status_is_error = true;
            }
        }
        ImGui::EndDisabled();
        ImGui::PopStyleColor(3);

        ImGui::End();

        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 20, 22, 28, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    return launch_play ? 1 : 0;
}
