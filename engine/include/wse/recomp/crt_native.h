// Host versions of a few C runtime functions the game calls very often, installed over the
// translated ones with `Runtime::override_function` (callers in other batches and indirect calls).
//
// Measured on the reference phone (OPPO Reno 11, Mali-G68, Chronotest battle, 2026-12-05):
//   - memcpy/memmove (one MSVC function) took 27% of the render thread. It holds two
//     `lock or byte ptr [rsp], 0` fences (0x140495B4A, 0x140495CDA, its non-temporal path), so
//     the whole function keeps x86 store order: an STLR or a DMB on every 8 bytes copied.
//   - floorf took 2% of the game thread. Its rarely taken error call makes it a CpuState-passing
//     function, so every call loaded and stored the whole register file.
// Each does what the x86 function returns, by the Win64 convention (rcx rdx r8 in, rax or xmm0
// out), then returns to the guest caller like an import shim. A copy or fill may write its bytes
// in any order on a weak CPU, as the relaxed translated code of every other function does.

#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/runtime.h"

namespace wse::recomp::crt_native {

inline void memmove_fn(CpuState* s) {
    const std::uint64_t dst = s->gpr[1];
    const std::uint64_t src = s->gpr[2];
    const std::uint64_t n = s->gpr[8];
    if (n != 0) {
        std::memmove(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst)),
                     reinterpret_cast<const void*>(static_cast<std::uintptr_t>(src)), static_cast<std::size_t>(n));
    }
    win64_return(*s, dst);
}

inline void memset_fn(CpuState* s) {
    const std::uint64_t dst = s->gpr[1];
    const std::uint64_t n = s->gpr[8];
    if (n != 0) {
        std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst)), static_cast<int>(s->gpr[2] & 0xFFU),
                    static_cast<std::size_t>(n));
    }
    win64_return(*s, dst);
}

// floorf/ceilf: the result in xmm0's low 32 bits (the rest of xmm0 is undefined after the call).
// Exact for every input; a NaN comes back quiet, as from the x86 function. The x86 function's error
// path for a NaN may also set errno; this one leaves errno alone.
inline void floorf_fn(CpuState* s) {
    float v = 0;
    std::memcpy(&v, s->xmm[0], 4);
    v = std::floor(v);
    std::memcpy(s->xmm[0], &v, 4);
    Runtime::return_from_import(*s);
}

inline void ceilf_fn(CpuState* s) {
    float v = 0;
    std::memcpy(&v, s->xmm[0], 4);
    v = std::ceil(v);
    std::memcpy(s->xmm[0], &v, 4);
    Runtime::return_from_import(*s);
}

}  // namespace wse::recomp::crt_native
