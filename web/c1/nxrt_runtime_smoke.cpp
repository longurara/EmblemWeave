// C1 executable runtime boot smoke: init the real nxrt runtime skeleton (services + HLE thunks registered) and
// load/link the raw rtld NSO on the wasm64 paged guest memory backend, all in Chrome.
#include <nxrt/dispatch.h>
#include <nxrt/game.h>
#include <nxrt/guest_memory.h>
#include <nxrt/module.h>
#include <nxrt/platform.h>
#include <nxrt/runtime.h>
#include <nxrt/svc.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "rtld_nso.inc"

namespace {
struct MemoryInfo {
    uint64_t base_address;
    uint64_t size;
    uint32_t type;
    uint32_t attribute;
    uint32_t permission;
    uint32_t ipc_refcount;
    uint32_t device_refcount;
    uint32_t padding;
};
static_assert(sizeof(MemoryInfo) == 0x28);
}  // namespace

int main() {
    std::printf("nxrt runtime smoke: start\n");
    std::fflush(stdout);
    nxrt::game::Info game_info;
    game_info.id = "fefw";
    game_info.title = "Fire Emblem: Fortune's Weave";
    game_info.program_id = 0x04007EF01F8AE000ULL;
    game_info.platform = nxrt::game::Platform::Switch2;
    game_info.nvn_api_minor = 40;
    game_info.vi_hdr_status_sdr = true;
    nxrt::game::set_current(&game_info);

    nxrt::InitOptions opt;
    opt.ini_path = "/tmp/nxrt-web.ini";     // missing file is fine
    opt.log_path = "/tmp/nxrt-web.log";
    opt.crash_handler = false;              // host crash handler is desktop-specific
    opt.watchdog = false;
    opt.memguard = false;
    opt.load_symbols = false;
    opt.memory_init = true;
    opt.services = true;                    // register the Horizon services + HLE hooks
    const bool ok = nxrt::init(opt);
    std::printf("runtime::init=%d initialised=%d abi=%s\n", ok ? 1 : 0, nxrt::initialised() ? 1 : 0, nxrt::abi_source());
    bool loader_ok = false;
    bool svc_ok = false;
    bool hle_ok = false;
    if (ok) {
        // Invoke the real QueryMemory SVC (0x06) via svc_dispatch on a guest buffer mapped in the reserved stack region.
        const uint64_t out_addr = 0x7C00001000ULL;
        if (nxrt::platform::commit(reinterpret_cast<void*>(static_cast<uintptr_t>(out_addr)), 0x1000)) {
            nxrt::guest::fill(out_addr, 0xA5, 0x28);
            Ctx ctx{};
            ctx.x[0] = out_addr;
            ctx.x[2] = out_addr;
            nxrt::svc_dispatch(&ctx, 0x06);
            MemoryInfo mi{};
            nxrt::guest::read(out_addr, &mi, sizeof mi);
            svc_ok = static_cast<uint32_t>(ctx.x[0]) == 0 && mi.size > 0 && mi.base_address <= out_addr &&
                     out_addr < mi.base_address + mi.size;
            std::printf("svc QueryMemory: rc=0x%x base=0x%llx size=0x%llx type=%u perm=%u\n",
                        static_cast<uint32_t>(ctx.x[0]), (unsigned long long)mi.base_address,
                        (unsigned long long)mi.size, mi.type, mi.permission);
        } else {
            std::printf("svc QueryMemory: guest stack page commit failed\n");
        }

        // Invoke real Switch 2 HLE handlers (core/switch2.cpp, converted to nxrt::guest::*) with guest buffers.
        const uint64_t hle_buf = 0x7C00002000ULL;
        if (nxrt::platform::commit(reinterpret_cast<void*>(static_cast<uintptr_t>(hle_buf)), 0x1000)) {
            hle_ok = true;
            nxrt::guest::fill(hle_buf, 0xAA, 0x80);
            if (const nxrt::HleFn fn = nxrt::hle_lookup("_ZN2nv21GetGraphicsMemoryInfoEPNS_10MemoryInfoE")) {
                Ctx hc{};
                hc.x[0] = hle_buf;
                fn(&hc);
                uint8_t tmp[0x40];
                nxrt::guest::read(hle_buf, tmp, sizeof tmp);
                bool zero = true;
                for (uint8_t b : tmp) zero = zero && b == 0;
                std::printf("hle nv::GetGraphicsMemoryInfo: zeroed=%d\n", zero ? 1 : 0);
                hle_ok = hle_ok && zero;
            } else { std::printf("hle nv::GetGraphicsMemoryInfo missing\n"); hle_ok = false; }
            nxrt::guest::fill(hle_buf, 0xAA, 8);
            if (const nxrt::HleFn fn = nxrt::hle_lookup("_ZN2nn2vi31QueryDisplayBufferMaxResolutionEPNS0_19BufferMaxResolutionEPKNS0_7DisplayE")) {
                Ctx hc{};
                hc.x[0] = hle_buf;
                fn(&hc);
                const uint32_t v = nxrt::guest::load<uint32_t>(hle_buf);
                const bool good = static_cast<uint32_t>(hc.x[0]) == 0 && v <= 3;
                std::printf("hle vi::QueryDisplayBufferMaxResolution: value=%u rc=0x%x\n", v, static_cast<uint32_t>(hc.x[0]));
                hle_ok = hle_ok && good;
            } else { std::printf("hle vi::QueryDisplayBufferMaxResolution missing\n"); hle_ok = false; }
            nxrt::guest::fill(hle_buf, 0xAA, 8);
            if (const nxrt::HleFn fn = nxrt::hle_lookup("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE")) {
                Ctx hc{};
                hc.x[0] = hle_buf;
                fn(&hc);
                const uint64_t ptr = nxrt::guest::load<uint64_t>(hle_buf);
                const bool good = static_cast<uint32_t>(hc.x[0]) == 0 && ptr != 0;
                std::printf("hle vi::OpenDefaultDisplay: ptr=0x%llx rc=0x%x\n", (unsigned long long)ptr, static_cast<uint32_t>(hc.x[0]));
                hle_ok = hle_ok && good;
            } else { std::printf("hle vi::OpenDefaultDisplay missing\n"); hle_ok = false; }
        } else {
            std::printf("hle guest buffer page commit failed\n");
        }
        nxrt::LoadOptions lo;
        lo.name = "rtld";
        lo.base = 0x7700000000ULL;
        std::string err;
        nxrt::Module* m = nxrt::module_load_nso_memory(kRtldNso, kRtldNsoSize, lo, &err);
        if (m) {
            const uint32_t first_word = nxrt::guest::load<uint32_t>(m->base());
            const bool linked = nxrt::module_link_all();
            const uint64_t slot = nxrt::guest::load<uint64_t>(m->base() + 0x4198ULL);
            std::printf("rtld load: base=0x%llx size=0x%llx symbols=%zu text[0]=0x%08x link=%d linked=%d relocs=%zu relative=%zu unhandled=%zu slot[0x4198]=0x%llx\n",
                        (unsigned long long)m->base(), (unsigned long long)m->size(), m->symbols().size(), first_word,
                        linked ? 1 : 0, m->linked() ? 1 : 0, m->stats().total, m->stats().relative, m->stats().unhandled,
                        (unsigned long long)slot);
            loader_ok = linked && m->linked() && first_word != 0 && slot == 0x10048ULL;
            nxrt::modules_unload_all();
        } else {
            std::printf("rtld load failed: %s\n", err.c_str());
        }
        std::string s = nxrt::summary();
        std::printf("summary:\n%s\n", s.c_str());
    }
    nxrt::shutdown();
    const bool pass = ok && svc_ok && hle_ok && loader_ok;
    std::printf(pass ? "NXRT RUNTIME SMOKE: PASS\n" : "NXRT RUNTIME SMOKE: FAIL\n");
    std::printf("C1 NXRT RUNTIME DONE\n");
    std::fflush(stdout);
    return pass ? 0 : 1;
}
