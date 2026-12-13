// Host versions of the world-map ground quad lookup, installed over the translated ones with
// `Runtime::override_function`. On the phone `mbGame::getQuadAtPosition` took ~6% of the game
// thread on the campaign map (simpleperf, symbolized against the PDB).
//
// Exactness: `engine/tests/recomp_test.cpp` ("game_native quad:") maps the exe at its image base on
// an x86-64 Linux host and runs the ORIGINAL bytes of both functions on the real CPU (the in-repo
// interpreter has no SSE, call, imul or idiv) against these, on fake grids laid out at the offsets
// the x86 code reads: the same return bits for every input, the world memory untouched by both.

#pragma once

#include <cstdint>
#include <cstring>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/runtime.h"

#pragma STDC FP_CONTRACT OFF

namespace wse::recomp::game_native {

inline constexpr std::uint64_t kGetQuadAtPositionVa = 0x1400DCE80ULL;
inline constexpr std::uint64_t kQuadContainsVa = 0x1402D5E40ULL;
inline constexpr std::uint64_t kQuadGridSlotVa = 0x140668888ULL;   // the global holding the grid pointer
inline constexpr std::uint64_t kGetMinBoundVa = 0x140258680ULL;    // rglBodyPart::getMinBound: lea rax, [rcx+0x38]
inline constexpr std::uint64_t kGetMaxBoundVa = 0x140258690ULL;    // rglBodyPart::getMaxBound: lea rax, [rcx+0x48]
inline constexpr std::uint32_t kMinQuadAreaBits = 0x3D23D70AU;     // 0.04f, the .rdata minimum area getQuadAtPosition reads

namespace quad_detail {
template <class T>
inline T ld(std::uint64_t a) noexcept {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), sizeof(T));
    return v;
}
inline float min_quad_area() noexcept {
    float f;
    std::memcpy(&f, &kMinQuadAreaBits, 4);
    return f;
}
}  // namespace quad_detail

// rglQuad::contains (VA 0x1402D5E40, ?contains@rglQuad@@QEBA_NAEBVrglVector2@@@Z), a leaf. `quad`:
// int n at +0x128, vertices as rglVector4 (16 bytes) from +0x58. True when n <= 0; false as soon as
// an edge a=v[i], b=v[(i+1)%n] (idiv) has (b.x-a.x)*(p.y-a.y) - (b.y-a.y)*(p.x-a.x) < 0 (comiss,
// ordered: a NaN cross does not fail). p.x/p.y are read once. `rem` receives the last (i+1)%n,
// -1 when the loop never ran.
inline bool quad_contains(std::uint64_t quad, std::uint64_t pos, std::int64_t* rem = nullptr) noexcept {
    using quad_detail::ld;
    const std::int32_t n = ld<std::int32_t>(quad + 0x128);
    std::int64_t r = -1;
    bool inside = true;
    if (n > 0) {
        const float px = ld<float>(pos);
        const float py = ld<float>(pos + 4);
        for (std::int32_t i = 0; i < n; ++i) {
            const std::int32_t j = (i + 1) % n;
            r = j;
            const std::uint64_t a = quad + 0x58 + 16U * static_cast<std::uint32_t>(i);
            const std::uint64_t b = quad + 0x58 + 16U * static_cast<std::uint32_t>(j);
            const float ax = ld<float>(a);
            const float ay = ld<float>(a + 4);
            const float dx = px - ax;
            const float dy = py - ay;
            const float ex = ld<float>(b) - ax;
            const float ey = ld<float>(b + 4) - ay;
            const float c1 = ex * dy;
            const float c2 = ey * dx;
            const float cross = c1 - c2;
            if (0.0F > cross) {
                inside = false;
                break;
            }
        }
    }
    if (rem != nullptr) {
        *rem = r;
    }
    return inside;
}

// GuestFn for rglQuad::contains (rcx = this, rdx = const rglVector2*; returns bool in al). rax as
// the x86 code leaves it: the last idiv remainder times 16 (the vertex offset) with al = result,
// or the incoming rax with al = 1 when n <= 0.
inline void quad_contains_fn(CpuState* s) {
    std::int64_t rem = -1;
    const bool in = quad_contains(s->gpr[1], s->gpr[2], &rem);
    const std::uint64_t hi = rem < 0 ? s->gpr[0] : static_cast<std::uint64_t>(rem) << 4;
    win64_return(*s, (hi & ~0xFFULL) | (in ? 1U : 0U));
}

namespace quad_detail {
// The virtual getMinBound (vtable +0x48) / getMaxBound (+0x50) of a grid entry. Every rglBodyPart
// class in the PDB (quad, sphere, capsule, manifold and composite bodies) inherits the base
// accessors; any other target is called as guest code.
inline std::uint64_t bound(CpuState* s, std::uint64_t obj, std::uint64_t slot, std::uint64_t known,
                           std::uint64_t offset) {
    const std::uint64_t fn = ld<std::uint64_t>(ld<std::uint64_t>(obj) + slot);
    if (fn == known || s == nullptr) {
        return obj + offset;
    }
    return static_cast<Runtime*>(s->hooks->context)->call_guest(*s, fn, {obj});
}
}  // namespace quad_detail

// mbGame::getQuadAtPosition (VA 0x1400DCE80,
// ?getQuadAtPosition@mbGame@@QEAAPEAVrglQuad@@AEBVrglVector2@@PEAV2@@Z): rcx = this (only stored
// in its home slot), rdx = const rglVector2* pos, r8 = rglQuad* hint; returns rglQuad* in rax.
//  1. A hint with area (+0xE0) not below 0.04 that contains pos is returned.
//  2. Otherwise the grid at *0x140668888 (int count[2] +0x08, float origin[2] +0x10, float cell[2]
//     +0x20, row pointers +0x28; a row is an array of 0x38-byte cells starting with a
//     std::vector<rglBodyPart*>) gives the cell: per axis v = (p - origin) / cell; index 0 unless
//     v > 0, else trunc(v) + 1 (cvttss2si; negative -> 0) clamped to count - 1.
//  3. The cell's entries without flags 0x1200100 (+0x14) whose min/max bounds hold pos become
//     candidates (at most 0x2000, in order); the first candidate with +0x10 >= 0, area not below
//     0.04 and containing pos is returned, else null. The x86 code collects them first; one pass
//     gives the same result because the rglBodyPart bound accessors and contains only read (a
//     guest bound function, never seen in the game, would run interleaved with contains here).
// Uses no stack frame: the x86 one (0x10080 bytes, __chkstk) is dead scratch below the caller's rsp.
// `grid_slot` is 0x140668888 in the game (a test passes its own).
inline std::uint64_t get_quad_at_position(CpuState* s, std::uint64_t grid_slot, std::uint64_t pos,
                                          std::uint64_t hint) {
    using quad_detail::ld;
    const float min_area = quad_detail::min_quad_area();
    if (hint != 0 && !(min_area > ld<float>(hint + 0xE0)) && quad_contains(hint, pos)) {
        return hint;
    }
    const std::uint64_t grid = ld<std::uint64_t>(grid_slot);
    const float p[2] = {ld<float>(pos), ld<float>(pos + 4)};
    std::int32_t idx[2] = {0, 0};
    for (int k = 0; k < 2; ++k) {
        const float v = (p[k] - ld<float>(grid + 0x10 + 4U * k)) / ld<float>(grid + 0x20 + 4U * k);
        if (v > 0.0F) {
            const std::int32_t count = ld<std::int32_t>(grid + 0x08 + 4U * k);
            // cvttss2si: out of range gives INT32_MIN (v > 0 here, so only the high end).
            const std::int32_t t = v < 2147483648.0F ? static_cast<std::int32_t>(v) : INT32_MIN;
            const std::int32_t e = static_cast<std::int32_t>(static_cast<std::uint32_t>(t) + 1U);
            idx[k] = e < 0 ? 0 : (e < count ? e : static_cast<std::int32_t>(static_cast<std::uint32_t>(count) - 1U));
        }
    }
    const std::uint64_t row = ld<std::uint64_t>(ld<std::uint64_t>(grid + 0x28) + 8U * static_cast<std::int64_t>(idx[0]));
    const std::uint64_t cell = row + static_cast<std::uint64_t>(static_cast<std::int64_t>(idx[1]) * 0x38);
    auto size = [&] {
        return static_cast<std::uint64_t>(static_cast<std::int64_t>(ld<std::uint64_t>(cell + 8) - ld<std::uint64_t>(cell)) >> 3);
    };
    if (size() == 0) {
        return 0;
    }
    std::uint64_t candidates = 0;
    for (std::uint64_t i = 0; candidates < 0x2000; ) {
        const std::uint64_t e = ld<std::uint64_t>(ld<std::uint64_t>(cell) + 8U * static_cast<std::int64_t>(static_cast<std::int32_t>(i)));
        if ((ld<std::uint32_t>(e + 0x14) & 0x1200100U) == 0) {
            const std::uint64_t mx = quad_detail::bound(s, e, 0x50, game_build::current().get_max_bound, 0x48);
            const std::uint64_t mn = quad_detail::bound(s, e, 0x48, game_build::current().get_min_bound, 0x38);
            if (p[0] >= ld<float>(mn) && p[1] >= ld<float>(mn + 4) && ld<float>(mx) >= p[0] && ld<float>(mx + 4) >= p[1]) {
                ++candidates;
                if (ld<std::int32_t>(e + 0x10) >= 0 && !(min_area > ld<float>(e + 0xE0)) && quad_contains(e, pos)) {
                    return e;
                }
            }
        }
        ++i;
        if (!(i < size())) {
            break;
        }
    }
    return 0;
}

// GuestFn for mbGame::getQuadAtPosition. Also stores rcx in its home slot ([rsp+8] at entry), as
// the x86 prologue does.
inline void get_quad_at_position_fn(CpuState* s) {
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(s->gpr[4] + 8)), &s->gpr[1], 8);
    const std::uint64_t q = get_quad_at_position(s, game_build::current().quad_grid_slot, s->gpr[2], s->gpr[8]);
    win64_return(*s, q);
}

}  // namespace wse::recomp::game_native
