// C0 memory probe: with wasm pthreads + growable memory, allocate and touch chunks
// on a worker thread up to ?mb=<n> (default 256) and report success / first failure.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#ifdef __EMSCRIPTEN_PTHREADS__
#include <atomic>
#endif

static size_t target_mb() {
#ifdef __EMSCRIPTEN__
    const char* s = emscripten_run_script_string("new URLSearchParams(location.search).get('mb') || '256'");
    long v = s ? std::atol(s) : 256;
    return v > 0 ? (size_t)v : 256;
#else
    return 256;
#endif
}

int main() {
    const size_t target = target_mb();
    std::printf("memory probe: pointer_bits=%zu target=%zu MiB\n", sizeof(void*) * 8, target);
    int rc = 0;
    auto work = [&] {
        static constexpr size_t kChunk = 64u << 20;
        std::vector<void*> blocks;
        size_t done = 0;
        while (done < target) {
            const size_t want = target - done < kChunk / (1u << 20) ? (target - done) << 20 : kChunk;
            void* p = std::malloc(want);
            if (!p) {
                std::printf("allocation stopped at %zu MiB (malloc returned null for %zu bytes)\n", done, want);
                rc = 1;
                break;
            }
            std::memset(p, 0x5A, want);
            blocks.push_back(p);
            done += want >> 20;
            std::printf("  touched %zu / %zu MiB (blocks=%zu)\n", done, target, blocks.size());
        }
        for (void* p : blocks) std::free(p);
    };
#ifdef __EMSCRIPTEN_PTHREADS__
    std::thread t(work);
    t.join();
#else
    work();
#endif
    std::printf(rc ? "MEMORY PROBE: FAIL\n" : "MEMORY PROBE: PASS\n");
    std::fflush(stdout);
    return rc;
}
