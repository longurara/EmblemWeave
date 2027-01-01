<p align="center">
  <img src="assets/branding/logo-xion.png" alt="EmblemWeave" width="560">
</p>

<p align="center">
  <strong>A feature-rich recompilation launcher for <em>Fire Emblem: Fortune's Weave</em>, with integrated mod management and in-game enhancements.</strong><br>
  Recompiled ahead of time and played natively — no emulator required.<br>
  Built by <a href="https://github.com/XiONDiGiTaL">XiØN</a>.
</p>

<p align="center">
  <a href="https://xiondigital.net/EmblemWeave/">Site</a> ·
  <a href="https://github.com/XiONDiGiTaL/EmblemWeave/releases">Releases</a> ·
  <a href="docs/GUIDES.md">Guides</a> ·
  <a href="https://github.com/XiONDiGiTaL/EmblemWeave/wiki">Wiki</a> ·
  <a href="https://gitlab.com/XiONDiGiTaL/emblemweave">GitLab</a> ·
  <a href="https://gitgud.io/xiondigital/EmblemWeave">GitGud</a> ·
  <a href="https://gitflic.ru/project/xiondigital-mirror/emblemweave">GitFlic</a> ·
  <a href="https://sourcecraft.dev/xiondigital/emblemweave">SourceCraft</a> ·
  <a href="https://git.disroot.org/XiONDiGiTaL/EmblemWeave">Disroot</a> ·
  <a href="https://emblemweave.xiondigital.workers.dev">Fallback</a>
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

EmblemWeave is a recompilation launcher for *Fire Emblem: Fortune's Weave*. It
turns your own game dump into a native Windows or Linux executable ahead of time,
then brings everything around it into one application: mod management, save
profiles and a save editor, cheats, in-game menus, graphics settings and a
recompilation pipeline you can watch run.

EmblemWeave contains no game code, assets, firmware or keys. You supply the game
from your own legally obtained copy, and the launcher only reads the files you
give it.

## Highlights

| | |
| --- | --- |
| **Play natively** | Build once from your own dump and play on Windows or Linux with no emulator — sound, cutscenes, windowed or full screen. |
| **One-click build** | Choose your dump, press **Build the game** once, then **Play**. Release packages bundle the runtime and manage the pinned toolchain automatically. |
| **Mods** | Install RomFS mods from GameBanana links, `.zip` / `.7z` / `.rar` archives or folders, and switch them on or off. Hover cards show GameBanana info for installed mods. |
| **Saves and save editor** | Keep separate save profiles, import saves from Switch emulators, and edit gold, items, units, stats and more with checksum validation and `.orig` restore. |
| **In-game menus** | **F10** (or Back + RB) opens EmblemWeave's menu: pause, screenshots, restart, display settings and cheats. **F1** opens the engine overlay for graphics, upscaling, pacing, audio, controls and diagnostics. |
| **Cheats** | Per-unit cheats, Atmosphere cheat codes and Cheat Engine tables with live, editable values. |
| **Launcher and diagnostics** | A custom shell with grouped pages, a live game log, diagnostics, a troubleshooter that bundles settings/logs/freeze reports into one zip, and six colour schemes. |
| **Graphics** | Vulkan rendering, upscalers (including MAKO), HDR and ReShade integration. See [Graphics](docs/GRAPHICS.md). |

## Quick start

1. Download the release for your platform from [Releases](https://github.com/XiONDiGiTaL/EmblemWeave/releases).
2. Unzip it anywhere. Windows builds are **portable by default**: settings, saves, mods and logs stay in the `data` folder beside the executable.
3. Run `EmblemWeave.exe` (or the Linux AppImage), open **Game Setup** and point it at your own dump — a `.nup`, `.nx`, plaintext `.nsp` / `.xci`, or an extracted folder.
4. Press **Build the game** once on **Overview**, then **Play**.

**Requirements at a glance:** Windows 10/11 x86-64 or Linux x86-64 (macOS is unsupported); a GPU with a Vulkan 1.3 driver; an x86-64 CPU with SSE4.2, POPCNT and CMPXCHG16B (FMA3 + AVX gets the faster build); 8 GB RAM minimum (16 GB recommended); about 30 GB for the extracted game data plus build output; and your own legally obtained copy of the game. On Windows, players do not need Visual Studio, the Windows SDK, LLVM, CMake, Ninja or NASM — those are only required for a developer build from a source checkout.

See [Install and play](docs/INSTALL.md), [System requirements](docs/REQUIREMENTS.md) and [Building from source](docs/BUILDING.md) for the full details.

## Release status

> **In development — 0.1.48.** The next planned full release targets Windows x86-64 and the Linux x86-64 AppImage. The historical [0.1.48-beta.1](docs/changelog/0.1.48-beta.1.md) prerelease introduced the AppImage path, and [0.1.48-beta.2](docs/changelog/0.1.48-beta.2.md) was a later development build; neither is the planned release target, and 0.1.48 release verification is not complete. See [Linux dependencies](docs/LINUX_DEPENDENCIES.md) and the [roadmap](docs/ROADMAP.md).
>
> **Current stable release — 0.1.47.** Shipped for Windows and native Linux together: [`EmblemWeave-v0.1.47-windows-x64.zip`](https://github.com/XiONDiGiTaL/EmblemWeave/releases/download/v0.1.47/EmblemWeave-v0.1.47-windows-x64.zip) and [`EmblemWeave-v0.1.47-linux-x64.tar.gz`](https://github.com/XiONDiGiTaL/EmblemWeave/releases/download/v0.1.47/EmblemWeave-v0.1.47-linux-x64.tar.gz). The [0.1.47 changelog](docs/changelog/0.1.47.md) covers RecompLauncher build output in `{data}`, the hook-site fix that stopped a code mod being asked for a rebuild it already had (GameBanana 743476), `nxp.host`, and a defined order for two mods at one hook site. Earlier release notes remain in the [changelog index](docs/changelog/README.md), including the [0.1.46 release material](docs/changelog/0.1.46.md).

**Platform notes and known limits**

- **Windows:** the 0.1.47 package carries the prebuilt runtime; players only need the launcher. Visual Studio C++ Build Tools and the Windows SDK are needed only by developer builds from a source checkout.
- **Linux:** the 0.1.47 package includes the native Linux engine. The native Linux engine built and ran during validation on 2026-12-14 (first frame at 3.5 s, title scene at 19.8 fps, audio up, no engine errors). Gameplay was verified earlier on both platforms (native Linux on 2026-12-12: cutscenes, character creator, tutorial battle, saves; Windows on 2026-12-09/10: battles, cheats) but was not repeated on that revision, so those records apply to the builds that were played. Windows DLL code mods still cannot load in the native Linux runtime; packages can carry a Linux `.so` selected automatically, and Trinity ships an inspector plus eight Linux source ports, but live gameplay with a ported code mod has not been verified yet. Read [Linux](docs/LINUX.md) and the [native Linux 0.1.47 validation page](docs/evidence/0.1.47/NATIVE_LINUX_0147_VALIDATION.md) before using the Linux build.
- **Known limits:** field limitations documented for 0.1.42 (#37, #41, #75, #77, #78, #79) still apply, and the #117 replay chapter-select back-out remains untested. See the [0.1.42 changelog](docs/changelog/0.1.42.md), the [current status](docs/STATUS.md#current-status) and the [changelog index](docs/changelog/README.md) for the full record.

## Documentation

| | |
| --- | --- |
| 🚀 **Start here** |  |
| [Overview](docs/OVERVIEW.md) | What EmblemWeave does, the engine underneath, and the feature list. |
| [Documentation hub](docs/GUIDES.md) | Task-first index for the launcher, F1 menu, saves and troubleshooting. |
| [Launcher guide](docs/LAUNCHER_GUIDE.md) | Step-by-step first run, build, Play, saves, mods and updates. |
| [F1 menu guide](docs/F1_MENU_GUIDE.md) | The engine's in-game settings overlay, tab by tab, and how it differs from F10. |
| [Install and play](docs/INSTALL.md) | Download, unzip, choose your dump, build once, play. |
| [Using EmblemWeave](docs/USAGE.md) | The rail of pages and the full page-by-page guide. |
| [Troubleshooting](docs/TROUBLESHOOTING.md) | When the build or the game stops, and how to report it. |
| [Save recovery](docs/SAVE_RECOVERY_GUIDE.md) | An old save the game does not read: use it, keep it as a profile, or recover a stamped slot. |
| [Save editor](docs/SAVE_EDITOR.md) | Editable fields, checksum and native-frame validation, `.orig` restore and known limits. |
| [Mod information cards](docs/MOD_INFO_CARDS.md) | GameBanana hover cards, the local metadata cache, Trinity's bundled card and fallbacks. |
| 🛠️ **Build and run** |  |
| [System requirements](docs/REQUIREMENTS.md) | Hardware, Windows and Linux requirements, and the build tools the game needs. |
| [Building from source](docs/BUILDING.md) | The launcher, the command-line tools and the engine build. |
| [How the recompilation works](docs/ARCHITECTURE.md#how-the-recompilation-works) | The pipeline, the stages and what each piece owns. |
| 📊 **Status** |  |
| [Current status](docs/STATUS.md#current-status) | The game is playable, and this page covers what was measured and what is next. |
| [Development snapshot](docs/DEVELOPMENT.md) | Historical playable-build measurements, engine integration and earlier limitations. |
| [Roadmap](docs/ROADMAP.md) | What is planned next, in priority order. |
| [Changelog](docs/changelog/README.md) | What changed in each release, newest first. |
| [0.1.43 release notes](docs/changelog/0.1.43.md) | Historical release notes and the verification limits recorded at the time. |
| [Screenshots](docs/SCREENSHOTS.md) | The launcher's pages, from the current source tree. |
| 📚 **Reference** |  |
| [Key capabilities](docs/CAPABILITIES.md) | The deeper technical capabilities behind the feature list. |
| [Trinity Core](docs/TRINITY.md) | The managed plugin layer, in-launcher updates, verification and runtime evidence. |
| [GameBanana main-menu entry](docs/GAMEBANANA_MENU.md) | The opt-in main-menu entry, the DLC/eShop text and the browser action. |
| [Engine](docs/ENGINE.md) | The engine research log and the supporting Rust crates. |
| [Graphics](docs/GRAPHICS.md) | Upscalers, frame generation and ReShade. |
| [Performance](docs/PERFORMANCE.md) | Measured performance and the hardware matrix. |
| [Linux](docs/LINUX.md) | Native Linux installation, compatibility, and known limitations. |
| [Proton validation](docs/PROTON_VALIDATION.md) | The Steam-desktop test for Play through Proton, and the evidence it collects. |
| [Security](docs/SECURITY.md) | What the launcher runs and reaches, and how to report a problem. |
| 📁 **Project** |  |
| [Legal](docs/LEGAL.md) | Not affiliated with Nintendo or Intelligent Systems; no game code, assets or keys. |
| [Terms](docs/TERMS.md) | Disclaimer, acceptable use and contributions. |
| [Copyright and takedown](docs/DMCA.md) | Copyright notices, the host DMCA process and the project's takedown policy. |
| [Privacy](docs/PRIVACY.md) | What stays on your PC and what the report bundle contains. |
| [Credits](#credits) | The people and projects behind EmblemWeave. |

### Experimental web runtime

This repository also contains an in-progress browser port under [`web/`](web):
the fefw-recomp runtime compiled to wasm64 with Emscripten and a WebGPU NVN
backend, presented in Chrome. It is separate from the Windows/Linux desktop
releases and their support status. See [web/c1/README.md](web/c1/README.md) for
the platform backend, build and run notes, and [web/c2/README.md](web/c2/README.md)
for the WebGPU backend and page presenter.

## Project copies

The canonical repository and releases are on GitHub. The other repositories are source mirrors; the fallback is a static copy of the project site.

| Where | What it is |
| --- | --- |
| [GitHub](https://github.com/XiONDiGiTaL/EmblemWeave) | Canonical source, releases and issue tracker. |
| [GitLab](https://gitlab.com/XiONDiGiTaL/emblemweave) | Source mirror. |
| [GitGud](https://gitgud.io/xiondigital/EmblemWeave) | Source mirror. |
| [SourceCraft](https://sourcecraft.dev/xiondigital/emblemweave) | Source mirror. |
| [Disroot](https://git.disroot.org/XiONDiGiTaL/EmblemWeave) | Source mirror. |
| [GitFlic](https://gitflic.ru/project/xiondigital-mirror/emblemweave) | Source mirror. |
| [Project site](https://xiondigital.net/EmblemWeave/) | Project page and release links. |
| [Fallback site](https://emblemweave.xiondigital.workers.dev) | Static copy of the project page outside GitHub. |
| [Releases](https://github.com/XiONDiGiTaL/EmblemWeave/releases) | Windows and Linux x64 downloads, prereleases and release notes. |

## Disclaimer

EmblemWeave contains no game code, no game assets, no firmware and no keys, and downloads none of them. It does not provide decryption keys, circumvention instructions or links to game content. You need your own legally obtained copy of the game, and you are responsible for using it lawfully where you live. It is not affiliated with, endorsed by or supported by Nintendo or Intelligent Systems; the names identify the software it interoperates with. The launcher is GPL-3.0-only; the engine keeps its own GPL-3.0 license and notices, and third-party components keep theirs. See [Legal](docs/LEGAL.md), [Terms](docs/TERMS.md) and [Copyright and takedown](docs/DMCA.md). This documentation is not legal advice.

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

Copyright © 2026 [XiØN](https://github.com/XiONDiGiTaL). EmblemWeave is free software under the GNU General Public License,
version 3 ([LICENSE](LICENSE)). Third-party code
keeps its own license; [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md) lists it.
