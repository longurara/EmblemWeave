// C1 executable runtime boot smoke: init the real nxrt runtime skeleton (services + HLE thunks registered) and
// load/link the raw rtld NSO on the wasm64 paged guest memory backend, all in Chrome.
#include <nxrt/guest_memory.h>
#include <nxrt/module.h>
#include <nxrt/runtime.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "rtld_nso.inc"

int main() {
    std::printf("nxrt runtime smoke: start\n");
    std::fflush(stdout);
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
    if (ok) {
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
    const bool pass = ok && loader_ok;
    std::printf(pass ? "NXRT RUNTIME SMOKE: PASS\n" : "NXRT RUNTIME SMOKE: FAIL\n");
    std::printf("C1 NXRT RUNTIME DONE\n");
    std::fflush(stdout);
    return pass ? 0 : 1;
}
