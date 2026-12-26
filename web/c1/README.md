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
| Runtime guest-memory access header (`nxrt::guest::host/read/write/load/store/cstr`) | `engine/fefw-recomp/runtime/include/nxrt/guest_memory.h` |
| Chunk-boundary test (scalars, vectors, HLE mem*/str* across 64 KiB chunks) | `web/c1/chunk_boundary_test.cpp`, `web/c1/run_chunk_boundary_test.ps1` |
| Loader smoke: real `rtld` NSO load/link through paged guest memory in Chrome | `web/c1/nxrt_loader_smoke.cpp`, `web/c1/make_rtld_nso.py`, `web/c1/run_nxrt_loader_smoke.ps1` |
| Runtime boot smoke: `nxrt::init` (services + HLE hooks) + rtld NSO load/link in Chrome | `web/c1/nxrt_runtime_smoke.cpp`, `web/c1/run_nxrt_runtime_smoke.ps1` |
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
  `rtld+0x1c64: data[0x10000] before=0 after=1 traps=0` â†’ `GUEST DATA TEST: PASS` on both.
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

### Chunk-boundary-safe accessors + HLE memory/string helpers

`ctx.h` now has `nx_guest_read`/`nx_guest_write` which split multi-byte ranges at 64 KiB page-table chunk
boundaries (fast path is one memcpy inside a chunk). `rd*/wr*`, `rdv/wrv`, `nx::ld/st`, `cxx_ldst.h`
vectors, and the inline HLE `hle_memmove/hle_memset/hle_strlen/hle_memcmp/hle_strcmp` routines use them;
aligned atomic accesses (≤16 B, natural alignment) still map directly to one chunk. Native builds keep the
direct memcpy path. `powershell -ExecutionPolicy Bypass -File web\c1\run_chunk_boundary_test.ps1` (Chrome
wasm64, `chunk_boundary.out`) passes all 20 checks: `rd64/wr64`/`rd32/wr32`/`rdv/wrv` split values, cxx
ld/st + vector loads, `hle_memset` over two chunk boundaries with untouched ends, overlapping
forward/backward `hle_memmove`, and `strlen/strcmp/memcmp` strings crossing boundaries â†’
`CHUNK BOUNDARY TEST: PASS`.

### Loader smoke (real rtld NSO â†’ synthetic ELF â†’ map/parse/link on paged memory)

`loader/module.cpp` now reads/writes mapped guest images through `nxrt::guest::*` (`guest_memory.h`
includes `nxrecomp/ctx.h`, so runtime code uses `NX_GUEST_PAGED` when built for wasm64). The wasm64 CMake
build adds `-DNX_GUEST_PAGED`; `libnxrt.a` builds cleanly. `powershell -ExecutionPolicy Bypass -File
web\c1\run_nxrt_loader_smoke.ps1` embeds the raw `rtld` NSO from the dump and runs in Chrome:

```text
module_load: base=0x7700000000 size=0x20000 symbols=3 entry=0x0
mapped text[0]=0x14000003
module_link_all=1 linked=1 relocs=10 relative=8 unhandled=0
rtld restore: slot[0x4198]=0x10048 (image value expected 0x10048)
host relocation: slot[0x4198]=0x7700010048 expected=0x7700010048 linked=1
NXRT LOADER SMOKE: PASS
```

The first link uses the name `rtld` (DT_RELR present â†’ host links and restores image values for the
guest's own rtld); the second uses `rtld-probe` (host relocation remains: base + 0x10048) to prove
relocation writes through the guest page-table accessors. Both unload and shut down cleanly.

### Runtime init smoke (services + real HLE handlers + rtld load/link)

`powershell -ExecutionPolicy Bypass -File web\c1\run_nxrt_runtime_smoke.ps1` links
`nxrt_runtime_smoke.cpp` with `libnxrt.a` + `libnxrt_zstd.a` + SDL3 static lib. It registers a Switch 2
game Info (`game::set_current`), runs `nxrt::init` with `services=true` (30 HLE thunks registered),
invokes SVC QueryMemory (0x06) through `svc_dispatch` on a committed guest page, calls three real
`core/switch2.cpp` HLE handlers directly with guest buffers (`nv::GetGraphicsMemoryInfo`,
`vi::QueryDisplayBufferMaxResolution`, `vi::OpenDefaultDisplay`), loads/links `rtld`, then
`nxrt::shutdown()`:

```text
runtime::init=1 initialised=1 abi=recomp/include/nxrecomp/ctx.h, ABI version 3
svc QueryMemory: rc=0x0 base=0x0 size=0x8000000000 type=0 perm=0
hle nv::GetGraphicsMemoryInfo: zeroed=1
hle vi::QueryDisplayBufferMaxResolution: value=3 rc=0x0
hle vi::OpenDefaultDisplay: ptr=0x99b40 rc=0x0
rtld load: base=0x7700000000 size=0x20000 symbols=3 text[0]=0x14000003 link=1 linked=1 relocs=10 relative=8 unhandled=0 slot[0x4198]=0x10048
summary:
svc: 1 calls, 1 distinct, 0 unknown (most: QueryMemory x1)
...
hle: 30 thunks, 0 logging stubs (0 called)
...
NXRT RUNTIME SMOKE: PASS
```

`platform_web.cpp` supplies an Emscripten no-op `pthread_setname_np` needed by the log thread. This
proves the runtime skeleton's init sequence, service registration, 30 Switch 2 HLE hooks, real SVC
and HLE handler invocations with guest memory, and the loader can run together in Chrome on the paged
wasm64 memory backend. Service/HLE handlers beyond these three HLEs + QueryMemory have not been called
yet.

Runtime/service changes in this step: `services.h` `buf_write`/`buf_read` now use
`nxrt::guest::write/read` (chunk-safe) and `buf_ptr`/`buf_mut` use `nxrt::guest::host`;
`services/misc.cpp`, `services/fs.cpp` and `core/switch2.cpp` guest buffer copies/reads were converted
to `nxrt::guest::*` (audit now 103 files / 469 lines).

## Deliberate limits / next C1 work

1. **Runtime HLE/services still mostly direct-cast**: `loader/module.cpp`, `kernel/svc_memory.cpp` copies,
   `services/misc.cpp` (zero_buffer/csrng/hwopus/aoc), `services/fs.cpp` (paths/file/dir/storage reads),
   `core/switch2.cpp` and the central `services.h` buffer helpers (`buf_read`/`buf_write`/`buf_ptr`/`buf_mut`)
   are converted and verified; other runtime files still cast guest addresses to pointers (103 candidate
   files / 469 candidate lines in `RUNTIME_ACCESSOR_AUDIT.md`, including `gfx/nvn/nvn_cmdq.cpp`,
   `src/mem/memory.cpp`, `gfx/nvn/nvn_gpu_pool.cpp`, `services/hid.cpp`, media). They must use
   `nxrt::guest::host/read/write/load/store/copy/fill` (or suitable wrappers) before the HLE init path
   can run end to end. Aligned atomics ≤16 B map directly; unaligned atomics are not supported (guest
   architecture alignment rules apply).
2. **Full runtime boot**: `nxrt::init` (with services + 30 HLE hooks registered), QueryMemory SVC + 3
   Switch 2 HLE handlers with guest buffers, memory smoke, and rtld loader/link all pass in Chrome.
   Still missing: loading/running main/sdk/subsdk modules, IPC service sessions and remaining HLE
   calls, conversion of remaining runtime services to `nxrt::guest::*`, platform pieces for
   GPU/audio/video services, and the VFS bridge (MEMFS now; OPFS/agent later). Link note: the runtime
   smoke links `libnxrt_zstd.a` and SDL3 static libs produced by CMake; there is no web audio sink yet.
3. **Write-watch / page protection**: `write_watch_web.cpp` is inert and `protect`/`heap_decommit` state is
   bookkeeping only (WebAssembly cannot enforce page protections or deliver faults). Callers must not
   rely on write-fault tracking or no-access faults in the browser build.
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

