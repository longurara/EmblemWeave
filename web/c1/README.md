# C1 — WebAssembly platform backend (`nxrt::platform`)

Status: **first C1 slice implemented and verified in Chrome 159 (2026-12-26)**.

## What exists

| Piece | Path |
|---|---|
| Emscripten platform backend for `nxrt/platform.h` host services | `engine/fefw-recomp/runtime/src/platform/web/platform_web.cpp` |
| CMake selection: `EMSCRIPTEN` picks `src/platform/web`; Emscripten pthread flags added; Linux probe disabled | `engine/fefw-recomp/runtime/CMakeLists.txt` |
| Reproducible build + headless Chrome run for wasm32 and wasm64 | `web/c1/run_platform_selftest.ps1` |
| Guest-image `.data` mapping test (relocated rtld image in the translated arena, original base) | `web/c1/guest_data_test.cpp`, `web/c1/make_rtld_image.py`, `web/c1/run_guest_data_test.ps1` |
| Runtime guest-pointer cast audit (rough triage list) | `web/c1/audit_guest_ptr_casts.py`, `web/c1/RUNTIME_ACCESSOR_AUDIT.md` |
| `nxrt` core wasm64 compile script (gfx off, tests off, no external video decoders) | `web/c1/build_nxrt_wasm64.ps1` |
| Upstream platform contract test | `engine/fefw-recomp/runtime/tests/platform_selftest.cpp` |

The backend implements the host-service half of `platform.h` with Emscripten pthreads,
`clock_gettime`/`nanosleep`, Emscripten's POSIX file layer over the VFS, a software page table for
reserve/commit/protect, in-page named mutexes, `crypto.getRandomValues` for `random_bytes`, and
browser `hardwareConcurrency`/`deviceMemory` queries. The graphics-shell part of `platform.h`
(window/Vulkan surface/SDL input) is a later WebGPU/C2 concern.

## Evidence (Chrome 159, headless, Intel Xe LPG)

`powershell -NoProfile -ExecutionPolicy Bypass -File web\c1\run_platform_selftest.ps1`:

- wasm32: **0 failure(s)** — all `platform_selftest` checks pass under Chrome with pthreads
  (`crossOriginIsolated=true`), including reserve/commit/protect, sleep timing, condition-variable
  worker handoff, VFS files (`open`, positioned I/O, truncate, fsync, times, rename), named mutex,
  random bytes, and host snapshot/topology answers.
- wasm64: **0 failure(s)** — same checks with memory64 pointers (BigInt-safe JS bridges fixed; see
  `platform_web.cpp`).
- CMake/Emscripten integration: `emcmake cmake -S engine/fefw-recomp/runtime -B work/web-c1/cmake-platform -G Ninja -DNXRT_PLATFORM_ONLY=ON -DNXRT_BUILD_LINUX_PROBE=OFF` configures with
  `src/platform/web`, and `cmake --build ... --target nxrt_platform_tests` compiles/links
  `nxrt_platform_tests.js` + `.wasm` (verified with CMake 4.5.1, Ninja 1.13.2, Emscripten 7.0.5).
- Guest-image mapping: `powershell -ExecutionPolicy Bypass -File web\c1\run_guest_data_test.ps1` builds a
  relocated rtld image (`work/web-c1/rtld_image.inc`: 65,544 bytes, guest base `0x7700000000`, 8
  relative relocations applied) and runs lifted `rtld+0x1c64` in Chrome wasm32 and wasm64. The function
  writes absolute guest data address `0x7700010000` through `NX_GUEST_TRANSLATED`:
  `rtld+0x1c64: data[0x10000] before=0 after=1 traps=0` → `GUEST DATA TEST: PASS` on both.
- Runtime cast audit: `python web\c1\audit_guest_ptr_casts.py engine\fefw-recomp\runtime --out web\c1\RUNTIME_ACCESSOR_AUDIT.md`
  currently finds **106 candidate files / 514 candidate lines** (includes host-pointer false positives);
  see the report for the top files and manual triage categories.

## `nxrt` core compiles for wasm64

`powershell -NoProfile -ExecutionPolicy Bypass -File web\c1\build_nxrt_wasm64.ps1`:

- CMake/Emscripten configure for `EMSCRIPTEN` (~3 s) then Ninja builds the `nxrt` static library target:
  **332/332 steps, 0 failures**, 106 objects, `libnxrt.a` **7.44 MB**
  (`work/web-c1/cmake-runtime64/libnxrt.a`). Flags: `-sMEMORY64=1`, `NXRT_BUILD_GFX=OFF`,
  `NXRT_BUILD_TESTS=OFF`, `NXRT_DAV1D=OFF`, `NXRT_LIBVPX=OFF`; SDL3/zstd dependencies were fetched/built
  by CMake, the platform source is `src/platform/web/platform_web.cpp`.
- Source fixes needed on the way:
  - `src/mem/memory.cpp`: the Wine loader check (`HMODULE`/`GetModuleHandleW`) was in an `#else` of
    `__linux__` and broke every non-Linux/non-Windows target; now guarded by `_WIN32`.
  - `src/services/audren/Dsp/FloatingPointHelper.h`: the SSE2 inline rounding fast path is now
    guarded by `__SSE2__` + x86 and falls back to `std::nearbyint` on wasm/other targets (same
    semantics, no SSE2 intrinsics in Emscripten).
- wasm32 compile is not the target: 32-bit pointers change native guest-facing struct layouts and trip
  `static_assert`s in audren/mod_nxp (`SplitterDestinationVersion1`, `nxp.*` ABI sizes) — wasm64
  matches the 64-bit pointer/ABI assumptions and builds cleanly.
- This is a **compile-level** milestone: the library is not linked into a running runtime yet, and
  the memory subsystem/sections and GPU/audio/video backends are still the next work items below.

Logs: `work/web-c1/selftest.out`, `work/web-c1/selftest64.out`, `work/web-c1/guest_data.out`,
`work/web-c1/guest_data64.out`, `work/web-c1/build_nxrt64.log`.

## Deliberate limits / next C1 work

1. **Guest memory**: `reserve_fixed`, `Section` views (`heap_create`/`heap_alias`/`MapMemory`) are
   stubs returning failure; the runtime's `src/mem/memory.cpp` + `kernel/svc_memory.cpp` +
   `loader/module.cpp` must be ported to the chosen guest memory model (translated arena
   `NX_GUEST_TRANSLATED` is the leading candidate; see `docs/WEB_CHROME_PLAN.md`) and to copy/page-table
   semantics for aliases. The platform selftest exercises only the generic reserve/commit/protect path.
2. **Runtime-wide direct guest-pointer casts**: convert runtime HLE/services to guest accessors; the
   generated-code helpers (`ctx.h`, `cxx.h`, `cxx_ldst.h`) already translate under
   `NX_GUEST_TRANSLATED`. Snapshot of candidate files: `mem/memory.cpp`, `gfx/nvn/nvn_gpu_pool.cpp`,
   `games/fefw/fefw_twprobe.cpp`, `core/switch2.cpp`, `kernel/svc_memory.cpp`, `services/hid.cpp`,
   `services/fs.cpp`, `services/misc.cpp`, media files.
3. **Full `nxrt` wasm build (compile milestone reached)**: `web/c1/build_nxrt_wasm64.ps1` builds
   `libnxrt.a` for wasm64 with the web platform (332/332 steps, 0 failures, 7.44 MB). With native
   guest ABI/pointer layout (mod_nxp/audren structs), wasm64 is the runtime target; wasm32 trips
   their 64-bit `static_assert`s. Still missing: runtime startup/linking with a guest memory backend,
   the web platform's `reserve_fixed`/`Section` implementation, and runtime-wide guest accessor
   conversion. SDL3/zstd are built by CMake; graphics/audio/video are off in this target.
4. **File system bridge**: current files are Emscripten VFS (MEMFS) only; the real runtime needs an
   OPFS/agent-backed virtual FS for the 27 GiB RomFS, saves and mods.
5. **Named mutex** is per page instance; cross-tab coordination needs a `BroadcastChannel`/Web Locks
   bridge when the agent/runtime browser packaging is added.
6. **open_url** is a worker-unavailable placeholder; the UI/agent must expose the browser action.

## Run

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File web\c1\run_platform_selftest.ps1
```

Requires the Emscripten SDK (default `C:\Users\Hikari\emsdk`) and Chrome (default
`C:\Program Files\Google\Chrome\Application\chrome.exe`).
