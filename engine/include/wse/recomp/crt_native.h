// Host versions of a few C runtime functions the game calls very often, installed over the
// translated ones with `Runtime::override_function` (callers in other batches and indirect calls).
//
// Measured on the reference phone (OPPO Reno 11, Mali-G68, Chronotest battle, 2026-12-05):
//   - memcpy/memmove (one MSVC function) took 27% of the render thread. Its non-temporal path
//     holds two `lock or byte ptr [rsp], 0` fences, so the whole function keeps x86 store
//     order: an STLR or a DMB on every 8 bytes copied.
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

// The r9 the x86 memcpy (1.1.5.6 and 1.1.5.8 alike, the emulated CPU has no ERMS) leaves behind.
// Callers must not read it, but the game's `rglFormat` does when a mod's text holds a stray `%s`
// ("8%_shorter" becomes "8% shorter"): it takes r9 as that string. x86: copies of up to 16 bytes and
// copies ending in a 1..7-byte tail leave the image base (`lea r9, [rip - ...]`, readable memory),
// the rest leave 0 (printed as "(null)"); a tail is what remains after aligning the destination
// start (forward copy) or end (overlapping backward copy) to 8 bytes and copying 8-byte words.
inline constexpr std::uint64_t kExeImageBase = 0x140000000ULL;
[[nodiscard]] inline std::uint64_t memcpy_r9(std::uint64_t dst, std::uint64_t src, std::uint64_t n) noexcept {
    if (n <= 16U) return kExeImageBase;
    const bool backward = src < dst && static_cast<std::int64_t>(dst) < static_cast<std::int64_t>(src + n);
    const std::uint64_t head = backward ? ((dst + n) & 7U) : ((0U - dst) & 7U);
    return ((n - head) & 7U) != 0U ? kExeImageBase : 0U;
}

inline void memmove_fn(CpuState* s) {
    const std::uint64_t dst = s->gpr[1];
    const std::uint64_t src = s->gpr[2];
    const std::uint64_t n = s->gpr[8];
    if (n != 0) {
        std::memmove(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst)),
                     reinterpret_cast<const void*>(static_cast<std::uintptr_t>(src)), static_cast<std::size_t>(n));
    }
    s->gpr[9] = memcpy_r9(dst, src, n);
    s->gpr[11] = dst;  // `mov r11, rcx`, as the x86 function
    win64_return(*s, dst);
}

inline void memset_fn(CpuState* s) {
    const std::uint64_t dst = s->gpr[1];
    const std::uint64_t n = s->gpr[8];
    if (n != 0) {
        std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst)), static_cast<int>(s->gpr[2] & 0xFFU),
                    static_cast<std::size_t>(n));
    }
    // The registers the x86 memset leaves (see memcpy_r9 for why): a fill of 8 bytes or more also
    // leaves r9 = 0 and rdx = the byte in all 8 lanes; a shorter one leaves r9 and rdx alone.
    if (n >= 8U) {
        s->gpr[9] = 0;
        s->gpr[2] = (s->gpr[2] & 0xFFU) * 0x0101010101010101ULL;
    }
    s->gpr[1] = dst + n;
    s->gpr[8] = 0;
    s->gpr[11] = dst;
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
