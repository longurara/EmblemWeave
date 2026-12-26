# Chrome-native port plan (WebAssembly + WebGPU)

Status: **planning + C0 spike in progress** (branch `web/chrome-wasm`). This page records the agreed
architecture for running *Fire Emblem: Fortune's Weave* inside desktop Chrome, with the game's own
lifted code executing in the page rather than a video stream from a native process.

## 1. Agreed workflow

1. **On the user's PC (native):** EmblemWeave reads the user's own dump (update 131072), lifts the
   modules with `nxrecomp`, compiles the lifted C++ to WebAssembly with Emscripten/clang, translates
   shaders for WebGPU, and writes a **compiled folder** (`web-build/`).
2. **In Chrome:** the page loads `web-build/` and runs the game: Wasm threads for guest code,
   WebGPU for rendering, AudioWorklet for sound, WebCodecs for movies, browser input.
3. The PC step is repeated only for a new game update / code mod / shader change, not on every run.

```text
web-build/                         # built locally from the user's dump; not redistributed
  index.html
  app.js, worker.js                # JS glue + pthreads workers
  emblemweave.wasm                 # runtime + lifted game modules
  shaders / shader cache           # WGSL / translated pipeline data
  manifest.json                    # build id, hashes, limits, version
```

The compiled folder contains game-derived code and must stay local/private. The **RomFS (27 GiB)**,
DLC, saves and mods are not part of it; Chrome reads them at run time from:
- a local EmblemWeave agent serving range reads (recommended; also serves `web-build/` with the
  required headers), or
- the local dump folder chosen through the File System Access API (Chrome desktop).

Serving requirements:
- Never `file://`: wasm pthreads need `SharedArrayBuffer`, which needs cross-origin isolation.
- Serve over `http://127.0.0.1` or HTTPS with `Cross-Origin-Opener-Policy: same-origin` and
  `Cross-Origin-Embedder-Policy: require-corp`.

Target browser: desktop Chrome only (Windows first, then Linux). Minimum stable Chrome version to
be pinned by the first release; C0 tested Chrome 159.0.8154.113.

## 2. C0 spike results (2026-12-26)

See [`web/c0/README.md`](../web/c0/README.md) for commands and raw output. Summary:

- `rtld` lifted at low base `0x04000000`: 44 functions / 2,404 instructions / **0 untranslated**.
- Lifted C++ compiles and links with Emscripten 7.0.5 as **wasm32 and wasm64**; both pass in Node and
  in headless Chrome 159 with pthreads (`crossOriginIsolated=true`).
- Chrome 159 headless exposes WebGPU on this PC (Intel Xe LPG): `requestDevice=OK`, 24 features
  including subgroups, subgroup-size-control, timestamp-query, depth-clip-control,
  dual-source-blending, texture-compression-bc, maxImmediateSize=64; limits captured in
  `web/c0/gpu_probe.html` output (`maxBufferSize` 2 GiB, `maxBindGroups` 4, etc.).
- `subsdk2` scale probe: 131,391 instructions → 2.3 MB wasm objects, 36.6 s single-process compile,
  linked wasm ~1.98 MB ⇒ rough projection **150–160 MB wasm** for all ~9.8M instructions before
  runtime/JS (estimate only).
- Growable pthreads memory works in Chrome for wasm32 and wasm64 at 256 MiB; real game ceiling not
  yet measured.

### Memory-model decision (open)

The shipping runtime is **identity mapped**: guest pointers are host pointers, with `kMainBase =
0x7100000000`, heap at `0x7800000000` (12 GiB reservation/6 GiB default), stacks/kernel up to
`0x7E00000000`, plus alias views. `recomp/include/nxrecomp/ctx.h` dereferences guest addresses
directly. WebAssembly linear memory is a flat, zero-based address space; wasm32 caps at 4 GiB and
wasm64 (Chrome) is practically capped well below the 480+ GiB needed to place `0x7100000000`
identity-mapped. A high guest base cannot be mapped directly.

Candidate models to decide in C0:
1. **Low rebased guest address space**: lift modules with low bases (as in the spike) and reserve a
   compact guest layout inside wasm linear memory; runtime HLE keeps direct pointer casts. Requires
   rebasing every guest-address constant, hook/site address, hard-coded patch/HLE address and
   memory-subsystem API; must keep the Emscripten host heap and guest arena from colliding (custom
   allocator/split layout). Could use wasm32 if committed guest memory fits 4 GiB, otherwise wasm64
   (~16 GiB Chrome practical limit to verify).
2. **Translated guest addresses**: keep 64-bit logical guest addresses and route all guest memory
   accesses through accessors (generated code already uses `rd*`/`wr*`/atomics helpers, but runtime
   HLE/services dereference pointers directly in many places). Costs a translation step per access
   and a large runtime refactor, but decouples guest layout from wasm offsets and supports sparse
   regions without rebasing hook/patch addresses.
3. **Alias/mapping emulation**: `MapMemory`/heap aliases and GPU pool imports currently rely on OS
   virtual-memory aliasing and `VK_EXT_external_memory_host`. WebGPU has no external host-memory
   import; pool/texture resources need staging copies or logical-copy mappings under either model.

This model must be proved on a module that uses `.rodata`/`.data` and with runtime allocators active
before C1 begins; it is the main G1 gate.

## 3. Workstreams

### 3.1 Platform + runtime (C1)
- Add `engine/fefw-recomp/runtime/src/platform/web/` behind `nxrt/platform.h` (146 API entries):
  Emscripten pthreads, clocks, virtual FS, logging/traps, no Win32/POSIX process/memory APIs.
- Replace `src/platform/win32|posix`-only assumptions, Windows-only diagnostics/media, XAudio2 with
  web equivalents or explicit "unavailable" reporting (the Linux port is the template for keeping a
  platform boundary without `#ifdef` call-site sprawl).
- Guest memory subsystem and loader adapted to the chosen model; module images loaded from agent.
- C++ runtime built with Emscripten (`-pthread`, exceptions policy to decide; generated guest code
  already builds with `-fno-exceptions -fno-rtti`).

### 3.2 Renderer: NVN2/Vulkan → WebGPU (C2)
- Keep the NVN2 front end; add a WebGPU backend (`webgpu.h` via Emscripten/Dawn or wgpu-native wasm).
- Rewrite the Vulkan replay layer: command encoding, bind groups (≤4 groups), render passes
  (dynamic rendering → fixed pipelines), buffers/textures, samplers, compute, canvas present.
- Shader path: SPIR-V → WGSL (Naga/Tint) or emit WGSL from the translator; replay the full shader
  corpus and classify unsupported blocks. See [`web/c0/vulkan_webgpu_matrix.md`](../web/c0/vulkan_webgpu_matrix.md)
  for the feature gap list (descriptor indexing, fragment shader interlock, geometry shaders,
  occlusion queries, external memory, custom border color, sparse memory, etc.).
- Texture pipeline: block-linear emulation in compute, ASTC transcode to BC/RGBA (desktop Chrome
  exposes BC, not ASTC), no `VK_EXT_external_memory_host` copies; persistent pipeline cache in OPFS.
- Vendor extras (DLSS, FSR, XeSS, frame generation, ReShade, HDR metadata/low-latency extensions) are
  out of scope for the browser build unless a specific feature has a portable WebGPU implementation.

### 3.3 Audio, video, input (C2)
- Replace XAudio2/SDL3 sink with `AudioWorklet` ring buffer (48 kHz); PCM mixing remains in wasm.
- Movies: WebCodecs `VideoDecoder` (AV1/VP9 in Chrome) feeding WebGPU textures; dav1d.wasm fallback
  only if needed. Sync with game clock/audio.
- Input: Gamepad API + Keyboard + Pointer Lock + `vibrationActuator`; map to the existing runtime
  input/HID layer; drop SDL3/XInput.
- Browser fullscreen/pointer lock replaces window modes; frame pacing via rAF + runtime limiter.

### 3.4 Filesystem, saves, mods, cheats (C1–C3)
- Virtual FS bridge: agent HTTP range reads (RomFS/zstd archives, DLC, movie/audio files) and OPFS /
  IndexedDB caches; keep save format byte-compatible; export/import.
- RomFS mods work as a VFS overlay; code mods (`.dll`/`.so`) cannot load in wasm and stay desktop-only.
- Built-in runtime hook cheats can remain; external process-memory cheats / Cheat Engine tables
  cannot work from a browser sandbox.
- Save profiles/save editor can run through the agent or as wasm UI.

### 3.5 Build pipeline ("Build for Web") (C4)
- Extend the launcher/agent with a web build target: lifter with web bases + Emscripten compile of
  six modules + runtime, shader translation cache, manifest, and artifact copy into `web-build/`.
- Reuse the existing launcher job/log/cancel orchestration; add toolchain provisioning for
  Emscripten/clang wasm and a wasm-target `NxRecomp.cmake` path.
- Never distribute prebuilt wasm containing game code; build artifacts stay in the user's run folder.

## 4. Phases and gates

| Phase | Deliverable | Exit gate |
|---|---|---|
| **C0** (in progress) | Spike scripts, capability matrix, adapter/memory probes, memory-model decision | G1 memory model proved on real module data + allocator; G2 shader corpus mostly translates; G3 wasm size/load acceptable; G4 Chrome adapter supports the required subset |
| **C1** | `platform/web`, wasm nxrt, loader reaching runtime logs in Chrome | Init/log path reaches first GPU/service call in Chrome; unit tests for platform/memory |
| **C2** | WebGPU renderer + shader path + audio/video/input | Title screen rendered with audio in Chrome on reference PC |
| **C3** | Gameplay fixes + optimization + FS/save round-trip | Opening cutscenes, character creator, tutorial battle playable at ≥30 fps 1080p; saves load/write |
| **C4** | One-click Build-for-Web, PWA shell, CI, diagnostics, docs/GPL/legal | Clean PC builds from dump and plays in Chrome; documented feature limits |

Rough effort from the planning pass: ~12–20 months for 2–4 senior developers; C0 may kill or reshape
the plan if the memory model or shader coverage fails.

## 5. Risks and non-goals

- Guest-memory model and WebGPU feature gaps are the two make-or-break risks.
- Full-game wasm size (~150–160 MB estimate) and V8 JIT/load time are not yet measured; full `main`
  needs its ZBIC-compressed NSO prepared before lifting.
- Chrome-only: memory64, WebGPU and SharedArrayBuffer require a modern Chrome; no Firefox/Safari
  commitment. Requires COOP/COEP and a secure context/localhost server.
- Not portable to the browser without rewrite: native code mods, external upscalers/frame generation,
  ReShade, process-memory cheats, vendor SDK paths.
- Legal/privacy: no game data or compiled game code on public servers; all lifting/compiling/loading
  stays on the user's machine; dump is read-only.
