// Host versions of three small hot game functions, installed over the translated ones with
// `Runtime::override_function`. On the phone (simpleperf, symbolized against the PDB)
// `mbTriggerManager::hasTrigger` took 4.2% of the game thread in battle,
// `rglIpo<rglQuaternion>::getKeyForTime` ~0.7% in battle and `rglCameraFrustum::cullBoundingBox`
// ~1% on the world map.
//
// Exactness: `engine/tests/game_native_misc_test.inc` ("game_native misc:", included by
// game_native_test.cpp) maps the exe at its image base on an x86-64 Linux host and runs the ORIGINAL
// bytes of the three functions on the real CPU (the in-repo interpreter has no SSE and no call)
// against these, on random and edge inputs laid out at the offsets the x86 code reads: the same
// rax bits, the same memory written (output floats bit for bit, home slots), the inputs untouched.
// Float maths follows the x86 operation order one scalar SSE operation at a time (no fused
// multiply-add, no reassociation; operands of an addition or multiplication may swap, which IEEE
// keeps bit-exact apart from the NaN payload, and only getKeyForTime stores a float).

#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/runtime.h"

#pragma STDC FP_CONTRACT OFF

namespace wse::recomp::game_native {

inline constexpr std::uint64_t kHasTriggerVa = 0x140245100ULL;          // ?hasTrigger@mbTriggerManager@@QEAA_NH@Z
inline constexpr std::uint64_t kIpoQuatGetKeyForTimeVa = 0x1401035E0ULL;  // ?getKeyForTime@?$rglIpo@VrglQuaternion@@@@QEBAXAEAHAEAMM@Z
inline constexpr std::uint64_t kCullBoundingBoxVa = 0x140259A20ULL;
// ?cullBoundingBox@rglCameraFrustum@@QEAA_NAEBVrglBoundingBox@@AEBVrglTransform@@AEBVrglVector4@@@Z

namespace misc_detail {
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
inline bool is_nan(float f) noexcept {
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    return (u & 0x7FFFFFFFU) > 0x7F800000U;
}
// cvttss2si: truncation; NaN and out of range give 0x80000000.
inline std::int32_t cvttss2si(float v) noexcept {
    return v >= -2147483648.0F && v < 2147483648.0F ? static_cast<std::int32_t>(v) : INT32_MIN;
}
}  // namespace misc_detail

// mbTriggerManager::hasTrigger (VA 0x140245100, ?hasTrigger@mbTriggerManager@@QEAA_NH@Z): rcx =
// this (int m_numTriggers +0x00, mbTrigger* m_triggers +0x08, 0x100 bytes per trigger), edx = the
// interval to find; returns bool in al. For each trigger in order: x = m_checkInterval (+0x00),
// i = cvttss2si(floorf(x)), plus one when x - floorf(x) > 0.5 (comiss, ordered); true at the first
// i == edx. floorf is the CRT's, exact for every input, so std::floor gives its bits; a NaN x gives
// i = 0x80000000 either way (the x86 floorf's error path for a NaN may also set errno; this one does
// not). Returns the whole rax the x86 code leaves: the incoming rax with al = 0 when there is no
// trigger, else the last i (zero-extended) with al = the result.
inline std::uint64_t has_trigger(std::uint64_t self, std::int32_t want, std::uint64_t rax_in) noexcept {
    using misc_detail::ld;
    const std::int64_t n = ld<std::int32_t>(self);
    if (n <= 0) {
        return rax_in & ~0xFFULL;
    }
    std::uint64_t p = ld<std::uint64_t>(self + 8);
    std::uint32_t i = 0;
    for (std::int64_t k = 0; k < n; ++k, p += 0x100) {
        const float x = ld<float>(p);
        const float fl = std::floor(x);
        const float frac = x - fl;
        i = static_cast<std::uint32_t>(misc_detail::cvttss2si(fl));
        if (frac > 0.5F) {
            ++i;
        }
        if (i == static_cast<std::uint32_t>(want)) {
            return (i & ~0xFFU) | 1U;
        }
    }
    return i & ~0xFFU;
}

// hasTrigger as WSE2 1.1.5.8 has it (VA 0x14024CFD0 there), a leaf without a frame: x = (float)want
// (cvtdq2ps), lo = x - 0.5f, hi = x + 0.5f; trigger k matches when its check interval v has
// v > lo and hi >= v (comiss: a NaN never matches). rax walks the trigger array: it is the first
// trigger's address, advanced by 0x100 per trigger tried, with al = the result; with no triggers it
// is the incoming rax with al = 0.
inline std::uint64_t has_trigger_range(std::uint64_t self, std::int32_t want, std::uint64_t rax_in) noexcept {
    using misc_detail::ld;
    const std::int64_t n = ld<std::int32_t>(self);
    if (n <= 0) {
        return rax_in & ~0xFFULL;
    }
    const float x = static_cast<float>(want);
    const float hi = x + 0.5F;
    const float lo = x - 0.5F;
    std::uint64_t p = ld<std::uint64_t>(self + 8);
    for (std::int64_t k = 0; k < n; ++k, p += 0x100) {
        const float v = ld<float>(p);
        if (v > lo && hi >= v) {
            return (p & ~0xFFULL) | 1U;
        }
    }
    return p & ~0xFFULL;
}

// GuestFn for hasTrigger. 1.1.5.6 also stores rbx, rbp, rsi in their home slots, as its x86 prologue
// does; the 1.1.5.8 function has no prologue.
inline void has_trigger_fn(CpuState* s) {
    if (game_build::current().has_trigger_range) {
        win64_return(*s, has_trigger_range(s->gpr[1], static_cast<std::int32_t>(s->gpr[2]), s->gpr[0]));
        return;
    }
    const std::uint64_t sp = s->gpr[4];
    misc_detail::st(sp + 0x08, s->gpr[3]);
    misc_detail::st(sp + 0x10, s->gpr[5]);
    misc_detail::st(sp + 0x18, s->gpr[6]);
    win64_return(*s, has_trigger(s->gpr[1], static_cast<std::int32_t>(s->gpr[2]), s->gpr[0]));
}

// rglIpo<rglQuaternion>::getKeyForTime (VA 0x1401035E0,
// ?getKeyForTime@?$rglIpo@VrglQuaternion@@@@QEBAXAEAHAEAMM@Z), a leaf: rcx = this (int* key frames
// +0x08, int count n +0x10), rdx = int& key (a hint in, the key out), r8 = float& out, xmm3 = time;
// returns void. With f(i) = (float)frames[i] (cvtdq2ps):
//  1. time is clamped to [f(0), f(n-1)] (comiss: a NaN time stays NaN).
//  2. With c = key in [0, n-1): if f(c) > time, key = c-1 when c >= 1 and time >= f(c-1); else if
//     f(c+1) > time, key stays; else if c < n-2 and f(c+2) > time, key = c+1. Otherwise (and for
//     any other c) a binary search: lo = 0, hi = n-1; while lo < hi-1, mid = (lo+hi)/2 (signed,
//     toward zero), time < f(mid) or unordered -> hi = mid, else lo = mid; key = lo.
//  3. key and frames are read again; d = key: out = (time - f(d)) / (float)(frames[d+1] - frames[d])
//     (int subtraction). rax = that int difference (zero-extended).
// 32-bit wrap-around of n-1, n-2, lo+hi and the difference as in the x86 code. A 0/0 gives the x86
// default NaN 0xFFC00000 (an ARM CPU makes 0x7FC00000); a NaN time propagates quieted on both.
inline std::uint64_t ipo_get_key_for_time(std::uint64_t self, std::uint64_t key, std::uint64_t out, float t) noexcept {
    using misc_detail::ld;
    using misc_detail::st;
    const std::uint64_t keys = ld<std::uint64_t>(self + 8);
    const std::int32_t n = ld<std::int32_t>(self + 0x10);
    auto f = [keys](std::int64_t i) {
        return static_cast<float>(ld<std::int32_t>(keys + 4U * static_cast<std::uint64_t>(i)));
    };
    const float first = f(0);
    const float last = f(static_cast<std::int64_t>(n) - 1);
    if (first > t) {
        t = first;
    } else if (t > last) {
        t = last;
    }
    const std::int32_t c = ld<std::int32_t>(key);
    const std::int32_t n1 = static_cast<std::int32_t>(static_cast<std::uint32_t>(n) - 1U);
    const std::int32_t n2 = static_cast<std::int32_t>(static_cast<std::uint32_t>(n) - 2U);
    bool search = true;
    if (c >= 0 && c < n1) {
        if (f(c) > t) {
            if (c >= 1 && t >= f(c - 1)) {
                st<std::int32_t>(key, c - 1);
                search = false;
            }
        } else if (f(static_cast<std::int64_t>(c) + 1) > t) {
            search = false;
        } else if (c < n2 && f(static_cast<std::int64_t>(c) + 2) > t) {
            st<std::int32_t>(key, c + 1);
            search = false;
        }
    }
    if (search) {
        std::int32_t lo = 0;
        std::int32_t hi = n1;
        if (n2 > 0) {
            do {
                const std::int32_t mid =
                    static_cast<std::int32_t>(static_cast<std::uint32_t>(hi) + static_cast<std::uint32_t>(lo)) / 2;
                if (t >= f(mid)) {
                    lo = mid;
                } else {
                    hi = mid;
                }
            } while (lo < static_cast<std::int32_t>(static_cast<std::uint32_t>(hi) - 1U));
        }
        st<std::int32_t>(key, lo);
    }
    const std::int64_t d = ld<std::int32_t>(key);
    const std::uint64_t at = ld<std::uint64_t>(self + 8) + 4U * static_cast<std::uint64_t>(d);
    const std::int32_t a = ld<std::int32_t>(at);
    const std::uint32_t diff = static_cast<std::uint32_t>(ld<std::int32_t>(at + 4)) - static_cast<std::uint32_t>(a);
    const float num = t - static_cast<float>(a);
    float r = num / static_cast<float>(static_cast<std::int32_t>(diff));
    if (misc_detail::is_nan(r) && !misc_detail::is_nan(num)) {
        const std::uint32_t x86_default_nan = 0xFFC00000U;
        std::memcpy(&r, &x86_default_nan, 4);
    }
    st<float>(out, r);
    return diff;
}

// GuestFn for getKeyForTime. Also stores rbx, rsi, rdi in their home slots, as the x86 prologue does.
inline void ipo_get_key_for_time_fn(CpuState* s) {
    const std::uint64_t sp = s->gpr[4];
    misc_detail::st(sp + 0x08, s->gpr[3]);
    misc_detail::st(sp + 0x10, s->gpr[6]);
    misc_detail::st(sp + 0x18, s->gpr[7]);
    float t;
    std::memcpy(&t, s->xmm[3], 4);
    win64_return(*s, ipo_get_key_for_time(s->gpr[1], s->gpr[2], s->gpr[8], t));
}

// rglCameraFrustum::cullBoundingBox (VA 0x140259A20,
// ?cullBoundingBox@rglCameraFrustum@@QEAA_NAEBVrglBoundingBox@@AEBVrglTransform@@AEBVrglVector4@@@Z),
// a leaf: rcx = this (int m_numPlanes +0x00, 32-byte planes from +0x04: point x y z at +0x00, normal
// x y z at +0x10), rdx = box (min +0x00, max +0x10, center +0x20, float radius +0x30), r8 = transform
// (rows s f u o, 16 bytes each), r9 = scale (x y z); returns bool in al ("visible").
//  1. w = the box center through the transform: w.k = (c.z*u.k + (c.x*s.k + c.y*f.k)) + o.k;
//     r = radius * (scale.x >= 1 ? scale.x : 1). No plane: true.
//  2. Per plane: d = ((w.y-p.y)*n.y + (w.x-p.x)*n.x) + (w.z-p.z)*n.z. d < -r or NaN: false at once;
//     d >= r: in front; else the plane is listed. No plane listed: true.
//  3. The 8 corners (x from min/max, y, z) through the transform divided by scale:
//     q.k = ((s.k/scale.x * x + f.k/scale.y * y) + u.k/scale.z * z) + o.k. A listed plane with
//     every corner at e = ((q.x-p.x)*n.x + (q.y-p.y)*n.y) + (q.z-p.z)*n.z < -0.0 (or NaN): false.
//     Else true.
// The x86 code keeps the listed plane indexes in a 6-entry stack array (m_planes holds 6); this
// one tests the planes again in order instead, which lists the same ones. `rsp` is the stack
// pointer at entry: rax as the x86 code leaves it (al = result): entry rsp (no plane), the plane's
// address + 0x18 (false in 2; past the last plane when true in 2), the plane index * 32 (false in
// 3) or 1 (true in 3).
inline std::uint64_t cull_bounding_box(std::uint64_t self, std::uint64_t box, std::uint64_t xf, std::uint64_t scale,
                                       std::uint64_t rsp) noexcept {
    using misc_detail::ld;
    const float cx = ld<float>(box + 0x20);
    const float cy = ld<float>(box + 0x24);
    const float cz = ld<float>(box + 0x28);
    const float wx = (cz * ld<float>(xf + 0x20) + (cx * ld<float>(xf + 0x00) + cy * ld<float>(xf + 0x10))) + ld<float>(xf + 0x30);
    const float wy = (cz * ld<float>(xf + 0x24) + (cx * ld<float>(xf + 0x04) + cy * ld<float>(xf + 0x14))) + ld<float>(xf + 0x34);
    const float wz = (cz * ld<float>(xf + 0x28) + (cx * ld<float>(xf + 0x08) + cy * ld<float>(xf + 0x18))) + ld<float>(xf + 0x38);
    const float sx = ld<float>(scale);
    const float r = (sx >= 1.0F ? sx : 1.0F) * ld<float>(box + 0x30);
    const float neg_r = -r;
    const std::int32_t n = ld<std::int32_t>(self);
    if (n <= 0) {
        return (rsp & ~0xFFULL) | 1U;
    }
    auto dist = [&](std::uint64_t p) {
        return ((wy - ld<float>(p + 4)) * ld<float>(p + 0x14) + (wx - ld<float>(p)) * ld<float>(p + 0x10)) +
               (wz - ld<float>(p + 8)) * ld<float>(p + 0x18);
    };
    bool inside = true;
    for (std::int32_t i = 0; i < n; ++i) {
        const std::uint64_t p = self + 4U + 32U * static_cast<std::uint64_t>(i);
        const float d = dist(p);
        if (!(d >= neg_r)) {
            return (p + 0x18U) & ~0xFFULL;
        }
        if (!(d >= r)) {
            inside = false;
        }
    }
    if (inside) {
        return ((self + 0x1CU + 32U * static_cast<std::uint64_t>(n)) & ~0xFFULL) | 1U;
    }
    const float s0 = ld<float>(scale);
    const float s1 = ld<float>(scale + 4);
    const float s2 = ld<float>(scale + 8);
    float m[3][3];  // m[k] = s.k/scale.x, f.k/scale.y, u.k/scale.z
    for (int k = 0; k < 3; ++k) {
        m[k][0] = ld<float>(xf + 0x00 + 4U * k) / s0;
        m[k][1] = ld<float>(xf + 0x10 + 4U * k) / s1;
        m[k][2] = ld<float>(xf + 0x20 + 4U * k) / s2;
    }
    float q[8][3];
    for (int c = 0; c < 8; ++c) {
        const float x = ld<float>(box + ((c & 1) != 0 ? 0x10U : 0x00U));
        const float y = ld<float>(box + ((c & 2) != 0 ? 0x14U : 0x04U));
        const float z = ld<float>(box + ((c & 4) != 0 ? 0x18U : 0x08U));
        for (int k = 0; k < 3; ++k) {
            q[c][k] = ((m[k][0] * x + m[k][1] * y) + m[k][2] * z) + ld<float>(xf + 0x30 + 4U * k);
        }
    }
    for (std::int32_t i = 0; i < n; ++i) {
        const std::uint64_t p = self + 4U + 32U * static_cast<std::uint64_t>(i);
        if (dist(p) >= r) {
            continue;
        }
        const float px = ld<float>(p);
        const float py = ld<float>(p + 4);
        const float pz = ld<float>(p + 8);
        const float nx = ld<float>(p + 0x10);
        const float ny = ld<float>(p + 0x14);
        const float nz = ld<float>(p + 0x18);
        bool any_front = false;
        for (int c = 0; c < 8 && !any_front; ++c) {
            const float e = ((q[c][0] - px) * nx + (q[c][1] - py) * ny) + (q[c][2] - pz) * nz;
            any_front = e >= -0.0F;
        }
        if (!any_front) {
            return (static_cast<std::uint64_t>(i) << 5) & ~0xFFULL;
        }
    }
    return 1;
}

// GuestFn for cullBoundingBox.
inline void cull_bounding_box_fn(CpuState* s) {
    win64_return(*s, cull_bounding_box(s->gpr[1], s->gpr[2], s->gpr[8], s->gpr[9], s->gpr[4]));
}

}  // namespace wse::recomp::game_native
