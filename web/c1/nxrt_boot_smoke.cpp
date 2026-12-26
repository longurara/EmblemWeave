// C1 executable smoke: boot the real nxrt memory subsystem on the wasm64 paged guest-memory backend and
// touch guest heap pages through nx_guest_host(). Runs in Chrome via web/c1/run_nxrt_boot_smoke.ps1.
#include <nxrt/memory.h>
#include <nxrecomp/ctx.h>

#include <cstdint>
#include <cstdio>

int main() {
    std::printf("nxrt boot smoke: start\n");
    std::fflush(stdout);
    nxrt::mem::Config cfg;
    cfg.heap_reserve = 64ull << 20;   // 64 MiB for the smoke; native default is 12 GiB (+SWITCH2)
    cfg.reserve_regions = true;
    const bool init = nxrt::mem::init(cfg);
    std::printf("mem::init=%d initialised=%d\n", init ? 1 : 0, nxrt::mem::initialised() ? 1 : 0);
    if (!init) { std::printf("NXRT BOOT SMOKE: FAIL (init)\n"); std::printf("C1 NXRT BOOT DONE\n"); return 1; }
    const bool heap = nxrt::mem::heap_create(cfg.heap_reserve);
    std::printf("heap_create=%d reserved=%llu\n", heap ? 1 : 0, (unsigned long long)nxrt::mem::heap_reserved());
    if (!heap) { std::printf("NXRT BOOT SMOKE: FAIL (heap_create)\n"); std::printf("C1 NXRT BOOT DONE\n"); return 1; }
    const uint64_t base = nxrt::mem::kHeapBase;
    const bool committed = nxrt::mem::heap_commit(0, 0x20000);
    std::printf("heap_commit=%d committed=%llu\n", committed ? 1 : 0, (unsigned long long)nxrt::mem::heap_committed());
    if (!committed) { std::printf("NXRT BOOT SMOKE: FAIL (heap_commit)\n"); std::printf("C1 NXRT BOOT DONE\n"); return 1; }

    // The page table maps guest heap chunks; ctx.h's NX_GUEST_PAGED accessor is what generated code uses.
    auto* p0 = static_cast<volatile uint8_t*>(nx_guest_host(base + 0));
    auto* p1 = static_cast<volatile uint8_t*>(nx_guest_host(base + 0x1FFF0));
    *p0 = 0x5A;
    *p1 = 0xA5;
    const uint8_t got0 = *p0;
    const uint8_t got1 = *p1;
    std::printf("guest heap writes: [0]=0x%02X [0x1FFF0]=0x%02X\n", got0, got1);
    const bool mapped = nxrt::mem::is_mapped(base, 0x20000);
    const bool above_is_mapped = nxrt::mem::is_mapped(base + 0x20000, 0x1000);
    nxrt::mem::VmInfo vm = nxrt::mem::vm_query(base + 0x10);
    std::printf("is_mapped(committed)=%d is_mapped(above)=%d vm_query state=0x%x\n", mapped ? 1 : 0, above_is_mapped ? 1 : 0, vm.state);

    // For section heaps native heap_decommit makes the primary view no-access (protect PROT_NONE) without discarding
    // contents; heap_commit makes it RW again and the old bytes are still there. WebAssembly cannot enforce the
    // no-access state; the bookkeeping and the persisted contents must still follow.
    const bool decommitted = nxrt::mem::heap_decommit(0, 0x1000);
    nxrt::mem::VmInfo vm2 = nxrt::mem::vm_query(base);
    const bool recommitted = nxrt::mem::heap_commit(0, 0x1000);
    const uint32_t after_recommit = *static_cast<volatile uint32_t*>(nx_guest_host(base));
    std::printf("decommit=%d recommit=%d after[0..4]=0x%08X vm_state_after_decommit=0x%x\n",
                decommitted ? 1 : 0, recommitted ? 1 : 0, after_recommit, vm2.state);

    const bool ok = got0 == 0x5A && got1 == 0xA5 && mapped && !above_is_mapped && decommitted && recommitted && after_recommit == 0x5A;
    std::printf(ok ? "NXRT BOOT SMOKE: PASS\n" : "NXRT BOOT SMOKE: FAIL\n");
    nxrt::mem::shutdown();
    std::printf("C1 NXRT BOOT DONE\n");
    std::fflush(stdout);
    return ok ? 0 : 1;
}
