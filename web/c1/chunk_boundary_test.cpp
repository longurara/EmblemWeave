// C1 chunk-boundary test (wasm64, NX_GUEST_PAGED): guest accesses that cross 64 KiB page-table chunk
// boundaries must split correctly in rd*/wr*, rdv/wrv, cxx.h ld/st, cxx_ldst.h vectors and the inline
// HLE memmove/memset/strlen/memcmp/strcmp routines.
#include <nxrecomp/ctx.h>
#include <nxrecomp/cxx.h>
#include <nxrt/platform.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" void guest_trap(const char *what, uint64_t addr) {
    std::printf("guest_trap: %s at 0x%llx\n", what, (unsigned long long)addr);
    std::abort();
}

static constexpr uint64_t kBase = 0x6800000000ULL;
static constexpr uint64_t kSpan = 0x80000ULL;
static int g_fail = 0;

static void check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_fail;
}

static uint8_t *hptr(uint64_t guest) { return static_cast<uint8_t *>(nx_guest_host(guest)); }

// Test-side inspection helpers: copy per host 64 KiB chunk directly (not using the helpers under test).
static void raw_write(uint64_t guest, const uint8_t *src, size_t n) {
    while (n > 0) {
        const size_t in_chunk = 0x10000u - static_cast<size_t>(guest & 0xFFFFu);
        const size_t take = n < in_chunk ? n : in_chunk;
        std::memcpy(hptr(guest), src, take);
        guest += take; src += take; n -= take;
    }
}
static void raw_read(uint64_t guest, uint8_t *dst, size_t n) {
    while (n > 0) {
        const size_t in_chunk = 0x10000u - static_cast<size_t>(guest & 0xFFFFu);
        const size_t take = n < in_chunk ? n : in_chunk;
        std::memcpy(dst, hptr(guest), take);
        guest += take; dst += take; n -= take;
    }
}

static void test_scalar_and_vector() {
    using namespace nxrt::platform;
    const uint64_t a64 = kBase + 0x0FFFCULL;   // last 4 bytes of chunk 0
    const uint64_t v64 = 0x1122334455667788ULL;
    wr64(a64, v64);
    check(rd64(a64) == v64, "rd64/wr64 across 64 KiB chunk boundary");
    const uint8_t *c0 = hptr(a64);
    const uint8_t *c1 = hptr(a64 + 4);
    check(c0[0] == 0x88 && c0[1] == 0x77 && c0[2] == 0x66 && c0[3] == 0x55 &&
          c1[0] == 0x44 && c1[1] == 0x33 && c1[2] == 0x22 && c1[3] == 0x11,
          "wr64 split halves land in chunk 0 tail and chunk 1 head");

    const uint64_t a32 = kBase + 0x1FFFEULL;   // last 2 bytes of chunk 1
    wr32(a32, 0xAABBCCDDu);
    check(rd32(a32) == 0xAABBCCDDu, "rd32/wr32 across 64 KiB chunk boundary");
    check(hptr(a32)[0] == 0xDD && hptr(a32)[1] == 0xCC && hptr(a32 + 2)[0] == 0xBB && hptr(a32 + 2)[1] == 0xAA,
          "wr32 split halves land in adjacent chunks");

    const uint64_t av = kBase + 0x2FFF8ULL;    // last 8 bytes of chunk 2
    V128 v;
    v.d[0] = 0x0123456789ABCDEFULL;
    v.d[1] = 0xFEDCBA9876543210ULL;
    wrv(av, &v, 16);
    V128 back = rdv(av, 16);
    check(back.d[0] == v.d[0] && back.d[1] == v.d[1], "rdv/wrv 16 bytes across 64 KiB chunk boundary");
    check(hptr(av + 8)[0] == 0x10 && hptr(av + 8)[7] == 0xFE, "wrv upper half landed at next chunk head");

    const uint64_t ast = kBase + 0x3FFFCULL;
    nx::st<uint64_t>(ast, 0xCAFEBABE12345678ULL);
    check(nx::ld<uint64_t>(ast) == 0xCAFEBABE12345678ULL, "cxx.h ld/st across chunk boundary");

    V128 lv;
    vzero(&lv);
    nx::vld_lane<8>(lv, av + 8, 1);
    check(lv.d[1] == v.d[1], "cxx_ldst vld_lane crossing boundary");
    V128 iv;
    iv.d[0] = 0x1020304050607080ULL;
    iv.d[1] = 0x90A0B0C0D0E0F000ULL;
    nx::vst_n<16>(av, iv);
    V128 ib = nx::vld_n<16>(av);
    check(ib.d[0] == iv.d[0] && ib.d[1] == iv.d[1], "cxx_ldst vst_n/vld_n 16 bytes across boundary");
}

static void test_hle_memory() {
    Ctx c{};
    // memset: 0x14000 bytes starting mid-chunk 1 -> crosses chunks 2 and 3.
    const uint64_t ms = kBase + 0x18000ULL;
    const uint64_t ms_len = 0x24000ULL;   // 0x18000..0x3C000: crosses chunk 1|2 (0x20000) and 2|3 (0x30000)
    std::memset(hptr(ms - 1), 0x11, 1);
    std::memset(hptr(ms + ms_len), 0x22, 1);
    c.x[0] = ms; c.x[1] = 0x7E; c.x[2] = ms_len;
    nx::hle_memset(&c);
    check(hptr(ms - 1)[0] == 0x11 && hptr(ms + ms_len)[0] == 0x22, "hle_memset leaves bytes outside range untouched");
    check(hptr(kBase + 0x1FFFFULL)[0] == 0x7E && hptr(kBase + 0x20000ULL)[0] == 0x7E &&
          hptr(kBase + 0x2FFFFULL)[0] == 0x7E && hptr(kBase + 0x30000ULL)[0] == 0x7E &&
          hptr(ms + ms_len - 1)[0] == 0x7E && hptr(ms)[0] == 0x7E,
          "hle_memset fills across chunk 1|2 and 2|3 boundaries and stops at end");

    // memmove with overlap across chunks (forward and backward).
    static uint8_t pattern[0x10000];
    for (size_t i = 0; i < sizeof pattern; ++i) pattern[i] = static_cast<uint8_t>(i * 37 + 11);
    const uint64_t region = kBase + 0x4B000ULL;   // 0x4B000..0x5B000 crosses the 0x50000 chunk boundary
    raw_write(region, pattern, sizeof pattern);
    // forward overlap: dst = region+0x1000 (0x4C000..0x52000), src = region, len = 0x6000
    c.x[0] = region + 0x1000; c.x[1] = region; c.x[2] = 0x6000;
    nx::hle_memmove(&c);
    static uint8_t got[0x10000];
    raw_read(region + 0x1000, got, 0x6000);
    check(std::memcmp(got, pattern, 0x6000) == 0, "hle_memmove forward overlap across chunks");
    check(hptr(kBase + 0x4FFFFULL)[0] == pattern[0x3FFF] && hptr(kBase + 0x50000ULL)[0] == pattern[0x4000],
          "hle_memmove forward overlap boundary bytes match pattern");
    raw_write(region, pattern, sizeof pattern);
    // backward overlap: dst = region (0x4B000..0x51000), src = region+0x1000, len = 0x6000
    c.x[0] = region; c.x[1] = region + 0x1000; c.x[2] = 0x6000;
    nx::hle_memmove(&c);
    raw_read(region, got, 0x6000);
    check(std::memcmp(got, pattern + 0x1000, 0x6000) == 0, "hle_memmove backward overlap across chunks");
    check(hptr(kBase + 0x4FFFFULL)[0] == pattern[0x5FFF] && hptr(kBase + 0x50000ULL)[0] == pattern[0x6000],
          "hle_memmove backward overlap boundary bytes match pattern");

    // strlen/strcmp/memcmp crossing chunk boundary at 0x70000.
    const uint64_t str = kBase + 0x70000ULL - 5;
    const char *s1 = "hello world";
    raw_write(str, reinterpret_cast<const uint8_t *>(s1), 12);
    c.x[0] = str;
    nx::hle_strlen(&c);
    check(c.x[0] == 11, "hle_strlen across chunk boundary");

    const uint64_t str2 = kBase + 0x71000ULL - 3;
    raw_write(str2, reinterpret_cast<const uint8_t *>(s1), 12);
    c.x[0] = str; c.x[1] = str2;
    nx::hle_strcmp(&c);
    check(static_cast<uint32_t>(c.x[0]) == 0, "hle_strcmp equal strings across boundaries");
    const char *s2 = "hello Xorld";
    raw_write(str2, reinterpret_cast<const uint8_t *>(s2), 12);
    c.x[0] = str; c.x[1] = str2;
    nx::hle_strcmp(&c);
    check(static_cast<uint32_t>(c.x[0]) == static_cast<uint32_t>('w' - 'X'), "hle_strcmp difference across boundaries");

    const uint64_t ma = kBase + 0x72000ULL - 4;
    const uint64_t mb = kBase + 0x73000ULL - 4;
    const char *ma_s = "abcdefgh";
    const char *mb_s = "abcdXfgh";
    raw_write(ma, reinterpret_cast<const uint8_t *>(ma_s), 9);
    raw_write(mb, reinterpret_cast<const uint8_t *>(mb_s), 9);
    c.x[0] = ma; c.x[1] = mb; c.x[2] = 8;
    nx::hle_memcmp(&c);
    check(static_cast<uint32_t>(c.x[0]) == static_cast<uint32_t>('e' - 'X'), "hle_memcmp difference across boundaries");
    raw_write(mb, reinterpret_cast<const uint8_t *>(ma_s), 9);
    c.x[0] = ma; c.x[1] = mb; c.x[2] = 8;
    nx::hle_memcmp(&c);
    check(static_cast<uint32_t>(c.x[0]) == 0, "hle_memcmp equal across boundaries");
}

int main() {
    using namespace nxrt::platform;
    std::printf("C1 chunk boundary test (NX_GUEST_PAGED, wasm64): base=0x%llx span=0x%llx\n",
                (unsigned long long)kBase, (unsigned long long)kSpan);
    if (reserve_fixed(reinterpret_cast<void *>(static_cast<uintptr_t>(kBase)), kSpan) == nullptr) {
        std::printf("reserve_fixed failed\n");
        return 1;
    }
    if (!commit(reinterpret_cast<void *>(static_cast<uintptr_t>(kBase)), kSpan)) {
        std::printf("commit failed\n");
        return 1;
    }
    test_scalar_and_vector();
    test_hle_memory();
    std::printf(g_fail ? "CHUNK BOUNDARY TEST: FAIL (%d)\n" : "CHUNK BOUNDARY TEST: PASS\n", g_fail);
    std::fflush(stdout);
    std::printf("C1 CHUNK BOUNDARY DONE\n");
    return g_fail ? 1 : 0;
}
