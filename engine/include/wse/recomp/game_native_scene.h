// rglScene::frameMove on several cores, and the install table of `game_native_opt.h`.
//
// The game steps every object of a scene one after another on its main thread and gives only the
// skeletons to its worker threads. Here a batch of objects is one task for those same workers
// (`rglAsyncTaskPool`; the main thread helps in endBatch), made of the game's own functions.
// What is order dependent stays on the main thread, in the game's order: new particles (they draw
// from the game's one random sequence), physics positions and the scene grid.
// The game's own way is used when its setting for threaded skeleton animation is off, when it has no
// workers, for small scenes (menus, portraits), and while an object with a deforming mesh would run a
// module script. Idea: ParallelSceneFrameMove in github.com/favorPotato/wse2-cpu-opt-poc (MIT).

#pragma once

#include <array>
#include <mutex>
#include <vector>

#include "wse/recomp/game_native_opt.h"
#include "wse/recomp/kernel.h"

namespace wse::recomp::game_native::opt {

// A particle system that was moved but still has to get its new particles.
struct Emission {
    std::uint64_t system;
    float dt;
    std::array<std::uint8_t, 64> place;
};
struct Chunk {
    std::uint64_t scene = 0;
    float dt = 0.0F;
    std::uint32_t begin = 0, end = 0;
    bool systems = false;  // the scene's own particle systems instead of its objects
    std::vector<Emission> emissions;
};
inline constexpr std::uint32_t kChunks = 256;
inline Chunk chunks[kChunks];
inline std::atomic_flag scene_busy = ATOMIC_FLAG_INIT;
inline thread_local Chunk* my_chunk = nullptr;  // the batch this thread is working on

inline std::uint64_t list_size(std::uint64_t v) noexcept { return (ld<std::uint64_t>(v + 8) - ld<std::uint64_t>(v)) / 8; }
inline std::uint64_t list_at(std::uint64_t v, std::uint64_t i) noexcept { return ld<std::uint64_t>(ld<std::uint64_t>(v) + 8 * i); }

// rglParticleSystem::frameMove(rcx system, xmm1 dt, r8 parent transform, r9 camera). With nothing left
// to add (+0x16C) the game's function stops after moving the particles there are.
inline void particle_move_fn(CpuState* s) {
    const std::uint64_t ps = s->gpr[1];
    Chunk* const mine = my_chunk;
    if (mine == nullptr) {
        orig.particle_move(s);
        return;
    }
    // Two objects of different batches could hold the same system.
    static std::array<std::mutex, 64> locks;
    const std::lock_guard<std::mutex> lock(locks[(ps >> 5 ^ ps >> 11) & 63U]);
    const auto to_add = ld<std::int32_t>(ps + 0x16C);
    const float dt = xmm(*s, 1) + ld<float>(ps + 0x19C);
    const bool on = ld<std::uint8_t>(at.cfg_particles) != 0 || ld<std::uint8_t>(at.cfg_forced_particles) != 0 || (ld<std::uint8_t>(ps + 0xBC) & 1U) != 0;
    if (to_add <= 0 || !on || ld<float>(at.cfg_particle_interval) > dt) {
        orig.particle_move(s);
        return;
    }
    st<std::int32_t>(ps + 0x16C, 0);
    orig.particle_move(s);
    st(ps + 0x16C, to_add);
    Emission& e = mine->emissions.emplace_back();
    e.system = ps;
    e.dt = dt;
    std::memcpy(e.place.data(), reinterpret_cast<const void*>(ps + 0xC4), 64);
}

// The rest of that function: how many particles to add, by the game's random numbers.
inline float random_pair() noexcept {
    const std::uint64_t at_seed = layout().rand_seed;
    auto seed = ld<std::uint32_t>(at_seed);
    float r[2];
    for (float& f : r) {
        seed = seed * 0x343FDU + 0x269EC3U;
        f = static_cast<float>(static_cast<std::int32_t>((seed >> 16) & 0x7FFFU) % 15817) / 15817.0F;
    }
    st(at_seed, seed);
    return r[1] + r[0];
}
inline bool emit(CpuState& s, const Emission& e, std::uint64_t camera) {
    const std::uint64_t ps = e.system;
    std::memcpy(reinterpret_cast<void*>(ps + 0xC4), e.place.data(), 64);
    float rate = (static_cast<float>(ld<std::int32_t>(ps + 0x16C)) + 10.0F) / (static_cast<float>(ld<std::int32_t>(ps + 0x170)) + 10.0F);
    if (0.0F > rate) rate = 0.0F;
    else if (rate > 1.0F) rate = 1.0F;
    rate = rate * ld<float>(ps + 0x168) * e.dt;
    if ((ld<std::uint8_t>(ps + 0xBC) & 4U) == 0) {
        const Vec d = sub(vec(ps + 0xF4), vec(camera));
        const float reach = ld<float>(at.cfg_particle_degrade);
        float far = reach * reach / dot(d, d);
        if (0.0F > far) far = 0.0F;
        else if (far > 1.0F) far = 1.0F;
        rate *= far;
    }
    rate += ld<float>(ps + 0x174);
    st(ps + 0x174, rate);
    for (float next = random_pair(); ld<float>(ps + 0x174) > next; next = random_pair()) {
        const auto left = ld<std::int32_t>(ps + 0x16C);
        if (left <= 0) break;
        st(ps + 0x16C, left - 1);
        st(ps + 0x174, ld<float>(ps + 0x174) - next);
        const std::uint64_t n = (ld<std::uint64_t>(ps + 0x18) - ld<std::uint64_t>(ps + 0x10)) / 0x60;
        if (!call(s, at.particle_resize, {ps + 0x10, n + 1})) return false;
        if (!call(s, at.particle_init, {ps, ld<std::uint64_t>(ps + 0x18) - 0x60})) return false;
    }
    return true;
}

// An object's bounds grow with its particles.
inline void grow_bounds(std::uint64_t ent, std::uint64_t systems) noexcept {
    for (std::uint64_t i = 0, n = list_size(systems); i < n; ++i) {
        const float r = ld<float>(list_at(systems, i) + 0x17C);
        if (!(r > ld<float>(ent + 0x140))) continue;
        st(ent + 0x140, r);
        const Vec c = vec(ent + 0x130);
        st(ent + 0x120, Vec{c.x + r, c.y + r, c.z + r});
        st(ent + 0x110, Vec{c.x - r, c.y - r, c.z - r});
    }
}

inline float entity_dt(std::uint64_t ent, float dt) noexcept {  // a character has a speed of its own
    const auto no = ld<std::int32_t>(ent + 0xC);
    return ld<std::int32_t>(ent + 0x10) == 11 && no >= 0 ? dt * ld<float>(slot(ld<std::uint64_t>(at.mission), no) + 0x95B0) : dt;
}

// rglEntity::frameMove up to its physics position (updatePosition).
inline bool step_entity(CpuState& s, std::uint64_t ent, float dt, std::uint64_t camera) {
    const Layout& l = layout();
    const std::uint64_t place = ent + 0x60;
    dt = entity_dt(ent, dt);
    const auto body = ld<std::uint64_t>(ent + 0xA0);
    if (ld<std::uint8_t>(ent + 0xCC) != 0 && body != 0) {
        std::uint64_t type = 0;
        if (!call(s, ld<std::uint64_t>(ld<std::uint64_t>(body) + 8), {body}, 0, 0.0F, &type)) return false;
        if ((static_cast<std::uint32_t>(type) != 3 || ld<std::uint8_t>(at.cfg_moveable) != 0 || ld<std::uint8_t>(at.cfg_edit) != 0 ||
             (ld<std::uint32_t>(body + 0x14) & 0x8E0000U) != 0) &&
            !call(s, at.update_collision_bounds, {ent})) {
            return false;
        }
    }
    const auto skeleton = ld<std::uint64_t>(ent + 0x108);
    if (skeleton != 0 && ld<std::uint8_t>(skeleton + l.skel_frozen) == 0) {  // as its worker task
        st(skeleton + l.skel_dt, dt);
        std::memcpy(reinterpret_cast<void*>(skeleton + l.skel_transform), reinterpret_cast<const void*>(place), 64);
        std::memcpy(reinterpret_cast<void*>(skeleton + l.skel_camera), reinterpret_cast<const void*>(camera), 16);
        if (!call(s, at.skeleton_async, {skeleton})) return false;
    }
    for (std::uint64_t i = 0; i < list_size(ent + 0x160); ++i) {
        const std::uint64_t mesh = list_at(ent + 0x160, i);
        if (list_size(mesh + 0x178) == 0) continue;
        if (!call(s, at.mesh_move, {mesh, 0, place, camera}, 1, dt)) return false;
        grow_bounds(ent, mesh + 0x178);
    }
    for (std::uint64_t i = 0; i < list_size(ent + 0x148); ++i) {
        const std::uint64_t mm = list_at(ent + 0x148, i);
        const std::uint64_t shown = mm + 0x48 + static_cast<std::uint64_t>(ld<std::int32_t>(mm + 0xC4) * std::int64_t{24});
        bool moves = ld<std::int32_t>(mm + 0xC) > 0;  // deforming
        for (std::uint64_t j = 0; !moves && j < list_size(shown); ++j) moves = list_size(list_at(shown, j) + 0x178) != 0;
        if (moves && !call(s, at.metamesh_move, {mm, ent, 0, place, camera}, 2, dt)) return false;
        if (ld<std::int32_t>(mm + 0xC0) <= 0) continue;
        for (std::uint64_t j = 0; j < list_size(mm + 0x48); ++j) grow_bounds(ent, list_at(mm + 0x48, j) + 0x178);
    }
    for (std::uint64_t i = 0; i < list_size(ent + 0x300); ++i) {
        if (!call(s, at.particle_move, {list_at(ent + 0x300, i), 0, place, camera}, 1, dt)) return false;
    }
    grow_bounds(ent, ent + 0x300);
    const auto rigid = ld<std::uint64_t>(ent + 0xF8);
    if (ld<std::uint8_t>(ent + 0xC8) != 0 && rigid != 0 && ld<std::uint16_t>(ent + 0xCA) == 0 && ld<std::uint64_t>(l.physics_world) != 0) {
        const auto state = ld<std::int32_t>(rigid + 0xF8);
        st<std::uint8_t>(ent + 0x100, state != 5 && state != 6 && state != 2);
    }
    return true;
}

// The end of rglEntity::frameMove (main thread).
inline bool finish_entity(CpuState& s, std::uint64_t ent, float dt) {
    if (ld<std::uint64_t>(ent + 0xF0) != 0 && (ld<std::uint16_t>(ent + 0xCA) != 0 || ld<std::uint8_t>(ent + 0x100) != 0) &&
        !call(s, at.update_position, {ent}, 1, entity_dt(ent, dt))) {
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(ent + 0x20), reinterpret_cast<const void*>(ent + 0x60), 64);
    for (const std::uint64_t flag : {ent + 0xCA, ent + 0xCC}) {  // "changed" becomes "changed last time"
        st(flag + 1, ld<std::uint8_t>(flag));
        st<std::uint8_t>(flag, 0);
    }
    const auto shadow = ld<std::uint64_t>(ent + 0x2D8);
    if (shadow != 0 && ld<std::uint16_t>(ent + 0x1B0) == 0) {
        st<std::int32_t>(shadow + 0x50, 0);
        st<std::uint64_t>(ent + 0x2D8, 0);
    }
    st<std::uint16_t>(ent + 0x1B0, 0x100);
    return true;
}

// In a big battle a batch's objects, their skeletons and the bones come from memory one by one: a third
// of the time these updates take (544 agents, 2026-12-22). Reads the next ones ahead: an object, then
// its skeleton, then of each bone the line its blending starts with.
inline void prefetch_objects(std::uint64_t list, std::uint32_t i, std::uint32_t end) noexcept {
    if (!prefetch_on.load(std::memory_order_relaxed)) return;
    if (i + 3 < end) {
        for (const std::uint64_t line : {0xCU, 0xA0U, 0x108U, 0x148U, 0x300U}) prefetch(list_at(list, i + 3) + line);
    }
    if (i + 2 < end) {
        const auto skeleton = ld<std::uint64_t>(list_at(list, i + 2) + 0x108);
        for (const std::uint64_t line : {std::uint64_t{0}, layout().skel_dt}) prefetch(skeleton + line);
    }
    if (i + 1 < end) {
        const auto skeleton = ld<std::uint64_t>(list_at(list, i + 1) + 0x108);
        if (skeleton == 0) return;
        const auto bones = ld<std::uint64_t>(skeleton + 8);
        for (std::int32_t b = 0; b < std::min(ld<std::int32_t>(skeleton), 32); ++b) prefetch(bones + 0x268ULL * static_cast<std::uint32_t>(b) + 0x258);
    }
}

// FrameMoveSkeletonAsync(rcx skeleton), the function of the game's worker tasks: one of our batches
// instead of a skeleton runs that batch.
inline void skeleton_async_fn(CpuState* s) {
    const std::uint64_t arg = s->gpr[1];
    if (arg < host(chunks) || arg >= host(chunks + kChunks)) {
        orig.skeleton_async(s);
        return;
    }
    Chunk& c = *reinterpret_cast<Chunk*>(static_cast<std::uintptr_t>(arg));
    my_chunk = &c;
    const std::uint64_t camera = c.scene + 0x480;
    for (std::uint32_t i = c.begin; i < c.end; ++i) {
        const std::uint64_t x = list_at(c.scene + (c.systems ? 0x1A0 : 0xD0), i);
        if (!c.systems) prefetch_objects(c.scene + 0xD0, i, c.end);
        if (!(c.systems ? call(*s, at.particle_move, {x, 0, x + 0xC4, camera}, 1, c.dt) : step_entity(*s, x, c.dt, camera))) {
            my_chunk = nullptr;
            return;
        }
    }
    my_chunk = nullptr;
    win64_return(*s, 0);
}

// Runs a list of the scene in batches, then adds the new particles in the list's order.
inline bool run_batches(CpuState& s, std::uint64_t scene, float dt, bool systems, std::uint32_t n, std::uint32_t least) {
    if (n == 0) return true;
    const game_build::Build& b = game_build::current();
    // As rglScene::frameMove starts its batch. With `pool_owner` another thread may have one open: then
    // addTask below runs each part here and now, and endBatch leaves the other thread's batch alone.
    std::uint32_t none = 0;
    if (!b.pool_owner || std::atomic_ref(*reinterpret_cast<std::uint32_t*>(at.task_pool + b.pool_in_batch_off)).compare_exchange_strong(none, kernel::Kernel::tid_of(s))) {
        st<std::int32_t>(at.task_pool + 0x78, 0);
        if (b.pool_unreleased_off != 0) st<std::int32_t>(at.task_pool + b.pool_unreleased_off, 0);
        st<std::int32_t>(at.task_pool + b.pool_started_off, 0);
        st<std::int32_t>(at.task_pool + b.pool_completed_off, 0);
        if (!b.pool_owner) st<std::uint8_t>(at.task_pool + b.pool_in_batch_off, 1);
    }
    const std::uint32_t size = std::max(least, (n + kChunks - 1) / kChunks);
    std::uint32_t used = 0;
    for (std::uint32_t i = 0; i < n; i += size, ++used) {
        Chunk& c = chunks[used];
        c.scene = scene, c.dt = dt, c.begin = i, c.end = std::min(n, i + size), c.systems = systems;
        c.emissions.clear();
        if (!call(s, at.add_task, {at.task_pool, at.skeleton_async, host(&c)})) return false;
    }
    if (!call(s, at.end_batch, {at.task_pool})) return false;
    for (std::uint32_t i = 0; i < used; ++i) {
        for (const Emission& e : chunks[i].emissions) {
            if (!emit(s, e, scene + 0x480)) return false;
        }
    }
    return true;
}

// Whether stepping this object could run a module script: a scene prop with a deforming mesh and a
// trigger for the end of an animation, -76 or -108 (see rglMetaMesh::frameMove). Without such a
// trigger the game still sets two trigger parameters for the prop: here the last batch to do so wins,
// not the last prop. Only a script that reads a parameter its own trigger does not have could tell.
inline bool runs_script(std::uint64_t ent) noexcept {
    const auto no = ld<std::int32_t>(ent + 0xC);
    if (ld<std::int32_t>(ent + 0x10) != 12 || no < 0) return false;
    bool deforms = false;
    for (std::uint64_t i = 0; !deforms && i < list_size(ent + 0x148); ++i) deforms = ld<std::int32_t>(list_at(ent + 0x148, i) + 0xC) > 0;
    if (!deforms) return false;
    const std::uint64_t object = ld<std::uint64_t>(ld<std::uint64_t>(ld<std::uint64_t>(at.mission) + layout().mission_objects) + 8ULL * static_cast<std::uint32_t>(no >> 4)) +
                                 static_cast<std::uint64_t>(no & 15) * 0x220;
    const auto kind = ld<std::int32_t>(object + 0x160);
    if (kind != 0 && kind != 10) return false;
    const std::uint64_t prop = ld<std::uint64_t>(at.scene_props) + static_cast<std::uint64_t>(ld<std::int32_t>(object + 0x164)) * layout().prop_size;
    const std::uint64_t count = prop + layout().prop_triggers;
    const auto triggers = ld<std::uint64_t>(count + 8);
    for (std::int32_t i = 0; i < ld<std::int32_t>(count); ++i) {
        const float v = ld<float>(triggers + 0x78ULL * static_cast<std::uint32_t>(i));
        if (std::fabs(v + 76.0F) <= 0.5F || std::fabs(v + 108.0F) <= 0.5F) return true;
    }
    return false;
}

// rglScene::frameMove(rcx scene, xmm1 dt).
inline bool move_scene(CpuState& s, std::uint64_t scene, float dt) {
    const std::uint64_t objects = scene + 0xD0, fresh = scene + 0xE8, systems = scene + 0x1A0;
    for (std::uint64_t i = 0; i < list_size(fresh); ++i) {
        const std::uint64_t ent = list_at(fresh, i);
        if (!call(s, at.compute_body_bounds, {ent}) || !call(s, at.push_back, {objects, host(&ent)})) return false;
    }
    st(fresh + 8, ld<std::uint64_t>(fresh));
    const auto n = static_cast<std::uint32_t>(list_size(objects));
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint64_t ent = list_at(objects, i);
        if (ld<std::uint64_t>(ent + 0xE8) != 0 && !call(s, at.move_with_parent, {ent}, 1, dt)) return false;
    }
    if (!run_batches(s, scene, dt, false, n, 16)) return false;
    for (std::uint32_t i = 0; i < n; ++i) {
        if (!finish_entity(s, list_at(objects, i), dt)) return false;
    }
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint64_t ent = list_at(objects, i);
        if (ld<std::uint8_t>(ent + 0xC8) != 0 && ld<std::uint64_t>(ent + 0xF0) != 0) {
            for (const std::uint64_t k : {std::uint64_t{0}, std::uint64_t{8}}) {  // getMinBound, getMaxBound
                const auto body = ld<std::uint64_t>(ent + 0xF0);
                std::uint64_t bound = 0;
                if (!call(s, ld<std::uint64_t>(ld<std::uint64_t>(body) + 0x48 + k), {body}, 0, 0.0F, &bound)) return false;
                std::memcpy(reinterpret_cast<void*>(ent + 0xA8 + 2 * k), reinterpret_cast<const void*>(bound), 16);
            }
        } else if (ld<std::uint64_t>(ent + 0xA0) == 0 || ld<std::uint16_t>(ent + 0xCC) == 0) {
            continue;
        }
        if (!call(s, at.grid_remove, {scene, ent}) || !call(s, at.grid_add, {scene, ent})) return false;
    }
    if (!run_batches(s, scene, dt, true, static_cast<std::uint32_t>(list_size(systems)), 8)) return false;
    // Particle systems with nothing left go behind the others (+0x1B8: how many still run).
    const auto all = ld<std::uint64_t>(systems);
    auto running = static_cast<std::int32_t>(list_size(systems));
    for (std::int32_t i = 0; i < running;) {
        const std::uint64_t here = all + 8ULL * static_cast<std::uint32_t>(i);
        const auto ps = ld<std::uint64_t>(here);
        if (ld<std::int32_t>(ps + 0x16C) > 0 || ld<std::uint64_t>(ps + 0x10) != ld<std::uint64_t>(ps + 0x18)) {
            ++i;
            continue;
        }
        const std::uint64_t last = all + 8ULL * static_cast<std::uint32_t>(--running);
        st(here, ld<std::uint64_t>(last));
        st(last, ps);
    }
    st(scene + 0x1B8, running);
    return true;
}
inline void scene_move_fn(CpuState* s) {
    const std::uint64_t scene = s->gpr[1], objects = scene + 0xD0, fresh = scene + 0xE8;
    bool parallel = ld<std::uint8_t>(at.cfg_threaded) != 0 && list_size(at.task_pool) != 0 && my_chunk == nullptr &&
                    (list_size(objects) + list_size(fresh) >= 32 || list_size(scene + 0x1A0) >= 16);
    for (const std::uint64_t list : {objects, fresh}) {
        for (std::uint64_t i = 0; parallel && i < list_size(list); ++i) parallel = !runs_script(list_at(list, i));
    }
    if (!parallel || scene_busy.test_and_set(std::memory_order_acquire)) {
        orig.scene_move(s);
        return;
    }
    const bool done = move_scene(*s, scene, xmm(*s, 1));
    scene_busy.clear(std::memory_order_release);
    if (done) win64_return(*s, 0);
}

// ---- start-up

// mbStartingWindow::doStep(rcx this), once per shown frame. Step 4 creates one texture a call: 5004
// of them took 84 s at 60 FPS, 9.5 s of it work (the mod Vasnar, 2026-12-22). Eight a frame here. The
// last one also sets the shaders up, so it keeps a frame of its own, after the others are created.
inline void start_step_fn(CpuState* s) {
    const std::uint64_t window = s->gpr[1], rsp = s->gpr[4];
    for (int more = 7; more > 0; --more) {
        const auto next = ld<std::int32_t>(window + 0x8C);
        if (ld<std::int32_t>(window + 0x88) != 4 || next < 0 || next + 2 >= ld<std::int32_t>(window + 0x90)) break;
        orig.start_step(s);
        if (s->unwind_rsp != 0) return;
        s->gpr[1] = window;  // call it again: its return address is still on the stack
        s->gpr[4] = rsp;
    }
    orig.start_step(s);
}

// ---- saving

// fread/fwrite(rcx data, rdx size, r8 count, r9 FILE). A save writes its fields one call each and then
// reads the whole file back one byte a call to check it: about 5 s (Prophesy of Pendor), nearly all
// of it entering and leaving the file's lock. Here a request that the file's buffer covers whole is
// one copy under that lock; everything else (an empty or full buffer, the end of the file, errors,
// stdin/stdout/stderr, a file another thread holds) is the game's own function.
// FILE: +0 next byte, +8 bytes left in the buffer, +0x18 flags, +0x30 critical section.
template <bool kWrite>
inline void file_fn(CpuState* s) {
    const std::uint64_t data = s->gpr[1], size = s->gpr[2], count = s->gpr[8], file = s->gpr[9];
    const GuestFn original = kWrite ? orig.write_file : orig.read_file;
    // A buffer holds at most 2 GB, so neither factor of a request it covers is larger.
    if (data == 0 || file == 0 || size - 1U >= 0x7FFFFFFFU || count - 1U >= 0x7FFFFFFFU) return original(s);
    const std::uint64_t bytes = size * count, cs = file + 0x30;
    auto* const lock = reinterpret_cast<kernel::HostCs*>(static_cast<std::uintptr_t>(ld<std::uint64_t>(cs + kernel::cso::lock_semaphore)));
    // An owner may be this very thread, which must not try the lock again.
    if (ld<std::uint64_t>(cs + kernel::cso::debug_info) != ~std::uint64_t{0} || lock == nullptr || lock->owner.load() != 0 || !lock->m.try_lock()) return original(s);
    const auto next = ld<std::uint64_t>(file);
    const auto left = ld<std::int32_t>(file + 8);
    const bool covered = left > 0 && bytes <= static_cast<std::uint64_t>(left) && next != 0 && (ld<std::uint32_t>(file + 0x18) & (kWrite ? 0x108U : 0x10CU)) != 0;
    if (covered) {
        auto* const buffer = reinterpret_cast<void*>(static_cast<std::uintptr_t>(next));
        auto* const other = reinterpret_cast<void*>(static_cast<std::uintptr_t>(data));
        std::memmove(kWrite ? buffer : other, kWrite ? other : buffer, static_cast<std::size_t>(bytes));
        st(file + 8, left - static_cast<std::int32_t>(bytes));
        st(file, next + bytes);
    }
    lock->m.unlock();
    if (!covered) return original(s);
    win64_return(*s, count);
}

// ---- install

struct Hook {
    std::string_view name;
    GuestFn fn;
    GuestFn Originals::*original;
};
// Every name here goes into the translation's `hooked_vas` too (`is_hook`), or callers in the same
// batch keep calling the translated copy.
inline constexpr Hook kHooks[] = {
    {"?setAabb@?$btAxisSweep3Internal@G@@UEAAXPEAUbtBroadphaseProxy@@AEBVbtVector3@@1PEAVbtDispatcher@@@Z", &sweep_set_aabb_fn, &Originals::sweep_set_aabb},
    {"?setAabb@btDbvtBroadphase@@UEAAXPEAUbtBroadphaseProxy@@AEBVbtVector3@@1PEAVbtDispatcher@@@Z", &dbvt_set_aabb_fn, &Originals::dbvt_set_aabb},
    {"?rglCheckCapsuleSphereIntersection@@YAXPEBVrglCapsule@@PEBVrglSphere@@HPEAUrglIntersectionPoint@@AEAH@Z", &capsule_sphere_fn, &Originals::capsule_sphere},
    {"??$_Sort@PEAUrglRenderMeshSortEntry@@_JP6A_NAEBU1@0@Z@std@@YAXPEAUrglRenderMeshSortEntry@@0_JP6A_NAEBU1@2@Z@Z", &sort_fn, &Originals::sort},
    {"?setMesh@rglRenderMesh@@QEAAXPEAVrglMesh@@@Z", &set_mesh_fn, &Originals::set_mesh},
    {"?getMeshWorldMatrix@rglRenderer@@QEAAXPEAVrglRenderContext@@PEAVrglRenderMesh@@PEAU_D3DXMATRIXA16@@@Z", &world_matrix_fn, &Originals::world_matrix},
    {"?render@rglBone@@QEAAXPEAVrglRenderContext@@AEBVrglTransform@@M@Z", &bone_render_fn, &Originals::bone_render},
    {"?renderPreciseShadow@rglEntity@@QEAAXXZ", &precise_shadow_fn, &Originals::precise_shadow},
    {"?getAgentRelation@mbMission@@QEAAHHH@Z", &agent_relation_fn, &Originals::agent_relation},
    {"?updateAgentStatuses@mbMission@@QEAAXXZ", &agent_statuses_fn, &Originals::agent_statuses},
    {"?filterOtherAgent@mbAgent@@QEAA_NHIMAEAM@Z", &filter_agent_fn, &Originals::filter_agent},
    {"?aiFindBestFilteredAgentNo@mbAgent@@QEAAHIM@Z", &best_agent_fn, &Originals::best_agent},
    {"?updateWalkingEffects@mbAgent@@QEAAXXZ", &walking_fn, &Originals::walking},
    {"?readStream@mbTriggerManager@@QEAAXAEAVrglStream@@PEBD@Z", &changes_triggers_fn<&Originals::read_triggers>, &Originals::read_triggers},
    {"?addTrigger@mbTriggerManager@@QEAAHAEBVmbTrigger@@@Z", &changes_triggers_fn<&Originals::add_trigger>, &Originals::add_trigger},
    {"?removeTrigger@mbTriggerManager@@QEAA_NH@Z", &changes_triggers_fn<&Originals::remove_trigger>, &Originals::remove_trigger},
    {"?frameMove@rglScene@@QEAAXM@Z", &scene_move_fn, &Originals::scene_move},
    {"?frameMove@rglParticleSystem@@QEAAXMAEBVrglTransform@@AEBVrglVector4@@@Z", &particle_move_fn, &Originals::particle_move},
    {"?FrameMoveSkeletonAsync@@YAXPEAVrglSkeleton@@@Z", &skeleton_async_fn, &Originals::skeleton_async},
    {"?doStep@mbStartingWindow@@QEAA_NXZ", &start_step_fn, &Originals::start_step},
    {"fread", &file_fn<false>, &Originals::read_file},
    {"fwrite", &file_fn<true>, &Originals::write_file}};
// Only ever called through a vtable, which already looks them up here: the translator needs no separate
// copy of their callers, so these stay out of `is_hook` and leave prepared games as they are. A build
// without the names keeps the game's own.
inline constexpr Hook kVirtualHooks[] = {
    {"?cleanProxyFromPairs@btHashedOverlappingPairCache@@UEAAXPEAUbtBroadphaseProxy@@PEAVbtDispatcher@@@Z", &clean_pairs_fn, &Originals::clean_pairs},
    {"?removeOverlappingPairsContainingProxy@btHashedOverlappingPairCache@@UEAAXPEAUbtBroadphaseProxy@@PEAVbtDispatcher@@@Z", &remove_pairs_fn, &Originals::remove_pairs}};
inline bool is_hook(std::string_view name) noexcept {
    return std::any_of(std::begin(kHooks), std::end(kHooks), [name](const Hook& h) { return h.name == name; });
}

struct Symbol {
    std::string_view name;
    std::uint64_t Addr::*to;
};
inline constexpr Symbol kSymbols[] = {
    {"?g_mission@@3PEAVmbMission@@EA", &Addr::mission},
    {"?g_timersTotal@@3PA_KA", &Addr::timers},
    {"?s_lodLevels@rglMetaMesh@@2PAMA", &Addr::lod_levels},
    {"?g_taskPool@@3VrglAsyncTaskPool@@A", &Addr::task_pool},
    {"?g_renderer@@3VrglRenderer@@A", &Addr::renderer},
    {"??_7btNullPairCache@@6B@", &Addr::vt_null_pair_cache},
    {"??_7btDbvtBroadphase@@6B@", &Addr::vt_dbvt_broadphase},
    {"?update@btDbvt@@QEAAXPEAUbtDbvtNode@@AEAUbtDbvtAabbMm@@@Z", &Addr::dbvt_update},
    {"?computePlanes@rglCamera@@QEAAXXZ", &Addr::compute_planes},
    {"?computeShadowTransform@rglEntity@@QEAAXAEAVrglTransform@@AEAVrglColor@@@Z", &Addr::shadow_transform},
    {"?render@rglEntity@@QEAAXPEAVrglRenderContext@@AEAVrglSceneReflectionsData@@_N@Z", &Addr::entity_render},
    {"?render@rglSkeleton@@QEAAXPEAVrglRenderContext@@AEBVrglTransform@@M@Z", &Addr::skeleton_render},
    {"?contains@?$rglMap@HPEAVrglEntity@@@@QEBA_NAEBH@Z", &Addr::map_contains},
    {"??A?$unordered_map@HPEAVrglEntity@@U?$hash@H@std@@U?$equal_to@H@3@V?$allocator@U?$pair@$$CBHPEAVrglEntity@@@std@@@3@@std@@QEAAAEAPEAVrglEntity@@AEBH@Z", &Addr::map_at},
    {"?canSeeAgent@mbAgent@@QEAA_NHPEAVrglBodyPart@@@Z", &Addr::can_see},
    {"?bAllBodiesAreMoveable@Physics@rglConfig@@2_NA", &Addr::cfg_moveable},
    {"?bEditMode@General@rglConfig@@2_NA", &Addr::cfg_edit},
    {"?bThreadedSkeletalAnimation@Threads@rglConfig@@2_NA", &Addr::cfg_threaded},
    {"?bParticleSystems@ParticleSystems@rglConfig@@2_NA", &Addr::cfg_particles},
    {"?bHasForcedParticles@ParticleSystems@rglConfig@@2_NA", &Addr::cfg_forced_particles},
    {"?fParticleSystemUpdateInterval@ParticleSystems@rglConfig@@2MA", &Addr::cfg_particle_interval},
    {"?fParticleSystemDegradeDistance@ParticleSystems@rglConfig@@2MA", &Addr::cfg_particle_degrade},
    {"?g_sceneProps@@3PEAVmbSceneProp@@EA", &Addr::scene_props},
    {"?computeBodyBounds@rglEntity@@QEAAXXZ", &Addr::compute_body_bounds},
    {"?push_back@?$vector@PEAVmbPresentationContainer@@V?$allocator@PEAVmbPresentationContainer@@@std@@@std@@QEAAXAEBQEAVmbPresentationContainer@@@Z", &Addr::push_back},
    {"?moveWithParent@rglEntity@@QEAAXM@Z", &Addr::move_with_parent},
    {"?updateCollisionBodyBounds@rglEntity@@QEAAXXZ", &Addr::update_collision_bounds},
    {"?frameMove@rglMetaMesh@@QEAAXPEAVrglEntity@@MAEBVrglTransform@@AEBVrglVector4@@@Z", &Addr::metamesh_move},
    {"?frameMove@rglMesh@@QEAAXMAEBVrglTransform@@AEBVrglVector4@@@Z", &Addr::mesh_move},
    {"?updatePosition@rglEntity@@QEAAXM@Z", &Addr::update_position},
    {"?removeEntity@rglSceneGrid@@QEAAXPEAVrglEntity@@@Z", &Addr::grid_remove},
    {"?addEntity@rglSceneGrid@@QEAAXPEAVrglEntity@@@Z", &Addr::grid_add},
    {"?FrameMoveSkeletonAsync@@YAXPEAVrglSkeleton@@@Z", &Addr::skeleton_async},
    {"?addTask@rglAsyncTaskPool@@QEAAXP6AXPEAX@Z0@Z", &Addr::add_task},
    {"?endBatch@rglAsyncTaskPool@@QEAAXXZ", &Addr::end_batch},
    {"?frameMove@rglParticleSystem@@QEAAXMAEBVrglTransform@@AEBVrglVector4@@@Z", &Addr::particle_move},
    {"?initializeParticle@rglParticleSystem@@QEAAXAEAVrglParticle@@@Z", &Addr::particle_init},
    {"?resize@?$vector@VrglParticle@@V?$allocator@VrglParticle@@@std@@@std@@QEAAX_K@Z", &Addr::particle_resize}};

// rglEntity::render in 1.1.5.9, with one more argument.
inline constexpr std::string_view kEntityRender1159 =
    "?render@rglEntity@@QEAAXPEAVrglRenderContext@@AEAVrglSceneReflectionsData@@_NPEBVrglSkeletonSubmission@@@Z";

// Installs all of `kHooks` or, when a name is missing, nothing; `kVirtualHooks` one by one, not counted in
// the result. `find(name)`: its address in the exe, or 0.
// Call after `set_current(build)` and before guest threads run. Returns how many functions.
template <class Find>
inline std::size_t install(Runtime& rt, const Find& find) {
    // Left to the game where it is faster by itself (`own_speedups`): sorting, mesh copies and the triggers.
    // hasTrigger was replaced before this; it goes back (`has_trigger_own_bits` stays if it was not kept).
    const bool own = layout().own_speedups;
    const auto left = [own](const Hook& h) {
        return own && (h.original == &Originals::sort || h.original == &Originals::set_mesh || h.original == &Originals::read_triggers ||
                       h.original == &Originals::add_trigger || h.original == &Originals::remove_trigger);
    };
    for (const Symbol& s : kSymbols) {
        at.*s.to = find(s.name);
        if (at.*s.to == 0 && own && s.to == &Addr::entity_render) at.*s.to = find(kEntityRender1159);
        if (at.*s.to == 0) return 0;
    }
    std::size_t on = 0;
    for (const Hook& h : kHooks) {
        if (left(h)) continue;
        const std::uint64_t va = find(h.name);
        orig.*h.original = va != 0 ? rt.find(va) : nullptr;
        if (orig.*h.original == nullptr) return 0;
    }
    for (const Hook& h : kHooks) {
        if (left(h)) continue;
        (void)rt.override_function(find(h.name), h.fn);
        ++on;
    }
    if (own && game_build::own_has_trigger != nullptr) (void)rt.override_function(game_build::current().has_trigger, game_build::own_has_trigger);
    at.cfg_max_frame_rate = find("?iMaxFrameRate@General@rglConfig@@2HA");
    at.d3d_app = find("?g_D3DApp@@3VCD3DApplication@@A");
    at.vt_pair_cache = find("??_7btHashedOverlappingPairCache@@6B@");
    for (const Hook& h : kVirtualHooks) {
        const std::uint64_t va = find(h.name);
        orig.*h.original = va != 0 ? rt.find(va) : nullptr;
        if (at.vt_pair_cache != 0 && orig.*h.original != nullptr) (void)rt.override_function(va, h.fn);
    }
    return on;
}

}  // namespace wse::recomp::game_native::opt
