// SPDX-License-Identifier: GPL-3.0-or-later
// Guest-memory access for runtime code (HLE handlers, services, loader).
//
// Native builds and native targets identity-map guest addresses, so these wrappers are plain pointer casts/memcpy.
// WebAssembly builds use the page-table / translated accessors from <nxrecomp/ctx.h> (NX_GUEST_PAGED /
// NX_GUEST_TRANSLATED) instead of casting guest addresses to host pointers. A guest address must never be
// dereferenced directly in runtime code; go through nxrt::guest::host/read/write/load/store/cstr.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include <nxrecomp/ctx.h>

namespace nxrt::guest {

inline void *host(uint64_t addr) { return nx_guest_host(addr); }

inline void read(uint64_t addr, void *dst, std::size_t bytes) { nx_guest_read(addr, dst, bytes); }
inline void write(uint64_t addr, const void *src, std::size_t bytes) { nx_guest_write(addr, src, bytes); }

template <typename T>
inline T load(uint64_t addr) {
    T v;
    nx_guest_read(addr, &v, sizeof(T));
    return v;
}

template <typename T>
inline void store(uint64_t addr, T v) { nx_guest_write(addr, &v, sizeof(T)); }

// Bounded NUL-terminated string read from guest memory.
inline std::string cstr(uint64_t addr, std::size_t maxlen) {
    std::string out;
    out.reserve(maxlen < 64 ? maxlen : 64);
    char buf[256];
    std::size_t off = 0;
    while (off < maxlen) {
        const std::size_t n = (maxlen - off) < sizeof buf ? (maxlen - off) : sizeof buf;
        nx_guest_read(addr + off, buf, n);
        for (std::size_t i = 0; i < n; ++i) {
            if (buf[i] == '\0') return out;
            out.push_back(buf[i]);
        }
        off += n;
    }
    return out;
}

}  // namespace nxrt::guest
