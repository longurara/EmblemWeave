<p align="center">
  <img src="assets/branding/logo-xion.png" alt="EmblemWeave" width="560">
</p>

<p align="center">
  <strong><em>Fire Emblem: Fortune's Weave</em> recompiled to wasm64 and rendered with WebGPU — right in your browser.</strong><br>
  No emulator and no install: stream the game data, or download it once for offline play.<br>
  Built by <a href="https://github.com/XiONDiGiTaL">XiØN</a>.
</p>

<p align="center">
  <a href="https://recomplauncher.com/game/emblemweave"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
  <a href="https://quiverlauncher.com/apps/fire-emblem-fortune-s-weave-emblemweave"><img alt="Get it on Quiver Launcher" src="assets/branding/quiver-launcher-button.png" height="48"></a>
</p>

<p align="center">
  <img alt="Release" src="https://img.shields.io/github/v/release/XiONDiGiTaL/EmblemWeave?label=release&color=3F80FF">
  <a href="https://github.com/XiONDiGiTaL/EmblemWeave/releases"><img alt="Total downloads" src="https://img.shields.io/github/downloads/XiONDiGiTaL/EmblemWeave/total?label=downloads&color=3F80FF"></a>
  <img alt="Status: playable" src="https://img.shields.io/badge/status-playable-2EA043">
  <img alt="Platform: Windows x64" src="https://img.shields.io/badge/platform-Windows%20x64-121923">
  <img alt="Platform: Linux x64" src="https://img.shields.io/badge/platform-Linux%20x64-121923">
  <img alt="Language: Rust" src="https://img.shields.io/badge/language-Rust-C9A227">
  <img alt="License: GPL-3.0" src="https://img.shields.io/badge/license-GPL--3.0-252F3E">
</p>

---

EmblemWeave's web runtime runs *Fire Emblem: Fortune's Weave* in desktop Chrome.
The game's recompiled code is built for wasm64 with Emscripten pthreads, and a
WebGPU NVN backend plus page-side presenter draw it to the browser canvas with
audio, AV1 cutscenes, saves, keyboard and gamepad input, and an emulator-style
launcher and settings overlay.

EmblemWeave contains no game code, assets, firmware or keys. You supply the game
from your own legally obtained copy, and the runtime only reads the files you
provide.

## Web runtime features

| | |
| --- | --- |
| **Play in the browser** | wasm64 runtime + WebGPU renderer in desktop Chrome/Edge — no emulator, no install. Cross-origin isolated for `SharedArrayBuffer` and pthreads. |
| **Online streaming** | Files are streamed on demand from a 30.8 GB ZIP on Google Drive through a Cloudflare Worker (Range reads, small-response cache, 4 MiB media blocks). |
| **Offline mode** | `/download` stores the full ZIP (~30.8 GB) in OPFS using resumable 8 MiB chunks, plus a ~234 MB runtime update; a service worker serves every game file locally. `/?stream=1` forces online mode. |
| **Runtime updates without re-downloading the ZIP** | Engine wasm is shipped as ≤ 20 MB static chunks (`/runtime/wasm-<hash>.partNN`) assembled in the page; an offline overlay (`<version>.runtime.wasm`) updates existing ZIP downloads in place. |
| **Saves** | The save tree is mirrored to IndexedDB (`emblemweave-saves`) as the game writes and restored before wasm `main()`, so progress survives reloads and closed tabs in both modes. |
| **Audio and movies** | SDL audio sink in the browser and AV1 cutscene decoding through WebCodecs in a dedicated decode worker. |
| **Input and UI** | Rebindable keyboard controls, W3C gamepad support, fullscreen, FPS counter, TAAU toggle, settings modal and an emulator-style launcher; `?autostart=1` skips the launcher. |
| **Long-session stability** | Storage buffers use size-class slabs with idle eviction, pipelines use a 512-entry LRU with on-demand rebuild, and sampled textures/full targets are evicted with resource-table re-emit — keeping VRAM bounded over long sessions. |

**Requirements:** desktop Chrome or Edge with WebGPU (wasm64 + pthreads). Online needs a network connection; offline needs ~31 GB free for OPFS storage and should be downloaded with Chrome/Edge on a desktop.

## Local development

The web runtime lives under `web/`:

| | |
| --- | --- |
| [`web/c0/`](web/c0/README.md) | Feasibility spike, lifting/serving helpers and the local COOP/COEP server (`web/c0/serve.py`). |
| [`web/c1/`](web/c1/README.md) | Emscripten platform backend, wasm64 build/link scripts (`compile_nvn_web.py`, `run_nxrt_lifted_boot.ps1`) and tests. |
| [`web/c2/`](web/c2/README.md) | WebGPU NVN backend glue, page presenter (`presenter.js`), launcher shell (`boot_shell.html`), save persistence, movie workers and the wasm chunk loader. |

**Quick start:** double-click `play.bat` in the repo root. It starts the local COOP/COEP server and opens Chrome with WebGPU against the built runtime; `?autostart=1`, `?stream=1`, `?autoa=1`, `?skipmovie=1` and the other query flags work there too. Building and linking require the Emscripten SDK (default `C:\Users\Hikari\emsdk`), Chrome and your own game dump — see [web/c1/README.md](web/c1/README.md) for the full pipeline and [web/c2/README.md](web/c2/README.md) for the WebGPU backend and presenter.

## Documentation

| | |
| --- | --- |
| [Web platform backend and runtime](web/c1/README.md) | Platform backend, build/run pipeline, performance and VRAM work, launcher UI, gamepad support, save persistence and tests. |
| [WebGPU NVN backend and presenter](web/c2/README.md) | WebGPU `be::gpu` backend, page presenter, wasm chunk loader and pipeline/memory budgeting. |
| [Chrome feasibility spike](web/c0/README.md) | Lifting/linking evidence, wasm32/wasm64 probes and serving helpers. |

## Credits

| | |
| --- | --- |
| 👑 **Creator** |  |
| [XiØN](https://github.com/XiONDiGiTaL) | Creator, Project Lead, Architecture, Design & Direction. |
| 🛠️ **Assists** | People who have directly contributed code, fixes, features, or other development work to EmblemWeave. |
| [ranbinrang-rgb](https://github.com/ranbinrang-rgb) | Code Mods API and loader. |
| [Mi-Kel](https://github.com/Mi-Kel) | Code Mods API V4, F1 Mods interface & various PR additions/fixes. |
| [moistman7](https://github.com/moistman7) | HDR, engine integration, rendering improvements & various PR additions/fixes. |
| [mmkzer0](https://github.com/mmkzer0) | Launcher fixes, build improvements and Vulkan integration. |
| [tchaikov](https://github.com/tchaikov) | Various PR additions/fixes for Linux. |
| 🤝 **Kudos** | Individuals whose work, preservation efforts, or continued development helped make EmblemWeave possible. |
| [Goldoire](https://github.com/Goldoire) | Original creator of fefw-recomp. |
| [Obersteinn](https://github.com/Obersteinn) | Preserved the final original fefw-recomp release and its supporting files. |
| [metrist38](https://github.com/metrist38/fefw-recomp) | [fefw-recomp](https://github.com/metrist38/fefw-recomp), a continuation of the original source with further improvements. [Trinity](https://github.com/XiONDiGiTaL/Trinity) collaborative partner. |
| [xinthefreefallxai](https://github.com/xinthefreefallxai/ObeliskChamber) | [ObeliskChamber](https://github.com/xinthefreefallxai/ObeliskChamber), based on the same original source with further improvements. [Trinity](https://github.com/XiONDiGiTaL/Trinity) collaborative partner. |
| [Xarishark](https://github.com/Xarishark) | [RecompLauncher](https://recomplauncher.com/game/emblemweave) integration. |
| 🧩 **Resources** | Projects, libraries, frameworks and tools that make EmblemWeave possible. |
| [Ryujinx](https://git.ryujinx.app/ryubing/ryujinx) | Shader translation. |
| [egui](https://github.com/emilk/egui) | Launcher interface. |
| [dav1d](https://code.videolan.org/videolan/dav1d) | AV1 video decoding. |
| [libvpx](https://chromium.googlesource.com/webm/libvpx) | Video decoding support. |
| [FFmpeg](https://ffmpeg.org/) | Optional AV1 movie decoding. |
| [Unicorn](https://www.unicorn-engine.org) | Independent CPU emulation for development verification. |
| [roxmltree](https://github.com/RazrFalcon/roxmltree) | XML parsing. |
| [windows-sys](https://github.com/microsoft/windows-rs) | Windows API bindings. |
| [lz4_flex](https://github.com/PSeitz/lz4_flex) / [ruzstd](https://github.com/KillingSpark/zstd-rs) | Decompression. |
| [libm](https://github.com/rust-lang/libm) | Mathematical functions. |
| [zbic](https://github.com/kinnay/zbic) | ZBIC decoding. |
| [RenHDrum](https://github.com/trzz1214/RenHDrum) | HD Rumble by trzz1214 (Three-Dola). |
| [ReShade](https://github.com/crosire/reshade) | Post-processing injector. |
| [MAKO](https://github.com/eugeniosegala/MAKO) | Spatial upscaling algorithm by Eugenio Segala and contributors, adapted as EmblemWeave's Vulkan compute upscaler. |
| [GameBanana](https://gamebanana.com/mods/games/26274) | Mod discovery and hosting. |

## Disclaimer

EmblemWeave contains no game code, no game assets, no firmware and no keys, and downloads none of them. It does not provide decryption keys, circumvention instructions or links to game content. You need your own legally obtained copy of the game, and you are responsible for using it lawfully where you live. It is not affiliated with, endorsed by or supported by Nintendo or Intelligent Systems; the names identify the software it interoperates with. The launcher is GPL-3.0-only; the engine keeps its own GPL-3.0 license and notices, and third-party components keep theirs. See [Legal](docs/LEGAL.md), [Terms](docs/TERMS.md) and [Copyright and takedown](docs/DMCA.md). This documentation is not legal advice.

Copyright © 2026 [XiØN](https://github.com/XiONDiGiTaL). EmblemWeave is free software under the GNU General Public License,
version 3 ([LICENSE](LICENSE)). Third-party code
keeps its own license; [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md) lists it.
