// C0 spike harness: runs lifted rtld code (from the user's own dump) under Emscripten.
// The generated module was lifted for a low guest base (0x04000000) so the identity-mapped
// ctx.h helpers can be exercised in a WebAssembly linear memory.
#include <nxrecomp/ctx.h>
#include <nxrecomp/cxx.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef __EMSCRIPTEN_PTHREADS__
#include <atomic>
#include <thread>
#endif

#ifdef NX_GUEST_TRANSLATED
// Guest RAM window for the translated-address memory model. In the real runtime this window is the
// allocated guest arena; the spike uses a 1 MiB region and the original rtld guest base as its bias.
extern "C" unsigned char *nx_guest_ram = nullptr;
extern "C" uint64_t nx_guest_ram_bias = 0x7700000000ULL;
static unsigned char *g_arena = nullptr;
static constexpr uint64_t kArenaBias = 0x7700000000ULL;
static uint64_t guest_ptr(void *p) {
    return nx_guest_ram_bias + (uint64_t)((unsigned char *)p - nx_guest_ram);
}
#else
static uint64_t guest_ptr(void *p) { return (uint64_t)(uintptr_t)p; }
#endif

// Buffers touched by lifted code: in the translated model they live inside the guest arena; in the
// identity model any host buffer is a valid guest pointer.
static void *test_alloc(size_t bytes) {
#ifdef NX_GUEST_TRANSLATED
    static size_t next = 0x1000;
    const size_t at = (next + 15u) & ~size_t{15};
    if (at + bytes > (1u << 20)) return nullptr;
    next = at + bytes;
    return nx_guest_ram + at;
#else
    return std::calloc(1, bytes);
#endif
}

extern "C" {
extern const NxModule nxmod_rtld;
extern const uint32_t nxmod_rtld_abi;

// Runtime-provided functions declared by nxrecomp/ctx.h. The real runtime implements these;
// the spike only needs stubs so the lifted module links.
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

extern "C" void call_indirect(Ctx *, uint64_t addr) {
    std::printf("  [stub] call_indirect 0x%llx\n", (unsigned long long)addr);
    ++g_traps;
}
extern "C" void host_import(Ctx *, uint32_t import_id) {
    std::printf("  [stub] host_import id=0x%x\n", import_id);
    ++g_traps;
}
extern "C" void guest_trap(const char *what, uint64_t addr) {
    std::printf("  [trap] %s at 0x%llx\n", what, (unsigned long long)addr);
    ++g_traps;
}
extern "C" void guest_unimpl(uint64_t pc, uint32_t insn, const char *what) {
    std::printf("  [unimpl] pc=0x%llx insn=0x%08x %s\n", (unsigned long long)pc, insn, what);
    ++g_traps;
}
extern "C" void guest_svc(Ctx *, uint32_t number) {
    std::printf("  [stub] svc 0x%x\n", number);
    ++g_traps;
}
extern "C" uint64_t guest_mrs(Ctx *, uint32_t sysreg) {
    std::printf("  [stub] mrs sysreg=0x%x\n", sysreg);
    ++g_traps;
    return 0;
}
extern "C" void guest_msr(Ctx *, uint32_t sysreg, uint64_t) {
    std::printf("  [stub] msr sysreg=0x%x\n", sysreg);
    ++g_traps;
}
extern "C" void nx_site_inline(Ctx *, uint64_t) {}
extern "C" int nx_site_midhook(Ctx *, uint64_t) { return 0; }
extern "C" int nx_hook_entry(Ctx *, uint64_t) { return 0; }
extern "C" void stx_diag(Ctx *, uint64_t, uint64_t, uint64_t, uint64_t, int) {}
extern "C" void nx_catch_call(Ctx *, void (*)(Ctx *, uint64_t)) {}

using GuestFn = void (*)(Ctx *);

static GuestFn find_fn(uint64_t guest_addr) {
    for (int i = 0; i < nxmod_rtld.nfns; ++i) {
        if (nxmod_rtld.fns[i].addr == guest_addr) return nxmod_rtld.fns[i].fn;
    }
    return nullptr;
}

static int test_memset_like() {
    // rtld+0x21e0: fill [x0, x0 + x2) with byte x1 (memset-like helper).
    GuestFn fn = find_fn(nxmod_rtld.base + 0x21e0ULL);
    if (!fn) { std::printf("memset-like: function not found\n"); return 1; }

    uint8_t *buf = (uint8_t *)test_alloc(160);
    if (!buf) { std::printf("memset-like: buffer allocation failed\n"); return 1; }
    std::memset(buf, 0xA5, 160);
    Ctx c{};
    c.x[0] = guest_ptr(buf);
    c.x[1] = 0x5A;
    c.x[2] = 77;
    fn(&c);
    if (g_traps) { std::printf("memset-like: unexpected trap\n"); return 1; }
    for (int i = 0; i < 77; ++i) {
        if (buf[i] != 0x5A) { std::printf("memset-like: byte %d is 0x%02x, expected 0x5a\n", i, buf[i]); return 1; }
    }
    for (int i = 77; i < 160; ++i) {
        if (buf[i] != 0xA5) { std::printf("memset-like: wrote past end at %d (0x%02x)\n", i, buf[i]); return 1; }
    }
    std::printf("memset-like: PASS (77 bytes written, tail untouched)\n");
    return 0;
}

static int test_strcmp_like() {
    // rtld+0x2640: compare NUL-terminated strings in x0 and x1; result in x0 (0 on equality,
    // or unsigned first-differing byte difference).
    GuestFn fn = find_fn(nxmod_rtld.base + 0x2640ULL);
    if (!fn) { std::printf("strcmp-like: function not found\n"); return 1; }

    alignas(8) char *a = (char *)test_alloc(16);
    alignas(8) char *b = (char *)test_alloc(16);
    alignas(8) char *d1 = (char *)test_alloc(16);
    alignas(8) char *d2 = (char *)test_alloc(16);
    if (!a || !b || !d1 || !d2) { std::printf("strcmp-like: buffer allocation failed\n"); return 1; }
    std::strcpy(a, "hello world");
    std::strcpy(b, "hello world");
    std::strcpy(d1, "hello world");
    std::strcpy(d2, "hello Xorld");

    Ctx eq{};
    eq.x[0] = guest_ptr(a);
    eq.x[1] = guest_ptr(b);
    fn(&eq);
    if (g_traps || (uint32_t)eq.x[0] != 0) {
        std::printf("strcmp-like equal: x0=0x%llx traps=%d\n", (unsigned long long)eq.x[0], g_traps);
        return 1;
    }

    Ctx ne{};
    ne.x[0] = guest_ptr(d1);
    ne.x[1] = guest_ptr(d2);
    fn(&ne);
    const uint32_t got = (uint32_t)ne.x[0];
    const uint32_t want = (uint32_t)('w' - 'X');
    if (g_traps || got != want) {
        std::printf("strcmp-like diff: got %u want %u traps=%d\n", got, want, g_traps);
        return 1;
    }
    std::printf("strcmp-like: PASS (equal=0, diff=%u)\n", got);
    return 0;
}

#ifdef __EMSCRIPTEN_PTHREADS__
static int test_pthreads() {
    // Runs lifted code on a pthreads worker and joins it: proves SharedArrayBuffer threads.
    GuestFn fn = find_fn(nxmod_rtld.base + 0x2640ULL);
    if (!fn) { std::printf("pthreads: function not found\n"); return 1; }
    alignas(8) char *a = (char *)test_alloc(16);
    alignas(8) char *b = (char *)test_alloc(16);
    if (!a || !b) { std::printf("pthreads: buffer allocation failed\n"); return 1; }
    std::strcpy(a, "threaded");
    std::strcpy(b, "threaded");
    std::atomic<int> result{-1};
    std::thread worker([&] {
        Ctx c{};
        c.x[0] = guest_ptr(a);
        c.x[1] = guest_ptr(b);
        fn(&c);
        result.store((int)(uint32_t)c.x[0], std::memory_order_release);
    });
    worker.join();
    if (result.load(std::memory_order_acquire) != 0) {
        std::printf("pthreads: worker result=%d\n", result.load());
        return 1;
    }
    std::printf("pthreads: PASS (lifted code ran on worker thread, joined)\n");
    return 0;
}
#endif

static int test_cxx_helpers() {
    // Memory helpers from cxx.h / cxx_ldst.h (used by lifted tier-2 code and inline HLE string routines)
    // must go through nx_guest_host() in the translated model.
    uint8_t *buf = (uint8_t *)test_alloc(96);
    if (!buf) { std::printf("cxx helpers: buffer allocation failed\n"); return 1; }
    nx::st<uint32_t>(guest_ptr(buf), 0x11223344u);
    const uint32_t got = nx::ld<uint32_t>(guest_ptr(buf));
    if (got != 0x11223344u) { std::printf("cxx helpers: ld/st got 0x%08x\n", got); return 1; }
    Ctx c{};
    c.x[0] = guest_ptr(buf + 8);
    c.x[1] = 'Z';
    c.x[2] = 16;
    nx::hle_memset(&c);
    for (int i = 8; i < 24; ++i) {
        if (buf[i] != 'Z') { std::printf("cxx helpers: hle_memset byte %d is 0x%02x\n", i, buf[i]); return 1; }
    }
    const V128 v = nx::vld_n<16>(guest_ptr(buf + 8));
    if (v.u8[0] != 'Z' || v.u8[15] != 'Z') { std::printf("cxx helpers: vld_n mismatch\n"); return 1; }
    std::printf("cxx helpers: PASS (ld/st, hle_memset, vld_n)\n");
    return 0;
}

int main() {
    std::printf("EmblemWeave C0 wasm spike: nxmod_rtld abi=%u functions=%d base=0x%llx\n",
                (unsigned)nxmod_rtld_abi, nxmod_rtld.nfns, (unsigned long long)nxmod_rtld.base);
#ifdef NX_GUEST_TRANSLATED
    g_arena = (unsigned char *)std::malloc(1u << 20);
    if (!g_arena) { std::printf("translated model: arena allocation failed\n"); return 1; }
    nx_guest_ram = g_arena;
    nx_guest_ram_bias = kArenaBias;
    std::printf("memory model: translated guest arena (arena=%p bias=0x%llx module_base=0x%llx)\n",
                (void *)g_arena, (unsigned long long)nx_guest_ram_bias, (unsigned long long)nxmod_rtld.base);
#else
    std::printf("memory model: direct linear-memory pointers (low guest base)\n");
#endif
    int failed = 0;
    failed += test_memset_like();
    failed += test_strcmp_like();
    failed += test_cxx_helpers();
#ifdef __EMSCRIPTEN_PTHREADS__
    failed += test_pthreads();
#endif
    std::printf(failed ? "C0 SPIKE: FAIL\n" : "C0 SPIKE: PASS\n");
    std::fflush(stdout);
    return failed ? 1 : 0;
}
