// C1 guest-data test: map the relocated rtld guest image into a translated guest arena and run a
// lifted rtld function that reads/writes guest .data through the NX_GUEST_TRANSLATED helpers.
#include <nxrecomp/ctx.h>
#include <nxrecomp/cxx.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "rtld_image.inc"

extern "C" unsigned char *nx_guest_ram = nullptr;
extern "C" uint64_t nx_guest_ram_bias = 0;

extern "C" {
extern const NxModule nxmod_rtld;
extern const uint32_t nxmod_rtld_abi;

void call_indirect(Ctx *c, uint64_t addr);
void host_import(Ctx *c, uint32_t import_id);
void guest_trap(const char *what, uint64_t addr);
void guest_unimpl(uint64_t pc, uint32_t insn, const char *what);
void guest_svc(Ctx *c, uint32_t number);
uint64_t guest_mrs(Ctx *c, uint32_t sysreg);
void guest_msr(Ctx *c, uint32_t sysreg, uint64_t value);
void nx_site_inline(Ctx *c, uint64_t addr);
int nx_site_midhook(Ctx *c, uint64_t addr);
int nx_hook_entry(Ctx *c, uint64_t addr);
void stx_diag(Ctx *c, uint64_t a, uint64_t expected, uint64_t seen, uint64_t v, int bits);
void nx_catch_call(Ctx *c, void (*body)(Ctx *, uint64_t));
}

static int g_traps = 0;
extern "C" void call_indirect(Ctx *, uint64_t a) { std::printf("unexpected call_indirect 0x%llx\n", (unsigned long long)a); ++g_traps; }
extern "C" void host_import(Ctx *, uint32_t id) { std::printf("unexpected host_import 0x%x\n", id); ++g_traps; }
extern "C" void guest_trap(const char *what, uint64_t a) { std::printf("guest_trap: %s at 0x%llx\n", what, (unsigned long long)a); ++g_traps; }
extern "C" void guest_unimpl(uint64_t pc, uint32_t insn, const char *what) { std::printf("guest_unimpl pc=0x%llx insn=0x%x %s\n", (unsigned long long)pc, insn, what); ++g_traps; }
extern "C" void guest_svc(Ctx *, uint32_t n) { std::printf("unexpected svc 0x%x\n", n); ++g_traps; }
extern "C" uint64_t guest_mrs(Ctx *, uint32_t) { ++g_traps; return 0; }
extern "C" void guest_msr(Ctx *, uint32_t, uint64_t) { ++g_traps; }
extern "C" void nx_site_inline(Ctx *, uint64_t) {}
extern "C" int nx_site_midhook(Ctx *, uint64_t) { return 0; }
extern "C" int nx_hook_entry(Ctx *, uint64_t) { return 0; }
extern "C" void stx_diag(Ctx *, uint64_t, uint64_t, uint64_t, uint64_t, int) {}
extern "C" void nx_catch_call(Ctx *, void (*)(Ctx *, uint64_t)) {}

using GuestFn = void (*)(Ctx *);
static GuestFn find_fn(uint64_t addr) {
    for (int i = 0; i < nxmod_rtld.nfns; ++i)
        if (nxmod_rtld.fns[i].addr == addr) return nxmod_rtld.fns[i].fn;
    return nullptr;
}

int main() {
    std::printf("C1 guest data test: rtld image bytes=%lu relocs=%u guest_base=0x%llx\n",
                (unsigned long)kRtldImageSize, (unsigned)kRtldRelocsApplied, kRtldGuestBase);
    if (kRtldGuestBase != nxmod_rtld.base) {
        std::printf("base mismatch: image 0x%llx module 0x%llx\n", kRtldGuestBase, (unsigned long long)nxmod_rtld.base);
        std::printf("C1 GUEST DATA DONE\n");
        return 1;
    }
    const size_t arena_size = 1u << 20;
    auto *arena = static_cast<unsigned char *>(std::calloc(1, arena_size));
    if (!arena) { std::printf("arena allocation failed\n"); std::printf("C1 GUEST DATA DONE\n"); return 1; }
    if (kRtldImageSize > arena_size) { std::printf("image too large\n"); return 1; }
    std::memcpy(arena, kRtldImage, kRtldImageSize);
    nx_guest_ram = arena;
    nx_guest_ram_bias = kRtldGuestBase;

    // rtld+0x1c64 writes 32-bit 1 to the absolute guest data address 0x7700010000.
    const uint64_t data_off = 0x10000;
    const uint32_t before = *reinterpret_cast<const uint32_t *>(arena + data_off);
    GuestFn fn = find_fn(nxmod_rtld.base + 0x1c64ULL);
    if (!fn) { std::printf("rtld+0x1c64 not found\n"); return 1; }
    Ctx c{};
    c.x[31] = nx_guest_ram_bias + arena_size - 0x1000;   // valid guest stack inside the arena
    fn(&c);
    const uint32_t after = *reinterpret_cast<const uint32_t *>(arena + data_off);
    std::printf("rtld+0x1c64: data[0x10000] before=%u after=%u traps=%d\n", before, after, g_traps);
    const bool ok = (before == 0 && after == 1 && g_traps == 0);
    std::printf(ok ? "GUEST DATA TEST: PASS\n" : "GUEST DATA TEST: FAIL\n");
    std::printf("C1 GUEST DATA DONE\n");
    return ok ? 0 : 1;
}
