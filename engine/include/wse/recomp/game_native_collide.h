// Host versions of the quad/capsule contact test, installed over the translated ones with
// `Runtime::override_function`. On the phone `rglCheckQuadCapsuleIntersection` took ~1% and
// `rglGetShortestSegmentBetweenLines` ~0.5% of the game thread on the world map (simpleperf,
// symbolized against the PDB).
//
// Stack: these x86 functions read stack slots they never wrote (the w float of some vectors,
// copied into their outputs and into the contact record) and write their whole frames below rsp,
// where later code can read them the same way. So the host versions write every byte the x86 code
// writes, frames, register saves and return addresses included, and read the leftovers at the same
// addresses: the memory after a call is the memory after the x86 call, byte for byte.
// One exception: `capsules_far_apart` leaves the frame of a skipped calculation unwritten.
// Volatile registers (rax, rcx, rdx, r8-r11, xmm0-5) are not reproduced: both functions return
// void and a Win64 caller never reads them after the call.
//
// Float maths follows the x86 operation order one scalar SSE operation at a time (no fused
// multiply-add, no reassociation; the destination operand first). A NaN result takes the SSE rule
// (the first NaN operand, quieted, else the default NaN 0xFFC00000), as an ARM CPU would differ.
// Comparisons follow the comiss/ucomiss branch taken, an unordered compare included.
//
// Exactness: `engine/tests/game_native_collide_test.inc` maps the exe on an x86-64 Linux host and
// runs the ORIGINAL bytes on the real CPU (the in-repo interpreter has no SSE and no call) on a
// stack of random bytes, then these on the same memory: the whole arena (stack, quad, capsule,
// contact records, count) must match byte for byte.

#pragma once

#include <cstdint>
#include <cstring>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/runtime.h"

#pragma STDC FP_CONTRACT OFF

namespace wse::recomp::game_native {

inline constexpr std::uint64_t kShortestSegmentVa = 0x14025E9A0ULL;   // ?rglGetShortestSegmentBetweenLines@@YAXAEBVrglVector4@@000AEAV1@1@Z
inline constexpr std::uint64_t kQuadCapsuleVa = 0x14025F710ULL;       // ?rglCheckQuadCapsuleIntersection@@YAXPEBVrglQuad@@PEBVrglCapsule@@HPEAUrglIntersectionPoint@@AEAH@Z
inline constexpr std::uint64_t kOrthonormalizeVa = 0x1402B6720ULL;    // ?orthonormalize@rglTransform@@QEAAXXZ
inline constexpr std::uint64_t kVec4NormalizeVa = 0x1403197D0ULL;     // ?normalize@rglVector4@@QEAAMXZ
// Return addresses the inner calls push (the x86 frames are reproduced).
inline constexpr std::uint64_t kRetQuadCapsuleToSegment = 0x14025FA9DULL;
inline constexpr std::uint64_t kRetSegmentToOrthonormalize = 0x14025EBBCULL;
inline constexpr std::uint64_t kRetOrthonormalizeToNormalize1 = 0x1402B6740ULL;
inline constexpr std::uint64_t kRetOrthonormalizeToNormalize2 = 0x1402B67B7ULL;
// .rdata constants the x86 code reads (bits).
inline constexpr std::uint32_t kParallelEpsBits = 0x358637BDU;   // 1e-6f: below it the lines count as parallel
inline constexpr std::uint32_t kNormalizeMinBits = 0x2EDBE6FFU;  // 1e-10f: shortest length that is normalized
inline constexpr std::uint32_t kOneBits = 0x3F800000U;
inline constexpr std::uint32_t kHalfBits = 0x3F000000U;

namespace collide_detail {

inline std::uint32_t bits(float f) noexcept {
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
inline float fb(std::uint32_t u) noexcept {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}
inline bool is_nan(float f) noexcept { return (bits(f) & 0x7FFFFFFFU) > 0x7F800000U; }
inline float nan_of(float a, float b) noexcept {
    if (is_nan(a)) return fb(bits(a) | 0x00400000U);
    if (is_nan(b)) return fb(bits(b) | 0x00400000U);
    return fb(0xFFC00000U);
}
// addss/subss/mulss/divss with `a` the destination operand.
inline float add(float a, float b) noexcept {
    const float r = a + b;
    return is_nan(r) ? nan_of(a, b) : r;
}
inline float sub(float a, float b) noexcept {
    const float r = a - b;
    return is_nan(r) ? nan_of(a, b) : r;
}
inline float mul(float a, float b) noexcept {
    const float r = a * b;
    return is_nan(r) ? nan_of(a, b) : r;
}
inline float div(float a, float b) noexcept {
    const float r = a / b;
    return is_nan(r) ? nan_of(a, b) : r;
}
inline float sqrt_ss(float a) noexcept {
    const float r = __builtin_sqrtf(a);  // sqrtss / fsqrt
    return is_nan(r) ? (is_nan(a) ? fb(bits(a) | 0x00400000U) : fb(0xFFC00000U)) : r;
}
inline float neg(float a) noexcept { return fb(bits(a) ^ 0x80000000U); }  // xorps with the sign mask

template <class T>
inline T ld(std::uint64_t a) noexcept {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), sizeof(T));
    return v;
}
template <class T>
inline void st(std::uint64_t a, T v) noexcept {
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, sizeof(T));
}
inline float ldf(std::uint64_t a) noexcept { return ld<float>(a); }
inline void stf(std::uint64_t a, float v) noexcept { st<std::uint32_t>(a, bits(v)); }
inline void cp4(std::uint64_t dst, std::uint64_t src) noexcept { st<std::uint32_t>(dst, ld<std::uint32_t>(src)); }
inline void cp16(std::uint64_t dst, std::uint64_t src) noexcept {  // movaps/movups load then store
    std::uint8_t t[16];
    std::memcpy(t, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(src)), 16);
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst)), t, 16);
}
inline void st16(std::uint64_t dst, const std::uint8_t* p) noexcept {
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst)), p, 16);
}
inline void movl_copy16(std::uint64_t dst, std::uint64_t src) noexcept {  // four movl pairs, in order
    for (int k = 0; k < 16; k += 4) cp4(dst + k, src + k);
}
// The saved image of an xmm register whose upper lanes are zero.
inline void st_lane0(std::uint64_t dst, float v) noexcept {
    const std::uint32_t w[4] = {bits(v), 0, 0, 0};
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst)), w, 16);
}

// rglVector4::normalize (a leaf): `home` is its home slot ([rsp+8] at its entry), where it keeps
// the squared length and then the length. Length not above 1e-10 gives (0, 1, 0) (w untouched).
inline void normalize(std::uint64_t p, std::uint64_t home) noexcept {
    const float x = ldf(p), y = ldf(p + 4), z = ldf(p + 8);
    const float sq = add(add(mul(x, x), mul(y, y)), mul(z, z));
    stf(home, sq);
    const float len = sqrt_ss(sq);
    stf(home, len);
    if (len > fb(kNormalizeMinBits)) {
        stf(p, div(x, len));
        stf(p + 4, div(y, len));
        stf(p + 8, div(z, len));
    } else {
        st<std::uint64_t>(p + 4, 0x3F800000ULL);
        st<std::uint32_t>(p, 0);
    }
}

// rglTransform::orthonormalize on the rows at t (row0 +0x00, row1 +0x10, row2 +0x20): normalize
// row1, row0 = row1 x row2, normalize row0, row2 = row0 x row1; the w of row0 and row2 is a stack
// float it never wrote. `eo` is rsp at its entry; x6/x7/x8 the low floats of the caller's xmm6-8
// (upper lanes zero), which its prologue saves.
inline void orthonormalize(std::uint64_t t, std::uint64_t eo, float x6, float x7, float x8) noexcept {
    const std::uint64_t o = eo - 0x68;
    st_lane0(o + 0x50, x6);
    st_lane0(o + 0x40, x7);
    st_lane0(o + 0x30, x8);
    st<std::uint64_t>(o - 8, game_build::current().ret_orthonormalize_to_normalize1());
    normalize(t + 0x10, o);
    {
        const float r1x = ldf(t + 0x10), r1y = ldf(t + 0x14), r1z = ldf(t + 0x18);
        const float r2x = ldf(t + 0x20), r2y = ldf(t + 0x24), r2z = ldf(t + 0x28);
        stf(t, sub(mul(r1y, r2z), mul(r1z, r2y)));
        stf(t + 4, sub(mul(r2x, r1z), mul(r1x, r2z)));
        stf(t + 8, sub(mul(r1x, r2y), mul(r2x, r1y)));
        cp4(t + 0xC, o + 0x2C);
    }
    st<std::uint64_t>(o - 8, game_build::current().ret_orthonormalize_to_normalize2());
    normalize(t, o);
    const float r0x = ldf(t), r0y = ldf(t + 4), r0z = ldf(t + 8);
    const float r1x = ldf(t + 0x10), r1y = ldf(t + 0x14), r1z = ldf(t + 0x18);
    stf(t + 0x20, sub(mul(r0y, r1z), mul(r0z, r1y)));
    stf(t + 0x24, sub(mul(r1x, r0z), mul(r0x, r1z)));
    stf(t + 0x28, sub(mul(r0x, r1y), mul(r1x, r0y)));
    cp4(t + 0x2C, o + 0x2C);
}

}  // namespace collide_detail

// rglGetShortestSegmentBetweenLines (VA 0x14025E9A0,
// ?rglGetShortestSegmentBetweenLines@@YAXAEBVrglVector4@@000AEAV1@1@Z):
// rcx = a, rdx = b (segment 1), r8 = c, r9 = d (segment 2), [rsp+0x28] = out1, [rsp+0x30] = out2
// (rsp at entry). The closest points of segment ab (out1) and segment cd (out2):
//  - not parallel (det = |u|^2 |v|^2 - (u.v)^2 >= 1e-6, u = b - a, v = d - c, w = a - c):
//    s = clamp01((u.v * v.w - |v|^2 * u.w) / det), t = (s * u.v + v.w) / |v|^2; t in [0, 1] gives
//    out1 = a + s u, out2 = c + t v; else t is clamped, out2 = c + t v and out1 the projection of
//    out2 on ab (u normalized, the parameter clamped to [0, |u|]).
//  - parallel: rglTransform::orthonormalize of the rows (?, u, c - a, a) gives the unit axis n1 and
//    a normal n2; c and d projected on n1 decide: past b or before a gives copies of the end
//    points, else the overlapping end point of cd and that point minus its n2 offset.
// The w of out1 (and of out2 in some cases) is a stack float the x86 code never writes. Writes
// its home slots (rsp+8..+0x20), its frame and, when parallel, the frames of orthonormalize and
// rglVector4::normalize (both done here; normalize is a leaf, orthonormalize only calls it).
// `e` = rsp at entry; rbp_v/rbx_v the values its prologue pushes; xmm[0..9] = xmm6..xmm15.
inline void shortest_segment(std::uint64_t e, std::uint64_t rbp_v, std::uint64_t rbx_v, const std::uint8_t (*xmm)[16],
                             std::uint64_t A, std::uint64_t B, std::uint64_t C, std::uint64_t D) noexcept {
    using namespace collide_detail;
    const std::uint64_t r = e - 0x138;
    st<std::uint64_t>(e - 8, rbp_v);
    st<std::uint64_t>(e - 0x10, rbx_v);
    for (int k = 0; k < 10; ++k) st16(e - 0x28 - 0x10U * static_cast<unsigned>(k), xmm[k]);
    const float ax = ldf(A), ay = ldf(A + 4), az = ldf(A + 8);
    const float dx = ldf(D), dy = ldf(D + 4), dz = ldf(D + 8);
    const float bx = ldf(B), by = ldf(B + 4), bz = ldf(B + 8);
    const float cx = ldf(C), cy = ldf(C + 4), cz = ldf(C + 8);
    const float uy = sub(by, ay), ux = sub(bx, ax), uz = sub(bz, az);
    stf(r + 0x24, ay);
    stf(r + 0x20, ax);
    const float vx = sub(dx, cx), vy = sub(dy, cy);
    stf(r + 0x28, az);
    const float vz = sub(dz, cz);
    const float wy = sub(ay, cy), wx = sub(ax, cx);
    stf(r + 0x38, uz);
    const float wz = sub(az, cz);
    stf(r + 0x34, uy);
    stf(r + 0x30, ux);
    const float ev = add(add(mul(wy, vy), mul(wx, vx)), mul(wz, vz));      // v.w
    const float bd = add(add(mul(vy, uy), mul(vx, ux)), mul(vz, uz));      // u.v
    const float du = add(add(mul(wx, ux), mul(wy, uy)), mul(wz, uz));      // u.w
    const float cc = add(add(mul(vx, vx), mul(vy, vy)), mul(vz, vz));      // |v|^2
    const float uu = add(add(mul(uy, uy), mul(ux, ux)), mul(uz, uz));      // |u|^2
    stf(e + 0x18, ev);
    stf(e + 8, du);
    stf(e + 0x20, cc);
    stf(e + 0x10, uu);
    const float det = sub(mul(uu, cc), mul(bd, bd));
    const float one = fb(kOneBits);
    if (fb(kParallelEpsBits) > det) {
        const float nwx = neg(wx), nwy = neg(wy), nwz = neg(wz);
        cp16(r + 0x70, A);
        std::uint8_t u16[16];
        std::memcpy(u16, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(r + 0x30)), 16);
        stf(r + 0x30, nwx);
        stf(r + 0x34, nwy);
        stf(r + 0x38, nwz);
        st16(r + 0x50, u16);
        cp16(r + 0x60, r + 0x30);
        st<std::uint64_t>(r - 8, game_build::current().ret_segment_to_orthonormalize());
        orthonormalize(r + 0x40, r - 8, ux, nwy, vy);
        const float n1x = ldf(r + 0x50), n1y = ldf(r + 0x54), n1z = ldf(r + 0x58);
        const float a0 = ldf(r + 0x70), a1 = ldf(r + 0x74), a2 = ldf(r + 0x78);
        const float tc = add(add(mul(n1y, sub(cy, a1)), mul(n1x, sub(cx, a0))), mul(n1z, sub(cz, a2)));
        const float qz = sub(ldf(D + 8), a2);
        const float qx = sub(ldf(D), a0);
        const float qy = sub(ldf(D + 4), a1);
        const float td = add(add(mul(n1y, qy), mul(n1x, qx)), mul(n1z, qz));
        float lo = tc, hi = td;
        bool swapped = false;
        if (tc > td) {
            lo = td;
            hi = tc;
            swapped = true;
        }
        const float len = sqrt_ss(uu);
        stf(e + 8, len);
        if (lo > len) {
            movl_copy16(ld<std::uint64_t>(e + 0x28), B);
            movl_copy16(ld<std::uint64_t>(e + 0x30), swapped ? D : C);
            return;
        }
        if (0.0F > hi) {
            movl_copy16(ld<std::uint64_t>(e + 0x28), A);
            movl_copy16(ld<std::uint64_t>(e + 0x30), swapped ? C : D);
            return;
        }
        const float n2x = ldf(r + 0x60), n2y = ldf(r + 0x64), n2z = ldf(r + 0x68);
        const float dist = add(add(mul(nwy, n2y), mul(nwx, n2x)), mul(nwz, n2z));
        const float ox = mul(n2x, dist), oy = mul(n2y, dist), oz = mul(n2z, dist);
        const std::uint64_t src = lo > 0.0F ? (swapped ? D : C) : (swapped ? C : D);
        const std::uint64_t o2 = ld<std::uint64_t>(e + 0x30);
        movl_copy16(o2, src);
        const std::uint64_t o1 = ld<std::uint64_t>(e + 0x28);
        const float px = sub(ldf(o2), ox);
        const float py = sub(ldf(o2 + 4), oy);
        const float pz0 = ldf(o2 + 8);
        stf(o1, px);
        stf(o1 + 4, py);
        stf(o1 + 8, sub(pz0, oz));
        cp4(o1 + 0xC, r + 0x3C);
        return;
    }
    float s = div(sub(mul(bd, ev), mul(cc, du)), det);
    if (0.0F > s) {
        s = 0.0F;
    } else if (s > one) {
        s = one;
    }
    const float t = div(add(mul(s, bd), ev), cc);
    if (!(0.0F > t) && !(t > one)) {
        const std::uint64_t o1 = ld<std::uint64_t>(e + 0x28);
        stf(o1, add(ax, mul(ux, s)));
        stf(o1 + 4, add(ay, mul(uy, s)));
        stf(o1 + 8, add(az, mul(uz, s)));
        cp4(o1 + 0xC, r + 0x3C);
        const float qx = add(mul(vx, t), ldf(C));
        const float qy = add(mul(vy, t), ldf(C + 4));
        const std::uint64_t o2 = ld<std::uint64_t>(e + 0x30);
        const float qz = add(mul(vz, t), ldf(C + 8));
        stf(o2, qx);
        stf(o2 + 4, qy);
        stf(o2 + 8, qz);
        cp4(o2 + 0xC, r + 0x3C);
        return;
    }
    const float k = 0.0F > t ? 0.0F : one;
    const std::uint64_t o2 = ld<std::uint64_t>(e + 0x30);
    const std::uint32_t w = ld<std::uint32_t>(r + 0x3C);
    const float qx = add(cx, mul(vx, k)), qy = add(cy, mul(vy, k)), qz = add(cz, mul(vz, k));
    stf(o2, qx);
    stf(o2 + 4, qy);
    stf(o2 + 8, qz);
    st<std::uint32_t>(o2 + 0xC, w);
    const float len = sqrt_ss(uu);
    stf(e + 8, len);
    float nx = 0.0F, ny = one, nz = 0.0F;
    if (len > fb(kNormalizeMinBits)) {
        nx = div(ux, len);
        ny = div(uy, len);
        nz = div(uz, len);
    }
    const float a8 = ldf(A), a9 = ldf(A + 4), a10 = ldf(A + 8);
    const float proj = add(add(mul(sub(qx, a8), nx), mul(sub(qy, a9), ny)), mul(sub(qz, a10), nz));
    const float k2 = 0.0F > proj ? 0.0F : (proj > len ? len : proj);
    const std::uint64_t o1 = ld<std::uint64_t>(e + 0x28);
    stf(o1, add(a8, mul(nx, k2)));
    stf(o1 + 4, add(mul(ny, k2), a9));
    stf(o1 + 8, add(mul(nz, k2), a10));
    cp4(o1 + 0xC, r + 0x3C);
}

// rglCheckCapsuleCapsuleIntersection passes its capsules' own end points (+0x58, +0x68; radius +0x98)
// and records no contact when the closest points are farther apart than the radii together. True
// when the capsules' boxes alone show that. The margin covers what the function's rounding and its
// "parallel" case can take off the distance: up to sqrt(1e-6 + 4e-7 |u|^2 |v|^2) / |u|, less than
// 0.04 for |u| >= 0.05 and |v| < 18. A NaN or a far-off coordinate goes to the full calculation.
// Idea: FastCapsuleCollision in github.com/favorPotato/wse2-cpu-opt-poc (MIT).
inline bool capsules_far_apart(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d) noexcept {
    using namespace collide_detail;
    float gap2 = 0.0F, len_u = 0.0F;
    for (unsigned i = 0; i < 12; i += 4) {
        const float pa = ldf(a + i), pb = ldf(b + i), pc = ldf(c + i), pd = ldf(d + i);
        const float lo1 = pa < pb ? pa : pb, hi1 = pa < pb ? pb : pa;
        const float lo2 = pc < pd ? pc : pd, hi2 = pc < pd ? pd : pc;
        if (!(lo1 >= -8192.0F && hi1 <= 8192.0F && lo2 >= -8192.0F && hi2 <= 8192.0F && hi2 - lo2 <= 10.0F)) return false;
        const float g1 = lo1 - hi2, g2 = lo2 - hi1;
        const float g = g1 > g2 ? g1 : g2;
        if (g > 0.0F) gap2 += g * g;
        if (hi1 - lo1 > len_u) len_u = hi1 - lo1;
    }
    const float reach = ldf(a + 0x40) + ldf(c + 0x40);
    return len_u >= 0.05F && reach >= 0.0F && gap2 > (reach + 0.05F) * (reach + 0.05F);
}

// GuestFn for rglGetShortestSegmentBetweenLines.
inline void shortest_segment_fn(CpuState* s) {
    using namespace collide_detail;
    const std::uint64_t e = s->gpr[4];
    if (ld<std::uint64_t>(e) == game_build::current().ret_capsules_to_segment() &&
        capsules_far_apart(s->gpr[1], s->gpr[2], s->gpr[8], s->gpr[9])) {
        // Any two points out of reach give the caller's "no contact"; it reads x, y and z only.
        const std::uint64_t o1 = ld<std::uint64_t>(e + 0x28), o2 = ld<std::uint64_t>(e + 0x30);
        for (unsigned i = 0; i < 12; i += 4) {
            stf(o1 + i, 0.0F);
            stf(o2 + i, 1e9F);
        }
        win64_return(*s, s->gpr[0]);
        return;
    }
    shortest_segment(s->gpr[4], s->gpr[5], s->gpr[3], &s->xmm[6], s->gpr[1], s->gpr[2], s->gpr[8], s->gpr[9]);
    win64_return(*s, s->gpr[0]);
}

// rglCheckQuadCapsuleIntersection (VA 0x14025F710,
// ?rglCheckQuadCapsuleIntersection@@YAXPEBVrglQuad@@PEBVrglCapsule@@HPEAUrglIntersectionPoint@@AEAH@Z):
// rcx = quad, rdx = capsule, r8d = the most contacts, r9 = the contact array (36 bytes each:
// normal xyzw, point xyzw, depth), [rsp+0x28] = int& count. Quad: vertices (16 bytes) from +0x58,
// normal +0xD8, inward edge planes (16 bytes, w != 0 when valid) from +0xE8, int count +0x128.
// Capsule: axis end points +0x58 and +0x68, radius +0x98.
//  1. Both ends farther than the radius on the same side of the quad plane: no contact.
//  2. Per edge (at least once, while the edge index is below the count): both ends inside the
//     edge plane goes on; a zero w or both ends outside by more than the radius stops with no
//     contact; else the shortest segment between the axis and the edge decides: the axis passing
//     outside the edge stops (contact at the edge point when within the radius).
//  3. A contact increments count (none recorded past the maximum) and writes record count - 1:
//     normal = -quad normal, the point (an edge point, an end point projected on the plane, the
//     axis/plane crossing, or the axis middle when parallel to the plane), depth = radius minus
//     the distance. The normal's w and the point's w are stack floats the x86 code may never write.
// A quad vertex count of 0 makes the x86 code divide by zero (#DE); never seen in game data, here
// the edge index then stays 0. Not a leaf: it calls rglGetShortestSegmentBetweenLines, done here
// by `shortest_segment` with the same frame.
inline void quad_capsule(const CpuState& s, std::uint64_t e, std::uint64_t Q, std::uint64_t K, std::uint32_t max_count,
                         std::uint64_t P) noexcept {
    using namespace collide_detail;
    st<std::uint64_t>(e + 0x20, P);
    st<std::uint32_t>(e + 0x18, max_count);
    st<std::uint64_t>(e - 8, s.gpr[5]);
    st<std::uint64_t>(e - 0x10, s.gpr[3]);
    st<std::uint64_t>(e - 0x18, s.gpr[13]);
    st<std::uint64_t>(e - 0x20, s.gpr[15]);
    const std::uint64_t b = e - 0xE8;   // rbp
    const std::uint64_t rq = e - 0x1E8; // rsp
    st16(e - 0x58, s.xmm[6]);
    for (int k = 8; k < 16; ++k) st16(e - 0x78 - 0x10U * static_cast<unsigned>(k - 8), s.xmm[k]);
    const float p0x = ldf(K + 0x58), p0y = ldf(K + 0x5C);
    const float nx = ldf(Q + 0xD8);
    st<std::uint64_t>(rq + 0x78, K + 0x58);
    const float ny = ldf(Q + 0xDC);
    const float p1y = ldf(K + 0x6C), p1z = ldf(K + 0x70);
    const float nz = ldf(Q + 0xE0);
    stf(rq + 0x4C, p0x);
    stf(rq + 0x48, p0y);
    const float p0z = ldf(K + 0x60);
    stf(e + 0x10, p1y);
    stf(rq + 0x50, p1z);
    const float v0x = ldf(Q + 0x58), v0y = ldf(Q + 0x5C), v0z = ldf(Q + 0x60);
    const float d0 = add(add(mul(nx, sub(p0x, v0x)), mul(ny, sub(p0y, v0y))), mul(nz, sub(p0z, v0z)));
    const float p1x = ldf(K + 0x68);
    const float d1 = add(add(mul(nx, sub(p1x, v0x)), mul(ny, sub(p1y, v0y))), mul(nz, sub(p1z, v0z)));
    stf(b - 0x44, p0z);
    stf(rq + 0x70, d0);
    const float rad = ldf(K + 0x98);
    const float nr = neg(rad);
    stf(b - 0x78, d1);
    stf(b - 0x7C, nr);
    if (nr > d0 && nr > d1) return;
    if (d0 > rad && d1 > rad) return;
    st<std::uint64_t>(rq + 0x1C0, s.gpr[6]);
    st<std::uint64_t>(rq + 0x1B8, s.gpr[7]);
    st<std::uint64_t>(rq + 0x1B0, s.gpr[12]);
    st<std::uint64_t>(rq + 0x1A8, s.gpr[14]);
    stf(b - 0x60, neg(nx));
    st16(rq + 0x180, s.xmm[7]);
    stf(b - 0x40, neg(ny));
    stf(b - 0x48, neg(nz));
    const float mind = d1 >= d0 ? d0 : d1;
    std::int32_t n = ld<std::int32_t>(Q + 0x128);
    std::int32_t i = 0;
    bool stop = false;
    bool hit = true;
    bool contact = false;
    st<std::uint8_t>(e + 8, 0);
    stf(rq + 0x54, sub(rad, mind));
    std::uint64_t rsi = Q + 0xF0;
    const float one = fb(kOneBits);
    do {
        const float viy = ldf(rsi - 0x94), viz = ldf(rsi - 0x90);
        const std::uint32_t viw = ld<std::uint32_t>(rsi - 0x8C);
        ++i;
        const std::int32_t j = n != 0 ? i % n : 0;
        const float vix = ldf(rsi - 0x98);
        st<std::uint32_t>(b - 0x4C, viw);
        stf(b - 0x54, viy);
        stf(b - 0x58, vix);
        stf(b - 0x50, viz);
        const std::uint64_t vj = Q + 0x58 + static_cast<std::uint64_t>(static_cast<std::int64_t>(j) * 16);
        cp4(b - 0x70, vj);
        cp4(b - 0x6C, vj + 4);
        cp4(b - 0x68, vj + 8);
        cp4(b - 0x64, vj + 0xC);
        const float a0 = sub(p0x, vix);
        const float a1 = sub(p0y, viy);
        stf(rq + 0x48, a1);
        const float a2 = sub(p0z, viz);
        stf(rq + 0x4C, a2);
        const float c0 = sub(p1x, vix);
        const float c1 = sub(p1y, viy);
        stf(b - 0x38, c1);
        const float c2 = sub(p1z, viz);
        stf(rq + 0x40, c2);
        if (ldf(rsi + 4) == 0.0F) {
            hit = false;
            stop = true;
        }
        const float ex = ldf(rsi - 8), ey = ldf(rsi - 4), ez = ldf(rsi);
        const float s0 = add(add(mul(a0, ex), mul(a1, ey)), mul(a2, ez));
        const float s1 = add(add(mul(c0, ex), mul(c1, ey)), mul(c2, ez));
        if (s0 > 0.0F && s1 > 0.0F) {
            // inside this edge: next
        } else if (nr > s0 && nr > s1) {
            hit = false;
            stop = true;
        } else {
            st<std::uint64_t>(rq + 0x28, b - 0x20);
            st<std::uint64_t>(rq + 0x20, rq + 0x30);
            st<std::uint64_t>(rq - 8, game_build::current().ret_quad_capsule_to_segment());
            // This function's xmm6..xmm15 at the call (upper lanes zero).
            const float lanes[10] = {s0, 0.0F, nx, p1y, p1z, ny, nz, p0y, p0x, p1x};
            std::uint8_t saves[10][16] = {};
            for (int k = 0; k < 10; ++k) {
                const std::uint32_t w = bits(lanes[k]);
                std::memcpy(saves[k], &w, 4);
            }
            shortest_segment(rq - 8, b, K, saves, K + 0x58, K + 0x68, b - 0x58, b - 0x70);
            const float ey_ = sub(ldf(b - 0x6C), ldf(b - 0x54));
            const float ex_ = sub(ldf(b - 0x70), ldf(b - 0x58));
            const float ez_ = sub(ldf(b - 0x68), ldf(b - 0x50));
            stf(b - 0xC, ey_);
            stf(b - 0x8, ez_);
            stf(b - 0x10, ex_);
            cp16(b - 0x30, b - 0x10);
            const float ll = add(add(mul(ey_, ey_), mul(ex_, ex_)), mul(ez_, ez_));
            stf(rq + 0x40, ll);
            const float el = sqrt_ss(ll);
            stf(b - 0x3C, el);
            float ux = 0.0F, uy = one, uz = 0.0F;
            if (el > fb(kNormalizeMinBits)) {
                ux = div(ex_, el);
                uy = div(ey_, el);
                uz = div(ez_, el);
            }
            const float o1x = ldf(rq + 0x30), o1y = ldf(rq + 0x34), o1z = ldf(rq + 0x38);
            n = ld<std::int32_t>(Q + 0x128);
            const float dy = sub(o1y, ldf(b - 0x1C));
            const float dz = sub(o1z, ldf(b - 0x18));
            const float dx = sub(o1x, ldf(b - 0x20));
            const float crx = sub(mul(dz, uy), mul(dy, uz));
            const float cry = sub(mul(dx, uz), mul(dz, ux));
            const float crz = sub(mul(dy, ux), mul(dx, uy));
            const float side = add(add(mul(nx, crx), mul(ny, cry)), mul(nz, crz));
            if (0.0F > side) {
                const float r2 = ldf(K + 0x98);
                const float dist2 = add(add(mul(dy, dy), mul(dx, dx)), mul(dz, dz));
                stop = true;
                const float q = sub(mul(r2, r2), dist2);
                if (0.0F > q) {
                    hit = false;
                } else {
                    hit = true;
                    stf(rq + 0x40, dist2);
                    const float dist = sqrt_ss(dist2);
                    cp16(rq + 0x60, b - 0x20);
                    contact = true;
                    st<std::uint8_t>(e + 8, 1);
                    stf(b - 0x80, dist);
                    stf(rq + 0x54, sub(r2, dist));
                }
            }
        }
        rsi += 0x10;
        if (stop) break;
    } while (i < n);
    if (!hit) return;
    const std::uint64_t cnt = ld<std::uint64_t>(e + 0x28);
    st<std::uint32_t>(cnt, ld<std::uint32_t>(cnt) + 1U);
    const std::int32_t c = ld<std::int32_t>(cnt);
    if (c > ld<std::int32_t>(e + 0x18)) return;
    if (!contact) {
        int mode;  // 0: p0 projected with d0, 1: p1 projected with d1, 2: the axis crosses the plane
        if (d0 >= 0.0F && d1 > 0.0F) {
            mode = d1 > d0 ? 0 : 1;
        } else if (0.0F > d0 && 0.0F > d1) {
            mode = d0 > d1 ? 0 : 1;
        } else {
            mode = 2;
        }
        if (mode == 0) {
            const std::uint64_t p = ld<std::uint64_t>(rq + 0x78);
            const float m8 = mul(nx, d0), m11 = mul(ny, d0);
            const float x5 = ldf(p), x6 = ldf(p + 4), x13 = ldf(p + 8);
            const float m12 = mul(nz, d0);
            stf(rq + 0x38, sub(x13, m12));
            stf(rq + 0x34, sub(x6, m11));
            stf(rq + 0x30, sub(x5, m8));
        } else if (mode == 1) {
            stf(rq + 0x30, sub(p1x, mul(nx, d1)));
            stf(rq + 0x34, sub(p1y, mul(ny, d1)));
            stf(rq + 0x38, sub(p1z, mul(nz, d1)));
        } else {
            const std::uint64_t p = ld<std::uint64_t>(rq + 0x78);
            const float x5 = ldf(p), x6 = ldf(p + 4), x13 = ldf(p + 8);
            const float ay = sub(p1y, x6), ax = sub(p1x, x5), az = sub(p1z, x13);
            stf(rq + 0x34, ay);
            stf(rq + 0x38, az);
            stf(rq + 0x30, ax);
            cp16(b - 0x30, rq + 0x30);
            const float l2 = add(add(mul(ay, ay), mul(ax, ax)), mul(az, az));
            const float l = sqrt_ss(l2);
            stf(e + 8, l);
            float ux = 0.0F, uy = one, uz = 0.0F;
            if (l > fb(kNormalizeMinBits)) {
                ux = div(ax, l);
                uy = div(ay, l);
                uz = div(az, l);
            }
            const float nd = add(add(mul(nx, ux), mul(ny, uy)), mul(nz, uz));
            if (nd == 0.0F) {
                const float h = fb(kHalfBits);
                stf(rq + 0x30, mul(add(p1x, x5), h));
                stf(rq + 0x34, mul(add(p1y, x6), h));
                stf(rq + 0x38, mul(add(p1z, x13), h));
            } else {
                const float t0 = sub(ldf(Q + 0x58), x5), t1 = sub(ldf(Q + 0x5C), x6), t2 = sub(ldf(Q + 0x60), x13);
                const float k = div(add(add(mul(nx, t0), mul(ny, t1)), mul(nz, t2)), nd);
                stf(rq + 0x38, add(x13, mul(uz, k)));
                stf(rq + 0x34, add(x6, mul(uy, k)));
                stf(rq + 0x30, add(x5, mul(ux, k)));
            }
        }
        cp16(rq + 0x60, rq + 0x30);
    }
    const std::int32_t idx = static_cast<std::int32_t>(static_cast<std::uint32_t>(c) - 1U);
    const std::uint64_t rec = P + static_cast<std::uint64_t>(static_cast<std::int64_t>(idx) * 36);
    const std::uint32_t depth = ld<std::uint32_t>(rq + 0x54);
    const std::uint32_t mny = ld<std::uint32_t>(b - 0x40);
    cp4(rec + 0x10, rq + 0x60);
    st<std::uint32_t>(rec + 0x20, depth);
    cp4(rec + 0x14, rq + 0x64);
    cp4(rec, b - 0x60);
    st<std::uint32_t>(rec + 4, mny);
    cp4(rec + 0x18, rq + 0x68);
    cp4(rec + 8, b - 0x48);
    cp4(rec + 0x1C, rq + 0x6C);
    cp4(rec + 0xC, b - 0x24);
}

// GuestFn for rglCheckQuadCapsuleIntersection.
inline void quad_capsule_fn(CpuState* s) {
    quad_capsule(*s, s->gpr[4], s->gpr[1], s->gpr[2], static_cast<std::uint32_t>(s->gpr[8]), s->gpr[9]);
    win64_return(*s, s->gpr[0]);
}

}  // namespace wse::recomp::game_native
