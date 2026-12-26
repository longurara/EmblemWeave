# C1 — WebAssembly platform backend (`nxrt::platform`)

Status: **first C1 slice implemented and verified in Chrome 159 (2026-12-26)**.

## What exists

| Piece | Path |
|---|---|
| Emscripten platform backend for `nxrt/platform.h` host services + paged guest address space | `engine/fefw-recomp/runtime/src/platform/web/platform_web.cpp` |
| Inert write-watch/read-guard backend (wasm has no page faults) | `engine/fefw-recomp/runtime/src/platform/web/write_watch_web.cpp` |
| CMake selection: `EMSCRIPTEN` picks `src/platform/web`; Emscripten pthread flags added; Linux probe disabled | `engine/fefw-recomp/runtime/CMakeLists.txt` |
| Reproducible build + headless Chrome run for wasm32 and wasm64 | `web/c1/run_platform_selftest.ps1` |
| Guest-image `.data` mapping test (relocated rtld image in the translated arena, original base) | `web/c1/guest_data_test.cpp`, `web/c1/make_rtld_image.py`, `web/c1/run_guest_data_test.ps1` |
| Runtime guest-pointer cast audit (rough triage list) | `web/c1/audit_guest_ptr_casts.py`, `web/c1/RUNTIME_ACCESSOR_AUDIT.md` |
| `nxrt` core wasm64 compile script (gfx off, tests off, no external video decoders) | `web/c1/build_nxrt_wasm64.ps1` |
| Paged guest-memory test (fixed mappings, lifted rtld code, Section primary/alias views) | `web/c1/paged_memory_test.cpp`, `web/c1/run_paged_memory_test.ps1` |
| Executable `nxrt` memory boot smoke in Chrome (links `libnxrt.a`) | `web/c1/nxrt_boot_smoke.cpp`, `web/c1/run_nxrt_boot_smoke.ps1` |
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
- This was the first **compile-level** milestone for `libnxrt.a`; the executable boot smoke and paged
  guest-memory backend below now link and run it in Chrome (memory subsystem only; GPU, audio, video
  and guest code execution are still later phases).

Logs: `work/web-c1/selftest.out`, `work/web-c1/selftest64.out`, `work/web-c1/guest_data.out`,
`work/web-c1/guest_data64.out`, `work/web-c1/build_nxrt64.log`.

## Paged wasm64 guest-memory backend + executable boot smoke

`platform_web.cpp` now implements the guest address space as a **64 KiB chunk page table** covering
`[0x6000000000, 0x8000000000)` (2,097,152 entries, allocated lazily = 16 MiB) with 64 KiB-aligned
host chunks allocated on commit:

- `reserve_fixed(addr, size)` registers guest fixed ranges (stack/kernel/module regions) without
  committing host memory; `commit/decommit/protect` allocate/zero/track chunks; `page_query` and
  `page_protect` report state.
- `Section` (`section_create`/`section_map_view`/`unmap`/`protect`/`destroy`) stores chunks by
  section offset; every view (the heap primary view at `0x7800000000`, alias views from
  `heap_alias`/`MapMemory`) maps the **same host chunk pointers** into the page table, so aliases
  share physical pages as native section views do. `commit`/`decommit` through any view updates
  all views of that section chunk.
- Generated code compiled with `-DNX_GUEST_PAGED` uses `ctx.h`'s `nx_guest_host()` which indexes
  `nx_guest_page_table` (host-chunk pointer + 16-bit offset). `NX_GUEST_TRANSLATED` (single arena)
  remains for the C0 spikes.
- `write_watch_web.cpp` is an inert `nxrt::mem::ww` backend: WebAssembly cannot arm pages read-only or
  deliver guest page faults, so `arm`/`guard`/`all_valid` answer false and statistics/retired-page
  queries answer 0/false. Callers fall back to copy/upload paths; no stale write-tracking cache is
  ever claimed. `heap_decommit` on a section heap therefore only updates bookkeeping/protection state
  (wasm cannot enforce NOACCESS); contents persist as on native section heaps.
- `release()` on a guest address now routes to `release_fixed` (native release unmaps any reservation);
  this was needed for `mem::shutdown()`.

Evidence (Chrome 159 headless, wasm64; logs in `work/web-c1/`):

1. `powershell -NoProfile -ExecutionPolicy Bypass -File web\c1\run_paged_memory_test.ps1`
   (`paged_memory_test.out`):
   ```text
   paged fixed mapping: rtld+0x1c64 data[0x10000] before=0 after=1 traps=0
   section alias: primary[0x10010]=0xA1B2C3D4 alias[0x10]=0xA1B2C3D4
   section alias: alias[0x100]=0x1122334455667788 primary[0x10100]=0x1122334455667788
   section decommit/recommit through alias: primary=0x00000000 alias=0x00000000
   PAGED MEMORY TEST: PASS
   ```
   This covers fixed reservation/commit, relocated rtld image copied into paged guest memory and
   executed with `NX_GUEST_PAGED`, shared primary/alias section views, decommit + re-commit through
   the alias (zeroed pages, shared visibility), unmap and destroy.

2. `powershell -NoProfile -ExecutionPolicy Bypass -File web\c1\run_nxrt_boot_smoke.ps1`
   (`nxrt_boot_smoke.out`) links `web/c1/nxrt_boot_smoke.cpp` against the real `libnxrt.a` and runs:
   ```text
   mem::init=1 initialised=1
   heap_create=1 reserved=67108864
   heap_commit=1 committed=131072
   guest heap writes: [0]=0x5A [0x1FFF0]=0xA5
   is_mapped(committed)=1 is_mapped(above)=0 vm_query state=0x0
   decommit=1 recommit=1 after[0..4]=0x0000005A vm_state_after_decommit=0x0
   NXRT BOOT SMOKE: PASS
   ```
   The real `nxrt::mem` subsystem reserves stack/kernel regions, creates a Section-backed heap,
   commits 128 KiB, maps it through the page table, validates `is_mapped`, performs
   decommit/re-commit, and shuts down cleanly. Build/link notes: the Emscripten runtime build uses
   `-pthread` (atomics/shared memory) and `-sMEMORY64=1`; the smoke link needs C++ exceptions enabled
   (`-fexceptions`) because `libnxrt.a` is compiled with the CMake defaults; wasm32 is not supported
   for the runtime (native 64-bit ABI `static_assert`s).

## Deliberate limits / next C1 work

1. **Chunk-boundary safety**: 64 KiB host chunks are separate allocations, so a host pointer returned
   by `nx_guest_host()` is contiguous only inside one chunk. Individual generated accesses up to 16
   bytes must split if they cross a 64 KiB boundary (naturally aligned atomics ≤16 bytes never cross a
   64 KiB boundary), and HLE `memcpy`/`memmove`/`memset`/`memcmp`/`strcmp`/`strlen` (currently
   `std::mem*` on `nx_guest_host()` pointers in `cxx.h`) must become chunk-aware loops. This is the
   next code change before running multi-byte guest string/copy routines.
2. **Runtime-wide direct guest-pointer casts**: convert runtime HLE/services to guest accessors; the
   generated-code helpers (`ctx.h`, `cxx.h`, `cxx_ldst.h`) translate under `NX_GUEST_PAGED` /
   `NX_GUEST_TRANSLATED`. Candidate files (106 files / 514 lines) are listed in
   `web/c1/RUNTIME_ACCESSOR_AUDIT.md`: `gfx/nvn/nvn_gpu_pool.cpp`, `mem/memory.cpp`,
   `games/fefw/fefw_twprobe.cpp`, `core/switch2.cpp`, `kernel/svc_memory.cpp`, `services/hid.cpp`,
   `services/fs.cpp`, `services/misc.cpp`, media files.
3. **Full `nxrt` wasm build**: `libnxrt.a` builds for wasm64 with the web platform (333 build steps, 0
   failures, 7.46 MB) and the memory subsystem now links into an executable boot smoke that passes in
   Chrome. Still missing to boot the runtime: convert guest accessors, implement `platform_web`'s
   remaining pieces for loader/HLE/files (VFS bridge), provide GPU/audio/video/web stubs, and link an
   actual `nxrt` init path. wasm32 trips the native 64-bit pointer `static_assert`s in audren/mod_nxp;
   wasm64 is the runtime target.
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
