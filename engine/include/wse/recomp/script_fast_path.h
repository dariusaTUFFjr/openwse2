// Host versions of the mod-script operations the game runs most, in place of the translated
// `mbStatement::execute` (0x1401C62D0, v1.1.5.6) for those statements.
//
// Why (2026-12-05, OPPO Reno 11, Paradigm Chronotest): the game thread runs the mod's triggers
// statement by statement, and the battle stutter (trigger #71, 55-57 ms every 0.5 s) and the
// sped-up world map (3-7 FPS, 65% of the game thread in the script interpreter) are those
// statements. A plain `eq` cost about 105 ns, nearly all of it the translated `execute` itself: its
// 0x29570-byte frame, the register file stored and reloaded around each operand read, and the
// stores of the WSE2 frame setup. Measured shares of traced script time: battle, the first ten
// operations below 68%; map, eq + party_slot_eq about 40%.
//
// Each operation does exactly what the retail handler does (read from its disassembly, cited at
// each). Any case the handler would report as a script error, write through a global variable,
// or otherwise leave the common path for goes to the translated `execute` instead, before this
// code has changed anything. A statement the WSE2 opcode-override table claims (Lua), and every
// statement while `g_skipStatement` is set, also go there.
//
// Shadow mode (`Mode::shadow`) computes the host result, runs the translated `execute`, and
// compares the two (the result, `g_skipStatement`, `g_scriptError`, the value written, the
// position written); an operation that ever differs is switched off for the rest of the run and
// logged. The game's state is always the translated one in that mode.
//
// Only for this build: `matches_build` checks the global addresses (PDB) and the jump-table
// entries of these opcodes before anything is turned on.

#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <string>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/runtime.h"

namespace wse::recomp::script_fast {

// Where the game keeps what these operations read and write (v1.1.5.6, PDB publics).
struct Layout {
    std::uint64_t skip_statement = 0x14061FEBCULL;  // ?g_skipStatement@@3HA (int)
    std::uint64_t script_error = 0x14061FE83ULL;    // ?g_scriptError@@3_NA (bool)
    std::uint64_t game = 0x140620070ULL;            // ?g_game@@3PEAVmbGame@@EA (mbGame*)
    std::uint64_t mission = 0x140620078ULL;         // ?g_mission@@3PEAVmbMission@@EA (mbMission*)
    std::uint64_t basic_game = 0x1406639F0ULL;      // ?g_basicGame@@3VmbBasicGame@@A
    // WSE2's opcode-override table: `execute` reads the int at +0xA0 + 4*opcode and hands the
    // statement to the Lua override when it is not -2 (0x1401C6494).
    std::uint64_t op_override_table = 0x14069B6F0ULL;
    // The rotation rows `rglTransform::clearRotation` (0x1402B6A10) copies: 3 x 16 bytes.
    std::uint64_t identity_rows = 0x140622730ULL;

    // Inside g_basicGame (`parseOperand` 0x1401C61F0, `returnValue` 0x1401C6280, the position
    // handlers): the global-variable vector (begin, end), the 64-bit registers, the 128
    // position registers (64 bytes each: three rotation rows, then the origin).
    std::uint64_t globals_vec() const { return basic_game + 0x258; }
    std::uint64_t registers() const { return basic_game + 0x270; }
    std::uint64_t positions() const { return basic_game + 0x670; }
};

enum class Mode { off, native, shadow };

// The opcodes handled here (docs/NATIVE_OPCODES.md), with their retail jump-table handlers.
struct Handled {
    std::uint32_t opcode;
    std::uint64_t handler_va;
    const char* name;
};
inline constexpr std::array<Handled, 16> kHandled{{
    {30, 0x1401C6585ULL, "ge"},
    {31, 0x1401C6592ULL, "eq"},
    {525, 0x1401C9EB2ULL, "agent_get_slot"},
    {541, 0x1401CA21BULL, "party_slot_eq"},
    {545, 0x1401CA331ULL, "agent_slot_eq"},
    {710, 0x1401CAE3EULL, "get_distance_between_positions"},
    {1702, 0x1401D38F9ULL, "agent_is_alive"},
    {1704, 0x1401D3953ULL, "agent_is_human"},
    {1710, 0x1401D3BC5ULL, "agent_get_position"},
    {1770, 0x1401D5620ULL, "agent_get_team"},
    {1788, 0x1401D60BCULL, "teams_are_enemies"},
    {520, 0x1401C9C28ULL, "troop_get_slot"},
    {521, 0x1401C9CA9ULL, "party_get_slot"},
    {2190, 0x1401DDD61ULL, "store_relation"},
    {2204, 0x1401DDEFFULL, "store_faction_of_party"},
    {2281, 0x1401DE4ADULL, "store_distance_to_party_from_party"},
}};

// `execute`'s switch: opcode - 30 indexes 32-bit image offsets at 0x1401E2470 (2738 slots).
inline constexpr std::uint64_t kJumpTable = 0x1401E2470ULL;

namespace detail {

template <typename T>
inline T rd(std::uint64_t va) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(va)), sizeof(T));
    return v;
}
template <typename T>
inline void wr(std::uint64_t va, T v) {
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(va)), &v, sizeof(T));
}

inline int handled_index(std::uint32_t op) {
    switch (op) {
        case 30: return 0;
        case 31: return 1;
        case 525: return 2;
        case 541: return 3;
        case 545: return 4;
        case 710: return 5;
        case 1702: return 6;
        case 1704: return 7;
        case 1710: return 8;
        case 1770: return 9;
        case 1788: return 10;
        case 520: return 11;
        case 521: return 12;
        case 2190: return 13;
        case 2204: return 14;
        case 2281: return 15;
        default: return -1;
    }
}

// x86 `cvttss2si r64`: truncation; NaN and out-of-range give INT64_MIN.
inline std::int64_t cvttss2si64(float f) {
    if (!(f > -9223373136366403584.0f && f < 9223372036854775808.0f)) return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(f);
}

}  // namespace detail

// What one statement does: its condition, and the one value or position it writes.
struct Effects {
    bool cond = true;
    int dest_kind = 0;  // 0 none, 1 a register, 17 a local variable (`returnValue`'s tags)
    std::uint64_t dest_va = 0;
    std::int64_t value = 0;
    int pos_index = -1;  // agent_get_position: the position register written
    std::uint8_t pos[64] = {};
};

class ScriptFastPath {
public:
    Layout layout;
    Mode mode = Mode::off;
    GuestFn orig = nullptr;  // the translated mbStatement::execute
    std::function<void(const std::string&)> log_fn;

    // The build check: the PDB addresses of the globals used here, and each handled opcode's
    // jump-table entry, are this build's. `pdb_va(name)` gives a PDB public's VA (0: missing).
    bool matches_build(const std::function<std::uint64_t(const char*)>& pdb_va, std::uint64_t image_base) const {
        const Layout ref;
        if (pdb_va("?g_skipStatement@@3HA") != ref.skip_statement || pdb_va("?g_scriptError@@3_NA") != ref.script_error ||
            pdb_va("?g_game@@3PEAVmbGame@@EA") != ref.game || pdb_va("?g_mission@@3PEAVmbMission@@EA") != ref.mission ||
            pdb_va("?g_basicGame@@3VmbBasicGame@@A") != ref.basic_game ||
            pdb_va("?execute@mbStatement@@QEAA_NPEA_JH_N@Z") != 0x1401C62D0ULL) {
            return false;
        }
        for (const Handled& h : kHandled) {
            const auto rel = detail::rd<std::uint32_t>(kJumpTable + 4ULL * (h.opcode - 30U));
            if (image_base + rel != h.handler_va) return false;
        }
        return true;
    }

    // The override of mbStatement::execute(this = rcx, locals = rdx, r8d, bool r9b).
    void execute(CpuState* s) {
        const std::uint64_t stmt = s->gpr[1];
        const std::uint64_t locals = s->gpr[2];
        const std::uint32_t word = detail::rd<std::uint32_t>(stmt);
        const std::uint32_t op = word & 0x0FFFFFFFU;
        const int hi = detail::handled_index(op);
        if (mode == Mode::off || hi < 0 || off_[static_cast<std::size_t>(hi)].load(std::memory_order_relaxed) ||
            detail::rd<std::int32_t>(layout.skip_statement) != 0 ||
            ((s->gpr[9] & 0xFFU) == 0 &&
             detail::rd<std::int32_t>(layout.op_override_table + 0xA0U + 4ULL * op) != -2)) {
            orig(s);
            return;
        }
        // `parseOperand` for the first three operands (the rest are never read by these).
        const auto count = detail::rd<std::int32_t>(stmt + 4);
        std::int64_t v[3] = {0, 0, 0};
        for (int i = 0; i < 3 && i < count; ++i) v[i] = operand(stmt, locals, i);
        Effects e;
        if (!run(op, stmt, locals, v, e)) {
            orig(s);
            return;
        }
        const bool this_or_next = (word & 0x40000000U) != 0;
        const bool neg = (word & 0x80000000U) != 0;
        bool res = neg ? !e.cond : e.cond;
        const bool sets_skip = res && this_or_next;
        if (!res && this_or_next) res = true;

        if (mode == Mode::shadow) {
            // A wrong value where the result goes (unless the destination aliases an input operand
            // such as `agent_get_slot(":a", ":a", 7)`), so a slot that already held the right value
            // cannot hide a wrong address. Save the prior bytes so an error path in the game that
            // does not write cannot leave poisoned memory behind.
            const bool alias_dest = e.dest_kind != 0 && dest_aliases_input(stmt, locals, count, e.dest_va);
            const std::int64_t saved_dest = e.dest_kind != 0 ? detail::rd<std::int64_t>(e.dest_va) : 0;
            std::uint8_t saved_pos[64]{};
            std::uint8_t poison_pos[64]{};
            if (e.dest_kind != 0 && !alias_dest) detail::wr<std::int64_t>(e.dest_va, ~e.value);
            if (e.pos_index >= 0) {
                std::memcpy(saved_pos, pos_ptr(e.pos_index), sizeof(saved_pos));
                for (std::size_t i = 0; i < sizeof(poison_pos); ++i) {
                    poison_pos[i] = static_cast<std::uint8_t>(~e.pos[i]);
                }
                std::memcpy(pos_ptr(e.pos_index), poison_pos, sizeof(poison_pos));
            }
            orig(s);
            if (!compare(op, hi, e, res, sets_skip, s)) {
                if (e.dest_kind != 0 && !alias_dest && detail::rd<std::int64_t>(e.dest_va) == ~e.value) {
                    detail::wr<std::int64_t>(e.dest_va, saved_dest);
                }
                if (e.pos_index >= 0 && std::memcmp(pos_ptr(e.pos_index), poison_pos, sizeof(poison_pos)) == 0) {
                    std::memcpy(pos_ptr(e.pos_index), saved_pos, sizeof(saved_pos));
                }
            }
            return;
        }
        detail::wr<std::uint8_t>(layout.script_error, 0);
        if (e.dest_kind != 0) detail::wr<std::int64_t>(e.dest_va, e.value);
        if (e.pos_index >= 0) std::memcpy(pos_ptr(e.pos_index), e.pos, sizeof(e.pos));
        if (sets_skip) detail::wr<std::int32_t>(layout.skip_statement, 1);
        win64_return(*s, res ? 1U : 0U);
    }

    static bool round_like_game_for_test(float x, std::int64_t& out) { return round_like_game(x, out); }
    std::uint64_t shadow_checked() const { return checked_.load(std::memory_order_relaxed); }
    std::uint64_t shadow_differed() const { return differed_.load(std::memory_order_relaxed); }

private:
    std::array<std::atomic<bool>, kHandled.size()> off_{};
    std::atomic<std::uint64_t> checked_{0};
    std::atomic<std::uint64_t> differed_{0};

    void* pos_ptr(int index) const {
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(layout.positions() + 64ULL * static_cast<std::uint32_t>(index)));
    }

    // `parseOperand` (0x1401C61F0): a positive operand carries a tag in bits 56-62: 1 a register,
    // 2 a global variable (0 outside the vector), 17 a local variable; any other tag, or an
    // operand <= 0, is the value itself (the low 56 bits for a positive one).
    std::int64_t operand(std::uint64_t stmt, std::uint64_t locals, int i) const {
        const auto raw = detail::rd<std::int64_t>(stmt + 8 + 8ULL * static_cast<unsigned>(i));
        if (raw <= 0) return raw;
        const int tag = static_cast<int>((raw >> 56) & 0x7F);
        const std::int64_t val = raw & 0x00FFFFFFFFFFFFFFLL;
        const auto idx = static_cast<std::int32_t>(val);
        if (tag == 1) return detail::rd<std::int64_t>(layout.registers() + 8 * static_cast<std::int64_t>(idx));
        if (tag == 2) {
            const auto begin = detail::rd<std::uint64_t>(layout.globals_vec());
            const auto end = detail::rd<std::uint64_t>(layout.globals_vec() + 8);
            const auto n = static_cast<std::int32_t>(static_cast<std::int64_t>(end - begin) >> 3);
            if (idx < 0 || idx >= n) return 0;
            return detail::rd<std::int64_t>(begin + 8ULL * static_cast<std::uint32_t>(idx));
        }
        if (tag == 17) return detail::rd<std::int64_t>(locals + 8 * static_cast<std::int64_t>(idx));
        return val;
    }

    // `returnValue` (0x1401C6280) for a register or a local variable; false for a global
    // variable (its vector may grow) or a tag it reports as an error.
    bool dest(std::uint64_t stmt, std::uint64_t locals, Effects& e) const {
        const int tag = detail::rd<std::uint8_t>(stmt + 0xF) & 0x7F;
        const auto idx = static_cast<std::int64_t>(detail::rd<std::int32_t>(stmt + 8));
        if (tag == 1) {
            e.dest_va = layout.registers() + 8 * idx;
        } else if (tag == 17) {
            e.dest_va = locals + 8 * idx;
        } else {
            return false;
        }
        e.dest_kind = tag;
        return true;
    }

    bool dest_aliases_input(std::uint64_t stmt, std::uint64_t locals, std::int32_t count, std::uint64_t va) const {
        for (int i = 1; i < 3 && i < count; ++i) {
            const auto raw = detail::rd<std::int64_t>(stmt + 8 + 8ULL * static_cast<unsigned>(i));
            if (raw <= 0) continue;
            const int tag = static_cast<int>((raw >> 56) & 0x7F);
            const auto idx = static_cast<std::int64_t>(static_cast<std::int32_t>(raw & 0x00FFFFFFFFFFFFFFLL));
            if (tag == 1 && layout.registers() + 8 * idx == va) return true;
            if (tag == 17 && locals + 8 * idx == va) return true;
        }
        return false;
    }

    // `mbSlots::get` (0x140218520): 0 outside the vector.
    static std::int64_t slot_get(std::uint64_t slots, std::int32_t i) {
        if (i < 0) return 0;
        const auto begin = detail::rd<std::uint64_t>(slots);
        const auto n = static_cast<std::int32_t>(static_cast<std::int64_t>(detail::rd<std::uint64_t>(slots + 8) - begin) >> 3);
        if (i >= n) return 0;
        return detail::rd<std::int64_t>(begin + 8ULL * static_cast<std::uint32_t>(i));
    }

    // `mbCheckAgent` and `mbMission::getAgent` (0x14013C380): 0 when the id is
    // outside the agents or the slot is free (the handler reports an error then).
    std::uint64_t agent(std::int32_t id) const {
        const auto m = detail::rd<std::uint64_t>(layout.mission);
        if (m == 0 || id < 0 || id >= detail::rd<std::int32_t>(m + 0xC)) return 0;
        const auto chunk = detail::rd<std::uint64_t>(detail::rd<std::uint64_t>(m + 0x28) + 8ULL * static_cast<std::uint32_t>(id >> 4));
        const std::uint64_t a = chunk + static_cast<std::uint64_t>(id & 0xF) * 0x9620ULL;
        return detail::rd<std::int32_t>(a + 8) != 0 ? a : 0;
    }

    // `rglHashVector<mbParty>::getRawIndex` (0x140085710): the direct slot, then linear probing
    // by 0x4F over 0x2717 slots, 1000 probes; -1 when not found.
    static std::int32_t raw_index(std::uint64_t hv, std::int32_t id) {
        constexpr std::int32_t kSlots = 0x2717;
        std::int32_t h = id < kSlots ? id : (id % kSlots);
        if (detail::rd<std::int32_t>(hv + 8 * static_cast<std::int64_t>(h)) == id) {
            return detail::rd<std::int32_t>(hv + 8 * static_cast<std::int64_t>(h) + 4);
        }
        for (int n = 0; n < 1000; ++n) {
            h = (h + 0x4F) % kSlots;
            if (detail::rd<std::int32_t>(hv + 8 * static_cast<std::int64_t>(h)) == id) {
                return detail::rd<std::int32_t>(hv + 8 * static_cast<std::int64_t>(h) + 4);
            }
        }
        return -1;
    }

    // `mbCheckParty` (0x1401C5050) with `mbGame::isValidParty` (0x1400DC800), then
    // `mbGame::getParty` (0x1400DC890): 0 when the handler would report an error.
    std::uint64_t party(std::int32_t id) const {
        const auto g = detail::rd<std::uint64_t>(layout.game);
        if (g == 0) return 0;
        const std::uint64_t hv = g + 0x4F8;
        if (id < 0 || id >= detail::rd<std::int32_t>(hv + 0x138F0)) return 0;
        const std::int32_t raw = raw_index(hv, id);
        if (raw < 0) return 0;
        const auto chunk = detail::rd<std::uint64_t>(detail::rd<std::uint64_t>(hv + 0x138D8) + 8ULL * static_cast<std::uint32_t>(raw >> 4));
        const std::uint64_t p = chunk + static_cast<std::uint64_t>(raw & 0xF) * 0x5810ULL;
        return detail::rd<std::int32_t>(p + 8) == 1 ? p : 0;
    }

    // `mbCheckTroop` then `mbGame::getTroop` (0x1400DC7C0): troops at g_game+0x13E30,
    // 0xA28 bytes each, count at +0x13E38; 0 when the handler would report an error.
    std::uint64_t troop(std::int32_t id) const {
        const auto g = detail::rd<std::uint64_t>(layout.game);
        if (g == 0 || id < 0 || id >= detail::rd<std::int32_t>(g + 0x13E38)) return 0;
        return detail::rd<std::uint64_t>(g + 0x13E30) + static_cast<std::uint64_t>(id) * 0xA28ULL;
    }
    // `mbCheckFaction` then `mbGame::getFaction` (0x1400DC930): factions at
    // g_game+0x13E70, 0x5C0 bytes each, count at +0x13E78.
    std::uint64_t faction(std::int32_t id) const {
        const auto g = detail::rd<std::uint64_t>(layout.game);
        if (g == 0 || id < 0 || id >= detail::rd<std::int32_t>(g + 0x13E78)) return 0;
        return detail::rd<std::uint64_t>(g + 0x13E70) + static_cast<std::uint64_t>(id) * 0x5C0ULL;
    }

    static bool slot_in_range(std::int32_t slot) { return slot >= 0 && slot < 0x100000; }  // rglBetween(slot, 0, 0x100000)
    static bool position_ok(std::int32_t p) { return static_cast<std::uint32_t>(p) <= 0x7FU; }  // mbCheckPosition (0x1401C4FE0)

    // One handled statement; false sends it to the translated `execute`. `v` are the parsed
    // operands (`op32` is their low half, as the handlers read it).
    bool run(std::uint32_t op, std::uint64_t stmt, std::uint64_t locals, const std::int64_t v[3], Effects& e) const {
        const auto a0 = static_cast<std::int32_t>(v[0]);
        const auto a1 = static_cast<std::int32_t>(v[1]);
        const auto a2 = static_cast<std::int32_t>(v[2]);
        switch (op) {
            case 30: e.cond = v[0] >= v[1]; return true;  // 0x1401C6585
            case 31: e.cond = v[0] == v[1]; return true;  // 0x1401C6592
            case 541: {  // party_slot_eq (0x1401CA21B): party, slot, value
                const std::uint64_t p = party(a0);
                if (p == 0) return false;
                e.cond = slot_in_range(a1) && slot_get(p + 0x52D0, a1) == v[2];
                return true;
            }
            case 545: {  // agent_slot_eq (0x1401CA331): agent, slot, value
                const std::uint64_t ag = agent(a0);
                if (ag == 0) return false;
                e.cond = slot_in_range(a1) && slot_get(ag + 0xF8, a1) == v[2];
                return true;
            }
            case 525: {  // agent_get_slot (0x1401C9EB2): dest, agent, slot
                const std::uint64_t ag = agent(a1);
                if (ag == 0 || !slot_in_range(a2) || !dest(stmt, locals, e)) return false;
                e.value = slot_get(ag + 0xF8, a2);
                return true;
            }
            case 1702: {  // agent_is_alive (0x1401D38F9 -> 0x14002B940)
                const std::uint64_t ag = agent(a0);
                if (ag == 0) return false;
                e.cond = detail::rd<std::int32_t>(ag + 0x30) == 1;
                return true;
            }
            case 1704: {  // agent_is_human (0x1401D3953 -> 0x14002B960)
                const std::uint64_t ag = agent(a0);
                if (ag == 0) return false;
                e.cond = detail::rd<std::int32_t>(ag + 0x28) == 0;
                return true;
            }
            case 1770: {  // agent_get_team (0x1401D5620 -> 0x14002BD20): dest, agent
                const std::uint64_t ag = agent(a1);
                if (ag == 0 || !dest(stmt, locals, e)) return false;
                const auto team = detail::rd<std::uint32_t>(ag + 0x9F8);
                e.value = static_cast<std::int64_t>(static_cast<std::int32_t>(team > 7U ? 7U : team));
                return true;
            }
            case 1788: {  // teams_are_enemies (0x1401D60BC -> 0x14013C2B0): team, team
                if (a0 < 0 || a0 >= 8 || a1 < 0 || a1 >= 8) {
                    e.cond = true;  // the handler leaves the condition true
                    return true;
                }
                const auto m = detail::rd<std::uint64_t>(layout.mission);
                if (m == 0) return false;
                e.cond = detail::rd<std::int32_t>(m + 0x98DC + 4ULL * static_cast<std::uint32_t>(a0 * 16 + a1)) < 0;
                return true;
            }
            case 1710: {  // agent_get_position (0x1401D3BC5): position, agent
                if (!position_ok(a0)) return false;
                const std::uint64_t ag = agent(a1);
                if (ag == 0) return false;
                const auto entity = detail::rd<std::uint64_t>(ag + 0xAB0);
                if (entity != 0) {
                    std::memcpy(e.pos, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(entity + 0x60)), 64);
                } else {  // clearRotation, then the agent's own origin (+0x3C)
                    std::memcpy(e.pos, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(layout.identity_rows)), 48);
                    std::memcpy(e.pos + 48, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(ag + 0x3C)), 16);
                }
                e.pos_index = a0;
                return true;
            }
            case 710: {  // get_distance_between_positions (0x1401CAE3E): dest, position, position
                if (!position_ok(a1) || !position_ok(a2) || !dest(stmt, locals, e)) return false;
                e.value = distance_cm(a1, a2);
                return true;
            }
            case 520: {  // troop_get_slot (0x1401C9C28): dest, troop, slot (troop slots at +0xA08)
                const std::uint64_t t = troop(a1);
                if (t == 0 || !slot_in_range(a2) || !dest(stmt, locals, e)) return false;
                e.value = slot_get(t + 0xA08, a2);
                return true;
            }
            case 521: {  // party_get_slot (0x1401C9CA9): dest, party, slot
                const std::uint64_t p = party(a1);
                if (p == 0 || !slot_in_range(a2) || !dest(stmt, locals, e)) return false;
                e.value = slot_get(p + 0x52D0, a2);
                return true;
            }
            case 2204: {  // store_faction_of_party (0x1401DDEFF): dest, party (mbParty +0x11C)
                const std::uint64_t p = party(a1);
                if (p == 0 || !dest(stmt, locals, e)) return false;
                e.value = static_cast<std::int64_t>(detail::rd<std::int32_t>(p + 0x11C));
                return true;
            }
            case 2190: {  // store_relation (0x1401DDD61): dest, faction, faction
                // The relation of faction 1 towards 2: float vector at faction 1 + 0xA0 (read
                // unchecked by the game, so outside it goes to the game), times 100, rglRound.
                const std::uint64_t f = faction(a1);
                if (f == 0 || faction(a2) == 0) return false;
                const auto begin = detail::rd<std::uint64_t>(f + 0xA0);
                const auto end = detail::rd<std::uint64_t>(f + 0xA8);
                if (end < begin || static_cast<std::uint64_t>(a2) >= (end - begin) / 4U) return false;
                const float rel = detail::rd<float>(begin + 4ULL * static_cast<std::uint32_t>(a2));
                std::int64_t r = 0;
                if (!round_like_game(rel * 100.0f, r) || !dest(stmt, locals, e)) return false;
                e.value = r;
                return true;
            }
            case 2281: {  // store_distance_to_party_from_party (0x1401DE4AD): dest, party, party
                const std::uint64_t p1 = party(a1);
                const std::uint64_t p2 = party(a2);
                if (p1 == 0 || p2 == 0) return false;
                std::int64_t r = 0;
                if (!round_like_game(party_distance(p1, p2), r) || !dest(stmt, locals, e)) return false;
                e.value = r;
                return true;
            }
            default: return false;
        }
    }

    // rglVector4 subtraction (0x140319AA0, first minus second) and length (0x140319990: single
    // precision, x*x + y*y first, then + z*z, sqrtss, no fused multiply-add).
    static float vec3_distance(std::uint64_t va1, std::uint64_t va2) {
#pragma clang fp contract(off)
        float a[3];
        float b[3];
        std::memcpy(a, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(va1)), sizeof(a));
        std::memcpy(b, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(va2)), sizeof(b));
        const float dx = a[0] - b[0];
        const float dy = a[1] - b[1];
        const float dz = a[2] - b[2];
        const float xx = dx * dx;
        const float yy = dy * dy;
        const float zz = dz * dz;
        const float sum_xy = xx + yy;
        const float sum = sum_xy + zz;
        return std::sqrt(sum);
    }

    // `mbParty::getPosition` (0x1401C30D0, party + 0xA8) of both.
    static float party_distance(std::uint64_t p1, std::uint64_t p2) {
        return vec3_distance(p1 + 0xA8, p2 + 0xA8);
    }

    // `rglRound` (0x1402A1B10): r = (int)floorf(x), plus one only when x - floorf(x) > 0.5f
    // (so halves round down), then sign-extended. False outside the int32 range or for NaN,
    // where `cvttss2si` gives 0x80000000 (left to the game).
    static bool round_like_game(float x, std::int64_t& out) {
#pragma clang fp contract(off)
        if (!(x >= -2147483648.0f && x < 2147483648.0f)) return false;
        const float f = std::floor(x);
        auto r = static_cast<std::int32_t>(f);
        if (x - f > 0.5f) ++r;
        out = r;
        return true;
    }

    // Position origins (+48), times 100.0f, truncated to an int64 (`cvttss2si`).
    std::int64_t distance_cm(std::int32_t p1, std::int32_t p2) const {
#pragma clang fp contract(off)
        const float len = vec3_distance(
            static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(reinterpret_cast<const char*>(pos_ptr(p1)) + 48)),
            static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(reinterpret_cast<const char*>(pos_ptr(p2)) + 48)));
        const float cm = len * 100.0f;
        return detail::cvttss2si64(cm);
    }

    bool compare(std::uint32_t op, int hi, const Effects& e, bool res, bool sets_skip, const CpuState* s) {
        const std::uint64_t n = checked_.fetch_add(1, std::memory_order_relaxed) + 1;
        const bool orig_res = (s->gpr[0] & 0xFFU) != 0;
        const bool orig_skip = detail::rd<std::int32_t>(layout.skip_statement) != 0;
        const bool orig_err = detail::rd<std::uint8_t>(layout.script_error) != 0;
        bool same = orig_res == res && orig_skip == sets_skip && !orig_err;
        std::int64_t written = 0;
        if (e.dest_kind != 0) {
            written = detail::rd<std::int64_t>(e.dest_va);
            same = same && written == e.value;
        }
        if (e.pos_index >= 0) same = same && std::memcmp(pos_ptr(e.pos_index), e.pos, sizeof(e.pos)) == 0;
        if (!same) {
            off_[static_cast<std::size_t>(hi)].store(true, std::memory_order_relaxed);
            const std::uint64_t d = differed_.fetch_add(1, std::memory_order_relaxed) + 1;
            if (d <= 20 && log_fn) {
                char line[320];
                std::snprintf(line, sizeof(line),
                              "script fast path: op%u %s differs from the game (result %d/%d, skip %d/%d, error %d, value %lld/%lld) -> off\n",
                              op, kHandled[static_cast<std::size_t>(hi)].name, res ? 1 : 0, orig_res ? 1 : 0, sets_skip ? 1 : 0,
                              orig_skip ? 1 : 0, orig_err ? 1 : 0, static_cast<long long>(e.value), static_cast<long long>(written));
                log_fn(line);
            }
        }
        if ((n & ((1ULL << 20) - 1U)) == 0 && log_fn) {
            char line[160];
            std::snprintf(line, sizeof(line), "script fast path shadow: %llu statements checked, %llu differed\n",
                          static_cast<unsigned long long>(n),
                          static_cast<unsigned long long>(differed_.load(std::memory_order_relaxed)));
            log_fn(line);
        }
        return same;
    }
};

}  // namespace wse::recomp::script_fast
