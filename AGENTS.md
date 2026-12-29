# AGENTS.md — gintamarecomp

Workspace instructions and project context for AI coding agents working on **gintamarecomp** across Windows and Linux.

## Project Identity
- **Repository:** `https://github.com/kagefortysix/gintamarecomp`
- **Community Discord:** `https://discord.gg/DdMftXyfhT`
- **Maintainer:** `Kage46` (`kagefortysix`)
- **License:** GPL-2.0-or-later (derived from `bbport` / `deadinside28/bloodborne_pc`). Keep `NOTICE` untouched.
- **Legal Rule:** Never commit copyrighted PS4 game assets, `eboot.bin`, PRX modules, firmware files, or Sony encryption keys.

## Supported Game Versions (Multi-Region Parity Required)
All features, binary patches, camera hooks, and cheat AOBs must work across all three PS4 Title IDs of *Gintama Rumble / Gintama Ranbu (銀魂乱舞)*:

| Title ID | Region | Version | Notes |
|---|---|---|---|
| `CUSA08201` | Japan (*AV EDITION*) | `v01.00` | Japanese font atlas & AV Edition BGM/voice |
| `CUSA08278` | Asia (English) | `v01.00` | English subtitles |
| `CUSA08279` | Asia (Chinese / Korean) | `v01.06` | Struct offsets differ from `v01.00` (e.g. `+0x20000` shift on some globals/structs) |

- When inspecting local PS4 `eboot.bin` files (SELF-wrapped, magic `4f153d1d`), unwrap with `parse_self()` in `scripts/prepare.py`.
- Never hardcode single-version offsets when AOB signatures or register-level code-cave hooks can cover both `v01.00` and `v01.06`.

## Key Codebase Map
- **Core Native Loader & Runtime (`src/`):**
  - `src/probe.c` — ELF/BBPROBE5 loader, segment protection, cheat engine init, launcher dispatch.
  - `src/runtime*.c` — Automatically globbed by both `gpu/CMakeLists.txt` (Windows) and `build.sh` (Linux):
    - `src/runtime_cheats.{h,c}` — Multi-region AOB-verified live cheat engine + GoldHEN `.shn`/`.json` loader (also auto-loads bundled `.json`/`.shn` patches from active mod folders).
    - `src/runtime_mods.{h,c}` — Per-Title-ID virtual loose-file mod manager (`<user_dir>/mods/<TITLE_ID>/`, priority in `mods.ini`), hooked into `src/runtime_file.c`; built-in zero-copyright Skip Intro Logos mod lives in `packaging/mods/` (20-byte `logo_step.bin`, never 4 zero bytes).
    - `src/runtime_thread.c` — Guest thread registry + `runtime_thread_with_guests_paused` safe hot-patch synchronization.
    - `src/runtime_ult.c`, `src/runtime_ngs2.c`, `src/runtime_audio.c`, `src/runtime_pad.c`, `src/runtime_trophy.c`, `src/runtime_gintama_stubs.c`.
- **GPU, Launcher & Overlay (`gpu/`):**
  - `gpu/games/gintama.cpp` — Gintama Rumble GPU profile (aspect ratio, camera CBs, blur pass detection).
  - `gpu/shim/gintama_launcher.cpp` — SDL3 + Dear ImGui Pre-Launch UI (Home, Display, Controls, Saves, Trophies, Cheats, Mods, System, About) + `Install PKG...` modal.
  - `gpu/shim/ps4_pkg_installer.{h,cpp}` — Built-in zero-passcode PS4 fPKG installer (CNT + AES-128-XTS outer PFS + PFSC via `OpenSSL::Crypto` & `miniz`, zero Sony keys); extracts both named entries and fixed-ID `sce_sys` metadata (including `npbind.dat` / `nptitle.dat` required for trophy detection & decryption), and supports Base Game (`gd`) and Update Patch (`gp`) with `.gintama_pkg_stage` staging, symlink confinement, rollback, and `runtime/game_dir.txt` invalidation on in-place updates.
  - `gpu/shim/bbport_overlay.cpp` — In-Game Quick Settings Overlay (`Insert` / Hold `Select` / `Home`), 2-way synced with `gintama.ini` & per-Title-ID cheat state.
  - `gpu/shim/bbport_guest_memory.cpp` — Guest memory backend (default `BB_LAYER_MEMORY=1`; auto-fallback when `BB_LAYER_MEMORY=0` is requested on non-AMD GPUs).
  - `gpu/render/raster_pipe.cpp`, `gpu/render/raster_bind.cpp`, `gpu/render/presenter.cpp`, `gpu/vulkan/swapchain.{h,cpp}`, `gpu/upscale/` — Stage A camera CB aspect/FOV patching, live VSync swapchain recreation, FSR 3.1 / Frame Gen / DLSS.
- **Environment Variables & Tests:**
  - `gpu/shim/bb_env_vars.def` + `scripts/env_vars.py` + `docs/ENVIRONMENT.md` + `tests/test_env_vars.py`.
  - Whenever adding or editing any `BB_*` env var, regenerate `docs/ENVIRONMENT.md` via `python scripts/env_vars.py --doc` and verify `python tests/test_env_vars.py` passes.
  - `tests/test_gpu_runtime_stubs.cpp` — Add matching C stub symbols whenever `libbbgpu` calls a new `runtime_*` function.

## Architecture Invariants & Gotchas
- **Camera CB Patching & WC VRAM (`gpu/render/raster_pipe.cpp`, `raster_bind.cpp`, `vk_temporal_upscaler.cpp`):**
  - Never read back from `constant_ring` (write-combining VRAM) on Stage B (`BindBuffers`); WC readbacks stall the GPU thread (~80 µs/draw, dropping battle FPS to ~7.6 FPS on AMD/RADV).
  - Patch Gintama's 448-byte and 256-byte camera CBs in L1-cached host RAM on Stage A / resolve workers before dedup hashing and WC copy, using atomic release/acquire `TemporalUpscaler::GintamaProjectionScale()`.
  - Carry 448-byte View+Proj camera slices in packet-owned `DrawPacket` storage (`packet_gintama_cams`) rather than a fixed shared ring so queued packets and resolve workers cannot wrap or race.
- **Character HP & Multi-Region Cheat AOBs (`src/runtime_cheats.c`):**
  - Real fighter HP lives at `[obj+0xcd0]` (MaxHP `[obj+0xccc]`) and is mutated by `Fighter::AddHP`. Do not NOP the HUD struct `vmovups` copy (it only freezes the displayed bar, corrupts HUD init if enabled before battle, and still lets the player die).
  - Inside `Fighter::AddHP`, the `IsPlayer()` vtable slot is `+0xa38` on `v01.00` (`CUSA08201`, `CUSA08278`) and `+0xa60` on `v01.06` (`CUSA08279`) — keep that displacement byte wildcarded (`??`) in AOB signatures.
- **FSR 3.1 Scaling & Reduced Scene Proxies (`gpu/shader/ir/passes/resource_patching_pass.cpp`, `gpu/upscale/vk_scene_resolution.cpp`, `gpu/render/pipeline_store.h`):**
  - Gintama's YEBIS 3 post-processing shaders emit `image_sample_o` with constant `(0, 0)` offsets; `IsNormalizedSample()` ignores constant zero offsets (while keeping `needs_native = true` whenever `sampler.force_unnormalized` is set) so reduced proxies stay on-proxy instead of resolving to `1920x1080` 5× per frame.
  - `SceneTargets::Copy()` uses `vk::Filter::eLinear` for linear-filterable color formats and keeps `eNearest` for depth/stencil and integer formats so color resolves/fills never create nearest-neighbor staircase blocks.
  - Bump `PipelineStore::ShaderBinaryVersion` (currently `25u`) whenever changing `needs_native` or shader metadata so cached shaders rebuild cleanly.
- **Linux Case-Sensitive FS, Mod Atlases & Overlay Cheats (`src/runtime_file.c`, `gpu/shim/bbport_button_prompts.cpp`, `gpu/shim/bbport_overlay.cpp`, `gpu/shim/gintama_launcher.cpp`):**
  - `runtime_file_mount()` strips trailing `/` and `fix_case(path, cap)` checks capacity while preserving POSIX trailing-`/` directory semantics (regression tested in `tests/test_file_mods.c`); never revert to equal-length checks or `/app0/Ui_eng/Common.cat` → `common.cat` breaks on XFS/ext4/btrfs.
  - `LoadGintamaFontAtlases()` scans `system/fontnew` across base `/app0/` and active mod roots and resolves `.bin`/`.gnf` files via `runtime_file_host_path()` so Xbox/Keyboard button prompts work with language mods (e.g. English mod on `CUSA08201`).
  - Mod-bundled GoldHEN patches carry `is_mod_bundled = 1` and stay hidden from the in-game overlay Cheats checklist (matching Pre-Launch UI) while still auto-applying; built-in `packaging/mods/` seeding tracks each bundled mod folder in an atomic `.bundled_seeded` marker (respecting manual deletion while seeding newly added built-in mods into existing `mods/<TITLE_ID>/` folders) and copies default `mods.ini` independently, only on committed directory changes (`allow_seed = true`), never on `InputText` keystrokes.
- **Startup Stability, Direct Memory, Windows Timers & File I/O (`src/probe.c`, `src/runtime_kernel.c`, `src/runtime_file.c`, `src/runtime_ult.c`, `src/runtime_memory.c`, `src/runtime_memory/backing.c`, `src/runtime_memory/heap_commit.c`, `gpu/platform/win32/posix_files.cpp`):**
  - `MAX_REGIONS` must match `LIMIT` (`4096`, with O(log N) binary-search `region_at()`) because Gintama Rumble issues 350+ small `16 KiB` direct allocations; keep `runtime_memory_discard_direct()` strictly guarded to `[deferred_phys, deferred_end)` (`phys >= deferred_phys && phys < deferred_end && size <= deferred_end - phys`) so live guest pages are never discarded.
  - `src/probe.c` applies three multi-region (`CUSA08201`, `CUSA08278`, `CUSA08279` v01.06) AOB patches (with `protect(..., 7)` before `memcpy`): `patch_gintama_async_open_null_slot()` (8-slot CRIWARE preloader null-slot fallthrough), `patch_gintama_resmgr_is_all_loaded()` (`CResManager::IsAllLoaded` queue-count check preventing `GetData()` returning `NULL`), and `patch_gintama_resmgr_queue_races()` (fixes Tamsoft's mismatched producer/consumer mutexes and non-atomic `+0x18`/`+0x1c` queue count updates in `LoadRequest`, `LoadThread`, and `DecompressThread` that caused intermittent NULL-ptr crashes and infinite loading after Checking DLC; `decomp_mu` redirect applies only on `v01.00` because `v01.06` already holds `0x9eeb88` in the outer `DecompressThread` loop).
  - `_sceUltUlthreadRuntimeCreate` takes `(max_ulthreads, max_workers)` in that order (`src/runtime_ult.c`).
  - On Windows (`_WIN32`), both `sleep_ns()` and `ef_wait()` in `src/runtime_kernel.c` share per-thread `CreateWaitableTimerExW(..., CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)` timers (`ef_tls_get()` with `ef_tls_ready` guard, `WAIT_OBJECT_0` check + `CancelWaitableTimer` + `nanosleep`/bounded `WaitForSingleObject` fallback) because winpthreads' `nanosleep`/`pthread_cond_timedwait` round sub-millisecond CRIWARE sleeps and 500 µs EventFlag polls to ~15.6 ms (~30+ s black-screen / loading stalls). Never share a single GPU chunk with the first `64 KiB` / `80 MiB` label allocations (`small_slab` broke EOP labels).
  - On Windows (`_WIN32`), `gpu/platform/win32/posix_files.cpp` wraps `read`/`write`/`pread`/`pwrite` (`bb_read`/`bb_write` via `bbport_posix_c.h`, preserving `O_APPEND` with `OVERLAPPED{0xFFFFFFFF, 0xFFFFFFFF}`) and maps `ERROR_NOACCESS` / `ERROR_INVALID_USER_BUFFER` to `EFAULT` so `read_retrying()` / `write_retrying()` in `src/runtime_file.c` recover from concurrent `BB_LAYER_MEMORY=1` VRAM-mirror write traps instead of aborting CRIWARE reads mid-file and deadlocking `CResManager` on infinite Loading. Keep `run_gintama.ps1` using `-NoNewWindow` (never PowerShell 5.1 `-RedirectStandardOutput`, which slows unbuffered `_IONBF` stdout ~76×).
  - Dual-boot Windows/Linux RTC skew can leave pre-reboot `.obj` files with future timestamps so Ninja skips recompiling changed headers/structs — delete future-dated `.obj` files on Windows or run `sudo timedatectl set-local-rtc 1 --adjust-system-clock` on Linux.

## Build & Verification Commands

### Windows x64 (MSYS2 CLANG64)
- Check `gintama.exe` is not running before linking (`ld.lld` fails with Permission denied if locked).
- Do **not** prepend `C:\msys64\usr\bin` to `PATH` when invoking `git` (breaks Windows Git Credential Manager).
```powershell
$env:PATH = "C:\msys64\clang64\bin;" + $env:PATH
cmake --build out/win-build --target gintama -j 8
python tests/test_env_vars.py
```

### Linux x64 (GCC 14 / Clang)
- `build.sh` compiles `src/*.c` with strict `-std=c11 -Wall -Wextra -Werror` — always verify zero warnings (including `-Wunused-function` and `-Wformat-truncation`), and verify `gpu/shim/ps4_pkg_installer.cpp` + `src/runtime_mods.c` compile cleanly under GCC 14 with `OpenSSL::Crypto` (`BB_TROPHY_DECRYPT=1`) and `miniz`.
```bash
CC=gcc-14 CXX=g++-14 BB_LTO=OFF bash build.sh --test
```

### Submodule & CI Notes
- `gpu/third_party/fsr-vulkan` carries local patches from `gpu/patches/fsr-vulkan/` applied at build time; **never stage or commit** its dirty gitlink unless intentionally updating the submodule revision.
- Releases are triggered manually via `.github/workflows/release.yml` (`workflow_dispatch` only — never runs automatically on push), defaulting to `draft: true` so archives upload to a hidden Draft Release (`--target "$TARGET"`) for pre-publish testing and refuse to overwrite an already-published tag while `draft=true`. Always pass `-R kagefortysix/gintamarecomp` to `gh` commands (fork defaults to upstream).

## Maintainer Preferences & Workflow Rules
- **Language:** Respond concisely in natural **Indonesian** (unless the user writes in English).
- **Commits:** Always use clean **Conventional Commits** (`feat(scope): ...`, `fix(scope): ...`, `docs(scope): ...`, `chore(scope): ...`).
- **Push Policy:** **Never `git push` automatically** — commit locally first and wait for explicit user approval before pushing.
- **Release Checklist:** Before every new GitHub Release, always remind the user to check and update `README.md` for newly added features, and write clean release notes summarizing changes since the previous tag without duplicate fix bullets.
- **CodeRabbit Reviews:** When running or summarizing CodeRabbit CLI findings, preserve exact finding severities (`critical`, `major`, `minor`, `trivial`, `info`, `none`).
