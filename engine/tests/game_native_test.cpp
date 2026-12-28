// The native game function tests (game_native_*.h): each host version against the exe's own x86
// bytes on x86-64 Linux, plus CI-safe pairs. Their own translation unit: inside recomp_test.cpp the
// compiler ran out of memory in WSL (clang killed at 3.6 GB, 2026-12-12).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/crt_native.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/game_native_collide.h"
#include "wse/recomp/game_native_misc.h"
#include "wse/recomp/game_native_party.h"
#include "wse/recomp/game_native_perlin.h"
#include "wse/recomp/game_native_quad.h"
#include "wse/recomp/game_native_transform.h"
#include "wse/recomp/pe_image.h"
#include "wse/recomp/runtime.h"
#if defined(__x86_64__) && defined(__linux__)
#include <sys/mman.h>
#endif

namespace {

using namespace wse::recomp;

int g_failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::printf("FAIL  %s\n", what);
    }
}
[[maybe_unused]] void expect(bool condition, const std::string& what) { expect(condition, what.c_str()); }

void run_all() {
    // game_native perlin: rglPerlin / rglPerlinOctave (game_native_perlin.h) give the x86 bits.
    {
        namespace gn = wse::recomp::game_native;
        auto fbits = [](float f) {
            std::uint32_t u;
            std::memcpy(&u, &f, 4);
            return u;
        };
        auto fval = [](std::uint32_t u) {
            float f;
            std::memcpy(&f, &u, 4);
            return f;
        };
        // A synthetic table (exact in float); the pairs below come from the original x86 bytes run
        // over this table written into the mapped exe.
        std::uint8_t syn_perm[256];
        float syn_grad[768];
        for (std::uint32_t i = 0; i < 256; ++i) syn_perm[i] = static_cast<std::uint8_t>((i * 167U + 13U) & 255U);
        for (std::uint32_t i = 0; i < 768; ++i) {
            syn_grad[i] = static_cast<float>(static_cast<int>((i * 37U) % 101U) - 50) / 64.0F;
        }
        alignas(16) std::uint64_t stack[8] = {};
        float pos[4] = {0, 0, 0, 0};
        float out[4] = {0, 0, 0, 0};
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        auto run_perlin = [&](float scale, float x, float y, float z, float acc) {
            pos[0] = x, pos[1] = y, pos[2] = z, pos[3] = 7.0F;
            out[0] = acc, out[1] = acc, out[2] = acc, out[3] = fval(0x7F812345U);
            CpuState st{};
            stack[0] = 0x140001234ULL;
            st.gpr[4] = va(&stack[0]);
            st.gpr[1] = va(out);
            st.gpr[8] = va(pos);
            std::memcpy(st.xmm[1], &scale, 4);
            gn::rgl_perlin_call(st, syn_perm, syn_grad);
            return st.rip == 0x140001234ULL && st.gpr[4] == va(&stack[1]) && st.gpr[0] == va(out) &&
                   fbits(out[3]) == 0x7F812345U;
        };
        auto run_octave = [&](float freq, float pers, std::int32_t oct, float x, float y, float z) {
            pos[0] = x, pos[1] = y, pos[2] = z, pos[3] = 7.0F;
            out[0] = 5.0F, out[1] = 5.0F, out[2] = 5.0F, out[3] = fval(0x7F812345U);
            CpuState st{};
            stack[0] = 0x140001234ULL;
            stack[5] = 1;         // the bool
            stack[6] = va(pos);   // [rsp+0x30]
            st.gpr[4] = va(&stack[0]);
            st.gpr[1] = va(out);
            st.gpr[9] = 0xFFFFFFFF00000000ULL | static_cast<std::uint32_t>(oct);
            std::memcpy(st.xmm[1], &freq, 4);
            std::memcpy(st.xmm[2], &pers, 4);
            gn::rgl_perlin_octave_call(st, syn_perm, syn_grad);
            return st.rip == 0x140001234ULL && st.gpr[4] == va(&stack[1]) && st.gpr[0] == va(out) &&
                   fbits(out[3]) == 0x7F812345U;
        };
        auto out_is = [&](std::uint32_t x, std::uint32_t y, std::uint32_t z) {
            return fbits(out[0]) == x && fbits(out[1]) == y && fbits(out[2]) == z;
        };
        expect(run_perlin(0x1p+4F, 0x1.ap+1F, -0x1.ep+2F, 0x1.908p+6F, 0x0p+0F) &&
                   out_is(0xBD22D9CAU, 0xBE00BFC3U, 0xBD61AF5EU) &&
                   run_perlin(0x1.8p+1F, 0x1.99999ap-2F, -0x1.333334p-2F, 0x1.ccccccp-1F, 0x0p+0F) &&
                   out_is(0x3D769548U, 0xBCC8F59BU, 0xBD91659CU),
               "game_native perlin: rglPerlin gives the x86 bits, returns the buffer and leaves its w alone");
        expect(run_perlin(0x1.2cp+5F, -0x1.34ap+10F, 0x1.6p+6F, -0x1.8p-1F, 0x1p-1F) &&
                   out_is(0x3EF864CAU, 0x3F26B752U, 0x3F00E90BU),
               "game_native perlin: rglPerlin adds to the x, y, z already in its result buffer");
        expect(run_perlin(0x0p+0F, 0x1p+0F, 0x1p+1F, 0x1.8p+1F, 0x0p+0F) && out_is(0xFFC00000U, 0xFFC00000U, 0xFFC00000U),
               "game_native perlin: a zero scale gives the x86 default NaN 0xFFC00000");
        expect(run_octave(0x1.47ae14p-7F, 0x1p-1F, 5, 0x1.ecp+6F, 0x1.6cp+5F, -0x1.2c4p+8F) &&
                   out_is(0xBB53CE09U, 0x3BC7FC99U, 0xBC7105C9U) &&
                   run_octave(0x1.2f1aap-5F, 0x1.99999ap-1F, 0, -0x1.49999ap+3F, 0x1.4b3334p+4F, 0x1.e1999ap+4F) &&
                   out_is(0x39426D00U, 0x3C908E96U, 0x3DB3089EU),
               "game_native perlin: rglPerlinOctave gives the x86 bits (pos from [rsp+0x30])");
        expect(run_octave(0x0p+0F, 0x1p-1F, 3, 0x1p+0F, 0x1p+1F, 0x1.8p+1F) && out_is(0U, 0U, 0U) &&
                   run_octave(0x1.47ae14p-6F, 0x1p-1F, -1, 0x1p+0F, 0x1p+1F, 0x1.8p+1F) &&
                   out_is(0xFFC00000U, 0xFFC00000U, 0xFFC00000U),
               "game_native perlin: rglPerlinOctave skips a zero scale; no octave gives 0/0 = 0xFFC00000");

#if defined(__x86_64__) && defined(__linux__)
        // The original bytes on this CPU: the exe mapped anywhere (both functions and floorf address
        // the image only RIP-relative), called with the Win64 convention.
        const char* perlin_root = std::getenv("WSE_WARBAND_ROOT");
        const std::string perlin_exe =
            std::string(perlin_root != nullptr ? perlin_root : "/mnt/c/GOG Games/Mount and Blade - Warband") +
            "/mb_warband_wse2_x64.exe";
        std::ifstream perlin_in(perlin_exe, std::ios::binary);
        const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(perlin_in)), std::istreambuf_iterator<char>());
        PeImage img;
        std::string err;
        void* map = MAP_FAILED;
        std::size_t map_size = 0;
        if (!file.empty() && parse_pe(file.data(), file.size(), img, &err) && img.image_base == 0x140000000ULL) {
            map_size = (img.size_of_image + 0xFFFU) & ~static_cast<std::size_t>(0xFFF);
            map = mmap(nullptr, map_size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        }
        auto* image = static_cast<std::uint8_t*>(map);
        auto at = [&](std::uint64_t v) { return image + (v - 0x140000000ULL); };
        static constexpr std::uint8_t kOctaveHead[] = {0x48, 0x8B, 0xC4, 0x53, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00};
        static constexpr std::uint8_t kPerlinHead[] = {0x48, 0x8B, 0xC4, 0x53, 0x55, 0x56, 0x57, 0x41, 0x56};
        static constexpr std::uint8_t kFloorNanPath[] = {0xC7, 0x44, 0x24, 0x40, 0x01, 0x00, 0x00, 0x00};
        if (map != MAP_FAILED && map_pe_sections(file.data(), file.size(), img, image) &&
            std::memcmp(at(gn::kRglPerlinOctaveVa), kOctaveHead, sizeof kOctaveHead) == 0 &&
            std::memcmp(at(gn::kRglPerlinVa), kPerlinHead, sizeof kPerlinHead) == 0 &&
            std::memcmp(at(0x1404D8D46ULL), kFloorNanPath, sizeof kFloorNanPath) == 0) {
            // floorf's NaN path calls the CRT error handler (errno, Windows TLS): jump to its plain
            // return of the NaN instead. The caller only truncates that NaN to 0x80000000.
            at(0x1404D8D46ULL)[0] = 0xEB;
            at(0x1404D8D46ULL)[1] = 0x41;
            using PerlinX86 = float* (__attribute__((ms_abi)) *)(float*, float, const float*);
            using OctaveX86 = float* (__attribute__((ms_abi)) *)(float*, float, float, std::int32_t, bool, const float*);
            const auto x86_perlin = reinterpret_cast<PerlinX86>(at(gn::kRglPerlinVa));
            const auto x86_octave = reinterpret_cast<OctaveX86>(at(gn::kRglPerlinOctaveVa));
            const auto* perm = at(gn::kPerlinPermVa);
            const auto* grad = reinterpret_cast<const float*>(at(gn::kPerlinGradVa));

            std::uint64_t rng = 0x9E3779B97F4A7C15ULL;
            auto next = [&]() {
                rng += 0x9E3779B97F4A7C15ULL;
                std::uint64_t z = rng;
                z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
                z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
                return z ^ (z >> 31);
            };
            auto uni = [&](float lo, float hi) {
                return lo + (hi - lo) * static_cast<float>(static_cast<double>(next() >> 11) * 0x1.0p-53);
            };
            static constexpr std::uint32_t kEdge[] = {
                0x00000000U, 0x80000000U, 0x3F800000U, 0xBF800000U, 0x00000001U, 0x80000001U, 0x007FFFFFU,
                0x7F7FFFFFU, 0xFF7FFFFFU, 0x7F800000U, 0xFF800000U, 0x7FC00000U, 0xFFC00000U, 0x7F800001U,
                0xFFA00005U, 0x4F000000U, 0xCF000000U, 0x4EFFFFFFU, 0xCF000001U, 0x3F7FFFFFU, 0xBF7FFFFFU,
                0x4B000000U, 0xCB000000U, 0x3EFFFFFFU, 0x42C80000U, 0xC2C80000U};
            auto pick = [&]() -> float {
                switch (next() % 8U) {
                    case 0: return fval(kEdge[next() % (sizeof kEdge / 4)]);
                    case 1: return fval(static_cast<std::uint32_t>(next()));  // any bits
                    case 2: return uni(-2.0F, 2.0F);
                    case 3: return uni(-1.0e6F, 1.0e6F);
                    case 4: return static_cast<float>(static_cast<std::int32_t>(next() % 4001U) - 2000);
                    default: return uni(-3000.0F, 3000.0F);
                }
            };
            auto pick_scale = [&]() -> float {
                switch (next() % 6U) {
                    case 0: return pick();
                    case 1: return uni(0.001F, 2.0F);
                    default: return uni(1.0F, 400.0F);
                }
            };
            std::uint64_t compared = 0;
            std::uint64_t mismatches = 0;
            std::uint64_t nan_results = 0;
            auto run_both_perlin = [&](const std::uint8_t* pm, const float* gr, float scale, const float* p, float acc,
                                       float* x86_out, float* nat_out) {
                alignas(16) float a[4] = {acc, acc, acc, fval(0x7F812345U)};
                std::memcpy(x86_out, a, 16);
                std::memcpy(nat_out, a, 16);
                float* r = x86_perlin(x86_out, scale, p);
                gn::perlin(nat_out, scale, p, pm, gr);
                return r == x86_out;
            };
            for (int i = 0; i < 300000; ++i) {
                alignas(16) float p[4] = {pick(), pick(), pick(), 0.0F};
                const float scale = pick_scale();
                const float acc = (next() % 4U) == 0 ? pick() : 0.0F;
                alignas(16) float xo[4];
                alignas(16) float no[4];
                const bool ret_ok = run_both_perlin(perm, grad, scale, p, acc, xo, no);
                ++compared;
                if (!ret_ok || std::memcmp(xo, no, 16) != 0) {
                    if (mismatches < 5) {
                        std::printf("  perlin MISMATCH scale=%08x p=%08x %08x %08x acc=%08x x86=%08x %08x %08x %08x native=%08x %08x %08x %08x\n",
                                    fbits(scale), fbits(p[0]), fbits(p[1]), fbits(p[2]), fbits(acc), fbits(xo[0]), fbits(xo[1]),
                                    fbits(xo[2]), fbits(xo[3]), fbits(no[0]), fbits(no[1]), fbits(no[2]), fbits(no[3]));
                    }
                    ++mismatches;
                }
                if (std::isnan(xo[0]) || std::isnan(xo[1]) || std::isnan(xo[2])) ++nan_results;
            }
            for (int i = 0; i < 40000; ++i) {
                alignas(16) float p[4] = {pick(), pick(), pick(), 0.0F};
                const float freq = (next() % 4U) == 0 ? pick() : uni(0.002F, 0.2F);
                const float pers = (next() % 4U) == 0 ? pick() : uni(0.0F, 1.0F);
                const std::int32_t oct = (next() % 16U) == 0 ? (next() % 2U == 0 ? INT32_MIN : -1)
                                                              : static_cast<std::int32_t>(next() % 12U) - 1;
                alignas(16) float xo[4] = {5.0F, 5.0F, 5.0F, fval(0x7F812345U)};
                alignas(16) float no[4] = {5.0F, 5.0F, 5.0F, fval(0x7F812345U)};
                float* r = x86_octave(xo, freq, pers, oct, true, p);
                gn::perlin_octave(no, freq, pers, oct, p, perm, grad);
                ++compared;
                if (r != xo || std::memcmp(xo, no, 16) != 0) {
                    if (mismatches < 10) {
                        std::printf("  octave MISMATCH freq=%08x pers=%08x oct=%d p=%08x %08x %08x x86=%08x %08x %08x native=%08x %08x %08x\n",
                                    fbits(freq), fbits(pers), oct, fbits(p[0]), fbits(p[1]), fbits(p[2]), fbits(xo[0]),
                                    fbits(xo[1]), fbits(xo[2]), fbits(no[0]), fbits(no[1]), fbits(no[2]));
                    }
                    ++mismatches;
                }
                if (std::isnan(xo[0]) || std::isnan(xo[1]) || std::isnan(xo[2])) ++nan_results;
            }
            // The synthetic table written into the image: the x86 code reads it at run time too.
            std::memcpy(at(gn::kPerlinPermVa), syn_perm, sizeof syn_perm);
            std::memcpy(at(gn::kPerlinGradVa), syn_grad, sizeof syn_grad);
            for (int i = 0; i < 20000; ++i) {
                alignas(16) float p[4] = {uni(-500.0F, 500.0F), uni(-500.0F, 500.0F), uni(-500.0F, 500.0F), 0.0F};
                alignas(16) float xo[4];
                alignas(16) float no[4];
                const bool ret_ok = run_both_perlin(syn_perm, syn_grad, uni(1.0F, 64.0F), p, 0.0F, xo, no);
                ++compared;
                if (!ret_ok || std::memcmp(xo, no, 16) != 0) ++mismatches;
            }
            std::printf("  game_native perlin: %llu inputs compared against the exe's x86 bytes, %llu mismatches (%llu NaN results)\n",
                        static_cast<unsigned long long>(compared), static_cast<unsigned long long>(mismatches),
                        static_cast<unsigned long long>(nan_results));
            expect(mismatches == 0, "game_native perlin: rglPerlin/rglPerlinOctave match the exe's x86 bytes bit for bit");
        } else {
            std::printf("  SKIP game_native perlin: %s not found or not the expected build\n", perlin_exe.c_str());
        }
        if (map != MAP_FAILED) munmap(map, map_size);
#else
        std::printf("  SKIP game_native perlin: the x86 comparison needs an x86-64 Linux host\n");
#endif
    }
    // game_native quad: mbGame::getQuadAtPosition (0x1400DCE80) and rglQuad::contains (0x1402D5E40)
    // of game_native_quad.h. CI: pairs on a fixed fake world, captured from the exe run below. Local
    // (x86-64 Linux with the exe): the ORIGINAL bytes, mapped at the image base and run on the CPU,
    // against the native versions on random fake worlds laid out at the offsets the x86 code reads.
    {
        namespace gq = wse::recomp::game_native;
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        auto put = [](std::uint64_t a, auto v) {
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, sizeof(v));
        };
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        struct QuadWorld {
            std::vector<std::uint64_t> ents;                // 0x140 bytes per fake body part
            std::vector<std::vector<std::uint64_t>> lists;  // per cell (x * cy + y): the entries
            std::vector<std::vector<std::uint8_t>> rows;    // per x: cy cells of 0x38 bytes
            std::vector<std::uint64_t> row_ptrs;
            std::vector<std::uint64_t> grid = std::vector<std::uint64_t>(6, 0);  // 0x30 bytes
            int cx = 1;
            int cy = 1;
            [[nodiscard]] std::uint64_t ent(std::size_t i) const {
                return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(ents.data())) + i * 0x140U;
            }
        };
        auto start = [](QuadWorld& w, int cx, int cy, std::size_t n) {
            w.cx = cx;
            w.cy = cy;
            w.ents.assign(n * (0x140U / 8U), 0);
            w.lists.assign(static_cast<std::size_t>(cx * cy), {});
        };
        // +0 vtable, +0x10 type, +0x14 flags, +0x38/+0x48 min/max bound (from the vertices),
        // +0x58 vertices (16 bytes each), +0xE0 area, +0x128 vertex count.
        auto set_ent = [&](QuadWorld& w, std::size_t i, std::uint64_t vt, std::int32_t type, std::uint32_t flags,
                           const std::vector<float>& xy, std::int32_t n, float area) {
            const std::uint64_t e = w.ent(i);
            put(e, vt);
            put(e + 0x10, type);
            put(e + 0x14, flags);
            float lo[2] = {inf, inf};
            float hi[2] = {-inf, -inf};
            for (std::size_t k = 0; k + 1 < xy.size(); k += 2) {
                put(e + 0x58 + 8 * k, xy[k]);
                put(e + 0x5C + 8 * k, xy[k + 1]);
                for (std::size_t c = 0; c < 2; ++c) {
                    lo[c] = xy[k + c] < lo[c] ? xy[k + c] : lo[c];
                    hi[c] = xy[k + c] > hi[c] ? xy[k + c] : hi[c];
                }
            }
            put(e + 0x38, lo[0]);
            put(e + 0x3C, lo[1]);
            put(e + 0x48, hi[0]);
            put(e + 0x4C, hi[1]);
            put(e + 0xE0, area);
            put(e + 0x128, n);
        };
        // The grid: int count[2] +0x08, float origin[2] +0x10, float cell[2] +0x20, rows +0x28; a cell
        // starts with the begin/end pointers of its std::vector (the rest is filler).
        auto finish = [&](QuadWorld& w, float ox, float oy, float sx, float sy) {
            w.rows.assign(static_cast<std::size_t>(w.cx), std::vector<std::uint8_t>(static_cast<std::size_t>(w.cy) * 0x38U, 0xCD));
            w.row_ptrs.assign(static_cast<std::size_t>(w.cx), 0);
            for (int x = 0; x < w.cx; ++x) {
                w.row_ptrs[x] = va(w.rows[x].data());
                for (int y = 0; y < w.cy; ++y) {
                    const std::vector<std::uint64_t>& l = w.lists[x * w.cy + y];
                    const std::uint64_t c = w.row_ptrs[x] + 0x38U * static_cast<std::uint64_t>(y);
                    put(c, va(l.data()));
                    put(c + 8, va(l.data()) + 8U * l.size());
                }
            }
            const std::uint64_t g = va(w.grid.data());
            put(g + 0x08, w.cx);
            put(g + 0x0C, w.cy);
            put(g + 0x10, ox);
            put(g + 0x14, oy);
            put(g + 0x20, sx);
            put(g + 0x24, sy);
            put(g + 0x28, va(w.row_ptrs.data()));
        };
        // A 3x3 grid of 10x10 cells from (0, 0); cell [1][1] holds a type < 0 square, a square under
        // the 0.04 area, a flagged square and quad 0; cell [2][1] holds quad 1. Quad 5 has no vertices.
        auto fixed_world = [&](QuadWorld& w, std::uint64_t vt) {
            start(w, 3, 3, 6);
            set_ent(w, 0, vt, 0, 0, {1, 1, 9, 1, 9, 9, 1, 9}, 4, 64.0F);
            set_ent(w, 1, vt, 0, 0, {11, 1, 19, 1, 19, 9, 11, 9}, 4, 64.0F);
            set_ent(w, 2, vt, 0, 0, {0, 0, 5, 0, 5, 5, 0, 5}, 4, 0.01F);
            set_ent(w, 3, vt, -1, 0, {0, 0, 10, 0, 10, 10, 0, 10}, 4, 100.0F);
            set_ent(w, 4, vt, 0, 0x100, {0, 0, 10, 0, 10, 10, 0, 10}, 4, 100.0F);
            set_ent(w, 5, vt, 0, 0, {0, 0, 10, 0, 10, 10, 0, 10}, 0, 100.0F);
            w.lists[1 * 3 + 1] = {w.ent(3), w.ent(2), w.ent(4), w.ent(0)};
            w.lists[2 * 3 + 1] = {w.ent(1)};
            finish(w, 0, 0, 10, 10);
        };
        struct FixedCase {
            float x, y;
            int hint, want;  // entity indexes, -1 = null
        };
        const FixedCase fixed_cases[] = {{5, 5, -1, 0},  {1, 1, -1, 0},   {9.5F, 5, -1, -1}, {15, 5, -1, 1},
                                         {-1, 5, -1, -1}, {5, 5, 1, 0},   {15, 5, 1, 1},     {nan, 5, -1, -1},
                                         {5, 5, 2, 0},   {5, 5, 3, 3},    {5, 9.25F, -1, -1}};
        // run_get(pos, hint) -> rax; run_contains(quad, pos) -> rax.
        auto fixed_ok = [&](const QuadWorld& w, auto&& run_get, auto&& run_contains) {
            bool ok = true;
            for (const FixedCase& c : fixed_cases) {
                const float p[2] = {c.x, c.y};
                const std::uint64_t got = run_get(va(p), c.hint < 0 ? 0 : w.ent(static_cast<std::size_t>(c.hint)));
                if (got != (c.want < 0 ? 0 : w.ent(static_cast<std::size_t>(c.want)))) {
                    ok = false;
                    std::printf("FAIL  game_native quad: (%g, %g) hint %d gave %llx, entity 0 is %llx\n", static_cast<double>(c.x),
                                static_cast<double>(c.y), c.hint, static_cast<unsigned long long>(got),
                                static_cast<unsigned long long>(w.ent(0)));
                }
            }
            const float out[2] = {5.0F, 0.5F};
            const float in[2] = {5.0F, 5.0F};
            const float corner[2] = {1.0F, 1.0F};
            const float edge[2] = {9.0F, 4.0F};
            const std::uint64_t r[5] = {run_contains(w.ent(0), va(out)), run_contains(w.ent(0), va(in)),
                                        run_contains(w.ent(0), va(corner)), run_contains(w.ent(0), va(edge)),
                                        run_contains(w.ent(5), va(out)) & 0xFFU};
            if (r[0] != 0U || r[1] != 1U || r[2] != 1U || r[3] != 1U || r[4] != 1U) {
                ok = false;
                std::printf("FAIL  game_native quad: contains gave %llx %llx %llx %llx %llx\n", static_cast<unsigned long long>(r[0]),
                            static_cast<unsigned long long>(r[1]), static_cast<unsigned long long>(r[2]),
                            static_cast<unsigned long long>(r[3]), static_cast<unsigned long long>(r[4]));
            }
            return ok;
        };
        // A GuestFn called as from guest code; checks the return VA pop and, for getQuadAtPosition,
        // rcx stored in the home slot.
        auto native_fn = [&](GuestFn fn, std::uint64_t rcx, std::uint64_t rdx, std::uint64_t r8, std::uint64_t rax_in,
                             bool* ok) {
            alignas(16) std::uint64_t gs[4] = {0, 0x140001234ULL, 0, 0};
            CpuState st{};
            st.gpr[0] = rax_in;
            st.gpr[1] = rcx;
            st.gpr[2] = rdx;
            st.gpr[8] = r8;
            st.gpr[4] = va(&gs[1]);
            fn(&st);
            *ok = st.rip == 0x140001234ULL && st.gpr[4] == va(&gs[2]) &&
                  (fn != &gq::get_quad_at_position_fn || gs[2] == rcx);
            return st.gpr[0];
        };
        {
            alignas(16) std::uint64_t fake_vt[16] = {};
            fake_vt[9] = gq::kGetMinBoundVa;
            fake_vt[10] = gq::kGetMaxBoundVa;
            QuadWorld w;
            fixed_world(w, va(fake_vt));
            const std::uint64_t slot = va(w.grid.data());
            const bool pairs = fixed_ok(
                w, [&](std::uint64_t pos, std::uint64_t hint) { return gq::get_quad_at_position(nullptr, va(&slot), pos, hint); },
                [&](std::uint64_t q, std::uint64_t pos) {
                    bool ok = false;
                    const std::uint64_t rax = native_fn(&gq::quad_contains_fn, q, pos, 0, 0, &ok);
                    return ok ? rax : ~0ULL;
                });
            const float in[2] = {5.0F, 5.0F};
            bool ok = false;
            expect(pairs && native_fn(&gq::quad_contains_fn, w.ent(5), va(in), 0, 0xABCDEF00ULL, &ok) == 0xABCDEF01ULL && ok,
                   "game_native quad: getQuadAtPosition/contains give the results captured from the exe");
        }
#if defined(__x86_64__) && defined(__linux__)
        {
            std::vector<std::string> paths;
            if (const char* root = std::getenv("WSE_WARBAND_ROOT"); root != nullptr) {
                paths.push_back(std::string(root) + "/mb_warband_wse2_x64.exe");
            }
            paths.push_back("/mnt/c/GOG Games/Mount and Blade - Warband/mb_warband_wse2_x64.exe");
            std::vector<std::uint8_t> exe;
            for (const std::string& path : paths) {
                std::ifstream in(path, std::ios::binary);
                if (in) {
                    exe.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                    break;
                }
            }
            PeImage img;
            std::string err;
            void* map = MAP_FAILED;
            const char* skip = nullptr;
            if (exe.empty()) {
                skip = "the exe is not installed";
            } else if (!parse_pe(exe.data(), exe.size(), img, &err) || img.image_base != 0x140000000ULL) {
                skip = "the exe did not parse";
            } else {
                void* const want = reinterpret_cast<void*>(static_cast<std::uintptr_t>(img.image_base));
                map = mmap(want, img.size_of_image, PROT_READ | PROT_WRITE | PROT_EXEC,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
                if (map != want) {
                    if (map != MAP_FAILED) {
                        munmap(map, img.size_of_image);
                    }
                    map = MAP_FAILED;
                    skip = "the image base is taken";
                } else if (!map_pe_sections(exe.data(), exe.size(), img, static_cast<std::uint8_t*>(map))) {
                    skip = "the sections did not map";
                }
            }
            auto at = [](std::uint64_t a) { return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)); };
            constexpr std::uint64_t kQuadVt = 0x140567120ULL;    // ??_7rglQuad@@6B@
            constexpr std::uint64_t kSphereVt = 0x14056ADA0ULL;  // ??_7rglSphere@@6B@
            constexpr std::uint64_t kChkstk = 0x14049E2F0ULL;    // __chkstk
            if (skip == nullptr) {
                static constexpr std::uint8_t kHead[7] = {0x48, 0x89, 0x4C, 0x24, 0x08, 0x41, 0x55};
                static constexpr std::uint8_t kMin[5] = {0x48, 0x8D, 0x41, 0x38, 0xC3};
                static constexpr std::uint8_t kMax[5] = {0x48, 0x8D, 0x41, 0x48, 0xC3};
                std::uint64_t slots[4] = {};
                std::memcpy(&slots[0], at(kQuadVt + 0x48), 16);
                std::memcpy(&slots[2], at(kSphereVt + 0x48), 16);
                if (std::memcmp(at(gq::kGetQuadAtPositionVa), kHead, 7) != 0 || std::memcmp(at(gq::kGetMinBoundVa), kMin, 5) != 0 ||
                    std::memcmp(at(gq::kGetMaxBoundVa), kMax, 5) != 0 || std::memcmp(at(0x140577320ULL), &gq::kMinQuadAreaBits, 4) != 0 ||
                    slots[0] != gq::kGetMinBoundVa || slots[1] != gq::kGetMaxBoundVa || slots[2] != gq::kGetMinBoundVa ||
                    slots[3] != gq::kGetMaxBoundVa || *static_cast<const std::uint8_t*>(at(kChkstk)) != 0x48) {
                    skip = "a different exe build";
                }
            }
            if (skip != nullptr) {
                std::printf("SKIP  game_native quad: %s; the exe comparison did not run\n", skip);
            } else {
                // __chkstk only probes the 64 KB frame's pages (reading the TEB through gs, which
                // Linux does not set up): made a plain ret.
                *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(kChkstk)) = 0xC3;
                // crt_native memcpy: the r9 it leaves is the x86 memcpy's (rglFormat reads r9 as the
                // string for a mod text's stray "% s"). The exe's own memcpy runs here over sizes,
                // alignments and overlaps; __favor is 0 in the unstarted image, as with the
                // emulated CPU (no ERMS), so it takes the same path as in the game.
                {
                    static constexpr std::uint8_t kMemcpyHead[12] = {0x4C, 0x8B, 0xD9, 0x4C, 0x8B, 0xD2,
                                                                     0x49, 0x83, 0xF8, 0x10, 0x0F, 0x86};
                    const auto* text = static_cast<const std::uint8_t*>(map);
                    const std::uint8_t* found = std::search(text, text + img.size_of_image, kMemcpyHead, kMemcpyHead + 12);
                    std::size_t checked = 0;
                    std::size_t bad = 0;
                    if (found != text + img.size_of_image) {
                        const void* fn = found;
                        alignas(16) static std::uint8_t buf[4096];
                        for (std::uint64_t n = 0; n <= 300U; ++n) {
                            for (std::uint64_t d = 0; d < 8U; ++d) {
                                for (std::int64_t delta : {-700, -9, -3, 3, 9, 700}) {
                                    const std::uint64_t dst = va(buf) + 1024U + d;
                                    const std::uint64_t src = dst + static_cast<std::uint64_t>(delta);
                                    std::uint64_t r9 = 0;
                                    __asm__ volatile(
                                        "mov %[dst], %%rcx\n\tmov %[src], %%rdx\n\tmov %[n], %%r8\n\t"
                                        "mov $0x5555555555555555, %%r9\n\tsub $160, %%rsp\n\tcall *%[fn]\n\t"
                                        "add $160, %%rsp\n\tmov %%r9, %[r9]"
                                        : [r9] "=r"(r9)
                                        : [dst] "r"(dst), [src] "r"(src), [n] "r"(n), [fn] "r"(fn)
                                        : "rax", "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc");
                                    ++checked;
                                    if (r9 != crt_native::memcpy_r9(dst, src, n) && ++bad <= 5) {
                                        std::printf("MISMATCH crt_native memcpy r9: n %llu dst&7 %llu delta %lld exe %llx native %llx\n",
                                                    static_cast<unsigned long long>(n), static_cast<unsigned long long>(d),
                                                    static_cast<long long>(delta), static_cast<unsigned long long>(r9),
                                                    static_cast<unsigned long long>(crt_native::memcpy_r9(dst, src, n)));
                                    }
                                }
                            }
                        }
                    }
                    expect(checked > 10000U && bad == 0U,
                           "crt_native memcpy: leaves the exe memcpy's r9 for every size, alignment and overlap");
                    // memset: the native function's rcx rdx r8 r9 r11 against the exe's.
                    static constexpr std::uint8_t kMemsetHead[7] = {0x4C, 0x8B, 0xD9, 0x49, 0x83, 0xF8, 0x08};
                    const std::uint8_t* ms = std::search(text, text + img.size_of_image, kMemsetHead, kMemsetHead + 7);
                    std::size_t ms_checked = 0;
                    std::size_t ms_bad = 0;
                    if (ms != text + img.size_of_image) {
                        const void* fn = ms;
                        alignas(16) static std::uint8_t fill[4096];
                        for (std::uint64_t n = 0; n <= 300U; ++n) {
                            for (std::uint64_t d = 0; d < 8U; ++d) {
                                const std::uint64_t dst = va(fill) + 64U + d;
                                std::uint64_t got[5] = {};
                                __asm__ volatile(
                                    "mov %[dst], %%rcx\n\tmov $0x3C3C3C3C3C3C3CAB, %%rdx\n\tmov %[n], %%r8\n\t"
                                    "mov $0x5555555555555555, %%r9\n\tmov $0x7777777777777777, %%r11\n\t"
                                    "sub $160, %%rsp\n\tcall *%[fn]\n\tadd $160, %%rsp\n\t"
                                    "mov %%rcx, 0(%[g])\n\tmov %%rdx, 8(%[g])\n\tmov %%r8, 16(%[g])\n\t"
                                    "mov %%r9, 24(%[g])\n\tmov %%r11, 32(%[g])"
                                    :
                                    : [dst] "r"(dst), [n] "r"(n), [fn] "r"(fn), [g] "r"(got)
                                    : "rax", "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc");
                                CpuState cs{};
                                cs.gpr[1] = dst;
                                cs.gpr[2] = 0x3C3C3C3C3C3C3CABULL;
                                cs.gpr[8] = n;
                                cs.gpr[9] = 0x5555555555555555ULL;
                                cs.gpr[11] = 0x7777777777777777ULL;
                                std::uint64_t ret_slot = 0x140001000ULL;
                                cs.gpr[4] = va(&ret_slot);
                                crt_native::memset_fn(&cs);
                                ++ms_checked;
                                if ((cs.gpr[1] != got[0] || cs.gpr[2] != got[1] || cs.gpr[8] != got[2] || cs.gpr[9] != got[3] ||
                                     cs.gpr[11] != got[4]) &&
                                    ++ms_bad <= 5) {
                                    std::printf("MISMATCH crt_native memset: n %llu dst&7 %llu\n", static_cast<unsigned long long>(n),
                                                static_cast<unsigned long long>(d));
                                }
                            }
                        }
                    }
                    expect(ms_checked > 2000U && ms_bad == 0U,
                           "crt_native memset: leaves the exe memset's rcx rdx r8 r9 r11 for every size and alignment");
                }
                typedef std::uint64_t(__attribute__((ms_abi)) * OrigFn)(std::uint64_t, std::uint64_t, std::uint64_t);
                const auto orig_get = reinterpret_cast<OrigFn>(static_cast<std::uintptr_t>(gq::kGetQuadAtPositionVa));
                const auto orig_contains = reinterpret_cast<OrigFn>(static_cast<std::uintptr_t>(gq::kQuadContainsVa));
                std::size_t n_get = 0;
                std::size_t n_contains = 0;
                std::size_t found = 0;
                std::size_t mismatches = 0;
                auto compare_get = [&](std::uint64_t self, const float* p, std::uint64_t hint) {
                    const std::uint64_t want = orig_get(self, va(p), hint);
                    bool ok = false;
                    const std::uint64_t got = native_fn(&gq::get_quad_at_position_fn, self, va(p), hint, 0, &ok);
                    ++n_get;
                    found += want != 0 ? 1U : 0U;
                    if (!ok || got != want) {
                        if (++mismatches <= 5) {
                            std::printf("MISMATCH game_native quad: getQuadAtPosition(%a, %a, hint %llx) exe %llx native %llx\n",
                                        static_cast<double>(p[0]), static_cast<double>(p[1]), static_cast<unsigned long long>(hint),
                                        static_cast<unsigned long long>(want), static_cast<unsigned long long>(got));
                        }
                    }
                    return want;
                };
                auto compare_contains = [&](std::uint64_t q, const float* p) {
                    const std::uint64_t want = orig_contains(q, va(p), 0);
                    bool ok = false;
                    const std::uint64_t got = native_fn(&gq::quad_contains_fn, q, va(p), 0, want, &ok);
                    std::int32_t n = 0;
                    std::memcpy(&n, at(q + 0x128), 4);
                    ++n_contains;
                    // With no vertices rax keeps its incoming bits: the native call got the exe's.
                    if (!ok || got != want) {
                        if (++mismatches <= 5) {
                            std::printf("MISMATCH game_native quad: contains(n %d, %a, %a) exe %llx native %llx\n", n,
                                        static_cast<double>(p[0]), static_cast<double>(p[1]),
                                        static_cast<unsigned long long>(want), static_cast<unsigned long long>(got));
                        }
                    }
                };
                {
                    QuadWorld w;
                    fixed_world(w, kQuadVt);
                    put(gq::kQuadGridSlotVa, va(w.grid.data()));
                    expect(fixed_ok(
                               w, [&](std::uint64_t pos, std::uint64_t hint) { return orig_get(0x1000, pos, hint); },
                               [&](std::uint64_t q, std::uint64_t pos) { return orig_contains(q, pos, 0); }),
                           "game_native quad: the exe's x86 code gives the results the CI pairs expect");
                }
                std::uint64_t rng = 0x9E3779B97F4A7C15ULL;
                auto next = [&] {
                    rng ^= rng << 13;
                    rng ^= rng >> 7;
                    rng ^= rng << 17;
                    return rng;
                };
                auto unif = [&](float lo, float hi) { return lo + (hi - lo) * static_cast<float>(next() >> 40) / 16777216.0F; };
                auto quarter = [&](float lo, float hi) { return std::floor(unif(lo, hi) * 4.0F) / 4.0F; };
                auto cell_of = [](float p, float o, float s, int c) {
                    const float v = (p - o) / s;
                    if (!(v > 0.0F) || v >= 1e9F) {
                        return 0;
                    }
                    const int e = static_cast<int>(v) + 1;
                    return e < c ? e : c - 1;
                };
                const std::size_t kEnts = 48;
                for (int world = 0; world < 12; ++world) {
                    QuadWorld w;
                    const int cx = 1 + static_cast<int>(next() % 6);
                    const int cy = 1 + static_cast<int>(next() % 6);
                    start(w, cx, cy, kEnts);
                    const float ox = quarter(-20, 0);
                    const float oy = quarter(-20, 0);
                    float sx = quarter(1, 10) + 0.25F;
                    float sy = quarter(1, 10) + 0.25F;
                    const float ex = ox + sx * static_cast<float>(cx);
                    const float ey = oy + sy * static_cast<float>(cy);
                    for (std::size_t i = 0; i < kEnts; ++i) {
                        const std::uint64_t vt = next() % 4 == 0 ? kSphereVt : kQuadVt;
                        const float x0 = quarter(ox, ex);
                        const float y0 = quarter(oy, ey);
                        const float x1 = x0 + quarter(0.25F, 6);
                        const float y1 = y0 + quarter(0.25F, 6);
                        std::vector<float> xy;
                        std::int32_t n = 4;
                        switch (next() % 10) {
                            case 0:
                            case 1:
                            case 2: xy = {x0, y0, x1, y0, x1, y1, x0, y1}; break;  // counter-clockwise rectangle
                            case 3: xy = {x0, y0, x1, y0, x0, y1}; n = 3; break;   // triangle
                            case 4: {  // pentagon or hexagon off the quarter lattice
                                n = 5 + static_cast<std::int32_t>(next() % 2);
                                const float mx = (x0 + x1) / 2;
                                const float my = (y0 + y1) / 2;
                                const float r = (x1 - x0) / 2;
                                for (std::int32_t k = 0; k < n; ++k) {
                                    const float a = 6.2831853F * static_cast<float>(k) / static_cast<float>(n);
                                    xy.push_back(mx + r * std::cos(a));
                                    xy.push_back(my + r * std::sin(a));
                                }
                                break;
                            }
                            case 5: xy = {x0, y0, x0, y1, x1, y1, x1, y0}; break;  // clockwise
                            case 6: xy = {x0, y0, x0, y0, x0, y0, x0, y0}; break;  // one point
                            case 7: xy = {x0, y0, x1, y1, x0, y0, x1, y1}; break;  // collinear
                            case 8:  // vertex counts from -2 to 9 over four written vertices
                                xy = {x0, y0, x1, y0, x1, y1, x0, y1};
                                n = static_cast<std::int32_t>(next() % 12) - 2;
                                break;
                            default: xy = {x0, y0, x1, y0, nan, y1, x0, y1}; break;  // a NaN vertex
                        }
                        const float areas[9] = {0.0F, 0.03F, 0.04F, 0.039999999F, 0.040000003F, 1.0F, 50.0F, nan, -1.0F};
                        const float area = next() % 3 == 0 ? areas[next() % 9] : (x1 - x0) * (y1 - y0);
                        const std::int32_t type = next() % 8 == 0 ? -1 - static_cast<std::int32_t>(next() % 3)
                                                                  : static_cast<std::int32_t>(next() % 4);
                        const std::uint32_t flag_opts[6] = {0x100, 0x200000, 0x1000000, 0x1, 0x80, 0x1200100};
                        const std::uint32_t flags = next() % 6 == 0 ? flag_opts[next() % 6] : 0U;
                        set_ent(w, i, vt, type, flags, xy, n, area);
                        const std::uint64_t e = w.ent(i);
                        switch (next() % 12) {  // bounds that disagree with the shape
                            case 0: put(e + 0x38, x0 + 1.0F); break;
                            case 1: put(e + 0x4C, y1 + 2.0F); break;
                            case 2: put(e + 0x3C, nan); break;
                            default: break;
                        }
                        w.lists[static_cast<std::size_t>(cell_of(x0, ox, sx, cx) * cy + cell_of(y0, oy, sy, cy))].push_back(e);
                    }
                    for (std::vector<std::uint64_t>& l : w.lists) {
                        for (std::uint64_t k = next() % 5; k > 0; --k) {
                            l.push_back(w.ent(next() % kEnts));
                        }
                        if (next() % 10 == 0) {
                            l.clear();
                        }
                    }
                    if (world == 10) {
                        sx = 0.0F;  // every x falls in column 0
                    } else if (world == 11) {
                        sy = -sy;  // y below the origin counts up
                    }
                    finish(w, ox, oy, sx, sy);
                    const std::vector<std::uint64_t> ents0 = w.ents;
                    const std::vector<std::vector<std::uint8_t>> rows0 = w.rows;
                    const std::vector<std::uint64_t> grid0 = w.grid;
                    put(gq::kQuadGridSlotVa, va(w.grid.data()));
                    const float specials[13] = {0.0F, -0.0F, nan, inf, -inf, 1e30F, -1e30F, ox, ex, oy, ey, 1e-40F, 3e9F};
                    for (int t = 0; t < 2500; ++t) {
                        float p[2] = {0, 0};
                        const std::uint64_t e = w.ent(next() % kEnts);
                        const std::uint64_t k = next() % 4;
                        switch (next() % 6) {
                            case 0: p[0] = quarter(ox - 2, ex + 2); p[1] = quarter(oy - 2, ey + 2); break;
                            case 1: p[0] = unif(ox - 5, ex + 5); p[1] = unif(oy - 5, ey + 5); break;
                            case 2: std::memcpy(p, at(e + 0x58 + 16 * k), 8); break;  // a vertex
                            case 3: {  // the middle of an edge
                                float a[2];
                                float b[2];
                                std::memcpy(a, at(e + 0x58 + 16 * k), 8);
                                std::memcpy(b, at(e + 0x58 + 16 * ((k + 1) % 4)), 8);
                                p[0] = (a[0] + b[0]) / 2;
                                p[1] = (a[1] + b[1]) / 2;
                                break;
                            }
                            case 4:
                                p[0] = specials[next() % 13];
                                p[1] = next() % 2 == 0 ? specials[next() % 13] : unif(oy, ey);
                                break;
                            default: {  // inside the entity's bounds
                                float lo[2];
                                float hi[2];
                                std::memcpy(lo, at(e + 0x38), 8);
                                std::memcpy(hi, at(e + 0x48), 8);
                                p[0] = lo[0] + (hi[0] - lo[0]) * unif(0, 1);
                                p[1] = lo[1] + (hi[1] - lo[1]) * unif(0, 1);
                                break;
                            }
                        }
                        const std::uint64_t hint = next() % 3 == 0 ? 0 : w.ent(next() % kEnts);
                        compare_get(0x1000 + next() % 0x1000, p, hint);
                        compare_contains(e, p);
                    }
                    if (w.ents != ents0 || w.rows != rows0 || w.grid != grid0) {
                        ++mismatches;
                        std::printf("MISMATCH game_native quad: world %d memory changed\n", world);
                    }
                }
                // The 0x2000-candidate cap: entries that fail only after the bounds test still count.
                {
                    const std::vector<float> big = {-100, -100, 100, -100, 100, 100, -100, 100};
                    const float p[2] = {0.5F, 0.5F};
                    QuadWorld w;
                    start(w, 1, 1, 3);
                    set_ent(w, 0, kQuadVt, -1, 0, big, 0, 1.0F);      // a candidate with type < 0
                    set_ent(w, 1, kQuadVt, 0, 0, big, 0, 1.0F);       // contains every point
                    set_ent(w, 2, kQuadVt, 0, 0x100, big, 0, 1.0F);   // flagged: not a candidate
                    std::uint64_t got[3] = {};
                    for (int c = 0; c < 3; ++c) {
                        std::vector<std::uint64_t>& l = w.lists[0];
                        l.assign(c == 1 ? 0x10 : 0, w.ent(2));
                        l.insert(l.end(), c == 2 ? 0x1FFF : 0x2000, w.ent(0));
                        l.push_back(w.ent(1));
                        finish(w, 0, 0, 1, 1);
                        put(gq::kQuadGridSlotVa, va(w.grid.data()));
                        got[c] = compare_get(0x1000, p, 0);
                    }
                    expect(got[0] == 0 && got[1] == 0 && got[2] == w.ent(1),
                           "game_native quad: the exe stops after 0x2000 candidates; flagged entries do not count");
                }
                std::printf("game_native quad: %zu getQuadAtPosition (%zu found a quad) + %zu rglQuad::contains inputs "
                            "compared with the exe's x86 code: %zu mismatches\n",
                            n_get, found, n_contains, mismatches);
                expect(mismatches == 0 && found > n_get / 10,
                       "game_native quad: native getQuadAtPosition/contains match the exe bit for bit");
            }
            if (map != MAP_FAILED) {
                munmap(map, img.size_of_image);
            }
        }
#else
        std::printf("SKIP  game_native quad: the exe comparison runs on x86-64 Linux only\n");
#endif
    }
#include "game_native_transform_test.inc"
#include "game_native_misc_test.inc"
#include "game_native_collide_test.inc"
#include "game_native_build_test.inc"
#include "game_native_party_test.inc"
}

}  // namespace

// Called by recomp_test.cpp's suite; returns the failures.
int wse_run_game_native_tests() {
    run_all();
    return g_failures;
}
