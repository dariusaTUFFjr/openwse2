// Host versions of the rglTransform maths the skinned meshes run every frame, installed over the
// translated ones with `Runtime::override_function`. On the phone in battle
// rglTransform::transformToParent took ~1.4% of the game thread (from rglMesh::frameMove,
// rglBone::render and rglBone::frameMove) and rglBone::getSkinningTransform ~1% (simpleperf,
// symbolized against the PDB).
//
// An rglTransform is 16 floats: three axis vectors s, f, u (floats 0-2, 4-6, 8-10) and the
// position (12-14); the four w floats (3, 7, 11, 15) are not maths inputs.
//
// Exactness: `engine/tests/game_native_transform_test.inc` maps the exe at its image base on an
// x86-64 Linux host and runs the ORIGINAL bytes of the three functions on the real CPU (the in-repo
// interpreter has no SSE and no call), on a test stack filled with random bytes and with random
// xmm6-xmm15, against these: random and edge inputs (0, -0, denormals, huge values, inf, NaN,
// random bit patterns), result buffers equal to or overlapping the inputs. It compares the
// returned rax, every byte of the inputs, the result, the object and the whole stack window.
//
// Float maths follows the x86 operation order one scalar SSE operation at a time (no fused
// multiply-add, no reassociation). Without a NaN anywhere, IEEE single precision then gives the x86
// bits. NaNs cannot disappear through mulss/addss, so a NaN result means the values are computed
// again with each operation following the SSE NaN rules (the first NaN operand, quieted, else the
// default NaN 0xFFC00000), as game_native_perlin.h does.
//
// Stack: the x86 code saves xmm6-xmm15 below its stack pointer, stores the position (or the third
// axis) in its home slots, and copies an UNINITIALISED stack float into every w it writes. These
// functions write the same bytes to the guest stack and read that float from the same guest
// address, so the w floats, the dead stack and the bone's cached w come out as the translated code
// gives them.

#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <initializer_list>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/runtime.h"

#pragma STDC FP_CONTRACT OFF

namespace wse::recomp::game_native {

inline constexpr std::uint64_t kTransformToParentVa = 0x1402B7330ULL;  // ?transformToParent@rglTransform@@QEBA?AV1@AEBV1@@Z
inline constexpr std::uint64_t kTransformRotationToParentVa =
    0x1402B7680ULL;  // ?transformRotationToParent@rglTransform@@QEBA?AV1@AEBV1@@Z
inline constexpr std::uint64_t kGetSkinningTransformVa = 0x140258980ULL;  // ?getSkinningTransform@rglBone@@QEAAAEBVrglTransform@@XZ
inline constexpr std::uint64_t kRglVector4ZeroVa = 0x140735C00ULL;  // rglVector4::Zero (.bss, set by a static initialiser)
// getSkinningTransform's call of transformRotationToParent returns to this offset in it.
inline constexpr std::uint64_t kSkinningCallReturnOffset = 0x87;

namespace transform_detail {

inline std::uint32_t ld32(std::uint64_t a) noexcept {
    std::uint32_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), 4);
    return v;
}
inline float ldf(std::uint64_t a) noexcept {
    float v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), 4);
    return v;
}
inline void st32(std::uint64_t a, std::uint32_t v) noexcept {
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, 4);
}
inline void stf(std::uint64_t a, float v) noexcept {
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, 4);
}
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
    static float mul(float a, float b) noexcept {
        const float r = a * b;
        return kX86Nan ? nan_of(a, b, r) : r;
    }
};

// (a0 * b0 + a1 * b1) + a2 * b2, every product with the `a` (this transform's) float first.
template <bool kX86Nan>
inline float dot3(float a0, float a1, float a2, float b0, float b1, float b2) noexcept {
    using F = Sse<kX86Nan>;
    return F::add(F::add(F::mul(a0, b0), F::mul(a1, b1)), F::mul(a2, b2));
}

// Output vector k of the 3x3 product: out[j] = (a[j] * b[0] + a[4 + j] * b[1]) + a[8 + j] * b[2]
// with b = the parent's vector k. a: this transform's floats 0-2, 4-6, 8-10.
inline void rotate3(float* out, const float* a, const float* b) noexcept {
    for (int j = 0; j < 3; ++j) out[j] = dot3<false>(a[j], a[4 + j], a[8 + j], b[0], b[1], b[2]);
    if (is_nan(out[0]) || is_nan(out[1]) || is_nan(out[2])) {
        for (int j = 0; j < 3; ++j) out[j] = dot3<true>(a[j], a[4 + j], a[8 + j], b[0], b[1], b[2]);
    }
}

// The prologue's movaps of xmm6-xmm15 below the entry rsp (xmm6 at -0x18, then every 0x10 lower).
inline void save_xmm6_15(const CpuState* s, std::uint64_t entry_rsp) noexcept {
    for (int k = 0; k < 10; ++k) {
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(entry_rsp - 0x18U - 0x10U * k)), s->xmm[6 + k], 16);
    }
}

// The uninitialised [rsp+0xc] float every w is copied from (0xb8-byte frame).
inline std::uint32_t stack_w(std::uint64_t entry_rsp) noexcept { return ld32(entry_rsp - 0xACU); }

// Four floats at a time, in the same order of operations as `dot3`. One operation per function: the
// compiler may then not join a multiply and an add into one with a single rounding.
using Vec4 = float __attribute__((vector_size(16)));
inline Vec4 ld4(std::uint64_t a) noexcept {
    Vec4 v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), 16);
    return v;
}
inline void st4(std::uint64_t a, Vec4 v, float w) noexcept {
    v[3] = w;
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, 16);
}
inline Vec4 add4(Vec4 a, Vec4 b) noexcept { return a + b; }
inline Vec4 mul4(Vec4 a, float b) noexcept { return a * b; }
inline Vec4 rotate4(Vec4 a0, Vec4 a1, Vec4 a2, Vec4 b) noexcept {
    return add4(add4(mul4(a0, b[0]), mul4(a1, b[1])), mul4(a2, b[2]));
}
// Whether x, y or z of a result is NaN, given the sum of all of them (infinities of both signs
// give NaN there too, which only costs time: the caller then takes the exact way).
inline bool nan_xyz(Vec4 sum) noexcept { return is_nan(sum[0] + sum[1] + sum[2]); }

// Whether the result (64 bytes at `r`) and the two inputs overlap neither each other nor the stack
// frame [entry_rsp - 0xB8, entry_rsp + 0x20): the order of loads and stores is then free.
inline bool apart(std::uint64_t r, std::uint64_t a, std::uint64_t b, std::uint64_t entry_rsp) noexcept {
    const auto clear_of = [](std::uint64_t x, std::uint64_t nx, std::uint64_t y, std::uint64_t ny) {
        return x + nx <= y || y + ny <= x;
    };
    const std::uint64_t frame = entry_rsp - 0xB8U;
    return clear_of(r, 64U, a, 64U) && clear_of(r, 64U, b, 64U) && clear_of(r, 64U, frame, 0xD8U) &&
           clear_of(a, 64U, frame, 0xD8U) && clear_of(b, 64U, frame, 0xD8U);
}

}  // namespace transform_detail

// rglTransform::transformToParent (VA 0x1402B7330), a leaf: rcx = this (A), rdx = the result
// buffer (R, returned in rax), r8 = const rglTransform& parent (B). R's axis k is the parent's axis
// k rotated by A's axes; R's position is A's axes times the parent's position, plus A's position:
//   R[4k + j] = (A[j] * B[4k] + A[4 + j] * B[4k + 1]) + A[8 + j] * B[4k + 2]   (k = 0..2)
//   R[12 + j] = ((A[j] * B[12] + A[4 + j] * B[13]) + A[8 + j] * B[14]) + A[12 + j]
// R's four w floats get the stack float. The loads and stores keep the x86 order, so a result
// buffer overlapping A or B gives the x86 result: R[8], R[9] are stored, then A's floats 0, 1, 2,
// 4, 8, 9, 10 and B[2] are read again for axis 0, R[4] is stored, then B[0] is read.
inline void transform_to_parent(const CpuState* s, std::uint64_t r, std::uint64_t a, std::uint64_t b,
                                std::uint64_t entry_rsp) noexcept {
    using namespace transform_detail;
    if (apart(r, a, b, entry_rsp)) {
        const Vec4 a0 = ld4(a), a1 = ld4(a + 16U), a2 = ld4(a + 32U);
        const Vec4 r0 = rotate4(a0, a1, a2, ld4(b));
        const Vec4 r1 = rotate4(a0, a1, a2, ld4(b + 16U));
        const Vec4 r2 = rotate4(a0, a1, a2, ld4(b + 32U));
        const Vec4 r3 = add4(rotate4(a0, a1, a2, ld4(b + 48U)), ld4(a + 48U));
        if (!nan_xyz(add4(add4(r0, r1), add4(r2, r3)))) {
            save_xmm6_15(s, entry_rsp);
            const float w = ldf(entry_rsp - 0xACU);
            stf(entry_rsp + 0x08, r3[0]);  // home slots
            stf(entry_rsp + 0x10, r3[1]);
            stf(entry_rsp + 0x18, r3[2]);
            st4(r, r0, w);
            st4(r + 16U, r1, w);
            st4(r + 32U, r2, w);
            st4(r + 48U, r3, w);
            return;
        }
    }
    save_xmm6_15(s, entry_rsp);
    float av[15];
    for (int i = 0; i < 15; ++i) av[i] = ldf(a + 4U * i);
    const float b1 = ldf(b + 0x4);
    const float b4[3] = {ldf(b + 0x10), ldf(b + 0x14), ldf(b + 0x18)};
    const float b8[3] = {ldf(b + 0x20), ldf(b + 0x24), ldf(b + 0x28)};
    const float b12[3] = {ldf(b + 0x30), ldf(b + 0x34), ldf(b + 0x38)};
    float pos[3];
    for (int j = 0; j < 3; ++j) pos[j] = Sse<false>::add(dot3<false>(av[j], av[4 + j], av[8 + j], b12[0], b12[1], b12[2]), av[12 + j]);
    if (is_nan(pos[0]) || is_nan(pos[1]) || is_nan(pos[2])) {
        for (int j = 0; j < 3; ++j) pos[j] = Sse<true>::add(dot3<true>(av[j], av[4 + j], av[8 + j], b12[0], b12[1], b12[2]), av[12 + j]);
    }
    float r8[3];
    float r4[3];
    rotate3(r8, av, b8);
    rotate3(r4, av, b4);
    stf(entry_rsp + 0x08, pos[0]);  // home slots
    stf(entry_rsp + 0x10, pos[1]);
    stf(entry_rsp + 0x18, pos[2]);
    stf(r + 0x20, r8[0]);
    stf(r + 0x24, r8[1]);
    // Axis 0 reads A's floats 0, 1, 2, 4, 8, 9, 10 and B[2] again, B[0] after R[4]; 5 and 6 and
    // B[1] come from before the stores.
    float a2v[15];
    std::memcpy(a2v, av, sizeof a2v);
    for (int i : {0, 1, 2, 4, 8, 9, 10}) a2v[i] = ldf(a + 4U * i);
    const float b2 = ldf(b + 0x8);
    stf(r + 0x10, r4[0]);
    const float b0 = ldf(b);
    stf(r + 0x14, r4[1]);
    stf(r + 0x18, r4[2]);
    float r0[3];
    const float b0v[3] = {b0, b1, b2};
    rotate3(r0, a2v, b0v);
    const std::uint32_t w = stack_w(entry_rsp);
    stf(r + 0x00, r0[0]);
    stf(r + 0x28, r8[2]);
    stf(r + 0x04, r0[1]);
    stf(r + 0x08, r0[2]);
    st32(r + 0x0C, w);
    st32(r + 0x1C, w);
    st32(r + 0x2C, w);
    stf(r + 0x30, pos[0]);
    stf(r + 0x34, pos[1]);
    stf(r + 0x38, pos[2]);
    st32(r + 0x3C, w);
}

// rglTransform::transformRotationToParent (VA 0x1402B7680), a leaf, same registers: the three
// axes as transformToParent computes them; R's position is copied from rglVector4::Zero (all four
// floats, read at run time; `zero` is its address) and its other w floats get the stack float.
// Load/store order: R[4], R[5] are stored, then B[0] and A[0] are read again for axis 0.
inline void transform_rotation_to_parent(const CpuState* s, std::uint64_t r, std::uint64_t a, std::uint64_t b,
                                         std::uint64_t entry_rsp, std::uint64_t zero) noexcept {
    using namespace transform_detail;
    if (apart(r, a, b, entry_rsp) && (r + 64U <= zero || zero + 16U <= r)) {
        const Vec4 a0 = ld4(a), a1 = ld4(a + 16U), a2 = ld4(a + 32U);
        const Vec4 r0 = rotate4(a0, a1, a2, ld4(b));
        const Vec4 r1 = rotate4(a0, a1, a2, ld4(b + 16U));
        const Vec4 r2 = rotate4(a0, a1, a2, ld4(b + 32U));
        if (!nan_xyz(add4(add4(r0, r1), r2))) {
            save_xmm6_15(s, entry_rsp);
            const float w = ldf(entry_rsp - 0xACU);
            stf(entry_rsp + 0x08, r2[0]);  // home slots
            stf(entry_rsp + 0x10, r2[1]);
            stf(entry_rsp + 0x18, r2[2]);
            st4(r, r0, w);
            st4(r + 16U, r1, w);
            st4(r + 32U, r2, w);
            const Vec4 z = ld4(zero);
            st4(r + 48U, z, z[3]);
            return;
        }
    }
    save_xmm6_15(s, entry_rsp);
    float av[11];
    for (int i = 0; i < 11; ++i) av[i] = ldf(a + 4U * i);
    const float b1 = ldf(b + 0x4);
    const float b2 = ldf(b + 0x8);
    const float b4[3] = {ldf(b + 0x10), ldf(b + 0x14), ldf(b + 0x18)};
    const float b8[3] = {ldf(b + 0x20), ldf(b + 0x24), ldf(b + 0x28)};
    float r8[3];
    float r4[3];
    rotate3(r8, av, b8);
    rotate3(r4, av, b4);
    stf(entry_rsp + 0x08, r8[0]);  // home slots
    stf(entry_rsp + 0x10, r8[1]);
    stf(entry_rsp + 0x18, r8[2]);
    stf(r + 0x10, r4[0]);
    stf(r + 0x14, r4[1]);
    const float b0 = ldf(b);
    av[0] = ldf(a);
    stf(r + 0x18, r4[2]);
    float r0[3];
    const float b0v[3] = {b0, b1, b2};
    rotate3(r0, av, b0v);
    const std::uint32_t w = stack_w(entry_rsp);
    stf(r + 0x00, r0[0]);
    stf(r + 0x04, r0[1]);
    stf(r + 0x08, r0[2]);
    st32(r + 0x0C, w);
    st32(r + 0x1C, w);
    stf(r + 0x20, r8[0]);
    stf(r + 0x24, r8[1]);
    st32(r + 0x30, ld32(zero));
    st32(r + 0x34, ld32(zero + 4));
    stf(r + 0x28, r8[2]);
    st32(r + 0x2C, w);
    st32(r + 0x38, ld32(zero + 8));
    st32(r + 0x3C, ld32(zero + 12));
}

// rglBone::getSkinningTransform (VA 0x140258980): rcx = this (an rglBone); returns
// const rglTransform& (this + 0xC0, the cached skinning transform) in rax. Not a leaf: when the
// dirty byte at +0x100 is set it builds the transpose of the 3x3 axes at +0x00 on its stack (the
// parent; its w floats and position stay unwritten, transformRotationToParent does not read them),
// calls transformRotationToParent on the transform at +0x80 (done here by the native version above,
// with the same stack frame and return address), copies the result's first 12 floats to +0xC0,
// copies the 4 floats at +0xB0 to +0xF0 (the cached position) and clears the dirty byte.
// `zero`: the address of rglVector4::Zero.
inline std::uint64_t get_skinning_transform(const CpuState* s, std::uint64_t bone, std::uint64_t entry_rsp,
                                            std::uint64_t zero) noexcept {
    using namespace transform_detail;
    if (*reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(bone + 0x100)) == 0) {
        // Pair with the release barrier before clearing the dirty byte below so ARM64 never
        // observes the cleared flag ahead of the cached matrix + position at +0xC0..+0xFC.
        std::atomic_thread_fence(std::memory_order_acquire);
        return bone + 0xC0;
    }
    const std::uint64_t parent = entry_rsp - 0x88;
    const std::uint64_t result = entry_rsp - 0x48;
    static constexpr std::uint8_t kTranspose[9][2] = {{0x00, 0x00}, {0x04, 0x10}, {0x08, 0x20}, {0x14, 0x14}, {0x10, 0x04},
                                                      {0x20, 0x08}, {0x18, 0x24}, {0x28, 0x28}, {0x24, 0x18}};
    for (const auto& t : kTranspose) st32(parent + t[0], ld32(bone + t[1]));
    const std::uint64_t ret = kGetSkinningTransformVa + kSkinningCallReturnOffset;
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(entry_rsp - 0xB0)), &ret, 8);
    transform_rotation_to_parent(s, result, bone + 0x80, parent, entry_rsp - 0xB0, zero);
    for (std::uint64_t i = 0; i < 0x30; i += 4) st32(bone + 0xC0 + i, ld32(result + i));
    const std::uint32_t p0 = ld32(bone + 0xB0);
    st32(bone + 0xF0, p0);
    st32(bone + 0xF4, ld32(bone + 0xB4));
    st32(bone + 0xF8, ld32(bone + 0xB8));
    st32(bone + 0xFC, ld32(bone + 0xBC));
    std::atomic_thread_fence(std::memory_order_release);
    *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(bone + 0x100)) = 0;
    return bone + 0xC0;
}

// GuestFns (Win64 convention; the result buffer is also returned in rax).
inline void transform_to_parent_fn(CpuState* s) {
    transform_to_parent(s, s->gpr[2], s->gpr[1], s->gpr[8], s->gpr[4]);
    win64_return(*s, s->gpr[2]);
}
inline void transform_rotation_to_parent_fn(CpuState* s) {
    transform_rotation_to_parent(s, s->gpr[2], s->gpr[1], s->gpr[8], s->gpr[4], game_build::current().vec4_zero);
    win64_return(*s, s->gpr[2]);
}
inline void get_skinning_transform_fn(CpuState* s) {
    win64_return(*s, get_skinning_transform(s, s->gpr[1], s->gpr[4], game_build::current().vec4_zero));
}

}  // namespace wse::recomp::game_native
