// C1 loader smoke in Chrome (wasm64): load the raw rtld NSO from the user's dump through the real
// module loader (NSO -> synthetic ELF -> map/parse via guest accessors -> link) on the paged guest
// memory backend, verify a relocated slot in guest memory, then unload.
#include <nxrt/guest_memory.h>
#include <nxrt/memory.h>
#include <nxrt/module.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "rtld_nso.inc"

int main() {
    std::printf("nxrt loader smoke: start (rtld NSO %lu bytes)\n", kRtldNsoSize);
    std::fflush(stdout);
    nxrt::mem::Config cfg;
    cfg.heap_reserve = 64ull << 20;
    cfg.reserve_regions = true;
    if (!nxrt::mem::init(cfg)) { std::printf("mem::init failed\n"); return 1; }

    nxrt::LoadOptions opt;
    opt.name = "rtld";
    opt.base = 0x7700000000ULL;
    std::string err;
    nxrt::Module* m = nxrt::module_load_nso_memory(kRtldNso, kRtldNsoSize, opt, &err);
    if (!m) {
        std::printf("module_load_nso_memory failed: %s\n", err.c_str());
        std::printf("NXRT LOADER SMOKE: FAIL\n");
        std::printf("C1 NXRT LOADER DONE\n");
        return 1;
    }
    std::printf("module_load: base=0x%llx size=0x%llx symbols=%zu entry=0x%llx\n",
                (unsigned long long)m->base(), (unsigned long long)m->size(), m->symbols().size(),
                (unsigned long long)m->entry());
    // Verify the NSO text mapped through the guest accessors: first word of rtld text at base+0.
    const uint32_t first_word = nxrt::guest::load<uint32_t>(m->base());
    std::printf("mapped text[0]=0x%08x\n", first_word);
    if (m->base() != 0x7700000000ULL || first_word == 0) {
        std::printf("mapped image check failed\n");
        std::printf("NXRT LOADER SMOKE: FAIL\n");
        std::printf("C1 NXRT LOADER DONE\n");
        return 1;
    }
    const bool linked = nxrt::module_link_all();
    std::printf("module_link_all=%d linked=%d relocs=%zu relative=%zu unhandled=%zu\n",
                linked ? 1 : 0, m->linked() ? 1 : 0, m->stats().total, m->stats().relative, m->stats().unhandled);
    // rtld carries DT_RELR: module_link_all applies host relocations and then restores the image's values so the guest's
    // own rtld can relocate them again. The slot at 0x4198 therefore keeps its image value 0x10048 in the "rtld" case.
    const uint64_t guest_slot = nxrt::guest::load<uint64_t>(m->base() + 0x4198ULL);
    std::printf("rtld restore: slot[0x4198]=0x%llx (image value expected 0x10048)\n", (unsigned long long)guest_slot);
    const bool ok_rtld = linked && m->linked() && guest_slot == 0x10048ULL && m->stats().unhandled == 0;
    nxrt::modules_unload_all();

    // A non-"rtld" module name disables the guest-relink restore path, so the host relocation must remain in the slot.
    opt.name = "rtld-probe";
    err.clear();
    nxrt::Module* m2 = nxrt::module_load_nso_memory(kRtldNso, kRtldNsoSize, opt, &err);
    const bool linked2 = m2 && nxrt::module_link_all();
    uint64_t host_slot = 0;
    uint64_t want = 0;
    if (m2) {
        host_slot = nxrt::guest::load<uint64_t>(m2->base() + 0x4198ULL);
        want = m2->base() + 0x10048ULL;
    }
    std::printf("host relocation: slot[0x4198]=0x%llx expected=0x%llx linked=%d\n",
                (unsigned long long)host_slot, (unsigned long long)want, linked2 ? 1 : 0);
    const bool ok = ok_rtld && linked2 && host_slot == want;
    std::printf(ok ? "NXRT LOADER SMOKE: PASS\n" : "NXRT LOADER SMOKE: FAIL\n");
    nxrt::modules_unload_all();
    nxrt::mem::shutdown();
    std::printf("C1 NXRT LOADER DONE\n");
    std::fflush(stdout);
    return ok ? 0 : 1;
}
