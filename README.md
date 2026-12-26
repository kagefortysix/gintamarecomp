# gintamarecomp — Gintama Rumble Native PC (x64) Runtime

Native x86-64 PlayStation 4 compatibility runtime & PC port for **Gintama Rumble / Gintama Ranbu (銀魂乱舞)** targeting **Windows x64** and **Linux x64**.

> **Legal Notice:** This repository contains **zero** copyrighted game assets, executables, PRX modules, or Sony PlayStation firmware files. You must supply your own legally dumped, decrypted copy of **Gintama Rumble** (`CUSA08278` Japan or `CUSA08279` Asia/English).

---

## Supported Releases

| Title ID | Region | Status |
|---|---|---|
| `CUSA08279` | Asia (English / Chinese / Korean) | Boots to logos, audio, subtitles & menus |
| `CUSA08278` | Japan (銀魂乱舞) | Profile & Title ID supported (testing welcome) |

---

## Key Features

* **Native x86-64 Execution:** Runs the game's original x86-64 `eboot.bin` alongside bundled `libc.prx` and `libSceFios2.prx` directly on your PC CPU without CPU emulation overhead.
* **Vulkan Graphics & GCN Shader Recompiler:** Translates PS4 GNM/GNMX draw commands and AMD GCN shaders to Vulkan SPIR-V with persistent pipeline caching.
* **Built-in Native Pre-Launch UI (`SDL3 + Dear ImGui`):**
  * Launches automatically when opening `gintama.exe` / `gintama` (skip directly to gameplay with `--play`).
  * **Game Tab:** OS folder picker (`Browse...`), live `param.sfo` detection for `CUSA08278` & `CUSA08279`, save/cache path, console language, player name.
  * **Graphics Tab:** Monitor selection, Windowed / Borderless Fullscreen, Resolution presets (`720p`–`4K`), FPS limit, Anisotropic Filtering, Low Latency (Anti-Lag / Reflex), Upscaler, Fast Boot (`BB_LAYER_MEMORY=0`), and FPS overlay.
  * **Controls Tab:** Live interactive remapping for all 24 PS4 inputs (*click → press key/mouse button*), **Gintama Musou** (`WASD + J/K/L/I/U/O`) and **Mouse + WASD** presets, Mouse Look toggle, stick deadzone, and SDL3 gamepad detection.
  * **Audio & Advanced Tab:** Audio toggle, debug logging, CPU check toggle, and Reset to Default.
  * Press **`Insert`** (or hold **`L3 + R3`**) in-game for the live settings overlay.
* **Gintama Rumble Runtime Extensions:**
  * Persistent on-demand worker pool for `libSceUlt` (`src/runtime_ult.c`) — handles per-frame `Effect_MainSync_Thread` dispatches with zero thread churn.
  * Full PS4 `EventFlag` & `sceKernelIsNeoMode` / `sceKernelIsAddressSanitizerEnabled` in `src/runtime_kernel.c`.
  * Initial `libSceNgs2` runtime (`src/runtime_ngs2.c`) + WASAPI/PulseAudio output via `libSceAudioOut` (CRIWARE ADX2).
  * Offline stubs for PSN, dialogs, recording, SharePlay, and RemotePlay (`src/runtime_gintama_stubs.c`).
  * Multi-title NID resolution across `src/runtime_thread.c` and helper scripts (`tools/audit_gintama_nids.py`, `tools/sync_import_names.py`).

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

### Linux x64

Prerequisites: `clang`/`gcc`, `cmake`, `ninja`, `pkg-config`, `glslang`, `vulkan`, `sdl3`, `ffmpeg`, `fmt`, `boost`, `zydis`, `tsl-robin-map`, `xxhash`, `vma`, `x11`, `python3` (or `nix-shell shell.nix`).

```bash
bash build.sh
./run_gintama.sh /path/to/gintama_dump
# Or skip the launcher UI:
./run_gintama.sh --play /path/to/gintama_dump
```

---

## Credits & License

Licensed under **GNU General Public License v2.0 or later** ([LICENSE](LICENSE), [NOTICE](NOTICE)).

Built on top of the open-source PS4 native runtime and Vulkan/GCN translation architecture from:
* **[deadinside28/bloodborne_pc](https://github.com/deadinside28/bloodborne_pc)** (`bbport`)
* **[shadPS4](https://github.com/shadps4-emu/shadPS4)** (video core & GCN shader recompiler heritage)
* **Dear ImGui**, **SDL3**, **FFmpeg**, **FSR-Vulkan**, **LibAtrac9**, **Zydis**, **Sirit**, and **Xbyak**.
