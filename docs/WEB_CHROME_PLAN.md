# Chrome-native port plan (WebAssembly + WebGPU)

Status: **C0 spike complete; C1 platform/runtime slice runs the lifted six-module game boot to its main loop in Chrome with audio; C2 WebGPU `be::gpu` backend replaced the stub and the game presents opaque WebGPU clear frames to the visible canvas via web/c2/presenter.js** (branch `web/chrome-wasm`). Shaders/draws/textures are next. This page records the
agreed architecture for running *Fire Emblem: Fortune's Weave* inside desktop Chrome, with the game's own
lifted code executing in the page rather than a video stream from a native process. See
[`web/c0/README.md`](../web/c0/README.md) and [`web/c1/README.md`](../web/c1/README.md) for evidence.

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
- Two generated-code memory models both pass in Node and Chrome (wasm32 + wasm64 + pthreads):
  identity low-base pointers, and the opt-in `NX_GUEST_TRANSLATED` model in
  `recomp/include/nxrecomp/ctx.h` (generated loads/stores go through `nx_guest_host()` into a guest
  arena; rtld kept at its original base `0x7700000000` for the test).
- `prepare_exefs.py` unpacks the ZBIC `main` (35,345,176 bytes, build ID `DB93B012…`); full `main`
  lift: **90,551 functions, 6,710,769 instructions, 0 untranslated**, 153 shards, 189.4 s wall, 398.6 MB
  C++ (422.3 MB including tables/caches). Compile probe: 154 TUs, **385.8 s** on 6 workers, 0 failures,
  122.6 MB objects. Standalone link: **142.5 s → 106.01 MB `.wasm`** for `main` code alone (no runtime,
  `--no-gc-sections`).
- Chrome 159 headless exposes WebGPU on this PC (Intel Xe LPG): `requestDevice=OK`, 24 features
  including subgroups, subgroup-size-control, timestamp-query, depth-clip-control,
  dual-source-blending, texture-compression-bc, maxImmediateSize=64; limits captured in
  `web/c0/gpu_probe.html` output (`maxBufferSize` 2 GiB, `maxBindGroups` 4, etc.).
- `subsdk2` scale probe: 131,391 instructions → 2.3 MB wasm objects, 36.6 s single-process compile,
  linked wasm ~1.98 MB ⇒ rough projection **150–160 MB wasm** for all ~9.8M instructions before
  runtime/JS (estimate only; main is currently compiling to refine it).
- Growable pthreads memory works in Chrome for wasm32 and wasm64 at 256 MiB; real game ceiling not
  yet measured.

### Memory-model status

The shipping runtime is **identity mapped**: guest pointers are host pointers, with `kMainBase =
0x7100000000`, heap at `0x7800000000` (12 GiB reservation/6 GiB default for Switch2), stacks/kernel
up to `0x7E00000000`, plus alias views. `ctx.h` dereferenced guest addresses directly. WebAssembly linear
memory is zero-based; wasm32 caps at 4 GiB and Chrome memory64 cannot practically place a base at
`0x7100000000` (hundreds of GiB). A high guest base cannot be mapped directly.

C0 has now prototyped two candidate models on real lifted code:
1. **Low rebased guest address space**: works for generated code (rtld at `0x04000000`), but the host
   allocator/guest arena collision in Emscripten linear memory and runtime constants/hooks still need
   solving.
2. **Translated guest accesses (`NX_GUEST_TRANSLATED`)**: `ctx.h` sends generated loads, stores,
   vector moves and atomics through `nx_guest_host(a) -> nx_guest_ram + (a - nx_guest_ram_bias)`,
   keeping original guest addresses and a separately allocated arena; verified on rtld with base
   `0x7700000000` in Chrome (wasm32/wasm64, pthreads). This is the **current leading candidate**
   because it avoids mapping at high addresses and keeps hooks/site/game addresses unchanged. Its
   open cost is porting runtime HLE/services that dereference guest pointers directly (e.g.
   `mem/memory.cpp`, `kernel/svc_memory.cpp`, `gfx/nvn/nvn_cmdq.cpp`, media/services) to guest
   accessors, and emulating `heap_alias`, `MapMemory` and GPU external-memory imports (WebGPU has no
   host-memory import; pools need staging copies / logical mappings).
3. `MapMemory`/alias behavior still needs a copy or page-table design under either model.

The choice must be locked with a runtime-wide accessor audit before C1; G1 remains open on that
audit, `.rodata`/`.data` mapping through the chosen model, and the real committed guest-memory
ceiling.

## 2b. C1 progress: `platform/web` host services (2026-12-26)

- `engine/fefw-recomp/runtime/src/platform/web/platform_web.cpp` implements the host-service half of
  `nxrt/platform.h` with Emscripten pthreads, clock_gettime/nanosleep, Emscripten VFS POSIX file
  calls, a software page table for reserve/commit/protect, in-page named mutexes, a BigInt-safe
  `crypto.getRandomValues` bridge and browser hardware/memory queries.
- `runtime/CMakeLists.txt` selects `src/platform/web` when `EMSCRIPTEN` and adds the required
  pthread/PROXY_TO_PTHREAD/EXIT_RUNTIME flags. Verified: Emscripten CMake configure + Ninja build of
  `nxrt_platform_tests` succeeds (`work/web-c1/cmake-platform`).
- `web/c1/run_platform_selftest.ps1` compiles the upstream `platform_selftest.cpp` for wasm32 and
  wasm64 and runs it in Chrome 159: **0 failure(s) on both** (memory reserve/protect round trip,
  sleep timing, pthread condition variable handoff, VFS files including positioned I/O/truncate/
  rename, named mutex, random bytes, topology/snapshot).
- Guest-image `.data`/placement proof: `web/c1/run_guest_data_test.ps1` maps a relocated rtld image
  (65,544 bytes, base `0x7700000000`, 8 relocations applied) into the translated arena and runs lifted
  `rtld+0x1c64` in Chrome wasm32 and wasm64; guest data word at `0x7700010000` changes `0 → 1` with no
  traps (`GUEST DATA TEST: PASS`).
- Runtime cast audit: `web/c1/audit_guest_ptr_casts.py` now reports **86 candidate files / 391 candidate
  lines** (down from 106 / 514; rough, includes host-pointer false positives) in
  `web/c1/RUNTIME_ACCESSOR_AUDIT.md`; remaining real hits are mostly the gfx/NVN library, audren
  command spans and fefw play hooks.
- `nxrt` core compiles for wasm64: `web/c1/build_nxrt_wasm64.ps1` builds `libnxrt.a` (106 objects,
  7.44 MB) in 332/332 Ninja steps, 0 failures, with `NXRT_BUILD_GFX=OFF`, tests off, dav1d/libvpx
  off. Wasm32 is not viable as-is because guest-facing audren/mod_nxp struct layouts assume 64-bit
  pointers (`static_assert` failures); wasm64 matches the native ABI and is the runtime target.
  Portable fixes: `memory.cpp` Wine check now `_WIN32`-only; audren SSE2 round guarded with scalar
  `std::nearbyint` fallback.
- Paged wasm64 guest-memory backend: `platform_web.cpp` now implements a 64 KiB chunk page table
  (`[0x6000000000, 0x8000000000)`, 16 MiB lazily allocated) with `reserve_fixed`, chunked
  commit/decommit/protect, page queries, and `Section` primary/alias views sharing host chunks
  (`heap_alias`/`MapMemory` semantics). Generated code compiled with `-DNX_GUEST_PAGED` uses
  `nx_guest_page_table` through **outlined** `nx_guest_ld*/st*`/`nx_guest_read/write` helpers in
  `platform_web.cpp` (one call per access; inline page-table walks bloated objects ~6x). `write_watch_web.cpp` is an inert write-watch backend (wasm
  has no page protections/faults): `arm`/`guard` report false so callers fall back, never trusting a
  stale cache. Evidence: `web/c1/run_paged_memory_test.ps1` (fixed mapping + lifted rtld code under
  the page table, primary/alias section sharing, decommit/recommit through alias, unmap/destroy →
  `PAGED MEMORY TEST: PASS`).
- **Executable `nxrt` boot smoke in Chrome**: `web/c1/run_nxrt_boot_smoke.ps1` links
  `nxrt_boot_smoke.cpp` against the real `libnxrt.a` (rebuilt with `-pthread`) and runs:
  `mem::init=1`, `heap_create=1`, `heap_commit=1` (128 KiB), guest heap writes through
  `nx_guest_host` at `0x7800000000` (`[0]=0x5A`, `[0x1FFF0]=0xA5`), `is_mapped(committed)=1`,
  `is_mapped(above)=0`, `heap_decommit/heap_commit` and clean `mem::shutdown()` →
  `NXRT BOOT SMOKE: PASS`.
- Chunk-boundary-safe guest accessors: `ctx.h` gained `nx_guest_read`/`nx_guest_write` splitting at 64 KiB chunks;
  `rd*/wr*`, `rdv/wrv`, `nx::ld/st`, cxx_ldst vectors and inline HLE memory/string routines use them.
  `web/c1/run_chunk_boundary_test.ps1` passes 20/20 checks in Chrome wasm64 (`CHUNK BOUNDARY TEST: PASS`).
- Runtime guest accessors + loader: `runtime/include/nxrt/guest_memory.h` wraps `nx_guest_host/read/write/load/store/copy/fill/cstr`;
  wasm64 runtime builds with `-DNX_GUEST_PAGED`; `loader/module.cpp` and `kernel/svc_memory.cpp` are converted to these accessors.
  `web/c1/run_nxrt_loader_smoke.ps1` loads the raw `rtld` NSO through `module_load_nso_memory`, maps text via guest
  accessors, runs `module_link_all` (10 relocs, 8 relative, 0 unhandled), verifies the rtld DT_RELR restore path
  (`slot[0x4198]=0x10048`) and the host relocation write path (`slot[0x4198]=0x7700010048` with `rtld-probe`), unloads
  and shuts down → `NXRT LOADER SMOKE: PASS`.
- Runtime init / boot smoke (2026-12-26): `web/c1/run_nxrt_runtime_smoke.ps1` links `libnxrt.a` + zstd + SDL3
  static libs + `fefw_hle.cpp` + the **154 wasm64 `NX_GUEST_PAGED` objects of lifted `main`** (90,551 functions,
  150.2 MB objects, 295 s built by `web/c1/compile_lifted.py`). With the uncompressed ExeFS preloaded in MEMFS it
  registers a Switch 2 game Info, runs `nxrt::init(services=true)` (**30 HLE thunks**), invokes **SVC QueryMemory
  (0x06)**, calls three real `core/switch2.cpp` HLE handlers with guest buffers (`nv::GetGraphicsMemoryInfo`
  → zeroed=1, `vi::QueryDisplayBufferMaxResolution` → value=3 rc=0, `vi::OpenDefaultDisplay` → non-null ptr rc=0),
  then real IPC over guest memory: **ConnectToNamedPort (0x1F)** + **SendSyncRequest (0x21)** with CMIF messages
  built by `hipc::build` in a guest TLS page for `hid` (`Set/GetNpadCommunicationMode` → 2) and `pl:u`
  (`GetSize(0)` → 0, `GetSharedMemoryAddressOffset(0)` → 8, building the font `ServiceSharedMemory` through guest
  accessors). It loads **all six NSOs** from `/exefs` at their console bases, registers lifted `main` with
  `nxmodule_register` (90,551/90,551 functions), links **287,544 relocations** (16,891 module-to-module, 30 HLE,
  54 weak null, 0 logging stubs, 1 unhandled in subsdk0; `rtld.slot[0x4198]=0x10048`,
  `nvnBootstrapLoader=0x75006af7c0`), calls three lifted `main` functions in Chrome (`f_7100000020`,
  `f_710000eaa0` reading 0x1122334455667788, `f_7100017f60` incrementing a guest u32 41→42), prints the summary
  (`svc: 7 calls, 3 distinct`, `nn::hid::IHidServer: 2 requests`, `pl:u: 2 requests`) and shuts down →
  `NXRT RUNTIME SMOKE: PASS` (264 s end-to-end; wasm 122.5 MB, preloaded data 88.1 MB).
- Outlined paged accessors: `ctx.h` `NX_GUEST_PAGED` `rd*/wr*` call `extern "C"` `nx_guest_ld*/st*` helpers in
  `platform_web.cpp` (chunk fast path + split fallback) and `nx_guest_read/write` are out-of-line; shard objects
  went from ~6 MB (inline walk) to ~1.07 MB, compile 295 s for 154 TUs. Chunk-boundary and paged-memory tests still
  pass (`CHUNK BOUNDARY TEST: PASS`, `PAGED MEMORY TEST: PASS`).
- Accessor conversion batch (audit 86 files / 391 lines): `services.h` buffer helpers, `misc.cpp`, `fs.cpp`,
  `core/switch2.cpp`, `services/{time,pl,hid,audio,audio_out,am,vi_nv}.cpp`, `kernel/{kernel_sync,thread,
  busy_mutex,svc_thread,svc,svc_ipc,svc_memory}.cpp`, `ipc/ipc.cpp`, `timestep.cpp`, `eh/{typeinfo,unwind}.cpp`,
  `units.cpp`, `cheats.cpp`, `games/fefw/fefw_hle.cpp`, media `video_codec.cpp` / `movie_vdec.cpp` (decoders off
  in the web build). Shared-memory rings/LIFOs, TLS init, IPC message buffers and `GuestPtr`-free HLE code now go
  through `nxrt::guest::*`.
- Still missing/next: compile + register lifted `rtld`/`sdk`/`subsdk0`/`subsdk1`/`subsdk2` (only `main` has a
  wasm64 paged build; `rtld` and `subsdk2` lifts exist at their real bases), enter `rtld`, run module init and HLE
  services; convert `src/gfx/nvn/*`, `audren` `GuestPtr/GuestSpan` and `games/fefw` hooks; build `nxrt_gfx` + WebGPU
  renderer/NVN backend, audio/video/input and RomFS/save VFS. WebAssembly page protections/write-watch are
  unavailable: `write_watch_web` is inert and `heap_decommit` protection is bookkeeping only.

### 2c. Lifted six-module boot + RomFS/audio/NVN-front-end milestone (2026-12-26)

- `web/c1/run_nxrt_lifted_boot.ps1` + `nxrt_lifted_boot.cpp` load/register/link all six wasm64 lifted
  NSOs (149,636 functions) and enter lifted `rtld`; modules init (`nn::oe`, `nn::fs`, `nn::vi`, `am`,
  `hid`, `audren`) run and the game reaches its main loop (verified in headless Chrome 159: no traps,
  31+ guest threads, command buffers recorded each frame, audio sink at 48 kHz stereo; the boot smoke
  ends through a 20 s diagnostic deadline with `NXRT PROCESS EXIT code=124`, and a 180 s run stayed clean).
- **RomFS**: `web/c1/make_romfs_manifest.py` lists the user's local dump into a compact manifest;
  `fs_romfs.cpp` builds the same RomFS tables in browser memory, `fs_volume.cpp` serves the read-only
  IFileSystem from the image, and `platform_web.cpp` fetches file bytes on demand from the local agent
  `/__romfs/<path>` with synchronous HTTP Range requests (`web/c0/serve.py`). Nothing from the dump is
  embedded in the build.
- **NVN front end (stub GPU)**: `web/c1/compile_nvn_web.py` compiles the NVN HLE/builder/device/memory/
  texture/program/command-recording front end + `nvn_gpu_stub.cpp` for wasm64 (no Vulkan); paged memory
  adaptation in `nvn_web_mem.h`, `nvn_abi.h`, `api_*.cpp`, `api_texture.cpp` and `nvn_objects.cpp`.
  `nvnBootstrapLoader`/`nvnDeviceGetProcAddress` resolve every entry point.
- Paged-runtime fixes: NEON `v_ldn/v_stn`, audren guest-stream accesses, thread-name cstr, `fs.cpp`
  path-length bug, wasm EH for thread exit, 2 MiB pthread stacks. Full details and caveats in
  `web/c1/README.md`.
- Next (C2): implement the real `be::gpu` WebGPU backend over the recorded `CmdList` commands, shader
  translation path (Maxwell -> SPIR-V cache -> WGSL), texture upload/de-tiling (BC/ASTC), canvas
  present/input; then video decode and save persistence.

### 2e. C2 WebGPU NVN backend + visible canvas presenter (2026-12-26)

`engine/fefw-recomp/runtime/src/gfx/nvn/nvn_gpu_webgpu.cpp` replaces `nvn_gpu_stub.cpp` in the wasm NVN
object set and implements the `nvn_gpu.h` boundary over recorded `CmdList` records: it walks lists
(`CallCommands` included), tracks `SetRenderTargets`, replays `ClearColor`/`ClearTexture`, creates
`WGPUTexture`s for display textures and clears them in WebGPU render passes; with a direct worker device it
also presents via a WGSL fullscreen blit pipeline. `wg_pre.js`/`wg_post.js` preinitialize the WebGPU device
in the tagged main pthread worker for `run_webgpu_probe.ps1` (and work around emdawnwebgpu's wasm64
`importJsDevice(0)` BigInt bug by importing via `0n`).

`wg_block_probe.cpp` confirms a Chrome constraint: when wasm `main()` blocks the main pthread worker forever
(the lifted game loop), WebGPU canvas swaps submitted from that worker never commit to the page canvas because
canvas rendering updates run on the worker event loop. The game boot therefore uses page-side presentation:
`web/c2/boot_shell.html` sets `window.__NxUsePresenter = true`, loads `web/c2/presenter.js` (page WebGPU
device/canvas + rAF loop + the same WGSL blit), and the wasm backend posts `{w,h,r,g,b,a}` frames on
`BroadcastChannel('nxrt-nvn-webgpu')` on every `nvnQueuePresentTexture`. The 20 s boot smoke
(`run_nxrt_lifted_boot.ps1`) logs `C2 PRESENTER: first frame rendered`, 720 presents, and exits via the
deadline marker with 0 C++ exceptions. `web/c2/verify_canvas.mjs` takes a 1x1 CDP screenshot of the canvas
centre and decodes the PNG: pixel `[0,0,0]` on a magenta CSS background proves an opaque WebGPU frame is
visible. The direct-worker probe path (`run_webgpu_probe.ps1`) keeps passing with `canvas pixel(40,30)=[25,140,64,255]`
and also passes the 1x1 CDP screenshot check. Details and commands are in `web/c2/README.md`.

Remaining C2 work: Maxwell shader cache (Ryujinx harness + SPIR-V->WGSL via Naga/Tint), full draw/pipeline/
descriptor replay, texture decode/de-tiling/upload, input, WebCodecs video, persistent saves.

### 2d. C2 WebGPU foundation (2026-12-26)

`web/c2/run_webgpu_probe.ps1` compiles `web/c2/wg_probe.cpp` with Emscripten `--use-port=emdawnwebgpu`
(Dawn C API, wasm64) and runs it in Chrome 159 with `-pthread -sPROXY_TO_PTHREAD=1
-sOFFSCREENCANVAS_SUPPORT=1 -sOFFSCREENCANVASES_TO_PTHREAD=#canvas`. The shell sets
`Module.canvas = document.getElementById('canvas')`; Emscripten transfers it to the main pthread worker
as an `OffscreenCanvas`, the probe creates instance/adapter/device/surface, clears the canvas in a WebGPU
render pass and presents. The page samples the presented frame (`drawImage` + `getImageData`) and the
probe passes with `canvas pixel(40,30)=[25,140,64,255]` (`clearValue 0.10,0.55,0.25,1.0`). This proves
the C++ WebGPU/C++ runtime path the NVN `be::gpu` back end needs; the back end itself, Maxwell→WGSL shader
cache, texture upload/de-tiling and canvas integration remain to be implemented (details in
`web/c2/README.md`).

## 3. Workstreams

### 3.1 Platform + runtime (C1, in progress)
- `src/platform/web/platform_web.cpp` exists and passes `platform_selftest` in Chrome (wasm32 and
  wasm64); CMake selects it for `EMSCRIPTEN` (see section 2b and `web/c1/README.md`).
- Still to do: replace stub `reserve_fixed`/`Section` with the guest memory subsystem (translated
  arena / copy-on-alias), adapt the full `nxrt` CMake/source lists for wasm, and bridge the VFS.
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
| **C1** (in progress) | `platform/web`, wasm nxrt, loader reaching runtime logs in Chrome | Platform selftest; paged memory; `nxrt::mem` smoke; rtld loader smoke; runtime smoke: `nxrt::init` (30 HLE thunks), QueryMemory, 3 HLE handlers, IPC SVCs for `hid`/`pl:u`, all six NSO load/link (287,544 relocs), lifted `main` registered (90,551 funcs) and three lifted memory-touching functions executing in Chrome. Remaining: lifted rtld/sdk/subsdk execution + module init, gfx/nvn/audren accessors, WebGPU/audio/video/FS backends |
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
