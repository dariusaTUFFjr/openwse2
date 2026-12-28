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
// each). Any case the handler would report as a script error, or otherwise leave the common path
// for, goes to the translated `execute` instead, before this
// code has changed anything. A statement the WSE2 opcode-override table claims (Lua), and every
// statement while `g_skipStatement` is set, also go there.
//
// Shadow mode (`Mode::shadow`) computes the host result, runs the translated `execute`, and
// compares the two (the result, `g_skipStatement`, `g_scriptError`, the value written, the
// position written); an operation that ever differs is switched off for the rest of the run and
// logged. The game's state is always the translated one in that mode.
//
// Only for the builds it knows (v1.1.5.6, v1.1.5.8 and v1.1.5.9): `matches_build` checks the global
// addresses (PDB) and the jump-table entries of these opcodes before anything is turned on, and
// picks that build's addresses.
//
// Trial operations (`kFirstTrial` on) were compared with both builds' own code only under an
// emulator (2026-12-22), not yet on phones. In native mode the game still runs each of them, and its
// result stands, until this code has given the same telling answer `kTrialMatches` times for that
// kind of access; one difference switches the operation off for the rest of the run.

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
    std::uint64_t item_kind_size = 0x750ULL;  // sizeof(mbItemKind)
    std::uint64_t game_shift = 0;             // mbGame's fields from the troop list (+0x13E30) on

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
    std::uint64_t handler_va_1159;  // v1.1.5.9, in `executeVanilla`; 0: the game's own fast version runs (`build_ref`)
    [[nodiscard]] constexpr std::uint64_t handler(int build) const { return build == 0 ? handler_va : build == 1 ? handler_va_1158 : handler_va_1159; }
    const char* name;
};
inline constexpr std::array<Handled, 105> kHandled{{
    {30, 0x1401C6585ULL, 0x1401CCB05ULL, 0, "ge"},
    {31, 0x1401C6592ULL, 0x1401CCB12ULL, 0, "eq"},
    {525, 0x1401C9EB2ULL, 0x1401D0432ULL, 0, "agent_get_slot"},
    {541, 0x1401CA21BULL, 0x1401D079BULL, 0, "party_slot_eq"},
    {545, 0x1401CA331ULL, 0x1401D08B1ULL, 0, "agent_slot_eq"},
    {710, 0x1401CAE3EULL, 0x1401D13BEULL, 0, "get_distance_between_positions"},
    {1702, 0x1401D38F9ULL, 0x1401D9E79ULL, 0, "agent_is_alive"},
    {1704, 0x1401D3953ULL, 0x1401D9ED3ULL, 0, "agent_is_human"},
    {1710, 0x1401D3BC5ULL, 0x1401DA145ULL, 0, "agent_get_position"},
    {1770, 0x1401D5620ULL, 0x1401DBBA0ULL, 0, "agent_get_team"},
    {1788, 0x1401D60BCULL, 0x1401DC63CULL, 0x14020D690ULL, "teams_are_enemies"},
    {520, 0x1401C9C28ULL, 0x1401D01A8ULL, 0, "troop_get_slot"},
    {521, 0x1401C9CA9ULL, 0x1401D0229ULL, 0, "party_get_slot"},
    {2190, 0x1401DDD61ULL, 0x1401E42E1ULL, 0x140214912ULL, "store_relation"},
    {2204, 0x1401DDEFFULL, 0x1401E447FULL, 0x140214A97ULL, "store_faction_of_party"},
    {2281, 0x1401DE4ADULL, 0x1401E4A2DULL, 0x140215012ULL, "store_distance_to_party_from_party"},
    // World map (2026-12-13, World of Vasnar): the next most called operations there.
    {32, 0x1401C659FULL, 0x1401CCB1FULL, 0, "gt"},
    {33, 0x1401C65ACULL, 0x1401CCB2CULL, 0, "is_between"},
    {132, 0x1401C6F33ULL, 0x1401CD4B3ULL, 0x1401FFA0AULL, "party_is_active"},
    {151, 0x1401C6FDDULL, 0x1401CD55DULL, 0x1401FFAABULL, "troop_has_item_equipped"},
    {502, 0x1401C99B2ULL, 0x1401CFF32ULL, 0x140202247ULL, "faction_set_slot"},
    {522, 0x1401C9D2AULL, 0x1401D02AAULL, 0x140202435ULL, "faction_get_slot"},
    {540, 0x1401CA1C0ULL, 0x1401D0740ULL, 0, "troop_slot_eq"},
    {542, 0x1401CA25DULL, 0x1401D07DDULL, 0x140202731ULL, "faction_slot_eq"},
    {1506, 0x1401D03B3ULL, 0x1401D6933ULL, 0x140208179ULL, "troop_get_type"},
    {1609, 0x1401D18E5ULL, 0x1401D7E65ULL, 0x140209594ULL, "party_get_template_id"},
    {2105, 0x1401DCF98ULL, 0x1401E3518ULL, 0, "val_add"},
    {2133, 0x1401DD4E4ULL, 0x1401E3A64ULL, 0, "assign"},
    {2173, 0x1401DDB58ULL, 0x1401E40D8ULL, 0x14021471AULL, "store_troop_faction"},
    // Every module (2026-12-13, static census of Native and Paradigm Chronotest).
    {500, 0x1401C9919ULL, 0x1401CFE99ULL, 0, "troop_set_slot"},
    {501, 0x1401C9971ULL, 0x1401CFEF1ULL, 0, "party_set_slot"},
    {527, 0x1401C9FB4ULL, 0x1401D0534ULL, 0x140202631ULL, "item_get_slot"},
    {546, 0x1401CA376ULL, 0x1401D08F6ULL, 0x140202810ULL, "quest_slot_eq"},
    {547, 0x1401CA3BBULL, 0x1401D093BULL, 0x140202854ULL, "item_slot_eq"},
    {2106, 0x1401DCFBCULL, 0x1401E353CULL, 0, "val_sub"},
    {2107, 0x1401DCFDFULL, 0x1401E355FULL, 0, "val_mul"},
    {2108, 0x1401DD003ULL, 0x1401E3583ULL, 0, "val_div"},
    {2109, 0x1401DD060ULL, 0x1401E35E0ULL, 0, "val_mod"},
    {2119, 0x1401DD1DFULL, 0x1401E375FULL, 0, "store_mod"},
    {2120, 0x1401DD210ULL, 0x1401E3790ULL, 0, "store_add"},
    {2121, 0x1401DD234ULL, 0x1401E37B4ULL, 0, "store_sub"},
    {2122, 0x1401DD257ULL, 0x1401E37D7ULL, 0, "store_mul"},
    {2123, 0x1401DD27BULL, 0x1401E37FBULL, 0, "store_div"},
    // Battle & map trigger bursts (2026-12-14, OPPO Reno 11 reports): hottest remaining ops.
    {509, 0x1401C9B9CULL, 0x1401D011CULL, 0, "team_set_slot"},
    {529, 0x1401CA0BBULL, 0x1401D063BULL, 0, "team_get_slot"},
    {1507, 0x1401D03FEULL, 0x1401D697EULL, 0x1402081C3ULL, "troop_is_hero"},
    {1804, 0x1401D6A00ULL, 0x1401DCF80ULL, 0, "agent_get_item_slot"},
    {2671, 0x1401E0B42ULL, 0x1401E70C2ULL, 0, "agent_ai_get_cached_enemy"},
    {2703, 0x1401E0CD7ULL, 0x1401E7257ULL, 0x140217585ULL, "item_get_head_armor"},
    {2704, 0x1401E0D22ULL, 0x1401E72A2ULL, 0x1402175CEULL, "item_get_body_armor"},
    {2705, 0x1401E0D6DULL, 0x1401E72EDULL, 0x140217617ULL, "item_get_leg_armor"},
    // On trial (2026-12-22, issue 17's battle report, Prophesy of Pendor: 1541 was 9 of the 15 ms
    // its `mst_lead_charge` trigger takes every 0.2 s). The v1.1.5.8 entries are v1.1.5.6's plus
    // 0x6580, the distance of every handler above, those on both sides of these included.
    {1541, 0x1401D110EULL, 0x1401D768EULL, 0x140208E3FULL, "troop_get_inventory_slot"},
    {2171, 0x1401DDAABULL, 0x1401E402BULL, 0x14021466FULL, "store_character_level"},
    // On trial (2026-12-22): the rest of the reports' slow triggers that only read or write a field,
    // and the most used such operations of the installed modules.
    {153, 0x1401C7096ULL, 0x1401CD616ULL, 0x1401FFB5FULL, "troop_is_guarantee_ranged"},
    {154, 0x1401C70D1ULL, 0x1401CD651ULL, 0x1401FFB94ULL, "troop_is_guarantee_horse"},
    {505, 0x1401C9A85ULL, 0x1401D0005ULL, 0, "agent_set_slot"},
    {506, 0x1401C9AC9ULL, 0x1401D0049ULL, 0x14020233EULL, "quest_set_slot"},
    {507, 0x1401C9B0DULL, 0x1401D008DULL, 0x14020238FULL, "item_set_slot"},
    {526, 0x1401C9F33ULL, 0x1401D04B3ULL, 0x1402025B3ULL, "quest_get_slot"},
    {560, 0x1401CA4D7ULL, 0x1401D0A57ULL, 0, "troop_slot_ge"},
    {561, 0x1401CA532ULL, 0x1401D0AB2ULL, 0, "party_slot_ge"},
    {562, 0x1401CA574ULL, 0x1401D0AF4ULL, 0x1402028E0ULL, "faction_slot_ge"},
    {565, 0x1401CA648ULL, 0x1401D0BC8ULL, 0, "agent_slot_ge"},
    {566, 0x1401CA68DULL, 0x1401D0C0DULL, 0x1402029BFULL, "quest_slot_ge"},
    {567, 0x1401CA6D2ULL, 0x1401D0C52ULL, 0x140202A03ULL, "item_slot_ge"},
    {700, 0x1401CAA95ULL, 0x1401D1015ULL, 0x140202D18ULL, "copy_position"},
    {701, 0x1401CABB4ULL, 0x1401D1134ULL, 0x140202E34ULL, "init_position"},
    {712, 0x1401CAF6AULL, 0x1401D14EAULL, 0x14020313BULL, "get_sq_distance_between_positions"},
    {720, 0x1401CB46DULL, 0x1401D19EDULL, 0x14020355DULL, "position_move_x"},
    {721, 0x1401CB4F5ULL, 0x1401D1A75ULL, 0x1402035D5ULL, "position_move_y"},
    {722, 0x1401CB558ULL, 0x1401D1AD8ULL, 0x140203629ULL, "position_move_z"},
    {726, 0x1401CB6C9ULL, 0x1401D1C49ULL, 0x14020376DULL, "position_get_x"},
    {727, 0x1401CB722ULL, 0x1401D1CA2ULL, 0x1402037C4ULL, "position_get_y"},
    {728, 0x1401CB77BULL, 0x1401D1CFBULL, 0x14020381BULL, "position_get_z"},
    {729, 0x1401CB7D4ULL, 0x1401D1D54ULL, 0x140203872ULL, "position_set_x"},
    {730, 0x1401CB81EULL, 0x1401D1D9EULL, 0x1402038B6ULL, "position_set_y"},
    {731, 0x1401CB868ULL, 0x1401D1DE8ULL, 0x1402038FAULL, "position_set_z"},
    {1537, 0x1401D0CE4ULL, 0x1401D7264ULL, 0x140208A49ULL, "troop_inventory_slot_get_item_amount"},
    {1540, 0x1401D10A5ULL, 0x1401D7625ULL, 0x140208DD9ULL, "troop_get_inventory_capacity"},
    {1542, 0x1401D11FEULL, 0x1401D777EULL, 0x140208F28ULL, "troop_get_inventory_slot_modifier"},
    {1543, 0x1401D12FEULL, 0x1401D787EULL, 0x140209021ULL, "troop_set_inventory_slot"},
    {1544, 0x1401D139CULL, 0x1401D791CULL, 0x1402090BEULL, "troop_set_inventory_slot_modifier"},
    {1570, 0x1401D15DCULL, 0x1401D7B5CULL, 0, "item_get_type"},
    {1608, 0x1401D189EULL, 0x1401D7E1EULL, 0x14020954EULL, "party_get_current_terrain"},
    {1650, 0x1401D2769ULL, 0x1401D8CE9ULL, 0x14020A323ULL, "party_get_num_companion_stacks"},
    {1652, 0x1401D27FFULL, 0x1401D8D7FULL, 0x14020A3B7ULL, "party_stack_get_troop_id"},
    {1653, 0x1401D286CULL, 0x1401D8DECULL, 0x14020A423ULL, "party_stack_get_size"},
    {1654, 0x1401D28D8ULL, 0x1401D8E58ULL, 0x14020A48EULL, "party_stack_get_num_wounded"},
    {1694, 0x1401D3622ULL, 0x1401D9BA2ULL, 0x14020B14AULL, "party_get_attached_to"},
    {1706, 0x1401D39DDULL, 0x1401D9F5DULL, 0x14020B483ULL, "agent_is_ally"},
    {1707, 0x1401D3A36ULL, 0x1401D9FB6ULL, 0, "agent_is_non_player"},
    {1712, 0x1401D3D37ULL, 0x1401DA2B7ULL, 0, "agent_is_active"},
    {1718, 0x1401D3ED9ULL, 0x1401DA459ULL, 0, "agent_get_troop_id"},
    {1720, 0x1401D3F67ULL, 0x1401DA4E7ULL, 0x14020B808ULL, "store_agent_hit_points"},
    {1726, 0x1401D4333ULL, 0x1401DA8B3ULL, 0, "agent_get_wielded_item"},
    {1765, 0x1401D5439ULL, 0x1401DB9B9ULL, 0, "agent_get_group"},
    {2071, 0x1401DC69AULL, 0x1401E2C1AULL, 0x140213666ULL, "store_trigger_param_1"},
    {2072, 0x1401DC6B1ULL, 0x1401E2C31ULL, 0x140213677ULL, "store_trigger_param_2"},
    {2073, 0x1401DC6C8ULL, 0x1401E2C48ULL, 0x140213688ULL, "store_trigger_param_3"},
    {2110, 0x1401DD09EULL, 0x1401E361EULL, 0, "val_min"},
    {2111, 0x1401DD0CCULL, 0x1401E364CULL, 0, "val_max"},
    {2112, 0x1401DD0FAULL, 0x1401E367AULL, 0, "val_clamp"},
    {2172, 0x1401DDAF2ULL, 0x1401E4072ULL, 0x1402146B5ULL, "store_attribute_level"},
    {2176, 0x1401DDC3FULL, 0x1401E41BFULL, 0x1402147F8ULL, "store_proficiency_level"},
    {2700, 0x1401E0BE3ULL, 0x1401E7163ULL, 0x140217497ULL, "item_get_weight"},
}};
inline constexpr std::size_t kFirstTrial = 51;
inline constexpr std::uint32_t kTrialMatches = 256;

// The builds this knows. `execute`'s switch: opcode - 30 indexes 32-bit image offsets (2738
// slots) at `jump_table` (v1.1.5.6: 0x1401E2470).
struct BuildRef {
    const char* name;
    std::uint64_t execute;
    std::uint64_t jump_table;
    Layout layout;
    std::uint32_t first_opcode = 30;  // the jump table's first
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
    if (build == 1) return BuildRef{"1.1.5.8", 0x1401CC850ULL, 0x1401E89F0ULL, l};
    // v1.1.5.9 (2026-12-28): `execute` handles the most used operations itself, with the small functions
    // they called built in, and gives the rest to `executeVanilla`, the old switch (from opcode 36). The
    // game's own fast versions come first: those operations are not handled here in this build.
    l.skip_statement = 0x140697C70ULL;
    l.script_error = 0x140697C74ULL;
    l.game = 0x140697E40ULL;
    l.mission = 0x140697E48ULL;
    l.basic_game = 0x1406DCA10ULL;
    l.item_kinds = 0x140697E30ULL;
    l.num_item_kinds = 0x140697E74ULL;
    l.op_override_table = 0x140714730ULL;
    l.identity_rows = 0x14069AB50ULL;
    l.item_kind_size = 0x770ULL;
    l.game_shift = 0x40;
    return BuildRef{"1.1.5.9", 0x1401FD7C0ULL, 0x140218C00ULL, l, 36};
}
inline constexpr int kBuilds = 3;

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

// Opcode -> index in kHandled, -1 for the others: one load, asked for every statement.
inline constexpr std::uint32_t kOpcodeEnd = 2768;  // `execute`'s switch: 30 to 2767
inline constexpr auto kIndexOf = [] {
    std::array<std::int8_t, kOpcodeEnd> table{};
    table.fill(-1);
    for (std::size_t i = 0; i < kHandled.size(); ++i) table[kHandled[i].opcode] = static_cast<std::int8_t>(i);
    return table;
}();
static_assert(kHandled.size() <= 127);
inline int handled_index(std::uint32_t op) { return op < kOpcodeEnd ? kIndexOf[op] : -1; }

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
    // 0 none, 1 a register, 2 a global variable, 17 a local variable (`returnValue`'s tags), kSlotWrite a game slot
    // written directly (faction_set_slot).
    int dest_kind = 0;
    std::uint64_t dest_va = 0;
    // The destination (value or position) is also an input or keeps a part (val_add,
    // position_set_x): never poisoned in shadow.
    bool reads_dest = false;
    std::int64_t value = 0;
    int pos_index = -1;  // agent_get_position: the position register written
    std::uint8_t pos[64];  // set with pos_index (not cleared for every statement)
    int access = 0;  // a trial operation's kind of access (0..2), each with its own trial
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
            std::array<bool, kHandled.size()> match{};
            for (std::size_t i = 0; i < kHandled.size(); ++i) {
                const Handled& h = kHandled[i];
                match[i] = h.handler(b) != 0 && image_base + read_u32(ref.jump_table + 4ULL * (h.opcode - ref.first_opcode)) == h.handler(b);
                if (i < kFirstTrial) entries = entries && (match[i] || h.handler(b) == 0);
            }
            if (!entries) continue;
            // The game's own fast ones, and a trial operation with another entry, are left out.
            for (std::size_t i = 0; i < kHandled.size(); ++i) off_[i].store(!match[i], std::memory_order_relaxed);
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
            const bool poison = e.pos_index >= 0 && !e.reads_dest;
            if (poison) {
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
                if (poison && std::memcmp(pos_ptr(e.pos_index), poison_pos, sizeof(poison_pos)) == 0) {
                    std::memcpy(pos_ptr(e.pos_index), saved_pos, sizeof(saved_pos));
                }
            }
            return;
        }
        if (static_cast<std::size_t>(hi) >= kFirstTrial && !trial_passed(op, hi, e, res, sets_skip, s)) return;
        detail::wr<std::uint8_t>(layout.script_error, 0);
        if (e.dest_kind != 0) detail::wr<std::int64_t>(e.dest_va, e.value);
        if (e.pos_index >= 0) std::memcpy(pos_ptr(e.pos_index), e.pos, sizeof(e.pos));
        if (sets_skip) detail::wr<std::int32_t>(layout.skip_statement, 1);
        win64_return(*s, res ? 1U : 0U);
    }

    static bool round_like_game_for_test(float x, std::int64_t& out) { return round_like_game(x, out); }
    bool is_off_for_test(std::uint32_t op) const {
        return off_[static_cast<std::size_t>(detail::handled_index(op))].load(std::memory_order_relaxed);
    }
    void pass_trials_for_test() {
        for (Trial& t : trials_) t.matches.store(kTrialMatches, std::memory_order_relaxed);
    }
    std::uint64_t shadow_checked() const { return checked_.load(std::memory_order_relaxed); }
    std::uint64_t shadow_differed() const { return differed_.load(std::memory_order_relaxed); }

private:
    std::array<std::atomic<bool>, kHandled.size()> off_{};
    struct Trial {
        std::atomic<std::uint32_t> matches{0};
        std::atomic<std::int64_t> last{0};
    };
    std::array<Trial, (kHandled.size() - kFirstTrial) * 3> trials_{};
    std::atomic<std::uint64_t> checked_{0};
    std::atomic<std::uint64_t> differed_{0};

    // True once the operation is trusted for this kind of access. Until then the game runs the
    // statement (false: done) and its result is compared.
    bool trial_passed(std::uint32_t op, int hi, const Effects& e, bool res, bool sets_skip, CpuState* s) {
        Trial& trial = trials_[(static_cast<std::size_t>(hi) - kFirstTrial) * 3U + static_cast<std::size_t>(e.access)];
        if (trial.matches.load(std::memory_order_relaxed) >= kTrialMatches) return true;
        // Only an answer that could not match by accident counts: a write that changes something, a
        // value other than 0 and -1 (what unused fields hold), or one unlike the answer before it.
        const std::int64_t now = e.dest_kind != 0 ? e.value : (e.cond ? 1 : 0);
        bool telling = false;
        if (e.pos_index >= 0) {
            telling = std::memcmp(pos_ptr(e.pos_index), e.pos, sizeof(e.pos)) != 0;
        } else if (e.dest_kind == kSlotWrite) {
            telling = detail::rd<std::int64_t>(e.dest_va) != e.value;
        } else {
            telling = (e.dest_kind != 0 && now != 0 && now != -1) || trial.last.load(std::memory_order_relaxed) != now;
        }
        orig(s);
        if (s->unwind_rsp != 0 || !compare(op, hi, e, res, sets_skip, s)) return false;
        trial.last.store(now, std::memory_order_relaxed);
        if (telling && trial.matches.fetch_add(1, std::memory_order_relaxed) + 1 == kTrialMatches && log_fn) {
            log_fn("script fast path: op" + std::to_string(op) + " " + kHandled[static_cast<std::size_t>(hi)].name +
                   " passed its trial (access " + std::to_string(e.access) + ")\n");
        }
        return false;
    }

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

    // `returnValue` (0x1401C6280) for a register, a local variable or a global variable inside its
    // vector (`mbSlots::set` 0x140218550 only grows it past the end); false for the rest: a global
    // outside it, or a tag it reports as an error.
    bool dest(std::uint64_t stmt, std::uint64_t locals, Effects& e) const {
        const int tag = detail::rd<std::uint8_t>(stmt + 0xF) & 0x7F;
        const auto idx = static_cast<std::int64_t>(detail::rd<std::int32_t>(stmt + 8));
        if (tag == 1) {
            e.dest_va = layout.registers() + 8 * idx;
        } else if (tag == 17) {
            e.dest_va = locals + 8 * idx;
        } else if (tag == 2) {
            const auto begin = detail::rd<std::uint64_t>(layout.globals_vec());
            const auto end = detail::rd<std::uint64_t>(layout.globals_vec() + 8);
            if (idx < 0 || idx >= static_cast<std::int64_t>(end - begin) >> 3) return false;
            e.dest_va = begin + 8ULL * static_cast<std::uint64_t>(idx);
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
            if (tag == 2 && detail::rd<std::uint64_t>(layout.globals_vec()) + 8ULL * static_cast<std::uint64_t>(idx) == va) return true;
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

    // `mbMission::getAgentRelation` (0x14013C080): a horse counts as its living rider (without one,
    // as itself on no team); the first agent's own list of relations, then the teams' table. False
    // (left to the game) when an agent's number (a rider's too) is not its slot.
    bool agent_relation(std::uint64_t a, std::uint64_t b, std::int32_t& out) const {
        const auto stand_in = [this](std::uint64_t& ag, std::uint32_t& team) {
            team = detail::rd<std::uint32_t>(ag + 0x9F8);
            if (detail::rd<std::int32_t>(ag + 0x28) != 1) return;
            const std::uint64_t rider = agent(detail::rd<std::int32_t>(ag + 0x114));
            const bool ridden = rider != 0 && detail::rd<std::int32_t>(rider + 0x30) == 1;
            if (ridden) ag = rider;
            team = ridden ? detail::rd<std::uint32_t>(rider + 0x9F8) : ~0U;
        };
        if (agent(detail::rd<std::int32_t>(a + 0xC)) != a || agent(detail::rd<std::int32_t>(b + 0xC)) != b) return false;
        std::uint32_t team_a = 0, team_b = 0;
        stand_in(a, team_a);
        stand_in(b, team_b);
        if (agent(detail::rd<std::int32_t>(b + 0xC)) != b) return false;
        if (detail::rd<std::uint8_t>(a + 0x170) != 0) {
            const auto other = detail::rd<std::int32_t>(b + 0xC);
            const auto first = detail::rd<std::uint64_t>(a + 0x178);
            const std::uint64_t n = (detail::rd<std::uint64_t>(a + 0x180) - first) / 4U;
            for (std::uint64_t i = 0; i < n; ++i) {
                if (detail::rd<std::int32_t>(first + 4U * i) != other) continue;
                out = detail::rd<std::int32_t>(detail::rd<std::uint64_t>(a + 0x190) + 4U * i);
                return true;
            }
        }
        out = team_a > 7U || team_b > 7U
                  ? 0
                  : detail::rd<std::int32_t>(detail::rd<std::uint64_t>(layout.mission) + 0x98DC + 4ULL * (team_a * 16U + team_b));
        return true;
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
        if (g == 0 || id < 0 || id >= detail::rd<std::int32_t>(g + 0x13E38 + layout.game_shift)) return 0;
        return detail::rd<std::uint64_t>(g + 0x13E30 + layout.game_shift) + static_cast<std::uint64_t>(id) * 0xA28ULL;
    }
    // `mbCheckFaction` then `mbGame::getFaction` (0x1400DC930): factions at
    // g_game+0x13E70, 0x5C0 bytes each, count at +0x13E78.
    std::uint64_t faction(std::int32_t id) const {
        const auto g = detail::rd<std::uint64_t>(layout.game);
        if (g == 0 || id < 0 || id >= detail::rd<std::int32_t>(g + 0x13E78 + layout.game_shift)) return 0;
        return detail::rd<std::uint64_t>(g + 0x13E70 + layout.game_shift) + static_cast<std::uint64_t>(id) * 0x5C0ULL;
    }

    // `mbCheckItemKind`, then the item kind (`item_kind_size` bytes each): 0 when the handler
    // would report an error.
    std::uint64_t item_kind(std::int32_t id) const {
        if (id < 0 || id >= detail::rd<std::int32_t>(layout.num_item_kinds)) return 0;
        return detail::rd<std::uint64_t>(layout.item_kinds) + static_cast<std::uint64_t>(id) * layout.item_kind_size;
    }
    // `mbCheckQuest` then `mbGame::getQuest` (0x1400DC950): quests at
    // g_game+0x13E90, 0x6B8 bytes each, count at +0x13E98.
    std::uint64_t quest(std::int32_t id) const {
        const auto g = detail::rd<std::uint64_t>(layout.game);
        if (g == 0 || id < 0 || id >= detail::rd<std::int32_t>(g + 0x13E98 + layout.game_shift)) return 0;
        return detail::rd<std::uint64_t>(g + 0x13E90 + layout.game_shift) + static_cast<std::uint64_t>(id) * 0x6B8ULL;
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

    // A slot of a troop's equipment (10) and bag (`mbTroop::operator[]`, 8-byte mbItem: +0 the item
    // kind, +4 the amount used up or the hit points, +7 the modifier); 0 sends it to the game. The bag
    // (`getNumInventorySlots` 0x140246810) has 90 slots for a regular troop, at least 30 for a hero
    // (more with inventory management, which the game works out).
    std::uint64_t inventory_slot(std::int32_t troop_id, std::int32_t slot, Effects& e) const {
        const std::uint64_t t = troop(troop_id);
        if (t == 0) return 0;
        const bool hero = (detail::rd<std::uint32_t>(t + 0x128) & 0x10U) != 0U;
        if (slot < 0 || slot >= (hero ? 40 : 100)) return 0;
        e.access = slot < 10 ? 0 : hero ? 1 : 2;
        return slot < 10 ? t + 0x9B8 + 8ULL * static_cast<std::uint32_t>(slot)
                         : t + 0x1A0 + 8ULL * static_cast<std::uint32_t>(slot - 10);
    }
    // `mbItem::initializeFlags` gives horses, shields and type 19 their hit points;
    // for the other kinds it leaves the amount at 0 when it is 0.
    bool plain_item(std::int32_t kind) const {
        if (kind == -1) return true;
        const std::uint64_t it = item_kind(kind);
        const auto type = it != 0 ? detail::rd<std::uint8_t>(it + 0x6C0) : std::uint8_t{1};
        return type != 1 && type != 7 && type != 19;
    }
    // `mbParty::getStack` (0x1401BB210): 28 bytes each at party +0x160, count at +0x178; 0 when the
    // handler would do nothing.
    std::uint64_t party_stack(std::int32_t party_id, std::int32_t stack) const {
        const std::uint64_t p = party(party_id);
        if (p == 0 || stack < 0 || stack >= detail::rd<std::int32_t>(p + 0x178)) return 0;
        return detail::rd<std::uint64_t>(p + 0x160) + 0x1CULL * static_cast<std::uint32_t>(stack);
    }
    // The `*_slot_ge` conditions (0x1401CA517): `slots` 0 (an invalid object) goes to the game.
    static bool slot_ge(std::uint64_t slots, std::int32_t i, std::int64_t value, Effects& e) {
        e.cond = slot_in_range(i) && slot_get(slots, i) >= value;
        return true;
    }
    bool store(std::uint64_t stmt, std::uint64_t locals, Effects& e, std::int64_t value) const {
        e.value = value;
        return dest(stmt, locals, e);
    }
    std::int32_t fixed_point() const { return detail::rd<std::int32_t>(layout.basic_game + 0x1F8); }
    // Position register `p` into `e.pos`, to be changed and written back.
    bool load_pos(std::int32_t p, std::int32_t from, Effects& e) const {
        if (!position_ok(p) || !position_ok(from)) return false;
        std::memcpy(e.pos, pos_ptr(from), sizeof(e.pos));
        e.pos_index = p;
        e.reads_dest = p == from;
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
            // Trial operations.
            case 1541: {  // troop_get_inventory_slot (0x1401D110E): dest, troop, slot
                const std::uint64_t item = inventory_slot(a1, a2, e);
                return item != 0 && store(stmt, locals, e, detail::rd<std::int32_t>(item));
            }
            case 1542: {  // troop_get_inventory_slot_modifier (0x1401D11FE): dest, troop, slot
                const std::uint64_t item = inventory_slot(a1, a2, e);
                if (item == 0) return false;
                const auto modifier = detail::rd<std::uint8_t>(item + 7);
                return store(stmt, locals, e, modifier < 0x2B ? modifier : 0);
            }
            case 1537: {  // troop_inventory_slot_get_item_amount (0x1401D0CE4 -> mbItem::getRemainingAmmo)
                const std::uint64_t item = inventory_slot(a1, a2, e);
                if (item == 0) return false;
                const auto kind = detail::rd<std::int32_t>(item);
                std::int32_t most = 0;
                if (kind >= 0) {
                    const std::uint64_t it = item_kind(kind);
                    if (it == 0) return false;
                    most = detail::rd<std::int32_t>(it + 0x704);
                    // "Large bag" adds an eighth or so (`mbItem::getMaxHitPoints`): left to the game.
                    if (most != 0 && detail::rd<std::uint8_t>(item + 7) == 0x2A) return false;
                }
                return store(stmt, locals, e, most - static_cast<std::int32_t>(detail::rd<std::uint8_t>(item + 4)));
            }
            case 1543: {  // troop_set_inventory_slot (0x1401D12FE -> mbItem::setItemKind): troop, slot, item kind
                const std::uint64_t item = inventory_slot(a0, a1, e);
                if (item == 0 || !plain_item(a2)) return false;
                e.dest_kind = kSlotWrite;
                e.dest_va = item;
                e.value = static_cast<std::int64_t>(static_cast<std::uint32_t>(a2));
                return true;
            }
            case 1544: {  // troop_set_inventory_slot_modifier (0x1401D139C -> mbItem::setModifier): troop, slot, modifier
                const std::uint64_t item = inventory_slot(a0, a1, e);
                if (item == 0 || a2 < 0 || a2 >= 0x2B) return false;
                const auto old = detail::rd<std::uint64_t>(item);
                // Ammunition's amount is cleared, other kinds keep theirs: the same when it is 0.
                if (!plain_item(static_cast<std::int32_t>(old)) || ((old >> 32) & 0xFFU) != 0U) return false;
                e.dest_kind = kSlotWrite;
                e.dest_va = item;
                e.reads_dest = true;
                e.value = static_cast<std::int64_t>((old & 0x00FFFFFFFFFFFFFFULL) | (static_cast<std::uint64_t>(a2) << 56));
                return true;
            }
            case 1540: {  // troop_get_inventory_capacity (0x1401D10A5): dest, troop; a hero's needs its skill
                const std::uint64_t t = troop(a1);
                return t != 0 && (detail::rd<std::uint32_t>(t + 0x128) & 0x10U) == 0U && store(stmt, locals, e, 100);
            }
            case 2171: {  // store_character_level (0x1401DDAAB): dest, troop
                const std::uint64_t t = troop(a1);
                return t != 0 && store(stmt, locals, e, detail::rd<std::int32_t>(t + 0x198));
            }
            case 2172: {  // store_attribute_level (0x1401DDAF2): dest, troop, attribute
                const std::uint64_t t = troop(a1);
                return t != 0 && a2 >= 0 && a2 < 4 &&
                       store(stmt, locals, e, detail::rd<std::int32_t>(t + 0x140 + 4ULL * static_cast<std::uint32_t>(a2)));
            }
            case 2176: {  // store_proficiency_level (0x1401DDC3F): dest, troop, proficiency (float, truncated)
                const std::uint64_t t = troop(a1);
                std::int64_t r = 0;
                return t != 0 && a2 >= 0 && a2 < 7 &&
                       truncate32(detail::rd<float>(t + 0x168 + 4ULL * static_cast<std::uint32_t>(a2)), r) && store(stmt, locals, e, r);
            }
            case 153:    // troop_is_guarantee_ranged (0x1401C7096): flag bit 26
            case 154: {  // troop_is_guarantee_horse (0x1401C70D1): flag bit 24
                const std::uint64_t t = troop(a0);
                if (t == 0) return false;
                e.cond = ((detail::rd<std::uint32_t>(t + 0x128) >> (op == 153 ? 26U : 24U)) & 1U) != 0U;
                return true;
            }
            case 1652: {  // party_stack_get_troop_id (0x1401D27FF): dest, party, stack
                const std::uint64_t st = party_stack(a1, a2);
                return st != 0 && store(stmt, locals, e, detail::rd<std::int32_t>(st + 4));
            }
            case 1653: {  // party_stack_get_size (0x1401D286C)
                const std::uint64_t st = party_stack(a1, a2);
                return st != 0 && store(stmt, locals, e, detail::rd<std::int32_t>(st));
            }
            case 1654: {  // party_stack_get_num_wounded (0x1401D28D8)
                const std::uint64_t st = party_stack(a1, a2);
                return st != 0 && store(stmt, locals, e, detail::rd<std::int32_t>(st + 0x10));
            }
            case 1650: {  // party_get_num_companion_stacks (0x1401D2769 -> 0x1401C1980): the stacks before the first prisoners
                const std::uint64_t p = party(a1);
                if (p == 0) return false;
                const auto n = detail::rd<std::int32_t>(p + 0x178);
                const auto stacks = detail::rd<std::uint64_t>(p + 0x160);
                std::int32_t i = 0;
                while (i < n && (detail::rd<std::uint8_t>(stacks + 0x1CULL * static_cast<std::uint32_t>(i) + 8) & 1U) == 0U) ++i;
                return store(stmt, locals, e, i);
            }
            case 1608: {  // party_get_current_terrain (0x1401D189E): dest, party
                const std::uint64_t p = party(a1);
                return p != 0 && store(stmt, locals, e, detail::rd<std::int32_t>(p + 0x5268));
            }
            case 1694: {  // party_get_attached_to (0x1401D3622): dest, party
                const std::uint64_t p = party(a1);
                return p != 0 && store(stmt, locals, e, detail::rd<std::int32_t>(p + 0x1A8));
            }
            case 505: {  // agent_set_slot (0x1401C9A85): agent, slot, value
                const std::uint64_t ag = agent(a0);
                return ag != 0 && slot_set(ag + 0xF8, a1, v[2], e);
            }
            case 506: {  // quest_set_slot (0x1401C9AC9): quest, slot, value
                const std::uint64_t q = quest(a0);
                return q != 0 && slot_set(q + 0x6A0, a1, v[2], e);
            }
            case 507: {  // item_set_slot (0x1401C9B0D): item kind, slot, value
                const std::uint64_t it = item_kind(a0);
                return it != 0 && slot_set(it + 0x120, a1, v[2], e);
            }
            case 526: {  // quest_get_slot (0x1401C9F33): dest, quest, slot
                const std::uint64_t q = quest(a1);
                return q != 0 && slot_in_range(a2) && store(stmt, locals, e, slot_get(q + 0x6A0, a2));
            }
            case 560: {  // troop_slot_ge (0x1401CA4D7): troop, slot, value
                const std::uint64_t t = troop(a0);
                return t != 0 && slot_ge(t + 0xA08, a1, v[2], e);
            }
            case 561: {  // party_slot_ge (0x1401CA532)
                const std::uint64_t p = party(a0);
                return p != 0 && slot_ge(p + 0x52D0, a1, v[2], e);
            }
            case 562: {  // faction_slot_ge (0x1401CA574)
                const std::uint64_t f = faction(a0);
                return f != 0 && slot_ge(f + 0xE0, a1, v[2], e);
            }
            case 565: {  // agent_slot_ge (0x1401CA648)
                const std::uint64_t ag = agent(a0);
                return ag != 0 && slot_ge(ag + 0xF8, a1, v[2], e);
            }
            case 566: {  // quest_slot_ge (0x1401CA68D)
                const std::uint64_t q = quest(a0);
                return q != 0 && slot_ge(q + 0x6A0, a1, v[2], e);
            }
            case 567: {  // item_slot_ge (0x1401CA6D2)
                const std::uint64_t it = item_kind(a0);
                return it != 0 && slot_ge(it + 0x120, a1, v[2], e);
            }
            case 1706: {  // agent_is_ally (0x1401D39DD -> mbAgent::isAlliedWith 0x14002E0F0): the player's agent
                const std::uint64_t ag = agent(a0);
                if (ag == 0) return false;
                const std::uint64_t player = agent(detail::rd<std::int32_t>(detail::rd<std::uint64_t>(layout.mission) + 0xC0));
                std::int32_t relation = 0;
                if (player == 0 || !agent_relation(player, ag, relation)) return false;
                e.cond = relation == 1;
                return true;
            }
            case 1707: {  // agent_is_non_player (0x1401D3A36 -> mbAgent::isBot 0x14002B980)
                const std::uint64_t ag = agent(a0);
                if (ag == 0) return false;
                e.cond = detail::rd<std::int32_t>(ag + 0x2A0) == 1;
                return true;
            }
            case 1712:  // agent_is_active (0x1401D3D37 -> mbMission::isValidAgent 0x14013C310): no error
                if (detail::rd<std::uint64_t>(layout.mission) == 0) return false;
                e.cond = agent(a0) != 0;
                return true;
            case 1718: {  // agent_get_troop_id (0x1401D3ED9): dest, agent
                const std::uint64_t ag = agent(a1);
                return ag != 0 && store(stmt, locals, e, detail::rd<std::int32_t>(ag + 0x2C8));
            }
            case 1720: {  // store_agent_hit_points (0x1401D3F67): dest, agent, 1 = absolute, else percent
                const std::uint64_t ag = agent(a1);
                if (ag == 0) return false;
                const float hp = detail::rd<float>(ag + 0x92E8);
                e.access = v[2] == 1 ? 1 : 0;
                return store(stmt, locals, e, detail::cvttss2si64(v[2] == 1 ? hp : hp * 100.0f / detail::rd<float>(ag + 0x92E4)));
            }
            case 1765: {  // agent_get_group (0x1401D5439): dest, agent
                const std::uint64_t ag = agent(a1);
                return ag != 0 && store(stmt, locals, e, detail::rd<std::int32_t>(ag + 0x9FC));
            }
            case 1726: {  // agent_get_wielded_item (0x1401D4333 -> 0x14002D1A0): dest, agent, hand (0 right, 1 left)
                const std::uint64_t ag = agent(a1);
                if (ag == 0 || a2 < 0 || a2 >= 2) return false;
                e.access = a2;
                const auto slot = detail::rd<std::int32_t>(ag + 0xA78 + 4ULL * static_cast<std::uint32_t>(a2));
                if (slot > 3) return false;  // m_itemAlternativeUsages has 4
                if (slot < 0 || (a2 != 0 && detail::rd<std::uint8_t>(ag + 0xA88) != 0)) return store(stmt, locals, e, -1);
                const auto kind = detail::rd<std::int32_t>(ag + 0xA1C + 8ULL * static_cast<std::uint32_t>(slot));
                if (kind < 0) return store(stmt, locals, e, -1);
                const std::uint64_t it = item_kind(kind);
                if (it == 0) return false;
                // The other use of an item with "next item as melee" is the next item kind.
                const bool other = detail::rd<std::int32_t>(ag + 0xA8C + 4ULL * static_cast<std::uint32_t>(slot)) != 0 &&
                                   ((detail::rd<std::uint32_t>(it + 0x6C0) >> 29) & 1U) != 0U;
                if (other) e.access = 2;
                return store(stmt, locals, e, kind + (other ? 1 : 0));
            }
            case 1570: {  // item_get_type (0x1401D15DC): dest, item kind
                const std::uint64_t it = item_kind(a1);
                return it != 0 && store(stmt, locals, e, detail::rd<std::uint8_t>(it + 0x6C0));
            }
            case 2700: {  // item_get_weight (0x1401E0BE3): dest, item kind; times the fixed point multiplier
                const std::uint64_t it = item_kind(a1);
                std::int64_t r = 0;
                return it != 0 && truncate32(static_cast<float>(fixed_point()) * detail::rd<float>(it + 0x6FC), r) &&
                       store(stmt, locals, e, r);
            }
            case 2071:  // store_trigger_param_1..3 (0x1401DC69A): dest
            case 2072:
            case 2073: return store(stmt, locals, e, detail::rd<std::int64_t>(layout.basic_game + 0x170 + 8ULL * (op - 2071U)));
            // val_min, val_max, val_clamp (0x1401DD09E on): 32-bit, unlike the other arithmetic.
            case 2110: return arith(stmt, locals, e, true, a0 <= a1 ? a0 : a1);
            case 2111: return arith(stmt, locals, e, true, a0 >= a1 ? a0 : a1);
            case 2112:  // low <= x < high (0x1400A6320)
                e.access = a0 < a1 ? 0 : a0 >= a2 ? 1 : 2;
                return a2 != std::numeric_limits<std::int32_t>::min() &&
                       arith(stmt, locals, e, true, a0 < a1 ? a1 : a0 >= a2 ? a2 - 1 : a0);
            case 700: return load_pos(a0, a1, e);  // copy_position (0x1401CAA95): position, source
            case 701:                              // init_position (0x1401CABB4)
                if (!position_ok(a0)) return false;
                std::memcpy(e.pos, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(layout.identity_rows)), 64);
                e.pos_index = a0;
                return true;
            case 712: {  // get_sq_distance_between_positions (0x1401CAF6A): dest, position, position
                if (!position_ok(a1) || !position_ok(a2)) return false;
                return store(stmt, locals, e, sq_distance_cm(a1, a2));
            }
            case 720:  // position_move_x, _y, _z (0x1401CB46D on): position, centimetres, 0 its own axis, else the world's
            case 721:
            case 722:
                e.access = v[2] != 0 ? 1 : 0;
                return load_pos(a0, a0, e) && (move_pos(e.pos, op - 720U, v[1], v[2] != 0), true);
            case 726:  // position_get_x, _y, _z (0x1401CB6C9 on -> rglRound64 0x1402A1B80): dest, position
            case 727:
            case 728: {
                if (!position_ok(a1)) return false;
                float x = 0.0f;
                std::memcpy(&x, static_cast<const char*>(pos_ptr(a1)) + 48 + 4 * (op - 726U), 4);
                x *= static_cast<float>(fixed_point());
                std::int64_t r = 0;
                return round_like_game(x, r) && store(stmt, locals, e, r);
            }
            case 729:  // position_set_x, _y, _z (0x1401CB7D4 on): position, value
            case 730:
            case 731: {
                if (fixed_point() == 0 || !load_pos(a0, a0, e)) return false;
                const float x = static_cast<float>(v[1]) / static_cast<float>(fixed_point());
                std::memcpy(e.pos + 48 + 4 * (op - 729U), &x, 4);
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

    // The same without the root (`lengthSquared` 0x1403199D0), times 100.0f, truncated to an int64.
    std::int64_t sq_distance_cm(std::int32_t p1, std::int32_t p2) const {
#pragma clang fp contract(off)
        float a[3];
        float b[3];
        std::memcpy(a, static_cast<const char*>(pos_ptr(p1)) + 48, sizeof(a));
        std::memcpy(b, static_cast<const char*>(pos_ptr(p2)) + 48, sizeof(b));
        const float dx = a[0] - b[0];
        const float dy = a[1] - b[1];
        const float dz = a[2] - b[2];
        const float xx = dx * dx;
        const float yy = dy * dy;
        const float zz = dz * dz;
        const float sum_xy = xx + yy;
        const float sum = sum_xy + zz;
        const float cm = sum * 100.0f;
        return detail::cvttss2si64(cm);
    }

    // position_move_*: the origin (row 3) moved by `cm` / 100 along row `axis`, or along the world's axis.
    static void move_pos(std::uint8_t* pos, std::uint32_t axis, std::int64_t cm, bool world) {
#pragma clang fp contract(off)
        float m[16];
        std::memcpy(m, pos, sizeof(m));
        const float d = static_cast<float>(cm) / 100.0f;
        if (world) {
            m[12 + axis] = d + m[12 + axis];
        } else {
            for (std::uint32_t i = 0; i < 3; ++i) {
                const float step = d * m[4 * axis + i];
                m[12 + i] = step + m[12 + i];
            }
        }
        std::memcpy(pos, m, sizeof(m));
    }

    // `cvttss2si r32`; false outside the int32 range or for NaN (left to the game).
    static bool truncate32(float x, std::int64_t& out) {
        if (!(x >= -2147483648.0f && x < 2147483648.0f)) return false;
        out = static_cast<std::int32_t>(x);
        return true;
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
