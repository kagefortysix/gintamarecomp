# gintamarecomp — Gintama Rumble Native PC (x64) Runtime

Native x86-64 PlayStation 4 compatibility runtime & PC port for **Gintama Rumble / Gintama Ranbu (銀魂乱舞)** targeting **Windows x64** and **Linux x64**, built on top of **[bbport](https://github.com/deadinside28/bloodborne_pc)**.

> **Legal Notice:** This repository contains **zero** copyrighted game assets, executables, PRX modules, encryption keys, or Sony PlayStation firmware files. You must supply your own legally dumped, decrypted copy of **Gintama Rumble** (`CUSA08278` Japan or `CUSA08279` Asia/English/Korean).

---

## Supported Releases

| Title ID | Region | Status |
|---|---|---|
| `CUSA08279` | Asia (English / Chinese / Korean) | Playable (intro, tutorial, menus, gameplay, audio, saves, trophies & prompt switching verified) |
| `CUSA08278` | Japan (銀魂乱舞) | Profile & Title ID supported (community testing welcome) |

---

## Key Features

* **Native x86-64 Execution:** Runs the game's original x86-64 `eboot.bin` alongside its bundled `libc.prx` and `libSceFios2.prx` directly on your PC CPU without CPU emulation overhead.
* **Vulkan Graphics, GCN Shader Recompiler & Upscaling:**
  * Translates PS4 GNM/GNMX draw commands and AMD GCN shaders to Vulkan SPIR-V with persistent shader/pipeline caching.
  * Presenter-level **AMD FSR 1.0 (12-tap EASU + RCAS)** and **RCAS Sharpening**, plus automatic GPU vendor detection (AMD / NVIDIA / Intel) and Low Latency (**AMD Anti-Lag** / **NVIDIA Reflex**).
  * Windowed / Borderless Fullscreen with automatic display work-area clamping and borderless-flush maximize.
* **Built-in Native Pre-Launch UI (`SDL3 + Dear ImGui`):**
  * Opens automatically when launching `gintama.exe` / `gintama` (skip directly to gameplay with `--play`).
  * **Game Tab:** OS folder picker (`Browse...`), live `param.sfo` detection for `CUSA08278` & `CUSA08279`, dynamic artwork preview, user data/cache path, console language, and player name.
  * **Graphics Tab:** GPU selection, monitor selection, Windowed / Borderless Fullscreen, Resolution presets (`720p`–`4K`), FPS limit, Anisotropic Filtering, FSR 1.0 / RCAS sharpening, Low Latency, Fast Boot (`BB_LAYER_MEMORY=0`), and FPS overlay.
  * **Controls Tab:** Interactive remapping for all 24 PS4 inputs (*click → press key/mouse button*), **Gintama Musou** (`WASD + J/K/L/I/U/O`) and **Mouse + WASD** presets, Mouse Look toggle, stick deadzone, SDL3 gamepad detection, and **In-Game Button Prompt Style** (**Auto / PlayStation / Xbox / Keyboard & Mouse**).
  * **Saves Tab:** Automatic save slot detection, one-click atomic backups, restore with confirmation modal, and safe save folder import (with mandatory pre-overwrite backup).
  * **Trophies Tab:** Built-in metadata for all **50 Gintama Rumble trophies** (1 Platinum, 3 Gold, 6 Silver, 40 Bronze), official PNG icons extracted from your game's `trophy00.trp`, live unlock tracking, plus optional `TROP.XML` import & PS4 trophy key decryption.
  * **Audio & Advanced Tab:** Audio toggle, debug logging, CPU check toggle, and Reset to Default.
  * Press **`Insert`** (or hold **`L3 + R3`**) in-game for the live settings & button prompt overlay.
* **In-Game Button Prompt Replacement:**
  * Dynamically locates Gintama Rumble's Tamsoft font atlases (`system/fontnew/<lang>/fontBinary_ps4_*.bin` & `fontImage_ps4_*.gnf`) and replaces the 21 PS4 button glyphs with **Xbox** or **Keyboard & Mouse** icons on the fly.
* **Gintama Rumble Runtime Extensions & Audio:**
  * Persistent on-demand worker pool for `libSceUlt` (`src/runtime_ult.c`) — handles per-frame `Effect_MainSync_Thread` dispatches with zero thread churn.
  * Full PS4 `EventFlag` & `sceKernelIsNeoMode` / `sceKernelIsAddressSanitizerEnabled` in `src/runtime_kernel.c`.
  * `libSceNgs2` runtime (`src/runtime_ngs2.c`) + ITU-R BS.775 7.1→2.0 stereo downmix with soft-limiter and balanced DualShock 4 pad speaker port gain (`BB_PAD_SPEAKER_GAIN`) in `src/runtime_audio.c`.
  * Offline stubs for PSN, dialogs, recording, SharePlay, RemotePlay, and live trophy unlock state queries (`src/runtime_gintama_stubs.c`).
  * Multi-title NID resolution across `src/runtime_thread.c` and helper scripts (`tools/audit_gintama_nids.py`, `tools/sync_import_names.py`).

---

## Portable Release Usage

When running from a packaged release archive (`.zip` on Windows or `.tar.gz` on Linux), all data stays self-contained next to the executable:

```text
gintamarecomp/
├── gintama.exe (or gintama)   # Main binary (double-click to open Pre-Launch UI)
├── gintama.ini                # Saved launcher & runtime settings
├── scripts/                   # Game preparation scripts (Python 3)
├── user/                      # Saves, trophies, shader cache, logs
├── runtime/                   # Prepared boot-linked.bin & content profile
└── game/                      # (Optional) Place decrypted dump here for auto-detection
```

1. Extract the archive to any folder.
2. Double-click `gintama.exe` (Windows) or run `./run_gintama.sh` (Linux).
3. Point **Game Folder** to your decrypted Gintama Rumble dump (containing `eboot.bin`), or place the dump inside the `game/` subfolder.

---

## Building from Source

### Clone with Submodules

```bash
git clone --recursive https://github.com/kagefortysix/gintamarecomp.git
cd gintamarecomp
```

### Windows x64 (MSYS2 CLANG64)

Prerequisites in **MSYS2 CLANG64**: `clang`, `cmake`, `ninja`, `pkg-config`, `glslang`, `vulkan-loader`, `vulkan-headers`, `vulkan-memory-allocator`, `sdl3`, `ffmpeg`, `fmt`, `boost`, `zydis`, `tsl-robin-map`, `xxhash`, `openssl`, `python`.

```powershell
$env:PATH = "C:\msys64\clang64\bin;C:\msys64\usr\bin;" + $env:PATH

# Apply FSR-Vulkan submodule patches once
Get-ChildItem gpu\patches\fsr-vulkan\*.patch | Sort-Object Name | ForEach-Object {
    git -C gpu\third_party\fsr-vulkan apply $_.FullName
}

cmake -S gpu -B out\win-build -G Ninja `
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ `
    -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBB_LTO=OFF -DBB_NET=OFF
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
powershell -ExecutionPolicy Bypass -File .\tools\package_release.ps1 -Version "v0.1.0"
```

### Linux x64

Prerequisites: `clang`/`gcc`, `cmake`, `ninja`, `pkg-config`, `glslang`, `vulkan`, `sdl3`, `ffmpeg`, `fmt`, `boost`, `zydis`, `tsl-robin-map`, `xxhash`, `libvulkan-memory-allocator-dev`, `x11`, `python3` (or `nix-shell shell.nix`).

```bash
bash build.sh
./run_gintama.sh /path/to/gintama_dump
# Or skip the launcher UI:
./run_gintama.sh --play /path/to/gintama_dump
```

### Manual GitHub Releases (CI)

Builds for Windows x64 and Linux x64 can be triggered manually from **GitHub Actions → Build & Release (Manual)** (`.github/workflows/release.yml` uses `workflow_dispatch` only and never runs automatically on push).

---

## Credits & Acknowledgements

`gintamarecomp` is built on top of open-source PlayStation 4 recompilation, emulation, and graphics projects:

* **[bbport (deadinside28/bloodborne_pc)](https://github.com/deadinside28/bloodborne_pc)** — Primary upstream foundation (`src/` native runtime, `gpu/` Vulkan/GCN translation layer, `scripts/` preparation tooling; *GPL-2.0-or-later*).
* **[shadPS4](https://github.com/shadps4-emu/shadPS4)** — Video core & GCN shader recompiler heritage (`gpu/VENDOR.txt`) and NP/net components (*GPL-2.0-or-later*).
* **[FSR-Vulkan](https://github.com/FireBurn/FSR-Vulkan)** & **[AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK)** — FSR 1.0 (EASU/RCAS) & FSR 3/4 Vulkan upscaling (*MIT*).
* **[shadPS4-Bloodborne-DLSS-FSR](https://github.com/IFreemz/shadPS4-Bloodborne-DLSS-FSR)** — Optional DLSS bridge reference (*MIT*).
* **[Dear ImGui](https://github.com/ocornut/imgui)**, **[SDL3](https://github.com/libsdl-org/SDL)**, **[FFmpeg](https://ffmpeg.org/)**, **[LibAtrac9](https://github.com/Thealexbarney/LibAtrac9)**, **[Sirit](https://github.com/shadps4-emu/sirit)**, **[Zydis](https://github.com/zyantronic/zydis)**, and other third-party libraries.

See **[CREDITS.md](CREDITS.md)** for the full list of source repositories, licenses, and references, and **[NOTICE](NOTICE)** for upstream copyright notices.

> **Disclaimer:** *Gintama Rumble / Gintama Ranbu (銀魂乱舞)* is developed by **Tamsoft** and published by **Bandai Namco Entertainment** (*© Hideaki Sorachi / Shueisha, TV Tokyo, Dentsu, BNP, Aniplex*). This is an independent, non-commercial fan compatibility project and is not affiliated with or endorsed by Sony Interactive Entertainment, Bandai Namco Entertainment, Tamsoft, or Shueisha.

---

## License

Licensed under the **GNU General Public License v2.0 or later** — see [LICENSE](LICENSE), [NOTICE](NOTICE), and [CREDITS.md](CREDITS.md).
