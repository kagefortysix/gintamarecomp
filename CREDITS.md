# Credits & Acknowledgements

`gintamarecomp` is a derivative work licensed under **GNU General Public License v2.0 or later** ([LICENSE](LICENSE), [NOTICE](NOTICE)). It is made possible by the open-source PlayStation 4 recompilation, emulation, graphics, audio, and tooling projects listed below.

---

## Core Upstream Projects

| Project | Source Repository | License | Role in `gintamarecomp` |
|---|---|---|---|
| **bbport** (`bloodborne_pc`) | https://github.com/deadinside28/bloodborne_pc | GPL-2.0-or-later | Primary upstream foundation: native x86-64 PS4 runtime (`src/`), Vulkan/GCN GPU translation layer (`gpu/`), binary preparation & linking scripts (`scripts/`), trophy/save plumbing, and in-game overlay architecture (*Copyright 2026 bbport contributors*). |
| **shadPS4** | https://github.com/shadps4-emu/shadPS4 | GPL-2.0-or-later | Origin of the video core & GCN shader recompiler heritage (`gpu/VENDOR.txt`, commit `b4e7ae77`), and upstream network / NP / shadNet modules (`gpu/bbnet20/vendor/shadps4`, `v.0.20.0`). |
| **bbhost** (`droogie/bbhost`) | https://github.com/droogie/bbhost | GPL-3.0-or-later | Upstream basis for The Hunter's Dream online pool backend (`gpu/bbnet20/thd/`, see `gpu/bbnet20/SHADNET-PORT.md`). |
| **shadPS4-Bloodborne-DLSS-FSR** (`IFreemz`) | https://github.com/IFreemz/shadPS4-Bloodborne-DLSS-FSR | MIT | Reference and adaptation for the optional NVIDIA DLSS bridge (`gpu/dlss_bridge/`). |

---

## Graphics, Upscaling & Shader Tooling

| Library | Source Repository / Website | License | Usage |
|---|---|---|---|
| **FSR-Vulkan** (`FireBurn/FSR-Vulkan`) | https://github.com/FireBurn/FSR-Vulkan | MIT | Vulkan backend for AMD FidelityFX FSR 3 / FSR 4 (`gpu/third_party/fsr-vulkan`). |
| **AMD FidelityFX SDK / FSR** | https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK | MIT | FidelityFX Super Resolution headers and EASU / RCAS shaders (`gpu/upscale/shaders/ffx`, `gpu/third_party/amd-fsr1`). |
| **Sirit** | https://github.com/shadps4-emu/sirit | BSD-2-Clause | Runtime SPIR-V shader emission (`gpu/third_party/sirit`). |
| **Vulkan Memory Allocator (VMA)** | https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator | MIT | Vulkan device memory allocation. |
| **glslang** | https://github.com/KhronosGroup/glslang | BSD / Apache-2.0 / MIT | GLSL-to-SPIR-V host shader compilation at build time. |

---

## UI, Input, Audio & System Libraries

| Library | Source Repository / Website | License | Usage |
|---|---|---|---|
| **Dear ImGui** | https://github.com/ocornut/imgui | MIT | Native Pre-Launch UI and in-game `[Insert]` / `Hold Select` settings overlay (`gpu/third_party/imgui`). |
| **SDL3** | https://github.com/libsdl-org/SDL | zlib | Cross-platform window management, keyboard/mouse/gamepad input, and audio output. |
| **FFmpeg** | https://ffmpeg.org/ | LGPL-2.1+ / GPL-2.0+ | Video/audio decoding (`libSceAvPlayer`) and Pre-Launch UI artwork loading. |
| **LibAtrac9** | https://github.com/Thealexbarney/LibAtrac9 | MIT | PlayStation ATRAC9 audio decoding (`third_party/LibAtrac9`). |
| **Zydis** | https://github.com/zyantronic/zydis | MIT | x86-64 disassembly and runtime instruction patching. |
| **fmt** | https://github.com/fmtlib/fmt | MIT | String formatting. |
| **xxHash** | https://github.com/Cyan4973/xxHash | BSD-2-Clause | Fast hashing for shader, texture, and resource caches. |
| **tsl::robin_map** | https://github.com/Tessil/robin-map | MIT | Hash maps in the GPU translation layer. |
| **miniz** | https://github.com/richgel999/miniz | MIT | Compression/decompression utilities (including PFSC decompression in the built-in fPKG installer). |
| **half** | https://half.sourceforge.net/ | MIT | IEEE 754 half-precision floating-point library (`gpu/third_party/half`). |
| **cpp-httplib** | https://github.com/yhirose/cpp-httplib | MIT | Embedded HTTP client library (`gpu/third_party/httplib`). |
| **wepoll** | https://github.com/piscisaureus/wepoll | BSD-2-Clause | Windows `epoll` compatibility layer (`gpu/bbnet20/third_party/wepoll`). |
| **Boost** | https://www.boost.org/ | BSL-1.0 | C++ utility headers (`gpu/`). |
| **OpenSSL** | https://www.openssl.org/ | Apache-2.0 | Cryptographic primitives (zero-passcode fPKG AES-128-XTS decryption and optional user-key TRP decryption). |
| **Python (Embeddable)** | https://www.python.org/ | PSF-2.0 | Bundled Windows embeddable Python runtime (`python/`) used for first-launch dump preparation (`scripts/prepare.py`). |

---

## Reference Data

* **Gintama Rumble Trophy Metadata (`NPWR13340_00`)** — Public trophy names, descriptions, and grades referenced from [PSNProfiles — Gintama Rumble (7129)](https://psnprofiles.com/trophies/7129-gintama-rumble) for the built-in offline trophy viewer fallback (`gpu/shim/bbport_trophy_data.cpp`). No copyrighted icons or encrypted Sony trophy data are shipped in this repository.

---

## Original Game & Trademarks

* **Gintama Rumble / Gintama Ranbu (銀魂乱舞)** was developed by **Tamsoft** and published by **Bandai Namco Entertainment** (*© Hideaki Sorachi / Shueisha, TV Tokyo, Dentsu, BNP, Aniplex*).
* **PlayStation** and **PS4** are registered trademarks of **Sony Interactive Entertainment Inc.**
* This project is an independent, non-commercial fan compatibility project. It distributes **zero** copyrighted game assets, executables, PRX libraries, keys, or console firmware, and is not affiliated with or endorsed by any of the rights holders above.
