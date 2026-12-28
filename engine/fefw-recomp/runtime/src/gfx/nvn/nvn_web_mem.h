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
// Guest addresses live in the high regions (alias 0x6000000000+, modules 0x71.., heap 0x78.., stack/kernel 0x7c..); host heap
// pointers can be anywhere below the wasm memory limit (up to 8 GiB with memory64 growth), well below kGuestPtrMin.
constexpr uintptr_t kGuestPtrMin = 0x6000000000ull;
inline bool nvn_is_guest_ptr(uintptr_t v) { return v >= kGuestPtrMin && v < NX_GUEST_PAGE_LIMIT; }
inline void* nvn_host_ptr(const void* p) {
    const uintptr_t v = reinterpret_cast<uintptr_t>(p);
    if (nvn_is_guest_ptr(v)) return nx_guest_host(v);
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
