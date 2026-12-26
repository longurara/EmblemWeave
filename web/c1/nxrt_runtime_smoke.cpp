// C1 executable runtime boot smoke: init the real nxrt runtime skeleton (services + HLE thunks registered) and
// load/link the raw rtld NSO on the wasm64 paged guest memory backend, all in Chrome.
#include <nxrt/dispatch.h>
#include <nxrt/game.h>
#include <nxrt/guest_memory.h>
#include <nxrt/hipc.h>
#include <nxrt/ipc.h>
#include <nxrt/module.h>
#include <nxrt/nxmodule.h>
#include <nxrt/platform.h>
#include <nxrt/runtime.h>
#include <nxrt/svc.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
extern const NxModule nxmod_main;
extern const uint32_t nxmod_main_abi;
}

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

constexpr size_t kTlsMsgWords = 0x100 / 4;   // the thread's TLS IPC message buffer is 0x100 bytes
constexpr uint32_t kSfciMagic = 0x49434653u, kSfcoMagic = 0x4F434653u;

// Builds a CMIF request (SFCI header + command id + optional inputs) with hipc::build, writes it into the guest TLS message page,
// sends it through svcSendSyncRequest (0x21), reads the reply back from guest memory and parses the SFCO header / output bytes.
bool cmif_call(uint32_t session, uint32_t cmd, const void* input, size_t input_len, uint64_t msg_addr,
               std::vector<uint32_t>& reply, std::vector<uint8_t>* out) {
    nxrt::hipc::Message m;
    m.type = nxrt::hipc::kInvokeMethod;
    m.raw.assign(16, 0);
    std::memcpy(m.raw.data(), &kSfciMagic, 4);
    std::memcpy(m.raw.data() + 8, &cmd, 4);
    if (input && input_len) m.raw.insert(m.raw.end(), static_cast<const uint8_t*>(input), static_cast<const uint8_t*>(input) + input_len);
    reply.assign(kTlsMsgWords, 0);
    std::string err;
    if (nxrt::hipc::build(m, reply.data(), reply.size(), &err) == 0) return false;
    nxrt::guest::write(msg_addr, reply.data(), kTlsMsgWords * 4);
    Ctx ctx{};
    ctx.x[0] = session;
    ctx.tpidrro = msg_addr;
    nxrt::svc_dispatch(&ctx, 0x21);
    if (static_cast<uint32_t>(ctx.x[0]) != 0) return false;
    nxrt::guest::read(msg_addr, reply.data(), kTlsMsgWords * 4);
    nxrt::hipc::Message r;
    if (!nxrt::hipc::parse(reply.data(), kTlsMsgWords, r, &err)) return false;
    if (r.type != 0 || r.raw.size() < 16) return false;
    uint32_t magic = 0, result = 0;
    std::memcpy(&magic, r.raw.data(), 4);
    std::memcpy(&result, r.raw.data() + 4, 4);
    if (magic != kSfcoMagic || result != 0) return false;
    if (out) out->assign(r.raw.begin() + 16, r.raw.end());
    return true;
}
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

        // Real Horizon services through the IPC SVC path on the paged backend: ConnectToNamedPort (0x1F) with a guest string to
        // "hid", then SendSyncRequest (0x21) with CMIF messages in a guest TLS page for Set/GetNpadCommunicationMode (hid.cpp).
        const uint64_t tls_addr = 0x7C00004000ULL;
        if (nxrt::platform::commit(reinterpret_cast<void*>(static_cast<uintptr_t>(tls_addr)), 0x1000)) {
            nxrt::guest::write(tls_addr, "hid", 4);
            Ctx cc{};
            cc.x[1] = tls_addr;
            nxrt::svc_dispatch(&cc, 0x1F);
            const uint32_t rc = static_cast<uint32_t>(cc.x[0]);
            const uint32_t session = static_cast<uint32_t>(cc.x[1]);
            bool ipc_good = rc == 0 && session != 0;
            std::printf("svc ConnectToNamedPort(hid): rc=0x%x handle=0x%x\n", rc, session);
            if (ipc_good) {
                const int64_t set_mode = 2;
                std::vector<uint32_t> reply;
                std::vector<uint8_t> out;
                ipc_good = cmif_call(session, 1000, &set_mode, sizeof set_mode, tls_addr, reply, nullptr);
                std::printf("ipc hid::SetNpadCommunicationMode(2): %s\n", ipc_good ? "ok" : "FAILED");
                ipc_good = ipc_good && cmif_call(session, 1001, nullptr, 0, tls_addr, reply, &out);
                int64_t got = -1;
                if (out.size() >= 8) std::memcpy(&got, out.data(), 8);
                std::printf("ipc hid::GetNpadCommunicationMode: value=%lld %s\n", (long long)got, got == 2 ? "ok" : "FAILED");
                ipc_good = ipc_good && got == 2;
            }
            hle_ok = hle_ok && ipc_good;

            // pl:u (shared fonts): GetSize(0) / GetSharedMemoryAddressOffset(0) make pl.cpp create its ServiceSharedMemory
            // (kernel region) and build the font header table through nxrt::guest::fill/write on the paged backend. No
            // font files exist in the MEMFS, so every slot has size 0 and slot 0's data offset is the 8-byte header.
            nxrt::guest::write(tls_addr, "pl:u", 5);
            Ctx pc{};
            pc.x[1] = tls_addr;
            nxrt::svc_dispatch(&pc, 0x1F);
            const uint32_t prc = static_cast<uint32_t>(pc.x[0]);
            const uint32_t psess = static_cast<uint32_t>(pc.x[1]);
            bool pl_good = prc == 0 && psess != 0;
            std::printf("svc ConnectToNamedPort(pl:u): rc=0x%x handle=0x%x\n", prc, psess);
            if (pl_good) {
                std::vector<uint32_t> reply;
                std::vector<uint8_t> out;
                const uint32_t type0 = 0;
                pl_good = cmif_call(psess, 2, &type0, sizeof type0, tls_addr, reply, &out);
                uint32_t fsize = 0xFFFFFFFFu;
                if (out.size() >= 4) std::memcpy(&fsize, out.data(), 4);
                std::printf("ipc pl:u GetSize(0): size=%u ok=%d\n", fsize, pl_good && fsize == 0 ? 1 : 0);
                pl_good = pl_good && fsize == 0;
                pl_good = pl_good && cmif_call(psess, 3, &type0, sizeof type0, tls_addr, reply, &out);
                uint32_t foff = 0;
                if (out.size() >= 4) std::memcpy(&foff, out.data(), 4);
                std::printf("ipc pl:u GetSharedMemoryAddressOffset(0): offset=%u ok=%d\n", foff, foff == 8 ? 1 : 0);
                pl_good = pl_good && foff == 8;
            }
            hle_ok = hle_ok && pl_good;
        } else {
            std::printf("ipc TLS guest page commit failed\n");
            hle_ok = false;
        }
        // Load all six console modules from the preloaded ExeFS (uncompressed main + the five plain NSOs), in the console's load
        // order (rtld first), then relocate/link them with the host linker. Bases are the ones the lifter baked into the code.
        struct ModSpec { const char* name; uint64_t base; };
        const ModSpec specs[6] = {
            {"rtld", 0x7700000000ULL}, {"main", 0x7100000000ULL}, {"subsdk0", 0x7600000000ULL},
            {"subsdk1", 0x7640000000ULL}, {"subsdk2", 0x7680000000ULL}, {"sdk", 0x7500000000ULL},
        };
        nxrt::Module* loaded[6] = {};
        bool all_loaded = true;
        for (int i = 0; i < 6; ++i) {
            nxrt::LoadOptions lo;
            lo.name = specs[i].name;
            lo.base = specs[i].base;
            const std::string path = std::string("/exefs/") + specs[i].name;
            std::string err;
            loaded[i] = nxrt::module_load_nso_file(path.c_str(), lo, &err);
            if (loaded[i]) {
                const uint32_t w0 = nxrt::guest::load<uint32_t>(loaded[i]->base());
                std::printf("module load %-8s base=0x%llx size=0x%llx symbols=%zu entry=0x%llx init=%zu text[0]=0x%08x\n",
                            specs[i].name, (unsigned long long)loaded[i]->base(), (unsigned long long)loaded[i]->size(),
                            loaded[i]->symbols().size(), (unsigned long long)loaded[i]->entry(), loaded[i]->init_array().size(), w0);
                all_loaded = all_loaded && loaded[i]->base() == specs[i].base && w0 != 0;
            } else {
                std::printf("module load %-8s FAILED: %s\n", specs[i].name, err.c_str());
                all_loaded = false;
            }
        }
        bool reg_ok = false;
        if (all_loaded) {
            // Register the paged wasm64 build of the lifted main (all 90,551 functions) against the real mapped image.
            const nxrt::RegResult rr = nxrt::nxmodule_register(loaded[1], &nxmod_main, nxmod_main_abi);
            reg_ok = rr.ok() && rr.functions == 90551;
            std::printf("nxmodule main: ok=%d functions=%zu status=%d %s\n", rr.ok() ? 1 : 0, rr.functions,
                        static_cast<int>(rr.status), rr.message.c_str());
        }
        bool lifted_ok = false;
        if (all_loaded) {
            const bool linked = nxrt::module_link_all();
            size_t total_rel = 0, total_unhandled = 0, total_stub = 0, total_hle = 0, total_other = 0, total_weak = 0, total_data = 0;
            bool all_linked = true;
            for (int i = 0; i < 6; ++i) {
                const auto& st = loaded[i]->stats();
                total_rel += st.total; total_unhandled += st.unhandled; total_stub += st.to_stub; total_hle += st.to_hle;
                total_other += st.to_other_module; total_weak += st.to_weak_null; total_data += st.to_host_data;
                all_linked = all_linked && loaded[i]->linked();
                std::printf("module link %-8s linked=%d relocs=%zu (relative=%zu abs64=%zu glob=%zu jump=%zu tls=%zu irel=%zu) own=%zu other=%zu data=%zu hle=%zu weak=%zu stub=%zu unhandled=%zu out_of_range=%zu\n",
                            loaded[i]->name().c_str(), loaded[i]->linked() ? 1 : 0, st.total, st.relative, st.abs64, st.glob_dat,
                            st.jump_slot, st.tls, st.irelative, st.to_own, st.to_other_module, st.to_host_data, st.to_hle,
                            st.to_weak_null, st.to_stub, st.unhandled, st.out_of_range);
            }
            const uint64_t rtld_slot = nxrt::guest::load<uint64_t>(specs[0].base + 0x4198ULL);
            const uint64_t sdk_boot = nxrt::module_find_symbol("nvnBootstrapLoader");
            std::printf("link all: ok=%d modules=6 relocs=%zu hle=%zu other=%zu data=%zu weak=%zu stub=%zu unhandled=%zu rtld.slot[0x4198]=0x%llx nvnBootstrapLoader=0x%llx\n",
                        linked ? 1 : 0, total_rel, total_hle, total_other, total_data, total_weak, total_stub, total_unhandled,
                        (unsigned long long)rtld_slot, (unsigned long long)sdk_boot);
            if (reg_ok && linked) {
                Ctx mc{};
                mc.x[31] = 0x7C00003000ULL;   // inside the reserved stack region
                nxrt::dispatch_call(&mc, 0x7100000020ULL);
                const bool call_ok = mc.fn == 0x7100000020ULL && nxrt::fn_lookup(0x7100000020ULL) != nullptr;
                // Call two compiled lifted main functions that touch guest memory: f_710000eaa0 reads a u64 at x0+32 and returns
                // it in x0; f_7100017f60 increments the u32 at x0+40 in place and leaves it in x8. Proves NX_GUEST_PAGED lifted
                // code reaches the outlined page-table accessors from Chrome.
                const uint64_t gbuf = 0x7C00005000ULL;
                bool load_ok = false, store_ok = false;
                uint64_t loaded = 0;
                uint32_t after = 0;
                if (nxrt::platform::commit(reinterpret_cast<void*>(static_cast<uintptr_t>(gbuf)), 0x1000)) {
                    const uint64_t pattern = 0x1122334455667788ULL;
                    nxrt::guest::store<uint64_t>(gbuf + 32, pattern);
                    Ctx lc{};
                    lc.x[0] = gbuf;
                    nxrt::dispatch_call(&lc, 0x710000eaa0ULL);
                    loaded = lc.x[0];
                    load_ok = loaded == pattern;
                    nxrt::guest::store<uint32_t>(gbuf + 40, 41);
                    Ctx sc{};
                    sc.x[0] = gbuf;
                    nxrt::dispatch_call(&sc, 0x7100017f60ULL);
                    after = nxrt::guest::load<uint32_t>(gbuf + 40);
                    store_ok = after == 42 && sc.x[8] == 42;
                }
                lifted_ok = call_ok && load_ok && store_ok;
                std::printf("lifted main calls: f_7100000020=%d f_710000eaa0 load=0x%llx ok=%d f_7100017f60 store=%u ok=%d\n",
                            call_ok ? 1 : 0, (unsigned long long)loaded, load_ok ? 1 : 0, after, store_ok ? 1 : 0);
            }
            loader_ok = linked && all_linked && rtld_slot == 0x10048ULL && sdk_boot != 0 && reg_ok && lifted_ok;
        }
        nxrt::modules_unload_all();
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
