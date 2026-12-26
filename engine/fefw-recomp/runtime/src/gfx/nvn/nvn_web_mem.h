// SPDX-License-Identifier: GPL-3.0-or-later
// Guest pointer <-> host pointer helper for the NVN front end on the paged wasm backend (NX_GUEST_PAGED).
// Native builds identity-map guest memory, so every pointer is passed straight through. On wasm the guest window
// [NX_GUEST_PAGE_BASE, NX_GUEST_PAGE_LIMIT) is translated through the 64 KiB chunk page table; pointers outside that
// window (host heap objects, native-window stand-ins, null) are already host pointers and stay unchanged.
#pragma once
#include <cstdint>

#if defined(NX_GUEST_PAGED)
#include <nxrecomp/ctx.h>
namespace nxrt::nvn {
inline void* nvn_host_ptr(const void* p) {
    const uintptr_t v = reinterpret_cast<uintptr_t>(p);
    if (v >= NX_GUEST_PAGE_BASE && v < NX_GUEST_PAGE_LIMIT) return nx_guest_host(v);
    return const_cast<void*>(p);
}
inline uint8_t* nvn_host_ptr(uint64_t a) {
    return static_cast<uint8_t*>(nvn_host_ptr(reinterpret_cast<const void*>(static_cast<uintptr_t>(a))));
}
}  // namespace nxrt::nvn
#else
namespace nxrt::nvn {
inline void* nvn_host_ptr(const void* p) { return const_cast<void*>(p); }
inline uint8_t* nvn_host_ptr(uint64_t a) { return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(a)); }
}  // namespace nxrt::nvn
#endif
