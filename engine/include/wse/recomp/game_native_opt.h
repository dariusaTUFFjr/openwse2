// Host versions of game functions that WSE2's own code makes slower than it has to, installed over
// the translated ones with `Runtime::override_function` (`install` below). What to speed up comes
// from github.com/favorPotato/wse2-cpu-opt-poc (MIT License, see THIRD_PARTY_NOTICES.md), a Windows
// add-on for 1.1.5.8; the code here is written for this engine, 1.1.5.6, 1.1.5.8 and 1.1.5.9:
//   physics    a moved body's box is not re-inserted into the ray cast tree while it stays inside a
//              slightly larger one; a body that did not move skips the sweep; the capsule against
//              sphere test runs natively until there is a contact; the search of the overlapping pairs
//              for one body's.
//   drawing    the mesh sort, the copy of a mesh into the render list and its world matrix; bones
//              that draw nothing in this pass; two of the three camera set-ups of a character shadow.
//   characters team relations, the target search and its filter, the per-team counts, footsteps.
//   triggers   which of the special (negative) check intervals a trigger list has is remembered.
//   scene      `game_native_scene.h`: the per-object update on the game's own worker threads.
//   saving     the C runtime's fread and fwrite, which a save calls millions of times.
// Also here: the game's own frame-rate limit, changed while it runs (`apply_frame_limit`).
// Function and data addresses come from the PDB by name; a build whose names are not all there gets
// none of this. Every result is what the game's own code computes; the one deliberate difference is
// the larger boxes in the ray cast tree, which only decide what gets the exact test afterwards.
//
// Float maths follows the x86 operation order one scalar operation at a time (no fused multiply-add).
// Exactness: `engine/tests/game_native_opt_test.cpp` runs the original bytes of every exe against these.

#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string_view>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/game_native_misc.h"
#include "wse/recomp/runtime.h"

#pragma STDC FP_CONTRACT OFF

namespace wse::recomp::game_native::opt {

using misc_detail::ld;
using misc_detail::st;

// Addresses, from the PDB.
struct Addr {
    std::uint64_t mission, timers, lod_levels, task_pool, renderer;
    std::uint64_t vt_null_pair_cache, vt_dbvt_broadphase, vt_pair_cache;
    std::uint64_t dbvt_update, compute_planes, shadow_transform, entity_render, skeleton_render, map_contains, map_at, can_see;
    std::uint64_t cfg_moveable, cfg_edit, cfg_threaded, cfg_particles, cfg_forced_particles, cfg_particle_interval, cfg_particle_degrade;
    std::uint64_t scene_props;
    std::uint64_t compute_body_bounds, push_back, move_with_parent, update_collision_bounds, metamesh_move, mesh_move;
    std::uint64_t cfg_max_frame_rate, d3d_app;  // 0: not known, the limit stays as it is
    std::uint64_t update_position, grid_remove, grid_add, skeleton_async, add_task, end_batch, particle_move, particle_init, particle_resize;
};
inline Addr at{};

// Where the builds moved fields, and the two globals without a name.
struct Layout {
    std::uint64_t agent_stride, rand_seed, physics_world;
    std::uint64_t skel_channels, skel_frozen, skel_dt, skel_transform, skel_camera;
    std::uint64_t ctx_texture, ctx_camera, ctx_visibility;
    std::uint64_t renderer_lists, ctx_list;  // a render context's list of render meshes, from g_renderer / the context
    std::uint64_t rm_shift;  // rglRenderMesh fields from +0x14, and 1.1.5.8's extra rglMesh field
    // 1.1.5.9 makes these faster itself, and the game's own way comes first: the mesh sort, copying the
    // meshes for the drawing thread (`install` leaves both alone, and nothing is read ahead of the
    // drawing here) and the special triggers (`has_trigger_fn_cached` uses the game's own bits).
    bool own_speedups;
    std::uint64_t mission_objects;                         // mbMission's list of scene objects (chunks of 16)
    std::uint64_t prop_size, prop_triggers;                // sizeof(mbSceneProp), its trigger count (list 8 further)
};
inline constexpr Layout kLayout1156{0x9620, 0x140618D54ULL, 0x140658C38ULL, 0x58, 0x70, 0x8C, 0x90, 0xD0, 0x40, 0x90, 0x224, 0x5C8, 0x238, 0,
                                       false, 0xA6A0, 0x98, 0x80};
inline constexpr Layout kLayout1158{0x9640, 0x140630D84ULL, 0x140670ED8ULL, 0x80, 0x98, 0xB4, 0xB8, 0xF8, 0x48, 0x98, 0x22C, 0x5E0, 0x240, 4,
                                       false, 0xA6A0, 0x98, 0x80};
// The renderer's lists are only read ahead (never with `own_speedups`).
inline constexpr Layout kLayout1159{0x9640, 0x1406907B4ULL, 0x1406D1C48ULL, 0x80, 0x98, 0xB4, 0xB8, 0xF8, 0x48, 0x98, 0x22C, 0, 0, 4,
                                    true, 0xA720, 0xC0, 0x88};
inline const Layout& layout() noexcept {
    const game_build::Build* const b = &game_build::current();
    return b == &game_build::kV1156 ? kLayout1156 : b == &game_build::kV1159 ? kLayout1159 : kLayout1158;
}

struct Vec {
    float x, y, z;
};
inline Vec vec(std::uint64_t a) noexcept { return ld<Vec>(a); }
inline Vec sub(const Vec& a, const Vec& b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline float dot(const Vec& a, const Vec& b) noexcept { return a.y * b.y + a.x * b.x + a.z * b.z; }
// rglVector3::normalize: returns the length; one of 1e-10 or less gives (0, 1, 0).
inline float normalize(Vec& v) noexcept {
    const float len = std::sqrt(dot(v, v));
    if (len > 1e-10F) v = {v.x / len, v.y / len, v.z / len};
    else v = {0.0F, 1.0F, 0.0F};
    return len;
}
inline std::uint64_t host(const void* p) noexcept { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); }
inline float xmm(const CpuState& s, int i) noexcept {
    float f;
    std::memcpy(&f, s.xmm[i], 4);
    return f;
}
// Calls a game function; `f` goes to xmm`reg` (0: no float). False when an exception unwinds past
// this call: the caller returns at once.
inline bool call(CpuState& s, std::uint64_t va, std::initializer_list<std::uint64_t> args, int reg = 0, float f = 0.0F,
                 std::uint64_t* rax = nullptr) {
    if (reg != 0) std::memcpy(s.xmm[reg], &f, 4);
    const std::uint64_t r = static_cast<Runtime*>(s.hooks->context)->call_guest(s, va, args);
    if (rax != nullptr) *rax = r;
    return s.unwind_rsp == 0;
}

// The replaced functions.
struct Originals {
    GuestFn sweep_set_aabb, dbvt_set_aabb, capsule_sphere, world_matrix, set_mesh, sort, bone_render, precise_shadow;
    GuestFn agent_relation, agent_statuses, filter_agent, best_agent, walking;
    GuestFn read_triggers, add_trigger, remove_trigger;
    GuestFn scene_move, particle_move, skeleton_async;
    GuestFn start_step;
    GuestFn read_file, write_file;
    GuestFn clean_pairs, remove_pairs;
};
inline Originals orig{};

// ---- the frame-rate limit

// WSE2 waits at the end of a frame until `CD3DApplication`'s shortest frame time has passed. Its options
// screen changes the limit by storing `rglConfig::General::iMaxFrameRate` and calling
// `SetMinFrameTime(1 / limit)`; `apply_frame_limit` does the same, so the limit can go down and up while
// the game runs, and the game saves the new one with its other options. The game also sets the time
// itself: 0 while its loading window is open, then back to the value from before, and with forced
// vsync the display's rate. So the player's choice is kept until the options screen stores another.
inline std::atomic<int> frame_limit_wanted{0};  // 0: nothing to change
inline int frame_limit_chosen = 0;              // the player's choice, 0 = none; only `apply_frame_limit` uses it
inline std::atomic<int> frame_limit_now{-1};    // the game's limit at the last frame; 0 = none, -1 = not known
inline constexpr int kMinFrameLimit = 30, kMaxFrameLimit = 240;

inline void request_frame_limit(int fps) noexcept {
    frame_limit_wanted.store(std::clamp(fps, kMinFrameLimit, kMaxFrameLimit), std::memory_order_relaxed);
}
// What the menu shows: a change that waits for the next frame counts already.
inline int frame_limit() noexcept {
    const int wanted = frame_limit_wanted.load(std::memory_order_relaxed);
    return wanted != 0 ? wanted : frame_limit_now.load(std::memory_order_relaxed);
}
// CD3DApplication::SetMinFrameTime(seconds) without its forced-vsync case: the player asked for this limit.
inline void set_min_frame_time(std::uint64_t app, double seconds) noexcept {
    st(app + 0x2E0, seconds);
    st(app + 0x2E8, static_cast<double>(static_cast<float>(seconds - seconds / 5.0)));
}
// Once a frame, on the thread that presents. Aligned stores: a reader on another thread sees the old or the new value.
inline void apply_frame_limit() noexcept {
    if (at.cfg_max_frame_rate == 0 || at.d3d_app == 0) return;
    if (const int fps = frame_limit_wanted.load(std::memory_order_relaxed); fps != 0) {
        st(at.cfg_max_frame_rate, static_cast<std::int32_t>(fps));
        set_min_frame_time(at.d3d_app, 1.0 / fps);
        frame_limit_chosen = fps;
        int seen = fps;  // a newer request stays for the next frame
        (void)frame_limit_wanted.compare_exchange_strong(seen, 0, std::memory_order_relaxed);
    }
    const std::int32_t stored = ld<std::int32_t>(at.cfg_max_frame_rate);
    if (stored != frame_limit_chosen) frame_limit_chosen = 0;
    double shortest = ld<double>(at.d3d_app + 0x2E0);
    if (frame_limit_chosen != 0 && shortest > 0.0 && shortest != 1.0 / frame_limit_chosen) {
        shortest = 1.0 / frame_limit_chosen;
        set_min_frame_time(at.d3d_app, shortest);
    }
    // The limit in force, which forced vsync can make another than the stored one.
    const double fps = shortest > 0.0 ? 1.0 / shortest : 0.0;
    frame_limit_now.store(fps >= 1.0 && fps < 10000.0 ? static_cast<int>(fps + 0.5) : stored, std::memory_order_relaxed);
}

// ---- physics

// btAxisSweep3Internal<unsigned short>::setAabb(rcx this, rdx proxy, r8 min, r9 max): it also keeps a
// tree for ray casts (+0xA0; the body's proxy there is at +0x50). The same box again changes nothing
// in the sweep, and nothing in the tree's boxes while the leaf still holds it. The game would also
// move the proxy to the front of its stage list, which can only change the order of the pairs.
inline bool same_box(std::uint64_t proxy, std::uint64_t mn, std::uint64_t mx) noexcept {
    if (std::memcmp(reinterpret_cast<const void*>(proxy + 0x20), reinterpret_cast<const void*>(mn), 12) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(proxy + 0x30), reinterpret_cast<const void*>(mx), 12) != 0) {
        return false;
    }
    const Vec a = vec(mn), b = vec(mx);
    return a.x <= b.x && a.y <= b.y && a.z <= b.z;  // false for a NaN
}
inline bool leaf_holds(std::uint64_t leaf, std::uint64_t mn, std::uint64_t mx) noexcept {
    const Vec lo = vec(leaf), hi = vec(leaf + 0x10), a = vec(mn), b = vec(mx);
    return lo.x <= a.x && lo.y <= a.y && lo.z <= a.z && b.x <= hi.x && b.y <= hi.y && b.z <= hi.z;
}
inline void sweep_set_aabb_fn(CpuState* s) {
    const std::uint64_t proxy = s->gpr[2], mn = s->gpr[8], mx = s->gpr[9];
    const auto tree = ld<std::uint64_t>(s->gpr[1] + 0xA0);
    const auto tree_proxy = ld<std::uint64_t>(proxy + 0x50);
    if (tree != 0 && tree_proxy != 0 && ld<std::uint64_t>(tree) == at.vt_dbvt_broadphase && ld<std::int32_t>(tree_proxy + 0x58) != 2) {
        const auto leaf = ld<std::uint64_t>(tree_proxy + 0x40);
        if (leaf != 0 && same_box(tree_proxy, mn, mx) && leaf_holds(leaf, mn, mx)) {
            for (const std::uint64_t p : {proxy, tree_proxy}) {
                std::memmove(reinterpret_cast<void*>(p + 0x20), reinterpret_cast<const void*>(mn), 16);
                std::memmove(reinterpret_cast<void*>(p + 0x30), reinterpret_cast<const void*>(mx), 16);
            }
            win64_return(*s, 0);
            return;
        }
    }
    orig.sweep_set_aabb(s);
}

// btDbvtBroadphase::setAabb (rcx this, rdx proxy, r8 min, r9 max), for the ray cast tree above only:
// it keeps no pairs (btNullPairCache) and defers its own collide. The game gives a moved leaf 5 cm of
// room, so a walking soldier's leaf is taken out and inserted again nearly every frame. Here it gets
// 25 cm, plus up to 60 cm ahead in the direction of the last step.
inline void dbvt_set_aabb_fn(CpuState* s) {
    const std::uint64_t self = s->gpr[1], proxy = s->gpr[2], mn = s->gpr[8], mx = s->gpr[9];
    const auto pairs = ld<std::uint64_t>(self + 0xA0);
    const auto leaf = ld<std::uint64_t>(proxy + 0x40);
    const auto stage = ld<std::int32_t>(proxy + 0x58);
    float a[4], b[4], old_a[4], old_b[4];
    std::memcpy(a, reinterpret_cast<const void*>(mn), 16);
    std::memcpy(b, reinterpret_cast<const void*>(mx), 16);
    std::memcpy(old_a, reinterpret_cast<const void*>(proxy + 0x20), 16);
    std::memcpy(old_b, reinterpret_cast<const void*>(proxy + 0x30), 16);
    bool ours = pairs != 0 && ld<std::uint64_t>(pairs) == at.vt_null_pair_cache && ld<std::uint8_t>(self + 0xDD) != 0 && leaf != 0 &&
                stage != 2 && stage == ld<std::int32_t>(self + 0xAC);
    for (int i = 0; i < 3; ++i) ours = ours && a[i] <= b[i] && a[i] > -1e30F && b[i] < 1e30F;
    if (!ours) {
        orig.dbvt_set_aabb(s);
        return;
    }
    st<std::int32_t>(self + 0xC4, ld<std::int32_t>(self + 0xC4) + 1);  // m_updates_call
    if (!leaf_holds(leaf, mn, mx)) {
        alignas(16) float box[8] = {};
        for (int i = 0; i < 3; ++i) {
            const float da = a[i] - old_a[i], db = b[i] - old_b[i];
            const bool step = std::fabs(da) <= 1.0F && std::fabs(db) <= 1.0F;  // no jump, no NaN
            box[i] = a[i] - 0.25F + (step ? std::clamp(da * 4.0F, -0.6F, 0.0F) : 0.0F);
            box[4 + i] = b[i] + 0.25F + (step ? std::clamp(db * 4.0F, 0.0F, 0.6F) : 0.0F);
        }
        if (!call(*s, at.dbvt_update, {self + 8, leaf, host(box)})) return;
        st<std::int32_t>(self + 0xC8, ld<std::int32_t>(self + 0xC8) + 1);  // m_updates_done
        st<std::uint8_t>(self + 0xDE, 1);                                  // m_needcleanup
    }
    std::memcpy(reinterpret_cast<void*>(proxy + 0x20), a, 16);
    std::memcpy(reinterpret_cast<void*>(proxy + 0x30), b, 16);
    win64_return(*s, 0);
}

// btHashedOverlappingPairCache::cleanProxyFromPairs and removeOverlappingPairsContainingProxy (rcx this,
// rdx proxy, r8 dispatcher): both look at every overlapping pair of the world (+0xC count, +0x18 list of
// two proxies, algorithm, internal), with a virtual call each, for the few of one body. The game does the
// first for every dead soldier in every tick while its ragdoll lies there (mbAgent::updateExitStatus), and
// both for each bone of a ragdoll that goes. The pairs grow with the ragdolls, so the time grows with their
// square: it is part of the 62 ms "animms" a tick took with 95 ragdolls on a fast phone (issue 21).
// The search is here; what happens to a pair that is found stays the game's function.
inline constexpr std::uint64_t kPairSize = 0x20;
inline std::int32_t next_pair_of(std::uint64_t cache, std::uint64_t proxy, std::int32_t i) noexcept {
    const auto n = ld<std::int32_t>(cache + 0xC);
    const std::uint64_t list = ld<std::uint64_t>(cache + 0x18);
    for (; i < n; ++i) {
        const std::uint64_t pair = list + kPairSize * static_cast<std::uint32_t>(i);
        if (ld<std::uint64_t>(pair) == proxy || ld<std::uint64_t>(pair + 8) == proxy) return i;
    }
    return -1;
}
inline void clean_pairs_fn(CpuState* s) {
    const std::uint64_t cache = s->gpr[1], proxy = s->gpr[2], dispatcher = s->gpr[8];
    if (ld<std::uint64_t>(cache) != at.vt_pair_cache) {
        orig.clean_pairs(s);
        return;
    }
    for (std::int32_t i = 0; (i = next_pair_of(cache, proxy, i)) >= 0; ++i) {
        const std::uint64_t pair = ld<std::uint64_t>(cache + 0x18) + kPairSize * static_cast<std::uint32_t>(i);
        if (ld<std::uint64_t>(pair + 0x10) == 0) continue;  // no algorithm: cleanOverlappingPair does nothing
        if (!call(*s, ld<std::uint64_t>(at.vt_pair_cache + 0x38), {cache, pair, dispatcher})) return;
    }
    win64_return(*s, 0);
}
inline void remove_pairs_fn(CpuState* s) {
    const std::uint64_t cache = s->gpr[1], proxy = s->gpr[2], dispatcher = s->gpr[8];
    if (ld<std::uint64_t>(cache) != at.vt_pair_cache) {
        orig.remove_pairs(s);
        return;
    }
    // A removed pair's place is taken by the last one, which is looked at next.
    for (std::int32_t i = 0; (i = next_pair_of(cache, proxy, i)) >= 0;) {
        const std::uint64_t pair = ld<std::uint64_t>(cache + 0x18) + kPairSize * static_cast<std::uint32_t>(i);
        if (!call(*s, ld<std::uint64_t>(at.vt_pair_cache + 0x10), {cache, ld<std::uint64_t>(pair), ld<std::uint64_t>(pair + 8), dispatcher})) return;
    }
    win64_return(*s, 0);
}

// rglCheckCapsuleSphereIntersection (rcx capsule, rdx sphere): the game's own distance calculation,
// so "no contact" needs no safety margin. A contact is left to the game, which records it.
inline bool capsule_touches_sphere(std::uint64_t capsule, std::uint64_t sphere) noexcept {
    const Vec a = vec(capsule + 0x58), b = vec(capsule + 0x68), c = vec(sphere + 0x68);
    Vec dir = sub(b, a);
    const float len = normalize(dir);
    const Vec to = sub(c, a);
    const float t = to.x * dir.x + to.y * dir.y + to.z * dir.z;
    Vec p = a;
    if (!(0.0F > t)) p = t > len ? b : Vec{a.x + dir.x * t, a.y + dir.y * t, a.z + dir.z * t};
    const Vec d = sub(p, c);
    const float reach = ld<float>(sphere + 0x78) + ld<float>(capsule + 0x98);
    return reach * reach - dot(d, d) >= 0.0F;
}
inline void capsule_sphere_fn(CpuState* s) {
    if (capsule_touches_sphere(s->gpr[1], s->gpr[2])) orig.capsule_sphere(s);
    else win64_return(*s, 0);
}

// ---- drawing

// std::sort's body for rglRenderMeshSortEntry (rcx first, rdx last): by the 32-bit order, then by the
// mesh pointer. No two different entries compare equal, so any sort gives the same list.
struct SortEntry {
    std::uint32_t key, pad;
    std::uint64_t mesh;
};
inline void sort_fn(CpuState* s) {
    auto* const first = reinterpret_cast<SortEntry*>(static_cast<std::uintptr_t>(s->gpr[1]));
    auto* const last = reinterpret_cast<SortEntry*>(static_cast<std::uintptr_t>(s->gpr[2]));
    std::sort(first, last, [](const SortEntry& a, const SortEntry& b) { return a.key != b.key ? a.key < b.key : a.mesh < b.mesh; });
    win64_return(*s, 0);
}

// The drawing thread goes through its lists of render meshes in order, and in a big battle nearly
// every one, and its mesh, comes from memory: 4.3 of the 7.3 ms it takes to prepare a frame, while
// the game thread waits, and 2.8 ms of the drawing (544 agents, 2026-12-22). `set_mesh_fn` and
// `world_matrix_fn` read a few lines of later entries ahead of time. A few only: six per entry
// stalled in `game_native_party.h`.
struct MeshWalk {
    std::uint64_t list = 0, i = 0;  // a list {begin, end} and the entry expected next
    [[nodiscard]] std::uint64_t entry(std::uint64_t n) const noexcept {
        const auto begin = ld<std::uint64_t>(list);
        return n < (ld<std::uint64_t>(list + 8) - begin) / 8 ? ld<std::uint64_t>(begin + 8 * n) : 0;
    }
    // setMesh is called for every entry of every context's list, in order. True: `i` is at `rm`.
    bool follow_prepare(std::uint64_t rm) noexcept {
        if (list != 0 && entry(++i) == rm) return true;
        for (std::uint64_t c = 0; at.renderer != 0 && c < 64; ++c) {
            *this = {at.renderer + layout().renderer_lists + c * 0x360, 0};
            if (entry(0) == rm) return true;
        }
        list = 0;
        return false;
    }
    // getMeshWorldMatrix is called once per draw of the list: entries drawn as instances of an
    // earlier one, or left out of this pass, are skipped.
    bool follow_draws(std::uint64_t of, std::uint64_t rm) noexcept {
        if (list != of) *this = {of, 0};
        for (std::uint64_t n = i; n < i + 16; ++n) {
            if (entry(n) != rm) continue;
            i = n + 1;
            return true;
        }
        i = 0;
        return false;
    }
};
inline std::atomic<bool> prefetch_on{true};  // the perf switch turns it off to compare
inline void prefetch(std::uint64_t a) noexcept { __builtin_prefetch(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a))); }
inline void prefetch_prepare(std::uint64_t rm) noexcept {
    static thread_local MeshWalk w;
    if (!prefetch_on.load(std::memory_order_relaxed) || !w.follow_prepare(rm)) return;
    if (const std::uint64_t far = w.entry(w.i + 16); far != 0) prefetch(far + 0x1228);
    if (const std::uint64_t near = w.entry(w.i + 8); near != 0) {
        const auto mesh = ld<std::uint64_t>(near + 0x1228);
        for (const std::uint64_t line : {0x355U, 0x60U, 0x1F8U, 0x24CU}) prefetch(mesh + line);
    }
}
inline void prefetch_draws(std::uint64_t ctx, std::uint64_t rm) noexcept {
    static thread_local MeshWalk w;
    if (layout().own_speedups || !prefetch_on.load(std::memory_order_relaxed) || !w.follow_draws(ctx + layout().ctx_list, rm)) return;
    if (const std::uint64_t next = w.entry(w.i + 3); next != 0) {
        for (const std::uint64_t line : {0x1230U, 0x8U, 0x90U, 0x1100U}) prefetch(next + line);
    }
}

// rglRenderMesh::setMesh(rcx render mesh, rdx mesh).
inline void set_mesh(std::uint64_t d, std::uint64_t m) noexcept {
    const std::uint64_t k = layout().rm_shift;
    const auto c4 = [](std::uint64_t to, std::uint64_t from) { st(to, ld<std::uint32_t>(from)); };
    const auto base = ld<std::uint64_t>(m + 0x60);
    st(d, base);
    st(d + 8, ld<std::uint64_t>(m + 0xB0));
    c4(d + 0x10, m + 0x58);
    if (k != 0) c4(d + 0x14, m + 0x2E0);  // m_renderOrderFlags, new in 1.1.5.8
    c4(d + k + 0x14, m + 0xB8);
    st(d + k + 0x18, ld<std::uint8_t>(m + 0xBC));
    c4(d + k + 0x1C, m + 0xC0);
    c4(d + k + 0x20, m + 0xC4);
    c4(d + k + 0x24, m + 0x348 + 2 * k);
    c4(d + k + 0x28, m + 0xC8);
    c4(d + k + 0x2C, m + 0xCC);
    st(d + k + 0x30, ld<std::uint8_t>(m + 0xD0));
    const std::uint64_t faces = ld<std::uint8_t>(m + 0x170) != 0 ? m : base;
    const std::uint64_t corners = ld<std::uint8_t>(m + 0x171) != 0 ? m : base;
    c4(d + k + 0x34, m + 0x1F8);
    c4(d + k + 0x38, corners + 0x1FC);
    c4(d + k + 0x3C, corners + 0x204);
    c4(d + k + 0x40, corners + 0x208);
    c4(d + k + 0x44, corners + 0x220 + k);
    c4(d + k + 0x48, faces + 0x224 + k);
    c4(d + k + 0x4C, faces + 0x22C + k);
    c4(d + k + 0x50, faces + 0x230 + k);
    c4(d + k + 0x54, faces + 0x248 + 2 * k);
    std::memcpy(reinterpret_cast<void*>(d + k + 0x58), reinterpret_cast<const void*>(m + 0x24C + 2 * k), 0x88);
    const auto count = [m](std::uint64_t own, std::uint64_t list, std::int64_t size) {
        std::uint64_t o = m;
        while (ld<std::uint8_t>(o + own) == 0) o = ld<std::uint64_t>(o + 0x60);
        return static_cast<std::int32_t>((ld<std::int64_t>(o + list + 8) - ld<std::int64_t>(o + list)) / size);
    };
    st(d + 0x1214, count(0x171, 0xD8, 0x44));
    st(d + 0x1218, count(0x170, 0x158, 6));
    const auto bones = ld<std::uint64_t>(m + 0x2E0 + 2 * k);
    const auto num_bones = ld<std::int32_t>(m + 0x2E8 + 2 * k);
    st(d + k + 0xE0, num_bones);
    st(d + 0xE8, ld<std::uint64_t>(m + 0x310 + 2 * k));
    st<std::uint64_t>(d + 0xF0, bones != 0 ? d + 0x100 : 0);
    if (bones != 0 && num_bones > 0) {
        std::memcpy(reinterpret_cast<void*>(d + 0x100), reinterpret_cast<const void*>(bones), static_cast<std::size_t>(num_bones) * 64);
    }
    const auto lights = ld<std::int32_t>(m + 0x2F8 + 2 * k);
    st(d + 0x1100, lights);
    if (lights != 0) {
        std::memcpy(reinterpret_cast<void*>(d + 0x1104), reinterpret_cast<const void*>(ld<std::uint64_t>(m + 0x2F0 + 2 * k)), 0x100);
        std::memcpy(reinterpret_cast<void*>(d + 0x1204), reinterpret_cast<const void*>(m + 0x2FC + 2 * k), 0x10);
    }
    st(d + 0x121C, ld<std::uint8_t>(m + 0x170));
    st(d + 0x121D, ld<std::uint8_t>(m + 0x171));
    c4(d + 0x1220, m + 0x198);
}
inline void set_mesh_fn(CpuState* s) {
    prefetch_prepare(s->gpr[1]);
    set_mesh(s->gpr[1], s->gpr[2]);
    win64_return(*s, 0);
}

// rglRenderer::getMeshWorldMatrix(rdx context, r8 render mesh, r9 matrix out): the mesh's transform
// (billboard 0) or the camera's turn (2). Billboards 1 and 3 are rare and left to the game.
inline bool mesh_world_matrix(std::uint64_t ctx, std::uint64_t rm, std::uint64_t out) noexcept {
    const std::uint64_t k = layout().rm_shift, cam = layout().ctx_camera + 0xC8, own = rm + 0x58 + k;
    const auto billboard = ld<std::int32_t>(rm + 0x14 + k);
    if (billboard != 0 && billboard != 2) return false;
    float r[16];
    std::memcpy(r, reinterpret_cast<const void*>(billboard == 0 ? own : ctx + cam), 48);
    std::memcpy(r + 12, reinterpret_cast<const void*>(own + 48), 16);
    if (billboard == 0 && (ld<std::uint32_t>(ld<std::uint64_t>(rm + 8) + 0x58) & 0x20000U) != 0) {  // follows the camera
        std::memcpy(r + 12, reinterpret_cast<const void*>(ctx + cam + 48), 16);
        r[14] *= 0.75F;
    }
    r[3] = r[7] = r[11] = 0.0F;
    r[15] = 1.0F;
    std::memcpy(reinterpret_cast<void*>(out), r, 64);
    return true;
}
inline void world_matrix_fn(CpuState* s) {
    prefetch_draws(s->gpr[2], s->gpr[8]);
    if (mesh_world_matrix(s->gpr[2], s->gpr[8], s->gpr[9])) win64_return(*s, 0);
    else orig.world_matrix(s);
}

// rglBone::render(rcx bone, rdx context, xmm3 detail): it works out the bone's place before looking at
// what hangs on it. This picks the level of detail of each mesh as the game does and calls the game
// only when one of them is drawn in this pass (in a shadow pass most are not).
inline bool bone_draws(std::uint64_t bone, std::uint64_t ctx, float detail) noexcept {
    const auto end = ld<std::uint64_t>(bone + 0x230);
    const auto visible = ld<std::uint32_t>(ctx + layout().ctx_visibility);
    for (auto p = ld<std::uint64_t>(bone + 0x228); p != end; p += 8) {
        const auto mm = ld<std::uint64_t>(p);
        const auto lods = ld<std::int32_t>(mm + 0xC0);
        std::int32_t lod = 0;
        while (lod < 4 && !(detail >= ld<float>(at.lod_levels + 4U * static_cast<unsigned>(lod + 1))) && lods > lod + 1) ++lod;
        st(mm + 0xC4, lod);
        const std::uint64_t meshes = mm + 0x48 + 24U * static_cast<unsigned>(lod);
        if ((visible & ld<std::uint32_t>(mm + 0x108)) != 0 && lod < lods && ld<std::uint64_t>(meshes) != ld<std::uint64_t>(meshes + 8)) return true;
    }
    return false;
}
inline void bone_render_fn(CpuState* s) {
    if (bone_draws(s->gpr[1], s->gpr[2], xmm(*s, 3))) orig.bone_render(s);
    else win64_return(*s, 0);
}

// rglEntity::renderPreciseShadow(rcx entity), once its shadow texture and context exist: the game sets
// up a camera three times on the way (each works out the view planes) and uses only the last.
inline void precise_shadow_fn(CpuState* s) {
    const std::uint64_t ent = s->gpr[1];
    const auto material = ld<std::uint64_t>(ent + 0x2D8), ctx = ld<std::uint64_t>(ent + 0x2E0);
    const std::uint64_t texture = material != 0 ? ld<std::uint64_t>(material + 0x238) : 0;
    if (ctx == 0 || texture == 0 || ld<std::uint8_t>(texture + 0x60) == 0) {
        orig.precise_shadow(s);
        return;
    }
    const Layout& l = layout();
    alignas(16) float frame[16] = {};
    alignas(16) float light[4] = {0.0F, 0.0F, 0.0F, 1.0F};
    const float r = ld<float>(ent + 0x180);
    if (!call(*s, at.shadow_transform, {ent, host(frame), host(light)})) return;
    const float edges[6] = {-r, r, r, -r, 0.01F, r * 5.0F};  // left, right, top, bottom, near, far
    const std::uint64_t cam = ctx + l.ctx_camera;
    st<std::uint8_t>(cam, 0);  // orthogonal
    std::memcpy(reinterpret_cast<void*>(cam + 0xC8), frame, 64);
    std::memcpy(reinterpret_cast<void*>(cam + 0x108), edges, 24);
    if (!call(*s, at.compute_planes, {cam})) return;
    st(ctx + l.ctx_texture, texture);
    alignas(16) std::uint8_t reflections[64] = {};
    if (ld<std::uint8_t>(ent + 0xC9) != 0 && !call(*s, at.entity_render, {ent, ctx, host(reflections), 1, 0})) return;  // 1.1.5.9 has a fifth argument, null here
    const auto rider_no = ld<std::int32_t>(ent + 0x2EC);
    if (rider_no >= 0) {
        const std::uint64_t map = ld<std::uint64_t>(ent) + 0x90;
        std::uint64_t found = 0;
        if (!call(*s, at.map_contains, {map, host(&rider_no)}, 0, 0.0F, &found)) return;
        if ((found & 0xFFU) != 0) {
            if (!call(*s, at.map_at, {map, host(&rider_no)}, 0, 0.0F, &found)) return;
            const auto rider = ld<std::uint64_t>(found);
            const std::uint64_t skeleton = rider != 0 ? ld<std::uint64_t>(rider + 0x108) : 0;
            if (skeleton != 0 && !call(*s, at.skeleton_render, {skeleton, ctx, rider + 0x60}, 3, ld<float>(ent + 0x178))) return;
        }
    }
    win64_return(*s, 0);
}

// ---- characters

inline std::uint64_t slot(std::uint64_t mission, std::int32_t i) noexcept {  // no check, as the game
    return ld<std::uint64_t>(ld<std::uint64_t>(mission + 0x28) + static_cast<std::uint64_t>(static_cast<std::int64_t>(i >> 4) * 8)) +
           static_cast<std::uint64_t>(i & 15) * layout().agent_stride;
}
inline std::uint64_t active_slot(std::uint64_t mission, std::int32_t i) noexcept {  // 0: no such agent
    if (i < 0 || i >= ld<std::int32_t>(mission + 0xC)) return 0;
    const std::uint64_t a = slot(mission, i);
    return ld<std::int32_t>(a + 8) != 0 ? a : 0;
}

// mbMission::getAgentRelation(rcx mission, edx agent, r8d other): a horse counts as its living rider.
// 1 friend, -1 enemy.
inline std::int32_t agent_relation(std::uint64_t mission, std::int32_t a, std::int32_t b) noexcept {
    const auto current = ld<std::uint64_t>(at.mission);
    const auto stand_in = [current](std::uint64_t agent, std::int32_t& no) {
        no = ld<std::int32_t>(agent + 0xC);
        if (ld<std::int32_t>(agent + 0x28) != 1) return ld<std::uint32_t>(agent + 0x9F8);
        const auto rider_no = ld<std::int32_t>(agent + 0x114);
        const std::uint64_t rider = active_slot(current, rider_no);
        if (rider == 0 || ld<std::int32_t>(rider + 0x30) != 1) return ~0U;
        no = rider_no;
        return ld<std::uint32_t>(rider + 0x9F8);
    };
    std::int32_t no_a = 0, no_b = 0;
    const std::uint32_t team_a = stand_in(slot(mission, a), no_a), team_b = stand_in(slot(mission, b), no_b);
    const std::uint64_t first = slot(mission, no_a);
    if (ld<std::uint8_t>(first + 0x170) != 0) {  // its own list of relations comes first
        const auto list = ld<std::uint64_t>(first + 0x178);
        const std::uint64_t n = (ld<std::uint64_t>(first + 0x180) - list) / 4;
        for (std::uint64_t i = 0; i < n; ++i) {
            if (ld<std::int32_t>(list + 4 * i) == no_b) return ld<std::int32_t>(ld<std::uint64_t>(first + 0x190) + 4 * i);
        }
    }
    return team_a > 7 || team_b > 7 ? 0 : ld<std::int32_t>(mission + 0x98DC + 4ULL * (team_a * 16 + team_b));
}
inline void agent_relation_fn(CpuState* s) {
    win64_return(*s, static_cast<std::uint32_t>(agent_relation(s->gpr[1], static_cast<std::int32_t>(s->gpr[2]), static_cast<std::int32_t>(s->gpr[8]))));
}

// mbMission::updateAgentStatuses(rcx mission): counts the people of each team by state; the time of
// the last change is kept.
inline void agent_statuses(std::uint64_t mission) noexcept {
    std::uint32_t before[40];
    void* const counts = reinterpret_cast<void*>(mission + 0x9F08);
    std::memcpy(before, counts, sizeof before);
    std::memset(counts, 0, sizeof before);
    const auto n = ld<std::int32_t>(mission + 8);
    for (std::int32_t i = 0; i < n; ++i) {
        const std::uint64_t a = slot(mission, i);
        if (ld<std::int32_t>(a + 8) == 0 || ld<std::int32_t>(a + 0x28) != 0) continue;
        const auto team = ld<std::uint32_t>(a + 0x9F8);
        if (team > 7) continue;
        const std::uint64_t c = mission + 0x9F08 + static_cast<std::uint64_t>(4 * (static_cast<std::int64_t>(team) * 5 + ld<std::int32_t>(a + 0x30)));
        st(c, ld<std::uint32_t>(c) + 1);
    }
    if (std::memcmp(before, counts, sizeof before) != 0) {
        const auto now = ld<std::int64_t>(at.timers + 16);
        st(mission + 0x9FA8, (static_cast<float>(now) + (now < 0 ? 0x1p64F : 0.0F)) / 100000.0F);
    }
}
inline void agent_statuses_fn(CpuState* s) {
    agent_statuses(s->gpr[1]);
    win64_return(*s, 0);
}

// mbAgent::filterOtherAgent(rcx this, edx other, r8d flags, xmm3 greatest distance, [rsp+0x28] distance
// out). `ok` false: an exception unwinds through the sight test.
inline bool filter_agent(CpuState& s, std::uint64_t self, std::int32_t other_no, std::uint32_t flags, float reach, float& distance, bool& ok) {
    const auto mission = ld<std::uint64_t>(at.mission);
    const std::uint64_t other = slot(mission, other_no);
    const auto me = ld<std::int32_t>(self + 0xC), it = ld<std::int32_t>(other + 0xC);
    if (me == it || it == ld<std::int32_t>(self + 0x110) || ld<std::int32_t>(other + 0x30) != 1) return false;
    const bool horse = ld<std::int32_t>(other + 0x28) == 1;
    if (((flags & 0x10U) != 0 && !horse) || ((flags & 0x20U) != 0 && horse)) return false;
    if ((flags & 7U) != 0) {
        const std::int32_t r = agent_relation(mission, me, it);
        if (((flags & 1U) != 0 && r == -1) || ((flags & 2U) != 0 && r == 1) || ((flags & 4U) != 0 && r != -1 && r != 1)) return false;
    }
    if ((flags & 0x2000U) != 0) {
        std::uint64_t seen = 0;
        ok = call(s, at.can_see, {self, static_cast<std::uint32_t>(other_no), 0}, 0, 0.0F, &seen);
        if (!ok || (seen & 0xFFU) == 0) return false;
    }
    Vec to = sub(vec(other + 0x3C), vec(self + 0x3C));
    distance = normalize(to);
    if (reach >= 0.0F && distance > reach) return false;
    return (flags & 0x1000U) == 0 || !(-0.1F > dot(to, vec(self + 0x9510)));
}
inline void filter_agent_fn(CpuState* s) {
    const auto out = ld<std::uint64_t>(s->gpr[4] + 0x28);
    float distance = ld<float>(out);
    bool ok = true;
    const bool keep = filter_agent(*s, s->gpr[1], static_cast<std::int32_t>(s->gpr[2]), static_cast<std::uint32_t>(s->gpr[8]), xmm(*s, 3), distance, ok);
    if (!ok) return;
    st(out, distance);
    win64_return(*s, keep ? 1 : 0);
}

// mbAgent::aiFindBestFilteredAgentNo(rcx this, edx flags, xmm2 greatest distance): the best score of
// the agents that pass; near ones, ones with few others after them, and for a rider ones ahead.
inline void best_agent_fn(CpuState* s) {
    const std::uint64_t self = s->gpr[1];
    const auto flags = static_cast<std::uint32_t>(s->gpr[2]);
    const float reach = xmm(*s, 2);
    const auto mission = ld<std::uint64_t>(at.mission);
    const bool rides = active_slot(mission, ld<std::int32_t>(self + 0x110)) != 0;
    std::int32_t best = -1;
    float best_score = 0.0F, distance = 0.0F;
    for (std::int32_t i = 0; i < ld<std::int32_t>(mission + 8); ++i) {
        const std::uint64_t a = slot(mission, i);
        if (ld<std::int32_t>(a + 8) == 0) continue;
        bool ok = true;
        const bool keep = filter_agent(*s, self, i, flags, reach, distance, ok);
        if (!ok) return;
        if (!keep) continue;
        float near = 3.0F / (distance + 2.0F);
        if (!(1.0F >= near)) near = 1.0F;
        const float alone = 1.0F / (static_cast<float>(ld<std::int32_t>(a + 0x90C8)) + 7.0F);
        float ahead = 1.0F;
        if (rides && 40.0F > distance) {
            Vec to = sub(vec(a + 0x3C), vec(self + 0x3C));
            normalize(to);
            const float d = dot(to, vec(ld<std::uint64_t>(self + 0xAB0) + 0x70));
            if (d > 0.0F) ahead = d * d * (40.0F - distance) + 1.0F;
        }
        const float score = alone * near * ahead;
        if (score > best_score) best_score = score, best = i;
    }
    win64_return(*s, static_cast<std::uint32_t>(best));
}

// mbAgent::updateWalkingEffects(rcx agent): footstep sounds and dust when an animation passes one of its
// marks. Between marks it only moves four floats on.
inline bool walking_between_marks(std::uint64_t a) noexcept {
    const auto channels = ld<std::uint64_t>(ld<std::uint64_t>(ld<std::uint64_t>(a + 0xAB0) + 0x108) + layout().skel_channels);
    const auto progress = [channels](std::uint64_t c) {
        const float p = ld<float>(channels + c + 0x20);
        return ld<std::uint8_t>(channels + c + 0x64) == 0 && p >= 1.0F ? 1.0F : p;
    };
    const auto passes = [a](std::uint64_t action, std::uint64_t variation, std::uint32_t kinds, float from, float to) {
        const std::int64_t n = ld<std::int32_t>(a + action), v = ld<std::int32_t>(a + variation);
        if (n < 0 || v < 0) return false;
        const std::uint64_t anim = ld<std::uint64_t>(ld<std::uint64_t>(ld<std::uint64_t>(a + 0x8B0)) + static_cast<std::uint64_t>(n) * 96 + 0x48) + static_cast<std::uint64_t>(v) * 72;
        if ((ld<std::uint32_t>(anim) & kinds) == 0) return false;
        for (unsigned i = 1; i <= 4; ++i) {
            const float mark = ld<float>(anim + 4 * i);
            if (mark >= from && to > mark) return true;
        }
        return false;
    };
    const float lower = progress(0), upper = progress(0x78), lower_before = ld<float>(a + 0x927C);
    if (passes(0x878, 0x880, 0x200, ld<float>(a + 0x89C), upper)) return false;
    if (ld<std::int32_t>(a + 0x93F0) == 0 && passes(0x840, 0x848, 0x300, lower_before, lower)) return false;
    st(a + 0x864, lower);
    st(a + 0x89C, upper);
    st(a + 0x9280, lower_before);
    st(a + 0x927C, lower);
    return true;
}
inline void walking_fn(CpuState* s) {
    if (walking_between_marks(s->gpr[1])) win64_return(*s, 0);
    else orig.walking(s);
}

// ---- triggers

// The bit of a trigger's check interval: 0 for -1 up to 255 for -256, or -1 for any other.
inline int special_trigger_bit(float v) noexcept {
    if (!(v < 0.0F && v > -258.0F)) return -1;
    const float whole = std::floor(v);
    const int bit = -1 - (static_cast<int>(whole) + (v - whole > 0.5F ? 1 : 0));
    return bit < 256 ? bit : -1;
}

// mbTriggerManager::hasTrigger for the special events (-1 to -256): one bit each, remembered per
// manager. The list's address, its length and `trigger_changes` (moved on by everything that changes
// a list) tell when to look again.
inline std::atomic<std::uint64_t> trigger_changes{1};
// 1.1.5.9 keeps such bits itself, in the manager: a byte at +0x14 says that the 256 bits at +0x18 are
// made, and changing the list clears it. `install` puts the game's own function back; this copy of it runs
// only when that one was not kept (outside -256 to -1 it searches as before).
inline void has_trigger_own_bits(CpuState* s) {
    const std::uint64_t self = s->gpr[1];
    const auto want = static_cast<std::int32_t>(s->gpr[2]);
    if (want >= 0 || want < -256) {
        has_trigger_fn(s);
        return;
    }
    const std::atomic_ref made(*reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(self + 0x14)));
    if (made.load(std::memory_order_acquire) == 0) {
        std::uint32_t bits[8] = {};
        const auto list = ld<std::uint64_t>(self + 8);
        for (std::int32_t i = 0; i < ld<std::int32_t>(self); ++i) {
            const int bit = special_trigger_bit(ld<float>(list + 0x100ULL * static_cast<std::uint32_t>(i)));
            if (bit >= 0) bits[bit >> 5] |= 1U << (bit & 31);
        }
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(self + 0x18)), bits, sizeof bits);
        made.store(1, std::memory_order_release);
    }
    const unsigned bit = static_cast<unsigned>(-1 - want);
    win64_return(*s, (ld<std::uint32_t>(self + 0x18 + 4 * (bit >> 5)) >> (bit & 31U)) & 1U);
}
inline void has_trigger_fn_cached(CpuState* s) {
    if (layout().own_speedups) {
        has_trigger_own_bits(s);
        return;
    }
    struct Entry {
        std::uint64_t manager, list, change, bits[4];
        std::int32_t n;
    };
    static thread_local Entry cache[64] = {};
    const std::uint64_t self = s->gpr[1];
    const auto want = static_cast<std::int32_t>(s->gpr[2]);
    const auto n = ld<std::int32_t>(self);
    if (want >= 0 || want < -256 || n <= 8) {
        has_trigger_fn(s);
        return;
    }
    const auto list = ld<std::uint64_t>(self + 8);
    const std::uint64_t change = trigger_changes.load(std::memory_order_acquire);
    Entry& e = cache[((self >> 4) ^ (self >> 10)) & 63U];
    if (e.manager != self || e.list != list || e.n != n || e.change != change) {
        e = {self, list, change, {}, n};
        for (std::int32_t i = 0; i < n; ++i) {
            const int bit = special_trigger_bit(ld<float>(list + 0x100ULL * static_cast<std::uint32_t>(i)));
            if (bit >= 0) e.bits[bit >> 6] |= std::uint64_t{1} << (bit & 63);
        }
    }
    const unsigned bit = static_cast<unsigned>(-1 - want);
    win64_return(*s, (e.bits[bit >> 6] >> (bit & 63U)) & 1U);
}
template <GuestFn Originals::*kFn>
inline void changes_triggers_fn(CpuState* s) {
    trigger_changes.fetch_add(1, std::memory_order_acq_rel);
    (orig.*kFn)(s);
    trigger_changes.fetch_add(1, std::memory_order_acq_rel);
}

}  // namespace wse::recomp::game_native::opt
