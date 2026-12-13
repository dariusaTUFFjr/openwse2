// Host versions of the terrain noise, installed over the translated ones with
// `Runtime::override_function`. On the phone `rglPerlin` and `rglPerlinOctave` took ~20% of the game
// thread while a battle generates its terrain (the battle-start freeze; simpleperf, symbolized
// against the PDB).
//
// Exactness: `engine/tests/recomp_test.cpp` ("game_native perlin:") maps the exe on an x86-64 Linux
// host and runs the ORIGINAL bytes of both functions on the real CPU (the in-repo interpreter has no
// SSE and no call) against these: random and edge inputs (0, -0, negatives, huge values, denormals,
// inf, NaN, random bit patterns), the same output bits and the same untouched fourth float. It
// also runs them over a synthetic table written into the mapped image, which checks that these read
// the tables at run time; the CI-safe pairs come from that run.
//
// Float maths follows the x86 operation order one scalar SSE operation at a time (no fused
// multiply-add, no reassociation). Without a NaN anywhere, IEEE single precision then gives the x86
// bits. A NaN result is computed again with each operation following the SSE NaN rules (the first
// NaN operand, quieted, else the default NaN 0xFFC00000 for an invalid operation), because an ARM
// CPU makes 0x7FC00000 for an invalid operation and prefers a signalling NaN in either operand.

#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/runtime.h"

#pragma STDC FP_CONTRACT OFF

namespace wse::recomp::game_native {

inline constexpr std::uint64_t kRglPerlinVa = 0x1402CB890ULL;        // ?rglPerlin@@YA?AVrglVector4@@MAEBV1@@Z
inline constexpr std::uint64_t kRglPerlinOctaveVa = 0x1402CB710ULL;  // ?rglPerlinOctave@@YA?AVrglVector4@@MMH_NAEBV1@@Z
inline constexpr std::uint64_t kPerlinPermVa = 0x140619970ULL;  // 256 bytes, a permutation of 0..255 (.data)
inline constexpr std::uint64_t kPerlinGradVa = 0x140618D70ULL;  // 256 gradients of 3 floats (.data)
inline constexpr std::uint32_t kOctaveFalloffBits = 0x3F1C28F6U;  // 0.61f, the .rdata constant rglPerlinOctave multiplies by

namespace perlin_detail {

inline std::uint32_t bits(float f) noexcept {
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
inline float from_bits(std::uint32_t u) noexcept {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}
inline bool is_nan(float f) noexcept { return (bits(f) & 0x7FFFFFFFU) > 0x7F800000U; }

// One scalar SSE operation, `a` the destination operand. kX86Nan: the SSE NaN rules.
template <bool kX86Nan>
struct Sse {
    static float nan_of(float a, float b, float r) noexcept {
        if (is_nan(a)) return from_bits(bits(a) | 0x00400000U);
        if (is_nan(b)) return from_bits(bits(b) | 0x00400000U);
        return is_nan(r) ? from_bits(0xFFC00000U) : r;
    }
    static float add(float a, float b) noexcept {
        const float r = a + b;
        return kX86Nan ? nan_of(a, b, r) : r;
    }
    static float sub(float a, float b) noexcept {
        const float r = a - b;
        return kX86Nan ? nan_of(a, b, r) : r;
    }
    static float mul(float a, float b) noexcept {
        const float r = a * b;
        return kX86Nan ? nan_of(a, b, r) : r;
    }
    static float div(float a, float b) noexcept {
        const float r = a / b;
        return kX86Nan ? nan_of(a, b, r) : r;
    }
};

// cvttss2si: truncation; NaN and out of range give 0x80000000.
inline std::int32_t cvttss2si(float v) noexcept {
    if (v >= -2147483648.0F && v < 2147483648.0F) return static_cast<std::int32_t>(v);
    return INT32_MIN;
}

// The fade weight 1 - 3t^2 + 2|t|^3 as the x86 code computes it: `t` in [0, 1) adds the cube,
// `t - 1` subtracts it.
template <bool kX86Nan>
inline float weight(float t, bool upper) noexcept {
    using F = Sse<kX86Nan>;
    const float t2 = F::mul(t, t);
    const float cube = F::mul(F::mul(t2, 2.0F), t);
    const float base = F::sub(1.0F, F::mul(t2, 3.0F));
    return upper ? F::sub(base, cube) : F::add(base, cube);
}

// rglPerlin: acc[0..2] holds the result vector's x, y, z on entry (the x86 code adds to them) and
// the result on return.
template <bool kX86Nan>
inline void perlin_core(float* acc, float scale, const float* pos, const std::uint8_t* perm,
                        const float* grad) noexcept {
    using F = Sse<kX86Nan>;
    const float fx = F::div(F::add(pos[0], 1.0F), scale);
    const float fy = F::div(F::add(pos[1], 1.0F), scale);
    const float fz = F::div(F::add(pos[2], 1.0F), scale);
    const std::int32_t ix = cvttss2si(std::floor(fx));  // the floorf rglPerlin calls
    const std::int32_t iy = cvttss2si(std::floor(fy));
    const std::int32_t iz = cvttss2si(std::floor(fz));
    const auto ux = static_cast<std::uint32_t>(ix);
    const auto uy = static_cast<std::uint32_t>(iy);
    const auto uz = static_cast<std::uint32_t>(iz);
    const std::uint32_t a = perm[ux & 255U];
    const std::uint32_t b = perm[(ux + 1U) & 255U];
    const std::uint32_t aa = perm[(a + uy) & 255U];
    const std::uint32_t ab = perm[(a + uy + 1U) & 255U];
    const std::uint32_t ba = perm[(b + uy) & 255U];
    const std::uint32_t bb = perm[(b + uy + 1U) & 255U];

    const float xf = F::sub(fx, static_cast<float>(ix));
    const float yf = F::sub(fy, static_cast<float>(iy));
    const float zf = F::sub(fz, static_cast<float>(iz));
    const float xf1 = F::sub(xf, 1.0F);
    const float yf1 = F::sub(yf, 1.0F);
    const float zf1 = F::sub(zf, 1.0F);
    const float wx0 = weight<kX86Nan>(xf, false);
    const float wy0 = weight<kX86Nan>(yf, false);
    const float wz0 = weight<kX86Nan>(zf, false);
    const float wx1 = weight<kX86Nan>(xf1, true);
    const float wy1 = weight<kX86Nan>(yf1, true);
    const float wz1 = weight<kX86Nan>(zf1, true);
    const float w00 = F::mul(wy0, wx0);  // x0 y0
    const float w01 = F::mul(wy1, wx0);  // x0 y1
    const float w10 = F::mul(wx1, wy0);  // x1 y0
    const float w11 = F::mul(wy1, wx1);  // x1 y1

    float sx = acc[0];
    float sy = acc[1];
    float sz = acc[2];
    auto corner = [&](float w, float dx, float dy, float dz, std::uint32_t h) {
        const float* g = grad + 3U * perm[h & 255U];
        sx = F::add(F::mul(F::mul(w, dx), g[0]), sx);
        sy = F::add(F::mul(F::mul(w, dy), g[1]), sy);
        sz = F::add(F::mul(F::mul(w, dz), g[2]), sz);
    };
    corner(F::mul(w00, wz0), xf, yf, zf, aa + uz);
    corner(F::mul(w00, wz1), xf, yf, zf1, aa + uz + 1U);
    corner(F::mul(w01, wz0), xf, yf1, zf, ab + uz);
    corner(F::mul(w01, wz1), xf, yf1, zf1, ab + uz + 1U);
    corner(F::mul(w10, wz0), xf1, yf, zf, ba + uz);
    corner(F::mul(w10, wz1), xf1, yf, zf1, ba + uz + 1U);
    corner(F::mul(w11, wz0), xf1, yf1, zf, bb + uz);
    corner(F::mul(w11, wz1), xf1, yf1, zf1, bb + uz + 1U);
    acc[0] = sx;
    acc[1] = sy;
    acc[2] = sz;
}

template <bool kX86Nan>
inline void perlin_octave_core(float* res, float freq, float persistence, std::int32_t octaves, const float* pos,
                               const std::uint8_t* perm, const float* grad) noexcept {
    using F = Sse<kX86Nan>;
    float amp = 1.0F;
    float factor = persistence;  // the first octave only; then 0.61
    float total = 0.0F;
    float sx = 0.0F;
    float sy = 0.0F;
    float sz = 0.0F;
    if (octaves >= 0) {
        for (std::uint32_t n = static_cast<std::uint32_t>(octaves) + 1U; n != 0; --n) {
            const float scale = F::mul(amp, freq);
            float t[3] = {0.0F, 0.0F, 0.0F};
            if (!(scale == 0.0F)) perlin_core<kX86Nan>(t, scale, pos, perm, grad);  // ucomiss: NaN calls
            total = F::add(total, amp);
            sx = F::add(sx, F::mul(t[0], amp));
            sy = F::add(sy, F::mul(t[1], amp));
            sz = F::add(sz, F::mul(t[2], amp));
            amp = F::mul(amp, factor);
            factor = from_bits(kOctaveFalloffBits);
        }
    }
    res[0] = F::div(sx, total);
    res[1] = F::div(sy, total);
    res[2] = F::div(sz, total);
}

}  // namespace perlin_detail

// rglPerlin (VA 0x1402CB890), `rglVector4 rglPerlin(float scale, const rglVector4& pos)`.
// Lattice noise over the 256-entry permutation and gradient tables (both static .data, read only
// by this function; read here through the pointers so a changed table is honoured): the point
// (pos + 1) / scale, floorf and cvttss2si for the cell, the 8 corner gradients
// weighted by 1 - 3t^2 + 2|t|^3 per axis and dotted per component with the offset to the corner.
// The x86 code ADDS the 8 terms to the x, y, z already in its result buffer (the w float is not
// written); `out` is that buffer. Not a leaf: it calls floorf three times, which is pure apart from
// setting errno for a NaN (not done here, as in crt_native's floorf).
inline void perlin(float* out, float scale, const float* pos, const std::uint8_t* perm, const float* grad) noexcept {
    float r[3] = {out[0], out[1], out[2]};
    perlin_detail::perlin_core<false>(r, scale, pos, perm, grad);
    if (perlin_detail::is_nan(r[0]) || perlin_detail::is_nan(r[1]) || perlin_detail::is_nan(r[2])) {
        r[0] = out[0];
        r[1] = out[1];
        r[2] = out[2];
        perlin_detail::perlin_core<true>(r, scale, pos, perm, grad);
    }
    out[0] = r[0];
    out[1] = r[1];
    out[2] = r[2];
}

// rglPerlinOctave (VA 0x1402CB710),
// `rglVector4 rglPerlinOctave(float freq, float persistence, int octaves, bool, const rglVector4& pos)`.
// octaves + 1 octaves (none when octaves < 0): amplitude starts at 1, the scale is amp * freq,
// rglPerlin into a zeroed vector (skipped when the scale is +-0), the sum of noise * amp divided by
// the sum of amp (0/0 = NaN with no octave). The amplitude is multiplied by `persistence` after the
// first octave and by 0.61 after each later one. The bool argument is not read. Writes x, y, z of
// `out` (not w). Not a leaf: it calls rglPerlin, done here by `perlin_core` directly.
inline void perlin_octave(float* out, float freq, float persistence, std::int32_t octaves, const float* pos,
                          const std::uint8_t* perm, const float* grad) noexcept {
    float r[3];
    perlin_detail::perlin_octave_core<false>(r, freq, persistence, octaves, pos, perm, grad);
    if (perlin_detail::is_nan(r[0]) || perlin_detail::is_nan(r[1]) || perlin_detail::is_nan(r[2])) {
        perlin_detail::perlin_octave_core<true>(r, freq, persistence, octaves, pos, perm, grad);
    }
    out[0] = r[0];
    out[1] = r[1];
    out[2] = r[2];
}

// Guest entry points, Win64: rcx = the result buffer (returned in rax), xmm1 = scale / freq,
// xmm2 = persistence, r9d = octaves, [rsp+0x28] = the bool, [rsp+0x30] = &pos (rsp at entry
// points at the return address); r8 = &pos for rglPerlin.
inline void rgl_perlin_call(CpuState& s, const std::uint8_t* perm, const float* grad) noexcept {
    auto* out = reinterpret_cast<float*>(static_cast<std::uintptr_t>(s.gpr[1]));
    const auto* pos = reinterpret_cast<const float*>(static_cast<std::uintptr_t>(s.gpr[8]));
    perlin(out, win64_arg_f32(s, 1), pos, perm, grad);
    win64_return(s, s.gpr[1]);
}

inline void rgl_perlin_octave_call(CpuState& s, const std::uint8_t* perm, const float* grad) noexcept {
    auto* out = reinterpret_cast<float*>(static_cast<std::uintptr_t>(s.gpr[1]));
    std::uint64_t pos_va = 0;
    std::memcpy(&pos_va, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(s.gpr[4] + 0x30U)), 8);
    const auto* pos = reinterpret_cast<const float*>(static_cast<std::uintptr_t>(pos_va));
    perlin_octave(out, win64_arg_f32(s, 1), win64_arg_f32(s, 2), static_cast<std::int32_t>(s.gpr[9] & 0xFFFFFFFFU), pos,
                  perm, grad);
    win64_return(s, s.gpr[1]);
}

inline void rgl_perlin_fn(CpuState* s) {
    rgl_perlin_call(*s, reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(game_build::current().perlin_perm)),
                    reinterpret_cast<const float*>(static_cast<std::uintptr_t>(game_build::current().perlin_grad)));
}

inline void rgl_perlin_octave_fn(CpuState* s) {
    rgl_perlin_octave_call(*s, reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(game_build::current().perlin_perm)),
                           reinterpret_cast<const float*>(static_cast<std::uintptr_t>(game_build::current().perlin_grad)));
}

}  // namespace wse::recomp::game_native
