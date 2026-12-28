// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
// Authentic PC game launcher UI for Gintama Rumble (CUSA08278 / CUSA08279).
// Uses SDL3 + SDL_Renderer + Dear ImGui and loads official art dynamically at runtime
// from the user's own dump (<game_dir>/sce_sys/pic1.png and icon0.png) via FFmpeg.
#include "gintama_launcher.h"
#include "bbport_trophy_data.h"
#include "ps4_pkg_installer.h"
#include "../../src/runtime_cheats.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include <imgui.h>

extern "C" int bbgpu_trophy_decrypt_now(const char* sce_sys, const char* user_dir, const char* key_hex);
extern "C" int runtime_file_host_path(const char* guest, char* out, std::size_t size);
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path ExeDir() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return fs::path(buf).parent_path();
#else
    char buf[4096] = {};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) return fs::path(std::string(buf, size_t(n))).parent_path();
#endif
    return fs::current_path();
}

void SetEnvVar(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
#endif
}

struct DecodedImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
};

bool LoadPngRgba(const fs::path& path, DecodedImage& out) {
    out = {};
    if (!fs::is_regular_file(path)) return false;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.string().c_str(), nullptr, nullptr) < 0) return false;
    bool ok = false;
    if (avformat_find_stream_info(fmt, nullptr) >= 0) {
        int sidx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (sidx >= 0) {
            const AVCodecParameters* par = fmt->streams[sidx]->codecpar;
            const AVCodec* codec = avcodec_find_decoder(par->codec_id);
            if (codec) {
                AVCodecContext* ctx = avcodec_alloc_context3(codec);
                if (ctx && avcodec_parameters_to_context(ctx, par) >= 0 && avcodec_open2(ctx, codec, nullptr) >= 0) {
                    AVPacket* pkt = av_packet_alloc();
                    AVFrame* frm = av_frame_alloc();
                    while (av_read_frame(fmt, pkt) >= 0) {
                        if (pkt->stream_index == sidx && avcodec_send_packet(ctx, pkt) >= 0) {
                            if (avcodec_receive_frame(ctx, frm) >= 0) {
                                SwsContext* sws = sws_getContext(frm->width, frm->height,
                                                                 static_cast<AVPixelFormat>(frm->format), frm->width,
                                                                 frm->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr,
                                                                 nullptr, nullptr);
                                if (sws) {
                                    out.width = frm->width;
                                    out.height = frm->height;
                                    out.rgba.resize(size_t(frm->width) * size_t(frm->height) * 4u);
                                    uint8_t* dst[4] = {out.rgba.data(), nullptr, nullptr, nullptr};
                                    int linesize[4] = {frm->width * 4, 0, 0, 0};
                                    sws_scale(sws, frm->data, frm->linesize, 0, frm->height, dst, linesize);
                                    sws_freeContext(sws);
                                    ok = true;
                                }
                                break;
                            }
                        }
                        av_packet_unref(pkt);
                    }
                    av_frame_free(&frm);
                    av_packet_free(&pkt);
                }
                avcodec_free_context(&ctx);
            }
        }
    }
    avformat_close_input(&fmt);
    return ok;
}

struct GfxTex {
    SDL_Texture* tex = nullptr;
    int w = 0;
    int h = 0;

    void Destroy() {
        if (tex) {
            SDL_DestroyTexture(tex);
            tex = nullptr;
        }
        w = h = 0;
    }

    bool LoadFromPng(SDL_Renderer* r, const fs::path& p, DecodedImage* keep_rgba = nullptr) {
        Destroy();
        DecodedImage img;
        if (!LoadPngRgba(p, img)) return false;
        SDL_Surface* surf = SDL_CreateSurfaceFrom(img.width, img.height, SDL_PIXELFORMAT_RGBA32, img.rgba.data(),
                                                  img.width * 4);
        if (!surf) return false;
        tex = SDL_CreateTextureFromSurface(r, surf);
        SDL_DestroySurface(surf);
        if (!tex) return false;
        SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
        w = img.width;
        h = img.height;
        if (keep_rgba) *keep_rgba = std::move(img);
        return true;
    }
};

enum BadgeKind {
    BADGE_NONE,
    BADGE_CROSS,
    BADGE_CIRCLE,
    BADGE_SQUARE,
    BADGE_TRIANGLE,
    BADGE_PILL,
};

struct ControlRow {
    const char* ini_key;
    const char* short_tag;
    const char* action;
    BadgeKind badge;
    const char* default_musou;
    const char* default_mouse;
};

constexpr ControlRow kControls[] = {
    {"square", "[]", "Light Attack", BADGE_SQUARE, "J", "Tab, R"},
    {"triangle", "/\\", "Heavy Attack", BADGE_TRIANGLE, "I", "Q"},
    {"cross", "X", "Confirm / Jump", BADGE_CROSS, "K, Return", "F, Return"},
    {"circle", "O", "Cancel / Dash", BADGE_CIRCLE, "L, Space", "Space"},
    {"l1", "L1", "Guard / Lock-On", BADGE_PILL, "U, Left Shift", "E, Mouse X2"},
    {"r1", "R1", "Awakening / Rumble", BADGE_PILL, "O", "Mouse Left"},
    {"l2", "L2", "Assist Slot 1", BADGE_PILL, "Q", "Mouse Right"},
    {"r2", "R2", "Assist Slot 2", BADGE_PILL, "E", "Left Shift+Mouse Left, Mouse X1"},
    {"l3", "L3", "Left Stick Click", BADGE_PILL, "Left Ctrl", "Left Ctrl"},
    {"r3", "R3", "Camera Reset / Lock", BADGE_PILL, "C", "C, Mouse Middle"},
    {"options", "OPT", "Pause / Menu", BADGE_PILL, "Escape", "Escape"},
    {"touchpad", "PAD", "Map / Status", BADGE_PILL, "Tab, G", "G"},
    {"move_up", "LS^", "Move Forward", BADGE_NONE, "W", "W"},
    {"move_down", "LSv", "Move Back", BADGE_NONE, "S", "S"},
    {"move_left", "LS<", "Move Left", BADGE_NONE, "A", "A"},
    {"move_right", "LS>", "Move Right", BADGE_NONE, "D", "D"},
    {"look_up", "RS^", "Camera Up", BADGE_NONE, "T", "I"},
    {"look_down", "RSv", "Camera Down", BADGE_NONE, "G", "K"},
    {"look_left", "RS<", "Camera Left", BADGE_NONE, "F", "J"},
    {"look_right", "RS>", "Camera Right", BADGE_NONE, "H", "L"},
    {"up", "UP", "D-Pad Up", BADGE_NONE, "Up, 1", "Up, 3"},
    {"down", "DN", "D-Pad Down", BADGE_NONE, "Down, 2", "Down, 4"},
    {"left", "LT", "D-Pad Left", BADGE_NONE, "Left, 3", "Left, 1"},
    {"right", "RT", "D-Pad Right", BADGE_NONE, "Right, 4", "Right, 2"},
};
constexpr int kControlCount = int(sizeof(kControls) / sizeof(kControls[0]));

struct ResPreset {
    const char* label;
    int w;
    int h;
};
constexpr ResPreset kResPresets[] = {
    {"1280 x 720 (HD 16:9)", 1280, 720},
    {"1280 x 800 (16:10)", 1280, 800},
    {"1366 x 768", 1366, 768},
    {"1440 x 900 (16:10)", 1440, 900},
    {"1600 x 900 (16:9)", 1600, 900},
    {"1920 x 1080 (Full HD 16:9)", 1920, 1080},
    {"1920 x 1200 (16:10)", 1920, 1200},
    {"2560 x 1080 (21:9 Ultrawide)", 2560, 1080},
    {"2560 x 1440 (QHD 16:9)", 2560, 1440},
    {"3440 x 1440 (21:9 Ultrawide)", 3440, 1440},
    {"3840 x 1080 (32:9 Super Ultrawide)", 3840, 1080},
    {"3840 x 2160 (4K UHD 16:9)", 3840, 2160},
};
constexpr int kResCount = int(sizeof(kResPresets) / sizeof(kResPresets[0]));

constexpr const char* kAspectValues[] = {"auto", "4:3", "16:9", "16:10", "21:9", "32:9"};
constexpr const char* kAspectLabels[] = {
    "Auto (Fill Screen)",
    "4:3 (Classic)",
    "16:9 (Original)",
    "16:10 (Widescreen)",
    "21:9 (Ultrawide)",
    "32:9 (Super Ultrawide)",
};
constexpr int kAspectCount = 6;

struct LangOption {
    int code;
    const char* label;
};
constexpr LangOption kLanguages[] = {
    {1, "English (US)"},
    {0, "Japanese"},
    {10, "Traditional Chinese"},
    {11, "Simplified Chinese"},
    {9, "Korean"},
    {18, "English (UK)"},
};
constexpr int kLangCount = int(sizeof(kLanguages) / sizeof(kLanguages[0]));

constexpr int kFpsValues[] = {0, 30, 60, 90, 120, 144};
constexpr const char* kFpsLabels[] = {"Uncapped", "30 FPS", "60 FPS", "90 FPS", "120 FPS", "144 FPS"};
constexpr int kFpsCount = 6;

constexpr int kAnisoValues[] = {1, 2, 4, 8, 16};
constexpr const char* kAnisoLabels[] = {"Off (1x)", "2x", "4x", "8x", "16x"};
constexpr int kAnisoCount = 5;

constexpr const char* kLowLatencyValues[] = {"off", "on", "boost"};

constexpr const char* kUpscalerValues[] = {"off", "fsr1", "fsr3", "fsr4", "fsr_amd", "dlss", "taa"};
constexpr const char* kUpscalerLabels[] = {
    "Off (Native)",
    "AMD FSR 1.0 (Spatial)",
    "AMD FSR 3.1 (Temporal)",
    "AMD FSR 4 (INT8)",
    "AMD FSR 4 (AMD DLL)",
    "NVIDIA DLSS (RTX)",
    "TAA (Native AA)",
};
constexpr int kUpscalerCount = 7;

constexpr const char* kPresetLabels[] = {
    "Native AA (100%)",
    "Quality (67%)",
    "Balanced (59%)",
    "Performance (50%)",
    "Ultra Performance (33%)",
};
constexpr int kPresetCount = 5;

constexpr const char* kFrameGenValues[] = {"off", "fsr3", "fsr_amd", "dlss"};
constexpr const char* kFrameGenLabels[] = {
    "Off",
    "AMD FSR 3.1 Frame Gen (2x)",
    "AMD FSR 4 Frame Gen (AMD DLL)",
    "NVIDIA DLSS Frame Gen (RTX 40/50)",
};
constexpr int kFrameGenCount = 4;

constexpr const char* kTexQualValues[] = {"auto", "full", "half", "quarter"};
constexpr const char* kTexQualLabels[] = {"Auto", "Full (Original)", "Half (Low VRAM)", "Quarter"};
constexpr int kTexQualCount = 4;

constexpr const char* kPromptStyleValues[] = {"auto", "playstation", "xbox", "keyboard"};
constexpr const char* kPromptStyleLabels[] = {
    "Auto (Follow Active Device)",
    "PlayStation (PS4 Original)",
    "Xbox (A / B / X / Y)",
    "Keyboard & Mouse (Bound Keys)",
};
constexpr int kPromptStyleCount = 4;

enum GpuVendor { GPU_UNKNOWN = 0, GPU_AMD, GPU_NVIDIA, GPU_INTEL };

struct GpuProbeInfo {
    bool valid = false;
    GpuVendor vendor = GPU_UNKNOWN;
    std::string name;
    int vram_gib = 0;
    bool has_anti_lag = false;
    bool has_reflex = false;
    bool has_dlss_dll = false;
    bool has_amd_fsr_dll = false;
};

GpuProbeInfo ProbeVulkanGpu() {
    GpuProbeInfo info{};
    info.has_dlss_dll = fs::is_regular_file("nvngx_dlss.dll") || fs::is_regular_file("out/win-build/nvngx_dlss.dll");
    info.has_amd_fsr_dll = fs::is_regular_file("amd_fidelityfx_loader_vk.dll") ||
                           fs::is_regular_file("out/win-build/amd_fidelityfx_loader_vk.dll");

    if (!SDL_Vulkan_LoadLibrary(nullptr)) return info;
    auto vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    if (!vkGetInstanceProcAddr) {
        SDL_Vulkan_UnloadLibrary();
        return info;
    }
    auto vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(vkGetInstanceProcAddr(nullptr, "vkCreateInstance"));
    if (!vkCreateInstance) {
        SDL_Vulkan_UnloadLibrary();
        return info;
    }

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "GintamaLauncher";
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;

    VkInstance inst = VK_NULL_HANDLE;
    if (vkCreateInstance(&ci, nullptr, &inst) != VK_SUCCESS || !inst) {
        SDL_Vulkan_UnloadLibrary();
        return info;
    }

    auto vkDestroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(vkGetInstanceProcAddr(inst, "vkDestroyInstance"));
    auto vkEnumeratePhysicalDevices =
        reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(vkGetInstanceProcAddr(inst, "vkEnumeratePhysicalDevices"));
    auto vkGetPhysicalDeviceProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties"));
    auto vkGetPhysicalDeviceMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceMemoryProperties"));
    auto vkEnumerateDeviceExtensionProperties = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        vkGetInstanceProcAddr(inst, "vkEnumerateDeviceExtensionProperties"));

    if (vkEnumeratePhysicalDevices && vkGetPhysicalDeviceProperties) {
        uint32_t count = 0;
        if (vkEnumeratePhysicalDevices(inst, &count, nullptr) == VK_SUCCESS && count > 0) {
            std::vector<VkPhysicalDevice> devs(count);
            if (vkEnumeratePhysicalDevices(inst, &count, devs.data()) == VK_SUCCESS) {
                VkPhysicalDevice best = devs[0];
                VkPhysicalDeviceProperties best_props{};
                vkGetPhysicalDeviceProperties(best, &best_props);
                for (VkPhysicalDevice d : devs) {
                    VkPhysicalDeviceProperties p{};
                    vkGetPhysicalDeviceProperties(d, &p);
                    if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
                        best_props.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                        best = d;
                        best_props = p;
                    }
                }
                info.valid = true;
                info.name = best_props.deviceName;
                if (best_props.vendorID == 0x1002) info.vendor = GPU_AMD;
                else if (best_props.vendorID == 0x10DE) info.vendor = GPU_NVIDIA;
                else if (best_props.vendorID == 0x8086) info.vendor = GPU_INTEL;

                if (vkGetPhysicalDeviceMemoryProperties) {
                    VkPhysicalDeviceMemoryProperties mp{};
                    vkGetPhysicalDeviceMemoryProperties(best, &mp);
                    uint64_t best_heap = 0;
                    for (uint32_t i = 0; i < mp.memoryHeapCount; ++i) {
                        if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                            best_heap = std::max(best_heap, static_cast<uint64_t>(mp.memoryHeaps[i].size));
                        }
                    }
                    info.vram_gib = int((best_heap + (512ULL << 20)) >> 30);
                }

                if (vkEnumerateDeviceExtensionProperties) {
                    uint32_t ext_count = 0;
                    if (vkEnumerateDeviceExtensionProperties(best, nullptr, &ext_count, nullptr) == VK_SUCCESS &&
                        ext_count > 0) {
                        std::vector<VkExtensionProperties> exts(ext_count);
                        if (vkEnumerateDeviceExtensionProperties(best, nullptr, &ext_count, exts.data()) ==
                            VK_SUCCESS) {
                            for (const auto& e : exts) {
                                if (std::strcmp(e.extensionName, "VK_AMD_anti_lag") == 0) info.has_anti_lag = true;
                                if (std::strcmp(e.extensionName, "VK_NV_low_latency2") == 0) info.has_reflex = true;
                            }
                        }
                    }
                }
            }
        }
    }

    if (vkDestroyInstance) vkDestroyInstance(inst, nullptr);
    SDL_Vulkan_UnloadLibrary();
    return info;
}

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
    info.supported = (info.title_id == "CUSA08201" || info.title_id == "CUSA08278" || info.title_id == "CUSA08279");
    return info;
}

std::string NormalizeDirPath(std::string s) {
    while (s.size() > 1) {
#ifdef _WIN32
        if (s.back() != '/' && s.back() != '\\') break;
        if (s.size() == 3 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':') break;
#else
        if (s.back() != '/') break;
#endif
        s.pop_back();
    }
    return s;
}

struct LauncherState {
    char game_dir[1024] = "";
    char user_dir[1024] = "";
    char user_name[64] = "Gintoki";
    int language_idx = 0;

    int display_idx = 0;
    int fullscreen = 0;
    int res_idx = 0;
    std::string preserved_output_res;
    bool output_res_dirty = false;
    int aspect_idx = 0;
    float fov_scale = 1.0f;
    bool vsync = true;
    int fps_idx = 2;
    int aniso_idx = 4;
    int tex_qual_idx = 0;
    int low_latency_idx = 1;
    int upscaler_idx = 0;
    int preset_idx = 1;
    bool sharpen_enabled = true;
    float sharpness = 0.35f;
    int frame_gen_idx = 0;
    bool fast_memory = false;
    bool show_fps = false;
    bool effect_dof = true;
    bool effect_motion_blur = true;

    bool audio_enabled = true;
    int prompt_style_idx = 0; // 0=Auto, 1=PlayStation, 2=Xbox, 3=Keyboard
    bool mouse_look = false;
    int pad_deadzone = 5;
    bool save_log = false;
    bool skip_cpu_check = false;

    std::string key_binds[kControlCount];
    std::map<std::string, std::string> extra_ini;

    void LoadDefaults(const GintamaLaunchConfig* cfg) {
        std::string def_game;
        if (cfg && cfg->game_dir[0]) {
            def_game = cfg->game_dir;
        } else {
            fs::path local_game = ExeDir() / "game";
            std::error_code ec;
            if (fs::is_regular_file(local_game / "eboot.bin", ec)) def_game = local_game.string();
        }
        std::string def_user = (cfg && cfg->user_dir[0]) ? std::string(cfg->user_dir)
                                                         : (ExeDir() / "user").string();
        std::snprintf(game_dir, sizeof(game_dir), "%s", def_game.c_str());
        std::snprintf(user_dir, sizeof(user_dir), "%s", def_user.c_str());
        std::snprintf(user_name, sizeof(user_name), "Gintoki");
        language_idx = 0;
        display_idx = 0;
        fullscreen = 0;
        res_idx = 0;
        preserved_output_res.clear();
        output_res_dirty = true;
        aspect_idx = 0;
        fov_scale = 1.0f;
        vsync = true;
        fps_idx = 2;
        aniso_idx = 4;
        tex_qual_idx = 0;
        low_latency_idx = 1;
        upscaler_idx = 0;
        preset_idx = 1;
        sharpen_enabled = true;
        sharpness = 0.35f;
        frame_gen_idx = 0;
        fast_memory = false;
        show_fps = false;
        effect_dof = true;
        effect_motion_blur = true;
        audio_enabled = true;
        prompt_style_idx = 0;
        mouse_look = false;
        pad_deadzone = 5;
        save_log = false;
        skip_cpu_check = false;
        for (int i = 0; i < kControlCount; ++i) key_binds[i] = kControls[i].default_musou;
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
        int loaded_res_w = 0;
        int loaded_res_h = 0;
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (line.empty() || line[0] == '#' || line[0] == ';') continue;
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            if (k == "launcher.game_dir") {
                std::string nd = NormalizeDirPath(v);
                std::snprintf(game_dir, sizeof(game_dir), "%s", nd.c_str());
            } else if (k == "launcher.user_dir") {
                std::string nd = NormalizeDirPath(v);
                std::snprintf(user_dir, sizeof(user_dir), "%s", nd.c_str());
            } else if (k == "launcher.user_name") std::snprintf(user_name, sizeof(user_name), "%s", v.c_str());
            else if (k == "launcher.language") {
                int code = std::atoi(v.c_str());
                for (int i = 0; i < kLangCount; ++i) if (kLanguages[i].code == code) language_idx = i;
            } else if (k == "launcher.display") display_idx = std::max(0, std::atoi(v.c_str()));
            else if (k == "launcher.fullscreen") fullscreen = std::clamp(std::atoi(v.c_str()), 0, 1);
            else if (k == "launcher.res_w") {
                loaded_res_w = std::atoi(v.c_str());
            } else if (k == "launcher.res_h") {
                loaded_res_h = std::atoi(v.c_str());
            } else if (k == "aspect_ratio") {
                for (int i = 0; i < kAspectCount; ++i) if (v == kAspectValues[i]) aspect_idx = i;
            } else if (k == "fov_scale") {
                float fv = float(std::atof(v.c_str()));
                if (std::isfinite(fv)) fov_scale = std::clamp(fv, 0.70f, 1.40f);
            } else if (k == "vsync") {
                vsync = std::atoi(v.c_str()) != 0;
            } else if (k == "output_res") {
                preserved_output_res = v;
                output_res_dirty = false;
            } else if (k == "launcher.fps_limit") {
                int fps = std::atoi(v.c_str());
                for (int i = 0; i < kFpsCount; ++i) if (kFpsValues[i] == fps) fps_idx = i;
            } else if (k == "launcher.aniso") {
                int an = std::atoi(v.c_str());
                for (int i = 0; i < kAnisoCount; ++i) if (kAnisoValues[i] == an) aniso_idx = i;
            } else if (k == "texture_quality") {
                for (int i = 0; i < kTexQualCount; ++i) if (v == kTexQualValues[i]) tex_qual_idx = i;
            } else if (k == "low_latency") {
                for (int i = 0; i < 3; ++i) if (v == kLowLatencyValues[i]) low_latency_idx = i;
            } else if (k == "upscaler") {
                if (v == "none" || v == "off") upscaler_idx = 0;
                else if (v == "fsr411") upscaler_idx = 3;
                else {
                    for (int i = 0; i < kUpscalerCount; ++i) {
                        if (v == kUpscalerValues[i]) upscaler_idx = i;
                    }
                }
            } else if (k == "preset") {
                preset_idx = std::clamp(std::atoi(v.c_str()), 0, kPresetCount - 1);
            } else if (k == "sharpen") {
                sharpen_enabled = std::atoi(v.c_str()) != 0;
            } else if (k == "sharpness") {
                sharpness = std::clamp(float(std::atof(v.c_str())), 0.0f, 1.0f);
            } else if (k == "frame_generation") {
                for (int i = 0; i < kFrameGenCount; ++i) if (v == kFrameGenValues[i]) frame_gen_idx = i;
            } else if (k == "launcher.fast_memory") fast_memory = std::atoi(v.c_str()) != 0;
            else if (k == "show_fps") show_fps = std::atoi(v.c_str()) != 0;
            else if (k == "effect_dof") effect_dof = std::atoi(v.c_str()) != 0;
            else if (k == "effect_motion_blur") effect_motion_blur = std::atoi(v.c_str()) != 0;
            else if (k == "launcher.audio") audio_enabled = std::atoi(v.c_str()) != 0;
            else if (k == "button_prompts") {
                for (int i = 0; i < kPromptStyleCount; ++i) if (v == kPromptStyleValues[i]) prompt_style_idx = i;
            } else if (k == "mouse_look") mouse_look = std::atoi(v.c_str()) != 0;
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
        if (loaded_res_w > 0) {
            bool exact = false;
            for (int i = 0; i < kResCount; ++i) {
                if (kResPresets[i].w == loaded_res_w && (loaded_res_h <= 0 || kResPresets[i].h == loaded_res_h)) {
                    res_idx = i;
                    exact = true;
                    break;
                }
            }
            if (!exact) {
                for (int i = 0; i < kResCount; ++i) {
                    if (kResPresets[i].w == loaded_res_w) {
                        res_idx = i;
                        break;
                    }
                }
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
        f << "aspect_ratio=" << kAspectValues[aspect_idx] << "\n";
        {
            char fbuf[32];
            std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(fov_scale, 0.70f, 1.40f));
            f << "fov_scale=" << fbuf << "\n";
        }
        f << "vsync=" << (vsync ? 1 : 0) << "\n";
        if (!output_res_dirty && !preserved_output_res.empty()) {
            f << "output_res=" << preserved_output_res << "\n";
        } else if (fullscreen) {
            f << "output_res=auto\n";
        } else {
            f << "output_res=" << kResPresets[res_idx].w << "x" << kResPresets[res_idx].h << "\n";
        }
        f << "launcher.fps_limit=" << kFpsValues[fps_idx] << "\n";
        f << "launcher.aniso=" << kAnisoValues[aniso_idx] << "\n";
        f << "launcher.fast_memory=" << (fast_memory ? 1 : 0) << "\n";
        f << "launcher.audio=" << (audio_enabled ? 1 : 0) << "\n";
        f << "launcher.pad_deadzone=" << pad_deadzone << "\n";
        f << "launcher.save_log=" << (save_log ? 1 : 0) << "\n";
        f << "launcher.skip_cpu_check=" << (skip_cpu_check ? 1 : 0) << "\n";
        f << "upscaler=" << kUpscalerValues[upscaler_idx] << "\n";
        f << "preset=" << preset_idx << "\n";
        f << "sharpen=" << (sharpen_enabled ? 1 : 0) << "\n";
        f << "sharpness=" << sharpness << "\n";
        f << "frame_generation=" << kFrameGenValues[frame_gen_idx] << "\n";
        f << "texture_quality=" << kTexQualValues[tex_qual_idx] << "\n";
        f << "low_latency=" << kLowLatencyValues[low_latency_idx] << "\n";
        f << "show_fps=" << (show_fps ? 1 : 0) << "\n";
        f << "effect_dof=" << (effect_dof ? 1 : 0) << "\n";
        f << "effect_motion_blur=" << (effect_motion_blur ? 1 : 0) << "\n";
        f << "button_prompts=" << kPromptStyleValues[prompt_style_idx] << "\n";
        f << "mouse_look=" << (mouse_look ? 1 : 0) << "\n";
        for (int i = 0; i < kControlCount; ++i) f << "key." << kControls[i].ini_key << "=" << key_binds[i] << "\n";
        for (const auto& [k, v] : extra_ini) f << k << "=" << v << "\n";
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
        SetEnvVar("BB_ASPECT_RATIO", kAspectValues[aspect_idx]);
        {
            char fbuf[32];
            std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(fov_scale, 0.70f, 1.40f));
            SetEnvVar("BB_FOV_SCALE", fbuf);
        }
        SetEnvVar("BB_VSYNC", vsync ? "1" : "0");
        SetEnvVar("BB_FPS_LIMIT", std::to_string(kFpsValues[fps_idx]));
        SetEnvVar("BB_ANISO", std::to_string(kAnisoValues[aniso_idx]));
        SetEnvVar("BB_TEXTURE_QUALITY", kTexQualValues[tex_qual_idx]);
        SetEnvVar("BB_LOW_LATENCY", kLowLatencyValues[low_latency_idx]);
        SetEnvVar("BB_UPSCALER", kUpscalerValues[upscaler_idx]);
        SetEnvVar("BB_UPSCALE_PRESET", std::to_string(preset_idx));
        SetEnvVar("BB_SHARPEN", sharpen_enabled ? "1" : "0");
        {
            char sbuf[32];
            std::snprintf(sbuf, sizeof(sbuf), "%.2f", sharpness);
            SetEnvVar("BB_FSR_SHARPNESS", sbuf);
        }
        SetEnvVar("BB_FRAME_GEN", kFrameGenValues[frame_gen_idx]);
        SetEnvVar("BB_LAYER_MEMORY", fast_memory ? "0" : "1");
        SetEnvVar("BB_PAD_DEADZONE", std::to_string(pad_deadzone));
        SetEnvVar("BB_BUTTON_PROMPTS", "1");
        SetEnvVar("BB_BUTTON_PROMPTS_STYLE", kPromptStyleValues[prompt_style_idx]);
        if (!audio_enabled) SetEnvVar("BB_AUDIO", "none");
        if (save_log) SetEnvVar("BB_SAVE_LOG", "1");
        if (skip_cpu_check) SetEnvVar("BB_SKIP_CPU_CHECK", "1");
    }
};

#ifndef GINTAMA_APP_VERSION
#define GINTAMA_APP_VERSION "v0.1"
#endif

constexpr const char* kAppVersion = GINTAMA_APP_VERSION;
constexpr const char* kRepoUrl = "https://github.com/kagefortysix/gintamarecomp";
constexpr const char* kReleasesUrl = "https://github.com/kagefortysix/gintamarecomp/releases";
constexpr const char* kDiscordUrl = "https://discord.gg/DdMftXyfhT";

std::string BuildSystemInfoText(const LauncherState& st, const GpuProbeInfo& gpu, const SfoInfo& sfo) {
    char fov_buf[16];
    std::snprintf(fov_buf, sizeof(fov_buf), "%.2fx", std::clamp(st.fov_scale, 0.70f, 1.40f));
    std::string out;
    out += "**gintamarecomp System Info**\n";
    out += std::string("- Version: ") + kAppVersion + "\n";
#ifdef _WIN32
    out += "- OS: Windows x64\n";
#else
    out += "- OS: Linux x64\n";
#endif
    if (gpu.valid) {
        out += "- GPU: " + gpu.name;
        if (gpu.vram_gib > 0) out += " (" + std::to_string(gpu.vram_gib) + " GB)";
        out += "\n";
    } else {
        out += "- GPU: Unknown\n";
    }
    if (sfo.eboot_found) {
        out += "- Game: " + (sfo.title_id.empty() ? std::string("Unknown") : sfo.title_id);
        if (!sfo.app_ver.empty()) out += " (v" + sfo.app_ver + ")";
        out += "\n";
    } else {
        out += "- Game: Not selected\n";
    }
    const std::string res_str = st.fullscreen
                                    ? std::string("Auto (Monitor)")
                                    : std::string(kResPresets[st.res_idx].label);
    out += "- Display: " + res_str + " · " +
           (st.fullscreen ? "Borderless Fullscreen" : "Windowed") + " · Aspect: " +
           kAspectLabels[st.aspect_idx] + " · VSync: " + (st.vsync ? "On" : "Off") +
           " · Cap: " + kFpsLabels[st.fps_idx] + "\n";
    out += std::string("- Graphics: ") + kUpscalerLabels[st.upscaler_idx] + " · " +
           kPresetLabels[st.preset_idx] + " · FG: " + kFrameGenLabels[st.frame_gen_idx] +
           " · FOV: " + fov_buf + "\n";
    out += std::string("- Effects: Skill/DoF Blur ") + (st.effect_dof ? "On" : "Off") +
           " · Motion Blur " + (st.effect_motion_blur ? "On" : "Off") + "\n";
    return out;
}

std::vector<int> ParseVersionNums(const std::string& tag) {
    std::vector<int> nums;
    int cur = 0;
    bool in_num = false;
    for (unsigned char ch : tag) {
        if (std::isdigit(ch)) {
            if (cur <= 100000000) cur = cur * 10 + (ch - '0');
            in_num = true;
        } else if (in_num) {
            nums.push_back(cur);
            cur = 0;
            in_num = false;
        }
    }
    if (in_num) nums.push_back(cur);
    return nums;
}

bool IsNewerVersion(const std::string& latest, const std::string& current) {
    auto a = ParseVersionNums(latest);
    auto b = ParseVersionNums(current);
    const std::size_t n = std::max(a.size(), b.size());
    if (n == 0) return !latest.empty() && latest != current;
    for (std::size_t i = 0; i < n; ++i) {
        int va = i < a.size() ? a[i] : 0;
        int vb = i < b.size() ? b[i] : 0;
        if (va != vb) return va > vb;
    }
    return false;
}

std::string ExtractJsonString(const std::string& json, const char* key) {
    std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    std::string out;
    for (std::size_t i = pos + 1; i < json.size(); ++i) {
        char c = json[i];
        if (c == '\\' && i + 1 < json.size()) {
            char next = json[++i];
            if (next == '"' || next == '\\' || next == '/') out.push_back(next);
            else if (next == 'n') out.push_back('\n');
            else out.push_back(next);
        } else if (c == '"') {
            break;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

struct HttpFetchResult {
    int status_code = 0;
    std::string body;
    std::string error;
};

HttpFetchResult FetchLatestReleaseJson() {
    HttpFetchResult res{};
#ifdef _WIN32
    HINTERNET hSession = WinHttpOpen(L"gintamarecomp-launcher/1.0",
                                     WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        res.error = "Could not initialize Windows HTTP client.";
        return res;
    }
    WinHttpSetTimeouts(hSession, 6000, 6000, 8000, 8000);
    HINTERNET hConnect = WinHttpConnect(hSession, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        res.error = "Could not connect to GitHub API.";
        return res;
    }
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET", L"/repos/kagefortysix/gintamarecomp/releases/latest",
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        res.error = "Could not create HTTPS request.";
        return res;
    }
    const wchar_t* hdrs = L"Accept: application/vnd.github+json\r\n";
    BOOL ok = WinHttpSendRequest(hRequest, hdrs, DWORD(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
              WinHttpReceiveResponse(hRequest, nullptr);
    if (!ok) {
        res.error = "Network request failed (check your internet connection).";
    } else {
        DWORD status = 0, status_sz = sizeof(status);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz,
                                WINHTTP_NO_HEADER_INDEX)) {
            res.status_code = int(status);
        }
        char buf[4096];
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0 && res.body.size() < 262144) {
            DWORD to_read = std::min<DWORD>(avail, sizeof(buf));
            DWORD read_now = 0;
            if (!WinHttpReadData(hRequest, buf, to_read, &read_now) || read_now == 0) break;
            res.body.append(buf, read_now);
        }
    }
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
#else
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        res.error = "Could not create pipe for update check.";
        return res;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        res.error = "Could not start curl for update check.";
        return res;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        const char* argv[] = {
            "curl", "-sSL", "--max-time", "8",
            "-w", "\n%{http_code}",
            "-H", "Accept: application/vnd.github+json",
            "-H", "User-Agent: gintamarecomp-launcher/1.0",
            "https://api.github.com/repos/kagefortysix/gintamarecomp/releases/latest",
            nullptr
        };
        execvp("curl", const_cast<char* const*>(argv));
        _exit(127);
    }
    close(pipefd[1]);
    char buf[4096];
    for (;;) {
        ssize_t n = read(pipefd[0], buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (res.body.size() < 262144) {
            res.body.append(buf, std::min<std::size_t>(std::size_t(n), 262144 - res.body.size()));
        }
    }
    close(pipefd[0]);
    int st_code = 0;
    while (waitpid(pid, &st_code, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(st_code) || WEXITSTATUS(st_code) != 0) {
        res.error = "Network request failed (requires curl and internet connection).";
    } else if (auto nl = res.body.rfind('\n'); nl != std::string::npos) {
        res.status_code = std::atoi(res.body.substr(nl + 1).c_str());
        res.body.resize(nl);
    }
#endif
    return res;
}

struct UpdateChecker {
    enum class State { Idle, Checking, UpToDate, UpdateAvailable, NoReleases, Error };
    std::mutex mu;
    State state = State::Idle;
    std::string latest_tag;
    std::string release_url;
    std::string message;
    std::thread worker;

    ~UpdateChecker() {
        if (worker.joinable()) worker.join();
    }

    void StartCheck() {
        {
            std::scoped_lock lock(mu);
            if (state == State::Checking) return;
        }
        if (worker.joinable()) worker.join();
        {
            std::scoped_lock lock(mu);
            state = State::Checking;
            latest_tag.clear();
            release_url.clear();
            message = "Checking GitHub for updates...";
        }
        worker = std::thread([this]() {
            HttpFetchResult r = FetchLatestReleaseJson();
            std::scoped_lock lock(mu);
            if (!r.error.empty()) {
                state = State::Error;
                message = r.error;
            } else if (r.status_code == 404) {
                state = State::NoReleases;
                message = std::string("No GitHub release published yet (current build: ") + kAppVersion + ").";
            } else if (r.status_code != 200) {
                state = State::Error;
                message = "GitHub API returned HTTP " + std::to_string(r.status_code) + ".";
            } else {
                std::string tag = ExtractJsonString(r.body, "tag_name");
                std::string url = ExtractJsonString(r.body, "html_url");
                if (url.rfind("https://github.com/", 0) != 0) url = kReleasesUrl;
                if (tag.empty()) {
                    state = State::Error;
                    message = "Could not parse latest release tag from GitHub.";
                } else if (IsNewerVersion(tag, kAppVersion)) {
                    state = State::UpdateAvailable;
                    latest_tag = tag;
                    release_url = url;
                    message = "New update available: " + tag + " (installed: " + kAppVersion + ")";
                } else {
                    state = State::UpToDate;
                    latest_tag = tag;
                    release_url = url;
                    message = "You are up to date (" + tag + ").";
                }
            }
        });
    }
};

struct FolderPickResult {
    std::mutex mu;
    bool pending = false;
    bool ready = false;
    bool failed = false;
    int target = 0;
    std::string chosen;
    std::string error;
};

void SDLCALL OnFolderPicked(void* userdata, const char* const* filelist, int filter) {
    (void)filter;
    auto* res = static_cast<FolderPickResult*>(userdata);
    const char* sdl_err = (!filelist) ? SDL_GetError() : nullptr;
    std::scoped_lock lock(res->mu);
    res->pending = false;
    if (!filelist) {
        res->failed = true;
        if (sdl_err && sdl_err[0]) {
            res->error = std::string("File dialog unavailable (") + sdl_err +
                         "). Type the path directly or install zenity / xdg-desktop-portal.";
        } else {
            res->error = "File dialog unavailable. Type the path directly or install zenity / xdg-desktop-portal.";
        }
        return;
    }
    if (filelist[0] && filelist[0][0]) {
        res->chosen = filelist[0];
        res->ready = true;
    }
}

#ifdef _WIN32
std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::wstring QuoteWinArg(const std::string& raw) {
    const std::wstring s = Utf8ToWide(raw);
    if (!s.empty() && s.find_first_of(L" \t\n\v\"") == std::wstring::npos) return s;
    std::wstring out = L"\"";
    std::size_t bs = 0;
    for (wchar_t ch : s) {
        if (ch == L'\\') {
            ++bs;
        } else if (ch == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
            bs = 0;
        } else {
            out.append(bs, L'\\');
            out.push_back(ch);
            bs = 0;
        }
    }
    out.append(bs * 2, L'\\');
    out.push_back(L'"');
    return out;
}

bool RunSubprocess(const std::vector<std::string>& args) {
    if (args.empty()) return false;
    std::wstring cmdline;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i > 0) cmdline.push_back(L' ');
        cmdline += QuoteWinArg(args[i]);
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                        &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exit_code == 0;
}
#else
bool RunSubprocess(const std::vector<std::string>& args) {
    if (args.empty()) return false;
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        execvp(argv[0], argv.data());
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

bool EnsurePrepared(GintamaLaunchConfig* cfg, std::string& status_err) {
    fs::path out_dir = cfg->out_dir[0] ? fs::path(cfg->out_dir) : (ExeDir() / "runtime");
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
        fs::path scripts_dir;
        const fs::path exe_dir = ExeDir();
        for (const fs::path& cand : {exe_dir / "scripts", fs::path("scripts"), exe_dir / ".." / ".." / "scripts"}) {
            if (fs::is_regular_file(cand / "prepare.py", ec)) {
                scripts_dir = cand;
                break;
            }
        }
        if (scripts_dir.empty()) {
            status_err = "scripts/prepare.py not found next to gintama.exe.";
            return false;
        }
#ifdef _WIN32
        const fs::path bundled_py = exe_dir / "python" / "python.exe";
        const std::string py = fs::is_regular_file(bundled_py, ec) ? bundled_py.string() : "python";
#else
        const fs::path bundled_py = exe_dir / "python" / "bin" / "python3";
        const std::string py = fs::is_regular_file(bundled_py, ec) ? bundled_py.string() : "python3";
#endif
        const std::string g = cfg->game_dir;
        const std::string o = out_dir.string();
        const bool ok1 = RunSubprocess({py, "-B", (scripts_dir / "prepare.py").string(), g, "--out", o});
        const bool ok2 = ok1 && RunSubprocess({py, "-B", (scripts_dir / "link_modules.py").string(), g, "--out", o});
        const bool ok3 = ok2 && RunSubprocess(
                                    {py, "-B", (scripts_dir / "content_profile.py").string(), g, "--out", o, "--sku",
                                     "full"});
        if (!ok3) {
            status_err = "Failed to prepare PS4 dump (ensure Python 3 is available & eboot.bin is decrypted).";
            return false;
        }
        std::ofstream mf(marker_path, std::ios::trunc);
        mf << cfg->game_dir << "\n";
    }

    std::snprintf(cfg->boot_file, sizeof(cfg->boot_file), "%s", boot_path.string().c_str());
    std::snprintf(cfg->content_file, sizeof(cfg->content_file), "%s", content_path.string().c_str());
    return true;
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

void ApplyYorozuyaTheme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0.0f;
    s.ChildRounding = 6.0f;
    s.FrameRounding = 4.0f;
    s.PopupRounding = 5.0f;
    s.ScrollbarRounding = 4.0f;
    s.GrabRounding = 3.0f;
    s.WindowBorderSize = 0.0f;
    s.ChildBorderSize = 1.0f;
    s.FrameBorderSize = 1.0f;
    s.WindowPadding = ImVec2(0.0f, 0.0f);
    s.FramePadding = ImVec2(10.0f, 7.0f);
    s.ItemSpacing = ImVec2(10.0f, 9.0f);
    s.ScrollbarSize = 10.0f;

    // Gintama sumi-e ink + silver-washi + hanko vermilion palette
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = ImVec4(0.94f, 0.93f, 0.90f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.60f, 0.60f, 0.62f, 1.00f);
    c[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.06f, 0.07f, 0.00f);
    c[ImGuiCol_ChildBg] = ImVec4(0.08f, 0.08f, 0.09f, 0.84f);
    c[ImGuiCol_PopupBg] = ImVec4(0.085f, 0.090f, 0.110f, 0.98f);
    c[ImGuiCol_TitleBg] = ImVec4(0.075f, 0.080f, 0.098f, 1.00f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.095f, 0.100f, 0.122f, 1.00f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.02f, 0.02f, 0.03f, 0.72f);
    c[ImGuiCol_Border] = ImVec4(0.86f, 0.84f, 0.78f, 0.16f);
    c[ImGuiCol_FrameBg] = ImVec4(0.13f, 0.13f, 0.15f, 0.92f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.18f, 0.18f, 0.21f, 0.96f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.22f, 0.22f, 0.26f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.16f, 0.16f, 0.19f, 0.94f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.24f, 0.24f, 0.28f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.13f, 0.13f, 0.15f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.76f, 0.22f, 0.22f, 0.50f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.82f, 0.25f, 0.25f, 0.72f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.86f, 0.27f, 0.27f, 0.88f);
    c[ImGuiCol_CheckMark] = ImVec4(0.92f, 0.34f, 0.32f, 1.00f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.82f, 0.26f, 0.25f, 1.00f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.94f, 0.34f, 0.32f, 1.00f);
    c[ImGuiCol_Separator] = ImVec4(0.88f, 0.86f, 0.80f, 0.14f);
}

void DrawBackdrop(ImDrawList* dl, int ww, int wh, const GfxTex& bg, bool dim_for_settings) {
    const ImVec2 p0{0.0f, 0.0f};
    const ImVec2 p1{static_cast<float>(ww), static_cast<float>(wh)};
    if (bg.tex && bg.w > 0 && bg.h > 0) {
        // Cover-crop artwork cleanly without stretching; keep right-side character art well-framed
        float win_ar = float(ww) / std::max(1.0f, float(wh));
        float img_ar = float(bg.w) / float(bg.h);
        ImVec2 uv0(0, 0), uv1(1, 1);
        if (win_ar > img_ar) {
            float h_frac = img_ar / win_ar;
            uv0.y = (1.0f - h_frac) * 0.25f;
            uv1.y = uv0.y + h_frac;
        } else {
            float w_frac = win_ar / img_ar;
            // Bias slightly toward the right so Gintoki in pic0.png stays centered on the hero stage
            uv0.x = (1.0f - w_frac) * (dim_for_settings ? 0.5f : 0.72f);
            uv1.x = uv0.x + w_frac;
        }
        dl->AddImage((ImTextureID)(uintptr_t)bg.tex, p0, p1, uv0, uv1, IM_COL32(255, 255, 255, 255));
        if (dim_for_settings) {
            // Calm dark sumi-e veil behind settings forms for effortless legibility
            dl->AddRectFilled(p0, p1, IM_COL32(10, 11, 14, 198));
        } else {
            // Home view: let Gintoki & sumi-e art shine cleanly on the right; fade only left edge & bottom strip
            dl->AddRectFilledMultiColor(p0, p1,
                                        IM_COL32(10, 11, 14, 160), IM_COL32(10, 11, 14, 12),
                                        IM_COL32(10, 11, 14, 85),  IM_COL32(10, 11, 14, 185));
            dl->AddRectFilledMultiColor(ImVec2(0.0f, float(wh) * 0.54f), p1,
                                        IM_COL32(8, 9, 12, 0),   IM_COL32(8, 9, 12, 0),
                                        IM_COL32(8, 9, 12, 228), IM_COL32(8, 9, 12, 238));
        }
    } else {
        dl->AddRectFilledMultiColor(p0, p1,
                                    IM_COL32(20, 22, 27, 255), IM_COL32(14, 15, 19, 255),
                                    IM_COL32(10, 11, 14, 255), IM_COL32(16, 17, 22, 255));
    }
    // Thin vermilion hairline across the top edge
    dl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(float(ww), 2.5f), IM_COL32(201, 56, 56, 255));
}

bool DrawSidebarNavItem(const char* label, bool active) {
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = 28.0f;
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + w, p0.y + h);

    bool clicked = ImGui::InvisibleButton(label, ImVec2(w, h));
    bool hovered = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (active) {
        dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 22), 4.0f);
        // Crisp 3px vermilion hanko accent bar on the left
        dl->AddRectFilled(ImVec2(p0.x, p0.y + 5.0f), ImVec2(p0.x + 3.5f, p1.y - 5.0f),
                          IM_COL32(214, 62, 60, 255), 2.0f);
    } else if (hovered) {
        dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 11), 4.0f);
    }

    ImVec2 ts = ImGui::CalcTextSize(label);
    ImU32 tcol = active ? IM_COL32(248, 246, 242, 255)
                        : (hovered ? IM_COL32(228, 226, 222, 255) : IM_COL32(172, 173, 179, 255));
    dl->AddText(ImVec2(p0.x + 15.0f, p0.y + (h - ts.y) * 0.5f), tcol, label);
    return clicked;
}

void OpenFolderInExplorer(const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::path abs_p = fs::weakly_canonical(dir, ec);
    std::string p = (ec ? dir : abs_p).string();
    std::replace(p.begin(), p.end(), '\\', '/');
#ifdef _WIN32
    std::string url = "file:///" + p;
#else
    std::string url = "file://" + p;
#endif
    SDL_OpenURL(url.c_str());
}

std::string FormatSize(uint64_t bytes) {
    char buf[48];
    if (bytes >= (1ULL << 20)) std::snprintf(buf, sizeof(buf), "%.2f MB", double(bytes) / double(1ULL << 20));
    else if (bytes >= 1024ULL) std::snprintf(buf, sizeof(buf), "%.1f KB", double(bytes) / 1024.0);
    else std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    return buf;
}

std::string FormatFileTime(fs::file_time_type ft) {
    auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ft - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    std::time_t tt = std::chrono::system_clock::to_time_t(sctp);
    std::tm tm_local{};
#ifdef _WIN32
    localtime_s(&tm_local, &tt);
#else
    localtime_r(&tt, &tm_local);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm_local);
    return buf;
}

std::string TimestampTag() {
    std::time_t tt = std::time(nullptr);
    std::tm tm_local{};
#ifdef _WIN32
    localtime_s(&tm_local, &tt);
#else
    localtime_r(&tt, &tm_local);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm_local);
    return buf;
}

struct SaveSlotInfo {
    std::string name;
    fs::path path;
    int file_count = 0;
    uint64_t total_bytes = 0;
    std::string modified;
};

struct SaveManager {
    fs::path save_root;
    fs::path backup_root;
    std::string title_id;
    std::vector<SaveSlotInfo> slots;
    std::vector<SaveSlotInfo> backups;

    static void DirStats(const fs::path& dir, int& files, uint64_t& bytes, fs::file_time_type& newest, bool& has_time) {
        std::error_code ec;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
        fs::recursive_directory_iterator end;
        while (!ec && it != end) {
            std::error_code eec;
            if (it->is_regular_file(eec) && !eec) {
                ++files;
                uint64_t sz = it->file_size(eec);
                if (!eec) bytes += sz;
                auto wt = it->last_write_time(eec);
                if (!eec && (!has_time || wt > newest)) {
                    newest = wt;
                    has_time = true;
                }
            }
            it.increment(ec);
        }
    }

    void Refresh(const std::string& user_dir, const std::string& tid) {
        slots.clear();
        backups.clear();
        title_id = tid.empty() ? "CUSA08279" : tid;
        fs::path uroot = user_dir.empty() ? (ExeDir() / "user") : fs::path(user_dir);
        save_root = uroot / "savedata" / "1" / title_id;
        backup_root = uroot / "save_backups";

        std::error_code ec;
        if (fs::is_directory(save_root, ec) && !ec) {
            fs::directory_iterator it(save_root, fs::directory_options::skip_permission_denied, ec);
            fs::directory_iterator end;
            while (!ec && it != end) {
                std::error_code eec;
                if (it->is_directory(eec) && !eec) {
                    std::string nm = it->path().filename().string();
                    if (!nm.empty() && nm[0] != '.' && !nm.ends_with(".sce_sys")) {
                        SaveSlotInfo si;
                        si.name = nm;
                        si.path = it->path();
                        fs::file_time_type newest{};
                        bool has_time = false;
                        DirStats(it->path(), si.file_count, si.total_bytes, newest, has_time);
                        si.modified = has_time ? FormatFileTime(newest) : "-";
                        slots.push_back(std::move(si));
                    }
                }
                it.increment(ec);
            }
            std::sort(slots.begin(), slots.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        }

        ec.clear();
        if (fs::is_directory(backup_root, ec) && !ec) {
            fs::directory_iterator it(backup_root, fs::directory_options::skip_permission_denied, ec);
            fs::directory_iterator end;
            while (!ec && it != end) {
                std::error_code eec;
                if (it->is_directory(eec) && !eec) {
                    std::string nm = it->path().filename().string();
                    // Skip hidden / staging backup folders (.tmp_*)
                    if (!nm.empty() && nm[0] != '.') {
                        SaveSlotInfo bi;
                        bi.name = nm;
                        bi.path = it->path();
                        fs::file_time_type newest{};
                        bool has_time = false;
                        DirStats(it->path(), bi.file_count, bi.total_bytes, newest, has_time);
                        bi.modified = has_time ? FormatFileTime(newest) : "-";
                        backups.push_back(std::move(bi));
                    }
                }
                it.increment(ec);
            }
            std::sort(backups.begin(), backups.end(), [](const auto& a, const auto& b) { return a.name > b.name; });
        }
    }

    bool BackupNow(std::string& msg) {
        std::error_code ec;
        if (!fs::is_directory(save_root, ec) || slots.empty()) {
            msg = "No save slots found to back up.";
            return false;
        }
        const std::string tag = title_id + "_" + TimestampTag();
        fs::path stage = backup_root / (".tmp_" + tag);
        fs::path dst = backup_root / tag;
        fs::create_directories(backup_root, ec);
        if (ec) {
            msg = "Backup failed: " + ec.message();
            return false;
        }
        std::error_code clean_ec;
        fs::remove_all(stage, clean_ec);
        fs::create_directories(stage, ec);
        if (!ec) {
            fs::copy(save_root, stage, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        }
        if (ec) {
            fs::remove_all(stage, clean_ec);
            msg = "Backup failed: " + ec.message();
            return false;
        }
        fs::rename(stage, dst, ec);
        if (ec) {
            fs::remove_all(stage, clean_ec);
            msg = "Backup failed: " + ec.message();
            return false;
        }
        msg = "Backup created: " + dst.filename().string();
        return true;
    }

    bool ImportFromFolder(const fs::path& src, std::string& msg) {
        std::error_code ec;
        if (!fs::is_directory(src, ec) || ec) {
            msg = "Selected folder does not exist.";
            return false;
        }
        bool backed_up = false;
        if (!slots.empty()) {
            std::string backup_err;
            if (!BackupNow(backup_err)) {
                msg = "Import cancelled: could not back up existing save (" + backup_err + ")";
                return false;
            }
            backed_up = true;
        }
        fs::create_directories(save_root, ec);
        if (ec) {
            msg = "Import failed: " + ec.message();
            return false;
        }
        // Check if src contains subdirectories (e.g. a CUSA08279 / backup folder) or direct save files (savedata000)
        bool has_subdirs = false;
        {
            fs::directory_iterator it(src, fs::directory_options::skip_permission_denied, ec);
            fs::directory_iterator end;
            while (!ec && it != end) {
                std::error_code eec;
                if (it->is_directory(eec) && !eec) {
                    has_subdirs = true;
                    break;
                }
                it.increment(ec);
            }
        }
        ec.clear();
        if (has_subdirs) {
            fs::copy(src, save_root, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        } else {
            fs::path slot_dst = save_root / src.filename();
            fs::create_directories(slot_dst, ec);
            if (!ec) {
                fs::copy(src, slot_dst, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            }
        }
        if (ec) {
            msg = "Import failed: " + ec.message();
            return false;
        }
        msg = backed_up
                  ? ("Imported save data from " + src.filename().string() + " (previous save auto-backed up).")
                  : ("Imported save data from " + src.filename().string() + ".");
        return true;
    }

    bool RestoreBackup(const fs::path& bpath, std::string& msg) {
        std::error_code ec;
        if (!fs::is_directory(bpath, ec)) {
            msg = "Backup folder not found.";
            return false;
        }
        fs::create_directories(save_root, ec);
        fs::copy(bpath, save_root, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        if (ec) {
            msg = "Restore failed: " + ec.message();
            return false;
        }
        msg = "Restored save backup: " + bpath.filename().string();
        return true;
    }
};

struct TrophyUiItem {
    int id = 0;
    char grade = '?'; // P, G, S, B, ?
    bool hidden = false;
    bool unlocked = false;
    std::string name;
    std::string detail;
    std::string unlocked_at;
    fs::path icon_path;
};

struct TrophyManager {
    bool loaded = false;
    bool icons_loaded = false;
    bool xml_decrypted = false;
    std::string np_comm_id;
    fs::path trophy_folder;
    std::vector<TrophyUiItem> items;
    std::unordered_map<int, GfxTex> textures;

    void ClearTextures() {
        for (auto& [id, t] : textures) t.Destroy();
        textures.clear();
        icons_loaded = false;
    }

    static std::vector<uint8_t> ReadBytes(const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        return f ? std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {}) : std::vector<uint8_t>{};
    }

    void Refresh(const std::string& game_dir, const std::string& user_dir, int lang_code) {
        ClearTextures();
        items.clear();
        loaded = true;
        xml_decrypted = false;
        np_comm_id.clear();
        if (game_dir.empty()) return;

        fs::path sys = fs::path(game_dir) / "sce_sys";
        auto comm = BbTrophy::NpCommId(ReadBytes(sys / "npbind.dat"));
        if (!comm) return;
        np_comm_id = *comm;

        fs::path uroot = user_dir.empty() ? (ExeDir() / "user") : fs::path(user_dir);
        trophy_folder = uroot / "trophy" / np_comm_id;

        // Ensure unencrypted PNG icons are extracted once so every trophy displays its real artwork
        bbgpu_trophy_decrypt_now(sys.string().c_str(), uroot.string().c_str(), "");

        std::set<int> unlocked_ids;
        std::unordered_map<int, std::string> timestamps;
        if (std::ifstream uf(trophy_folder / "unlocked.txt"); uf) {
            for (std::string line; std::getline(uf, line);) {
                if (!line.empty() && line[0] != '#') unlocked_ids.insert(std::atoi(line.c_str()));
            }
        }
        if (std::ifstream jf(uroot / "trophies.jsonl"); jf) {
            for (std::string line; std::getline(jf, line);) {
                auto tid_pos = line.find("\"trophy_id\":");
                if (tid_pos == std::string::npos) continue;
                int id = std::atoi(line.c_str() + tid_pos + 12);
                unlocked_ids.insert(id);
                auto ts_pos = line.find("\"unlocked_at\":\"");
                if (ts_pos != std::string::npos) {
                    auto ts_end = line.find('"', ts_pos + 15);
                    if (ts_end != std::string::npos) {
                        std::string ts = line.substr(ts_pos + 15, ts_end - (ts_pos + 15));
                        if (ts.size() >= 16) ts = ts.substr(0, 10) + " " + ts.substr(11, 5);
                        timestamps[id] = ts;
                    }
                }
            }
        }

        // Load decrypted XML names/details if available (TROP_XX.XML else TROP.XML), otherwise use
        // built-in public Gintama Rumble trophy metadata so every user gets full titles/descriptions
        // out-of-the-box without importing or supplying a key.
        char lang_xml[32];
        std::snprintf(lang_xml, sizeof(lang_xml), "TROP_%02d.XML", lang_code);
        fs::path xml_path = trophy_folder / lang_xml;
        std::error_code ec;
        if (!fs::is_regular_file(xml_path, ec)) xml_path = trophy_folder / "TROP.XML";
        std::vector<BbTrophy::Trophy> parsed;
        if (fs::is_regular_file(xml_path, ec)) {
            auto bytes = ReadBytes(xml_path);
            parsed = BbTrophy::ParseTrophies(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        }
        if (parsed.empty()) {
            parsed = BbTrophy::FallbackTrophiesFor(np_comm_id, "");
        }
        if (!parsed.empty()) {
            xml_decrypted = true;
            for (const auto& t : parsed) {
                TrophyUiItem it;
                it.id = t.id;
                it.grade = t.grade;
                it.hidden = t.hidden;
                it.unlocked = unlocked_ids.contains(t.id);
                it.name = t.name.empty() ? ("Trophy #" + std::to_string(t.id)) : t.name;
                it.detail = t.detail;
                if (auto ts = timestamps.find(t.id); ts != timestamps.end()) it.unlocked_at = ts->second;
                char png[32];
                std::snprintf(png, sizeof(png), "TROP%03d.PNG", t.id);
                if (fs::is_regular_file(trophy_folder / png, ec)) it.icon_path = trophy_folder / png;
                items.push_back(std::move(it));
            }
        }

        // Fallback (no trophy key yet): enumerate all extracted TROP###.PNG icons directly from trophy00.trp.
        // Detect distinct grade buckets by PNG size when trophies use per-grade icons (as Gintama Rumble does:
        // 0 = Platinum, 1..3 = Gold, 4..9 = Silver, 10..49 = Bronze).
        if (items.empty() && fs::is_directory(trophy_folder, ec)) {
            std::vector<uintmax_t> distinct_sizes;
            for (int id = 0; id < 128; ++id) {
                char png[32];
                std::snprintf(png, sizeof(png), "TROP%03d.PNG", id);
                fs::path pp = trophy_folder / png;
                if (!fs::is_regular_file(pp, ec)) continue;
                uintmax_t fsz = fs::file_size(pp, ec);
                if (std::find(distinct_sizes.begin(), distinct_sizes.end(), fsz) == distinct_sizes.end()) {
                    distinct_sizes.push_back(fsz);
                }
                char inferred_grade = (id == 0) ? 'P' : '?';
                if (distinct_sizes.size() <= 4) {
                    auto it_sz = std::find(distinct_sizes.begin(), distinct_sizes.end(), fsz);
                    size_t bucket = size_t(it_sz - distinct_sizes.begin());
                    constexpr char kBuckets[4] = {'P', 'G', 'S', 'B'};
                    if (bucket < 4) inferred_grade = kBuckets[bucket];
                }
                TrophyUiItem it;
                it.id = id;
                it.grade = inferred_grade;
                it.unlocked = unlocked_ids.contains(id);
                it.name = (id == 0) ? "Trophy #00 (Platinum)" : ("Trophy #" + std::to_string(id));
                it.detail = "Import TROP.XML or enter optional PS4 Trophy Key above to display title & description.";
                if (auto ts = timestamps.find(id); ts != timestamps.end()) it.unlocked_at = ts->second;
                it.icon_path = pp;
                items.push_back(std::move(it));
            }
        }
    }

    void EnsureIconsLoaded(SDL_Renderer* r) {
        if (icons_loaded) return;
        icons_loaded = true;
        for (const auto& it : items) {
            if (!it.icon_path.empty()) {
                GfxTex t;
                if (t.LoadFromPng(r, it.icon_path)) textures[it.id] = t;
            }
        }
    }
};

struct CheatUiRow {
    std::string id;
    std::string name;
    std::string description;
    bool is_custom = false;
    bool enabled = false;
    std::string source_file;
};

struct CheatUiManager {
    static constexpr const char* kSupportedTids[3] = {"CUSA08201", "CUSA08278", "CUSA08279"};
    static constexpr const char* kTidLabels[3] = {
        "CUSA08201 (JP AV)",
        "CUSA08278 (Asia EN)",
        "CUSA08279 (Asia CN/KR)",
    };

    int selected_tid_idx = 1; // defaults to active game dump Title ID
    fs::path cheats_dir;
    fs::path state_file;
    std::vector<CheatUiRow> rows;
    int custom_file_count = 0;

    std::string SelectedTid() const {
        return kSupportedTids[std::clamp(selected_tid_idx, 0, 2)];
    }

    void SelectByTitleId(const std::string& tid) {
        for (int i = 0; i < 3; ++i) {
            if (tid == kSupportedTids[i]) {
                selected_tid_idx = i;
                return;
            }
        }
    }

    static std::string MakeUniqueCustomId(const char* prefix, const std::string& filename,
                                          int file_entry_idx, const std::string& name,
                                          const std::vector<CheatUiRow>& existing) {
        char buf[48] = "";
        runtime_cheats_format_custom_id(prefix, filename.c_str(), file_entry_idx, name.c_str(),
                                        buf, sizeof(buf));
        std::string id(buf);
        auto exists = [&](const std::string& cand) {
            for (const auto& r : existing) if (r.id == cand) return true;
            return false;
        };
        if (!exists(id)) return id;
        const std::string base = id;
        for (int suffix = 2; suffix < 1000; ++suffix) {
            std::string suf = "_" + std::to_string(suffix);
            size_t blen = base.size();
            if (blen + suf.size() >= sizeof(buf)) blen = sizeof(buf) - 1 - suf.size();
            std::string cand = base.substr(0, blen) + suf;
            if (!exists(cand)) return cand;
        }
        return id;
    }

    static size_t FindXmlTag(const std::string& text, const char* tag_name, size_t start) {
        const size_t tlen = std::strlen(tag_name);
        size_t pos = start;
        while ((pos = text.find('<', pos)) != std::string::npos) {
            if (pos + 1 + tlen < text.size() &&
                text.compare(pos + 1, tlen, tag_name) == 0) {
                const unsigned char nxt = static_cast<unsigned char>(text[pos + 1 + tlen]);
                if (std::isspace(nxt) || nxt == '>' || nxt == '/') return pos;
            }
            ++pos;
        }
        return std::string::npos;
    }

    static std::string XmlAttr(const std::string& tag, const char* attr) {
        const size_t alen = std::strlen(attr);
        size_t pos = 0;
        while (pos < tag.size()) {
            size_t hit = tag.find(attr, pos);
            if (hit == std::string::npos) return {};
            if (hit > 0 && !std::isspace(static_cast<unsigned char>(tag[hit - 1]))) {
                pos = hit + alen;
                continue;
            }
            size_t q = hit + alen;
            while (q < tag.size() && std::isspace(static_cast<unsigned char>(tag[q]))) ++q;
            if (q >= tag.size() || tag[q] != '=') { pos = hit + alen; continue; }
            ++q;
            while (q < tag.size() && std::isspace(static_cast<unsigned char>(tag[q]))) ++q;
            if (q >= tag.size() || (tag[q] != '"' && tag[q] != '\'')) { pos = hit + alen; continue; }
            const char quote = tag[q++];
            size_t end = tag.find(quote, q);
            if (end == std::string::npos) return {};
            return tag.substr(q, end - q);
        }
        return {};
    }

    static size_t JsonSkipString(const std::string& s, size_t pos, size_t end) {
        if (pos >= end || s[pos] != '"') return std::string::npos;
        ++pos;
        while (pos < end) {
            if (s[pos] == '\\') { pos += 2; continue; }
            if (s[pos] == '"') return pos;
            ++pos;
        }
        return std::string::npos;
    }

    static size_t JsonFindMatching(const std::string& s, size_t open, size_t end, char open_ch, char close_ch) {
        if (open >= end || s[open] != open_ch) return std::string::npos;
        int depth = 0;
        size_t p = open;
        while (p < end) {
            if (s[p] == '"') {
                size_t q = JsonSkipString(s, p, end);
                if (q == std::string::npos) return std::string::npos;
                p = q + 1;
                continue;
            }
            if (s[p] == open_ch) ++depth;
            else if (s[p] == close_ch && --depth == 0) return p;
            ++p;
        }
        return std::string::npos;
    }

    static size_t JsonObjPropValue(const std::string& s, size_t obj_start, size_t obj_end, const char* key) {
        const size_t klen = std::strlen(key);
        if (obj_start >= obj_end || s[obj_start] != '{') return std::string::npos;
        size_t p = obj_start + 1;
        int depth = 0;
        while (p < obj_end) {
            if (s[p] == '"') {
                size_t q = JsonSkipString(s, p, obj_end);
                if (q == std::string::npos) return std::string::npos;
                if (depth == 0) {
                    size_t after = q + 1;
                    while (after < obj_end && std::isspace(static_cast<unsigned char>(s[after]))) ++after;
                    if (after < obj_end && s[after] == ':') {
                        if (q - (p + 1) == klen && s.compare(p + 1, klen, key) == 0) {
                            ++after;
                            while (after < obj_end && std::isspace(static_cast<unsigned char>(s[after]))) ++after;
                            return after < obj_end ? after : std::string::npos;
                        }
                    }
                }
                p = q + 1;
                continue;
            }
            if (s[p] == '{' || s[p] == '[') ++depth;
            else if (s[p] == '}' || s[p] == ']') --depth;
            ++p;
        }
        return std::string::npos;
    }

    static std::string JsonObjStrField(const std::string& s, size_t obj_start, size_t obj_end, const char* key) {
        size_t val = JsonObjPropValue(s, obj_start, obj_end, key);
        if (val == std::string::npos || val >= obj_end || s[val] != '"') return {};
        std::string out;
        size_t p = val + 1;
        while (p < obj_end && s[p] != '"') {
            if (s[p] == '\\' && p + 1 < obj_end) ++p;
            out.push_back(s[p++]);
        }
        if (p >= obj_end || s[p] != '"') return {};
        return out;
    }

    void Refresh(const std::string& user_dir) {
        rows.clear();
        custom_file_count = 0;
        const std::string tid = SelectedTid();
        fs::path uroot = user_dir.empty() ? (ExeDir() / "user") : fs::path(user_dir);
        cheats_dir = uroot / "cheats";
        state_file = cheats_dir / (tid + "_enabled.ini");

        std::unordered_map<std::string, bool> saved;
        if (std::ifstream f(state_file); f) {
            std::string line;
            while (std::getline(f, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                if (line.empty() || line[0] == '#' || line[0] == ';') continue;
                auto eq = line.find('=');
                if (eq != std::string::npos) {
                    saved[line.substr(0, eq)] = std::atoi(line.substr(eq + 1).c_str()) != 0;
                }
            }
        }

        // 1. Built-in verified AOB cheats (supported on CUSA08201, CUSA08278, and CUSA08279).
        const int bn = runtime_cheats_builtin_count();
        for (int i = 0; i < bn; ++i) {
            RuntimeCheatInfo info{};
            if (!runtime_cheats_builtin_info(i, &info)) continue;
            CheatUiRow r;
            r.id = info.id;
            r.name = info.name;
            r.description = info.description;
            r.is_custom = false;
            r.enabled = saved.contains(r.id) ? saved[r.id] : false;
            rows.push_back(std::move(r));
        }

        // 2. Scan custom GoldHEN .shn / .json cheat files matching this Title ID.
        std::error_code ec;
        if (fs::is_directory(cheats_dir, ec) && !ec) {
            std::vector<fs::path> files;
            for (const auto& entry : fs::directory_iterator(cheats_dir, fs::directory_options::skip_permission_denied, ec)) {
                std::error_code eec;
                if (!entry.is_regular_file(eec) || eec) continue;
                std::string ext = entry.path().extension().string();
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                if (ext == ".shn" || ext == ".json") files.push_back(entry.path());
            }
            std::sort(files.begin(), files.end());
            for (const auto& fp : files) {
                std::ifstream in(fp, std::ios::binary);
                if (!in) continue;
                std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                std::string fname = fp.filename().string();
                std::string ext = fp.extension().string();
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });

                if (ext == ".shn") {
                    size_t tr = FindXmlTag(text, "Trainer", 0);
                    std::string cusa;
                    if (tr != std::string::npos) {
                        size_t tre = text.find('>', tr);
                        if (tre != std::string::npos) cusa = XmlAttr(text.substr(tr, tre - tr + 1), "Cusa");
                    }
                    if (!cusa.empty()) {
                        if (cusa != tid) continue;
                    } else if (fname.rfind(tid, 0) != 0) {
                        continue;
                    }
                    ++custom_file_count;
                    size_t pos = 0;
                    int file_entry_idx = 0;
                    while ((pos = FindXmlTag(text, "Cheat", pos)) != std::string::npos) {
                        size_t te = text.find('>', pos);
                        if (te == std::string::npos) break;
                        std::string tag = text.substr(pos, te - pos + 1);
                        std::string nm = XmlAttr(tag, "Text");
                        std::string ds = XmlAttr(tag, "Description");
                        if (!nm.empty()) {
                            CheatUiRow r;
                            r.id = MakeUniqueCustomId("shn", fname, file_entry_idx++, nm, rows);
                            r.name = nm;
                            r.description = ds.empty() ? ("Custom GoldHEN .shn (" + fname + ")") : ds;
                            r.is_custom = true;
                            r.source_file = fname;
                            r.enabled = saved.contains(r.id) ? saved[r.id] : false;
                            rows.push_back(std::move(r));
                        }
                        pos = te + 1;
                    }
                } else if (ext == ".json") {
                    size_t root = text.find('{');
                    size_t root_end = (root != std::string::npos)
                                          ? JsonFindMatching(text, root, text.size(), '{', '}')
                                          : std::string::npos;
                    if (root == std::string::npos || root_end == std::string::npos) continue;
                    std::string cid = JsonObjStrField(text, root, root_end, "id");
                    if (!cid.empty()) {
                        if (cid != tid) continue;
                    } else if (fname.rfind(tid, 0) != 0) {
                        continue;
                    }
                    ++custom_file_count;
                    size_t mods_val = JsonObjPropValue(text, root, root_end, "mods");
                    if (mods_val == std::string::npos || text[mods_val] != '[') continue;
                    size_t mods_end = JsonFindMatching(text, mods_val, root_end, '[', ']');
                    if (mods_end == std::string::npos) continue;

                    size_t pos = mods_val + 1;
                    int file_entry_idx = 0;
                    while (pos < mods_end) {
                        while (pos < mods_end && text[pos] != '{') {
                            if (text[pos] == '"') {
                                size_t q = JsonSkipString(text, pos, mods_end);
                                if (q == std::string::npos) { pos = mods_end; break; }
                                pos = q + 1;
                            } else {
                                ++pos;
                            }
                        }
                        if (pos >= mods_end) break;
                        size_t mod_end = JsonFindMatching(text, pos, mods_end, '{', '}');
                        if (mod_end == std::string::npos) break;

                        std::string nm = JsonObjStrField(text, pos, mod_end, "name");
                        size_t mem_val = JsonObjPropValue(text, pos, mod_end, "memory");
                        size_t arr_end = (mem_val != std::string::npos && text[mem_val] == '[')
                                             ? JsonFindMatching(text, mem_val, mod_end, '[', ']')
                                             : std::string::npos;
                        if (!nm.empty() && mem_val != std::string::npos && arr_end != std::string::npos) {
                            CheatUiRow r;
                            r.id = MakeUniqueCustomId("json", fname, file_entry_idx++, nm, rows);
                            r.name = nm;
                            r.description = "Custom GoldHEN .json (" + fname + ")";
                            r.is_custom = true;
                            r.source_file = fname;
                            r.enabled = saved.contains(r.id) ? saved[r.id] : false;
                            rows.push_back(std::move(r));
                        }
                        pos = mod_end + 1;
                    }
                }
            }
        }
    }

    bool Save() const {
        std::error_code ec;
        fs::create_directories(cheats_dir, ec);
        if (ec) return false;
        std::ofstream f(state_file, std::ios::trunc);
        if (!f) return false;
        f << "# gintamarecomp cheats state for " << SelectedTid() << "\n";
        for (const auto& r : rows) {
            f << r.id << "=" << (r.enabled ? 1 : 0) << "\n";
        }
        f.flush();
        return f.good();
    }

    bool ImportCheatFile(const fs::path& src, std::string& msg) {
        std::error_code ec;
        if (!fs::is_regular_file(src, ec) || ec) {
            msg = "Selected cheat file does not exist.";
            return false;
        }
        fs::create_directories(cheats_dir, ec);
        if (ec) {
            msg = "Failed to create cheats folder: " + ec.message();
            return false;
        }
        fs::path dst = cheats_dir / src.filename();
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            msg = "Failed to import cheat file: " + ec.message();
            return false;
        }
        msg = "Imported " + src.filename().string() + " into cheats folder.";
        return true;
    }
};

struct ModUiRow {
    std::string folder_name;
    std::string display_name;
    std::string author;
    std::string version;
    std::string description;
    std::string categories;
    bool enabled = true;
    size_t file_count = 0;
    size_t shadowed_count = 0;
};

struct ModUiManager {
    int selected_tid_idx = 1;
    fs::path mods_dir;
    fs::path state_file;
    std::vector<ModUiRow> rows;
    size_t total_unique_files = 0;
    size_t total_conflicts = 0;

    std::string SelectedTid() const {
        return CheatUiManager::kSupportedTids[std::clamp(selected_tid_idx, 0, 2)];
    }

    void SelectByTitleId(const std::string& tid) {
        for (int i = 0; i < 3; ++i) {
            if (tid == CheatUiManager::kSupportedTids[i]) {
                selected_tid_idx = i;
                return;
            }
        }
    }

    static std::string ToLower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return s;
    }

    static bool IsAssetFolder(const std::string& name) {
        static constexpr const char* kFolders[] = {
            "binary", "effect", "fnames", "leveldata", "model", "motion", "movie",
            "placement", "posteffectvolume", "saveicon", "sound", "system", "text",
            "ui", "ui_eng", "ui_han", "ui_cht", "ui_kor", "dvdroot_ps4",
        };
        const std::string lo = ToLower(name);
        for (const char* f : kFolders) if (lo == f) return true;
        return false;
    }

    static bool IsMetaFile(const std::string& name) {
        const std::string lo = ToLower(name);
        if (lo == "mod.ini" || lo.rfind("readme", 0) == 0) return true;
        auto dot = lo.rfind('.');
        if (dot != std::string::npos) {
            std::string ext = lo.substr(dot);
            if (ext == ".txt" || ext == ".md" || ext == ".jpg" || ext == ".jpeg" || ext == ".png") return true;
        }
        return false;
    }

    static bool IsBlockedRel(const std::string& rel_lower) {
        if (rel_lower.empty()) return true;
        if (rel_lower == "eboot.bin" || rel_lower == "mod.ini") return true;
        if (rel_lower == "sce_module" || rel_lower.rfind("sce_module/", 0) == 0) return true;
        if (rel_lower == "sce_sys" || rel_lower.rfind("sce_sys/", 0) == 0) return true;
        if (rel_lower.find('/') == std::string::npos && IsMetaFile(rel_lower)) return true;
        return false;
    }

    static bool HasAssetSubdir(const fs::path& dir) {
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            std::error_code eec;
            if (e.is_symlink(eec) || eec || !e.is_directory(eec) || eec) continue;
            if (IsAssetFolder(e.path().filename().string())) return true;
        }
        return false;
    }

    static fs::path FindContentRoot(const fs::path& mod_dir, const std::string& tid, int depth = 0) {
        if (depth > 2 || HasAssetSubdir(mod_dir)) return mod_dir;
        std::error_code ec;
        for (const std::string& wrap : {std::string("app0"), tid}) {
            const std::string wlo = ToLower(wrap);
            for (const auto& e : fs::directory_iterator(mod_dir, fs::directory_options::skip_permission_denied, ec)) {
                if (ec) break;
                std::error_code eec;
                if (e.is_symlink(eec) || eec || !e.is_directory(eec) || eec) continue;
                if (ToLower(e.path().filename().string()) == wlo) {
                    return FindContentRoot(e.path(), tid, depth + 1);
                }
            }
        }
        fs::path only_sub;
        int sub_cnt = 0;
        int non_meta = 0;
        for (const auto& e : fs::directory_iterator(mod_dir, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            const std::string nm = e.path().filename().string();
            if (nm.empty() || nm[0] == '.') continue;
            std::error_code eec;
            if (e.is_symlink(eec) || eec) continue;
            if (e.is_directory(eec) && !eec) {
                ++sub_cnt;
                if (sub_cnt == 1) only_sub = e.path();
            } else if (e.is_regular_file(eec) && !eec) {
                if (!IsMetaFile(nm)) ++non_meta;
            }
        }
        if (sub_cnt == 1 && non_meta == 0 && !only_sub.empty()) {
            fs::path cand = FindContentRoot(only_sub, tid, depth + 1);
            if (HasAssetSubdir(cand)) return cand;
        }
        return mod_dir;
    }

    static std::string TrimStr(const std::string& s) {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
    }

    static void LoadModMeta(const fs::path& mod_dir, ModUiRow& row) {
        std::ifstream f(mod_dir / "mod.ini");
        if (!f) return;
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = ToLower(TrimStr(line.substr(0, eq)));
            std::string v = TrimStr(line.substr(eq + 1));
            if (v.empty()) continue;
            if (k == "name") row.display_name = v;
            else if (k == "author") row.author = v;
            else if (k == "version") row.version = v;
            else if (k == "description") row.description = v;
        }
    }

    static bool IsSafeFolderName(const std::string& name) {
        if (name.empty() || name[0] == '.' || name[0] == '#' || name[0] == ';') return false;
        if (name.size() >= 260) return false;
        for (char c : name) {
            if (c == '/' || c == '\\' || c == '\r' || c == '\n') return false;
        }
        return true;
    }

    static bool PathContainsOrEquals(const fs::path& a, const fs::path& b) {
        std::error_code ec1, ec2;
        fs::path ca = fs::weakly_canonical(a, ec1);
        fs::path cb = fs::weakly_canonical(b, ec2);
        if (ec1 || ec2) return true; // Fail closed when canonicalization fails.
        std::string sa = ca.generic_string();
        std::string sb = cb.generic_string();
#ifdef _WIN32
        sa = ToLower(sa);
        sb = ToLower(sb);
#endif
        while (sa.size() > 1 && sa.back() == '/') sa.pop_back();
        while (sb.size() > 1 && sb.back() == '/') sb.pop_back();
        if (sa == sb) return true;
        if (sa == "/" || sb == "/") return true;
        if (sb.size() > sa.size() && sb.rfind(sa + "/", 0) == 0) return true;
        if (sa.size() > sb.size() && sa.rfind(sb + "/", 0) == 0) return true;
        return false;
    }

    static void SeedBundledModsIfNeeded(const fs::path& mods_dir, const std::string& tid) {
        std::error_code ec;
        const fs::path exe = ExeDir();
        const fs::path cwd = fs::current_path(ec);
        const fs::path candidates[] = {
            exe / "user" / "mods" / tid,
            exe / "packaging" / "mods" / tid,
            exe.parent_path() / "packaging" / "mods" / tid,
            exe.parent_path().parent_path() / "packaging" / "mods" / tid,
            cwd / "packaging" / "mods" / tid,
        };
        fs::path src_dir;
        for (const auto& c : candidates) {
            std::error_code cec;
            if (c.empty() || !fs::is_directory(c, cec) || cec) continue;
            if (PathContainsOrEquals(c, mods_dir)) continue;
            src_dir = c;
            break;
        }
        if (src_dir.empty()) return;

        // Read previously seeded bundled mod names so each bundled mod (e.g. Skip Intro)
        // is seeded once even into pre-existing user/mods/<TID>/ folders, while still
        // respecting if the user explicitly deletes a bundled mod later.
        const fs::path marker_path = mods_dir / ".bundled_seeded";
        std::set<std::string> seeded;
        if (std::ifstream mf(marker_path); mf) {
            std::string line;
            while (std::getline(mf, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                if (!line.empty()) seeded.insert(line);
            }
        }

        // Collect bundled mod subfolders that have not been seeded yet.
        std::vector<std::string> to_seed;
        bool marker_dirty = false;
        fs::directory_iterator top_it(src_dir, fs::directory_options::skip_permission_denied, ec);
        if (ec) return;
        for (fs::directory_iterator end; top_it != end; top_it.increment(ec)) {
            if (ec) break;
            std::error_code eec;
            if (top_it->is_symlink(eec) || eec || !top_it->is_directory(eec) || eec) continue;
            std::string nm = top_it->path().filename().string();
            if (!IsSafeFolderName(nm)) continue;
            if (seeded.count(nm)) continue;
            if (fs::exists(mods_dir / nm, eec) && !eec) {
                seeded.insert(nm);
                marker_dirty = true;
                continue;
            }
            to_seed.push_back(std::move(nm));
        }

        std::error_code ini_dst_ec, ini_src_ec;
        const bool had_mods_ini = fs::exists(mods_dir / "mods.ini", ini_dst_ec) && !ini_dst_ec;
        const bool need_mods_ini = !had_mods_ini && !ini_dst_ec &&
                                   fs::is_regular_file(src_dir / "mods.ini", ini_src_ec) && !ini_src_ec;

        if (to_seed.empty() && !marker_dirty && !need_mods_ini) return;

        fs::create_directories(mods_dir, ec);
        if (ec) {
            std::fprintf(stderr, "Launcher: failed to create mods directory '%s': %s\n",
                         mods_dir.string().c_str(), ec.message().c_str());
            return;
        }

        for (const std::string& mod_name : to_seed) {
            const fs::path mod_src = src_dir / mod_name;
            const fs::path mod_dst = mods_dir / mod_name;
            const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
            const fs::path stage = mods_dir / (".seed_tmp_" + tid + "_" + stamp);
            std::error_code cleanup_ec;
            fs::remove_all(stage, cleanup_ec);
            fs::create_directories(stage, ec);
            if (ec) {
                std::fprintf(stderr, "Launcher: failed to create mods staging directory '%s': %s\n",
                             stage.string().c_str(), ec.message().c_str());
                continue;
            }

            bool ok = true;
            std::string err_msg;
            fs::recursive_directory_iterator it(mod_src, fs::directory_options::skip_permission_denied, ec);
            if (ec) {
                ok = false;
                err_msg = ec.message();
            }
            for (fs::recursive_directory_iterator end; ok && it != end; it.increment(ec)) {
                if (ec) {
                    ok = false;
                    err_msg = ec.message();
                    break;
                }
                std::error_code eec;
                if (it->is_symlink(eec) || eec) {
                    if (eec) {
                        ok = false;
                        err_msg = eec.message();
                        break;
                    }
                    if (it->is_directory(eec)) it.disable_recursion_pending();
                    continue;
                }
                fs::path rel = fs::relative(it->path(), mod_src, eec);
                if (eec || rel.empty()) {
                    ok = false;
                    err_msg = eec ? eec.message() : "empty relative path";
                    break;
                }
                fs::path dst = stage / rel;
                if (it->is_directory(eec) && !eec) {
                    fs::create_directories(dst, eec);
                    if (eec) {
                        ok = false;
                        err_msg = eec.message();
                        break;
                    }
                } else if (it->is_regular_file(eec) && !eec) {
                    fs::create_directories(dst.parent_path(), eec);
                    if (!eec) fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, eec);
                    if (eec) {
                        ok = false;
                        err_msg = eec.message();
                        break;
                    }
                } else if (eec) {
                    ok = false;
                    err_msg = eec.message();
                    break;
                }
            }
            if (ok && ec) {
                ok = false;
                err_msg = ec.message();
            }
            if (ok) {
                fs::rename(stage, mod_dst, ec);
                if (ec) {
                    ok = false;
                    err_msg = ec.message();
                }
            }
            if (ok) {
                seeded.insert(mod_name);
                marker_dirty = true;
            } else {
                fs::remove_all(stage, cleanup_ec);
                std::fprintf(stderr, "Launcher: failed to seed bundled mod '%s' for %s: %s\n",
                             mod_name.c_str(), tid.c_str(), err_msg.c_str());
            }
        }

        if (need_mods_ini) {
            fs::copy_file(src_dir / "mods.ini", mods_dir / "mods.ini", fs::copy_options::skip_existing, ec);
            if (ec) {
                std::fprintf(stderr, "Launcher: failed to copy default mods.ini for %s: %s\n",
                             tid.c_str(), ec.message().c_str());
            }
        }

        if (marker_dirty) {
            const auto mstamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
            const fs::path marker_tmp = mods_dir / (".bundled_seeded.tmp_" + mstamp);
            bool wrote_ok = false;
            {
                std::ofstream mf(marker_tmp, std::ios::out | std::ios::trunc);
                if (mf) {
                    for (const auto& nm : seeded) mf << nm << "\n";
                    mf.flush();
                    wrote_ok = mf.good();
                    mf.close();
                    if (mf.fail()) wrote_ok = false;
                }
            }
            if (wrote_ok) {
                std::error_code rec;
                fs::rename(marker_tmp, marker_path, rec);
                if (rec) {
                    std::error_code rm_ec;
                    fs::remove(marker_tmp, rm_ec);
                    std::fprintf(stderr, "Launcher: failed to replace seed marker '%s': %s\n",
                                 marker_path.string().c_str(), rec.message().c_str());
                }
            } else {
                std::error_code rm_ec;
                fs::remove(marker_tmp, rm_ec);
                std::fprintf(stderr, "Launcher: failed to write seed marker '%s'\n",
                             marker_path.string().c_str());
            }
        }
    }

    void Refresh(const std::string& user_dir, bool allow_seed = false) {
        rows.clear();
        total_unique_files = 0;
        total_conflicts = 0;
        const std::string tid = SelectedTid();
        fs::path uroot = user_dir.empty() ? (ExeDir() / "user") : fs::path(user_dir);
        mods_dir = uroot / "mods" / tid;
        state_file = mods_dir / "mods.ini";
        if (allow_seed) SeedBundledModsIfNeeded(mods_dir, tid);

        std::vector<std::string> disk_folders;
        std::error_code ec;
        if (fs::is_directory(mods_dir, ec) && !ec) {
            for (const auto& e : fs::directory_iterator(mods_dir, fs::directory_options::skip_permission_denied, ec)) {
                if (ec) break;
                std::error_code eec;
                if (e.is_symlink(eec) || eec || !e.is_directory(eec) || eec) continue;
                std::string nm = e.path().filename().string();
                if (!IsSafeFolderName(nm)) continue;
                disk_folders.push_back(std::move(nm));
            }
        }
        std::sort(disk_folders.begin(), disk_folders.end(), [](const std::string& a, const std::string& b) {
            std::string la = ToLower(a), lb = ToLower(b);
            return (la != lb) ? (la < lb) : (a < b);
        });

        std::vector<std::pair<std::string, bool>> ordered;
        std::unordered_map<std::string, bool> seen_disk;
        for (const auto& nm : disk_folders) seen_disk[nm] = false;

        if (std::ifstream f(state_file); f) {
            std::string line;
            while (std::getline(f, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                if (line.empty() || line[0] == '#' || line[0] == ';') continue;
                auto eq = line.rfind('=');
                if (eq == std::string::npos || eq == 0) continue;
                std::string nm = line.substr(0, eq);
                bool en = std::atoi(line.substr(eq + 1).c_str()) != 0;
                auto it = seen_disk.find(nm);
                if (it != seen_disk.end() && !it->second) {
                    it->second = true;
                    ordered.emplace_back(nm, en);
                }
            }
        }
        for (const auto& nm : disk_folders) {
            if (!seen_disk[nm]) ordered.emplace_back(nm, true);
        }

        std::unordered_map<std::string, int> owner_by_rel;
        for (const auto& [nm, en] : ordered) {
            ModUiRow r;
            r.folder_name = nm;
            r.display_name = nm;
            r.enabled = en;
            fs::path mpath = mods_dir / nm;
            LoadModMeta(mpath, r);

            fs::path root = FindContentRoot(mpath, tid);
            std::vector<std::string> top_cats;
            std::error_code wec;
            for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, wec), end;
                 it != end && !wec; it.increment(wec)) {
                std::error_code eec;
                if (it->is_symlink(eec) || eec) {
                    if (it->is_directory(eec)) it.disable_recursion_pending();
                    continue;
                }
                fs::path relp = fs::relative(it->path(), root, eec);
                if (eec) continue;
                std::string rel = relp.generic_string();
                std::string rel_lo = ToLower(rel);
                if (it->is_directory(eec) && !eec) {
                    if (rel_lo == "sce_module" || rel_lo == "sce_sys") it.disable_recursion_pending();
                    continue;
                }
                if (!it->is_regular_file(eec) || eec) continue;
                if (IsBlockedRel(rel_lo)) continue;

                ++r.file_count;
                auto slash = rel.find('/');
                std::string top = (slash == std::string::npos) ? "(root)" : rel.substr(0, slash);
                if (std::find(top_cats.begin(), top_cats.end(), top) == top_cats.end() && top_cats.size() < 6) {
                    top_cats.push_back(top);
                }
                if (r.enabled) {
                    if (owner_by_rel.contains(rel_lo)) {
                        ++r.shadowed_count;
                        ++total_conflicts;
                    } else {
                        owner_by_rel[rel_lo] = int(rows.size());
                    }
                }
            }
            for (size_t i = 0; i < top_cats.size(); ++i) {
                if (i > 0) r.categories += ", ";
                r.categories += top_cats[i];
            }
            if (r.description.empty()) {
                r.description = r.categories.empty()
                                    ? "No override asset files detected in this folder."
                                    : ("Overrides: " + r.categories);
            }
            rows.push_back(std::move(r));
        }
        total_unique_files = owner_by_rel.size();
    }

    bool Save() const {
        std::error_code ec;
        fs::create_directories(mods_dir, ec);
        if (ec) return false;
        fs::path tmp_file = mods_dir / ".mods.ini.tmp";
        {
            std::ofstream f(tmp_file, std::ios::trunc);
            if (!f) return false;
            f << "# gintamarecomp mods load order for " << SelectedTid() << " (top = highest priority)\n";
            for (const auto& r : rows) {
                f << r.folder_name << "=" << (r.enabled ? 1 : 0) << "\n";
            }
            f.flush();
            if (!f.good()) {
                f.close();
                fs::remove(tmp_file, ec);
                return false;
            }
            f.close();
            if (f.fail()) {
                fs::remove(tmp_file, ec);
                return false;
            }
        }
#ifdef _WIN32
        if (!MoveFileExW(tmp_file.c_str(), state_file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            fs::remove(tmp_file, ec);
            return false;
        }
#else
        fs::rename(tmp_file, state_file, ec);
        if (ec) {
            std::error_code rec;
            fs::remove(tmp_file, rec);
            return false;
        }
#endif
        return true;
    }

    bool ImportModFolder(const fs::path& src, std::string& msg) {
        std::error_code ec;
        if (!fs::is_directory(src, ec) || ec) {
            msg = "Selected mod folder does not exist.";
            return false;
        }
        std::string folder_name = src.filename().string();
        if (!IsSafeFolderName(folder_name)) {
            msg = "Invalid mod folder name (cannot be hidden, start with '#' or ';', or contain newlines).";
            return false;
        }
        fs::create_directories(mods_dir, ec);
        if (ec) {
            msg = "Failed to create mods folder: " + ec.message();
            return false;
        }
        fs::path dst = mods_dir / folder_name;
        fs::path canon_src = fs::weakly_canonical(src, ec);
        fs::path canon_dst = fs::weakly_canonical(dst, ec);
        if (!ec) {
            std::string s_str = canon_src.generic_string();
            std::string d_str = canon_dst.generic_string();
            if (d_str == s_str || (d_str.size() > s_str.size() && d_str.rfind(s_str + "/", 0) == 0)) {
                msg = "Selected folder is already inside (or contains) the target mods folder.";
                return false;
            }
        }

        // Stage into a hidden temporary directory first so a failed copy never leaves a partial mod.
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        fs::path stage = mods_dir / (".import_tmp_" + stamp);
        fs::path backup = mods_dir / (".import_bak_" + stamp);
        fs::remove_all(stage, ec);
        ec.clear();
        fs::copy(src, stage,
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing | fs::copy_options::skip_symlinks,
                 ec);
        if (ec) {
            std::error_code cec;
            fs::remove_all(stage, cec);
            msg = "Failed to import mod folder: " + ec.message();
            return false;
        }

        bool had_existing = fs::exists(dst, ec) && !ec;
        if (had_existing) {
            fs::remove_all(backup, ec);
            ec.clear();
            fs::rename(dst, backup, ec);
            if (ec) {
                std::error_code cec;
                fs::remove_all(stage, cec);
                msg = "Failed to replace existing mod folder: " + ec.message();
                return false;
            }
        }
        fs::rename(stage, dst, ec);
        if (ec) {
            std::error_code rec;
            fs::remove_all(stage, rec);
            if (had_existing) fs::rename(backup, dst, rec);
            msg = "Failed to commit imported mod folder: " + ec.message();
            return false;
        }
        if (had_existing) {
            std::error_code rec;
            fs::remove_all(backup, rec);
        }
        msg = "Imported mod '" + folder_name + "' for " + SelectedTid() + ".";
        return true;
    }
};

const char* XboxTagFor(const char* ps_tag) {
    if (std::strcmp(ps_tag, "L1") == 0) return "LB";
    if (std::strcmp(ps_tag, "R1") == 0) return "RB";
    if (std::strcmp(ps_tag, "L2") == 0) return "LT";
    if (std::strcmp(ps_tag, "R2") == 0) return "RT";
    if (std::strcmp(ps_tag, "L3") == 0) return "LS";
    if (std::strcmp(ps_tag, "R3") == 0) return "RS";
    if (std::strcmp(ps_tag, "OPT") == 0) return "MNU";
    if (std::strcmp(ps_tag, "PAD") == 0) return "VW";
    return ps_tag;
}

void DrawButtonBadge(BadgeKind kind, const char* tag, bool xbox_style) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 cur = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    const float cy = cur.y + h * 0.5f;

    if (kind == BADGE_CROSS || kind == BADGE_CIRCLE || kind == BADGE_SQUARE || kind == BADGE_TRIANGLE) {
        const float r = 10.5f;
        const ImVec2 center(cur.x + r + 2.0f, cy);
        dl->AddCircleFilled(center, r, IM_COL32(26, 27, 32, 240), 24);
        dl->AddCircle(center, r, IM_COL32(255, 255, 255, 45), 24, 1.2f);
        if (xbox_style) {
            const char* ch = (kind == BADGE_CROSS)    ? "A"
                           : (kind == BADGE_CIRCLE)   ? "B"
                           : (kind == BADGE_SQUARE)   ? "X"
                                                      : "Y";
            ImU32 col = (kind == BADGE_CROSS)    ? IM_COL32(104, 198, 78, 255)
                      : (kind == BADGE_CIRCLE)   ? IM_COL32(232, 74, 68, 255)
                      : (kind == BADGE_SQUARE)   ? IM_COL32(74, 148, 242, 255)
                                                 : IM_COL32(242, 200, 48, 255);
            ImVec2 ts = ImGui::CalcTextSize(ch);
            dl->AddText(ImVec2(center.x - ts.x * 0.5f, center.y - ts.y * 0.5f), col, ch);
        } else if (kind == BADGE_CROSS) {
            ImU32 col = IM_COL32(106, 176, 245, 255);
            dl->AddLine(ImVec2(center.x - 4.5f, center.y - 4.5f), ImVec2(center.x + 4.5f, center.y + 4.5f), col, 2.0f);
            dl->AddLine(ImVec2(center.x + 4.5f, center.y - 4.5f), ImVec2(center.x - 4.5f, center.y + 4.5f), col, 2.0f);
        } else if (kind == BADGE_CIRCLE) {
            dl->AddCircle(center, 5.2f, IM_COL32(238, 98, 92, 255), 20, 2.0f);
        } else if (kind == BADGE_SQUARE) {
            dl->AddRect(ImVec2(center.x - 4.8f, center.y - 4.8f), ImVec2(center.x + 4.8f, center.y + 4.8f),
                        IM_COL32(235, 130, 200, 255), 0.0f, 0, 2.0f);
        } else if (kind == BADGE_TRIANGLE) {
            dl->AddTriangle(ImVec2(center.x, center.y - 5.5f), ImVec2(center.x + 5.5f, center.y + 4.2f),
                            ImVec2(center.x - 5.5f, center.y + 4.2f), IM_COL32(95, 212, 148, 255), 2.0f);
        }
        ImGui::Dummy(ImVec2(32.0f, h));
    } else {
        const char* shown = xbox_style ? XboxTagFor(tag) : tag;
        const ImVec2 sz(32.0f, 20.0f);
        const ImVec2 p0(cur.x, cy - sz.y * 0.5f);
        const ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
        ImU32 bg = (kind == BADGE_PILL) ? IM_COL32(42, 44, 52, 240) : IM_COL32(30, 31, 37, 210);
        dl->AddRectFilled(p0, p1, bg, 4.0f);
        dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 40), 4.0f);
        ImVec2 ts = ImGui::CalcTextSize(shown);
        dl->AddText(ImVec2(p0.x + (sz.x - ts.x) * 0.5f, p0.y + (sz.y - ts.y) * 0.5f),
                    IM_COL32(228, 226, 220, 240), shown);
        ImGui::Dummy(ImVec2(34.0f, h));
    }
}

void SectionHeading(ImFont* font_sub, const char* title, const char* subtitle) {
    if (font_sub) ImGui::PushFont(font_sub);
    ImGui::TextColored(ImVec4(0.96f, 0.95f, 0.92f, 1.0f), "%s", title);
    if (font_sub) ImGui::PopFont();
    if (subtitle && subtitle[0]) {
        ImGui::TextColored(ImVec4(0.65f, 0.65f, 0.68f, 1.0f), "%s", subtitle);
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
}

void FormRowLabel(const char* label, const char* hint = nullptr) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (hint && hint[0]) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.56f, 0.57f, 0.60f, 1.0f));
        ImGui::TextWrapped("%s", hint);
        ImGui::PopStyleColor();
    }
}

} // namespace

extern "C" void gintama_apply_window_icon(void* sdl_window) {
    if (!sdl_window) return;
#ifdef _WIN32
    SDL_PropertiesID wp = SDL_GetWindowProperties(static_cast<SDL_Window*>(sdl_window));
    HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (hwnd) {
        HINSTANCE hinst = GetModuleHandleW(nullptr);
        HICON big_ico = static_cast<HICON>(LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                      GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
        HICON sm_ico = static_cast<HICON>(LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                     GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        if (big_ico) SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big_ico));
        if (sm_ico) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(sm_ico));
    }
#else
    char host_path[1024] = {};
    if (runtime_file_host_path("/app0/sce_sys/icon0.png", host_path, sizeof(host_path)) != 0) return;
    DecodedImage img;
    if (!LoadPngRgba(fs::path(host_path), img) || img.rgba.empty()) return;
    SDL_Surface* ico = SDL_CreateSurfaceFrom(img.width, img.height, SDL_PIXELFORMAT_RGBA32,
                                             img.rgba.data(), img.width * 4);
    if (ico) {
        SDL_SetWindowIcon(static_cast<SDL_Window*>(sdl_window), ico);
        SDL_DestroySurface(ico);
    }
#endif
}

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
    if (cfg->config_path[0]) st.LoadIni(cfg->config_path);

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "Launcher: SDL_Init failed: %s\n", SDL_GetError());
        return 0;
    }

    std::vector<std::string> display_labels;
    display_labels.push_back("Primary Monitor (Auto)");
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

    SDL_Window* window = SDL_CreateWindow("Gintama Rumble", 1000, 660,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        SDL_Quit();
        return 0;
    }
    SDL_SetWindowMinimumSize(window, 840, 540);
#ifdef _WIN32
    gintama_apply_window_icon(window);
#endif

    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) {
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
    ApplyYorozuyaTheme();

    ImFont* font_body = nullptr;
    ImFont* font_sub = nullptr;
    ImFont* font_title = nullptr;
    {
        std::string regular_font;
        std::string bold_font;
#ifdef _WIN32
        if (fs::is_regular_file("C:/Windows/Fonts/segoeui.ttf")) regular_font = "C:/Windows/Fonts/segoeui.ttf";
        if (fs::is_regular_file("C:/Windows/Fonts/seguisb.ttf")) bold_font = "C:/Windows/Fonts/seguisb.ttf";
        else if (fs::is_regular_file("C:/Windows/Fonts/segoeuib.ttf")) bold_font = "C:/Windows/Fonts/segoeuib.ttf";
#endif
#ifdef BB_FONT_PATH
        if (regular_font.empty() && fs::is_regular_file(BB_FONT_PATH)) regular_font = BB_FONT_PATH;
#endif
        if (bold_font.empty()) bold_font = regular_font;
        if (!regular_font.empty()) {
            font_body = io.Fonts->AddFontFromFileTTF(regular_font.c_str(), 16.0f);
            font_sub = io.Fonts->AddFontFromFileTTF(bold_font.c_str(), 19.0f);
            font_title = io.Fonts->AddFontFromFileTTF(bold_font.c_str(), 34.0f);
        }
    }
    (void)font_body;

    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    GfxTex tex_hero, tex_alt, tex_icon;
    std::string loaded_art_dir;
    auto ReloadArtwork = [&](const std::string& gdir) {
        if (gdir == loaded_art_dir) return;
        loaded_art_dir = gdir;
        tex_hero.Destroy();
        tex_alt.Destroy();
        tex_icon.Destroy();
        if (gdir.empty()) return;
        fs::path sys = fs::path(gdir) / "sce_sys";
        // pic0.png is Bandai Namco's official Gintoki sumi-e key art (clean dark left negative space!)
        if (!tex_hero.LoadFromPng(renderer, sys / "pic0.png")) {
            tex_hero.LoadFromPng(renderer, sys / "pic1.png");
        }
        // pic1.png is the dramatic Gintoki vs Takasugi art used subtly behind Settings pages
        if (!tex_alt.LoadFromPng(renderer, sys / "pic1.png")) {
            tex_alt.LoadFromPng(renderer, sys / "pic0.png");
        }
        DecodedImage icon_rgba;
        if (tex_icon.LoadFromPng(renderer, sys / "icon0.png", &icon_rgba) && !icon_rgba.rgba.empty()) {
#ifndef _WIN32
            SDL_Surface* ico = SDL_CreateSurfaceFrom(icon_rgba.width, icon_rgba.height, SDL_PIXELFORMAT_RGBA32,
                                                     icon_rgba.rgba.data(), icon_rgba.width * 4);
            if (ico) {
                SDL_SetWindowIcon(window, ico);
                SDL_DestroySurface(ico);
            }
#endif
        }
    };

    SfoInfo sfo = InspectGameDir(st.game_dir);
    GpuProbeInfo gpu = ProbeVulkanGpu();
    SaveManager saves;
    saves.Refresh(st.user_dir, sfo.title_id);
    TrophyManager trophies;
    CheatUiManager cheats;
    cheats.SelectByTitleId(sfo.title_id);
    cheats.Refresh(st.user_dir);
    ModUiManager mods;
    mods.SelectByTitleId(sfo.title_id);
    mods.Refresh(st.user_dir, true);
    ReloadArtwork(st.game_dir);

    FolderPickResult pick;
    UpdateChecker updater;
    struct PkgInstallUiState {
        bool open_popup_req = false;
        bool running = false;
        bool finished = false;
        bool succeeded = false;
        bool post_processed = false;
        bool config_saved = false;
        fs::path pkg_path;
        Ps4PkgInfo info;
        char dest_dir[1024] = "";
        std::string completed_dest;
        std::string cached_dest_checked;
        SfoInfo cached_dst_sfo;
        std::string inspect_err;
        std::string error_msg;
        std::shared_ptr<Ps4PkgProgress> progress;
        std::mutex res_mu;
        std::thread worker;

        void StopAndJoin() {
            if (progress) progress->cancel_requested.store(true);
            if (worker.joinable()) worker.join();
            std::scoped_lock lock(res_mu);
            running = false;
        }
    } pkg_ui;

    auto IsSafeSingleDirName = [](const std::string& s) -> bool {
        if (s.empty() || s.size() > 64 || s == "." || s == "..") return false;
        for (unsigned char c : s) {
            if (!(std::isalnum(c) || c == '-' || c == '_')) return false;
        }
        return true;
    };

    auto FormatSize = [](uint64_t bytes) -> std::string {
        char buf[64];
        if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%.2f GB", double(bytes) / (1024.0 * 1024.0 * 1024.0));
        } else if (bytes >= 1024ULL * 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%.1f MB", double(bytes) / (1024.0 * 1024.0));
        } else if (bytes >= 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%.1f KB", double(bytes) / 1024.0);
        } else {
            std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
        }
        return buf;
    };

    auto OpenPkgPicker = [&]() {
        bool is_running = false;
        {
            std::scoped_lock lock(pkg_ui.res_mu);
            is_running = pkg_ui.running;
        }
        if (is_running) return;
        bool start_pick = false;
        {
            std::scoped_lock lock(pick.mu);
            if (!pick.pending) {
                pick.pending = true;
                pick.target = 6;
                start_pick = true;
            }
        }
        if (start_pick) {
            static const SDL_DialogFileFilter pkg_flt[] = {{"PS4 Package", "pkg"}};
            std::string start_dir;
            if (!pkg_ui.pkg_path.empty()) {
                start_dir = pkg_ui.pkg_path.parent_path().string();
            } else if (st.game_dir[0]) {
                start_dir = st.game_dir;
            }
            SDL_ShowOpenFileDialog(OnFolderPicked, &pick, window, pkg_flt, 1,
                                   start_dir.empty() ? nullptr : start_dir.c_str(), false);
        }
    };

    int page = 0; // 0=Home, 1=Display, 2=Controls, 3=Saves, 4=Trophies, 5=Cheats, 6=Mods, 7=System, 8=About
    int rebind_index = -1;
    int trophy_filter = 0; // 0=All, 1=Unlocked, 2=Locked
    bool show_hidden_trophies = false;
    char trophy_key_buf[64] = "";
    std::string save_status;
    bool save_status_err = false;
    fs::path pending_restore_path;
    std::string pending_restore_name;
    std::string trophy_status;
    bool trophy_status_err = false;
    std::string cheat_status;
    bool cheat_status_err = false;
    std::string mod_status;
    bool mod_status_err = false;
    std::string status_msg;
    bool status_is_error = false;
    bool launch_play = false;
    bool running = true;

    while (running) {
        {
            std::scoped_lock lock(pick.mu);
            if (pick.ready) {
                if (pick.target == 0) {
                    std::string chosen = NormalizeDirPath(pick.chosen);
                    std::snprintf(st.game_dir, sizeof(st.game_dir), "%s", chosen.c_str());
                    sfo = InspectGameDir(st.game_dir);
                    ReloadArtwork(st.game_dir);
                    saves.Refresh(st.user_dir, sfo.title_id);
                    cheats.SelectByTitleId(sfo.title_id);
                    cheats.Refresh(st.user_dir);
                    mods.SelectByTitleId(sfo.title_id);
                    mods.Refresh(st.user_dir, true);
                    trophies.loaded = false;
                } else if (pick.target == 1) {
                    std::string chosen = NormalizeDirPath(pick.chosen);
                    std::snprintf(st.user_dir, sizeof(st.user_dir), "%s", chosen.c_str());
                    saves.Refresh(st.user_dir, sfo.title_id);
                    cheats.Refresh(st.user_dir);
                    mods.Refresh(st.user_dir, true);
                    trophies.loaded = false;
                } else if (pick.target == 2) {
                    save_status_err = !saves.ImportFromFolder(fs::path(pick.chosen), save_status);
                    saves.Refresh(st.user_dir, sfo.title_id);
                } else if (pick.target == 3) {
                    std::error_code ec;
                    fs::create_directories(trophies.trophy_folder, ec);
                    fs::copy_file(fs::path(pick.chosen), trophies.trophy_folder / "TROP.XML",
                                  fs::copy_options::overwrite_existing, ec);
                    if (ec) {
                        trophy_status = "Failed to import TROP.XML: " + ec.message();
                        trophy_status_err = true;
                    } else {
                        trophy_status = "Imported TROP.XML successfully.";
                        trophy_status_err = false;
                        trophies.Refresh(st.game_dir, st.user_dir, kLanguages[st.language_idx].code);
                        trophies.EnsureIconsLoaded(renderer);
                    }
                } else if (pick.target == 4) {
                    cheat_status_err = !cheats.ImportCheatFile(fs::path(pick.chosen), cheat_status);
                    cheats.Refresh(st.user_dir);
                } else if (pick.target == 5) {
                    mod_status_err = !mods.ImportModFolder(fs::path(pick.chosen), mod_status);
                    mods.Refresh(st.user_dir);
                    if (!mod_status_err) mods.Save();
                } else if (pick.target == 6) {
                    if (pkg_ui.worker.joinable()) pkg_ui.worker.join();
                    pkg_ui.pkg_path = fs::path(pick.chosen);
                    pkg_ui.inspect_err.clear();
                    pkg_ui.error_msg.clear();
                    pkg_ui.finished = false;
                    pkg_ui.succeeded = false;
                    pkg_ui.post_processed = false;
                    pkg_ui.config_saved = false;
                    pkg_ui.completed_dest.clear();
                    pkg_ui.progress.reset();
                    pkg_ui.info = InspectPs4Pkg(pkg_ui.pkg_path, pkg_ui.inspect_err);

                    fs::path default_dest;
                    const std::string tid = IsSafeSingleDirName(pkg_ui.info.title_id) ? pkg_ui.info.title_id : "PS4Game";
                    if (pkg_ui.info.valid && pkg_ui.info.category == "gp" && sfo.eboot_found &&
                        sfo.title_id == pkg_ui.info.title_id && st.game_dir[0] != '\0') {
                        default_dest = fs::path(st.game_dir);
                    } else if (pkg_ui.info.valid && pkg_ui.info.category == "gp" && st.game_dir[0] != '\0' &&
                               IsSafeSingleDirName(pkg_ui.info.title_id)) {
                        fs::path sibling = fs::path(st.game_dir).parent_path() / tid;
                        std::error_code ec;
                        if (fs::is_directory(sibling, ec)) default_dest = sibling;
                    }
                    if (default_dest.empty()) {
                        fs::path candidate = ExeDir() / "games" / tid;
                        default_dest = candidate;
                    }
                    std::snprintf(pkg_ui.dest_dir, sizeof(pkg_ui.dest_dir), "%s", default_dest.string().c_str());
                    pkg_ui.cached_dest_checked.clear();
                    pkg_ui.open_popup_req = true;
                } else if (pick.target == 7) {
                    std::string chosen = NormalizeDirPath(pick.chosen);
                    std::snprintf(pkg_ui.dest_dir, sizeof(pkg_ui.dest_dir), "%s", chosen.c_str());
                }
                pick.ready = false;
            }
            if (pick.failed) {
                if (pick.target == 2) {
                    save_status = pick.error;
                    save_status_err = true;
                } else if (pick.target == 3) {
                    trophy_status = pick.error;
                    trophy_status_err = true;
                } else if (pick.target == 4) {
                    cheat_status = pick.error;
                    cheat_status_err = true;
                } else if (pick.target == 5) {
                    mod_status = pick.error;
                    mod_status_err = true;
                } else {
                    status_msg = pick.error;
                    status_is_error = true;
                }
                pick.failed = false;
                pick.error.clear();
            }
        }

        {
            bool done_now = false;
            bool ok_now = false;
            std::string done_err;
            std::string done_dest;
            {
                std::scoped_lock lock(pkg_ui.res_mu);
                if (pkg_ui.finished && !pkg_ui.post_processed) {
                    done_now = true;
                    ok_now = pkg_ui.succeeded;
                    done_err = pkg_ui.error_msg;
                    done_dest = pkg_ui.completed_dest;
                    pkg_ui.post_processed = true;
                }
            }
            if (done_now) {
                if (pkg_ui.worker.joinable()) pkg_ui.worker.join();
                if (ok_now && !done_dest.empty()) {
                    done_dest = NormalizeDirPath(done_dest);
                    std::snprintf(st.game_dir, sizeof(st.game_dir), "%s", done_dest.c_str());
                    std::snprintf(pkg_ui.dest_dir, sizeof(pkg_ui.dest_dir), "%s", done_dest.c_str());
                    // Invalidate cached boot-linked.bin / content.bin marker so in-place patch updates re-prepare!
                    {
                        fs::path out_dir = cfg->out_dir[0] ? fs::path(cfg->out_dir) : (ExeDir() / "runtime");
                        std::error_code rm_ec;
                        fs::remove(out_dir / "game_dir.txt", rm_ec);
                    }
                    const bool saved = st.SaveIni(cfg->config_path[0] ? cfg->config_path : "gintama.ini");
                    pkg_ui.config_saved = saved;
                    sfo = InspectGameDir(st.game_dir);
                    ReloadArtwork(st.game_dir);
                    saves.Refresh(st.user_dir, sfo.title_id);
                    if (sfo.eboot_found) {
                        cheats.SelectByTitleId(sfo.title_id);
                        mods.SelectByTitleId(sfo.title_id);
                    }
                    cheats.Refresh(st.user_dir);
                    mods.Refresh(st.user_dir, true);
                    trophies.loaded = false;
                    if (saved) {
                        status_msg = "Installed " + (pkg_ui.info.title_id.empty() ? "PS4 PKG" : pkg_ui.info.title_id) +
                                     (pkg_ui.info.app_ver.empty() ? "" : (" (v" + pkg_ui.info.app_ver + ")")) +
                                     " successfully!";
                        status_is_error = false;
                    } else {
                        status_msg = "Installed PKG, but failed to save gintama.ini (click Save or check permissions).";
                        status_is_error = true;
                    }
                } else if (!done_err.empty()) {
                    status_msg = done_err;
                    status_is_error = true;
                }
            }
        }

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                running = false;
                break;
            }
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
        ImGui::Begin("##Root", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);

        ImDrawList* bg_dl = ImGui::GetWindowDrawList();
        const GfxTex& active_bg = (page == 0) ? tex_hero : (tex_alt.tex ? tex_alt : tex_hero);
        DrawBackdrop(bg_dl, ww, wh, active_bg, page != 0);

        const float sidebar_w = 244.0f;

        // ==================== LEFT SIDEBAR ====================
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.045f, 0.048f, 0.058f, 0.92f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f, 18.0f));
        ImGui::BeginChild("##Sidebar", ImVec2(sidebar_w, float(wh)),
                          ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
        {
            // Square 1:1 game emblem (preserves the original calligraphy aspect ratio cleanly)
            const float avail_w = ImGui::GetContentRegionAvail().x;
            const float art_sz = std::min(108.0f, avail_w);
            const float art_off_x = (avail_w - art_sz) * 0.5f;
            if (tex_icon.tex) {
                ImVec2 cur = ImGui::GetCursorScreenPos();
                ImVec2 p0(cur.x + art_off_x, cur.y);
                ImVec2 p1(p0.x + art_sz, p0.y + art_sz);
                ImGui::GetWindowDrawList()->AddImageRounded(
                    (ImTextureID)(uintptr_t)tex_icon.tex, p0, p1, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                    IM_COL32(255, 255, 255, 255), 8.0f);
                ImGui::GetWindowDrawList()->AddRect(p0, p1, IM_COL32(255, 255, 255, 42), 8.0f, 0, 1.0f);
                ImGui::Dummy(ImVec2(avail_w, art_sz + 4.0f));
            } else {
                ImVec2 cur = ImGui::GetCursorScreenPos();
                ImVec2 p0(cur.x, cur.y);
                ImVec2 p1(p0.x + avail_w, p0.y + 72.0f);
                ImGui::GetWindowDrawList()->AddRectFilled(p0, p1, IM_COL32(28, 29, 35, 255), 6.0f);
                ImGui::GetWindowDrawList()->AddRect(p0, p1, IM_COL32(201, 56, 56, 180), 6.0f);
                ImGui::Dummy(ImVec2(avail_w, 78.0f));
            }

            // Centered concise build/region badge right under the cover emblem
            std::string meta;
            ImVec4 meta_col;
            if (sfo.eboot_found && sfo.supported) {
                const char* reg = (sfo.title_id == "CUSA08201")   ? "JP AV"
                                  : (sfo.title_id == "CUSA08278") ? "ASIA EN"
                                                                  : "ASIA";
                meta = sfo.title_id + "  ·  " + reg + "  ·  v" + sfo.app_ver;
                meta_col = ImVec4(0.68f, 0.86f, 0.72f, 0.95f);
            } else if (sfo.eboot_found) {
                meta = (sfo.title_id.empty() ? "Unknown" : sfo.title_id) + " (Unverified)";
                meta_col = ImVec4(0.95f, 0.76f, 0.35f, 1.0f);
            } else {
                meta = "No game dump selected";
                meta_col = ImVec4(0.95f, 0.44f, 0.44f, 1.0f);
            }
            float mw = ImGui::CalcTextSize(meta.c_str()).x;
            if (mw < avail_w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail_w - mw) * 0.5f);
            ImGui::TextColored(meta_col, "%s", meta.c_str());

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Bespoke left-accent navigation list
            const char* nav_labels[] = {"Home", "Display", "Controls", "Saves", "Trophies", "Cheats", "Mods", "System", "About"};
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 3.0f));
            for (int i = 0; i < 9; ++i) {
                if (DrawSidebarNavItem(nav_labels[i], page == i)) {
                    page = i;
                    rebind_index = -1;
                    if (page == 3) saves.Refresh(st.user_dir, sfo.title_id);
                    if (page == 4) {
                        if (!trophies.loaded) trophies.Refresh(st.game_dir, st.user_dir, kLanguages[st.language_idx].code);
                        trophies.EnsureIconsLoaded(renderer);
                    }
                    if (page == 5) cheats.Refresh(st.user_dir);
                    if (page == 6) mods.Refresh(st.user_dir, true);
                }
            }
            ImGui::PopStyleVar();

            // Bottom pinned actions in sidebar
            const float bottom_block = 92.0f;
            float avail_y = ImGui::GetContentRegionAvail().y;
            if (avail_y > bottom_block) ImGui::Dummy(ImVec2(0, avail_y - bottom_block));

            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.79f, 0.21f, 0.20f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.89f, 0.26f, 0.25f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.66f, 0.16f, 0.16f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 0.62f, 0.58f, 0.35f));
            ImGui::BeginDisabled(!sfo.eboot_found);
            if (font_sub) ImGui::PushFont(font_sub);
            if (ImGui::Button("PLAY", ImVec2(-1.0f, 44.0f))) {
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
            if (font_sub) ImGui::PopFont();
            ImGui::EndDisabled();
            ImGui::PopStyleColor(4);

            ImGui::Spacing();
            const float half = (ImGui::GetContentRegionAvail().x - 8.0f) * 0.5f;
            if (ImGui::Button("Save", ImVec2(half, 32.0f))) {
                if (st.SaveIni(cfg->config_path[0] ? cfg->config_path : "gintama.ini")) {
                    status_msg = "Saved settings to gintama.ini";
                    status_is_error = false;
                } else {
                    status_msg = "Failed to save gintama.ini";
                    status_is_error = true;
                }
            }
            ImGui::SameLine(0.0f, 8.0f);
            if (ImGui::Button("Quit", ImVec2(half, 32.0f))) running = false;
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        // Subtle vertical divider between sidebar and main stage
        bg_dl->AddLine(ImVec2(sidebar_w, 2.5f), ImVec2(sidebar_w, float(wh)), IM_COL32(255, 255, 255, 26), 1.0f);

        // ==================== RIGHT CONTENT STAGE ====================
        ImGui::SetCursorPos(ImVec2(sidebar_w, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28.0f, 24.0f));
        ImGui::BeginChild("##MainStage", ImVec2(float(ww) - sidebar_w, float(wh)),
                          ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
        {
            if (page == 0) {
                // ---- HOME HERO VIEW (lets pic0.png Gintoki sumi-e art shine unobstructed) ----
                const float footer_h = 104.0f;
                const float title_block_h = 84.0f;
                float top_push = std::max(40.0f, ImGui::GetContentRegionAvail().y - footer_h - title_block_h - 14.0f);
                ImGui::Dummy(ImVec2(0, top_push));

                // Title with crisp subtle drop-shadow for legibility over artwork
                bool title_ascii = sfo.valid && !sfo.title.empty();
                for (unsigned char ch : sfo.title) {
                    if (ch >= 0x80) { title_ascii = false; break; }
                }
                const char* hero_title = title_ascii ? sfo.title.c_str()
                                         : (sfo.title_id == "CUSA08201" ? "Gintama Rumble - AV Edition"
                                                                        : "Gintama Rumble");
                if (font_title) ImGui::PushFont(font_title);
                {
                    ImVec2 tp = ImGui::GetCursorScreenPos();
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    dl->AddText(ImVec2(tp.x + 2.0f, tp.y + 2.0f), IM_COL32(0, 0, 0, 190), hero_title);
                    dl->AddText(tp, IM_COL32(250, 248, 244, 255), hero_title);
                    ImGui::Dummy(ImGui::CalcTextSize(hero_title));
                }
                if (font_title) ImGui::PopFont();

                std::string subline;
                if (sfo.eboot_found && sfo.supported) {
                    const char* reg = (sfo.title_id == "CUSA08201")   ? "Japan - AV Edition"
                                      : (sfo.title_id == "CUSA08278") ? "Asia / English"
                                                                      : "Asia / Multi";
                    subline = "Vulkan  ·  " + sfo.title_id + " (" + reg + ")  ·  Ver. " + sfo.app_ver;
                } else {
                    subline = "Vulkan  ·  Supports CUSA08201 (JP AV), CUSA08278 & CUSA08279 (Asia)";
                }
                {
                    ImVec2 sp = ImGui::GetCursorScreenPos();
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    dl->AddText(ImVec2(sp.x + 1.0f, sp.y + 1.0f), IM_COL32(0, 0, 0, 180), subline.c_str());
                    dl->AddText(sp, IM_COL32(215, 214, 210, 235), subline.c_str());
                    ImGui::Dummy(ImGui::CalcTextSize(subline.c_str()));
                }

                ImGui::Dummy(ImVec2(0, 12.0f));

                // Sleek translucent bottom status bar
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.058f, 0.070f, 0.86f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 12.0f));
                ImGui::BeginChild("##HomeBar", ImVec2(-1.0f, footer_h),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                                  ImGuiWindowFlags_NoScrollbar);
                {
                    if (ImGui::BeginTable("##HomeSummary", 3, ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("C0", ImGuiTableColumnFlags_WidthStretch, 0.30f);
                        ImGui::TableSetupColumn("C1", ImGuiTableColumnFlags_WidthStretch, 0.38f);
                        ImGui::TableSetupColumn("C2", ImGuiTableColumnFlags_WidthStretch, 0.32f);
                        ImGui::TableNextRow();

                        ImGui::TableSetColumnIndex(0);
                        ImGui::TextDisabled("DISPLAY");
                        ImGui::Text("%s", kResPresets[st.res_idx].label);
                        ImGui::TextColored(ImVec4(0.68f, 0.69f, 0.72f, 1.0f), "%s · %s",
                                           st.fullscreen ? "Fullscreen" : "Windowed", kFpsLabels[st.fps_idx]);

                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextDisabled("CONTROLLER");
                        int gp_count = 0;
                        std::string gp_name = "Keyboard & Mouse";
                        if (SDL_JoystickID* jids = SDL_GetGamepads(&gp_count)) {
                            if (gp_count > 0 && SDL_GetGamepadNameForID(jids[0])) {
                                gp_name = SDL_GetGamepadNameForID(jids[0]);
                            }
                            SDL_free(jids);
                        }
                        ImGui::Text("%s", gp_name.c_str());
                        ImGui::TextColored(ImVec4(0.86f, 0.87f, 0.90f, 0.95f), "Overlay: Insert / Hold Select / Home");

                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextDisabled("GAME DATA");
                        if (!status_msg.empty()) {
                            ImGui::TextColored(status_is_error ? ImVec4(0.96f, 0.44f, 0.44f, 1.0f)
                                                               : ImVec4(0.55f, 0.88f, 0.62f, 1.0f),
                                               "%s", status_msg.c_str());
                            ImGui::TextColored(ImVec4(0.68f, 0.69f, 0.72f, 1.0f), "Audio: %s",
                                               st.audio_enabled ? "Enabled" : "Muted");
                        } else if (sfo.eboot_found) {
                            ImGui::Text("%s", st.game_dir);
                            ImGui::TextColored(ImVec4(0.68f, 0.69f, 0.72f, 1.0f), "Audio: %s",
                                               st.audio_enabled ? "Enabled" : "Muted");
                        } else {
                            const float col_w = ImGui::GetContentRegionAvail().x;
                            const float gap = 6.0f;
                            const float bw = std::max(60.0f, (col_w - gap) * 0.5f);
                            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 3.0f));
                            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.79f, 0.21f, 0.20f, 1.0f));
                            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.89f, 0.26f, 0.25f, 1.0f));
                            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.66f, 0.16f, 0.16f, 1.0f));
                            if (ImGui::Button("Install PKG##Home", ImVec2(bw, 24.0f))) {
                                OpenPkgPicker();
                            }
                            ImGui::PopStyleColor(3);
                            ImGui::SameLine(0.0f, gap);
                            if (ImGui::Button("Folder...##Home", ImVec2(bw, 24.0f))) {
                                page = 7;
                            }
                            ImGui::PopStyleVar();
                            ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.45f, 1.0f), "No game dump selected");
                        }
                        ImGui::EndTable();
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            } else if (page == 1) {
                // ---- DISPLAY & GRAPHICS ----
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.060f, 0.072f, 0.58f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
                ImGui::BeginChild("##DisplayCard", ImVec2(-1.0f, -1.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                {
                    SectionHeading(font_sub, "Display & Graphics",
                                   "Vulkan presentation, AMD / NVIDIA upscaling, sharpening, and latency.");

                    // Detected GPU capability strip (vendor-colored left accent)
                    if (gpu.valid) {
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        const float bw = ImGui::GetContentRegionAvail().x;
                        const float bh = 36.0f;
                        ImVec2 bp0 = ImGui::GetCursorScreenPos();
                        ImVec2 bp1(bp0.x + bw, bp0.y + bh);
                        ImU32 accent = (gpu.vendor == GPU_AMD)      ? IM_COL32(226, 52, 48, 255)
                                     : (gpu.vendor == GPU_NVIDIA)   ? IM_COL32(118, 185, 0, 255)
                                     : (gpu.vendor == GPU_INTEL)    ? IM_COL32(36, 136, 224, 255)
                                                                    : IM_COL32(170, 170, 178, 255);
                        const char* vtag = (gpu.vendor == GPU_AMD)    ? "AMD"
                                         : (gpu.vendor == GPU_NVIDIA) ? "NVIDIA"
                                         : (gpu.vendor == GPU_INTEL)  ? "INTEL"
                                                                      : "GPU";
                        dl->AddRectFilled(bp0, bp1, IM_COL32(18, 20, 25, 225), 5.0f);
                        dl->AddRect(bp0, bp1, IM_COL32(255, 255, 255, 28), 5.0f);
                        dl->AddRectFilled(ImVec2(bp0.x, bp0.y + 4.0f), ImVec2(bp0.x + 3.5f, bp1.y - 4.0f), accent, 2.0f);

                        std::string caps = "FSR 3.1 · Frame Gen";
                        if (gpu.has_anti_lag) caps += " · Anti-Lag 2";
                        if (gpu.has_reflex) caps += " · Reflex";
                        if (gpu.vendor == GPU_NVIDIA) caps += gpu.has_dlss_dll ? " · DLSS" : " · DLSS (no DLL)";
                        if (gpu.has_amd_fsr_dll) caps += " · FSR 4 DLL";

                        char gpu_line[256];
                        if (gpu.vram_gib > 0) {
                            std::snprintf(gpu_line, sizeof(gpu_line), "%s  |  %s (%d GB)   ·   Supported: %s", vtag,
                                          gpu.name.c_str(), gpu.vram_gib, caps.c_str());
                        } else {
                            std::snprintf(gpu_line, sizeof(gpu_line), "%s  |  %s   ·   Supported: %s", vtag,
                                          gpu.name.c_str(), caps.c_str());
                        }
                        ImVec2 ts = ImGui::CalcTextSize(gpu_line);
                        dl->AddText(ImVec2(bp0.x + 14.0f, bp0.y + (bh - ts.y) * 0.5f),
                                    IM_COL32(236, 236, 234, 245), gpu_line);
                        ImGui::Dummy(ImVec2(bw, bh + 6.0f));
                    }

                    if (ImGui::BeginTable("##GfxForm", 2, ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("L", ImGuiTableColumnFlags_WidthStretch, 0.42f);
                        ImGui::TableSetupColumn("R", ImGuiTableColumnFlags_WidthStretch, 0.58f);

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Target Monitor");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::BeginCombo("##Disp", display_labels[st.display_idx].c_str())) {
                            for (int i = 0; i < int(display_labels.size()); ++i)
                                if (ImGui::Selectable(display_labels[i].c_str(), i == st.display_idx)) st.display_idx = i;
                            ImGui::EndCombo();
                        }

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Window Mode");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        const char* modes[] = {"Windowed", "Borderless Fullscreen"};
                        if (ImGui::Combo("##WinMode", &st.fullscreen, modes, 2)) st.output_res_dirty = true;

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Resolution");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::BeginCombo("##Res", kResPresets[st.res_idx].label)) {
                            for (int i = 0; i < kResCount; ++i) {
                                if (ImGui::Selectable(kResPresets[i].label, i == st.res_idx)) {
                                    st.res_idx = i;
                                    st.output_res_dirty = true;
                                }
                            }
                            ImGui::EndCombo();
                        }

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Aspect Ratio");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::Combo("##Aspect", &st.aspect_idx, kAspectLabels, kAspectCount);

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Camera FOV");
                        ImGui::TableSetColumnIndex(1);
                        {
                            const float reset_w = 64.0f;
                            ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - reset_w - 8.0f));
                            ImGui::SliderFloat("##FovScale", &st.fov_scale, 0.70f, 1.40f, "%.2fx");
                            ImGui::SameLine(0.0f, 8.0f);
                            if (ImGui::Button("Reset##Fov", ImVec2(reset_w, 0.0f))) st.fov_scale = 1.0f;
                        }

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("VSync");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        int vsync_idx = st.vsync ? 1 : 0;
                        const char* vsync_labels[] = {"Off (Unlocked / Lowest Latency)", "On (No Tearing / FIFO)"};
                        if (ImGui::Combo("##VSync", &vsync_idx, vsync_labels, 2)) st.vsync = (vsync_idx != 0);

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Frame Rate Cap");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::Combo("##Fps", &st.fps_idx, kFpsLabels, kFpsCount);

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Anisotropic Filtering");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::Combo("##Aniso", &st.aniso_idx, kAnisoLabels, kAnisoCount);

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Texture Quality");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::Combo("##TexQual", &st.tex_qual_idx, kTexQualLabels, kTexQualCount);

                        ImGui::EndTable();
                    }

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextColored(ImVec4(0.88f, 0.87f, 0.84f, 0.95f), "AMD / NVIDIA Technologies");
                    ImGui::Spacing();

                    if (ImGui::BeginTable("##VendorForm", 2, ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("L", ImGuiTableColumnFlags_WidthStretch, 0.42f);
                        ImGui::TableSetupColumn("R", ImGuiTableColumnFlags_WidthStretch, 0.58f);

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Upscaler (FSR / DLSS)");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::Combo("##Up", &st.upscaler_idx, kUpscalerLabels, kUpscalerCount);

                        const bool needs_preset = (st.upscaler_idx >= 1 && st.upscaler_idx <= 5);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Upscale Quality");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::BeginDisabled(!needs_preset);
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::Combo("##UpPreset", &st.preset_idx, kPresetLabels, kPresetCount);
                        ImGui::EndDisabled();

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("RCAS Sharpening");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::Checkbox("##SharpenOn", &st.sharpen_enabled);
                        ImGui::SameLine();
                        ImGui::BeginDisabled(!st.sharpen_enabled && st.upscaler_idx != 1);
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::SliderFloat("##SharpVal", &st.sharpness, 0.0f, 1.0f, "%.2f");
                        ImGui::EndDisabled();

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Frame Generation");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::Combo("##FrameGen", &st.frame_gen_idx, kFrameGenLabels, kFrameGenCount)) {
                            if (st.frame_gen_idx > 0 && st.upscaler_idx == 0) {
                                st.upscaler_idx = 2; // Auto-enable FSR 3.1 when Frame Gen is turned on
                            }
                        }

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        FormRowLabel(gpu.vendor == GPU_AMD      ? "AMD Anti-Lag 2"
                                     : gpu.vendor == GPU_NVIDIA ? "NVIDIA Reflex"
                                                                : "Low Latency");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        const char* ll_amd[] = {"Off", "On (AMD Anti-Lag 2)", "On + Boost"};
                        const char* ll_nv[] = {"Off", "On (NVIDIA Reflex)", "On + Boost (Reflex Boost)"};
                        const char* ll_gen[] = {"Off", "On (Anti-Lag 2 / Reflex)", "Boost"};
                        const char** ll_labels = (gpu.vendor == GPU_AMD)    ? ll_amd
                                               : (gpu.vendor == GPU_NVIDIA) ? ll_nv
                                                                            : ll_gen;
                        ImGui::Combo("##LL", &st.low_latency_idx, ll_labels, 3);

                        ImGui::EndTable();
                    }

                    if (st.upscaler_idx == 2) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.58f, 0.86f, 0.64f, 0.95f));
                        ImGui::TextWrapped("AMD FSR 3.1 Temporal Upscaling uses Gintama's live 3D camera motion vectors "
                                           "and depth buffer, keeping 2D HUD sharp at native output resolution.");
                        ImGui::PopStyleColor();
                    } else if (st.upscaler_idx == 5 && !gpu.has_dlss_dll) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.76f, 0.35f, 0.95f));
                        ImGui::TextWrapped("NVIDIA DLSS requires nvngx_dlss.dll beside gintama.exe (falls back to FSR 3.1 if missing).");
                        ImGui::PopStyleColor();
                    }
                    if ((st.upscaler_idx == 4 || st.frame_gen_idx == 2) && !gpu.has_amd_fsr_dll) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.76f, 0.35f, 0.95f));
                        ImGui::TextWrapped("AMD Driver DLL mode requires amd_fidelityfx_loader_vk.dll beside gintama.exe.");
                        ImGui::PopStyleColor();
                    }

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::Checkbox("AMD Sparse Arena Memory (BB_LAYER_MEMORY=0, AMD GPUs only)",
                                    &st.fast_memory);
                    ImGui::Checkbox("Show FPS Counter Overlay", &st.show_fps);
                    ImGui::Checkbox("Skill & Depth of Field Blur (R2 / Awakening / Cutscenes)", &st.effect_dof);
                    ImGui::Checkbox("Motion Blur (Battle Camera & Attacks)", &st.effect_motion_blur);
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            } else if (page == 2) {
                // ---- CONTROLS & KEYBINDINGS ----
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.060f, 0.072f, 0.58f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 18.0f));
                ImGui::BeginChild("##CtrlCard", ImVec2(-1.0f, -1.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                {
                    SectionHeading(font_sub, "Controls & Keybindings",
                                   "Click any keycap to remap. Esc cancels, Delete clears. Gamepads work automatically.");

                    if (ImGui::BeginTable("##PromptRow", 2, ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("PL", ImGuiTableColumnFlags_WidthStretch, 0.42f);
                        ImGui::TableSetupColumn("PR", ImGuiTableColumnFlags_WidthStretch, 0.58f);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("In-Game Button Icons");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::Combo("##PromptStyle", &st.prompt_style_idx, kPromptStyleLabels, kPromptStyleCount);
                        ImGui::EndTable();
                    }
                    ImGui::Spacing();

                    if (ImGui::Button("Gintama Musou (WASD + J/K/L/I)")) st.ApplyPreset(true);
                    ImGui::SameLine();
                    if (ImGui::Button("Mouse + WASD")) st.ApplyPreset(false);
                    ImGui::SameLine();
                    ImGui::Checkbox("Mouse Look", &st.mouse_look);

                    ImGui::SetNextItemWidth(200.0f);
                    ImGui::SliderInt("Stick Deadzone", &st.pad_deadzone, 0, 35);
                    ImGui::SameLine();
                    int gp_count = 0;
                    if (SDL_JoystickID* jids = SDL_GetGamepads(&gp_count)) {
                        if (gp_count > 0) {
                            ImGui::TextColored(ImVec4(0.55f, 0.88f, 0.62f, 1.0f), "  Gamepad: %s",
                                               SDL_GetGamepadNameForID(jids[0]) ? SDL_GetGamepadNameForID(jids[0]) : "Ready");
                        } else {
                            ImGui::TextDisabled("  No gamepad detected");
                        }
                        SDL_free(jids);
                    }

                    if (rebind_index >= 0) {
                        ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.30f, 1.0f),
                                           "Press a key or mouse button for [%s] (Esc = cancel, Del = unbind)...",
                                           kControls[rebind_index].action);
                    }

                    ImGui::Spacing();
                    ImGui::BeginChild("##KeyScroll", ImVec2(0, 0), false);
                    if (ImGui::BeginTable("##BindGrid", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX)) {
                        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 0.56f);
                        ImGui::TableSetupColumn("Keycap", ImGuiTableColumnFlags_WidthStretch, 0.44f);
                        for (int i = 0; i < kControlCount; ++i) {
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            DrawButtonBadge(kControls[i].badge, kControls[i].short_tag, st.prompt_style_idx == 2);
                            ImGui::SameLine();
                            ImGui::AlignTextToFramePadding();
                            ImGui::TextUnformatted(kControls[i].action);

                            ImGui::TableSetColumnIndex(1);
                            const bool listening = (rebind_index == i);
                            if (listening) {
                                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.78f, 0.22f, 0.22f, 0.85f));
                                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 0.75f, 0.45f, 0.95f));
                            }
                            std::string label = listening ? "Press any key..."
                                                          : (st.key_binds[i].empty() ? "Unbound" : st.key_binds[i]);
                            label += "##k" + std::to_string(i);
                            if (ImGui::Button(label.c_str(), ImVec2(-1.0f, 0.0f))) {
                                rebind_index = listening ? -1 : i;
                            }
                            if (listening) ImGui::PopStyleColor(2);
                        }
                        ImGui::EndTable();
                    }
                    ImGui::EndChild();
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            } else if (page == 3) {
                // ---- SAVE DATA MANAGER ----
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.060f, 0.072f, 0.58f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
                ImGui::BeginChild("##SavesCard", ImVec2(-1.0f, -1.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                {
                    SectionHeading(font_sub, "Save Data Manager",
                                   "Manage PS4 save slots, create timestamped backups, or import saves.");

                    ImGui::TextDisabled("Active Save Directory (%s):", saves.title_id.c_str());
                    ImGui::TextWrapped("%s", saves.save_root.string().c_str());
                    ImGui::Spacing();

                    if (ImGui::Button("Open Save Folder")) {
                        OpenFolderInExplorer(saves.save_root);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Backup Saves")) {
                        save_status_err = !saves.BackupNow(save_status);
                        saves.Refresh(st.user_dir, sfo.title_id);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Import Save Folder...")) {
                        bool start_pick = false;
                        {
                            std::scoped_lock lock(pick.mu);
                            if (!pick.pending) {
                                pick.pending = true;
                                pick.target = 2;
                                start_pick = true;
                            }
                        }
                        if (start_pick) {
                            SDL_ShowOpenFolderDialog(OnFolderPicked, &pick, window, saves.save_root.string().c_str(), false);
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Refresh##Saves")) {
                        saves.Refresh(st.user_dir, sfo.title_id);
                        save_status = "Save list refreshed.";
                        save_status_err = false;
                    }

                    if (!save_status.empty()) {
                        ImGui::Spacing();
                        ImGui::TextColored(save_status_err ? ImVec4(0.95f, 0.45f, 0.45f, 1.0f)
                                                           : ImVec4(0.58f, 0.86f, 0.64f, 1.0f),
                                           "%s", save_status.c_str());
                    }

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextColored(ImVec4(0.90f, 0.89f, 0.86f, 0.96f), "Detected Save Slots (%zu)", saves.slots.size());
                    ImGui::Spacing();

                    if (saves.slots.empty()) {
                        ImGui::TextDisabled("No save slots found yet. Launch the game to create your first save.");
                    } else if (ImGui::BeginTable("##SaveSlots", 4,
                                                 ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                                     ImGuiTableFlags_PadOuterX)) {
                        ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthStretch, 0.34f);
                        ImGui::TableSetupColumn("Files", ImGuiTableColumnFlags_WidthStretch, 0.14f);
                        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthStretch, 0.20f);
                        ImGui::TableSetupColumn("Last Modified", ImGuiTableColumnFlags_WidthStretch, 0.32f);
                        ImGui::TableHeadersRow();
                        for (const auto& sl : saves.slots) {
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(sl.name.c_str());
                            ImGui::TableSetColumnIndex(1); ImGui::Text("%d", sl.file_count);
                            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(FormatSize(sl.total_bytes).c_str());
                            ImGui::TableSetColumnIndex(3); ImGui::TextDisabled("%s", sl.modified.c_str());
                        }
                        ImGui::EndTable();
                    }

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextColored(ImVec4(0.90f, 0.89f, 0.86f, 0.96f), "Local Backups (%zu)", saves.backups.size());
                    ImGui::Spacing();

                    bool open_restore_modal = false;
                    if (saves.backups.empty()) {
                        ImGui::TextDisabled("No backups yet. Click 'Backup Saves' above to snapshot your progress.");
                    } else if (ImGui::BeginTable("##SaveBackups", 4,
                                                 ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                                     ImGuiTableFlags_PadOuterX)) {
                        ImGui::TableSetupColumn("Backup", ImGuiTableColumnFlags_WidthStretch, 0.44f);
                        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthStretch, 0.18f);
                        ImGui::TableSetupColumn("Created", ImGuiTableColumnFlags_WidthStretch, 0.22f);
                        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 0.16f);
                        ImGui::TableHeadersRow();
                        for (size_t i = 0; i < saves.backups.size(); ++i) {
                            const auto& bk = saves.backups[i];
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(bk.name.c_str());
                            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(FormatSize(bk.total_bytes).c_str());
                            ImGui::TableSetColumnIndex(2); ImGui::TextDisabled("%s", bk.modified.c_str());
                            ImGui::TableSetColumnIndex(3);
                            std::string btn = "Restore##b" + std::to_string(i);
                            if (ImGui::SmallButton(btn.c_str())) {
                                pending_restore_path = bk.path;
                                pending_restore_name = bk.name;
                                open_restore_modal = true;
                            }
                        }
                        ImGui::EndTable();
                    }
                    if (open_restore_modal) {
                        ImGui::OpenPopup("Confirm Restore##SaveModal");
                    }

                    if (ImGui::BeginPopupModal("Confirm Restore##SaveModal", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                        ImGui::Text("Restore backup '%s'?", pending_restore_name.c_str());
                        ImGui::TextDisabled("This will overwrite current save slots in %s.", saves.title_id.c_str());
                        ImGui::Spacing();
                        if (ImGui::Button("Yes, Restore", ImVec2(120, 0))) {
                            save_status_err = !saves.RestoreBackup(pending_restore_path, save_status);
                            saves.Refresh(st.user_dir, sfo.title_id);
                            ImGui::CloseCurrentPopup();
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("Cancel", ImVec2(90, 0))) {
                            ImGui::CloseCurrentPopup();
                        }
                        ImGui::EndPopup();
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            } else if (page == 4) {
                // ---- TROPHIES VIEWER ----
                if (!trophies.loaded) trophies.Refresh(st.game_dir, st.user_dir, kLanguages[st.language_idx].code);
                trophies.EnsureIconsLoaded(renderer);

                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.060f, 0.072f, 0.58f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
                ImGui::BeginChild("##TrophyCard", ImVec2(-1.0f, -1.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                {
                    SectionHeading(font_sub, "Trophies",
                                   "Local PS4 trophy unlocks & in-game notifications (saved in your user folder).");

                    int total = int(trophies.items.size());
                    int unlocked_cnt = 0, plat = 0, gold = 0, silv = 0, bron = 0;
                    for (const auto& t : trophies.items) {
                        if (t.unlocked) {
                            ++unlocked_cnt;
                            if (t.grade == 'P') ++plat;
                            else if (t.grade == 'G') ++gold;
                            else if (t.grade == 'S') ++silv;
                            else if (t.grade == 'B') ++bron;
                        }
                    }
                    const float frac = total > 0 ? float(unlocked_cnt) / float(total) : 0.0f;

                    // Progress header bar
                    char prog_lbl[128];
                    std::snprintf(prog_lbl, sizeof(prog_lbl), "%d / %d Unlocked (%.0f%%)  ·  P:%d  G:%d  S:%d  B:%d",
                                  unlocked_cnt, total, frac * 100.0f, plat, gold, silv, bron);
                    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.82f, 0.25f, 0.24f, 0.95f));
                    ImGui::ProgressBar(frac, ImVec2(-1.0f, 22.0f), prog_lbl);
                    ImGui::PopStyleColor();
                    ImGui::Spacing();

                    // Filter toolbar
                    const char* flts[] = {"All", "Unlocked", "Locked"};
                    for (int i = 0; i < 3; ++i) {
                        if (i > 0) ImGui::SameLine();
                        bool act = (trophy_filter == i);
                        if (act) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.76f, 0.22f, 0.22f, 0.80f));
                        if (ImGui::Button(flts[i], ImVec2(82.0f, 0.0f))) trophy_filter = i;
                        if (act) ImGui::PopStyleColor();
                    }
                    ImGui::SameLine();
                    ImGui::Checkbox("Show Hidden", &show_hidden_trophies);
                    ImGui::SameLine();
                    if (ImGui::Button("Import TROP.XML...")) {
                        bool start_pick = false;
                        {
                            std::scoped_lock lock(pick.mu);
                            if (!pick.pending) {
                                pick.pending = true;
                                pick.target = 3;
                                start_pick = true;
                            }
                        }
                        if (start_pick) {
                            static const SDL_DialogFileFilter xml_flt[] = {{"Trophy XML", "xml"}};
                            SDL_ShowOpenFileDialog(OnFolderPicked, &pick, window, xml_flt, 1,
                                                   trophies.trophy_folder.string().c_str(), false);
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Open Folder##Trophy")) {
                        OpenFolderInExplorer(trophies.trophy_folder);
                    }

                    // Optional Trophy Key input when XML names aren't decrypted yet
                    if (!trophies.xml_decrypted && !trophies.np_comm_id.empty()) {
                        ImGui::Spacing();
                        ImGui::SetNextItemWidth(-145.0f);
                        ImGui::InputTextWithHint("##TKey", "Optional: 32-hex PS4 Trophy Key to decrypt titles & descriptions",
                                                 trophy_key_buf, sizeof(trophy_key_buf), ImGuiInputTextFlags_Password);
                        ImGui::SameLine();
                        if (ImGui::Button("Decrypt Names", ImVec2(135.0f, 0.0f))) {
                            fs::path sys = fs::path(st.game_dir) / "sce_sys";
                            int r = bbgpu_trophy_decrypt_now(sys.string().c_str(), st.user_dir, trophy_key_buf);
                            if (r == 1) {
                                trophy_status = "Trophy titles & descriptions decrypted.";
                                trophy_status_err = false;
                                trophies.Refresh(st.game_dir, st.user_dir, kLanguages[st.language_idx].code);
                                trophies.EnsureIconsLoaded(renderer);
                            } else if (r == -3) {
                                trophy_status = "Key must be 32 hexadecimal characters.";
                                trophy_status_err = true;
                            } else {
                                trophy_status = "Decryption failed (key did not match trophy00.trp).";
                                trophy_status_err = true;
                            }
                        }
                    }
                    if (!trophy_status.empty()) {
                        ImGui::TextColored(trophy_status_err ? ImVec4(0.95f, 0.45f, 0.45f, 1.0f)
                                                             : ImVec4(0.58f, 0.86f, 0.64f, 1.0f),
                                           "%s", trophy_status.c_str());
                    }

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();

                    // Scrollable trophy list
                    ImGui::BeginChild("##TrophyScroll", ImVec2(0, 0), false);
                    if (trophies.items.empty()) {
                        ImGui::TextDisabled("No trophy00.trp found in the selected game dump folder.");
                    } else {
                        for (const auto& t : trophies.items) {
                            if (trophy_filter == 1 && !t.unlocked) continue;
                            if (trophy_filter == 2 && t.unlocked) continue;

                            const float row_h = 56.0f;
                            const float row_w = ImGui::GetContentRegionAvail().x;
                            ImVec2 rp0 = ImGui::GetCursorScreenPos();
                            ImVec2 rp1(rp0.x + row_w, rp0.y + row_h);
                            ImDrawList* dl = ImGui::GetWindowDrawList();

                            ImU32 card_bg = t.unlocked ? IM_COL32(28, 34, 30, 210) : IM_COL32(20, 21, 26, 170);
                            ImU32 card_bd = t.unlocked ? IM_COL32(110, 200, 128, 85) : IM_COL32(255, 255, 255, 22);
                            dl->AddRectFilled(rp0, rp1, card_bg, 5.0f);
                            dl->AddRect(rp0, rp1, card_bd, 5.0f);

                            // Trophy PNG icon (44x44)
                            ImVec2 ip0(rp0.x + 8.0f, rp0.y + 6.0f);
                            ImVec2 ip1(ip0.x + 44.0f, ip0.y + 44.0f);
                            auto tex_it = trophies.textures.find(t.id);
                            if (tex_it != trophies.textures.end() && tex_it->second.tex) {
                                ImU32 tint = t.unlocked ? IM_COL32(255, 255, 255, 255) : IM_COL32(145, 145, 150, 175);
                                dl->AddImageRounded((ImTextureID)(uintptr_t)tex_it->second.tex, ip0, ip1,
                                                    ImVec2(0, 0), ImVec2(1, 1), tint, 4.0f);
                            } else {
                                dl->AddRectFilled(ip0, ip1, IM_COL32(36, 38, 46, 255), 4.0f);
                            }
                            dl->AddRect(ip0, ip1, IM_COL32(255, 255, 255, 36), 4.0f);

                            const bool mask = t.hidden && !t.unlocked && !show_hidden_trophies;
                            const std::string title = mask ? "Hidden Trophy" : t.name;
                            const std::string desc = mask ? "Unlock this trophy or enable 'Show Hidden' to reveal." : t.detail;

                            const float tx = ip1.x + 12.0f;
                            dl->AddText(ImVec2(tx, rp0.y + 8.0f),
                                        t.unlocked ? IM_COL32(246, 246, 242, 255) : IM_COL32(198, 200, 206, 230),
                                        title.c_str());
                            dl->AddText(ImVec2(tx, rp0.y + 30.0f), IM_COL32(148, 150, 158, 230), desc.c_str());

                            // Right-aligned grade + status pill
                            const char* gtxt = (t.grade == 'P') ? "PLATINUM"
                                             : (t.grade == 'G') ? "GOLD"
                                             : (t.grade == 'S') ? "SILVER"
                                             : (t.grade == 'B') ? "BRONZE"
                                                                : "";
                            ImU32 gcol = (t.grade == 'P') ? IM_COL32(130, 198, 255, 255)
                                       : (t.grade == 'G') ? IM_COL32(242, 196, 72, 255)
                                       : (t.grade == 'S') ? IM_COL32(198, 206, 218, 255)
                                                          : IM_COL32(212, 146, 98, 255);
                            if (gtxt[0]) {
                                ImVec2 gs = ImGui::CalcTextSize(gtxt);
                                dl->AddText(ImVec2(rp1.x - gs.x - 12.0f, rp0.y + 8.0f), gcol, gtxt);
                            }
                            std::string stxt = t.unlocked ? (t.unlocked_at.empty() ? "UNLOCKED" : t.unlocked_at) : "Locked";
                            ImVec2 ss = ImGui::CalcTextSize(stxt.c_str());
                            dl->AddText(ImVec2(rp1.x - ss.x - 12.0f, rp0.y + 30.0f),
                                        t.unlocked ? IM_COL32(124, 214, 144, 255) : IM_COL32(115, 118, 126, 210),
                                        stxt.c_str());

                            ImGui::Dummy(ImVec2(row_w, row_h + 6.0f));
                        }
                    }
                    ImGui::EndChild();
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            } else if (page == 5) {
                // ---- CHEATS (PER TITLE ID) ----
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.060f, 0.072f, 0.58f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
                ImGui::BeginChild("##CheatsCard", ImVec2(-1.0f, -1.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                {
                    SectionHeading(font_sub, "Cheats",
                                   "Per-Title-ID cheats for CUSA08201, CUSA08278, and CUSA08279 (live toggleable in-game).");

                    // Per-Title-ID selector bar
                    for (int i = 0; i < 3; ++i) {
                        if (i > 0) ImGui::SameLine(0.0f, 8.0f);
                        const bool selected = (cheats.selected_tid_idx == i);
                        const bool is_active_dump = (sfo.eboot_found && sfo.title_id == CheatUiManager::kSupportedTids[i]);
                        if (selected) {
                            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.76f, 0.22f, 0.22f, 0.88f));
                            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.26f, 0.26f, 1.0f));
                        }
                        std::string lbl = CheatUiManager::kTidLabels[i];
                        if (is_active_dump) lbl += " *";
                        lbl += "##ctid" + std::to_string(i);
                        if (ImGui::Button(lbl.c_str(), ImVec2(0.0f, 30.0f))) {
                            cheats.selected_tid_idx = i;
                            cheats.Refresh(st.user_dir);
                        }
                        if (selected) ImGui::PopStyleColor(2);
                    }
                    ImGui::Spacing();

                    const std::string cur_tid = cheats.SelectedTid();
                    const bool matches_dump = (sfo.eboot_found && sfo.title_id == cur_tid);
                    int enabled_cnt = 0;
                    for (const auto& r : cheats.rows) if (r.enabled) ++enabled_cnt;
                    ImGui::TextColored(matches_dump ? ImVec4(0.58f, 0.86f, 0.64f, 0.96f)
                                                    : ImVec4(0.75f, 0.76f, 0.80f, 0.92f),
                                       "%s  ·  %d / %zu Enabled%s",
                                       cur_tid.c_str(), enabled_cnt, cheats.rows.size(),
                                       matches_dump ? "  (Active Game Dump)" : "  (Saved per Title ID)");
                    ImGui::Spacing();

                    if (ImGui::Button("Enable All##Cheats")) {
                        std::vector<bool> prev(cheats.rows.size());
                        for (size_t i = 0; i < cheats.rows.size(); ++i) {
                            prev[i] = cheats.rows[i].enabled;
                            cheats.rows[i].enabled = true;
                        }
                        if (!cheats.Save()) {
                            for (size_t i = 0; i < cheats.rows.size(); ++i) cheats.rows[i].enabled = prev[i];
                            cheat_status = "Failed to save cheat state to " + cheats.state_file.string();
                            cheat_status_err = true;
                        } else if (cheat_status_err) {
                            cheat_status.clear();
                            cheat_status_err = false;
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Disable All##Cheats")) {
                        std::vector<bool> prev(cheats.rows.size());
                        for (size_t i = 0; i < cheats.rows.size(); ++i) {
                            prev[i] = cheats.rows[i].enabled;
                            cheats.rows[i].enabled = false;
                        }
                        if (!cheats.Save()) {
                            for (size_t i = 0; i < cheats.rows.size(); ++i) cheats.rows[i].enabled = prev[i];
                            cheat_status = "Failed to save cheat state to " + cheats.state_file.string();
                            cheat_status_err = true;
                        } else if (cheat_status_err) {
                            cheat_status.clear();
                            cheat_status_err = false;
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Import GoldHEN (.shn / .json)...")) {
                        bool start_pick = false;
                        {
                            std::scoped_lock lock(pick.mu);
                            if (!pick.pending) {
                                pick.pending = true;
                                pick.target = 4;
                                start_pick = true;
                            }
                        }
                        if (start_pick) {
                            static const SDL_DialogFileFilter ch_flt[] = {{"GoldHEN Cheats", "shn;json"}};
                            SDL_ShowOpenFileDialog(OnFolderPicked, &pick, window, ch_flt, 1,
                                                   cheats.cheats_dir.string().c_str(), false);
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Open Cheats Folder")) {
                        OpenFolderInExplorer(cheats.cheats_dir);
                    }

                    if (!cheat_status.empty()) {
                        ImGui::Spacing();
                        ImGui::TextColored(cheat_status_err ? ImVec4(0.95f, 0.45f, 0.45f, 1.0f)
                                                            : ImVec4(0.58f, 0.86f, 0.64f, 1.0f),
                                           "%s", cheat_status.c_str());
                    }

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();

                    ImGui::BeginChild("##CheatScroll", ImVec2(0, 0), false);
                    for (size_t i = 0; i < cheats.rows.size(); ++i) {
                        auto& r = cheats.rows[i];
                        ImGui::PushID(int(i));
                        bool on = r.enabled;
                        if (ImGui::Checkbox(r.name.c_str(), &on)) {
                            const bool prev = r.enabled;
                            r.enabled = on;
                            if (!cheats.Save()) {
                                r.enabled = prev;
                                cheat_status = "Failed to save cheat state to " + cheats.state_file.string();
                                cheat_status_err = true;
                            } else if (cheat_status_err) {
                                cheat_status.clear();
                                cheat_status_err = false;
                            }
                        }
                        ImGui::SameLine();
                        if (r.is_custom) {
                            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.36f, 0.95f), "[Custom: %s]", r.source_file.c_str());
                        } else {
                            ImGui::TextDisabled("[%s Verified]", cur_tid.c_str());
                        }
                        ImGui::Indent(28.0f);
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.58f, 0.60f, 0.66f, 1.0f));
                        ImGui::TextWrapped("%s", r.description.c_str());
                        ImGui::PopStyleColor();
                        ImGui::Unindent(28.0f);
                        ImGui::Spacing();
                        ImGui::PopID();
                    }
                    ImGui::EndChild();
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            } else if (page == 6) {
                // ---- MODS MANAGER (PER TITLE ID VIRTUAL OVERLAY) ----
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.060f, 0.072f, 0.58f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
                ImGui::BeginChild("##ModsCard", ImVec2(-1.0f, -1.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                {
                    SectionHeading(font_sub, "Mods",
                                   "Per-Title-ID virtual loose-file overlay (sound, Text, Model, Ui, Movie, Binary) — original dump is never modified.");

                    // Per-Title-ID selector bar
                    for (int i = 0; i < 3; ++i) {
                        if (i > 0) ImGui::SameLine(0.0f, 8.0f);
                        const bool selected = (mods.selected_tid_idx == i);
                        const bool is_active_dump = (sfo.eboot_found && sfo.title_id == CheatUiManager::kSupportedTids[i]);
                        if (selected) {
                            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.76f, 0.22f, 0.22f, 0.88f));
                            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.26f, 0.26f, 1.0f));
                        }
                        std::string lbl = CheatUiManager::kTidLabels[i];
                        if (is_active_dump) lbl += " *";
                        lbl += "##mtid" + std::to_string(i);
                        if (ImGui::Button(lbl.c_str(), ImVec2(0.0f, 30.0f))) {
                            mods.selected_tid_idx = i;
                            mods.Refresh(st.user_dir, true);
                        }
                        if (selected) ImGui::PopStyleColor(2);
                    }
                    ImGui::Spacing();

                    const std::string cur_tid = mods.SelectedTid();
                    const bool matches_dump = (sfo.eboot_found && sfo.title_id == cur_tid);
                    int active_cnt = 0;
                    for (const auto& r : mods.rows) if (r.enabled) ++active_cnt;
                    ImGui::TextColored(matches_dump ? ImVec4(0.58f, 0.86f, 0.64f, 0.96f)
                                                    : ImVec4(0.75f, 0.76f, 0.80f, 0.92f),
                                       "%s  ·  %d / %zu Active  ·  %zu Overridden Files%s",
                                       cur_tid.c_str(), active_cnt, mods.rows.size(), mods.total_unique_files,
                                       matches_dump ? "  (Active Game Dump)" : "  (Saved per Title ID)");
                    if (mods.total_conflicts > 0) {
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.36f, 0.95f),
                                           "· %zu conflict(s) (higher row wins)", mods.total_conflicts);
                    }
                    ImGui::Spacing();

                    if (ImGui::Button("Import Mod Folder...")) {
                        bool start_pick = false;
                        {
                            std::scoped_lock lock(pick.mu);
                            if (!pick.pending) {
                                pick.pending = true;
                                pick.target = 5;
                                start_pick = true;
                            }
                        }
                        if (start_pick) {
                            std::error_code dec;
                            const std::string init_dir =
                                fs::is_directory(mods.mods_dir, dec) ? mods.mods_dir.string() : std::string();
                            SDL_ShowOpenFolderDialog(OnFolderPicked, &pick, window,
                                                     init_dir.empty() ? nullptr : init_dir.c_str(), false);
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Open Mods Folder")) {
                        std::error_code ec;
                        fs::create_directories(mods.mods_dir, ec);
                        OpenFolderInExplorer(mods.mods_dir);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Refresh##Mods")) {
                        mods.Refresh(st.user_dir);
                        mod_status = "Mod list refreshed.";
                        mod_status_err = false;
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Enable All##Mods")) {
                        std::vector<bool> prev(mods.rows.size());
                        for (size_t i = 0; i < mods.rows.size(); ++i) {
                            prev[i] = mods.rows[i].enabled;
                            mods.rows[i].enabled = true;
                        }
                        if (!mods.Save()) {
                            for (size_t i = 0; i < mods.rows.size(); ++i) mods.rows[i].enabled = prev[i];
                            mod_status = "Failed to save mod state to " + mods.state_file.string();
                            mod_status_err = true;
                        } else {
                            mods.Refresh(st.user_dir);
                            if (mod_status_err) { mod_status.clear(); mod_status_err = false; }
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Disable All##Mods")) {
                        std::vector<bool> prev(mods.rows.size());
                        for (size_t i = 0; i < mods.rows.size(); ++i) {
                            prev[i] = mods.rows[i].enabled;
                            mods.rows[i].enabled = false;
                        }
                        if (!mods.Save()) {
                            for (size_t i = 0; i < mods.rows.size(); ++i) mods.rows[i].enabled = prev[i];
                            mod_status = "Failed to save mod state to " + mods.state_file.string();
                            mod_status_err = true;
                        } else {
                            mods.Refresh(st.user_dir);
                            if (mod_status_err) { mod_status.clear(); mod_status_err = false; }
                        }
                    }

                    if (!mod_status.empty()) {
                        ImGui::Spacing();
                        ImGui::TextColored(mod_status_err ? ImVec4(0.95f, 0.45f, 0.45f, 1.0f)
                                                          : ImVec4(0.58f, 0.86f, 0.64f, 1.0f),
                                           "%s", mod_status.c_str());
                    }

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();

                    ImGui::BeginChild("##ModScroll", ImVec2(0, 0), false);
                    if (mods.rows.empty()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.72f, 0.74f, 0.79f, 1.0f));
                        ImGui::TextWrapped("No mods installed for %s yet.", cur_tid.c_str());
                        ImGui::Spacing();
                        ImGui::TextWrapped(
                            "Click 'Import Mod Folder...' or place mod folders inside:\n%s\n\n"
                            "Supported loose asset folders: sound/, Text/, Ui_eng/ (or Ui/), Model/, Motion/, "
                            "effect/, Movie/, Binary/, system/, LevelData/, Placement/.\n"
                            "Optional metadata file: mod.ini (name, author, version, description).",
                            mods.mods_dir.string().c_str());
                        ImGui::PopStyleColor();
                    } else {
                        int move_from = -1, move_to = -1;
                        if (ImGui::BeginTable("##ModsList", 2, ImGuiTableFlags_SizingStretchProp)) {
                            ImGui::TableSetupColumn("Info", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                            ImGui::TableSetupColumn("Order", ImGuiTableColumnFlags_WidthFixed, 98.0f);
                            const float cb_h = ImGui::GetFrameHeight();
                            for (size_t i = 0; i < mods.rows.size(); ++i) {
                                auto& r = mods.rows[i];
                                ImGui::TableNextRow();
                                ImGui::PushID(int(i));

                                ImGui::TableSetColumnIndex(0);
                                bool on = r.enabled;
                                if (ImGui::Checkbox(r.display_name.c_str(), &on)) {
                                    const bool prev = r.enabled;
                                    r.enabled = on;
                                    if (!mods.Save()) {
                                        r.enabled = prev;
                                        mod_status = "Failed to save mod state to " + mods.state_file.string();
                                        mod_status_err = true;
                                    } else {
                                        mods.Refresh(st.user_dir);
                                        if (mod_status_err) { mod_status.clear(); mod_status_err = false; }
                                        ImGui::PopID();
                                        break;
                                    }
                                }
                                if (!r.version.empty() || !r.author.empty()) {
                                    ImGui::SameLine();
                                    std::string meta;
                                    if (!r.version.empty()) meta += "v" + r.version;
                                    if (!r.author.empty()) {
                                        if (!meta.empty()) meta += " · ";
                                        meta += "by " + r.author;
                                    }
                                    ImGui::TextDisabled("(%s)", meta.c_str());
                                }
                                ImGui::SameLine();
                                ImGui::TextColored(r.file_count > 0 ? ImVec4(0.58f, 0.86f, 0.64f, 0.90f)
                                                                    : ImVec4(0.95f, 0.60f, 0.45f, 0.90f),
                                                   "[%zu file%s]", r.file_count, r.file_count == 1 ? "" : "s");
                                if (r.shadowed_count > 0) {
                                    ImGui::SameLine();
                                    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.36f, 0.95f),
                                                       "[%zu overridden above]", r.shadowed_count);
                                }
                                ImGui::Indent(cb_h + ImGui::GetStyle().ItemInnerSpacing.x);
                                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.58f, 0.60f, 0.66f, 1.0f));
                                ImGui::TextWrapped("%s", r.description.c_str());
                                ImGui::PopStyleColor();
                                ImGui::Unindent(cb_h + ImGui::GetStyle().ItemInnerSpacing.x);
                                ImGui::Spacing();

                                ImGui::TableSetColumnIndex(1);
                                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 0.0f));
                                ImGui::BeginDisabled(i == 0);
                                if (ImGui::Button("Up##m", ImVec2(44.0f, cb_h))) { move_from = int(i); move_to = int(i) - 1; }
                                ImGui::EndDisabled();
                                ImGui::SameLine(0.0f, 6.0f);
                                ImGui::BeginDisabled(i + 1 >= mods.rows.size());
                                if (ImGui::Button("Dn##m", ImVec2(44.0f, cb_h))) { move_from = int(i); move_to = int(i) + 1; }
                                ImGui::EndDisabled();
                                ImGui::PopStyleVar();

                                ImGui::PopID();
                            }
                            ImGui::EndTable();
                        }
                        if (move_from >= 0 && move_to >= 0 && move_to < int(mods.rows.size())) {
                            std::swap(mods.rows[size_t(move_from)], mods.rows[size_t(move_to)]);
                            if (!mods.Save()) {
                                std::swap(mods.rows[size_t(move_from)], mods.rows[size_t(move_to)]);
                                mod_status = "Failed to save mod priority order to " + mods.state_file.string();
                                mod_status_err = true;
                            } else {
                                mods.Refresh(st.user_dir);
                                if (mod_status_err) { mod_status.clear(); mod_status_err = false; }
                            }
                        }
                    }
                    ImGui::EndChild();
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            } else if (page == 7) {
                // ---- SYSTEM, PATHS & AUDIO ----
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.060f, 0.072f, 0.58f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
                ImGui::BeginChild("##SysCard", ImVec2(-1.0f, -1.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                {
                    SectionHeading(font_sub, "System, Paths & Audio",
                                   "Select your decrypted CUSA08201, CUSA08278, or CUSA08279 dump folder, or install from a PS4 .pkg.");

                    ImGui::Text("Game Dump Folder");
                    ImGui::SetNextItemWidth(-238.0f);
                    if (ImGui::InputText("##GDir", st.game_dir, sizeof(st.game_dir))) {
                        sfo = InspectGameDir(st.game_dir);
                        ReloadArtwork(st.game_dir);
                        if (sfo.eboot_found) {
                            cheats.SelectByTitleId(sfo.title_id);
                            mods.SelectByTitleId(sfo.title_id);
                        }
                        cheats.Refresh(st.user_dir);
                        mods.Refresh(st.user_dir);
                    }
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        std::string nd = NormalizeDirPath(st.game_dir);
                        std::snprintf(st.game_dir, sizeof(st.game_dir), "%s", nd.c_str());
                        sfo = InspectGameDir(st.game_dir);
                        if (sfo.eboot_found) mods.SelectByTitleId(sfo.title_id);
                        mods.Refresh(st.user_dir, true);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Browse...##G", ImVec2(102.0f, 0.0f))) {
                        bool start_pick = false;
                        {
                            std::scoped_lock lock(pick.mu);
                            if (!pick.pending) {
                                pick.pending = true;
                                pick.target = 0;
                                start_pick = true;
                            }
                        }
                        if (start_pick) {
                            SDL_ShowOpenFolderDialog(OnFolderPicked, &pick, window, st.game_dir, false);
                        }
                    }
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.79f, 0.21f, 0.20f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.89f, 0.26f, 0.25f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.66f, 0.16f, 0.16f, 1.0f));
                    if (ImGui::Button("Install PKG...##Sys", ImVec2(120.0f, 0.0f))) {
                        OpenPkgPicker();
                    }
                    ImGui::PopStyleColor(3);

                    ImGui::Spacing();
                    ImGui::Text("Saves & Shader Cache Folder");
                    ImGui::SetNextItemWidth(-112.0f);
                    if (ImGui::InputText("##UDir", st.user_dir, sizeof(st.user_dir))) {
                        cheats.Refresh(st.user_dir);
                        mods.Refresh(st.user_dir);
                    }
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        std::string nd = NormalizeDirPath(st.user_dir);
                        std::snprintf(st.user_dir, sizeof(st.user_dir), "%s", nd.c_str());
                        cheats.Refresh(st.user_dir);
                        mods.Refresh(st.user_dir, true);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Browse...##U", ImVec2(102.0f, 0.0f))) {
                        bool start_pick = false;
                        {
                            std::scoped_lock lock(pick.mu);
                            if (!pick.pending) {
                                pick.pending = true;
                                pick.target = 1;
                                start_pick = true;
                            }
                        }
                        if (start_pick) {
                            SDL_ShowOpenFolderDialog(OnFolderPicked, &pick, window, st.user_dir, false);
                        }
                    }

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();

                    if (ImGui::BeginTable("##SysForm", 2, ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("L", ImGuiTableColumnFlags_WidthStretch, 0.44f);
                        ImGui::TableSetupColumn("R", ImGuiTableColumnFlags_WidthStretch, 0.56f);

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); FormRowLabel("Player Name");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::InputText("##PName", st.user_name, sizeof(st.user_name));

                        ImGui::EndTable();
                    }

                    ImGui::Spacing();
                    ImGui::Checkbox("Enable Audio Output (WASAPI / PulseAudio)", &st.audio_enabled);
                    ImGui::Checkbox("Save Performance & Debug Logs", &st.save_log);
                    ImGui::Checkbox("Skip CPU Feature Check (BB_SKIP_CPU_CHECK)", &st.skip_cpu_check);

                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    if (ImGui::Button("Open Logs Folder")) {
                        fs::path uroot = st.user_dir[0] ? fs::path(st.user_dir) : (ExeDir() / "user");
                        OpenFolderInExplorer(uroot / "log");
                    }
                    ImGui::SameLine(0.0f, 10.0f);
                    if (ImGui::Button("Copy System Info")) {
                        const std::string info = BuildSystemInfoText(st, gpu, sfo);
                        if (SDL_SetClipboardText(info.c_str())) {
                            status_msg = "System info copied to clipboard!";
                            status_is_error = false;
                        } else {
                            status_msg = "Failed to copy system info to clipboard.";
                            status_is_error = true;
                        }
                    }
                    ImGui::SameLine(0.0f, 10.0f);
                    if (ImGui::Button("Reset All Settings to Default")) {
                        st.LoadDefaults(cfg);
                        sfo = InspectGameDir(st.game_dir);
                        ReloadArtwork(st.game_dir);
                        status_msg = "Defaults restored.";
                        status_is_error = false;
                    }
                    if (!status_msg.empty()) {
                        ImGui::Spacing();
                        ImGui::TextColored(status_is_error ? ImVec4(0.95f, 0.45f, 0.45f, 1.0f)
                                                           : ImVec4(0.58f, 0.86f, 0.64f, 1.0f),
                                           "%s", status_msg.c_str());
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            } else {
                // ---- ABOUT & UPDATES ----
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.060f, 0.072f, 0.58f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
                ImGui::BeginChild("##AboutCard", ImVec2(-1.0f, -1.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
                {
                    SectionHeading(font_sub, "About & Updates",
                                   "gintamarecomp  -  Gintama Rumble native PC port");

                    // Minimalist Author & Repo Card with crimson left accent (word-wrapped for narrow windows)
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.078f, 0.086f, 0.114f, 0.92f));
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 14.0f));
                    ImGui::BeginChild("##AuthorBox", ImVec2(-1.0f, 0.0f),
                                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding |
                                          ImGuiChildFlags_AutoResizeY,
                                      ImGuiWindowFlags_NoScrollbar);
                    {
                        ImVec2 bp0 = ImGui::GetWindowPos();
                        ImVec2 bsz = ImGui::GetWindowSize();
                        ImGui::GetWindowDrawList()->AddRectFilled(
                            ImVec2(bp0.x, bp0.y + 6.0f), ImVec2(bp0.x + 4.0f, bp0.y + bsz.y - 6.0f),
                            IM_COL32(201, 56, 56, 255), 2.0f);

                        ImGui::TextColored(ImVec4(0.97f, 0.96f, 0.95f, 1.0f),
                                           "Created & Maintained by Kage46 (kagefortysix)");
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.72f, 0.74f, 0.79f, 0.95f));
                        ImGui::TextWrapped("Version %s   ·   GNU GPL v2.0-or-later   ·   CUSA08201 / CUSA08278 / CUSA08279",
                                           kAppVersion);
                        ImGui::PopStyleColor();
                        ImGui::TextDisabled("github.com/kagefortysix/gintamarecomp");
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor();

                    ImGui::Spacing();
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.79f, 0.21f, 0.20f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.89f, 0.26f, 0.25f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.66f, 0.16f, 0.16f, 1.0f));
                    if (ImGui::Button("Open GitHub Repository", ImVec2(196.0f, 34.0f))) {
                        SDL_OpenURL(kRepoUrl);
                    }
                    ImGui::PopStyleColor(3);
                    ImGui::SameLine(0.0f, 10.0f);
                    if (ImGui::Button("Full Upstream Credits", ImVec2(176.0f, 34.0f))) {
                        fs::path credits_file = ExeDir() / "CREDITS.md";
                        std::error_code ec;
                        if (!fs::is_regular_file(credits_file, ec)) credits_file = fs::current_path(ec) / "CREDITS.md";
                        if (fs::is_regular_file(credits_file, ec)) {
                            fs::path abs_c = fs::weakly_canonical(credits_file, ec);
                            std::string p = (ec ? credits_file : abs_c).generic_string();
#ifdef _WIN32
                            std::string uri = "file:///" + p;
#else
                            std::string uri = "file://" + p;
#endif
                            SDL_OpenURL(uri.c_str());
                        } else {
                            SDL_OpenURL("https://github.com/kagefortysix/gintamarecomp/blob/main/CREDITS.md");
                        }
                    }
                    ImGui::SameLine(0.0f, 10.0f);
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.34f, 0.40f, 0.90f, 0.92f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.42f, 0.48f, 0.98f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.28f, 0.33f, 0.78f, 1.0f));
                    if (ImGui::Button("Join Discord", ImVec2(126.0f, 34.0f))) {
                        SDL_OpenURL(kDiscordUrl);
                    }
                    ImGui::PopStyleColor(3);

                    ImGui::Spacing();
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextColored(ImVec4(0.90f, 0.34f, 0.34f, 1.0f), "SOFTWARE UPDATES");
                    ImGui::Spacing();

                    UpdateChecker::State ustate;
                    std::string umsg, utag, uurl;
                    {
                        std::scoped_lock lock(updater.mu);
                        ustate = updater.state;
                        umsg = updater.message;
                        utag = updater.latest_tag;
                        uurl = updater.release_url;
                    }

                    ImGui::Text("Current Version:  %s", kAppVersion);
                    if (ustate == UpdateChecker::State::Idle) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.58f, 0.60f, 0.66f, 1.0f));
                        ImGui::TextWrapped("Click below to check GitHub Releases for a newer build.");
                        ImGui::PopStyleColor();
                    } else if (ustate == UpdateChecker::State::Checking) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.82f, 0.94f, 1.0f));
                        ImGui::TextWrapped("%s", umsg.c_str());
                        ImGui::PopStyleColor();
                    } else if (ustate == UpdateChecker::State::UpdateAvailable) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.80f, 0.35f, 1.0f));
                        ImGui::TextWrapped("%s", umsg.c_str());
                        ImGui::PopStyleColor();
                    } else if (ustate == UpdateChecker::State::UpToDate) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.88f, 0.62f, 1.0f));
                        ImGui::TextWrapped("%s", umsg.c_str());
                        ImGui::PopStyleColor();
                    } else if (ustate == UpdateChecker::State::NoReleases) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.78f, 0.80f, 0.85f, 1.0f));
                        ImGui::TextWrapped("%s", umsg.c_str());
                        ImGui::PopStyleColor();
                    } else {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.45f, 1.0f));
                        ImGui::TextWrapped("%s", umsg.c_str());
                        ImGui::PopStyleColor();
                    }

                    ImGui::Spacing();
                    ImGui::BeginDisabled(ustate == UpdateChecker::State::Checking);
                    if (ImGui::Button(ustate == UpdateChecker::State::Checking ? "Checking..." : "Check for Updates",
                                      ImVec2(175.0f, 34.0f))) {
                        updater.StartCheck();
                    }
                    ImGui::EndDisabled();

                    if (ustate == UpdateChecker::State::UpdateAvailable) {
                        ImGui::SameLine(0.0f, 10.0f);
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.56f, 0.32f, 1.0f));
                        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.66f, 0.39f, 1.0f));
                        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.18f, 0.46f, 0.26f, 1.0f));
                        std::string dl_lbl = "Download Update (" + utag + ")";
                        if (ImGui::Button(dl_lbl.c_str(), ImVec2(205.0f, 34.0f))) {
                            SDL_OpenURL(uurl.c_str());
                        }
                        ImGui::PopStyleColor(3);
                    } else {
                        ImGui::SameLine(0.0f, 10.0f);
                        if (ImGui::Button("Open Releases Page", ImVec2(175.0f, 34.0f))) {
                            SDL_OpenURL(kReleasesUrl);
                        }
                    }

                    ImGui::Spacing();
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextDisabled("Upstream & Open-Source Projects");
                    ImGui::TextWrapped("Built on bbport (bloodborne_pc), shadPS4, FSR-Vulkan, AMD FidelityFX SDK, "
                                       "Dear ImGui, SDL3, FFmpeg, LibAtrac9, Sirit, Zydis & more. See GitHub / CREDITS.md "
                                       "for the full list of upstream contributors and licenses.");
                    ImGui::Spacing();
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.56f, 0.58f, 0.64f, 1.0f));
                    ImGui::TextWrapped("Gintama Rumble / Gintama Ranbu (c) Tamsoft / Bandai Namco Entertainment / Hideaki Sorachi. "
                                       "Independent non-commercial fan project; no copyrighted assets or keys included.");
                    ImGui::PopStyleColor();
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        // ---- PS4 PKG INSTALLER MODAL ----
        if (pkg_ui.open_popup_req) {
            ImGui::OpenPopup("Install PS4 Package (.pkg)##PkgModal");
            pkg_ui.open_popup_req = false;
        }
        ImGui::SetNextWindowSize(ImVec2(600.0f, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowPos(ImVec2(float(ww) * 0.5f, float(wh) * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 22.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.068f, 0.073f, 0.088f, 0.98f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.86f, 0.84f, 0.78f, 0.22f));
        const bool pkg_modal_open = ImGui::BeginPopupModal(
            "Install PS4 Package (.pkg)##PkgModal", nullptr,
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        if (pkg_modal_open) {
            // Subtle top hanko-vermilion accent bar matching launcher chrome
            {
                ImVec2 wp = ImGui::GetWindowPos();
                ImVec2 ws = ImGui::GetWindowSize();
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(wp.x + 1.0f, wp.y + 1.0f), ImVec2(wp.x + ws.x - 1.0f, wp.y + 4.0f),
                    IM_COL32(204, 56, 54, 240), 10.0f, ImDrawFlags_RoundCornersTop);
            }

            bool is_running = false;
            bool is_finished = false;
            bool is_succeeded = false;
            std::string run_err;
            {
                std::scoped_lock lock(pkg_ui.res_mu);
                is_running = pkg_ui.running;
                is_finished = pkg_ui.finished;
                is_succeeded = pkg_ui.succeeded;
                run_err = pkg_ui.error_msg;
            }

            // Header row: Title + right-aligned package category pill
            {
                const float header_y = ImGui::GetCursorScreenPos().y;
                if (font_sub) ImGui::PushFont(font_sub);
                ImGui::TextColored(ImVec4(0.96f, 0.95f, 0.93f, 1.0f), "Install PS4 Package");
                if (font_sub) ImGui::PopFont();
                const float title_h = ImGui::GetItemRectSize().y;

                if (pkg_ui.info.valid) {
                    const bool is_patch = (pkg_ui.info.category == "gp");
                    const bool is_dlc = (pkg_ui.info.category == "ac");
                    const char* badge = is_patch ? "UPDATE PATCH" : (is_dlc ? "DLC / ADD-ON" : "BASE GAME");
                    const ImU32 badge_bg = is_patch ? IM_COL32(46, 132, 78, 75)
                                         : is_dlc   ? IM_COL32(72, 118, 184, 75)
                                                    : IM_COL32(204, 56, 54, 72);
                    const ImU32 badge_bd = is_patch ? IM_COL32(95, 214, 138, 150)
                                         : is_dlc   ? IM_COL32(130, 178, 242, 150)
                                                    : IM_COL32(236, 98, 92, 160);
                    const ImU32 badge_fg = is_patch ? IM_COL32(148, 235, 174, 255)
                                         : is_dlc   ? IM_COL32(174, 214, 250, 255)
                                                    : IM_COL32(250, 164, 158, 255);
                    ImVec2 bts = ImGui::CalcTextSize(badge);
                    const float pw = bts.x + 20.0f;
                    const float ph = bts.y + 8.0f;
                    const float right_x = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
                    ImVec2 bp0(right_x - pw, header_y + std::max(0.0f, (title_h - ph) * 0.5f));
                    ImVec2 bp1(bp0.x + pw, bp0.y + ph);
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    dl->AddRectFilled(bp0, bp1, badge_bg, 12.0f);
                    dl->AddRect(bp0, bp1, badge_bd, 12.0f);
                    dl->AddText(ImVec2(bp0.x + 10.0f, bp0.y + 4.0f), badge_fg, badge);
                }

                const std::string fname = pkg_ui.pkg_path.filename().string();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.62f, 0.64f, 0.70f, 1.0f));
                ImGui::TextWrapped("%s  ·  %s", fname.c_str(), FormatSize(pkg_ui.info.pkg_size).c_str());
                ImGui::PopStyleColor();
            }

            ImGui::Spacing();

            if (!pkg_ui.info.valid) {
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.22f, 0.08f, 0.09f, 0.72f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 12.0f));
                ImGui::BeginChild("##PkgErrBox", ImVec2(-1.0f, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                      ImGuiChildFlags_AlwaysUseWindowPadding,
                                  ImGuiWindowFlags_NoScrollbar);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.56f, 0.54f, 1.0f));
                ImGui::TextWrapped("Invalid PS4 package: %s",
                                   pkg_ui.inspect_err.empty() ? "Unrecognized file format." : pkg_ui.inspect_err.c_str());
                ImGui::PopStyleColor();
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            } else {
                const char* region_lbl = (pkg_ui.info.title_id == "CUSA08201")   ? "Japan · AV Edition"
                                         : (pkg_ui.info.title_id == "CUSA08278") ? "Asia · English"
                                         : (pkg_ui.info.title_id == "CUSA08279") ? "Asia · Chinese / Korean"
                                                                                 : "PS4 Title";
                const bool known_gintama = (pkg_ui.info.title_id == "CUSA08201" ||
                                            pkg_ui.info.title_id == "CUSA08278" ||
                                            pkg_ui.info.title_id == "CUSA08279");

                // Sleek left-accent game info card matching About / GPU cards
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.095f, 0.102f, 0.126f, 0.96f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 14.0f));
                ImGui::BeginChild("##PkgInfoBox", ImVec2(-1.0f, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                      ImGuiChildFlags_AlwaysUseWindowPadding,
                                  ImGuiWindowFlags_NoScrollbar);
                {
                    ImVec2 bp0 = ImGui::GetWindowPos();
                    ImVec2 bsz = ImGui::GetWindowSize();
                    ImU32 accent = (pkg_ui.info.category == "gp") ? IM_COL32(78, 194, 120, 255)
                                                                  : IM_COL32(204, 56, 54, 255);
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        ImVec2(bp0.x, bp0.y + 6.0f), ImVec2(bp0.x + 4.0f, bp0.y + bsz.y - 6.0f), accent, 2.0f);

                    const std::string display_title = pkg_ui.info.title.empty() ? "Gintama Rumble" : pkg_ui.info.title;
                    ImGui::TextColored(ImVec4(0.97f, 0.96f, 0.94f, 1.0f), "%s", display_title.c_str());

                    const std::string ver_str = pkg_ui.info.app_ver.empty() ? "01.00" : pkg_ui.info.app_ver;
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.76f, 0.78f, 0.84f, 0.96f));
                    ImGui::Text("%s  ·  v%s  ·  %s",
                                pkg_ui.info.title_id.empty() ? "-" : pkg_ui.info.title_id.c_str(),
                                ver_str.c_str(), region_lbl);
                    ImGui::PopStyleColor();

                    if (!pkg_ui.info.content_id.empty()) {
                        ImGui::TextDisabled("Content ID: %s", pkg_ui.info.content_id.c_str());
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();

                ImGui::Spacing();
                if (!pkg_ui.info.is_fpkg) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.46f, 0.46f, 1.0f));
                    ImGui::TextWrapped("This PKG is not a standard zero-passcode fPKG (encrypted retail PKG or custom "
                                       "passcode). Only decrypted dumps or zero-passcode fPKGs are supported.");
                    ImGui::PopStyleColor();
                } else {
                    if (!known_gintama && !pkg_ui.info.title_id.empty()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.78f, 0.36f, 1.0f));
                        ImGui::TextWrapped("Warning: %s is not a recognized Gintama Rumble Title ID "
                                           "(CUSA08201 / CUSA08278 / CUSA08279).",
                                           pkg_ui.info.title_id.c_str());
                        ImGui::PopStyleColor();
                        ImGui::Spacing();
                    }

                    ImGui::TextDisabled("INSTALL DESTINATION");
                    ImGui::BeginDisabled(is_running);
                    ImGui::SetNextItemWidth(-114.0f);
                    ImGui::InputText("##PkgDest", pkg_ui.dest_dir, sizeof(pkg_ui.dest_dir));
                    ImGui::SameLine(0.0f, 8.0f);
                    if (ImGui::Button("Browse...##PkgDestBtn", ImVec2(106.0f, 0.0f))) {
                        bool start_pick = false;
                        {
                            std::scoped_lock lock(pick.mu);
                            if (!pick.pending) {
                                pick.pending = true;
                                pick.target = 7;
                                start_pick = true;
                            }
                        }
                        if (start_pick) {
                            SDL_ShowOpenFolderDialog(OnFolderPicked, &pick, window,
                                                     pkg_ui.dest_dir[0] ? pkg_ui.dest_dir : nullptr, false);
                        }
                    }
                    ImGui::EndDisabled();

                    if (pkg_ui.info.category == "gp" && !is_running && !is_finished) {
                        if (pkg_ui.cached_dest_checked != pkg_ui.dest_dir) {
                            pkg_ui.cached_dest_checked = pkg_ui.dest_dir;
                            pkg_ui.cached_dst_sfo = InspectGameDir(pkg_ui.dest_dir);
                        }
                        if (pkg_ui.cached_dst_sfo.eboot_found &&
                            pkg_ui.cached_dst_sfo.title_id == pkg_ui.info.title_id) {
                            ImGui::TextColored(ImVec4(0.55f, 0.88f, 0.62f, 1.0f),
                                               "Matches existing %s folder - update files will be merged into it.",
                                               pkg_ui.info.title_id.c_str());
                        } else {
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.78f, 0.36f, 1.0f));
                            ImGui::TextWrapped("Update Patch: select your existing %s base game folder so the "
                                               "patch merges cleanly.",
                                               pkg_ui.info.title_id.c_str());
                            ImGui::PopStyleColor();
                        }
                    }
                }
            }

            if (is_running && pkg_ui.progress) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                const uint64_t done = pkg_ui.progress->done_bytes.load();
                const uint64_t total = pkg_ui.progress->total_bytes.load();
                const uint32_t fdone = pkg_ui.progress->files_done.load();
                const uint32_t ftotal = pkg_ui.progress->files_total.load();
                float frac = (total > 0) ? float(double(done) / double(total)) : 0.0f;
                if (frac > 1.0f) frac = 1.0f;

                char overlay[128];
                if (total > 0) {
                    std::snprintf(overlay, sizeof(overlay), "%.1f%%   ·   %s / %s", frac * 100.0f,
                                  FormatSize(done).c_str(), FormatSize(total).c_str());
                } else {
                    std::snprintf(overlay, sizeof(overlay), "Scanning package filesystem...");
                }
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.80f, 0.23f, 0.22f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.11f, 0.12f, 0.15f, 1.0f));
                ImGui::ProgressBar(frac, ImVec2(-1.0f, 24.0f), overlay);
                ImGui::PopStyleColor(2);

                std::string cur = pkg_ui.progress->CurrentFile();
                if (ftotal > 0) {
                    ImGui::TextDisabled("Files %u / %u   ·   %s", fdone, ftotal, cur.c_str());
                } else if (!cur.empty()) {
                    ImGui::TextDisabled("%s", cur.c_str());
                }
            } else if (is_finished) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                if (is_succeeded) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.88f, 0.62f, 1.0f));
                    if (pkg_ui.config_saved) {
                        ImGui::TextWrapped("Installation complete! Game Dump Folder has been updated and saved to gintama.ini.");
                    } else {
                        ImGui::TextWrapped("Installation complete! Game Dump Folder has been updated.");
                    }
                    ImGui::PopStyleColor();
                    if (!pkg_ui.config_saved && pkg_ui.post_processed) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.78f, 0.36f, 1.0f));
                        ImGui::TextWrapped("Warning: could not save gintama.ini. Check write permissions or click Save.");
                        ImGui::PopStyleColor();
                    }
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.46f, 0.46f, 1.0f));
                    ImGui::TextWrapped("Installation stopped: %s",
                                       run_err.empty() ? "Unknown error." : run_err.c_str());
                    ImGui::PopStyleColor();
                }
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Right-aligned footer buttons
            const float avail_w = ImGui::GetContentRegionAvail().x;
            if (is_running) {
                const float btn_w = 126.0f;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, avail_w - btn_w));
                const bool cancelling = pkg_ui.progress && pkg_ui.progress->cancel_requested.load();
                ImGui::BeginDisabled(cancelling);
                if (ImGui::Button(cancelling ? "Cancelling..." : "Cancel", ImVec2(btn_w, 34.0f))) {
                    if (pkg_ui.progress) pkg_ui.progress->cancel_requested.store(true);
                }
                ImGui::EndDisabled();
            } else if (is_finished && is_succeeded) {
                const float another_w = 216.0f;
                const float done_w = 112.0f;
                const float gap = 10.0f;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, avail_w - another_w - gap - done_w));
                if (ImGui::Button("Install Patch / Another PKG...", ImVec2(another_w, 34.0f))) {
                    ImGui::CloseCurrentPopup();
                    OpenPkgPicker();
                }
                ImGui::SameLine(0.0f, gap);
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.56f, 0.32f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.66f, 0.39f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.18f, 0.46f, 0.26f, 1.0f));
                if (ImGui::Button("Done", ImVec2(done_w, 34.0f))) {
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopStyleColor(3);
            } else {
                const float close_w = 104.0f;
                const float install_w = 148.0f;
                const float gap = 10.0f;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, avail_w - close_w - gap - install_w));
                if (ImGui::Button("Close", ImVec2(close_w, 34.0f))) {
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine(0.0f, gap);
                const bool can_install = pkg_ui.info.valid && pkg_ui.info.is_fpkg && pkg_ui.dest_dir[0] != '\0';
                ImGui::BeginDisabled(!can_install);
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.79f, 0.21f, 0.20f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.89f, 0.26f, 0.25f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.66f, 0.16f, 0.16f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 0.62f, 0.58f, 0.35f));
                const char* install_lbl = (pkg_ui.info.category == "gp") ? "Install Patch" : "Install Game";
                if (ImGui::Button(install_lbl, ImVec2(install_w, 34.0f))) {
                    if (pkg_ui.worker.joinable()) pkg_ui.worker.join();
                    auto prog = std::make_shared<Ps4PkgProgress>();
                    fs::path src_pkg = pkg_ui.pkg_path;
                    fs::path dst_dir = fs::path(pkg_ui.dest_dir);
                    {
                        std::scoped_lock lock(pkg_ui.res_mu);
                        pkg_ui.progress = prog;
                        pkg_ui.running = true;
                        pkg_ui.finished = false;
                        pkg_ui.succeeded = false;
                        pkg_ui.post_processed = false;
                        pkg_ui.config_saved = false;
                        pkg_ui.completed_dest = dst_dir.string();
                        pkg_ui.error_msg.clear();
                    }
                    pkg_ui.worker = std::thread([&pkg_ui, src_pkg, dst_dir, prog]() {
                        std::string err;
                        bool ok = false;
                        try {
                            ok = InstallPs4Pkg(src_pkg, dst_dir, *prog, err);
                        } catch (const std::exception& ex) {
                            ok = false;
                            err = std::string("Installer error: ") + ex.what();
                        } catch (...) {
                            ok = false;
                            err = "Unexpected installer error.";
                        }
                        std::scoped_lock lock(pkg_ui.res_mu);
                        pkg_ui.succeeded = ok;
                        pkg_ui.error_msg = err;
                        pkg_ui.finished = true;
                        pkg_ui.running = false;
                    });
                }
                ImGui::PopStyleColor(4);
                ImGui::EndDisabled();
            }
            ImGui::EndPopup();
        }

        ImGui::End();

        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 12, 12, 15, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }

    pkg_ui.StopAndJoin();
    trophies.ClearTextures();
    tex_hero.Destroy();
    tex_alt.Destroy();
    tex_icon.Destroy();
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    return launch_play ? 1 : 0;
}
