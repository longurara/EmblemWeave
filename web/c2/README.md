# C2 — WebGPU NVN backend (wasm64, Chrome)

Status: **the NVN `be::gpu` boundary is now a WebGPU backend (no longer the no-op stub) and the lifted
six-module game boot presents real WebGPU frames to the visible Chrome canvas** (2026-12-26). The frames
currently show the game's window-texture clear colour (opaque black, RGBA 0,0,0,1); Maxwell shaders, draws
and texture uploads are the next slices.

## Verified pieces

### 1. Direct C++ WebGPU in the Emscripten pthread worker

`powershell -NoProfile -ExecutionPolicy Bypass -File web\c2\run_webgpu_probe.ps1` compiles
`web/c2/wg_probe.cpp` with `--use-port=emdawnwebgpu` (Dawn C API `webgpu.h`) for wasm64 and runs it in headless
Chrome with:

```text
-pthread -sPROXY_TO_PTHREAD=1 -sEXIT_RUNTIME=1
-sOFFSCREENCANVAS_SUPPORT=1 -sOFFSCREENCANVASES_TO_PTHREAD=#canvas
--pre-js web/c2/wg_pre.js --post-js web/c2/wg_post.js
--shell-file web/c2/wg_shell.html
```

`wg_pre.js` tags the first Worker created on the page (`#nxwgpu=1`, the `PROXY_TO_PTHREAD` main worker),
pre-requests adapter/device before wasm `main()` starts and `wg_post.js` delays the worker's Emscripten
messages until the device is ready. `emscripten_webgpu_get_device()` in emdawnwebgpu passes a Number `0` to
wasm64 exports expecting `BigInt` in `importJsDevice()`, so `wg_post.js` imports the device/queue/adapter
itself with `0n` and C++ calls `Module.__nxWgImportDevice/Adapter`.

`web/c2/run_webgpu_probe.ps1` output:

```text
C2 WEBGPU probe start
C2 WEBGPU: preinitialized device (adapter=0x25a70)
C2 WEBGPU: clear submitted (format 27)
C2 WEBGPU: frame presented
C2 WEBGPU CLEAR: FRAME
C2 WEBGPU CLEAR: DONE canvas pixel(40,30)=[25,140,64,255]
C2 WEBGPU PROBE: PASS (wasm64 pthread main worker, OffscreenCanvas WebGPU, clear pixel verified)
```

`[25,140,64,255]` = `0.10*255, 0.55*255, 0.25*255, 1.0*255`.

### 2. Real WebGPU `be::gpu` backend over recorded `CmdList`

`engine/fefw-recomp/runtime/src/gfx/nvn/nvn_gpu_webgpu.cpp` replaces `nvn_gpu_stub.cpp` in
`web/c1/compile_nvn_web.py`. It implements the whole `nvn_gpu.h` boundary and replays recorded
`CmdList` records (`nvn_cmd.h`):

- walks lists (including `CallCommands`), tracks `SetRenderTargets`, replays `ClearColor`/`ClearTexture`
  (float clears; depth/stencil counts tracked for the next slice);
- when a direct worker WebGPU device exists, creates `WGPUTexture`s for display textures
  (`NVN_FORMAT_RGBA8`/`RGBA8_SRGB`/`RGB10A2`), clears them in WebGPU render passes, and presents with a
  WGSL fullscreen-triangle blit pipeline (`kBlitWgsl`) into the configured canvas surface;
- works with no WebGPU at all (falls back to serial/present no-ops instead of failing the game).

### 3. Visible canvas presentation while wasm main() blocks: page presenter

`web/c2/wg_block_probe.cpp` demonstrates the Chrome constraint: a WebGPU clear/submit issued from the
blocking main pthread worker never commits to the page canvas (the page sees the CSS background) because
Chrome runs the canvas rendering-update steps on the worker's JS event loop, which synchronous wasm
`main()` never returns to. `web/c2/run_webgpu_probe.ps1` works only because its Emscripten main loop yields
between ticks.

For the game, `web/c2/boot_shell.html` sets `window.__NxUsePresenter = true` (so `wg_pre.js` does not
preinit WebGPU or tag the worker, and Emscripten does not transfer the canvas), loads `web/c2/presenter.js`,
and leaves the canvas owned by the page:

- `presenter.js` requests the WebGPU device/adapter on the page, configures the visible canvas
  (1280x720, preferred format `bgra8unorm`), compiles the same WGSL blit pipeline, and lists on
  `BroadcastChannel('nxrt-nvn-webgpu')`;
- the wasm backend records NVN clears and posts each `nvnQueuePresentTexture` frame state
  (`{w,h,r,g,b,a}`) from the main pthread worker over that channel;
- the page presenter, driven by `requestAnimationFrame`, clears an `rgba8unorm` source texture with the
  game's ClearColor, blits it fullscreen to the canvas and lets Chrome commit the frame.

`web/c1/run_nxrt_lifted_boot.ps1` links the game with `--use-port=emdawnwebgpu`,
`--pre-js web/c2/wg_pre.js --pre-js web/c2/wasm_parts_pre.js --post-js web/c2/wg_post.js --post-js web/c2/save_persist.js --shell-file web/c2/boot_shell.html` and copies
`presenter.js` into `work/web-c1`. Observed with `-SkipBuild -ProbeTimeoutMs 45000`
(`work/web-c1/run_webgpu_boot_8.log`):

```text
C2 PRESENTER: WebGPU ready (canvas 1280x720, format bgra8unorm)
[log] [  9.15 I t1 main] nvn.webgpu: WebGPU page presenter mode (wasm main worker has no local device; frames go to BroadcastChannel)
C2 PRESENTER: first frame received from wasm backend (3840x2160)
[log] [  9.15 I t1 main] nvn.webgpu: present #1 window=... index=0 texture=... id=1 display=1 3840x2160 fmt=61 clear=yes rgba(0.0000, 0.0000, 0.0000, 1.0000) webgpu=0 blit=0 presenter=1
C2 PRESENTER: first frame rendered (game frame 3840x2160, rgba 0,0,0,1)
[log] [ 17.05 I t1 main] nvn.webgpu: present #60 ... presenter=1
...
c++ exceptions: 0 raised, 0 resumed, 0 caught, 0 cleanup landings, 0 uncaught, 0 frames walked
NXRT PROCESS EXIT code=124
```

The backend logs 720 presents in a 20 s run (`nvn.webgpu: present #720 ... presenter=1`), the game's window
textures are 3840x2160 `RGBA8_SRGB`/`RGB10A2`, and the 20 s deadline exits with code 124 as before.

### 4. Canvas pixel verification

`web/c2/verify_canvas.mjs <url> [chrome] [timeout] [wait-regex]` opens the page in headless Chrome, waits
for the marker in the page output, takes a 1x1 CDP screenshot at the canvas centre and decodes the PNG.
`boot_shell.html` paints the canvas CSS background magenta so an unpresented/transparent canvas is magenta.
With `presenter.js` the centre pixel is `[0,0,0]` (opaque black from the game's ClearColor), not `[255,0,255]`:

```text
C2 CANVAS VERIFY: presents=6 rect=(10,10,559x315) center=(289,167) png=1x1 type=2 pixel=[0,0,0]
C2 CANVAS VERIFY: PASS (canvas centre is an opaque presented frame, not the magenta CSS background)
```

Run it against a server for `work/web-c1` (`python work\web-c0\venv\Scripts\python.exe web\c0\serve.py
work\web-c1 8836 "<romfs dir>"`, then `node web\c2\verify_canvas.mjs
http://127.0.0.1:8836/nxrt_lifted_boot.html "<chrome.exe>" 15000 "C2 PRESENTER: first frame rendered"`).
The direct-worker probe path is verified the same way against `work/web-c2/wg_probe.html` with the regex
`C2 WEBGPU CLEAR: DONE` (pixel `[25,140,64]`).

## What still blocks actual game picture

1. **Shaders**: `nvnProgramSetShaders` has no translated cache (`results.tsv`/SPIR-V) yet, so programs do
   not link and all draws are skipped; the display texture only contains its ClearColor. Need the Maxwell
   translator harness (Ryujinx) plus SPIR-V -> WGSL (Naga/Tint) cache, then a WebGPU pipeline/descriptor
   replay in `be::gpu`.
2. **Textures**: create WebGPU textures for sampled render targets/textures, decode/de-tile Tegra
   block-linear/ASTC/BCn into WebGPU formats and upload.
3. **Command replay**: draws, state objects, render passes, copies, depth/stencil, compute, transform
   feedback; only clears/presents are replayed now (backend logs the remaining op counts as they are wired).
4. **Input, video, saves**: browser input to HID, AV1 via WebCodecs, persistent OPFS/IndexedDB saves.

Files: `wg_probe.cpp`, `wg_shell.html`, `run_webgpu_probe.ps1`, `wg_pre.js`, `wg_post.js`,
`save_persist.js`, `wasm_parts_pre.js`, `presenter.js`, `boot_shell.html`, `verify_canvas.mjs`, `wg_block_probe.cpp`, `wg_block_shell.html`;
`sources` live in `engine/fefw-recomp/runtime/src/gfx/nvn/nvn_gpu_webgpu.cpp`; outputs in `work/web-c2/` and
`work/web-c1/`.

## WebGPU memory boundedness + online wasm loading (2027-01-01)

Long-session VRAM growth (4 GB card device-lost after 30–60 min) and grass-texture flicker in the dialogue
scene are fixed in `nvn_gpu_webgpu.cpp` + `presenter.js`; details, measurements and the frame-level eviction
rules are in `web/c1/README.md` ("Long-session VRAM bound + grass flicker fix"). Presenter side: gbuf slab
free list/coalescing + `delbuf` release, pipeline LRU (`PIPE_LRU_MAX=512`, `?pipecache=N`), shader-module
pruning, persistent BC1 scratch buffers, arena shrink hysteresis, and page-side `evictIdleTextures` disabled
unless `__nxDebug.jsEvictIdle`.

`wasm_parts_pre.js` sets `Module.instantiateWasm`: online it fetches the engine wasm as ≤20 MB static asset
chunks from `/runtime/wasm-<hash16>.partNN` (from `/emblem-pack.json`'s `runtime` manifest) and assembles it in
memory before `WebAssembly.instantiate`; when a local offline archive (ZIP + runtime overlay, or a pack without
a runtime manifest) exists in OPFS and `?stream=1` is not set, it fetches `/nxrt_lifted_boot.wasm` through the
service worker instead. A ZIP-only install tries the staged chunks first and falls back to the archive wasm if
the network fails.
