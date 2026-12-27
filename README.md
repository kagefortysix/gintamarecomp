<div align="center">

# gintamarecomp

**Native PC (x64) Compatibility Runtime for *Gintama Rumble / Gintama Ranbu (銀魂乱舞)***

[![Release](https://img.shields.io/github/v/release/kagefortysix/gintamarecomp?style=for-the-badge&color=007ec6)](https://github.com/kagefortysix/gintamarecomp/releases/latest)
[![License](https://img.shields.io/github/license/kagefortysix/gintamarecomp?style=for-the-badge&color=e05d44)](LICENSE)
[![Downloads](https://img.shields.io/github/downloads/kagefortysix/gintamarecomp/total?style=for-the-badge&color=4c1)](https://github.com/kagefortysix/gintamarecomp/releases)
[![Discord](https://img.shields.io/badge/Discord-Join%20Server-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/DdMftXyfhT)

</div>

Built on top of **[bbport](https://github.com/deadinside28/bloodborne_pc)**, targeting **Windows x64** and **Linux x64**.

> **Legal Notice:** This repository contains **zero** copyrighted game assets, executables, PRX modules, encryption keys, or PlayStation firmware files. You must supply your own legally dumped, decrypted copy of **Gintama Rumble**.

| Pre-Launch UI | In-Game Battle |
| :---: | :---: |
| <img src="docs/screenshots/launcher.jpg" alt="Pre-Launch UI" height="230" /> | <img src="docs/screenshots/gameplay.jpg" alt="In-Game Battle" height="230" /> |

---

## Supported Releases & Test Status

### Game Versions

All three Title IDs have been **tested on Windows x64** across boot, menus, 3D battle gameplay, audio, saves, trophies, live button prompts, FSR 3.1 upscaling, live blur toggles, and the in-game overlay:

| Title ID | Region | Status | Notes |
|---|---|---|---|
| `CUSA08201` | Japan (*銀魂乱舞 AV EDITION*) | Playable (Tested) | JP font prompts & AV Edition verified |
| `CUSA08278` | Asia (English) | Playable (Tested) | English subtitles, 60+ FPS & Xbox/KB&M prompts |
| `CUSA08279` | Asia (Chinese / English / Korean) | Playable (Tested) | Multi-language Asia build verified |

### Platform Status

| Platform | Status | Notes |
|---|---|---|
| **Windows x64** | **Tested & Verified** | Tested on AMD Radeon RX 5700 XT across all 3 Title IDs. |
| **Linux x64** | **Untested (CI Build)** | Compiles and packages cleanly via GitHub Actions (GCC 14), currently untested. Reports & feedback are welcome on [Discord](https://discord.gg/DdMftXyfhT)! |

---

## Key Features

* **Native x86-64 Execution:** Runs the original x86-64 `eboot.bin` alongside `libc.prx` and `libSceFios2.prx` directly on your PC CPU without CPU emulation overhead.
* **Vulkan Renderer, Upscaling & Post-Process Controls:**
  * Translates PS4 GNM/GNMX commands and AMD GCN shaders to Vulkan SPIR-V with persistent shader/pipeline caching.
  * Real **AMD FSR 3.1 (Temporal Upscaling)** using Gintama's live 3D camera motion vectors and depth buffer (with read-only depth proxy sampling for full battle performance), plus **FSR 1.0**, **FSR 4**, **NVIDIA DLSS**, **Frame Generation**, **RCAS Sharpening**, and **AMD Anti-Lag 2 / NVIDIA Reflex**.
  * Live **Skill / DoF Blur** (bypasses Awakening, Finisher & cutscene Bokeh DoF + radial blur without affecting bloom) and **Motion Blur** toggles — switchable on the fly without restarting.
  * Windowed / Borderless Fullscreen with automatic display work-area clamping.
* **Pre-Launch UI (`SDL3 + Dear ImGui`) & Synced In-Game Overlay:**
  * Opens automatically when running `gintama.exe` / `gintama` (skip directly to gameplay with `--play`).
  * **Launcher Tabs:** **Home** (live `param.sfo` & dump artwork), **Display** (detected GPU strip, resolution `720p`–`4K`, FPS cap, upscaling & blur toggles), **Controls** (24-input remapping, **Gintama Musou** & **Mouse + WASD** presets, SDL3 gamepad & deadzone), **Saves** (atomic backup/restore/import), **Trophies** (all 50 Gintama Rumble trophies with icons extracted from `trophy00.trp` + optional `TROP.XML` import), **System** (folder pickers, audio & advanced flags), and **About** (built-in GitHub **Check for Updates**).
  * **In-Game Overlay:** Press **`Insert`** (Keyboard), **hold `Select` (~0.8s)**, or press **Home / Guide** (Gamepad) to tweak graphics, FPS cap, blur toggles, and prompts live — 2-way synced with `gintama.ini`.
* **Live Button Prompt Replacement:**
  * Dynamically locates Gintama Rumble's Tamsoft font atlases (`system/fontnew/<lang>/fontBinary_ps4_*.bin` & `fontImage_ps4_*.gnf`) to switch in-game icons between **Auto**, **PlayStation**, **Xbox**, and **Keyboard & Mouse**.
* **Runtime Extensions & Audio:**
  * Persistent worker pool for `libSceUlt` (`src/runtime_ult.c`), PS4 `EventFlag` & Neo/ASAN queries (`src/runtime_kernel.c`), `libSceNgs2` + 7.1→2.0 stereo downmix & balanced pad speaker audio (`src/runtime_ngs2.c`, `src/runtime_audio.c`), and offline PSN/trophy/dialog stubs (`src/runtime_gintama_stubs.c`).

---

## System Requirements

* **OS:** Windows 10 / 11 (64-bit) — *portable ZIP, no Python or Visual C++ installation required* (Linux x64 requires `python3` and system Vulkan/FFmpeg packages).
* **CPU:** 64-bit x86-64 processor supporting **AVX, BMI1, MOVBE, LZCNT, POPCNT, and SSE4.2** (Intel 4th Gen Haswell / 2013+ or AMD Ryzen / Jaguar+).
* **GPU:** **Vulkan 1.3+** capable GPU with up-to-date drivers (AMD / NVIDIA / Intel).
* **RAM:** 8 GB minimum (16 GB recommended).
* **Game Files:** Decrypted PS4 dump of *Gintama Rumble* (`CUSA08201`, `CUSA08278`, or `CUSA08279`).

---

## Quick Start

1. Download the latest release from **[GitHub Releases](https://github.com/kagefortysix/gintamarecomp/releases/latest)** (`gintamarecomp-win64-*.zip` for Windows or `gintamarecomp-linux-x64-*.tar.gz` for Linux) and extract it.
2. Run `gintama.exe` (Windows) or `./run_gintama.sh` (Linux) to open the Pre-Launch UI.
3. Open the **System** tab, select your decrypted Gintama Rumble dump folder (containing `eboot.bin`), then click **PLAY**.

---

## Building from Source

### Clone with Submodules

```bash
git clone --recursive https://github.com/kagefortysix/gintamarecomp.git
cd gintamarecomp
```

### Windows x64 (MSYS2 CLANG64)

Prerequisites in **MSYS2 CLANG64**: `clang`, `cmake`, `ninja`, `pkg-config`, `glslang`, `vulkan-loader`, `vulkan-headers`, `vulkan-memory-allocator`, `sdl3`, `ffmpeg`, `fmt`, `boost`, `zydis`, `robin-map`, `xxhash`, `openssl`, `python`.

```powershell
$env:PATH = "C:\msys64\clang64\bin;C:\msys64\usr\bin;" + $env:PATH

# Apply FSR-Vulkan submodule patches once
Get-ChildItem gpu\patches\fsr-vulkan\*.patch | Sort-Object Name | ForEach-Object {
    git -C gpu\third_party\fsr-vulkan apply $_.FullName
}

cmake -S gpu -B out\win-build -G Ninja `
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ `
    -DCMAKE_BUILD_TYPE=Release -DBB_LTO=OFF -DBB_NET=OFF
ninja -C out\win-build gintama
```

Run the launcher:

```powershell
powershell -ExecutionPolicy Bypass -File .\run_gintama.ps1
# Or launch directly into the game (skipping launcher UI):
powershell -ExecutionPolicy Bypass -File .\run_gintama.ps1 -Play -GameDir "D:\ps4\gintama"
```

Package a portable Windows ZIP locally:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\package_release.ps1 -Version "v0.1.1"
```

### Linux x64

Prerequisites: `gcc-14`/`clang`, `cmake`, `ninja`, `pkg-config`, `glslang`, `vulkan`, `sdl3`, `ffmpeg`, `fmt`, `boost`, `zydis`, `robin-map-dev`, `xxhash`, `libvulkan-memory-allocator-dev`, `x11`, `python3` (or `nix-shell shell.nix`).

```bash
bash build.sh
./run_gintama.sh /path/to/gintama_dump
# Or skip the launcher UI:
./run_gintama.sh --play /path/to/gintama_dump
```

### Manual GitHub Releases (CI)

Builds for Windows x64 and Linux x64 can be triggered manually from **GitHub Actions → Build & Release** (`.github/workflows/release.yml` uses `workflow_dispatch` only and never runs automatically on push).

---

## Credits & Acknowledgements

`gintamarecomp` is built on top of open-source PlayStation 4 recompilation, emulation, and graphics projects:

* **[bbport (deadinside28/bloodborne_pc)](https://github.com/deadinside28/bloodborne_pc)** — Primary upstream foundation (`src/` native runtime, `gpu/` Vulkan/GCN translation layer, `scripts/` preparation tooling).
* **[shadPS4](https://github.com/shadps4-emu/shadPS4)** — Video core & GCN shader recompiler heritage (`gpu/VENDOR.txt`) and NP/net components.
* **[FSR-Vulkan](https://github.com/FireBurn/FSR-Vulkan)** & **[AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK)** — FSR 1.0 (EASU/RCAS) & FSR 3/4 Vulkan upscaling.
* **[shadPS4-Bloodborne-DLSS-FSR](https://github.com/IFreemz/shadPS4-Bloodborne-DLSS-FSR)** — Optional DLSS bridge reference.
* **[Dear ImGui](https://github.com/ocornut/imgui)**, **[SDL3](https://github.com/libsdl-org/SDL)**, **[FFmpeg](https://ffmpeg.org/)**, **[LibAtrac9](https://github.com/Thealexbarney/LibAtrac9)**, **[Sirit](https://github.com/shadps4-emu/sirit)**, **[Zydis](https://github.com/zyantronic/zydis)**, and other third-party libraries.

See **[CREDITS.md](CREDITS.md)** for the full list of source repositories and references, and **[NOTICE](NOTICE)** for upstream copyright notices.

> **Disclaimer:** *Gintama Rumble / Gintama Ranbu (銀魂乱舞)* belongs to its respective copyright holders (Tamsoft / Bandai Namco Entertainment / Hideaki Sorachi). Independent, non-commercial fan project.

---

## License

Licensed under the **GNU General Public License v2.0 or later** — see [LICENSE](LICENSE), [NOTICE](NOTICE), and [CREDITS.md](CREDITS.md).
