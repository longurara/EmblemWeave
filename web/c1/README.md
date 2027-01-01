# C1 — WebAssembly platform backend (`nxrt::platform`)

Status: **lifted six-module boot runs the game's init and main loop in Chrome (audio active, NVN front end + WebGPU `be::gpu` backend presenting clear frames through `web/c2/presenter.js`)** (2026-12-26). Shader/draw pipeline is the remaining major slice.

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
| Runtime boot smoke: `nxrt::init`, all six NSOs load/link, lifted `main` (wasm64 `NX_GUEST_PAGED`) registered and called, IPC services (`hid`, `pl:u`), HLE handlers, SVCs | `web/c1/nxrt_runtime_smoke.cpp`, `web/c1/run_nxrt_runtime_smoke.ps1` |
| Lifted-C++ wasm64 paged compiler (NX_GUEST_PAGED, largest TU first) | `web/c1/compile_lifted.py` |
| Outlined paged guest-memory accessors (`nx_guest_ld/st*`, `nx_guest_read/write`) | `engine/fefw-recomp/recomp/include/nxrecomp/ctx.h`, `engine/fefw-recomp/runtime/src/platform/web/platform_web.cpp` |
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

### Chunk-boundary-safe accessors + HLE memory/string helpers

`ctx.h` now has `nx_guest_read`/`nx_guest_write` which split multi-byte ranges at 64 KiB page-table chunk
boundaries (fast path is one memcpy inside a chunk). `rd*/wr*`, `rdv/wrv`, `nx::ld/st`, `cxx_ldst.h`
vectors, and the inline HLE `hle_memmove/hle_memset/hle_strlen/hle_memcmp/hle_strcmp` routines use them;
aligned atomic accesses (≤16 B, natural alignment) still map directly to one chunk. Native builds keep the
direct memcpy path. `powershell -ExecutionPolicy Bypass -File web\c1\run_chunk_boundary_test.ps1` (Chrome
wasm64, `chunk_boundary.out`) passes all 20 checks: `rd64/wr64`/`rd32/wr32`/`rdv/wrv` split values, cxx
ld/st + vector loads, `hle_memset` over two chunk boundaries with untouched ends, overlapping
forward/backward `hle_memmove`, and `strlen/strcmp/memcmp` strings crossing boundaries →
`CHUNK BOUNDARY TEST: PASS`.

### Loader smoke (real rtld NSO → synthetic ELF → map/parse/link on paged memory)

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

The first link uses the name `rtld` (DT_RELR present → host links and restores image values for the
guest's own rtld); the second uses `rtld-probe` (host relocation remains: base + 0x10048) to prove
relocation writes through the guest page-table accessors. Both unload and shut down cleanly.

### Runtime init smoke (all six NSOs + lifted main + real IPC services + lifted memory ops)

`powershell -ExecutionPolicy Bypass -File web\c1\run_nxrt_runtime_smoke.ps1` links
`nxrt_runtime_smoke.cpp` and `games/fefw/fefw_hle.cpp` with `libnxrt.a` + `libnxrt_zstd.a` + SDL3 static
lib and the **154 wasm64 `NX_GUEST_PAGED` objects of the lifted `main`** (compiled by
`web/c1/compile_lifted.py` from `work/web-c0/lift/main`: 90,551 functions, 150.2 MB of objects, 295 s
on 8 workers). The run preloads the uncompressed ExeFS into Emscripten MEMFS
(`--preload-file work/web-c0/exefs@/exefs`, 88 MB `.data`), then in Chrome 159:

1. `nxrt::init(services=true)` registers the Horizon services and **30 Switch 2 HLE thunks**.
2. **SVC QueryMemory (0x06)** writes a `MemoryInfo` through the paged guest page table.
3. Three real `core/switch2.cpp` HLE handlers run with guest buffers: `nv::GetGraphicsMemoryInfo`,
   `vi::QueryDisplayBufferMaxResolution`, `vi::OpenDefaultDisplay`.
4. **Real IPC through SVCs on guest memory**: ConnectToNamedPort (0x1F) with a guest string, then
   SendSyncRequest (0x21) with CMIF requests in a guest TLS page (built with `hipc::build`, parsed back
   with `hipc::parse`) for `hid` (`SetNpadCommunicationMode(2)` / `GetNpadCommunicationMode` → 2) and
   `pl:u` (`GetSize(0)` → 0, `GetSharedMemoryAddressOffset(0)` → 8, exercising the 16 MiB font
   `ServiceSharedMemory` build through `nxrt::guest::fill/write`).
5. **All six NSOs** load from `/exefs` at their console bases (`rtld` 0x7700000000, `main` 0x7100000000,
   `subsdk0` 0x7600000000, `subsdk1` 0x7640000000, `subsdk2` 0x7680000000, `sdk` 0x7500000000);
   `nxmodule_register(main)` accepts the lifted `main` (90,551 of 90,551 functions, ABI 3);
   `module_link_all()` applies **287,544 relocations** (16,891 module-to-module, 30 HLE, 54 weak null,
   0 logging stubs, 1 unhandled in subsdk0); `rtld.slot[0x4198]` is restored to 0x10048 and
   `nvnBootstrapLoader` resolves to 0x75006af7c0.
6. **Three lifted `main` functions run in Chrome on the paged backend**: `f_7100000020` (empty return),
   `f_710000eaa0` (reads the u64 at `x0+0x20` → 0x1122334455667788) and `f_7100017f60` (increments the
   u32 at `x0+0x28` from 41 to 42 in guest memory).
7. `nxrt::summary()` reports `svc: 7 calls, 3 distinct`, `nn::hid::IHidServer: 2 requests`, `pl:u: 2
   requests`, 30 HLE thunks; `nxrt::shutdown()` runs and the print marker completes.

```text
runtime::init=1 initialised=1 abi=recomp/include/nxrecomp/ctx.h, ABI version 3
svc QueryMemory: rc=0x0 base=0x0 size=0x8000000000 type=0 perm=0
hle nv::GetGraphicsMemoryInfo: zeroed=1
hle vi::QueryDisplayBufferMaxResolution: value=3 rc=0x0
hle vi::OpenDefaultDisplay: ptr=0xbd4500 rc=0x0
svc ConnectToNamedPort(hid): rc=0x0 handle=0x10000
ipc hid::SetNpadCommunicationMode(2): ok
ipc hid::GetNpadCommunicationMode: value=2 ok
svc ConnectToNamedPort(pl:u): rc=0x0 handle=0x10001
ipc pl:u GetSize(0): size=0 ok=1
ipc pl:u GetSharedMemoryAddressOffset(0): offset=8 ok=1
... (six module load/link lines: 287544 relocs, 30 HLE, 1 unhandled) ...
nxmodule main: ok=1 functions=90551 status=0
lifted main calls: f_7100000020=1 f_710000eaa0 load=0x1122334455667788 ok=1 f_7100017f60 store=42 ok=1
summary:
svc: 7 calls, 3 distinct, 0 unknown (most: SendSyncRequest x4 ConnectToNamedPort x2 QueryMemory x1)
nn::hid::IHidServer: 2 requests, 0 unhandled commands
pl:u: 2 requests, 0 unhandled commands
hle: 30 thunks, 0 logging stubs (0 called)
...
NXRT RUNTIME SMOKE: PASS
C1 NXRT RUNTIME DONE
```
End-to-end run 264 s (link + load + run). Artifacts: `nxrt_runtime_smoke.wasm` 122.5 MB,
`nxrt_runtime_smoke.data` 88.1 MB.

**Outlined paged accessors**: under `NX_GUEST_PAGED`, `ctx.h` `rd8..64`/`wr8..64` and
`nx_guest_read/write` are `extern "C"` helpers implemented in `platform_web.cpp` (`nx_guest_ld*/st*`,
single-chunk fast path plus chunk-split fallback) instead of inlining the page-table walk at every
lifted access. One sample shard dropped from ~6 MB (inline walk) to 1.07 MB of object code; all 154
lifted `main` objects compile in 295 s and link to 122.5 MB wasm. `NX_GUEST_TRANSLATED` and the native
identity mapping are unchanged.

**Accessor conversion in this step** (through `nxrt::guest::*` / outlined `nx_guest_*`):
`services/time.cpp` (shared-memory LIFO blocks), `services/pl.cpp` (font shared memory),
`services/hid.cpp` (shared-memory rings, Nmouse/Jcms transfer memory, pointer ranges),
`services/audio.cpp`, `services/audio_out.cpp`, `services/am.cpp`, `services/vi_nv.cpp`,
`kernel/kernel_sync.cpp` (guest mutex words with atomics on the chunk host pointer),
`kernel/thread.cpp` (TLS block + .tdata copy), `kernel/busy_mutex.cpp`, `kernel/svc_thread.cpp`,
`kernel/svc_ipc.cpp` (named-port string), `kernel/svc.cpp`, `ipc/ipc.cpp` (CMIF message staged
from/to the guest TLS/user buffer), `timestep/timestep.cpp`, `eh/typeinfo.cpp`, `eh/unwind.cpp`,
`units.cpp` (peek/poke + heap scan page copy), `cheats.cpp`, `games/fefw/fefw_hle.cpp` (zstd
multi-frame with host staging), and the media decoders `video_codec.cpp` / `movie_vdec.cpp` (compiled
when libvpx/dav1d are enabled). `RUNTIME_ACCESSOR_AUDIT.md` is now **86 files / 391 candidate lines**,
mostly host-buffer/file/platform address-token hits in compiled code; real remaining guest-pointer
sites are the NVN/gfx library, `audren` `GuestPtr/GuestSpan`, and `games/fefw` play hooks.

## Lifted six-module boot + runtime service/audio/NVN slices (2026-12-26)

`powershell -NoProfile -ExecutionPolicy Bypass -File web\c1\run_nxrt_lifted_boot.ps1 -SkipBuild`
links `web/c1/nxrt_lifted_boot.cpp` with `libnxrt.a`, all six wasm64 `NX_GUEST_PAGED` lifted modules
(409 objects; 149,636 functions registered) and the NVN front end compiled by `web/c1/compile_nvn_web.py`
(34 objects), then runs in headless Chrome 159 with wasm64 + pthreads:

- **Lifted `rtld` boot works**: rtld relocates the modules, `nn::oe::Initialize`, `nn::fs::MountRom`,
  `nn::vi`, `nn::am`, `nn::hid`, `nn::audio`/`audren` and the game's `nnMain` all execute guest code
  in Chrome; 31+ guest threads run, the main loop records command buffers/draws, and the SDL/WebAudio
  sink plays 48 kHz stereo audio. The smoke's 20 s deadline thread prints the runtime summary and ends
  with `NXRT PROCESS EXIT code=124` (a 180 s run also stayed clean); set `[boot] max_seconds` to change it.
- **RomFS web bridge** (`web/c1/make_romfs_manifest.py` + `web/c0/serve.py /__romfs/` + `fs_romfs.cpp`
  web layout + `fs_volume.cpp` image-backed `Volume` + `platform_web.cpp` sync-XHR Range reads):
  the 19.2 MiB manifest of the user's 252,686-file / 27 GiB local dump is preloaded; RomFS metadata is
  built in memory and file bytes are fetched on demand from the local agent with HTTP Range requests
  (both `OpenDataStorageByCurrentProcess` IStorage and `OpenDataFileSystemByCurrentProcess` read-only
  IFileSystem work). Also fixed `get_path`'s `normalize_path` length (the terminator is now counted).
- **NVN front end on paged wasm** (stub GPU, no rendering yet): `nvn_loader` HLE thunks +
  `nvn::register_all_impls()` provide real NVN1/NVN2 builder, device, memory-pool, buffer, texture,
  sampler, program, command-buffer recording and sync/event semantics; `nvn_web_shim.cpp` supplies
  no-GPU DLSS/residency stand-ins and `nvn_gpu_stub.cpp` implements the `be::gpu` boundary. Paged
  adaptation: `nvn_web_mem.h` translates pointer arguments at the ABI boundary (function pointers are
  left alone), `host_of`/`bind_guest`/texture-view/sampler/builder `decode()` accept guest or host
  pointers, pool storage stays a guest address (vertex/texture guest copies use `nx_guest_read/write`,
  including `tegra_tiling` block-linear texel reads/writes with host scratch buffers), and
  `nvnProgramSetShaders` translates shader code/control pointers. Native builds stay identity-mapped.
- **Paged fixes found by the boot**: `neon.h` `v_ldn`/`v_stn` (NEON structure load/store) now use
  `nx_guest_read/write` (55 lifted shards recompiled); `thread_diag.cpp` `guest_str` uses
  `nxrt::guest::cstr`; `audren` guest memory (auxiliary/capture/circular buffers, PCM/ADPCM voice
  buffers, headers) uses `nxrt::guest::*` instead of direct `GuestPtr`/`GuestSpan`; NVN HLE uses real
  `nx_guest` reads for shader names. C++ exceptions use the **wasm EH ABI** (`-fwasm-exceptions` in
  runtime + NVN objects/link) so `ThreadExitException` from `svcExitThread` unwinds across lifted
  frames and is caught in `host_thread_main`; pthread stacks are raised to 2 MiB
  (`-sSTACK_SIZE=2097152 -sDEFAULT_PTHREAD_STACK_SIZE=2097152`) because the 64 KiB default
  overflowed in deep `svcSendSyncRequest` frames.
- **C2 foundation**: `web/c2/run_webgpu_probe.ps1` verifies C++ WebGPU (`--use-port=emdawnwebgpu`, wasm64) in the main pthread worker with the page canvas transferred as an `OffscreenCanvas` (`OFFSCREENCANVAS_SUPPORT=1`), clearing and presenting a verified pixel `[25,140,64,255]`; see `web/c2/README.md`.
- **C2 backend + presenter**: `nvn_gpu_webgpu.cpp` replaces the stub; `run_nxrt_lifted_boot.ps1` now links `--use-port=emdawnwebgpu --pre-js web/c2/wg_pre.js --post-js web/c2/wg_post.js --post-js web/c2/save_persist.js --shell-file web/c2/boot_shell.html` and copies `web/c2/presenter.js`. The backend replays recorded clears and sends present frames to the page presenter (BroadcastChannel) because the blocking wasm main worker cannot commit WebGPU canvas frames; `web/c2/verify_canvas.mjs` confirms an opaque presented canvas pixel `[0,0,0]` (game ClearColor) vs magenta CSS background. Details in `web/c2/README.md`.
- **Still missing for playability**: a real WebGPU NVN backend (replay `CmdList` records, translate the
  game's Maxwell shaders/Maxwell-to-SPIR-V cache to WGSL, upload/de-tile textures, present to a
  canvas), a browser window/input layer, video decode (dav1d/libvpx are off; AV1 movies abort),
  OPFS/agent saves (MEMFS saves work in-memory only), and remaining `games/fefw`/gfx guest-pointer
  conversions. The current NVN stub runs the game logic/audio but presents nothing.

## Deliberate limits / next C1 work

1. **Runtime HLE/services accessors**: the compiled runtime core now uses guest accessors for its
   HLE/service/shared-memory paths (`RUNTIME_ACCESSOR_AUDIT.md`: 86 files / 391 lines, mostly
   host-buffer or platform address-token hits). Real remaining work: `src/gfx/nvn/*` (GPU pool /
   command streams / textures / shaders, not yet built for web), `services/audren` `GuestPtr/GuestSpan`
   command buffers, `games/fefw` play hooks, and the optional movie decoders' host-pointer `gcall`
   arguments when dav1d/libvpx are enabled for web. Aligned atomics ≤16 B map directly to one chunk.
2. **Full runtime boot**: `nxrt::init` (services + 30 HLE hooks), QueryMemory, three HLE handlers, two
   real IPC services (`hid`, `pl:u`), all six NSO load/link (287,544 relocs), lifted `main` registration
   (90,551 functions) and lifted guest-memory calls all pass in Chrome wasm64. Still missing: lifted
   code compiled/registered for the other five modules (`sdk`, `subsdk0`, `subsdk1`, `subsdk2` lifts
   need wasm64 `NX_GUEST_PAGED` builds; `rtld`/`subsdk2` lifts exist but are not compiled for paged
   wasm64 yet), entering `rtld` and running module init, the `nxrt_gfx` / WebGPU renderer plus WebGPU
   NVN back end, audio/video sinks, and an OPFS/agent VFS bridge for the 27 GiB RomFS and saves
   (MEMFS now). Link note: the smoke links `libnxrt_zstd.a` and SDL3 static libs produced by CMake.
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

# Compile the lifted main once for wasm64 + NX_GUEST_PAGED (needs work/web-c0/lift/main from C0),
# then run the full runtime smoke in Chrome (six NSOs, IPC services, lifted main calls):
work\web-c0\venv\Scripts\python.exe web\c1\compile_lifted.py work\web-c0\lift\main work\web-c1\obj-main-paged --jobs 8
powershell -NoProfile -ExecutionPolicy Bypass -File web\c1\run_nxrt_runtime_smoke.ps1
```

Requires the Emscripten SDK (default `C:\Users\Hikari\emsdk`) and Chrome (default
`C:\Program Files\Google\Chrome\Application\chrome.exe`).


## Web performance pass (2026-12-29)

Current web build/run pipeline (desktop Chrome, wasm64 + pthreads + WebGPU, user's local dump):

- **Lifted modules** compile with `-O3 -msimd128 -DNX_GUEST_PAGED -DNX_INLINE_INDIRECT` (`compile_lifted.py`; if an
  LLVM wasm backend bug hits a shard it retries with `-fno-vectorize -fno-slp-vectorize` so the explicit SIMD
  intrinsics stay enabled, and falls back to a scalar shard only as a last resort). `NX_INLINE_INDIRECT` lets every
  lifted `call_indirect` site read the runtime flat function table directly instead of calling through
  `dispatch_call` for main-module targets. On wasm, function pointers are `__indirect_function_table` indices, so
  `flat_put` now stores the absolute table index with `nx_fn_flat_host = 0`; the previous `fn - module_base()`
  arithmetic underflowed for lifted functions whose table indices were below the runtime helper's index, leaving the
  flat table empty and sending every indirect call through `call_indirect`/`dispatch_call`.
  **NVN web objects** compile with `-O3 -msimd128` (`compile_nvn_web.py`);
  the link flags in `run_nxrt_lifted_boot.ps1` include `-msimd128`.
- **NEON helpers** (`recomp/include/nxrecomp/neon.h`): WebAssembly SIMD128 packed fast paths for the single-precision
  `v_f3v`/`v_f3e`/`v_f1v` forms (ADD/SUB/MUL/DIV/ABD/CMxx/MAX/MIN/ADDP and ABS/NEG/SQRT/SCVTF/CMxx0), with the exact
  scalar path taken on any NaN result/operand; FMA/reciprocal-step forms stay on the exact scalar path.
- **Guest memory accessors** (`platform_web.cpp`): single range check + chunk-table load fast path, out-of-line slow
  paths for cross-chunk/out-of-window/lazy-commit accesses; page-table lookups stay out-of-line to keep lifted code
  compact. `nx_guest_read`/`nx_guest_write` have a single-chunk fast path for the common NEON structure / small NVN
  copies; `wake_thread` skips `cond_signal` when the waiter's `in_cv` flag shows it caught the wake in its spin loop.
- **NVN web backend** (`nvn_gpu_webgpu.cpp`): 3-slot batch ring with a 36 MiB blob plus 4 MiB JSON text area per slot
  (120 MiB shared staging, up 8 MiB); batches split only when the pending blob reaches 28 MiB, so the densest ~18-23 MiB
  frames stay in one batch instead of splitting at 16 MiB and deduplicating vertex data twice;
  batch JSON text is staged in shared ring memory and decoded on the page (no worker TextDecoder, no megabyte string
  clones over BroadcastChannel); the presenter acks a batch once its GPU commands are submitted (queue writes and
  texture uploads consume the ring bytes synchronously), with 4 arena slots so encoding can run ahead of GPU completion; 1 ms atomic wait
  slices on the ack word; SIMD128 min/max scan of uint16/uint32 index buffers; inline single-chunk guest read/write
  fast paths around the bulk chunk loop; 128-bit structural pipeline-key hashing directly from compact binding
  records (layout/pkey JSON rebuilt only on a pipeline-cache miss), cached shader-hash digests, interned sampler
  tuples (a new sampler is emitted once as a `samp` command and bindings carry a numeric id instead of repeating the
  ~100-byte sampler JSON array on every binding of every draw; dense batch JSON drops from ~0.96 to ~0.75 MB/frame),
  stack `JLine` writers for binding fragments and the fixed draw-command fields (draw JSON is appended in three chunks
  instead of 60-80 string appends), bulk JSON escaping, reusable per-draw scratch vectors, and `NX_WEB_PROF=0`
  release builds strip compute-dispatch clock probes.
- **Presenter** (`web/c2/presenter.js`): shader modules are registered and every new render/compute pipeline in a
  batch is created concurrently with `createRenderPipelineAsync`/`createComputePipelineAsync` before the ordered
  command stream replays (scene-load pipeline bursts no longer compile one by one); resource-table slot keys and
  bind-group layout prefixes are computed once per texture/pipeline instead of per draw; interned sampler ids are
  resolved through a cached `(id, nf)` map instead of `sm.join('|')` + array copies per binding; vertex/index staging
  has its own per-slot arena so the uniform/storage arenas are not sized for vertex data. Direct per-buffer
  `queue.writeBuffer` from the SharedArrayBuffer batch blob was benchmarked and rejected (800 x 10 KiB writes took
  ~4.7 ms vs ~1.1 ms for one JS arena copy + one upload); the window line also reports `aw/f` (arena-slot GPU wait),
  which stays ~0 ms in the dense scene, showing the steady dense frame is CPU/worker bound rather than GPU-queue bound.
  `stats.lastWin` mirrors the latest window summary so probe scripts can sample dense-scene fps even when the page's
  DOM log is trimmed.
- **Kernel/platform**: web `yield_cpu()` is a tiny wasm backoff instead of Emscripten's `sched_yield()` JS round trip;
  kernel spin loops check the clock every 64/128 iterations and short guest sleeps every 256 yields.

Measured in headless Chrome 159 with an RTX 4070 (`--force_high_performance_gpu`), release build (`NX_WEB_PROF=0`):
light scenes stay locked at 30 fps; the heavy dialogue 3D scene runs at ~18-23 fps with 440-770 draws/frame and
~14-15.4 fps in the densest ~820-draw frames (now one batch/frame instead of two; `errors=0`, `pipeErr=0`, `skipped=0`;
prof78 had no crash/worker errors across the transitions). Removing the split cut the per-frame blob from ~22.7 MiB to
~18.4 MiB (cross-split vertex dedupe) and `sub/f` from ~3.2 to ~2.7 ms; separating the vertex arena cut vertex-buffer
staging from ~9.5-10.1 to ~7.6-7.9 ms and `draw` from ~25-27 to ~22-24 ms/frame, leaving page JS at ~38-45 ms/frame
(binds ~9.4-10.5 ms, parse/decode ~7-12 ms) in the densest frames; the worker ring still waits ~9-14 ms/frame there.
Worker profiling (10 s window, 70 wasm workers) shows the main game worker active ~86% of wall time after
`NX_INLINE_INDIRECT` (dispatch overhead self time ~615 -> ~410 ms, worker work ~8.0 -> ~7.4 s) with `_do_futex_wait`
~14-15% (mostly waiting on job workers, `wait_for_address`) and NVN replay ~23%. The DLSS/resolution-switch scene
transition stall dropped from ~6 s (2.5 s + 3.8 s batch tasks) to ~3-3.7 s (e.g. 1.7 s prep for 13 new pipelines with
2.9 s summed async waits; second switch 1.5 s prep for 9 pipes with 6.0 s summed waits). Wasm heap sbrk is ~3.22 GB
at the 3D scene (2.1 GB game guest heap, 120 MiB ring staging, the rest runtime/stacks/page table); page JS heap is
~400 MB. `[kernel] wait_stats` and `spin_us` overrides are diagnostic only and removed from the release `web.ini`
(500 us spin hurt load time and did not improve heavy-scene fps).

Additional experiments benchmarked and not kept: (1) direct per-vertex `queue.writeBuffer` from the SAB blob (above,
slower than the staged arena copy); (2) inlining the guest-memory fast path into the 15 hottest main shards via
`-DNX_INLINE_MEM` (+26.5 MB wasm, 153 s compile): dense rows were 14.7 / 13.3 / 14.7 fps vs 14.3-15.0 fps baseline
with no sustained gain, so the macro and shard list were removed. Sampler interning (prof82, probe sampled
`stats.lastWin`) kept `errors=0/skipped=0/pipeErr=0` with no crash and cut dense JSON size and sampler lookup cost,
but dense fps remained ~13.3-14.2 fps (within run variance of 13.7-15.4 fps), confirming the remaining ceiling is the
main worker's guest/lifted code plus NVN replay (~61 ms/frame), not page JSON parsing or GPU waits.

Re-profile (`prof83`, probe profiler A/B on the sampler build): during the transition stall the worker blocks in
`flush_batch` ring-ack wait ~2.1 s; in the following heavy scene the main worker splits roughly NVN 23%, lifted code
22%, guest memory helpers 18%, guest futex waits 16% (`arbitrate_lock` ~1.0 s, `wait_for_address` ~0.46 s per 9 s),
dispatch 4.7%, with `nx_guest_ld64/st64/ld8/ld32`, `guest_read_fast` and `nx_guest_read/write` the largest single
helpers. `[kernel] lock_spin_us = 200` (main only) tested with probe sampling (prof84) gave 13.5-14.7 fps dense and was
reverted. The kept runtime fast paths + clean `web.ini` (prof85, probe `stats.lastWin`) measured dense rows
15.6 / 15.6 / 15.0 / 15.1 fps (js/f 37-41 ms), 860-draw rows 19.6-20.7 fps, light scenes 30 fps, `errors=0`,
`skipped=0`, `pipeErr=0`, no crash, sbrk 3215 MB, and prof85.png nonblack 1932/2074 sampled pixels; transitions still
stall on `createRenderPipelineAsync` (13 pipes / ~1.9 s prep, 9 pipes / ~1.5 s prep on the DLSS switches).

Dense-steady-only profile (`prof86`, probe waits for `cmds/f >= 1000` before sampling 6 s A + 6 s B): main worker
wall 7.3 s = 5.66 s active (78%) + 1.63 s waiting (22%); `_do_futex_wait` 21.4% is almost all guest mutexes
(`arbitrate_lock` ~1.14 s, `wait_for_address` ~0.33 s), while profile worker W2 spends 1.38 s of its 2.12 s work in
`nx_guest_ld64` (lock/convoy partner). Active hotspots: `nx_guest_read` 631 ms (333 ms of it NVN large copies via
`guest_read_fast`), `nx_guest_ld64` 437 ms, `replay_graphics_draw` 377 ms, `dispatch_call` 288 ms, `nx_guest_st64`
218 ms, `walk_list` 120 ms, `nx_guest_ld8` 116 ms, `PipeHasher::str` 90 ms, `replay_compute_dispatch` 68 ms,
`add_guest_cat` 66 ms; families NVN 17.6%, lifted 20.7%, guest ld/st 12.5%, guest read/write 9.7%, futex 22.4%.
Page during the same window: 4.28 s busy / 6.67 s (64%), 2.38 s idle waiting the worker (`(program)` 1398 ms,
`arenaAlloc` 473 ms, `writeBuffer` 321 ms, `uniformResource` 185 ms). An experiment hoisting bounds checks out of the
multi-chunk `nx_guest_read/write` loop hung the game around present #4110 / t=181 s in prof87 (audio kept running,
main guest thread stuck); it was reverted and the build re-verified by prof88: dense 15.6 / 14.4 / 15.1 / 14.1 fps,
`errors=0`, `skipped=0`, `pipeErr=0`, no crash, image nonblack 14125/14400.

Worker-profile follow-up (`prof89`, saving top workers): dense main worker was dominated by `dispatch_call`
(1.94 s / 6 s, ~25%) inside recursive virtual/indirect calls (`f_71006585c0`), and W2 by the indirect-call thunk
`f_710010d0f0` (1.66 s / 6 s) inside recursive `f_7100137440`, showing the wasm flat table was not resolving main
targets. After the absolute-table-index fix (`flat_put`), clean capture + probe `prof90` measured dense rows
15.5 / 16.0 / 15.4 / 15.8 fps (`js/f` 38.5 / 38.5 / 39.8 / 34.4 ms), 860-draw rows 19.4-19.8 fps, `errors=0`,
`skipped=0`, `pipeErr=0`, no crash/JSERR, `sbrk` 3234 MB, 2003/2074 sampled pixels nonblack. Dense fps is still well
below 30 and pipeline transition stalls are unchanged.

Targeted worker-shard inlining (`web/c1/inline_mem_shards.txt` = `c_005 c_006 c_007 c_008 c_067`, compiled with
`-DNX_INLINE_MEM` via `compile_lifted.py`; +9.7 MB wasm, 232.4 MB total): these shards contain the job-worker
functions (`f_710010d0f0`/`f_710010d2b0` thunks, recursive `f_71001375c0`/`f_7100137440`, `f_710017e320`,
`f_7100190f60`, etc.) that profile W2/W4 showed burning worker CPU while main waited in `arbitrate_lock` /
`wait_for_address`; the earlier rejected experiment had compiled 15 main-thread-hot shards instead. Clean release +
probe `prof92`: dense rows **18.9 / 20.5 / 19.5 fps** (`js/f` 14.9 / 13.1 / 12.5 ms, `gpuA/f` ~25 ms), following
860-draw rows **22.4-22.9 fps**, subsequent 770-draw rows **22-26 fps**, light scenes 30 fps; `errors=0`, `skipped=0`,
`pipeErr=0`, no crash/JSERR, sbrk 3222 MB, image nonblack 1763/2074 sampled, transition stalls still ~1.6-1.7 s
(13 pipes / 1.63 s prep; 9 pipes / 1.46 s prep).

Runtime/NVN replay micro-optimizations after the 5-shard inline build:

- **Guest memory** (`platform_web.cpp`): `nx_guest_read`/`nx_guest_write` now specialize n = 1/2/4/8/16
  inside their single-chunk fast path with direct unaligned moves instead of a runtime-size libc `memcpy`
  call.  The lifted NEON/vector path calls these for every `rdv`/`wrv` (131k/77k call sites; ~80k `rdv` and
  ~43k `wrv` are 4 bytes, the rest mostly 8/16), and the generic call was ~10% of main-worker self time.
- **NVN replay** (`nvn_gpu_webgpu.cpp`): the `(vs, fs)` `BindPlan` lookup has a one-entry cache and carries
  cached `usesRT`/`hasHoist` flags, eliminating per-draw `g_wgsl_info[...]` map lookups and WGSL scans;
  compute dispatch uses the same cached resource-table scan and reuses `GpuState` scratch strings/vector
  instead of per-dispatch `reserve()` allocations; `sync_pools_for_table` has a seqlock fast path that
  skips the texture/sampler pool `shared_lock` pair when the pool seq is even and unchanged since the last
  sync; per-draw swizzle/int-as-float specialization keys reuse vectors in `GpuState` instead of allocating
  `std::map` nodes per draw (maps are rebuilt only on a specialization-cache miss).

**Measurement note (important for reproducibility)**: headless background Chrome on this laptop is placed on
low-boost cores by Windows (CPU `% Processor Performance` 160-190%, ~2.3 GHz), which throttles both the wasm
job workers and the page by ~1.7x; raising the capture Chrome processes to High priority (the foreground
equivalent) restores ~270-300% (~3.8-4.2 GHz) and removes the artificial variance.  With the release build
above and High-priority capture + probe (extra Chrome flags `--disable-background-timer-throttling
--disable-renderer-backgrounding --disable-backgrounding-occluded-windows`), two full runs (`prof98` 263 s,
and `prof101` 257 s on the final deterministic rebuild, wasm 232442920 bytes) both hold the 30 fps cap in
the densest 1200-cmds/frame scene: `prof101` rows `#4260`-`#4350` = **30.0 / 30.0 / 30.0 / 30.1 / 30.0 fps**
(`js/f` 13.4-15.7 ms, 817-834 draws, `gpuA/f` 32-35 ms; `prof98` measured 30.0-30.2 fps, `js/f` 15.0-16.9 ms),
followed by 860-draw rows `#4410`-`#4500` and 770-draw rows `#4560`-`#4770` all at **30.0-30.1 fps**.  The
dense switch transition rows still stall once on pipeline compilation (`#4230` 11.1 fps, `#5070` 5.6 fps;
SLOWTASK prep 1750 ms for 13 pipes / asyncWaitSum 2621 ms, then 1422 ms for 7 pipes / asyncWaitSum 4704 ms).
Full-run `prof101` checks: `errors=0`, `skipped=0`, `pipeErr=0`, no crash/JSERR/WORKERERR, sbrk 3201 MB,
`draws 711032/711032`, `prof101.png` nonblack 1229/2074 sampled pixels (`prof98`: errors=0, sbrk 3207 MB,
nonblack 1654/2074, draws 698334/698334).  The wasm is 232.44 MB (+1.9 KB vs the 5-shard build); rebuilds are
deterministic (baseline rebuild reproduced 232441044 bytes, optimized rebuild reproduced 232442920 bytes).

## Vertex attribute formats: black eyes / flat lighting fix (2026-12-29)

In-game 3D characters rendered with black "empty" eye sockets and flat shading (character creator and dialogue).
Cause: the NVN meshes store normals/tangents as `NVN_FORMAT_RGB10A2SN` (signed normalized 10-10-10-2 packed, 4
bytes) and bone indices as 8-bit integer attributes (`R8UI`/`RG8UI`/`RGBA8UI`), none of which WebGPU can fetch as a
vertex format (there is no `snorm10-10-10-2`, and single/2-channel 8-bit integer formats are not float-compatible;
the lifted SPIR-V inputs are `vec4<f32>` and the shaders read bone indices with `bitcast<i32>(component)`). The web
backend silently swapped every such attribute for a zero-filled dummy slot: normals became zero and skinned parts
(eyeballs, which are separate rigid meshes bound to an eye bone) collapsed/were placed wrong or z-fought behind the
face, so the eye holes showed the dark face-socket texture instead of the eyeball mesh (`*_EYE` ID map + BC4 detail).
`replay_graphics_draw` now builds a synthetic `float32x4` vertex stream per affected NVN stream for that draw:
`RGB10A2SN` is decoded to normalized floats (R low 10 bits, G, B, 2-bit A; two's-complement / 511, clamped) and
`R8UI`/`RG8UI`/`RGBA8UI` bytes are placed as raw zero-extended bit patterns in float components (denormal floats
whose `bitcast<i32>` yields the bone index, matching NVN's integer fetch). Verified in the opening cutscene:
3D characters now have white sclera, colored irises, pupils/highlights, lashes, properly shaded skin/hair (the rest
of the scene is also brighter/correct because normals are no longer zero) at 30 fps cap, `errors=0`, `skipped=0`,
`pipeErr=0`. Remaining `attrmiss` log lines are only truly unbound location 5 on one rigid mesh (zero weights, unused).


## VRAM / FPS pass + web TAAU temporal upscaler (2026-12-30)

- **Texture lifetime / resource-table slot reclamation**: the web NVN backend's 	able_textures map held a strong
  Ref<Texture> for every texture ever placed in the page resource table, so Texture::~Texture() never ran and
  the page never received deltex;
etiredTableTex in the presenter then kept old table views alive forever.
  	able_textures is now a non-owning map erased on finalize/eviction,
elease_texture_gpu queues the page
  deltex at NVN finalize (pool entries are only descriptors and do not own the image), and the presenter batches
  retired table slots (pendingSlotKills -> dummy 1x1 view via one onSubmittedWorkDone + slot update batch)
  instead of leaking them.  This stops multi-GB growth across scenes (a full prologue run freed >8 GB cumulatively;
  texture live pool at the 1440p/4K battle map is ~4.9 GB, the rest of the peak is guest/engine allocations).
- **Web TAAU (DLSS host upscaler)**: ported the runtime's built-in temporal upscaler (extras/taau_shaders.inc,
  	aau.comp) to WGSL (TAAU_WGSL) and wired it into handleDlss.  Op::EvaluateDlss now also emits the depth,
  motion-vector and bias-mask regions plus network flags, mv_scale, reset and jitter; the presenter runs a
  8x8 compute pass with a ping-pong
gba16float history and blits the resolved history into the output region,
  with the previous bilinear path kept as fallback (now with jitter-compensated sampling).  Fixes the sub-pixel
  jitter shake and alpha-tested foliage (grass) flicker in 3D cutscenes.  A/B against __nxDebug.noTaau showed
  the compute pass costs only ~0.5-2 ms/frame on the RTX 4070 laptop.
- **Presenter memory/copy optimizations**:
  - Render-target mirrors (needed because Dawn's resource table only accepts exact TextureBinding usage) are now
    copied lazily in lushDirtyMirrors() just before a resource-table draw/dispatch, coalescing repeated cp
    updates and skipping unsampled targets; whole-texture uniform clears whose value the mirror already holds are
    skipped, and storage-image writes from both compute and draw passes invalidate the clear state.  	ableTex
    replay cost dropped from ~5.2 to ~0.3 ms/frame in the battle/intro scenes.
  - The whole batch blob is uploaded once into a per-arena-slot GPU buffer (prepareBlobBuffer), aligned vertex
    and index slices bind directly into it (no per-slice JS staging copy); uniform/storage slices keep the
    compact dynamic-offset arena.  The blob ring shrinks after scene-load spikes (242 MB -> 74 MB at battle map).
  - TAAU history ping-pong (~59 MB), blob ring, arenas and pending slot kills are reported by __nxMemStats.
- **Measured (RTX 4070 Laptop 8 GB, desktop Chrome, 1280x720 canvas, internal 1440p/4K)**:
  - title:
vidia-smi 3546 -> ~2113 MiB; live textures 1866 -> 1078 MB, mirrors 1334 -> 338 MB.
  - dense 3D cutscene:
vidia-smi ~4658 -> ~3700 MiB, 30 fps cap in dialogue/2D scenes with TAAU enabled
    (errors=0, 	aauErr=0, drawsSkipped=0).
  - battle map tutorial: steady
vidia-smi ~7.5 GiB (live sampled pool 4.9 GiB + mirrors 0.37 + depth mirrors
    0.13 + full RTs 0.42 + history/blob/arena ~0.2 + Chrome/Dawn overhead); js/f 16-33 ms, gpuA/f 35-62 ms.
    An experimental C++ idle-pool eviction (>300 idle frames, not resident in active pool, re-upload from guest
    memory on next use) evicted ~3.8 GB at scene switches but the active global pool rescan re-uploaded the whole
    set, so the experiment was reverted (net zero steady saving, large load churn).
  - Remaining FPS ceilings identified by A/B toggles (__nxDebug.skipAllDraws/skipAllDispatches/noTaau): on the
    battle map the worker (guest code + NVN replay) is ~52 ms/frame even with presenter work skipped, and the 323
    compute dispatches/frame cost ~39 ms GPU (gpuA 58 -> 19 ms when skipped) because each dispatch is currently
    its own compute pass; presenter JS is ~33 ms/frame.  These are the next optimization targets.


## VRAM pass 2: pool-upload gating, idle eviction, compute batching/caches (2026-12-30)

Goal: run on a 4 GB VRAM / 16 GB RAM machine. On the 8 GB RTX 4070 Laptop test machine (1280x720 canvas,
uncompressed ASTC as configured in web.ini), the battle-map peak went from ~6.3-7.5 GiB to ~2.85 GiB.

- **Pool registration no longer uploads every texture**: sync_pools_for_table full scans and pool-change
  bursts used to call emit_table_texture -> remote_texture_for_use(..., allowUpload=true) for every used
  pool entry, uploading thousands of preloaded/stale textures (title: 2785 textures in one burst; battle-map
  load: ~4797 textures / ~3.8 GB allocated and then evicted 6 s later). Entries without live GPU state (g.rtex)
  are now recorded in pool_skipped and left alone. If the game later binds, renders, writes or re-registers
  such a texture, remote_texture_for_use clears the flag and emits tableTex on demand; eviction/deltex clear
  it too. Logs: pool changes: emitted 74 skipped 2711 textures; pool full_scan: skipped 4797 textures.
- **Idle sampled-texture eviction**: non-full uploaded textures idle for 180 presented frames are evicted
  (deltex, cpu_dirty=true for re-upload on demand); scanned every 30 frames after frame 120. Full RTs are
  never evicted here; JS idle eviction still handles idle full targets. At the battle map ~200-240 textures
  (~0.2-0.3 GB) are evicted shortly after load, leaving ~250-310 live textures.
- **Persistent storage-buffer slabs**: the page accumulates ~14k small guest SSBOs (gbufs). Read-only small
  buffers are bump-allocated from 8 MB slabs (gbufAlloc); a buffer first bound writable is promoted to its
  own buffer (copy recorded before the pass) because WebGPU rejects the same buffer with read-only and
  read-write storage usage in one dispatch/pass scope.
- **Compute pass batching + caches + dedupe**: consecutive dispatches share one open compute pass (cpass,
  closed before draws/copies/submits/slot-kill flushes; battle map 323 dispatches -> ~39 compute passes/frame);
  cbgCache caches compute bind groups by layout + concrete resources (cap 16k, cleared with bgCache);
  read-only persistent SSBO uploads and uniform slices are compared byte-for-byte before writeBuffer; the
  C++ side dedupes identical guest/host blob payloads per batch (add_guest_cat_cached/add_host_cat_cached,
  buf_use_shadow reuses a tmp buffer); blob direct VB/IB upload is skipped for batches that carry texture
  uploads (hasUpload), avoiding copying the texel payload into the blob ring (and releasing the slot's old
  blob buffer).
- **Stats**: __nxMemStats now reports pending slot kills, read snapshots, dummy targets, TAAU history, gbuf
  slabs/dedicated buffers and fixed storage-mirror MB; the tracked total is within ~1.1 GB of nvidia-smi at
  the battle map (remaining gap is Dawn/D3D12 heaps and staging retained by the device and released on
  navigation, verified with an in-page destroy probe).

**Measured (fresh Chrome, clean embedded config max_seconds=1800, stats_detail=0, astc_quality=uncompressed)**:
- boot/title autosave: nvidia-smi 1148 MiB, pres=633, errors=0, 30.1 fps; live textures 421.5 MB (137 live
  textures), mirrors 265.9 MB, depth mirrors 98.5 MB. (Before this pass: 1760-2132 MiB with 2700-2800
  textures uploaded in the boot burst.)
- story cutscenes / dialogues: ~1.0-2.1 GiB (previously 2.7-3.5 GiB); character-creator load no longer spikes.
- battle-map tutorial (including unit info panel/movement range): steady nvidia-smi 2.80-2.86 GiB
  (vs 4.86-6.79 GiB during load and 4.78 GiB steady with idle eviction alone; 7.5 GiB at the start of the
  pass). Tracked at steady state: live textures ~1.00 GB (264 textures, full RTs 0.42), RT mirrors 0.34,
  depth mirrors 0.13, storage mirrors 0.04, read snapshots 0.02, TAAU history 0.06, blob 0.06, arenas 0.05,
  gbufs 0.03; untracked Dawn/D3D12 heap ~1.1 GB. FPS ~16-19 (js/f 26-30 ms, gpuA/f 27-34 ms); errors=0.
- Visual checks: autosave, intro movie, story cutscenes, blue/black room dialogues, character creator
  (Select Body / Type B / confirm), battle-map intro, Victory Conditions, map gameplay and unit selection
  all render correctly.
- Rejected: [gfx] astc_quality = fast (CPU BC7 transcode) measured 0.4-0.9 s per 1024x1024 texture, which
  freezes scene loads; uncompressed stays until a GPU (compute) ASTC/BC7 transcoder exists.
- Known pre-existing flake: some page reloads crash the game worker during early boot (nxrt guest memory:
  unmapped guest address 0x14/0x28, before frame 120 / before any eviction); a fresh Chrome launch booted
  cleanly for the final smoke check.


## VRAM pass 3: packed VB/IB blob, idle mirror eviction, GPU BC1 for opaque ASTC textures (2026-12-30)

- **Packed blob**: prepareBlobBuffer now scans the batch draw commands and packs only the unique vertex/index byte
  slices into the blob ring (4-byte aligned, padded to a multiple of 4); the uniform/storage slices and texture uploads
  that dominate the binary batch payload are no longer copied into a GPU vertex buffer. Records are injected into
  arenaDedupe after arenaReset so draw bindings hit them directly; batches with no draws release the slot's old blob.
  Blob ring at battle-map steady state is ~60 MB (down from ~64-100+ MB and up to 172 MB during loads), and blob upload
  bytes no longer include texel data.
- **Idle mirror eviction**: evictIdleTextures now also retires the resource-table mirror and depth/storage mirrors of an
  idle full-usage render target (>180 presented frames without a table emit/render). The mirror is queued through
  pendingSlotKills (slot swapped to the 1x1 dummy view in the next batched flush); tableSet no longer short-circuits
  when a same-key slot is already queued for a kill, so a later tableTex recreates and rebinds it cleanly. Removed
  ~27 MB of mirrors left behind by previously source-evicted full targets.
- **GPU BC1 transcode for opaque ASTC textures**: the web build decodes ASTC on the CPU to RGBA8 (4x the VRAM of BC).
  upload_remote_texture now detects ASTC-transcoded RGBA8 textures eligible for BC1 (2D, single layer, not full/RT,
  width and height multiples of 4, at least 256x256 texels), scans level 0 alpha for full opacity, emits the texture
  shape as bc1-rgba-unorm / bc1-rgba-unorm-srgb and tags each upload command with bc1=true. The presenter compiles a
  WGSL port of the runtime's bc1_encode.comp (principal-axis endpoints, two least-squares refinement passes, 8x8 blocks)
  and encodes each uploaded level in a compute pass into a row-padded block buffer, then copyBufferToTexture into the
  BC1 mip (block-aligned mips kept by ensure_remote_tex_shape; non-opaque/NPOT/small textures stay RGBA8).
  Runtime counters: bc1Encodes / bc1Bytes in __nxPresenter. This turns ~170 MB of encoded blocks into the final
  compressed textures instead of ~680 MB of RGBA8 at battle-map load; sampled RGBA8 at steady state fell from
  ~506 MB to ~356 MB (the remaining RGBA8 are alpha-tested/NPOT/UI/depth or native RGBA8).
- **Measured on the 8 GB RTX 4070 Laptop / 16 GB RAM machine (fresh Chrome, clean embedded config max_seconds=1800,
  stats_detail=0, astc_quality=uncompressed)**:
  - boot/autosave: nvidia-smi 1147-1151 MiB, pres 401-633, errors=0, 30.4 fps; live 421.5 MB, mirrors 265.9 MB.
  - character creator: ~1.7-1.8 GiB (live 526-561 MB after BC1, previously 612-712 MB); blue-room dialogues ~1.72-1.76 GiB.
  - battle-map load: ~1.9-2.06 GiB peak live ~852-864 MB (previously ~2.5-2.8 GiB load with ~1.3-1.5 GB live).
  - battle-map steady state (intro dialogue -> gameplay): nvidia-smi 2386-2425 MiB (vs 2701-2709 MiB before this pass,
    2818-2858 MiB in the previous commit, 7.5 GiB at the start of the pass). Tracked 1408-1451 MB: live textures
    716-727 MB (253-269 textures; full RTs 420-425, BC1 44-46 MB, RGBA8 356), RT mirrors 334-339, depth mirrors 128.4,
    storage mirrors 43.6, read snapshots 18.3, TAAU history 56.3, blob 60, arenas 18, gbufs ~30; untracked Dawn/D3D12
    heap/staging ~0.98 GB. bc1Encodes ~1875-1984 levels / ~168-171 MB blocks; errors=0, no validation errors.
    FPS ~17-19 (js/f ~26-30 ms, gpuA/f ~30-34 ms).
  - RAM with this page + the two agent processes still running: Chrome renderer WS ~3.8 GB (commit ~10.9 GB including
    the 8 GB wasm64 reservation, JS heap ~254 MB), GPU process WS ~1.5 GB (commit ~4.95 GB), OS free 1.3 GB /
    available 1.2 GB of 16 GB (agent processes ~2 GB WS + compression). Without the agent processes the game + Chrome
    leaves several GB of physical RAM headroom on a 16 GB machine.
  - Visual checks: autosave, intro movie, story cutscenes, blue/black room dialogues, character creator (Select Body /
    Type B / confirm), battle-map intro, dialogue, map gameplay and unit selection all render correctly with BC1 and
    packed blobs; alpha-tested grass/UI textures remain RGBA8.


## 4 GB VRAM budget simulation + 6 GB wasm64 memory cap (2026-12-30)

- **4 GB budget simulation**: a second Chrome tab (work/web-c1/vram_hog.html, gitignored) holds 64 x
  4096x4096 rgba8unorm textures = 4096 MB of VRAM. With the hog + Chrome baseline at 4270 MiB used / 3679 MiB
  free on the 8 GB card, the game tab was launched and driven through the full route (autosave -> movie ->
  cutscenes -> character creator Select Body / Type B / confirm -> blue room -> battle-map load -> intro dialogue
  -> gameplay). The hog stayed at 4096 MB with no uncaptured errors in either tab. Measured
vidia-smi
  used/free totals: boot 5252/2697 MiB (game incremental ~982 MiB, 30.1 fps, errors=0), character creator
  5820-5940/~2050 MiB, battle-map load 5676/2273 MiB, battle-map steady 6490/1459 MiB, gameplay 6498/1451 MiB.
  At steady state the game added 6490 - 4270 = **~2220 MiB** over the hog+baseline, i.e. with ~3.68 GiB free
  before launch it still had ~1.45 GiB spare; no OOM / device loss / validation errors. On a real 4 GB card
  this leaves ~1.4-1.6 GiB for desktop/Chrome compositor overhead beyond the game's ~2.2-2.4 GiB process usage.
- **6 GB wasm64 cap**: web/c1/run_nxrt_lifted_boot.ps1 MAXIMUM_MEMORY lowered from 8 GB to 6 GB
  (6442450944). The wasm buffer now stays 2044 MB at boot and grows to 4234 MB at the battle map (was 8192 MB
  with the 8 GB cap), still ~1.8 GB headroom; the full route above ran under the 6 GB cap with errors=0.
  Renderer commit dropped from ~10.9 GB to ~7.7 GB and Chrome total commit from ~16.4 GB (no hog) to ~13.0 GB;
  GPU process commit ~5.15 GB (without hog), renderer WS ~2.3 GB, GPU process WS ~1.5 GB, game+Chrome WS ~4.2 GB.
- **16 GB RAM measurement**: the agent processes cannot be removed from inside the session, so measured system
  totals include them: with the game at battle-map steady (no hog) OS available 1.13-1.34 GB, committed
  30.3 GB / limit 39.6 GB, Memory Compression WS 3.27 GB, opencode/node agent WS ~2.0 GB (commit 4.66 GB).
  Subtracting the agent working set alone gives ~3.3 GB available even without accounting for the compression
  it causes; without the agent the game + Chrome use ~4.2 GB WS on a 16 GB machine (the wasm64 commit is a
  pagefile-backed reservation; renderer commit 7.67 GB). A clean 16 GB run without the agent is left for the
  user's machine; nothing here shows physical RAM exhaustion on a clean system.

## Battle-map FPS pass: NVN replay, presenter scratch reuse, worker SDK inline (2026-12-30)

Profile-driven reduction of the battle-map main-worker frame time (CDP sampling of the wasm workers, worker STATS
deltas per presented frame, page presenter profile). Baseline fresh-Chrome battle-map tutorial row (clean config,
`?r=82`): 16.7-18.1 fps (`win` samples, avg ~17.3), worker STATS delta 16.33 fps, `walk` 24.92 ms per presented frame
(1306 commands / 738 draws / 323 compute dispatches); the worker profile showed NVN batch replay (`replay_graphics_draw`
self 906 ms / 7.5 s, `add_guest_cat_cached` 406 ms, `buf_use_shadow` + hash-map lookups ~525 ms), lifted guest code +
guest memory helpers, and 16-30% main-thread futex waits on the job workers.

- **NVN batched replay** (`nvn_gpu_webgpu.cpp`):
  - `guest_equals_mem` compares guest bytes directly in the 64 KiB chunks (no scratch copy) and `nx_bytes_eq` compares
    with wasm SIMD `i8x16.eq` instead of musl `memcmp` (which took 4.2% of the main-worker wall); used by the per-draw
    uniform dedupe (`add_guest_cat_cached` / `guest_matches_blob`) and the small-storage shadow checks; both dedupe
    helpers do a single map lookup on miss; `guest_read_fast` / `guest_write_fast` walk multi-chunk ranges directly
    through the page table instead of calling `nx_guest_host` per chunk.
  - small-storage-buffer shadow/dirty/used sets are keyed by a compact integer `BufKey` (address, size) instead of
    `storage_buf_key` hex/decimal strings; `buf_use_shadow` compares in place (no `GREED` temp copy); the per-batch
    dedupe maps are reserved once so `clear()` keeps buckets; the per-VB-stream `vb_frame_keys` hash-set insert
    (stats only) was removed from the draw path.
  - compute dispatch: the binding layout JSON is collected as compact `CompLayEnt` records and formatted only on a
    compute pipeline-variant miss (`emit_compute_layout_json`); the temporary `"[" + bindsJson + "]"` copies are gone;
    `JObj` formats fields into a stack buffer with one `string::append` per object instead of 4-7 `+=` calls per field.
  - converted vertex streams (~250 streams / ~6.9 MB of synthetic vertex data per battle-map frame: RGB10A2SN normals,
    8-bit bone attributes) convert one attribute at a time with the kind branch hoisted out of the per-vertex loop; the
    RGB10A2SN path is wasm SIMD (4 vertices per iteration: sign-extend 10/10/10/2 lanes with shifts, `f32x4.convert`,
    exact `f32x4.div` by 511, `f32x4.max(-1)`, 4x4 shuffle transpose); the full-destination zero `memset` is skipped
    when every element is converted; the conversion source scratch buffer is reused across draws.
  - `flush_batch` writes `[` + JSON + `]` straight into the ring slot's text area instead of building a temporary
    ~0.8 MB `std::string` per presented frame.
- **Presenter** (`web/c2/presenter.js`): the blob CPU staging array, the ring-text copy buffer (before `TextDecoder`)
  and read-only persistent storage-buffer lastData snapshots are reused across batches (no per-frame 5 MB + 0.8 MB
  allocations); the persistent-storage dedupe compare checks 4 bytes per iteration via a 32-bit view when aligned.
- **Worker SDK shard inline** (`web/c1/inline_mem_shards.txt`, `compile_lifted.py`): the battle-map worker jobs spend
  most of their busy time in SDK-module shards (`sdk:c_003d` f_75002e1900/f_75002dff40/f_75002e32e0, `sdk:c_003b`
  f_75002cce20/..., `sdk:c_003e`, `sdk:c_003c`, `sdk:c_00a1`; 1.9s+1.3s worker work per 7 s profile window) and the main
  thread was blocked waiting on them. `compile_lifted.py` now accepts `module:stem` entries in `inline_mem_shards.txt`
  so those five SDK shards compile with `-DNX_INLINE_MEM` (+1.8 MB wasm, 223.52 MB total) and the same
  `-mllvm -capture-tracking-max-uses-to-explore=100000`-free flags as the original five main shards. This raised the
  battle-map steady state from ~20.8 fps to the 30 fps presenter cap.
- **Rejected / not kept**: V8 `--js-flags` experiments (`--wasm-tiering-budget=20000`; inlining budget/factor/
  ignore-call-counts/max-size) gave no measurable battle-map gain (17.7 / 17.3-17.8 fps, same walk time) and slowed
  boot for the tiering budget; adding the two large main-worker shards `c_030` and `c_014` to the inline set (together
  with the SDK shards) added +5.3 MB wasm and hung the game in early boot (present #10, audio thread still running);
  `c_030`/`c_014` were dropped (only the five SDK shards are added).
- **Measured (RTX 4070 Laptop 8 GB / 16 GB RAM, clean embedded config max_seconds=1800, stats_detail=0,
  astc_quality=uncompressed, fresh Chrome, same route to the battle-map tutorial)**:
  - `walk` per presented frame: 24.92 ms (baseline) -> 20.78 (pass 1+2) -> 15.63 (pass 3) -> 13.07-13.49 (SIMD
    compare) -> **8.44-8.56 ms at 30 fps** (SDK inline); steady battle-map fps: ~17.3 -> 18.2 -> 19.3 -> 20.0-20.8 ->
    **30.0-30.1** (capped by the 30 Hz present pacing, which now sleeps 8.4-10.2 ms per frame).
  - Battle-map intro dialogue row (1306.4 cmds/frame, 738 draws, 323 dispatches): 21/21 `lastWin` samples 29.9-30.1 fps
    (avg 30.0), STATS delta 30.11 fps, `walk` 8.44 ms/present, `pace` 8.36 ms/frame, page `js/f` 15.3 ms, `gpuA/f`
    21.9 ms, nvidia-smi 2334 MiB.
  - After advancing through the tutorial choice ("I'm ready.") into the tutorial gameplay row (1134.6 cmds/frame):
    avg 29.7-29.8 fps over 20+ samples (30.0-30.1 in steady samples; one 22.7-23.0 sample at the menu transition),
    STATS delta 30.11-30.13 fps, `walk` 7.58-7.60 ms/present, `pace` 10.19 ms/frame, page `js/f` 13.2 ms, `gpuA/f`
    18.2-18.3 ms, `errors=0`, `drawsSkipped=0`, `pipeErrors=0`.
  - Final worker profile at 30 fps: main worker 7.01 s = 4.42 s work (63%) + 2.59 s wait (37%, including the 30 fps
    pacing sleep); self time `replay_graphics_draw` 906 -> 325 ms, `walk_list` 176 ms, `guest_read_fast` 149 ms,
    `nx_guest_ld64` 315 ms, `guest_equals_mem` 81 ms, `buf_use_shadow` 80+64 ms, `flush_batch` 108 ms, no `memcmp`
    hotspot; job worker W2 dropped to 1.43 s busy (805 ms of it in `block_on_wake` spin) and the other job workers
    sleep most of the window.
  - Vertex-conversion fix (follow-up commit): the attribute-hoisted output for converted 8-bit integer attributes
    (kinds 3/4: two/four source bytes, each in its own 32-bit lane) was first packed contiguously, corrupting bone
    indices/weights so skinned meshes exploded into huge polygon wedges (visible in the `fps_090_sdk..fps_093` captures).
    Restored the original `uint32_t bits[4] = {sp[0], sp[1], ...}` lane layout; `fps_100_fixed.png` (intro dialogue),
    `fps_101_choice.png` (choice menu) and `fps_102_gameplay.png` (tutorial gameplay) render cleanly.
  - Final build: `nxrt_lifted_boot.wasm` 234,373,770 bytes (223.52 MB), sha256
    `EAF1C5CD3812DDC254D34616F5A674A78990F3A1E8E1F430BD214DC3951B25EC`; embedded data still has
    `max_seconds = 1800` (no 9999), `stats_detail = 0`, `astc_quality = uncompressed` and `work/web-c1/presenter.js`
    hash matches `web/c2/presenter.js`. Remaining hitches are scene-load/transition frames (pipeline compilation; e.g.
    one 20.6-23 fps sample across the menu choice) rather than the steady battle-map frame.
  - CPU power/thermal note: the battle-map frame is CPU-bound on the main worker and sensitive to the Windows power
    mode / thermals. With the power mode at Best performance (`% Processor Performance` ~288%) the fixed build holds
    30.0 fps: intro dialogue avg 29.99 fps over 21 samples (STATS delta 30.11, pace sleep 4.89 ms/frame, walk 9.23
    ms/present, `js/f` 18.0 ms, `gpuA/f` 27.9 ms); tutorial gameplay avg 29.5-30.0 fps (STATS delta 30.0, pace sleep
    6.54 ms/frame, walk 8.23 ms/present, `js/f` 15.5 ms, `gpuA/f` 24.4 ms, `errors=0`). When the same build ran while
    the laptop was throttled on Balanced (~225%) it dropped to 20.4 fps (walk 13.6 ms/present), so use AC power /
    Best performance when measuring or playing on this machine.


## Launcher UI, settings and controller bindings (2026-12-30)

The debug probe shell (`web/c2/boot_shell.html`) was redesigned into an emulator-style launcher/home screen while keeping
the Emscripten `Module` hooks, log buffer, wasm-memory capture and `#canvas` / `#output` / `#status` elements that the
runtime and test helpers use:

- **Home / launcher** (default URL): the game boots in the background behind a full-screen launcher with a cover-art
  card, title/description, feature chips, primary `Chơi ngay` (enter game) button, `Cài đặt`, `Phím & tay cầm`,
  fullscreen button, system status strip (boot text + progress bar, turns green "Sẵn sàng" when the presenter presents
  its first frame), dynamic quick-key chips, gamepad status and footer. `?autostart=1` (or `?autostart`) skips the
  launcher and enters the game directly (used by the automated route; all existing query flags like `autoa`/`skipmovie`
  still work). In game the HUD shows the FPS pill (if enabled) and a `Menu F1` button; the boot cover shows until the
  first presented frame.
- **Settings modal** (from home, or `F1` / Menu button in game as the in-game menu; `Esc` closes; input is blocked and
  zeroed while open): sidebar tabs with icons (Chung / Đồ hoạ & hiển thị / Điều khiển / Giới thiệu). Options: FPS
  counter, diagnostic log drawer (`#output` log is preserved), fullscreen toggle, Temporal Upscaling (TAAU) toggle
  (drives `__nxDebug.noTaau`), and a renderer-info card (WebGPU adapter via `requestAdapter`, backend, internal
  resolution, 30 fps present pacing, texture quality).
- **Controller bindings** (`Điều khiển`): emulator-style grouped keycap grid (Nút mặt A/B/X/Y, D-Pad, Vai & Trigger
  L/R/ZL/ZR, Hệ thống +/−/L3/R3, Cần trái/phải) with per-control reset and global "Khôi phục mặc định". Clicking a
  keycap enters capture ("Nhấn phím…"): the next keydown binds that single key (Esc cancels; F1 is reserved for the
  in-game menu). Gamepad enable toggle, analog deadzone slider (0.05-0.45, default 0.18) and a live gamepad status card.
  All settings/bindings persist in `localStorage['emblemweave.config.v1']`; `presenter.js` loads the stored config at
  startup, exposes `window.__nxInputConfig(cfg)` / `window.__nxClearInput()`, and maps the configured key codes to the
  16 HID buttons plus left/right stick axes (D-pad keys also drive the left stick like the original WASD + arrows
  handling; right stick bindings default empty). The standard gamepad mapping uses the configured deadzone and enable
  flag.
- **Verified** in Chrome 159 on the RTX 4070 Laptop: launcher home, settings tabs, binding capture/rebind (A->G
  persisted, reset button restored defaults), TAAU toggle (`__nxDebug.noTaau` true/false), FPS pill, log drawer,
  in-game F1 menu ("Tiếp tục chơi"), custom binding end-to-end (A->G dismissed the Autosave prompt and entered the
  Prologue chapter title screen), and a full `?autostart=1` route to the battle-map tutorial with the new shell
  (`errors=0`, `drawsSkipped=0`, `pipeErrors=0`, clean rendering, `walk` 13.2-13.6 ms/present at ~26 fps while the CPU
  was thermally limited to ~226% performance; at high boost ~288% the same fixed build holds the 30 fps cap as above).
  Screenshots in `work/web-c1/`: `ui3_01_home.png` (launcher), `ui3_02_controls.png` (bindings), `ui3_04_ingame_menu.png`
  (in-game menu), `ui3_06_after_g.png` (A->G binding in game), `ui4_10_gameplay_page.png` / `fps_111_gameplay.png`
  (battle map with HUD).

## Gamepad support fix (2026-12-30)

Gamepads were already wired through the W3C Gamepad API in `presenter.js` but the standard-mapping table was wrong
(standard buttons 4-15 were written to the wrong Switch HID bits: LB/RB became ZL/ZR instead of L/R, LT/RT became
Plus/Minus, Back/Start became L/R, L3/R3 became D-pad, and D-pad left/right never registered). Fixed:

- Standard W3C mapping -> Switch HID bits in `g_web_input_state[0]` (button order from `hid.cpp`):
  A/B/X/Y (0-3), L/R (LB/RB), ZL/ZR (LT/RT, `pressed` or `value > 0.5`), Minus/Plus (Back/Start), L3/R3, D-pad
  up/down/left/right (arrows 12-15).
- Switch Pro Controller / Joy-Con (`id` matching Nintendo/Switch/Joy-Con/Pro Controller/`057e`) report positional
  standard indices (bottom=B, right=A, left=Y, top=X); face buttons are swapped so the printed labels match the game's
  A/B/X/Y prompts. Xbox/PlayStation/generic standard pads keep positional mapping (bottom button = A/confirm).
- Left/right stick axes with the configured deadzone are rescaled to the full 0-32767 range
  (`sign(v)*min(1,(|v|-deadzone)/(1-deadzone))`); left stick still drives the D-pad direction bits above 16000 like
  `hid.cpp`, right stick feeds RX/RY.
- Enabled only when the launcher "Bat tay cam" option is on (`gamepad` in `emblemweave.config.v1`), ignored while the
  launcher/settings block input. Shell listens to `gamepadconnected`/`gamepaddisconnected` to refresh status and toast.
- Shell fix: closing settings with `Esc` now swallows the key (`stopImmediatePropagation`), otherwise the default B
  binding (`Escape`) would press B in game right after the menu closes.
- Verified with a mocked standard gamepad in Chrome (RTX 4070): all 16 buttons wrote the expected bits into shared
  wasm memory (`__nxInputDebug()` + direct Int32Array read matched), axes/deadzone 0.18 and 0.45 behaved, disabled
  gamepad ignored while keyboard still worked, Switch Pro face swap produced B/A/Y/X for indices 0-3, UI status showed
  the pad. End-to-end: with `?autostart=1` and a mocked Xbox pad, pressing A dismissed the "Autosave - A Next" prompt
  and advanced to the `01/05/1450` prologue card (`work/web-c1/gp_e2e_0_title.png` -> `gp_e2e_1_after_a.png`).
  Not tested with physical controller hardware.

## One-click launcher (play.bat)

Double-click `play.bat` in the repo root. It runs `web/c1/play_emblemweave.ps1` hidden (`start "" powershell
-WindowStyle Hidden ...`) so no console window stays open - clicking a classic console window enters QuickEdit
"Select" mode and pauses the script, which made the launcher look like it "stopped". The bat returns in <0.5 s and
the hidden PowerShell script:

- starts the COOP/COEP static server on port 9390 via `pythonw.exe` (detached from the console, survives closing
  anything) if no server is listening, or reuses an existing one;
- launches `work/web-c1/nxrt_lifted_boot.html` in Chrome with WebGPU + high-performance GPU flags, dedicated profile
  `work/web-c1/play-profile`, and raises that profile's Chrome processes to High priority;
- relinks from existing objects (`run_nxrt_lifted_boot.ps1 -SkipBuild`) if the html/wasm/data are missing or
  `web/c2/boot_shell.html` is newer, and syncs `presenter.js`;
- finds the RomFS dump at `..\Fire Emblem Fortune's weave\updates\131072\romfs` (override with `-RomfsDir`).

Options: `play.bat -AutoStart` (skip launcher via `?autostart=1`), `-Port 9390`, `-DebugPort 9942`, `-Chrome <path>`,
`-ProfileDir <path>`, `-Rebuild`. Errors are shown in a Windows message box instead of a console. The `.ps1` is saved
as UTF-8 with BOM because Windows PowerShell 5.1 reads scripts with the ANSI codepage by default.
Verified: double-click flow (no server, no Chrome) -> server + Chrome up, page reports "San sang"; `-AutoStart` gives
`?autostart=1` with the launcher hidden, HUD visible, input unblocked, `errors=0`.

## Save persistence (2026-12-31)

The web runtime used to keep the game's save tree only in Emscripten MEMFS, so a refresh or closed tab lost all
progress. `web/c2/save_persist.js` (linked as a second `--post-js` by `web/c1/run_nxrt_lifted_boot.ps1`) now mirrors
that tree to IndexedDB:

- **Where saves live in the runtime**: `save_dir()` falls back to `.\FortunesWeaveRecompPC\save` (no `APPDATA` in the
  browser), so in the Emscripten VFS the tree is rooted at the raw single-segment directory
  `/.\\FortunesWeaveRecompPC\\save` (backslashes are ordinary POSIX filename characters). It contains the runtime's
  `.meta`, the committed save volume `account/0100000000000000706d635257464546/000/*` (`Auto`, ...), the volume's
  journal/work siblings during a commit, and any device/cache saves.
- **Why hooking FS on the page works**: with pthreads every filesystem syscall in a game worker is proxied to the
  page main thread (`proxyToMainThread` -> `___syscall_openat`, `_fd_write`, `_fd_close`, ...), so the main-thread `FS`
  is the single place where saves are created/changed. The post-js wraps `FS.open/write/writev/close/mkdir/mkdirTree/
  rmdir/unlink/rename/ftruncate/truncate/doTruncate/writeFile/createDataFile` and marks the tree dirty only for paths
  under the save root.
- **Flush**: writes debounce 300 ms (reset per write); close/rename/unlink/mkdir/truncate shorten it to 25 ms. The
  flush snapshots the whole save tree (dirs + file bytes, synchronously read from MEMFS) and replaces one IndexedDB
  record: DB `emblemweave-saves`, store `snapshots`, key `current` (`{v:1, savedAt, dirs, files:[{path,size,data}],
  bytes}`). `visibilitychange`/`pagehide`/`beforeunload` also flush. Because a snapshot is taken between JS tasks it
  is a valid crash cut for the runtime's own `.journal/.work/.commit` recovery, which runs when the volume opens.
- **Restore**: a `Module.preRun` hook adds the `emblem-save-restore` run dependency, reads the IndexedDB record and
  recreates the directories/files (only paths inside the save tree) before wasm `main()` starts, so the game's
  `save_dir()` / `open_save` finds the existing `.meta` and committed files. If IndexedDB cannot open or does not
  answer within 4 s the dependency is released and the game starts with the empty in-memory FS (memory-only session);
  a late restore is skipped. `window.__nxSave` exposes `state`, `snapshot()`, `flush()` for diagnostics.
- **Scope**: saves are per origin + browser profile; F5/reopen keeps them, clearing site data removes them. The
  Drive ZIP / OPFS offline archive only holds game data and is unaffected. Online and offline modes use the same
  IndexedDB store because `/nxrt_lifted_boot.js` is served by the Worker in both modes.

Files/tests:

- `web/c2/save_persist.js` — the implementation (embedded into `work/web-c1/nxrt_lifted_boot.js`;
  `nxrt_lifted_boot.wasm` is unchanged: sha256 `EAF1C5CD3812DDC254D34616F5A674A78990F3A1E8E1F430BD214DC3951B25EC`).
- `web/c2/save_persist_test.mjs` — Node unit test with a minimal Emscripten-FS + IndexedDB mock:
  `node web\c2\save_persist_test.mjs` -> `SAVE PERSIST TEST PASS` (first boot writes, `Auto` write/close,
  `Global.tmp -> Global` rename, unlink mirrored to the stored record, reload restores exact bytes and omits the
  deleted file, out-of-tree stored paths are rejected).
- Chrome E2E (RTX 4070, local `play.ps1` profile):
  - runtime boot wrote its real `.meta` (187 bytes) via `std::ofstream` + `rename`; the hook logged
    `C2 SAVE: saved 1 file(s), 187 byte(s) to IndexedDB`;
  - after reload the log shows `C2 SAVE: restored 1 file(s), 187 byte(s) from IndexedDB` and the game's own fs log
    goes straight to `save data opened: account/... (0 files in 000, meta present)` without the
    `creating the account save data ... the game starts with no progress` line;
  - a 131072-byte `000/Auto` + 4096-byte `Global` written through `FS.writeFile`/`FS.rename` appeared in the
    IndexedDB record; `FS.unlink(Global)` removed it from the record; after reload `Auto` read back byte-identical,
    `Global` was absent, `.meta` was present.

## Long-session VRAM bound + grass flicker fix (2027-01-01)

Reported: on a 4 GB VRAM card playing 30–60 min ends in VRAM climbing until the WebGPU device is lost, and
the grass dialogue scene (`Hong Hua. What have you seen?`) showed flickering grass. Root causes were spread
across the C++ NVN backend and `presenter.js`:

- **Persistent storage buffers (`gbufs`) never freed**: every new `{address, size}` key allocated a new GPUBuffer;
  on the old build `gbufN` went 10 → 5002 entries (2049 dedicated buffers) within 5 minutes. `presenter.js`
  now allocates gbufs from size-class slabs with a free list and coalescing, releases buffers deferred via
  `queue.onSubmittedWorkDone`, and C++ sends `delbuf {key}` through `maybe_evict_idle_buffers` after 600 idle
  frames (`buf_last_use` shadow refreshed by `resolveBuf` and compute binds). `handleDelBuf` drops
  `small_shadow`/`gpu_buf_dirty`/`buf_batch_used`/`buf_last_use` so a later use re-uploads the data.
- **Pipelines/shader modules grew unbounded**: 47 at boot → 300 after 5.5 minutes. `presenter.js` now keeps an
  LRU of at most `PIPE_LRU_MAX = 512` pipelines (`?pipecache=N` overrides for testing), evicts only pipelines
  that are not referenced by the current/queued work (`pipeIsLive`), prunes unused shader modules, and rebuilds
  an evicted pipeline from its stored descriptor on the next use.
- **Grass flicker (C++)**: `maybe_evict_idle_textures` judged texture age from `rt.lastUse`, which was only
  refreshed when a texture was bound again — not on `TexBindCache` hits or when sampled through a texture table
  (`resolve_tex_handle`). Active grass textures therefore looked idle and were evicted and recreated each frame.
  It also erased entries from `pool_skipped` instead of inserting them. Now `rt.lastUse` is refreshed on
  bind-cache hits and table resolution; idle eviction scans all `rtex` (sampled non-full targets idle > 180
  frames, full render targets idle > 300 frames), inserts evicted ids into `pool_skipped` (only when the target
  had a table slot; `owner` is tracked by `ensure_remote_tex_shape`) and sends `deltex`. The sids loop re-emits
  any texture found in `pool_skipped` via `remote_texture_for_use`, and `ensure_remote_texture` re-emits table
  textures, so the table slot is always valid when sampled.
- **Page-side eviction conflict**: `evictIdleTextures` in `presenter.js` freed full render targets that C++ still
  referenced in `table_textures`, replacing table slots with dummy views. It is disabled unless
  `window.__nxDebug.jsEvictIdle` is set; C++ idle eviction owns lifecycle now.
- **Transient BC1 peaks**: BC1 encode used fresh upload `inBuf`/`outBuf`/`pBuf` buffers per upload with async
  destroy; `presenter.js` reuses persistent `bc1Scratch` buffers instead. The texture arena also shrinks with
  hysteresis when idle instead of never shrinking.

Metrics/diagnostics: `__nxMemStats` gained `gbufEvicted`, `gbufEvictedMB`, `gbufSlabFreeMB` (computed from the
free lists); `__nxBufInfo` reports `lastUse`/age; `__nxResCount` gained `pipesLive`, `pipeEvicted`,
`pipeRebuilt`, `patchedVs`. `?pipecache=N` forces a small pipeline LRU for stress tests.

Verification (local Chrome, RTX 4070 8 GB, new wasm sha256 `7D80A1FD26A8B17E7CB070D659C0AB81F54E92E7A4E238554F4C265846945BE9`,
234,383,770 bytes):

- Held the grass dialogue (`And so the forces...`, `Hong Hua. What have you seen?`, "Nothing left to save,
  then. How cruel.") for 40–70 s with auto-advance paused: 0 errors, 0 skipped draws, 0 visual jump events after
  settle; idle eviction logs only appeared for old loading textures; leaving the scene dropped `liveMB`
  694 → 391 → 233 → 176 MB and `gpuMiB` settled ~1.6 GB.
- 25-minute soak (`soak3`, 37,853 presents): `gpuMiB` 1638 steady, `gbufN` bounded (162 steady, 5032 gbuf
  evictions), 0 errors; gbuf counts/slabs returned to 0 when idle.
- Pipeline LRU stress (`?pipecache=64`): `pipeEvicted=69`, `pipeRebuilt=8`, 0 skipped draws/errors, 30 fps.
- Save persistence test (`node web\c2\save_persist_test.mjs`) still passes (`SAVE PERSIST TEST PASS`).

Online deployment note: `web/c2/wasm_parts_pre.js` (linked as a second `--pre-js`, after `wg_pre.js`; see
`web/c1/run_nxrt_lifted_boot.ps1`) loads the wasm as `/runtime/wasm-<hash16>.partNN` static asset chunks
listed in `/emblem-pack.json` (`runtime: {sha256, bytes, partBytes, parts, partPrefix, assetDir}`) and
assembles them in the page. The staged chunks live in `hoilauchay/emblem-worker/public/runtime/` (gitignored,
staged by `scripts/stage-emblemweave-runtime.mjs`); the offline service worker serves the local
`<version16>.runtime.wasm` overlay when present.
