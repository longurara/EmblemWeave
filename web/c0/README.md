# C0 spike — lifted game code in Chrome (WebAssembly)

Status: **partial C0 evidence collected (2026-12-26)**. This directory contains the reproducible first
feasibility spike for the Chrome-native port: real code lifted from the user's own dump runs inside
Chrome 159 under WebAssembly with pthreads, in both wasm32 and wasm64 builds. It does **not** yet run
the game runtime, renderer or a full module; see "Not proved yet".

## What runs

| Step | Result | Evidence |
|---|---|---|
| Lift `rtld` from the dump (raw NSO) at a low guest base `0x04000000` | 44 functions, 2,404 instructions, **0 not translated**; 2 shards; ~1.4 s | `nxrecomp lift ... --base 0x4000000 --name rtld --index 5 --game fefw` |
| Compile lifted C++ with Emscripten 7.0.5 (wasm32 and wasm64) | Clean compile+link | `run_c0.ps1` |
| Run lifted rtld functions in Node (wasm32, wasm64) | `C0 SPIKE: PASS` | `memset-like`, `strcmp-like` tests |
| Run in Chrome 159 headless (wasm32 + pthreads, wasm64 + pthreads) | `crossOriginIsolated=true`, `C0 SPIKE: PASS` | `pthreads: PASS (lifted code ran on worker thread, joined)` |
| Translated guest-memory model (`NX_GUEST_TRANSLATED`, original rtld base `0x7700000000`, guest arena) | `C0 SPIKE: PASS` in Node and Chrome, wasm32 and wasm64 | `memory model: translated guest arena ...`; both memory tests, `cxx helpers: PASS (ld/st, hle_memset, vld_n)` and pthreads pass through `nx_guest_host()` |
| Serve with COOP/COEP so `SharedArrayBuffer` exists | Works from `http://127.0.0.1` | `web/c0/serve.py` |
| WebGPU availability in headless Chrome 159 | Adapter available (`intel`, `xe-lpg`), `requestDevice=OK`; 24 features, limits captured | `gpu_probe.html` output in `run_c0.log` |
| WebGPU render-pass smoke in Chrome | WGSL vertex/fragment pipeline draws a triangle to an `rgba8unorm` texture, `copyTextureToBuffer` reads back `[64,128,191,255]` → `WEBGPU SMOKE: PASS` | `webgpu_smoke.html` |
| Scale probe: lift + compile `subsdk2` (movie module) | 1,545 functions, 131,391 instructions, 0 untranslated, 13.1 s lift; 9 files 9.3 MB C++; **36.6 s** single-process `-O2` compile → 2.3 MB of objects; linked wasm (~no-gc) **1.98 MB** | scale measurements below |
| Full-module lift: prepare + lift `main` | `prepare_exefs.py` unpacks ZBIC `main` (build ID `DB93B012…`, 35,345,176 bytes). Lift: **90,551 functions, 6,710,769 instructions, 0 not translated**, 153 shards, **189.4 s** wall (10 jobs), 398.6 MB C++ across 153 shard files (422.3 MB including module tables/caches) | `work/web-c0/lift/main` |
| Full-module `main` → wasm compile + link | All **154 TUs** (153 shards + module table) compile with Emscripten 7.0.5 `-O2 -fno-exceptions -fno-rtti` in **385.8 s** (6 workers, 0 failures) → **122.6 MB** of wasm objects. Link (`--no-gc-sections --allow-undefined`, standalone, no runtime): **142.5 s** → **106.01 MB `.wasm`** for `main` code alone | `work/web-c0/obj-main`, `work/web-c0/main_code.wasm` |
| Memory growth probe with pthreads in Chrome | wasm32 (32-bit pointers) and wasm64 (64-bit pointers) allocate/touch 256 MiB on a worker thread; `MEMORY PROBE: PASS` | `memory_probe.cpp` |

### Environment

- Windows, 15.5 GB RAM, 22 logical CPUs, ~218 GB free on C:.
- Chrome `159.0.8154.113`; headless WebGPU with `--enable-unsafe-webgpu` (no `--disable-gpu`).
- Emscripten SDK at `C:\Users\Hikari\emsdk` (emcc 7.0.5, Node v26.15.1, Python 3.13.3).
- Dump for the run: `Fire Emblem Fortune's weave/updates/131072` (exefs + romfs); never modified.

## Reproduce

From the repository root (PowerShell; script execution policy bypassed for this file):

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File web\c0\run_c0.ps1
```

What it does:
1. creates `work/web-c0/venv` with the lifter requirements (`requirements-player.txt`),
2. lifts `rtld` from the dump at `0x04000000` into `work/web-c0/lift/rtld-low`,
3. builds Node and Chrome wasm32/wasm64 variants into `work/web-c0/out32|out64|web32|web64`,
4. runs the Node tests,
5. starts `serve.py` (COOP/COEP headers) and runs `chrome_probe.mjs` against the Chrome
   identity and translated wasm32/wasm64 pages plus the WebGPU probe page,
6. tears the servers down.

Individual pieces can be run manually; for the browser:
`python web/c0/serve.py work/web-c0/web32 8785` then
`node web/c0/chrome_probe.mjs http://127.0.0.1:8785/rtld_test.html`.

### Files

- `harness.cpp` — stubs for runtime-provided functions + tests calling lifted rtld functions
  (`rtld+0x21e0` memset-like, `rtld+0x2640` strcmp-like), cxx.h helper calls and a pthreads test.
  Built twice: original low-base identity and `-DNX_GUEST_TRANSLATED` with the original rtld base
  and a guest arena.
- `memory_probe.cpp` — pthreads + growable memory allocation probe (256 MiB default).
- `serve.py` — static server adding COOP/COEP/CORP and `.wasm` MIME type.
- `chrome_probe.mjs` — launches headless Chrome with remote debugging, reads `#output` via CDP,
  prints the result and exits non-zero when the marker is missing.
- `gpu_probe.html` — WebGPU adapter/feature/limit probe.
- `webgpu_smoke.html` — minimal WGSL render pass + texture readback check.
- `run_c0.ps1` — the end-to-end script above.
- `vulkan_webgpu_matrix.md` — Vulkan features/extensions used by `runtime/src/gfx` vs WebGPU
  (Chrome adapter observations + gap list).

### Scale measurements (subsdk2, 131,391 instructions, 1,545 functions)

- Lift: 8 shards, 13.1 s wall (12 jobs), generated 10 files / 9.3 MB C++.
- Compile: 9 translation units (8 shards + module descriptor) totalling 2.3 MB of wasm objects,
  36.6 s sequential; `-O2`, Emscripten clang.
- Linked wasm with `--no-gc-sections`: 1.98 MB. That is ~15.8 bytes per guest instruction for this
  module, so the full ~9.8M lifted instructions project to roughly **150–160 MB of wasm code**.
- Actual `main` scale: 90,551 functions / 6,710,769 instructions took 189.4 s to lift, 385.8 s to
  compile all 154 TUs on 6 workers (122.6 MB objects, 0 failures) and 142.5 s to link a standalone
  **106.01 MB `.wasm`** (with `--no-gc-sections`, runtime imports unresolved). Scaling to all six
  modules' ~9.8M instructions gives roughly **155 MB** of game wasm before runtime/JS — still an
  estimate for the other modules, and V8 module size limit/load/JIT time remain to be tested with the
  real full build.

## What this proves and what it does not

### Guest-memory translation prototype

`recomp/include/nxrecomp/ctx.h` now has an opt-in `NX_GUEST_TRANSLATED` memory model: generated code keeps
using `rd*/wr*/rdv/wrv/atomics`, but every access goes through `nx_guest_host(a)`, which maps guest
address `a` to a host arena (`nx_guest_ram + (a - nx_guest_ram_bias)`). The native build keeps the
existing identity mapping (`#else` branch). The generated-code memory helpers in `cxx.h` / `cxx_ldst.h`
(including inline HLE `memmove`/`memset`/`memcmp`/`strcmp`/`strlen`) use the same accessor. The spike
builds rtld at its **original base `0x7700000000`** and passes all tests in Node and Chrome
(wasm32/wasm64, pthreads) with a translated arena, so generated code no longer depends on a fixed
high guest address being mapped.

The runtime's own direct guest-pointer casts are not converted yet (see below).

Proved:
- The existing lifter works with a **low guest base**; generated code is not tied to `0x7100000000`
  at the C++ level.
- Lifted C++ compiles/links under Emscripten for both wasm32 and wasm64 and executes correctly.
- Both memory models work for generated code in Chrome 159:
  - identity low-base pointers through original `ctx.h`, and
  - translated guest arena (`NX_GUEST_TRANSLATED`) with original guest base `0x7700000000`.
- `prepare_exefs.py` unpacks ZBIC `main` (35.3 MB) and the full `main` lifts with **0 untranslated
  instructions** in ~3 minutes on this PC; full runtime/link size measurements continue below.
- Chrome 159 runs wasm32/wasm64 modules with pthreads and `SharedArrayBuffer` under COOP/COEP, and
  exposes WebGPU with useful features (subgroups, subgroup-size-control, timestamp-query,
  depth-clip-control, dual-source-blending, texture-compression-bc, maxImmediateSize=64).
- Lift/build time scales acceptably for a PC-side "Build for Web" step.

Not proved yet (remaining C0/C1 work):
- **Guest memory window for the whole runtime**: generated-code helpers now support translation
  (including `cxx.h`/`cxx_ldst.h` and inline HLE string helpers), but `ctx.h`'s `rd*/wr*` are not the
  only guest accesses. Runtime services/HLE dereference guest pointers directly in many files (a
  rough scan finds candidate direct casts in 65 files, led by `gfx/nvn/nvn_gpu_pool.cpp` (14),
  `mem/memory.cpp` (13), `games/fefw/fefw_twprobe.cpp` (12), `core/switch2.cpp` (11),
  `kernel/svc_memory.cpp` (9), `services/hid.cpp` (7), `services/fs.cpp` (6)). They must be routed
  through guest accessors (or a proven low-base identity layout), and `heap_alias` / `MapMemory` /
  GPU external-memory imports need copy or mapping emulation. Prove with a module that uses
  `.rodata`/`.data` plus runtime allocators.
- **Runtime**: `nxrt` (platform/web backend, threads, memory subsystem, loader, HLE services) is not
  compiled for wasm yet.
- **Renderer**: no WebGPU backend; only the capability matrix and adapter probe exist. Shader corpus
  translation to WGSL is untested; this machine has no .NET SDK/Vulkan SDK for the shader harness yet.
- **Renderer**: no WebGPU backend; only the capability matrix and adapter probe exist. Shader corpus
  translation to WGSL is untested. `vulkan_webgpu_matrix.md` lists the gaps (descriptor indexing,
  interlock, geometry shader, occlusion queries, external memory, etc.).
- Full game build: `main` preparation, lift, wasm compile and link are measured above (106.01 MB
  `.wasm` for `main` code alone, without runtime); the other modules still need the same compile/link
  and V8 load time/JIT memory are unmeasured.
- **Memory ceiling**: only 256 MiB growth tested; wasm32 has a 4 GiB ceiling, wasm64 in Chrome is
  available but the real committed working set of the game (heap default 6 GiB reservation) must be
  measured.
- **Audio/video/input/filesystem**: only design notes so far.

## Next C0/C1 steps

1. Decide the wasm guest-memory layout (low-base rebasing vs. translated accessors) and prove it with
   a module that reads/writes `.rodata`/`.data` and with Emscripten's allocator active.
2. Build `platform/web` against Emscripten pthreads/time/memory and compile `nxrt` for wasm.
3. Start the WebGPU backend + WGSL shader path spike from the matrix; measure the shader corpus.
4. Prepare/unpack `main` and test full-module lift/compile size and Chrome load/JIT time.
