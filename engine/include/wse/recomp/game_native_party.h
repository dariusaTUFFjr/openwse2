// Host version of the world map's party target search, installed over the translated one with
// `Runtime::override_function`. On the phone on the World of Vasnar map (time moving)
// mbParty::aiCollectPossibleTargets took ~20% of the game thread and the party hash lookup it
// calls ~5% (simpleperf, 1.1.5.8, symbolized against the PDB). It walks every party for every
// party that thinks; nearly all of that time is the processor waiting for each 22 KB party's
// fields. This version reads the same fields in the same order and asks for the next parties'
// fields ahead of time (a prefetch never faults and changes no memory).
//
// Exactness: `engine/tests/game_native_party_test.inc` maps the exe at its image base on an x86-64
// Linux host and runs the ORIGINAL bytes of aiCollectPossibleTargets (with its own getRawIndex,
// isValidParty and getDetectability) on the real CPU against this, on random fake worlds; the
// three callees with game state (getSkill, isNight, executeMappedScript) are the same fake
// functions for both. It compares the whole world, the result array and count, the script result
// global and the home slots, and the calls made, in order.

#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/runtime.h"

#pragma STDC FP_CONTRACT OFF

namespace wse::recomp::game_native {

namespace party_detail {
inline std::uint32_t ld32(std::uint64_t a) noexcept {
    std::uint32_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), 4);
    return v;
}
inline std::int32_t ldi(std::uint64_t a) noexcept { return static_cast<std::int32_t>(ld32(a)); }
inline std::uint64_t ld64(std::uint64_t a) noexcept {
    std::uint64_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), 8);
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
inline void st64(std::uint64_t a, std::uint64_t v) noexcept {
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, 8);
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
// One scalar SSE operation with its NaN rules: the first NaN operand (quieted), else the default
// NaN 0xFFC00000 for an invalid operation.
inline float sse_nan(float a, float b, float r) noexcept {
    if (is_nan(a)) return from_bits(bits(a) | 0x00400000U);
    if (is_nan(b)) return from_bits(bits(b) | 0x00400000U);
    return is_nan(r) ? from_bits(0xFFC00000U) : r;
}
inline float add(float a, float b) noexcept { return sse_nan(a, b, a + b); }
inline float sub(float a, float b) noexcept { return sse_nan(a, b, a - b); }
inline float mul(float a, float b) noexcept { return sse_nan(a, b, a * b); }
inline float sqrt_ss(float a) noexcept {
    if (is_nan(a)) return from_bits(bits(a) | 0x00400000U);
    if (a < 0.0F) return from_bits(0xFFC00000U);
    return std::sqrt(a);
}

// The party hash vector (mbGame + 0x4F8): {int id, int raw} x 10007, then the slot count at
// +0x138BC, the page table (16 slots of 0x5810 bytes a page) at +0x138D8, the end id at +0x138F0.
inline constexpr std::uint64_t kCountOff = 0x138BC;
inline constexpr std::uint64_t kPagesOff = 0x138D8;
inline constexpr std::uint64_t kEndOff = 0x138F0;
inline constexpr std::uint64_t kSlotSize = 0x5810;

inline std::uint64_t slot_at(std::uint64_t hv, std::int32_t raw) noexcept {
    const std::uint64_t page = ld64(ld64(hv + kPagesOff) + 8U * static_cast<std::uint64_t>(static_cast<std::int64_t>(raw >> 4)));
    return page + static_cast<std::uint64_t>(static_cast<std::uint32_t>(raw) & 0xFU) * kSlotSize;
}

// The two cache lines of a slot every party's test reads: +0x08 (the valid mark, next-slot scan)
// and +0x1A8 (the first check, which most parties fail). The other fields are read only for the
// few that pass; asking for them too filled the memory queue (simpleperf, 2026-12-13).
inline void prefetch_slot(std::uint64_t hv, std::int32_t raw) noexcept {
    if (raw < 0 || raw >= ldi(hv + kCountOff)) return;
    const std::uint64_t p = slot_at(hv, raw);
    __builtin_prefetch(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p)));
    __builtin_prefetch(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p + 0x1A8)));
}
}  // namespace party_detail

// rglHashVector<mbParty>::getRawIndex (1.1.5.8 VA 0x1400861E0), a leaf: the slot of party `id`,
// -1 when not found. Below 10007 the id's own entry is tried first; then id % 10007 (C remainder)
// and up to 1000 more entries 0x4F apart.
inline std::int32_t party_raw_index(std::uint64_t hv, std::int32_t id) noexcept {
    using namespace party_detail;
    if (id < 0x2717 && ldi(hv + 8U * static_cast<std::uint64_t>(static_cast<std::int64_t>(id))) == id) {
        return ldi(hv + 8U * static_cast<std::uint64_t>(static_cast<std::int64_t>(id)) + 4U);
    }
    std::int32_t h = id % 0x2717;
    if (ldi(hv + 8U * static_cast<std::uint64_t>(static_cast<std::int64_t>(h))) == id) {
        return ldi(hv + 8U * static_cast<std::uint64_t>(static_cast<std::int64_t>(h)) + 4U);
    }
    for (int k = 0; k < 0x3E8; ++k) {
        h = (h + 0x4F) % 0x2717;
        if (ldi(hv + 8U * static_cast<std::uint64_t>(static_cast<std::int64_t>(h))) == id) {
            return ldi(hv + 8U * static_cast<std::uint64_t>(static_cast<std::int64_t>(h)) + 4U);
        }
    }
    return -1;
}

// GuestFn for getRawIndex (rcx = the hash vector, edx = id): rax is the 32-bit result zero-extended
// (mov eax / or eax, -1), as the x86 code leaves it.
inline void party_raw_index_fn(CpuState* s) {
    win64_return(*s, static_cast<std::uint32_t>(party_raw_index(s->gpr[1], static_cast<std::int32_t>(s->gpr[2]))));
}

// mbGame::isValidParty (1.1.5.8 VA 0x1400E08F0), reads only: 0 <= id < end id, found, slot +0x08 == 1.
inline bool party_is_valid(std::uint64_t game, std::int32_t id) noexcept {
    using namespace party_detail;
    const std::uint64_t hv = game + 0x4F8;
    if (id < 0 || id >= ldi(hv + kEndOff)) return false;
    const std::int32_t raw = party_raw_index(hv, id);
    return raw >= 0 && ldi(slot_at(hv, raw) + 8) == 1;
}

// mbParty::getDetectability (1.1.5.8 VA 0x1401C9550), a leaf: 1 for a party attached to another
// (+0x130 != -1); else over its stacks (+0x160, 0x1C bytes each, count +0x178): a hero troop
// (troop flags bit 4; troops at *(game + 0x13E30), 0xA28 bytes, flags +0x128) counts 1 to `big`, a
// troop with flag bit 10 its stack size to `big`, others to `small`; then
// (big * 3 + small) * 0.02 + 0.4 (int sums wrap, each converted to float), clamped to [0, 1].
inline float party_detectability(const game_build::Build& b, std::uint64_t p) noexcept {
    using namespace party_detail;
    if (ldi(p + 0x130) != -1) return ldf(b.party_k_one);
    const std::int64_t n = ldi(p + 0x178);
    std::uint32_t big = 0;
    std::uint32_t small = 0;
    if (n > 0) {
        const std::uint64_t troops = ld64(ld64(b.party_game_slot) + 0x13E30 + b.game_shift);
        std::uint64_t st = ld64(p + 0x160);
        for (std::int64_t i = 0; i < n; ++i, st += 0x1C) {
            const std::int64_t troop = ldi(st + 4);
            const std::uint64_t flags = ld64(static_cast<std::uint64_t>(troop * 0xA28) + troops + 0x128);
            if ((flags & 0x10U) != 0) {
                big += 1U;
            } else if ((flags & 0x400U) != 0) {
                big += ld32(st);
            } else {
                small += ld32(st);
            }
        }
    }
    float v = mul(static_cast<float>(static_cast<std::int32_t>(big)), ldf(b.party_k_det_big));
    v = add(v, static_cast<float>(static_cast<std::int32_t>(small)));
    v = mul(v, ldf(b.party_k_det_scale));
    v = add(v, ldf(b.party_k_det_add));
    if (0.0F > v) return 0.0F;
    const float one = ldf(b.party_k_one);
    if (v > one) return one;
    return v;
}

// mbParty::aiCollectPossibleTargets (1.1.5.8 VA 0x1401C79E0, 1.1.5.6 0x1401C1460, the same
// instructions; ?aiCollectPossibleTargets@mbParty@@QEAAXPEAHAEAHH@Z): rcx = this, rdx = int* out,
// r8 = int& count, r9d unused. Home slots: rcx, rdx and r9d are stored at entry; each distance test
// stores the squared distance at +0x20 and the distance at +0x18.
//   count = 0; range = ((getSkill(13) * 0.1 + 1) * 6.5) [* 0.5 at night].
//   For each valid party id in hash vector order, while count < 32: skipped if +0x1A8 >= 0, flags
//   (+0x158) & 0x1080100, the party itself, +0x200 == 8, a different side (+0x5268), the main
//   party while the game's +0x13F78 is not <= 0 and +0x13F7C is set, flags bit 10, an attached
//   party (+0x130 >= 0) whose valid host party has flag bit 10, not closer than range, or (not
//   attached) not closer than detectability * range. Else the script result global is set to 1,
//   script 0x1D runs with (this id, id), and the id is appended when the global is still nonzero.
// `Calls` runs the three game functions with state (getSkill, isNight, executeMappedScript) and
// reports whether the search must stop (an exception unwinding, a fault).
template <class Calls>
inline void ai_collect_possible_targets(Calls& c, const game_build::Build& b, std::uint64_t self, std::uint64_t rdx,
                                        std::uint64_t count, std::uint64_t r9, std::uint64_t entry_rsp) {
    using namespace party_detail;
    st32(entry_rsp + 0x20, static_cast<std::uint32_t>(r9));
    st64(entry_rsp + 0x10, rdx);
    st64(entry_rsp + 0x08, self);
    st32(count, 0);
    float range = static_cast<float>(c.get_skill(self, 0xD));
    if (c.stop()) return;
    range = mul(range, ldf(b.party_k_skill));
    range = add(range, ldf(b.party_k_one));
    range = mul(range, ldf(b.party_k_range));
    const bool night = c.is_night();
    if (c.stop()) return;
    if (night) range = mul(range, ldf(b.party_k_night));

    std::uint64_t game = ld64(b.party_game_slot);
    std::uint64_t hv = game + 0x4F8;
    std::int32_t id = ldi(hv + kEndOff);
    {
        const std::int32_t n = ldi(hv + kCountOff);
        for (std::int32_t i = 0; i < n; ++i) {
            const std::uint64_t s = slot_at(hv, i);
            if (ldi(s + 8) == 1) {
                id = ldi(s + 0xC);
                break;
            }
        }
    }
    bool first = true;
    while (id < ldi(game + 0x13DE8)) {
        if (ldi(count) >= 0x20) return;
        if (first) {  // the first slots, before the distance-6 prefetches reach them
            first = false;
            const std::int32_t r0 = party_raw_index(hv, id);
            for (std::uint32_t k = 1; k < 6; ++k) prefetch_slot(hv, static_cast<std::int32_t>(static_cast<std::uint32_t>(r0) + k));
        }
        const std::int32_t raw = party_raw_index(hv, id);
        prefetch_slot(hv, static_cast<std::int32_t>(static_cast<std::uint32_t>(raw) + 6U));
        const std::uint64_t p = slot_at(hv, raw);
        bool ran_script = false;  // a script may change the hash vector; else `raw` still holds
        [&] {
            if (ldi(p + 0x1A8) >= 0) return;
            const std::uint64_t flags = ld64(p + 0x158);
            if ((flags & 0x1080100U) != 0) return;
            const std::int32_t self_id = ldi(self + 0xC);
            if (id == self_id) return;
            if (ldi(p + 0x200) == 8) return;
            auto side = [](std::int32_t v) {
                return static_cast<std::uint32_t>((v & 7) - 2) <= 4U || v == 7;
            };
            if (side(ldi(p + 0x5268)) != side(ldi(self + 0x5268))) return;
            if (id == ldi(game + 0x418) && !(0.0F >= ldf(game + 0x13F78 + b.game_shift)) && ldi(game + 0x13F7C + b.game_shift) != 0) return;
            if (((flags >> 10) & 1U) != 0) return;
            const std::int32_t att = ldi(p + 0x130);
            if (att >= 0) {
                const std::uint64_t tab = ld64(game + 0x4E0);
                const std::int32_t host = ldi(ld64(tab + 8U * static_cast<std::uint64_t>(static_cast<std::int64_t>(att >> 4))) +
                                              static_cast<std::uint64_t>(static_cast<std::uint32_t>(att) & 0xFU) * 0x98U + 0x4C);
                if (party_is_valid(game, host) && ((ld32(slot_at(hv, party_raw_index(hv, host)) + 0x158) >> 10) & 1U) != 0) {
                    return;
                }
            }
            float dy = sub(ldf(p + 0xAC), ldf(self + 0xAC));
            float dz = sub(ldf(p + 0xB0), ldf(self + 0xB0));
            float dx = sub(ldf(p + 0xA8), ldf(self + 0xA8));
            dy = mul(dy, dy);
            dz = mul(dz, dz);
            dx = mul(dx, dx);
            const float d2 = add(add(dy, dx), dz);
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(entry_rsp + 0x20)), &d2, 4);
            const float d = sqrt_ss(d2);
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(entry_rsp + 0x18)), &d, 4);
            if (!(range > d)) return;
            if (att < 0 && !(mul(party_detectability(b, p), range) > d)) return;
            st64(b.party_script_result, 1);
            ran_script = true;
            c.execute_script(0x1D, self_id, id);
            if (c.stop()) return;
            const bool keep = ld64(b.party_script_result) != 0;
            game = ld64(b.party_game_slot);
            if (keep) {
                const std::int32_t k = ldi(count);
                st32(ld64(entry_rsp + 0x10) + 4U * static_cast<std::uint64_t>(static_cast<std::int64_t>(k)), static_cast<std::uint32_t>(id));
                st32(count, static_cast<std::uint32_t>(k) + 1U);
            }
            hv = game + 0x4F8;
        }();
        if (c.stop()) return;
        // The next valid slot after this id's.
        const std::int32_t n = ldi(hv + kCountOff);
        std::int32_t next = ldi(hv + kEndOff);
        const std::int32_t from = ran_script ? party_raw_index(hv, id) : raw;
        for (std::int32_t i = static_cast<std::int32_t>(static_cast<std::uint32_t>(from) + 1U); i < n; ++i) {
            const std::uint64_t s = slot_at(hv, i);
            if (ldi(s + 8) == 1) {
                next = ldi(s + 0xC);
                break;
            }
        }
        id = next;
    }
}

// The game functions the search calls, run as guest code.
struct GuestPartyCalls {
    CpuState* s;
    const game_build::Build* b;
    bool stopped = false;

    std::uint64_t call(std::uint64_t va, std::initializer_list<std::uint64_t> args) {
        bool ok = false;
        const std::uint64_t r = static_cast<Runtime*>(s->hooks->context)->call_guest(*s, va, args, &ok);
        if (!ok || s->unwind_rsp != 0) stopped = true;
        return r;
    }
    std::int32_t get_skill(std::uint64_t self, std::int32_t k) {
        return static_cast<std::int32_t>(call(b->party_get_skill, {self, static_cast<std::uint32_t>(k)}));
    }
    bool is_night() { return (call(b->party_is_night, {0}) & 0xFFU) != 0; }
    void execute_script(std::int32_t script, std::int32_t a, std::int32_t c) {
        (void)call(b->party_execute_script, {0, static_cast<std::uint32_t>(script), static_cast<std::uint32_t>(a),
                                             static_cast<std::uint32_t>(c)});
    }
    bool stop() const { return stopped; }
};

// GuestFn for mbParty::aiCollectPossibleTargets.
inline void ai_collect_possible_targets_fn(CpuState* s) {
    const game_build::Build& b = game_build::current();
    GuestPartyCalls calls{s, &b};
    const std::uint64_t entry_rsp = s->gpr[4];
    ai_collect_possible_targets(calls, b, s->gpr[1], s->gpr[2], s->gpr[8], s->gpr[9], entry_rsp);
    if (calls.stop()) return;
    win64_return(*s, s->gpr[0]);
}

}  // namespace wse::recomp::game_native
