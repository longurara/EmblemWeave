// C1 paged guest-memory backend test (wasm64). Exercises platform_web's 64 KiB page table:
//   reserve_fixed + commit + mapped lifted rtld code (NX_GUEST_PAGED), and Section shared chunks
//   across a primary view and an alias view (heap_alias semantics).
#include <nxrecomp/ctx.h>
#include <nxrecomp/cxx.h>
#include <nxrt/platform.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "rtld_image.inc"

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
extern "C" void call_indirect(Ctx *, uint64_t) { ++g_traps; }
extern "C" void host_import(Ctx *, uint32_t) { ++g_traps; }
extern "C" void guest_trap(const char *what, uint64_t addr) {
    std::printf("guest_trap: %s at 0x%llx\n", what, (unsigned long long)addr);
    ++g_traps;
}
extern "C" void guest_unimpl(uint64_t, uint32_t, const char *) { ++g_traps; }
extern "C" void guest_svc(Ctx *, uint32_t) { ++g_traps; }
extern "C" uint64_t guest_mrs(Ctx *, uint32_t) { ++g_traps; return 0; }
extern "C" void guest_msr(Ctx *, uint32_t, uint64_t) { ++g_traps; }
extern "C" void nx_site_inline(Ctx *, uint64_t) {}
extern "C" int nx_site_midhook(Ctx *, uint64_t) { return 0; }
extern "C" int nx_hook_entry(Ctx *, uint64_t) { return 0; }
extern "C" void stx_diag(Ctx *, uint64_t, uint64_t, uint64_t, uint64_t, int) {}
extern "C" void nx_catch_call(Ctx *, void (*)(Ctx *, uint64_t)) {}

static inline void *gptr(uint64_t guest) { return nx_guest_host(guest); }
static inline void *gvoid(uint64_t guest) { return reinterpret_cast<void *>(static_cast<uintptr_t>(guest)); }

// Guest page chunks are separate 64 KiB host blocks: a host pointer is only contiguous inside one chunk.
// Copy a byte range by splitting at chunk boundaries (normal code accesses individual fields through gptr()).
static void guest_write_bytes(uint64_t guest, const void *src, size_t bytes) {
    const auto *p = static_cast<const unsigned char *>(src);
    while (bytes > 0) {
        const size_t in_chunk = static_cast<size_t>(0x10000u - (guest & 0xFFFFu));
        const size_t n = bytes < in_chunk ? bytes : in_chunk;
        std::memcpy(gptr(guest), p, n);
        guest += n;
        p += n;
        bytes -= n;
    }
}

using GuestFn = void (*)(Ctx *);
static GuestFn find_fn(uint64_t addr) {
    for (int i = 0; i < nxmod_rtld.nfns; ++i)
        if (nxmod_rtld.fns[i].addr == addr) return nxmod_rtld.fns[i].fn;
    return nullptr;
}

static int test_fixed_and_lifted() {
    using namespace nxrt::platform;
    const uint64_t base = 0x7700000000ULL;
    const size_t span = 0x20000;
    void* rf = reserve_fixed(gvoid(base), span);
    if (rf != gvoid(base)) { std::printf("reserve_fixed(rtld) failed\n"); return 1; }
    if (!commit(gvoid(base), span)) { std::printf("commit(rtld) failed\n"); return 1; }
    guest_write_bytes(base, kRtldImage, kRtldImageSize);
    GuestFn fn = find_fn(base + 0x1c64ULL);
    if (!fn) { std::printf("rtld+0x1c64 not found\n"); return 1; }
    const uint64_t data = base + 0x10000ULL;
    const uint32_t before = *reinterpret_cast<const uint32_t *>(gptr(data));
    Ctx c{};
    c.x[31] = base + span - 0x1000;
    fn(&c);
    const uint32_t after = *reinterpret_cast<const uint32_t *>(gptr(data));
    std::printf("paged fixed mapping: rtld+0x1c64 data[0x10000] before=%u after=%u traps=%d\n", before, after, g_traps);
    if (before != 0 || after != 1 || g_traps != 0) return 1;
    if (!release_fixed(gvoid(base), span)) { std::printf("release_fixed failed\n"); return 1; }
    return 0;
}

static int test_section_alias() {
    using namespace nxrt::platform;
    const uint64_t primary_addr = 0x7800000000ULL;
    const uint64_t alias_addr = 0x6000000000ULL;
    Section *sec = section_create(0x40000);
    if (!sec) { std::printf("section_create failed\n"); return 1; }
    const uint64_t p = section_map_view(sec, primary_addr, 0, 0x40000, true);
    const uint64_t a = section_map_view(sec, alias_addr, 0x10000, 0x20000, true);
    if (p != primary_addr || a != alias_addr) { std::printf("section_map_view returned p=0x%llx a=0x%llx\n", (unsigned long long)p, (unsigned long long)a); return 1; }
    if (!commit(gvoid(primary_addr), 0x40000)) { std::printf("section commit failed\n"); return 1; }
    // Write through the primary view at section offset 0x10010 -> alias view base + 0x10.
    *reinterpret_cast<uint32_t *>(gptr(primary_addr + 0x10010ULL)) = 0xA1B2C3D4u;
    const uint32_t via_alias = *reinterpret_cast<const uint32_t *>(gptr(alias_addr + 0x10ULL));
    std::printf("section alias: primary[0x10010]=0xA1B2C3D4 alias[0x10]=0x%08X\n", via_alias);
    if (via_alias != 0xA1B2C3D4u) return 1;
    // Write through the alias at alias+0x100 (section offset 0x10100) and read via primary.
    *reinterpret_cast<uint64_t *>(gptr(alias_addr + 0x100ULL)) = 0x1122334455667788ULL;
    const uint64_t via_primary = *reinterpret_cast<const uint64_t *>(gptr(primary_addr + 0x10100ULL));
    std::printf("section alias: alias[0x100]=0x%016llx primary[0x10100]=0x%016llx\n", (unsigned long long)0x1122334455667788ULL, (unsigned long long)via_primary);
    if (via_primary != 0x1122334455667788ULL) return 1;

    // Decommit section chunk 1 (offset 0x10000..0x1ffff) through the primary view, then re-commit via the alias.
    if (!decommit(gvoid(primary_addr + 0x10000ULL), 0x10000)) { std::printf("section decommit failed\n"); return 1; }
    PageState st = PageState::Commit; PageProtect pr = PageProtect::ReadWrite; uint64_t rb = 0, rs = 0;
    if (!page_query(alias_addr, &st, &pr, &rb, &rs) || st != PageState::Reserve) {
        std::printf("page_query after decommit alias st=%u\n", (unsigned)st);
        return 1;
    }
    if (!commit(gvoid(alias_addr), 0x10000)) { std::printf("alias re-commit failed\n"); return 1; }
    const uint32_t zeroed_primary = *reinterpret_cast<const uint32_t *>(gptr(primary_addr + 0x10010ULL));
    const uint32_t zeroed_alias = *reinterpret_cast<const uint32_t *>(gptr(alias_addr + 0x10ULL));
    std::printf("section decommit/recommit through alias: primary=0x%08X alias=0x%08X\n", zeroed_primary, zeroed_alias);
    if (zeroed_primary != 0 || zeroed_alias != 0) return 1;
    *reinterpret_cast<uint32_t *>(gptr(alias_addr + 0x20ULL)) = 0xDEADBEEFu;
    if (*reinterpret_cast<const uint32_t *>(gptr(primary_addr + 0x10020ULL)) != 0xDEADBEEFu) return 1;

    if (!section_unmap_view(alias_addr, 0x20000)) { std::printf("section_unmap_view failed\n"); return 1; }
    if (page_query(alias_addr, &st, &pr, &rb, &rs)) { std::printf("alias still mapped after unmap\n"); return 1; }
    section_destroy(sec);
    return 0;
}

int main() {
    std::printf("C1 paged memory test: rtld image bytes=%lu relocs=%u\n", (unsigned long)kRtldImageSize, (unsigned)kRtldRelocsApplied);
    int failed = 0;
    failed += test_fixed_and_lifted();
    failed += test_section_alias();
    std::printf(failed ? "PAGED MEMORY TEST: FAIL\n" : "PAGED MEMORY TEST: PASS\n");
    std::fflush(stdout);
    std::printf("C1 PAGED MEMORY DONE\n");
    return failed ? 1 : 0;
}
