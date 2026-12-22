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
// Only for the builds it knows (v1.1.5.6 and v1.1.5.8): `matches_build` checks the global
// addresses (PDB) and the jump-table entries of these opcodes before anything is turned on, and
// picks that build's addresses.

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

// Where the game keeps what these operations read and write (v1.1.5.6, PDB publics; the
// v1.1.5.8 values are in `build_ref`).
struct Layout {
    std::uint64_t skip_statement = 0x14061FEBCULL;  // ?g_skipStatement@@3HA (int)
    std::uint64_t script_error = 0x14061FE83ULL;    // ?g_scriptError@@3_NA (bool)
    std::uint64_t game = 0x140620070ULL;            // ?g_game@@3PEAVmbGame@@EA (mbGame*)
    std::uint64_t mission = 0x140620078ULL;         // ?g_mission@@3PEAVmbMission@@EA (mbMission*)
    std::uint64_t basic_game = 0x1406639F0ULL;      // ?g_basicGame@@3VmbBasicGame@@A
    std::uint64_t item_kinds = 0x140620060ULL;      // ?g_itemKinds@@3PEAVmbItemKind@@EA (mbItemKind*)
    std::uint64_t num_item_kinds = 0x14062009CULL;  // ?g_numItemKinds@@3HA (int)
    // WSE2's opcode-override table: `execute` reads the int at +0xA0 + 4*opcode and hands the
    // statement to the Lua override when it is not -2 (0x1401C6494).
    std::uint64_t op_override_table = 0x14069B6F0ULL;
    // The rotation rows `rglTransform::clearRotation` (0x1402B6A10) copies: 3 x 16 bytes
    // (?Identity@rglTransform@@2V1@B).
    std::uint64_t identity_rows = 0x140622730ULL;
    // sizeof(mbAgent): the stride of `mbMission::getAgent` (0x14013C380).
    std::uint64_t agent_size = 0x9620ULL;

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
    std::uint64_t handler_va;       // v1.1.5.6
    std::uint64_t handler_va_1158;  // v1.1.5.8: the same code (compared instruction by instruction)
    const char* name;
};
inline constexpr std::array<Handled, 51> kHandled{{
    {30, 0x1401C6585ULL, 0x1401CCB05ULL, "ge"},
    {31, 0x1401C6592ULL, 0x1401CCB12ULL, "eq"},
    {525, 0x1401C9EB2ULL, 0x1401D0432ULL, "agent_get_slot"},
    {541, 0x1401CA21BULL, 0x1401D079BULL, "party_slot_eq"},
    {545, 0x1401CA331ULL, 0x1401D08B1ULL, "agent_slot_eq"},
    {710, 0x1401CAE3EULL, 0x1401D13BEULL, "get_distance_between_positions"},
    {1702, 0x1401D38F9ULL, 0x1401D9E79ULL, "agent_is_alive"},
    {1704, 0x1401D3953ULL, 0x1401D9ED3ULL, "agent_is_human"},
    {1710, 0x1401D3BC5ULL, 0x1401DA145ULL, "agent_get_position"},
    {1770, 0x1401D5620ULL, 0x1401DBBA0ULL, "agent_get_team"},
    {1788, 0x1401D60BCULL, 0x1401DC63CULL, "teams_are_enemies"},
    {520, 0x1401C9C28ULL, 0x1401D01A8ULL, "troop_get_slot"},
    {521, 0x1401C9CA9ULL, 0x1401D0229ULL, "party_get_slot"},
    {2190, 0x1401DDD61ULL, 0x1401E42E1ULL, "store_relation"},
    {2204, 0x1401DDEFFULL, 0x1401E447FULL, "store_faction_of_party"},
    {2281, 0x1401DE4ADULL, 0x1401E4A2DULL, "store_distance_to_party_from_party"},
    // World map (2026-12-13, World of Vasnar): the next most called operations there.
    {32, 0x1401C659FULL, 0x1401CCB1FULL, "gt"},
    {33, 0x1401C65ACULL, 0x1401CCB2CULL, "is_between"},
    {132, 0x1401C6F33ULL, 0x1401CD4B3ULL, "party_is_active"},
    {151, 0x1401C6FDDULL, 0x1401CD55DULL, "troop_has_item_equipped"},
    {502, 0x1401C99B2ULL, 0x1401CFF32ULL, "faction_set_slot"},
    {522, 0x1401C9D2AULL, 0x1401D02AAULL, "faction_get_slot"},
    {540, 0x1401CA1C0ULL, 0x1401D0740ULL, "troop_slot_eq"},
    {542, 0x1401CA25DULL, 0x1401D07DDULL, "faction_slot_eq"},
    {1506, 0x1401D03B3ULL, 0x1401D6933ULL, "troop_get_type"},
    {1609, 0x1401D18E5ULL, 0x1401D7E65ULL, "party_get_template_id"},
    {2105, 0x1401DCF98ULL, 0x1401E3518ULL, "val_add"},
    {2133, 0x1401DD4E4ULL, 0x1401E3A64ULL, "assign"},
    {2173, 0x1401DDB58ULL, 0x1401E40D8ULL, "store_troop_faction"},
    // Every module (2026-12-13, static census of Native and Paradigm Chronotest).
    {500, 0x1401C9919ULL, 0x1401CFE99ULL, "troop_set_slot"},
    {501, 0x1401C9971ULL, 0x1401CFEF1ULL, "party_set_slot"},
    {527, 0x1401C9FB4ULL, 0x1401D0534ULL, "item_get_slot"},
    {546, 0x1401CA376ULL, 0x1401D08F6ULL, "quest_slot_eq"},
    {547, 0x1401CA3BBULL, 0x1401D093BULL, "item_slot_eq"},
    {2106, 0x1401DCFBCULL, 0x1401E353CULL, "val_sub"},
    {2107, 0x1401DCFDFULL, 0x1401E355FULL, "val_mul"},
    {2108, 0x1401DD003ULL, 0x1401E3583ULL, "val_div"},
    {2109, 0x1401DD060ULL, 0x1401E35E0ULL, "val_mod"},
    {2119, 0x1401DD1DFULL, 0x1401E375FULL, "store_mod"},
    {2120, 0x1401DD210ULL, 0x1401E3790ULL, "store_add"},
    {2121, 0x1401DD234ULL, 0x1401E37B4ULL, "store_sub"},
    {2122, 0x1401DD257ULL, 0x1401E37D7ULL, "store_mul"},
    {2123, 0x1401DD27BULL, 0x1401E37FBULL, "store_div"},
    // Battle & map trigger bursts (2026-12-14, OPPO Reno 11 reports): hottest remaining ops.
    {509, 0x1401C9B9CULL, 0x1401D011CULL, "team_set_slot"},
    {529, 0x1401CA0BBULL, 0x1401D063BULL, "team_get_slot"},
    {1507, 0x1401D03FEULL, 0x1401D697EULL, "troop_is_hero"},
    {1804, 0x1401D6A00ULL, 0x1401DCF80ULL, "agent_get_item_slot"},
    {2671, 0x1401E0B42ULL, 0x1401E70C2ULL, "agent_ai_get_cached_enemy"},
    {2703, 0x1401E0CD7ULL, 0x1401E7257ULL, "item_get_head_armor"},
    {2704, 0x1401E0D22ULL, 0x1401E72A2ULL, "item_get_body_armor"},
    {2705, 0x1401E0D6DULL, 0x1401E72EDULL, "item_get_leg_armor"},
}};

// The builds this knows. `execute`'s switch: opcode - 30 indexes 32-bit image offsets (2738
// slots) at `jump_table` (v1.1.5.6: 0x1401E2470).
struct BuildRef {
    const char* name;
    std::uint64_t execute;
    std::uint64_t jump_table;
    Layout layout;
};
inline BuildRef build_ref(int build) {
    if (build == 0) return BuildRef{"1.1.5.6", 0x1401C62D0ULL, 0x1401E2470ULL, Layout{}};
    // v1.1.5.8 (2026-12-13): every global moved (the same PDB public names); `execute`'s
    // prologue, operand reads, epilogue and every handler above are the same instructions, field
    // offsets included. Only mbAgent grew (0x9620 -> 0x9640 bytes, `mbMission::getAgent`).
    Layout l;
    l.skip_statement = 0x140637FD0ULL;
    l.script_error = 0x140637F87ULL;
    l.game = 0x1406381A0ULL;
    l.mission = 0x1406381A8ULL;
    l.basic_game = 0x14067BCA0ULL;
    l.item_kinds = 0x140638190ULL;
    l.num_item_kinds = 0x1406381CCULL;
    l.op_override_table = 0x1406B39A0ULL;  // ?g_luaManager@@3VWSELuaManager@@A
    l.identity_rows = 0x14063A870ULL;      // ?Identity@rglTransform@@2V1@B
    l.agent_size = 0x9640ULL;
    return BuildRef{"1.1.5.8", 0x1401CC850ULL, 0x1401E89F0ULL, l};
}
inline constexpr int kBuilds = 2;

// sizeof(mbAgent) in the build whose `g_mission` is at `mission_va`; 0 for a build not known here.
inline std::uint64_t agent_size_for_mission_va(std::uint64_t mission_va) {
    for (int b = 0; b < kBuilds; ++b) {
        const Layout l = build_ref(b).layout;
        if (l.mission == mission_va) return l.agent_size;
    }
    return 0;
}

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
        case 32: return 16;
        case 33: return 17;
        case 132: return 18;
        case 151: return 19;
        case 502: return 20;
        case 522: return 21;
        case 540: return 22;
        case 542: return 23;
        case 1506: return 24;
        case 1609: return 25;
        case 2105: return 26;
        case 2133: return 27;
        case 2173: return 28;
        case 500: return 29;
        case 501: return 30;
        case 527: return 31;
        case 546: return 32;
        case 547: return 33;
        case 2106: return 34;
        case 2107: return 35;
        case 2108: return 36;
        case 2109: return 37;
        case 2119: return 38;
        case 2120: return 39;
        case 2121: return 40;
        case 2122: return 41;
        case 2123: return 42;
        case 509: return 43;
        case 529: return 44;
        case 1507: return 45;
        case 1804: return 46;
        case 2671: return 47;
        case 2703: return 48;
        case 2704: return 49;
        case 2705: return 50;
        default: return -1;
    }
}

// x86 `cvttss2si r64`: truncation; NaN and out-of-range give INT64_MIN.
inline std::int64_t cvttss2si64(float f) {
    if (!(f > -9223373136366403584.0f && f < 9223372036854775808.0f)) return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(f);
}

}  // namespace detail

inline constexpr int kSlotWrite = 100;

// What one statement does: its condition, and the one value or position it writes.
struct Effects {
    bool cond = true;
    // 0 none, 1 a register, 17 a local variable (`returnValue`'s tags), kSlotWrite a game slot
    // written directly (faction_set_slot).
    int dest_kind = 0;
    std::uint64_t dest_va = 0;
    bool reads_dest = false;  // val_add: the destination is also an input, never poisoned in shadow
    std::int64_t value = 0;
    int pos_index = -1;  // agent_get_position: the position register written
    std::uint8_t pos[64] = {};
};

class ScriptFastPath {
public:
    Layout layout;
    Mode mode = Mode::off;
    GuestFn orig = nullptr;  // the translated mbStatement::execute
    const char* build_name = nullptr;  // set by matches_build
    std::function<void(const std::string&)> log_fn;

    // The build check: the PDB addresses of the globals used here, and each handled opcode's
    // jump-table entry, are those of a known build; that build's layout is then used.
    // `pdb_va(name)` gives a PDB public's VA (0: missing); `read_u32(va)` reads the loaded image
    // (by default the mapped exe itself).
    bool matches_build(const std::function<std::uint64_t(const char*)>& pdb_va, std::uint64_t image_base) {
        return matches_build(pdb_va, image_base, [](std::uint64_t va) { return detail::rd<std::uint32_t>(va); });
    }
    bool matches_build(const std::function<std::uint64_t(const char*)>& pdb_va, std::uint64_t image_base,
                       const std::function<std::uint32_t(std::uint64_t)>& read_u32) {
        for (int b = 0; b < kBuilds; ++b) {
            const BuildRef ref = build_ref(b);
            const Layout& l = ref.layout;
            if (pdb_va("?g_skipStatement@@3HA") != l.skip_statement || pdb_va("?g_scriptError@@3_NA") != l.script_error ||
                pdb_va("?g_game@@3PEAVmbGame@@EA") != l.game || pdb_va("?g_mission@@3PEAVmbMission@@EA") != l.mission ||
                pdb_va("?g_basicGame@@3VmbBasicGame@@A") != l.basic_game ||
                pdb_va("?g_itemKinds@@3PEAVmbItemKind@@EA") != l.item_kinds || pdb_va("?g_numItemKinds@@3HA") != l.num_item_kinds ||
                pdb_va("?g_luaManager@@3VWSELuaManager@@A") != l.op_override_table ||
                pdb_va("?Identity@rglTransform@@2V1@B") != l.identity_rows ||
                pdb_va("?execute@mbStatement@@QEAA_NPEA_JH_N@Z") != ref.execute) {
                continue;
            }
            bool entries = true;
            for (const Handled& h : kHandled) {
                const std::uint64_t want = b == 0 ? h.handler_va : h.handler_va_1158;
                entries = entries && image_base + read_u32(ref.jump_table + 4ULL * (h.opcode - 30U)) == want;
            }
            if (!entries) continue;
            layout = l;
            build_name = ref.name;
            return true;
        }
        return false;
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
            const bool alias_dest = e.dest_kind != 0 && (e.reads_dest || dest_aliases_input(stmt, locals, count, e.dest_va));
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
        const std::uint64_t a = chunk + static_cast<std::uint64_t>(id & 0xF) * layout.agent_size;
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

    // `mbCheckItemKind`, then the item kind (0x750 bytes each): 0 when the handler
    // would report an error.
    std::uint64_t item_kind(std::int32_t id) const {
        if (id < 0 || id >= detail::rd<std::int32_t>(layout.num_item_kinds)) return 0;
        return detail::rd<std::uint64_t>(layout.item_kinds) + static_cast<std::uint64_t>(id) * 0x750ULL;
    }
    // `mbCheckQuest` then `mbGame::getQuest` (0x1400DC950): quests at
    // g_game+0x13E90, 0x6B8 bytes each, count at +0x13E98.
    std::uint64_t quest(std::int32_t id) const {
        const auto g = detail::rd<std::uint64_t>(layout.game);
        if (g == 0 || id < 0 || id >= detail::rd<std::int32_t>(g + 0x13E98)) return 0;
        return detail::rd<std::uint64_t>(g + 0x13E90) + static_cast<std::uint64_t>(id) * 0x6B8ULL;
    }

    // `mbSlots::set` (0x140218550) inside the vector: a slot outside 0..0x100000 (the handler
    // does nothing) or past the vector's end (the game grows it, an allocation) goes to the game.
    static bool slot_set(std::uint64_t slots, std::int32_t i, std::int64_t value, Effects& e) {
        if (!slot_in_range(i)) return false;
        const auto begin = detail::rd<std::uint64_t>(slots);
        const auto n = static_cast<std::int32_t>(static_cast<std::int64_t>(detail::rd<std::uint64_t>(slots + 8) - begin) >> 3);
        if (i >= n) return false;
        e.dest_kind = kSlotWrite;
        e.dest_va = begin + 8ULL * static_cast<std::uint32_t>(i);
        e.value = value;
        return true;
    }

    // An arithmetic result into the destination (`returnValue`); `reads_dest` for the val_ forms.
    bool arith(std::uint64_t stmt, std::uint64_t locals, Effects& e, bool reads_dest, std::int64_t value) const {
        if (!dest(stmt, locals, e)) return false;
        e.value = value;
        e.reads_dest = reads_dest;
        return true;
    }
    static bool div_ok(std::int64_t a, std::int64_t b) {
        return b != 0 && !(b == -1 && a == std::numeric_limits<std::int64_t>::min());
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
            case 32: e.cond = v[0] > v[1]; return true;                   // gt (0x1401C659F)
            case 33: e.cond = v[0] >= v[1] && v[0] < v[2]; return true;  // is_between (0x1401C65AC): low <= x < high
            case 132: {  // party_is_active (0x1401C6F33): isValidParty (no error), then mbParty +0x158
                if (detail::rd<std::uint64_t>(layout.game) == 0) return false;  // the game would crash; leave it
                const std::uint64_t p = party(a0);
                e.cond = p != 0 && (detail::rd<std::uint32_t>(p + 0x158) & 0x1080100U) == 0;
                return true;
            }
            case 151: {  // troop_has_item_equipped (0x1401C6FDD): troop, item; the 10 equipment ids at +0x9B8, 8 apart
                const std::uint64_t t = troop(a0);
                if (t == 0) return false;
                e.cond = false;
                for (int i = 0; i < 10 && !e.cond; ++i) e.cond = detail::rd<std::int32_t>(t + 0x9B8 + 8ULL * static_cast<unsigned>(i)) == a1;
                return true;
            }
            case 502: {  // faction_set_slot (0x1401C99B2): faction, slot, value
                const std::uint64_t f = faction(a0);
                return f != 0 && slot_set(f + 0xE0, a1, v[2], e);
            }
            case 500: {  // troop_set_slot (0x1401C9919): troop, slot, value
                const std::uint64_t t = troop(a0);
                return t != 0 && slot_set(t + 0xA08, a1, v[2], e);
            }
            case 501: {  // party_set_slot (0x1401C9971): party, slot, value
                const std::uint64_t p = party(a0);
                return p != 0 && slot_set(p + 0x52D0, a1, v[2], e);
            }
            case 527: {  // item_get_slot (0x1401C9FB4): dest, item kind, slot
                const std::uint64_t it = item_kind(a1);
                if (it == 0 || !slot_in_range(a2) || !dest(stmt, locals, e)) return false;
                e.value = slot_get(it + 0x120, a2);
                return true;
            }
            case 547: {  // item_slot_eq (0x1401CA3BB): item kind, slot, value
                const std::uint64_t it = item_kind(a0);
                if (it == 0) return false;
                e.cond = slot_in_range(a1) && slot_get(it + 0x120, a1) == v[2];
                return true;
            }
            case 546: {  // quest_slot_eq (0x1401CA376): quest, slot, value
                const std::uint64_t q = quest(a0);
                if (q == 0) return false;
                e.cond = slot_in_range(a1) && slot_get(q + 0x6A0, a1) == v[2];
                return true;
            }
            // The arithmetic: 64-bit, wrapping (`imul`, `add`, `sub`); `val_*` read their
            // destination (operand 0). A zero divisor is an error the game reports (writing
            // 40000000 for a division); INT64_MIN / -1 would fault `idiv`: both left to the game.
            case 2106: return arith(stmt, locals, e, true, static_cast<std::int64_t>(static_cast<std::uint64_t>(v[0]) - static_cast<std::uint64_t>(v[1])));  // val_sub (0x1401DCFBC)
            case 2107: return arith(stmt, locals, e, true, static_cast<std::int64_t>(static_cast<std::uint64_t>(v[0]) * static_cast<std::uint64_t>(v[1])));  // val_mul (0x1401DCFDF)
            case 2108:  // val_div (0x1401DD003)
                return div_ok(v[0], v[1]) && arith(stmt, locals, e, true, v[0] / v[1]);
            case 2109:  // val_mod (0x1401DD060)
                return div_ok(v[0], v[1]) && arith(stmt, locals, e, true, v[0] % v[1]);
            case 2119:  // store_mod (0x1401DD1DF)
                return div_ok(v[1], v[2]) && arith(stmt, locals, e, false, v[1] % v[2]);
            case 2120: return arith(stmt, locals, e, false, static_cast<std::int64_t>(static_cast<std::uint64_t>(v[1]) + static_cast<std::uint64_t>(v[2])));  // store_add (0x1401DD210)
            case 2121: return arith(stmt, locals, e, false, static_cast<std::int64_t>(static_cast<std::uint64_t>(v[1]) - static_cast<std::uint64_t>(v[2])));  // store_sub (0x1401DD234)
            case 2122: return arith(stmt, locals, e, false, static_cast<std::int64_t>(static_cast<std::uint64_t>(v[1]) * static_cast<std::uint64_t>(v[2])));  // store_mul (0x1401DD257)
            case 2123:  // store_div (0x1401DD27B)
                return div_ok(v[1], v[2]) && arith(stmt, locals, e, false, v[1] / v[2]);
            case 522: {  // faction_get_slot (0x1401C9D2A): dest, faction, slot (faction slots at +0xE0)
                const std::uint64_t f = faction(a1);
                if (f == 0 || !slot_in_range(a2) || !dest(stmt, locals, e)) return false;
                e.value = slot_get(f + 0xE0, a2);
                return true;
            }
            case 540: {  // troop_slot_eq (0x1401CA1C0): troop, slot, value
                const std::uint64_t t = troop(a0);
                if (t == 0) return false;
                e.cond = slot_in_range(a1) && slot_get(t + 0xA08, a1) == v[2];
                return true;
            }
            case 542: {  // faction_slot_eq (0x1401CA25D): faction, slot, value
                const std::uint64_t f = faction(a0);
                if (f == 0) return false;
                e.cond = slot_in_range(a1) && slot_get(f + 0xE0, a1) == v[2];
                return true;
            }
            case 1506: {  // troop_get_type (0x1401D03B3 -> mbTroop::getSkinNo 0x140245BA0): dest, troop
                const std::uint64_t t = troop(a1);
                if (t == 0 || !dest(stmt, locals, e)) return false;
                e.value = static_cast<std::int64_t>(detail::rd<std::int32_t>(t + 0xA20));
                return true;
            }
            case 1609: {  // party_get_template_id (0x1401D18E5): dest, party (mbParty +0x134)
                const std::uint64_t p = party(a1);
                if (p == 0 || !dest(stmt, locals, e)) return false;
                e.value = static_cast<std::int64_t>(detail::rd<std::int32_t>(p + 0x134));
                return true;
            }
            case 2105:  // val_add (0x1401DCF98): dest = dest + value
                return arith(stmt, locals, e, true, static_cast<std::int64_t>(static_cast<std::uint64_t>(v[0]) + static_cast<std::uint64_t>(v[1])));
            case 2133: {  // assign (0x1401DD4E4): dest = value
                if (!dest(stmt, locals, e)) return false;
                e.value = v[1];
                return true;
            }
            case 2173: {  // store_troop_faction (0x1401DDB58): dest, troop (mbTroop +0x134)
                const std::uint64_t t = troop(a1);
                if (t == 0 || !dest(stmt, locals, e)) return false;
                e.value = static_cast<std::int64_t>(detail::rd<std::int32_t>(t + 0x134));
                return true;
            }
            case 509: {  // team_set_slot (0x1401C9B9C): team, slot, value (mbMission::getTeam +0x98D8, stride 0x40, slots +0x28)
                const auto m = detail::rd<std::uint64_t>(layout.mission);
                if (m == 0 || a0 < 0 || a0 >= 8) return false;
                const std::uint64_t tm = m + 0x98D8ULL + static_cast<std::uint64_t>(static_cast<std::uint32_t>(a0)) * 0x40ULL;
                return slot_set(tm + 0x28ULL, a1, v[2], e);
            }
            case 529: {  // team_get_slot (0x1401CA0BB): dest, team, slot
                const auto m = detail::rd<std::uint64_t>(layout.mission);
                if (m == 0 || a1 < 0 || a1 >= 8 || !slot_in_range(a2) || !dest(stmt, locals, e)) return false;
                const std::uint64_t tm = m + 0x98D8ULL + static_cast<std::uint64_t>(static_cast<std::uint32_t>(a1)) * 0x40ULL;
                e.value = slot_get(tm + 0x28ULL, a2);
                return true;
            }
            case 1507: {  // troop_is_hero (0x1401D03FE -> mbTroop::isHero 0x1402460E0): troop
                const std::uint64_t t = troop(a0);
                if (t == 0) return false;
                e.cond = ((detail::rd<std::uint32_t>(t + 0x128) >> 4) & 1U) != 0U;
                return true;
            }
            case 1804: {  // agent_get_item_slot (0x1401D6A00): dest, agent, slot (0..7 at ag+0xA1C, stride 8)
                const std::uint64_t ag = agent(a1);
                if (ag == 0 || a2 < 0 || a2 >= 8 || !dest(stmt, locals, e)) return false;
                e.value = static_cast<std::int64_t>(detail::rd<std::int32_t>(ag + 0xA1CULL + 8ULL * static_cast<std::uint32_t>(a2)));
                return true;
            }
            case 2671: {  // agent_ai_get_cached_enemy (0x1401E0B42): dest, agent, cache_index
                const std::uint64_t ag = agent(a1);
                if (ag == 0) return false;
                const auto n = detail::rd<std::int32_t>(ag + 0x9028);
                if (a2 < 0 || a2 >= n || !dest(stmt, locals, e)) return false;
                const auto cand = detail::rd<std::int32_t>(ag + 0x8CBCULL + static_cast<std::uint64_t>(static_cast<std::uint32_t>(a2)) * 0x38ULL);
                e.value = agent(cand) != 0 ? static_cast<std::int64_t>(cand) : -1LL;
                return true;
            }
            case 2703: {  // item_get_head_armor (0x1401E0CD7 -> mbItemKind::getHeadArmor): dest, item_kind (+0x6F0)
                const std::uint64_t it = item_kind(a1);
                if (it == 0 || !dest(stmt, locals, e)) return false;
                e.value = static_cast<std::int64_t>(detail::rd<std::int32_t>(it + 0x6F0));
                return true;
            }
            case 2704: {  // item_get_body_armor (0x1401E0D22 -> mbItemKind::getBodyArmor): dest, item_kind (+0x6F4)
                const std::uint64_t it = item_kind(a1);
                if (it == 0 || !dest(stmt, locals, e)) return false;
                e.value = static_cast<std::int64_t>(detail::rd<std::int32_t>(it + 0x6F4));
                return true;
            }
            case 2705: {  // item_get_leg_armor (0x1401E0D6D -> mbItemKind::getLegArmor): dest, item_kind (+0x6F8)
                const std::uint64_t it = item_kind(a1);
                if (it == 0 || !dest(stmt, locals, e)) return false;
                e.value = static_cast<std::int64_t>(detail::rd<std::int32_t>(it + 0x6F8));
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
