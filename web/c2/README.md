# C2 — WebGPU foundation probe (wasm64, Emscripten pthread main worker)

Status: **C++ WebGPU rendering from the Emscripten main pthread worker into the page's canvas works in Chrome 159**
(2026-12-26). This is the base for the WebGPU NVN back end that replaces `nvn_gpu_stub.cpp`; the game does not
render through WebGPU yet.

## What is verified

`powershell -NoProfile -ExecutionPolicy Bypass -File web\c2\run_webgpu_probe.ps1` compiles
`web/c2/wg_probe.cpp` with Emscripten's `--use-port=emdawnwebgpu` (Dawn C API, `webgpu.h`) for wasm64 and runs it in
headless Chrome with:

```text
-pthread -sPROXY_TO_PTHREAD=1 -sEXIT_RUNTIME=1
-sOFFSCREENCANVAS_SUPPORT=1 -sOFFSCREENCANVASES_TO_PTHREAD=#canvas
--shell-file web/c2/wg_shell.html
```

`wg_shell.html` sets `Module.canvas = document.getElementById('canvas')` before the Emscripten script loads. That
makes Emscripten transfer the visible canvas to the main pthread worker as an `OffscreenCanvas`; inside the worker
`Module.canvas` is the `OffscreenCanvas`, so `wgpuInstanceCreateSurface` with the `#canvas` selector resolves it and
`getContext('webgpu')` works. (Without the transfer the worker has no `document` and surface creation fails with
`Cannot read properties of undefined (reading 'getContext')`.)

The probe creates `WGPUInstance` → requests adapter/device with `WGPUCallbackMode_AllowProcessEvents` →
`wgpuInstanceCreateSurface` → configures the surface (format BGRA8Unorm) → clears it in a WebGPU render pass with
`clearValue = {0.10, 0.55, 0.25, 1.0}` → submits → presents. The page shell then samples the presented canvas with
`drawImage`/`getImageData` and appends the marker with the pixel:

```text
C2 WEBGPU probe start
C2 WEBGPU: clear submitted (format 27)
C2 WEBGPU: frame presented
C2 WEBGPU CLEAR: FRAME
C2 WEBGPU CLEAR: DONE canvas pixel(40,30)=[25,140,64,255]
C2 WEBGPU PROBE: PASS (wasm64 pthread main worker, OffscreenCanvas WebGPU, clear pixel verified)
```

`[25,140,64,255]` = `0.10*255`, `0.55*255`, `0.25*255`, `1.0*255`.

## Why this shape for the game runtime

The game runs in Emscripten's main pthread worker (`PROXY_TO_PTHREAD=1`): blocking filesystem/guest calls and
`SharedArrayBuffer` threading cannot run on the browser main thread. WebGPU works in that worker, and the transferred
`OffscreenCanvas` is presented to the visible page canvas directly. The WebGPU NVN back end can therefore live in
`be::gpu` inside the same wasm module as the runtime and game threads, with no main-thread command marshalling.

## Next steps toward the real backend

1. Add a WebGPU implementation of the `be::gpu` functions (`nvn_gpu.h` boundary) next to/replacing
   `nvn_gpu_stub.cpp`: device/queue/surface/window creation, texture uploads and samplers, pipeline cache and
   render-pass replay of `CmdList` records (`nvn_cmd.h`), present on `nvnWindowPresent`.
2. Translate the game's Maxwell shaders to WGSL: extract/capture shader blocks, run the native Maxwell→SPIR-V
   harness offline, convert SPIR-V→WGSL (Naga or Tint) into a local cache served by the agent like the RomFS.
3. Texture path: decode block-linear (Tegra) / ASTC / BCn textures into WebGPU formats, upload with
   `wgpuQueueWriteTexture`, and present the game's window textures.
4. Build the canvas/shell (`web/c2/wg_shell.html` is the template) around `nxrt_lifted_boot.html`.

Files: `wg_probe.cpp`, `wg_shell.html`, `run_webgpu_probe.ps1`; outputs in `work/web-c2/wg_probe.{html,js,wasm,out}`.
