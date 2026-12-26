// SPDX-License-Identifier: GPL-3.0-or-later
// WebAssembly/Emscripten backend of nxrt/platform.h host services (C1 step for the Chrome port).
//
// Implemented with Emscripten pthreads, clock_gettime/nanosleep and the Emscripten virtual filesystem (MEMFS/IDBFS).
// Deliberate limits at this stage:
//   * reserve/commit/protect are emulated over aligned heap allocations with a software page table: there is no OS page
//     protection in WebAssembly. reserve_fixed and Section views (guest heap aliasing / MapMemory) are not implemented
//     yet; the guest memory subsystem replacement (translated arena / copy-on-alias) belongs to the next C1 step.
//   * named mutexes coordinate threads in one page instance only (no cross-tab/cross-process host object yet).
//   * dlsym-style library loading is unavailable; open_url is a placeholder until the page-level bridge exists.
#include <emscripten.h>

#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "nxrt/platform.h"

EM_JS(int, nx_web_hardware_concurrency, (), {
    return (typeof navigator !== 'undefined' && navigator.hardwareConcurrency) ? navigator.hardwareConcurrency : 1;
});

EM_JS(int, nx_web_random_bytes, (unsigned char* dst, int n), {
    if (typeof crypto === 'undefined' || !crypto.getRandomValues) return 0;
    // Under memory64 pointers arrive as BigInt; normalize to a Number linear-memory offset.
    const base = Number(dst);
    // crypto.getRandomValues rejects views over SharedArrayBuffer; fill a temporary ArrayBuffer view and copy in.
    let off = 0;
    while (off < n) {
        const len = Math.min(65536, n - off);
        const tmp = new Uint8Array(len);
        crypto.getRandomValues(tmp);
        HEAPU8.set(tmp, base + off);
        off += len;
    }
    return 1;
});

EM_JS(double, nx_web_device_memory_gb, (), {
    return (typeof navigator !== 'undefined' && navigator.deviceMemory) ? navigator.deviceMemory : 0;
});

EM_JS(int, nx_web_open_url, (const char* url), {
    try {
        if (typeof window === 'undefined' || !url) return 0;
        const href = UTF8ToString(Number(url));
        window.open(href, '_blank', 'noopener');
        return 1;
    } catch (e) { return 0; }
});

namespace nxrt::platform {

// --- memory (software emulation; see header limits) -------------------------------------------------------------

namespace {

struct MemRegion {
    uintptr_t base = 0;
    std::size_t size = 0;
    uint32_t prot = PROT_NONE;
    bool committed = false;
};

std::mutex g_mem_mu;
std::vector<MemRegion> g_mem_regions;

MemRegion* find_region_locked(uintptr_t addr) {
    for (auto& r : g_mem_regions)
        if (addr >= r.base && addr < r.base + r.size) return &r;
    return nullptr;
}

}  // namespace

std::size_t page_size() {
    // The guest runtime uses 4 KiB guest pages; WebAssembly's own 64 KiB pages are an implementation detail of the arena.
    return 4096;
}

void* reserve(std::size_t bytes) {
    if (bytes == 0) return nullptr;
    const std::size_t page = page_size();
    const std::size_t rounded = (bytes + page - 1) & ~(page - 1);
    void* p = nullptr;
    if (posix_memalign(&p, page, rounded) != 0 || !p) return nullptr;
    std::memset(p, 0, rounded);
    std::lock_guard<std::mutex> lk(g_mem_mu);
    g_mem_regions.push_back(MemRegion{reinterpret_cast<uintptr_t>(p), rounded, PROT_NONE, false});
    return p;
}

bool commit(void* p, std::size_t bytes) {
    if (!p) return false;
    std::lock_guard<std::mutex> lk(g_mem_mu);
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    for (auto& r : g_mem_regions)
        if (a >= r.base && a < r.base + r.size) {
            r.committed = true;
            r.prot = PROT_READ | PROT_WRITE;
            return true;
        }
    return true;   // untracked host memory is always writable in wasm
}

bool decommit(void* p, std::size_t bytes) {
    if (!p) return false;
    std::memset(p, 0, bytes);
    std::lock_guard<std::mutex> lk(g_mem_mu);
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    for (auto& r : g_mem_regions)
        if (a >= r.base && a < r.base + r.size) {
            r.committed = false;
            r.prot = PROT_NONE;
            break;
        }
    return true;
}

void release(void* p, std::size_t bytes) {
    (void)bytes;
    if (!p) return;
    {
        std::lock_guard<std::mutex> lk(g_mem_mu);
        const uintptr_t a = reinterpret_cast<uintptr_t>(p);
        g_mem_regions.erase(
            std::remove_if(g_mem_regions.begin(), g_mem_regions.end(), [a](const MemRegion& r) { return r.base == a; }),
            g_mem_regions.end());
    }
    std::free(p);
}

bool protect(void* p, std::size_t bytes, uint32_t prot) {
    (void)bytes;
    if (!p) return false;
    std::lock_guard<std::mutex> lk(g_mem_mu);
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    for (auto& r : g_mem_regions)
        if (a >= r.base && a < r.base + r.size) {
            r.prot = prot;
            r.committed = (prot & PROT_READ) != 0;
            break;
        }
    return true;   // access is not enforced in wasm; tracked for page_query
}

uint32_t page_protect(uint64_t addr) {
    std::lock_guard<std::mutex> lk(g_mem_mu);
    const MemRegion* r = find_region_locked(static_cast<uintptr_t>(addr));
    if (!r) return 0;
    return r->prot;
}

bool page_query(uint64_t addr, PageState* state, PageProtect* protect_out, uint64_t* region_base, uint64_t* region_size) {
    if (!state || !protect_out || !region_base || !region_size) return false;
    std::lock_guard<std::mutex> lk(g_mem_mu);
    const MemRegion* r = find_region_locked(static_cast<uintptr_t>(addr));
    if (!r) {
        *state = PageState::Free;
        *protect_out = PageProtect::NoAccess;
        *region_base = 0;
        *region_size = 0;
        return false;
    }
    *state = r->committed ? PageState::Commit : PageState::Reserve;
    if (r->prot & PROT_WRITE) *protect_out = PageProtect::ReadWrite;
    else if (r->prot & PROT_READ) *protect_out = PageProtect::ReadOnly;
    else *protect_out = PageProtect::NoAccess;
    *region_base = r->base;
    *region_size = r->size;
    return true;
}

bool page_fault_handler_install(PageFaultHandler) {
    return false;   // WebAssembly traps cannot be intercepted to make a page accessible
}

void page_fault_handler_remove() {}

// --- threads -------------------------------------------------------------------------------------------------------

namespace {

thread_local uint32_t t_thread_id = 0;
std::atomic<uint32_t> g_next_thread_id{1};

uint32_t ensure_thread_id() {
    if (t_thread_id == 0) t_thread_id = g_next_thread_id.fetch_add(1, std::memory_order_relaxed);
    return t_thread_id;
}

}  // namespace

struct Thread {
    pthread_t thread{};
    uint32_t id = 0;
    ThreadFn fn = nullptr;
    void* arg = nullptr;
};

namespace {

void* thread_trampoline(void* p) {
    auto* t = static_cast<Thread*>(p);
    t->id = ensure_thread_id();
    t->fn(t->arg);
    return nullptr;
}

}  // namespace

Thread* thread_start(const char* name, ThreadFn fn, void* arg, std::size_t stack_bytes) {
    (void)name;
    if (!fn) return nullptr;
    auto* t = new Thread;
    t->fn = fn;
    t->arg = arg;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    // Emscripten pthread stacks are sized by the link's -sSTACK_SIZE; custom stack sizes are not required for the
    // host-services selftest. Ignore stack_bytes rather than failing the thread.
    (void)stack_bytes;
    const int rc = pthread_create(&t->thread, &attr, &thread_trampoline, t);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        delete t;
        return nullptr;
    }
    return t;
}

void thread_join(Thread* t) {
    if (!t) return;
    pthread_join(t->thread, nullptr);
    delete t;
}

void thread_detach(Thread* t) {
    if (!t) return;
    pthread_detach(t->thread);
    delete t;
}

uint32_t thread_id() { return ensure_thread_id(); }

Thread* thread_self() {
    static thread_local Thread self;
    self.thread = pthread_self();
    self.id = ensure_thread_id();
    self.fn = nullptr;
    self.arg = nullptr;
    return &self;
}

uint64_t thread_cpu_time(Thread*) { return 0; }

Thread* thread_current_handle() { return thread_self(); }

void* thread_native_handle(Thread* t) {
    return t ? reinterpret_cast<void*>(t->thread) : nullptr;
}

void yield_cpu() { std::this_thread::yield(); }

bool ensure_main_stack_limit(std::size_t, std::size_t* actual) {
    if (actual) *actual = 0;
    return false;   // WebAssembly stacks are fixed by the module/link settings
}

void install_signal_stack() {}

// --- synchronisation -----------------------------------------------------------------------------------------------

struct Mutex {
    pthread_mutex_t m{};
};
struct Cond {
    pthread_cond_t c{};
};

Mutex* mutex_create() {
    auto* m = new Mutex;
    pthread_mutex_init(&m->m, nullptr);
    return m;
}
void mutex_destroy(Mutex* m) {
    if (!m) return;
    pthread_mutex_destroy(&m->m);
    delete m;
}
void mutex_lock(Mutex* m) { pthread_mutex_lock(&m->m); }
void mutex_unlock(Mutex* m) { pthread_mutex_unlock(&m->m); }
bool mutex_trylock(Mutex* m) { return pthread_mutex_trylock(&m->m) == 0; }

Cond* cond_create() {
    auto* c = new Cond;
    pthread_cond_init(&c->c, nullptr);
    return c;
}
void cond_destroy(Cond* c) {
    if (!c) return;
    pthread_cond_destroy(&c->c);
    delete c;
}
void cond_wait(Cond* c, Mutex* m) { pthread_cond_wait(&c->c, &m->m); }
bool cond_wait_ms(Cond* c, Mutex* m, uint32_t ms) {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += static_cast<time_t>(ms / 1000);
    ts.tv_nsec += static_cast<long>(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(&c->c, &m->m, &ts) == 0;
}
void cond_signal(Cond* c) { pthread_cond_signal(&c->c); }
void cond_broadcast(Cond* c) { pthread_cond_broadcast(&c->c); }

// --- time ----------------------------------------------------------------------------------------------------------

uint64_t clock_hz() { return 1000000000ull; }
uint64_t clock_ticks() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}
int64_t now_ns() { return static_cast<int64_t>(clock_ticks()); }
uint64_t tick_count_ms() { return clock_ticks() / 1000000ull; }
void sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    timespec ts;
    ts.tv_sec = static_cast<time_t>(ns / 1000000000ll);
    ts.tv_nsec = static_cast<long>(ns % 1000000000ll);
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

// --- files (Emscripten VFS over POSIX calls) -----------------------------------------------------------------------

struct File {
    int fd = -1;
};

File* file_open(const char* path_utf8, bool write) {
    if (!path_utf8) return nullptr;
    const int fd = write ? ::open(path_utf8, O_WRONLY | O_CREAT | O_TRUNC, 0644) : ::open(path_utf8, O_RDONLY);
    if (fd < 0) return nullptr;
    auto* f = new File;
    f->fd = fd;
    return f;
}
void file_close(File* f) {
    if (!f) return;
    if (f->fd >= 0) ::close(f->fd);
    delete f;
}
std::size_t file_read(File* f, void* buf, std::size_t bytes) {
    if (!f || f->fd < 0 || (!buf && bytes)) return 0;
    auto* p = static_cast<unsigned char*>(buf);
    std::size_t at = 0;
    while (at < bytes) {
        const ssize_t got = ::read(f->fd, p + at, bytes - at);
        if (got < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (got == 0) break;
        at += static_cast<std::size_t>(got);
    }
    return at;
}
std::size_t file_write(File* f, const void* buf, std::size_t bytes) {
    if (!f || f->fd < 0 || (!buf && bytes)) return 0;
    const auto* p = static_cast<const unsigned char*>(buf);
    std::size_t at = 0;
    while (at < bytes) {
        const ssize_t put = ::write(f->fd, p + at, bytes - at);
        if (put < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (put == 0) break;
        at += static_cast<std::size_t>(put);
    }
    return at;
}
bool file_seek(File* f, int64_t offset) {
    return f && f->fd >= 0 && ::lseek(f->fd, static_cast<off_t>(offset), SEEK_SET) >= 0;
}
int64_t file_size(File* f) {
    if (!f || f->fd < 0) return -1;
    struct stat st{};
    if (::fstat(f->fd, &st) != 0) return -1;
    return static_cast<int64_t>(st.st_size);
}
bool file_exists(const char* path_utf8) {
    if (!path_utf8) return false;
    struct stat st{};
    return ::stat(path_utf8, &st) == 0;
}
bool file_mkdirs(const char* path_utf8) {
    if (!path_utf8 || !*path_utf8) return false;
    std::string path(path_utf8);
    std::string cur;
    std::size_t i = 0;
    if (path[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= path.size()) {
        const std::size_t slash = path.find('/', i);
        const std::string part = path.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
        if (!part.empty()) {
            if (cur.empty() || cur.back() != '/') cur.push_back('/');
            cur += part;
            if (::mkdir(cur.c_str(), 0777) != 0 && errno != EEXIST) return false;
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    struct stat st{};
    return ::stat(cur.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
bool file_read_at(File* f, int64_t offset, void* buf, std::size_t bytes, std::size_t* done) {
    if (done) *done = 0;
    if (!f || f->fd < 0 || offset < 0) return false;
    auto* p = static_cast<unsigned char*>(buf);
    std::size_t at = 0;
    while (at < bytes) {
        const ssize_t got = ::pread(f->fd, p + at, bytes - at, static_cast<off_t>(offset + static_cast<int64_t>(at)));
        if (got < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (got == 0) break;
        at += static_cast<std::size_t>(got);
    }
    if (done) *done = at;
    return true;
}
bool file_write_at(File* f, int64_t offset, const void* buf, std::size_t bytes) {
    if (!f || f->fd < 0 || offset < 0) return false;
    const auto* p = static_cast<const unsigned char*>(buf);
    std::size_t at = 0;
    while (at < bytes) {
        const ssize_t put = ::pwrite(f->fd, p + at, bytes - at, static_cast<off_t>(offset + static_cast<int64_t>(at)));
        if (put < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (put == 0) return false;
        at += static_cast<std::size_t>(put);
    }
    return true;
}
bool file_truncate(File* f, int64_t size) {
    return f && f->fd >= 0 && size >= 0 && ::ftruncate(f->fd, static_cast<off_t>(size)) == 0;
}
bool file_flush(File* f) {
    if (!f || f->fd < 0) return false;
    if (::fsync(f->fd) == 0) return true;
    // MEMFS has no backing device; fsync reports EINVAL/ENOSYS there. Treat it as flushed for the virtual filesystem.
    return errno == EINVAL || errno == ENOSYS || errno == ENOTSUP;
}
File* file_open_update(const char* path_utf8) {
    if (!path_utf8) return nullptr;
    const int fd = ::open(path_utf8, O_RDWR);
    if (fd < 0) return nullptr;
    auto* f = new File;
    f->fd = fd;
    return f;
}
File* file_create_new(const char* path_utf8) {
    if (!path_utf8) return nullptr;
    const int fd = ::open(path_utf8, O_RDWR | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return nullptr;
    auto* f = new File;
    f->fd = fd;
    return f;
}
bool file_sync(const char* path_utf8) {
    if (!path_utf8) return false;
    const int fd = ::open(path_utf8, O_RDONLY);
    if (fd < 0) return false;
    const int rc = ::fsync(fd);
    const int err = errno;
    ::close(fd);
    if (rc == 0) return true;
    return err == EINVAL || err == ENOSYS || err == ENOTSUP;
}
bool file_rename(const char* from_utf8, const char* to_utf8, bool replace) {
    if (!from_utf8 || !to_utf8) return false;
    if (!replace && file_exists(to_utf8)) return false;
    return ::rename(from_utf8, to_utf8) == 0;
}
bool file_times(const char* path_utf8, FileTimes* out) {
    if (!out) return false;
    *out = FileTimes{};
    if (!path_utf8) return false;
    struct stat st{};
    if (::stat(path_utf8, &st) != 0) return false;
    out->created = 0;
    out->modified = static_cast<int64_t>(st.st_mtime);
    out->accessed = static_cast<int64_t>(st.st_atime);
    return true;
}
std::string host_path(const char* path_utf8) { return path_utf8 ? std::string(path_utf8) : std::string(); }

// --- named mutex (single page instance; cross-tab host object comes later) -----------------------------------------

namespace {

struct NamedState {
    bool locked = false;
    void* owner = nullptr;
    int handles = 0;
};
struct NamedHandle {
    std::string name;
};

std::mutex g_named_mu;
std::condition_variable g_named_cv;
std::unordered_map<std::string, NamedState> g_named;

}  // namespace

void* named_mutex_create(const char* name, bool* already_exists) {
    if (!name) return nullptr;
    std::lock_guard<std::mutex> lk(g_named_mu);
    NamedState& s = g_named[name];
    const bool existed = s.locked;
    s.handles++;
    if (already_exists) *already_exists = existed;
    auto* h = new NamedHandle;
    h->name = name;
    return h;
}
bool named_mutex_lock(void* handle) {
    auto* h = static_cast<NamedHandle*>(handle);
    if (!h) return false;
    std::unique_lock<std::mutex> lk(g_named_mu);
    NamedState& s = g_named[h->name];
    if (s.locked && s.owner == handle) return true;
    g_named_cv.wait(lk, [&] { return !s.locked; });
    s.locked = true;
    s.owner = handle;
    return true;
}
void named_mutex_unlock(void* handle) {
    auto* h = static_cast<NamedHandle*>(handle);
    if (!h) return;
    std::lock_guard<std::mutex> lk(g_named_mu);
    auto it = g_named.find(h->name);
    if (it != g_named.end() && it->second.owner == handle) {
        it->second.locked = false;
        it->second.owner = nullptr;
        g_named_cv.notify_all();
    }
}
void named_mutex_destroy(void* handle) {
    auto* h = static_cast<NamedHandle*>(handle);
    if (!h) return;
    {
        std::lock_guard<std::mutex> lk(g_named_mu);
        auto it = g_named.find(h->name);
        if (it != g_named.end()) {
            auto& s = it->second;
            if (s.owner == handle) {
                s.locked = false;
                s.owner = nullptr;
                g_named_cv.notify_all();
            }
            if (--s.handles <= 0) g_named.erase(it);
        }
    }
    delete h;
}

// --- sections and fixed reservations (unsupported in wasm; guest memory replacement pending) -------------------------

struct Section {
    uint64_t size = 0;
};

Section* section_create(uint64_t size) {
    (void)size;
    return nullptr;
}
uint64_t section_map_view(Section*, uint64_t, uint64_t, uint64_t, bool) { return 0; }
bool section_unmap_view(uint64_t, uint64_t) { return false; }
void section_destroy(Section* s) { delete s; }
bool section_protect(uint64_t, uint64_t, bool) { return false; }
void* reserve_fixed(void*, std::size_t) { return nullptr; }
bool release_fixed(void*, std::size_t) { return false; }

// --- write-watch rwlock -----------------------------------------------------------------------------------------------

struct RWLock {
    pthread_rwlock_t lock{};
};
RWLock* rwlock_create() {
    auto* lk = new RWLock;
    pthread_rwlock_init(&lk->lock, nullptr);
    return lk;
}
void rwlock_destroy(RWLock* lk) {
    if (!lk) return;
    pthread_rwlock_destroy(&lk->lock);
    delete lk;
}
void rwlock_lock_shared(RWLock* lk) { pthread_rwlock_rdlock(&lk->lock); }
void rwlock_unlock_shared(RWLock* lk) { pthread_rwlock_unlock(&lk->lock); }
void rwlock_lock_exclusive(RWLock* lk) { pthread_rwlock_wrlock(&lk->lock); }
void rwlock_unlock_exclusive(RWLock* lk) { pthread_rwlock_unlock(&lk->lock); }

// --- process identity, libraries, random, topology --------------------------------------------------------------------

uintptr_t module_base() { return reinterpret_cast<uintptr_t>(&module_base); }
[[noreturn]] void process_exit(int code) {
    emscripten_force_exit(code);
    __builtin_unreachable();
}
uint32_t process_id() { return 1; }
bool open_url(const char* url_utf8) { return url_utf8 && *url_utf8 && nx_web_open_url(url_utf8) != 0; }
bool process_alive(uint32_t pid) { return pid == 1; }
void* library_open(const char*) { return nullptr; }
void* library_symbol(void*, const char*) { return nullptr; }
void library_close(void*) {}
bool library_file_name(const char* stem, const char* file_name, int* version) {
    if (version) *version = 0;
    if (!stem || !file_name) return false;
    const std::string prefix = std::string("lib") + stem + ".so";
    const std::string name(file_name);
    if (name.size() < prefix.size() || name.compare(0, prefix.size(), prefix) != 0) return false;
    if (name.size() == prefix.size()) return true;
    if (name[prefix.size()] != '.') return false;
    const std::string mid = name.substr(prefix.size() + 1);
    if (mid.empty()) return false;
    int v = 0;
    for (char c : mid) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    if (version) *version = v;
    return true;
}
std::string module_path() { return "/emblemweave.wasm"; }
bool random_bytes(void* buf, std::size_t bytes) {
    if (!buf && bytes) return false;
    if (bytes == 0) return true;
    return nx_web_random_bytes(static_cast<unsigned char*>(buf), static_cast<int>(bytes)) != 0;
}
std::string smbios_string(const char*, const char*) { return {}; }
int physical_core_count() {
    const int n = nx_web_hardware_concurrency();
    return n > 0 ? n : 1;
}

// The runtime's Windows-style priority/affinity controls have no browser analogue; return best-effort answers.
void thread_disable_boost(Thread*) {}
bool thread_set_affinity(Thread* t, uint64_t mask) { return t && mask != 0; }
bool thread_set_ideal_processor(Thread*, int) { return false; }
bool thread_set_priority(Thread* t, ThreadPriority) { return t != nullptr; }
int thread_current_processor() { return 0; }
bool process_get_affinity_mask(uint64_t* proc_mask, uint64_t* sys_mask) {
    if (proc_mask) *proc_mask = 1;
    if (sys_mask) *sys_mask = 1;
    return true;
}
bool process_set_priority_class(int) { return false; }

void process_thread_ids(std::vector<uint32_t>* out) {
    if (!out) return;
    out->clear();
    out->push_back(thread_id());
}
int host_thread_ideal_processor(uint32_t id) { return id == thread_id() ? 0 : -1; }
int host_thread_priority(uint32_t) { return 0; }
bool host_thread_set_affinity(uint32_t, uint64_t) { return false; }
bool host_thread_set_ideal_processor(uint32_t, int) { return false; }
bool host_thread_set_priority(uint32_t, int) { return false; }
uint64_t physical_core_mask(int processor) {
    return processor >= 0 && processor < 64 ? (uint64_t{1} << processor) : 0;
}
bool host_snapshot(HostSnapshot* out) {
    if (!out) return false;
    out->threads.clear();
    out->processes.clear();
    HostSnapshot::Thread t;
    t.id = thread_id();
    t.ready = true;
    t.switches = 0;
    t.cpu_100ns = 0;
    out->threads.push_back(t);
    HostSnapshot::Proc p;
    p.id = 2;
    p.cpu_100ns = 0;
    out->processes.push_back(p);
    return true;
}
bool process_name(uint32_t pid, std::string* name) {
    if (name) name->clear();
    if (pid != 1) return false;
    if (name) *name = "emblemweave";
    return true;
}
bool host_memory_info(HostMemoryInfo* out) {
    if (!out) return false;
    *out = HostMemoryInfo{};
    const double gb = nx_web_device_memory_gb();
    if (gb > 0) {
        out->total_bytes = static_cast<uint64_t>(gb * 1073741824.0);
        out->available_bytes = out->total_bytes / 2;
        return true;
    }
    return false;
}
bool host_power_info(HostPowerInfo* out) {
    if (out) *out = HostPowerInfo{};
    return false;
}

}  // namespace nxrt::platform
