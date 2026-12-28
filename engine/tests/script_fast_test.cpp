// The script fast path's world-map operations (script_fast_path.h, added 2026-12-13): gt,
// is_between, party_is_active, troop_has_item_equipped, faction_set_slot, faction_get_slot,
// troop_slot_eq, faction_slot_eq, troop_get_type, party_get_template_id, val_add, assign,
// store_troop_faction; then for every module troop/party_set_slot, item_get_slot, item_slot_eq,
// quest_slot_eq and the val_/store_ arithmetic; then the trial operations (2026-12-22). A synthetic game in heap memory laid out like v1.1.5.6's; the common path,
// each fall-back to the game, and the shadow comparison of every operation. Their own translation
// unit: recomp_test.cpp is at the WSL compiler's memory limit.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/pdb_reader.h"
#include "wse/recomp/pe_image.h"
#include "wse/recomp/runtime.h"
#include "wse/recomp/script_fast_path.h"

namespace {

using namespace wse::recomp;
namespace sf = wse::recomp::script_fast;

int g_failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::printf("FAIL  %s\n", what);
    }
}

std::uint64_t va(const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); }
void put32(std::uint64_t a, std::int32_t v) { std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, 4); }
void put64(std::uint64_t a, std::uint64_t v) { std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, 8); }
std::int64_t get64(std::uint64_t a) {
    std::int64_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), 8);
    return v;
}

// The translated `execute` stand-in: writes `value` (or, with `add`, the destination plus `add`,
// as val_add does) to `dest_va` and returns `rax`.
struct OrigStub {
    int calls = 0;
    std::uint64_t rax = 0;
    std::uint64_t dest_va = 0;
    std::int64_t value = 0;
    bool add = false;
};
OrigStub g_orig;

void orig_fn(CpuState* st) {
    ++g_orig.calls;
    if (g_orig.dest_va != 0) {
        const std::int64_t v = g_orig.add ? static_cast<std::int64_t>(static_cast<std::uint64_t>(get64(g_orig.dest_va)) +
                                                                     static_cast<std::uint64_t>(g_orig.value))
                                          : g_orig.value;
        put64(g_orig.dest_va, static_cast<std::uint64_t>(v));
    }
    win64_return(*st, g_orig.rax);
}

constexpr std::uint64_t kReg = 1ULL << 56;
constexpr std::uint64_t kGlobal = 2ULL << 56;
constexpr std::uint64_t kLocal = 17ULL << 56;

struct Out {
    bool returned;
    std::uint64_t rax;
    int orig;
};

std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// The PDB publics of one build's table, as `matches_build` asks for them.
std::uint64_t ref_pdb_va(const sf::BuildRef& ref, const char* name) {
    const std::string n = name;
    const sf::Layout& l = ref.layout;
    if (n == "?g_skipStatement@@3HA") return l.skip_statement;
    if (n == "?g_scriptError@@3_NA") return l.script_error;
    if (n == "?g_game@@3PEAVmbGame@@EA") return l.game;
    if (n == "?g_mission@@3PEAVmbMission@@EA") return l.mission;
    if (n == "?g_basicGame@@3VmbBasicGame@@A") return l.basic_game;
    if (n == "?g_itemKinds@@3PEAVmbItemKind@@EA") return l.item_kinds;
    if (n == "?g_numItemKinds@@3HA") return l.num_item_kinds;
    if (n == "?g_luaManager@@3VWSELuaManager@@A") return l.op_override_table;
    if (n == "?Identity@rglTransform@@2V1@B") return l.identity_rows;
    if (n == "?execute@mbStatement@@QEAA_NPEA_JH_N@Z") return ref.execute;
    return 0;
}

// The build tables: a synthetic image (PDB publics and jump-table entries from the table) picks
// its build; a wrong entry or global matches none. Then, for each game folder given
// (WSE_WARBAND_ROOT, WSE_WARBAND_ROOT_1158, WSE_WARBAND_ROOT_1159), the real exe and PDB must match a table.
void test_builds() {
    constexpr std::uint64_t kBase = 0x140000000ULL;
    for (int b = 0; b < sf::kBuilds; ++b) {
        const sf::BuildRef ref = sf::build_ref(b);
        std::uint32_t bad_op = 0;
        auto entry = [&](std::uint64_t va) -> std::uint32_t {
            if (va < ref.jump_table || va >= ref.jump_table + 4ULL * 2738U) return 0;
            const auto op = static_cast<std::uint32_t>((va - ref.jump_table) / 4U) + ref.first_opcode;
            for (const sf::Handled& h : sf::kHandled) {
                if (h.opcode == op) return h.handler(b) == 0 ? 0U : static_cast<std::uint32_t>(h.handler(b) - kBase) + (op == bad_op ? 1U : 0U);
            }
            return 0;
        };
        auto pdb = [&](const char* name) { return ref_pdb_va(ref, name); };
        sf::ScriptFastPath fp;
        const bool ok = fp.matches_build(pdb, kBase, entry) && fp.layout.game == ref.layout.game &&
                        fp.layout.agent_size == ref.layout.agent_size && fp.layout.identity_rows == ref.layout.identity_rows &&
                        fp.build_name != nullptr && std::string(fp.build_name) == ref.name;
        bad_op = 2281;
        sf::ScriptFastPath fp2;
        const bool bad_entry = !fp2.matches_build(pdb, kBase, entry) && fp2.build_name == nullptr;
        // A trial operation with another entry leaves only itself out (its flag, not the build).
        bad_op = 1541;
        sf::ScriptFastPath fp3;
        const bool trial_entry = fp3.matches_build(pdb, kBase, entry) && fp3.is_off_for_test(1541) && !fp3.is_off_for_test(2171);
        // The operations 1.1.5.9 made fast itself run as the game's own.
        int left = 0;
        for (const sf::Handled& h : sf::kHandled) left += fp.is_off_for_test(h.opcode) ? 1 : 0;
        expect(left == (b == 2 ? 45 : 0) && fp.is_off_for_test(2133) == (b == 2) && !fp.is_off_for_test(2281),
               "script fast: the operations a build made fast itself are left to it");
        expect(trial_entry, "script fast: a trial operation's wrong entry turns off that operation alone");
        bad_op = 0;
        auto pdb_off = [&](const char* name) { return std::string(name) == "?g_game@@3PEAVmbGame@@EA" ? 0 : ref_pdb_va(ref, name); };
        const bool bad_global = !fp2.matches_build(pdb_off, kBase, entry);
        char what[160];
        std::snprintf(what, sizeof(what), "script fast: build %s is recognised by its PDB and jump table; a wrong entry or global is not",
                      ref.name);
        expect(ok && bad_entry && bad_global, what);
    }
    expect(sf::build_ref(0).layout.agent_size == 0x9620U && sf::build_ref(1).layout.agent_size == 0x9640U &&
               sf::build_ref(2).layout.agent_size == 0x9640U,
           "script fast: mbAgent is 0x9620 bytes in 1.1.5.6, 0x9640 since 1.1.5.8");
    expect(sf::agent_size_for_mission_va(0x140620078ULL) == 0x9620U &&
               sf::agent_size_for_mission_va(0x1406381A8ULL) == 0x9640U && sf::agent_size_for_mission_va(0x140000000ULL) == 0U,
           "script fast: g_mission's address gives the build's mbAgent size, 0 when unknown (issue 17)");

    for (const char* env : {"WSE_WARBAND_ROOT", "WSE_WARBAND_ROOT_1158", "WSE_WARBAND_ROOT_1159"}) {
        const char* root = std::getenv(env);
        if (root == nullptr) {
            std::printf("SKIP  script fast: %s not set (real exe build check)\n", env);
            continue;
        }
        const std::vector<std::uint8_t> exe = read_file(std::string(root) + "/mb_warband_wse2_x64.exe");
        const std::vector<std::uint8_t> pdb_file = read_file(std::string(root) + "/mb_warband_wse2_x64.pdb");
        PeImage img;
        std::vector<PdbPublic> publics;
        std::string err;
        if (exe.empty() || pdb_file.empty() || !parse_pe(exe.data(), exe.size(), img, &err) ||
            !read_pdb_publics(pdb_file.data(), pdb_file.size(), publics, nullptr, &err)) {
            std::printf("SKIP  script fast: no readable exe + pdb under %s %s\n", root, err.c_str());
            continue;
        }
        auto pdb = [&](const char* name) { return pdb_public_va(publics, name, img.sections, img.image_base).value_or(0); };
        auto entry = [&](std::uint64_t va) -> std::uint32_t {
            const std::uint8_t* q = img.file_ptr(exe.data(), exe.size(), static_cast<std::uint32_t>(va - img.image_base), 4);
            std::uint32_t v = 0;
            if (q != nullptr) std::memcpy(&v, q, 4);
            return v;
        };
        sf::ScriptFastPath fp;
        const bool ok = fp.matches_build(pdb, img.image_base, entry);
        std::printf("INFO  script fast: %s is build %s\n", root, ok ? fp.build_name : "(unknown)");
        expect(ok, "script fast: the game folder's exe and PDB match a known build table");
    }
}

void run_all() {
    test_builds();
    // The handled table and the dispatch index agree.
    {
        bool ok = true;
        for (std::size_t i = 0; i < sf::kHandled.size(); ++i) {
            ok = ok && sf::detail::handled_index(sf::kHandled[i].opcode) == static_cast<int>(i);
        }
        expect(ok, "script fast: every kHandled opcode dispatches to its own index");
    }

    std::vector<std::uint64_t> globals_mem(0x100 / 8, 0);
    std::vector<std::uint64_t> basic_mem((0x670 + 128 * 64) / 8, 0);
    std::vector<std::int32_t> override_tbl((0xA0 + 4 * 3000) / 4, -2);
    std::vector<std::uint64_t> game_mem(0x14000 / 8, 0);
    std::vector<std::uint8_t> parties(16U * 0x5810U, 0);
    std::vector<std::uint8_t> troops(2U * 0xA28U, 0);
    std::vector<std::uint8_t> factions(3U * 0x5C0U, 0);
    std::vector<std::int64_t> gvars = {10, 20, 30};
    std::vector<std::int64_t> troop_slots(8, 0);
    std::vector<std::int64_t> faction_slots(8, 0);
    std::vector<std::int64_t> party_slots(8, 0);
    std::vector<std::int64_t> item_slots(8, 0);
    std::vector<std::int64_t> quest_slots(8, 0);
    std::vector<std::uint8_t> items(2U * 0x750U, 0);
    std::vector<std::uint8_t> quests(2U * 0x6B8U, 0);
    std::vector<std::uint8_t> mission_mem(0x9B00U, 0);
    std::vector<std::uint8_t> agents(16U * 0x9620U, 0);
    std::vector<std::int64_t> team_slots(8, 0);

    sf::ScriptFastPath fp;
    const std::uint64_t g = va(globals_mem.data());
    fp.layout.skip_statement = g + 0x10;
    fp.layout.script_error = g + 0x20;
    fp.layout.game = g + 0x30;
    fp.layout.mission = g + 0x38;
    fp.layout.basic_game = va(basic_mem.data());
    fp.layout.item_kinds = g + 0x40;
    fp.layout.num_item_kinds = g + 0x48;
    fp.layout.op_override_table = va(override_tbl.data());
    put64(fp.layout.globals_vec(), va(gvars.data()));
    put64(fp.layout.globals_vec() + 8, va(gvars.data() + gvars.size()));

    // Game: party 5 (raw index 2), template 12, flags 0; troop 1 (faction 4, skin -3, slot 2 =
    // 77, item 42 in its last equipment slot); faction 1 (slot 2 = 66).
    const std::uint64_t gm = va(game_mem.data());
    const std::uint64_t hv = gm + 0x4F8;
    const std::uint64_t party_chunks[1] = {va(parties.data())};
    put64(g + 0x30, gm);
    put32(hv + 0x138F0, 10);
    put64(hv + 0x138D8, va(party_chunks));
    put32(hv + 8 * 5, 5);
    put32(hv + 8 * 5 + 4, 2);
    const std::uint64_t pa5 = va(parties.data()) + 2U * 0x5810U;
    put32(pa5 + 8, 1);
    put32(pa5 + 0x134, 12);

    const std::uint64_t t1 = va(troops.data()) + 0xA28U;
    troop_slots[2] = 77;
    put64(t1 + 0xA08, va(troop_slots.data()));
    put64(t1 + 0xA10, va(troop_slots.data() + troop_slots.size()));
    put32(t1 + 0x134, 4);
    put32(t1 + 0xA20, -3);
    put32(t1 + 0x9B8 + 8 * 9, 42);
    put64(gm + 0x13E30, va(troops.data()));
    put32(gm + 0x13E38, 2);

    const std::uint64_t f1 = va(factions.data()) + 0x5C0U;
    faction_slots[2] = 66;
    put64(f1 + 0xE0, va(faction_slots.data()));
    put64(f1 + 0xE8, va(faction_slots.data() + faction_slots.size()));
    put64(gm + 0x13E70, va(factions.data()));
    put32(gm + 0x13E78, 3);

    // Party 5's slots; item kind 1 (slot 3 = 88, at +0x120); quest 1 (slot 4 = 99, at +0x6A0).
    put64(pa5 + 0x52D0, va(party_slots.data()));
    put64(pa5 + 0x52D8, va(party_slots.data() + party_slots.size()));
    const std::uint64_t i1 = va(items.data()) + 0x750U;
    item_slots[3] = 88;
    put64(i1 + 0x120, va(item_slots.data()));
    put64(i1 + 0x128, va(item_slots.data() + item_slots.size()));
    put32(i1 + 0x6F0, 45);   // head armor
    put32(i1 + 0x6F4, 58);   // body armor
    put32(i1 + 0x6F8, 22);   // leg armor
    put32(t1 + 0x128, 0x10); // troop 1 is hero (bit 4)
    put64(g + 0x40, va(items.data()));
    put32(g + 0x48, 2);
    // Mission: team 2 slots (at m+0x98D8 + 2*0x40 + 0x28); agents 1 (active, item slot 3 = 777,
    // cached enemies count=2: [0]=3 (active), [1]=2 (inactive)) and 3 (active).
    const std::uint64_t mis = va(mission_mem.data());
    const std::uint64_t agent_chunks[1] = {va(agents.data())};
    put64(g + 0x38, mis);
    put32(mis + 0x8, 5);
    put32(mis + 0xC, 5);
    put64(mis + 0x28, va(agent_chunks));
    team_slots[1] = 321;
    const std::uint64_t tm2 = mis + 0x98D8ULL + 2ULL * 0x40ULL;
    put64(tm2 + 0x28, va(team_slots.data()));
    put64(tm2 + 0x30, va(team_slots.data() + team_slots.size()));
    const std::uint64_t ag1 = va(agents.data()) + 1U * 0x9620U;
    const std::uint64_t ag3 = va(agents.data()) + 3U * 0x9620U;
    put32(ag1 + 8, 1);
    put32(ag3 + 8, 1);
    put32(ag1 + 0xA1C + 3 * 8, 777);
    put32(ag1 + 0x9028, 2);
    put32(ag1 + 0x8CBC + 0 * 0x38, 3);  // valid active enemy agent
    put32(ag1 + 0x8CBC + 1 * 0x38, 2);  // inactive agent -> returns -1
    const std::uint64_t q1 = va(quests.data()) + 0x6B8U;
    quest_slots[4] = 99;
    put64(q1 + 0x6A0, va(quest_slots.data()));
    put64(q1 + 0x6A8, va(quest_slots.data() + quest_slots.size()));
    put64(gm + 0x13E90, va(quests.data()));
    put32(gm + 0x13E98, 2);

    g_orig = OrigStub{};
    fp.orig = orig_fn;
    std::string log;
    fp.log_fn = [&](const std::string& line) { log += line; };
    fp.mode = sf::Mode::native;

    std::int64_t locals[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    alignas(16) std::uint64_t stack[4] = {0, 0, 0, 0};
    auto exec = [&](std::uint32_t word, std::vector<std::uint64_t> ops) {
        std::vector<std::uint64_t> stmt(1 + ops.size() + 1, 0);
        stmt[0] = word | (static_cast<std::uint64_t>(ops.size()) << 32);
        for (std::size_t i = 0; i < ops.size(); ++i) stmt[1 + i] = ops[i];
        CpuState st{};
        stack[1] = 0x140001234ULL;
        st.gpr[4] = va(&stack[1]);
        st.gpr[1] = va(stmt.data());
        st.gpr[2] = va(locals);
        const int before = g_orig.calls;
        fp.execute(&st);
        return Out{st.rip == 0x140001234ULL && st.gpr[4] == va(&stack[2]), st.gpr[0], g_orig.calls - before};
    };
    auto res = [&](std::uint32_t word, std::vector<std::uint64_t> ops) {
        const Out o = exec(word, std::move(ops));
        return o.returned && o.orig == 0 ? static_cast<int>(o.rax) : -1;
    };
    auto to_game = [&](std::uint32_t word, std::vector<std::uint64_t> ops) { return exec(word, std::move(ops)).orig == 1; };
    const std::uint64_t reg6 = fp.layout.registers() + 8 * 6;
    const auto neg = [](std::int64_t v) { return static_cast<std::uint64_t>(v); };

    // gt / is_between: 64-bit signed compares; is_between is low <= x < high.
    expect(res(32, {5, 4}) == 1 && res(32, {4, 4}) == 0 && res(32, {neg(-1), 0}) == 0 && res(32, {0, neg(-1)}) == 1 &&
               res(33, {1, 1, 6}) == 1 && res(33, {5, 1, 6}) == 1 && res(33, {6, 1, 6}) == 0 && res(33, {0, 1, 6}) == 0 &&
               res(33, {neg(-2), neg(-3), 0}) == 1,
           "script fast: gt and is_between (low <= x < high)");

    // party_is_active: invalid parties are false (no error); flags 0x1080100 make it false.
    put32(pa5 + 0x158, 0x2);
    const int active = res(132, {5});
    put32(pa5 + 0x158, 0x100);
    const int inactive = res(132, {5});
    put32(pa5 + 0x158, 0);
    put64(g + 0x30, 0);
    const bool no_game = to_game(132, {5});
    put64(g + 0x30, gm);
    expect(active == 1 && inactive == 0 && res(132, {6}) == 0 && res(132, {neg(-1)}) == 0 && res(132, {10}) == 0 && no_game,
           "script fast: party_is_active reads the party flags, false for invalid parties, no game to the game");

    // troop_has_item_equipped: the 10 equipment item ids, compared with the operand's low half.
    expect(res(151, {1, 42}) == 1 && res(151, {1, 43}) == 0 && res(151, {1, (1ULL << 32) | 42}) == 1 && res(151, {0, 42}) == 0 &&
               to_game(151, {2, 42}) && to_game(151, {neg(-1), 42}),
           "script fast: troop_has_item_equipped scans the equipment; bad troops go to the game");

    // faction_set_slot: writes inside the vector; bad factions, slots outside 0..0x100000 or past
    // the vector's end (the game grows it) go to the game.
    const Out set = exec(502, {1, 5, neg(-123)});
    expect(set.returned && set.orig == 0 && set.rax == 1 && faction_slots[5] == -123 && to_game(502, {1, 8, 1}) &&
               to_game(502, {1, 0x100000, 1}) && to_game(502, {1, neg(-1), 1}) && to_game(502, {3, 2, 1}) && faction_slots[2] == 66,
           "script fast: faction_set_slot writes the slot; growth, bad slots and factions go to the game");

    // faction_get_slot.
    Out o = exec(522, {kReg | 6, 1, 2});
    const bool got = o.orig == 0 && o.rax == 1 && get64(reg6) == 66;
    o = exec(522, {kLocal | 3, 1, 7});
    const bool got_zero = o.orig == 0 && locals[3] == 0;
    expect(got && got_zero && to_game(522, {kReg | 6, 3, 2}) && to_game(522, {kReg | 6, 1, 0x100000}) &&
               to_game(522, {kGlobal | 3, 1, 2}),
           "script fast: faction_get_slot; bad factions, slots and global destinations go to the game");

    // troop_slot_eq / faction_slot_eq: a slot outside 0..0x100000 is false, past the vector 0.
    expect(res(540, {1, 2, 77}) == 1 && res(540, {1, 2, 76}) == 0 && res(540, {1, 0x100000, 0}) == 0 && res(540, {1, 999, 0}) == 1 &&
               to_game(540, {2, 2, 77}) && res(542, {1, 2, 66}) == 1 && res(542, {1, 2, 65}) == 0 &&
               res(542, {1, neg(-1), 0}) == 0 && res(542, {1, 999, 0}) == 1 && to_game(542, {3, 2, 66}),
           "script fast: troop_slot_eq and faction_slot_eq; bad troops and factions go to the game");

    // troop_get_type, store_troop_faction, party_get_template_id: sign-extended ints.
    o = exec(1506, {kReg | 6, 1});
    const bool type = o.orig == 0 && get64(reg6) == -3;
    o = exec(2173, {kLocal | 4, 1});
    const bool fac = o.orig == 0 && locals[4] == 4;
    o = exec(1609, {kLocal | 5, 5});
    const bool tmpl = o.orig == 0 && locals[5] == 12;
    expect(type && fac && tmpl && to_game(1506, {kReg | 6, 2}) && to_game(1506, {kGlobal | 3, 1}) && to_game(2173, {kReg | 6, 2}) &&
               to_game(2173, {kGlobal | 3, 1}) && to_game(1609, {kReg | 6, 6}) && to_game(1609, {kGlobal | 3, 5}),
           "script fast: troop_get_type, store_troop_faction, party_get_template_id; bad ids and globals go to the game");

    // val_add (64-bit wrapping) and assign; a global destination goes to the game.
    locals[3] = 40;
    o = exec(2105, {kLocal | 3, 2});
    const bool added = o.orig == 0 && locals[3] == 42;
    put64(reg6, static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()));
    o = exec(2105, {kReg | 6, 1});
    const bool wrapped = o.orig == 0 && get64(reg6) == std::numeric_limits<std::int64_t>::min();
    o = exec(2133, {kReg | 6, neg(-7)});
    const bool assigned = o.orig == 0 && get64(reg6) == -7;
    o = exec(2133, {kLocal | 4, kGlobal | 1});
    const bool assigned_global = o.orig == 0 && locals[4] == 20;
    expect(added && wrapped && assigned && assigned_global && to_game(2105, {kGlobal | 3, 1}) && to_game(2133, {kGlobal | 3, 1}) &&
               gvars[1] == 20,
           "script fast: val_add wraps, assign copies; global destinations outside the vector go to the game");
    o = exec(2133, {kGlobal | 2, 31});
    const bool global_set = o.orig == 0 && gvars[2] == 31;
    o = exec(2105, {kGlobal | 2, neg(-1)});
    expect(global_set && o.orig == 0 && gvars[2] == 30, "script fast: a global variable inside the vector is written");

    // troop_set_slot / party_set_slot: like faction_set_slot.
    const Out tset = exec(500, {1, 6, 5});
    const Out pset = exec(501, {5, 1, neg(-9)});
    expect(tset.orig == 0 && tset.rax == 1 && troop_slots[6] == 5 && pset.orig == 0 && party_slots[1] == -9 &&
               to_game(500, {1, 8, 1}) && to_game(500, {1, 0x100000, 1}) && to_game(500, {2, 1, 1}) && to_game(501, {5, 8, 1}) &&
               to_game(501, {5, neg(-1), 1}) && to_game(501, {6, 1, 1}),
           "script fast: troop/party_set_slot write the slot; growth, bad slots, troops and parties go to the game");

    // item_get_slot, item_slot_eq, quest_slot_eq.
    o = exec(527, {kReg | 6, 1, 3});
    const bool item_slot = o.orig == 0 && get64(reg6) == 88;
    expect(item_slot && to_game(527, {kReg | 6, 2, 3}) && to_game(527, {kReg | 6, neg(-1), 3}) && to_game(527, {kReg | 6, 1, 0x100000}) &&
               to_game(527, {kGlobal | 3, 1, 3}) && res(547, {1, 3, 88}) == 1 && res(547, {1, 3, 87}) == 0 &&
               res(547, {1, 0x100000, 0}) == 0 && res(547, {1, 999, 0}) == 1 && to_game(547, {2, 3, 88}) &&
               res(546, {1, 4, 99}) == 1 && res(546, {1, 4, 98}) == 0 && res(546, {1, neg(-1), 0}) == 0 &&
               to_game(546, {2, 4, 99}) && to_game(546, {neg(-1), 4, 99}),
           "script fast: item_get_slot, item_slot_eq, quest_slot_eq; bad item kinds, quests and slots go to the game");

    // The arithmetic: val_ forms read the destination; division truncates towards zero, the
    // remainder takes the dividend's sign; a zero divisor and INT64_MIN / -1 go to the game.
    const std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
    auto val = [&](std::uint32_t op, std::int64_t start, std::int64_t operand, std::int64_t& out) {
        locals[6] = start;
        const Out r = exec(op, {kLocal | 6, static_cast<std::uint64_t>(operand)});
        out = locals[6];
        return r.orig == 0 && r.rax == 1;
    };
    auto store = [&](std::uint32_t op, std::int64_t a, std::int64_t b, std::int64_t& out) {
        const Out r = exec(op, {kLocal | 6, static_cast<std::uint64_t>(a), static_cast<std::uint64_t>(b)});
        out = locals[6];
        return r.orig == 0 && r.rax == 1;
    };
    std::int64_t r1 = 0, r2 = 0, r3 = 0, r4 = 0, r5 = 0, r6 = 0, r7 = 0, r8 = 0, r9 = 0, r10 = 0;
    const bool vals = val(2106, 10, 3, r1) && r1 == 7 && val(2107, -4, 6, r2) && r2 == -24 && val(2108, -7, 2, r3) && r3 == -3 &&
                      val(2109, -7, 2, r4) && r4 == -1 && val(2106, kMin, 1, r5) && r5 == std::numeric_limits<std::int64_t>::max();
    const bool stores = store(2120, 5, 6, r6) && r6 == 11 && store(2121, 5, 6, r7) && r7 == -1 && store(2122, -5, 6, r8) && r8 == -30 &&
                        store(2123, 7, -2, r9) && r9 == -3 && store(2119, 7, -2, r10) && r10 == 1;
    expect(vals && stores, "script fast: val_sub/mul/div/mod and store_add/sub/mul/div/mod");
    locals[6] = kMin;
    const bool min_div = to_game(2108, {kLocal | 6, neg(-1)});
    expect(to_game(2108, {kLocal | 6, 0}) && to_game(2109, {kLocal | 6, 0}) && to_game(2123, {kLocal | 6, 1, 0}) &&
               to_game(2119, {kLocal | 6, 1, 0}) && to_game(2123, {kLocal | 6, static_cast<std::uint64_t>(kMin), neg(-1)}) &&
               to_game(2119, {kLocal | 6, static_cast<std::uint64_t>(kMin), neg(-1)}) && min_div &&
               to_game(2106, {kGlobal | 3, 1}) && to_game(2120, {kGlobal | 3, 1, 2}) && gvars[1] == 20,
           "script fast: zero divisors, INT64_MIN / -1 and global destinations go to the game");

    // 1.1.5.8's larger mbAgent: agent 3 found at the 0x9640 stride.
    {
        std::vector<std::uint64_t> mission(0x100 / 8, 0);
        std::vector<std::uint8_t> agents(4U * 0x9640U, 0);
        const std::uint64_t chunks[1] = {va(agents.data())};
        const std::uint64_t m = va(mission.data());
        put32(m + 0xC, 4);
        put64(m + 0x28, va(chunks));
        put64(g + 0x38, m);
        const std::uint64_t a3 = va(agents.data()) + 3U * 0x9640U;
        put32(a3 + 8, 1);
        put32(a3 + 0x30, 1);
        fp.layout.agent_size = 0x9640U;
        const int alive_1158 = res(1702, {3});
        fp.layout.agent_size = 0x9620U;
        const bool free_1156 = to_game(1702, {3});  // at the old stride agent 3 is a free slot
        put64(g + 0x38, 0);
        expect(alive_1158 == 1 && free_1156, "script fast: agents are found at the build's mbAgent size");
    }

    // Battle & map trigger burst operations: team_set_slot, team_get_slot, troop_is_hero,
    // agent_get_item_slot, agent_ai_get_cached_enemy, item_get_{head,body,leg}_armor.
    put64(g + 0x38, mis);
    const Out tm_set = exec(509, {2, 4, neg(-55)});
    expect(tm_set.returned && tm_set.orig == 0 && tm_set.rax == 1 && team_slots[4] == -55 &&
               to_game(509, {2, 8, 1}) && to_game(509, {8, 0, 1}) && to_game(509, {neg(-1), 0, 1}),
           "script fast: team_set_slot writes inside vector; bad team or out-of-bounds slot goes to the game");
    expect(res(529, {kReg | 6, 2, 1}) == 1 && get64(reg6) == 321 &&
               res(529, {kReg | 6, 2, 99}) == 1 && get64(reg6) == 0 &&
               to_game(529, {kReg | 6, 8, 0}) && to_game(529, {kReg | 6, 2, neg(-1)}),
           "script fast: team_get_slot reads slot (0 past end); out-of-range goes to the game");
    expect(res(1507, {1}) == 1 && res(1507, {0}) == 0 && to_game(1507, {2}) && to_game(1507, {neg(-1)}),
           "script fast: troop_is_hero checks mbTroop flag bit 4; bad troop goes to the game");
    expect(res(1804, {kReg | 6, 1, 3}) == 1 && get64(reg6) == 777 &&
               to_game(1804, {kReg | 6, 1, 8}) && to_game(1804, {kReg | 6, 2, 0}),
           "script fast: agent_get_item_slot reads equipment slot 0..7; bad agent or slot goes to the game");
    expect(res(2671, {kReg | 6, 1, 0}) == 1 && get64(reg6) == 3 &&
               res(2671, {kReg | 6, 1, 1}) == 1 && get64(reg6) == -1 &&
               to_game(2671, {kReg | 6, 1, 2}) && to_game(2671, {kReg | 6, 2, 0}),
           "script fast: agent_ai_get_cached_enemy returns valid enemy id or -1; bad agent/index goes to the game");
    expect(res(2703, {kReg | 6, 1}) == 1 && get64(reg6) == 45 &&
               res(2704, {kReg | 6, 1}) == 1 && get64(reg6) == 58 &&
               res(2705, {kReg | 6, 1}) == 1 && get64(reg6) == 22 &&
               to_game(2703, {kReg | 6, 2}) && to_game(2704, {kReg | 6, neg(-1)}) && to_game(2705, {kReg | 6, 2}),
           "script fast: item_get_{head,body,leg}_armor read item armor fields; bad item goes to the game");

    // Shadow: every new operation agrees with a game that does the same, then one that differs
    // is switched off for the rest of the run.
    struct Case {
        std::uint32_t op;
        std::vector<std::uint64_t> ops;
        std::uint64_t rax;
        std::uint64_t dest_va;
        std::int64_t value;
        bool add;
    };
    locals[3] = 40;
    locals[7] = 0;  // val_sub: -5, val_mul: -15, val_div: -5, val_mod: -2
    const std::vector<Case> cases = {
        {32, {5, 4}, 1, 0, 0, false},
        {33, {5, 1, 6}, 1, 0, 0, false},
        {132, {5}, 1, 0, 0, false},
        {151, {1, 42}, 1, 0, 0, false},
        {502, {1, 6, 9}, 1, va(&faction_slots[6]), 9, false},
        {522, {kReg | 6, 1, 2}, 1, reg6, 66, false},
        {540, {1, 2, 77}, 1, 0, 0, false},
        {542, {1, 2, 66}, 1, 0, 0, false},
        {1506, {kReg | 6, 1}, 1, reg6, -3, false},
        {1609, {kLocal | 5, 5}, 1, va(&locals[5]), 12, false},
        {2105, {kLocal | 3, 2}, 1, va(&locals[3]), 2, true},
        {2133, {kLocal | 4, 31}, 1, va(&locals[4]), 31, false},
        {2173, {kLocal | 4, 1}, 1, va(&locals[4]), 4, false},
        {500, {1, 7, 3}, 1, va(&troop_slots[7]), 3, false},
        {501, {5, 2, 4}, 1, va(&party_slots[2]), 4, false},
        {527, {kReg | 6, 1, 3}, 1, reg6, 88, false},
        {546, {1, 4, 99}, 1, 0, 0, false},
        {547, {1, 3, 88}, 1, 0, 0, false},
        {2106, {kLocal | 7, 5}, 1, va(&locals[7]), -5, true},
        {2107, {kLocal | 7, 3}, 1, va(&locals[7]), -15, false},
        {2108, {kLocal | 7, 3}, 1, va(&locals[7]), -5, false},
        {2109, {kLocal | 7, 3}, 1, va(&locals[7]), -2, false},
        {2119, {kLocal | 7, 7, 4}, 1, va(&locals[7]), 3, false},
        {2120, {kLocal | 7, 7, 4}, 1, va(&locals[7]), 11, false},
        {2121, {kLocal | 7, 7, 4}, 1, va(&locals[7]), 3, false},
        {2122, {kLocal | 7, 7, 4}, 1, va(&locals[7]), 28, false},
        {2123, {kLocal | 7, 7, 4}, 1, va(&locals[7]), 1, false},
        {509, {2, 5, 19}, 1, va(&team_slots[5]), 19, false},
        {529, {kReg | 6, 2, 1}, 1, reg6, 321, false},
        {1507, {1}, 1, 0, 0, false},
        {1804, {kReg | 6, 1, 3}, 1, reg6, 777, false},
        {2671, {kReg | 6, 1, 0}, 1, reg6, 3, false},
        {2703, {kReg | 6, 1}, 1, reg6, 45, false},
        {2704, {kReg | 6, 1}, 1, reg6, 58, false},
        {2705, {kReg | 6, 1}, 1, reg6, 22, false},
    };
    // The operations of 2026-12-22 (each also compared with v1.1.5.6's own code under an emulator):
    // items of troop 1's equipment slot 6 (kind 1, 5 of 30 used, modifier 9), party 5's stack 1.
    std::vector<std::uint8_t> stacks(2U * 0x1CU, 0);
    const std::uint64_t slot6 = t1 + 0x9B8 + 8 * 6;
    put64(slot6, 1ULL | (5ULL << 32) | (9ULL << 56));
    put32(i1 + 0x6C0, 5);
    put32(i1 + 0x704, 30);
    put64(pa5 + 0x160, va(stacks.data()));
    put32(pa5 + 0x178, 2);
    put32(va(stacks.data()) + 0x1C, 12);
    put32(va(stacks.data()) + 0x1C + 4, 34);
    put32(va(stacks.data()) + 0x1C + 0x10, 56);
    put32(t1 + 0x128, 0x10 | (1 << 24));
    put32(t1 + 0x140 + 4 * 2, 17);
    put32(ag1 + 0x2C8, 68);
    const float hp = 45.9f, hp_max = 61.0f;
    std::memcpy(agents.data() + 1U * 0x9620U + 0x92E8U, &hp, 4);
    std::memcpy(agents.data() + 1U * 0x9620U + 0x92E4U, &hp_max, 4);
    const std::vector<Case> newer = {
        {1537, {kReg | 6, 1, 6}, 1, reg6, 25, false},
        {1542, {kReg | 6, 1, 6}, 1, reg6, 9, false},
        {1543, {1, 7, 1}, 1, slot6 + 8, 1, false},
        {1540, {kReg | 6, 0}, 1, reg6, 100, false},
        {1650, {kReg | 6, 5}, 1, reg6, 2, false},
        {1652, {kReg | 6, 5, 1}, 1, reg6, 34, false},
        {1653, {kReg | 6, 5, 1}, 1, reg6, 12, false},
        {1654, {kReg | 6, 5, 1}, 1, reg6, 56, false},
        {154, {1}, 1, 0, 0, false},
        {153, {1}, 0, 0, 0, false},
        {526, {kReg | 6, 1, 4}, 1, reg6, 99, false},
        {507, {1, 5, 14}, 1, va(&item_slots[5]), 14, false},
        {567, {1, 3, 88}, 1, 0, 0, false},
        {566, {1, 4, 100}, 0, 0, 0, false},
        {1712, {2}, 0, 0, 0, false},
        {1718, {kReg | 6, 1}, 1, reg6, 68, false},
        {1570, {kReg | 6, 1}, 1, reg6, 5, false},
        {1720, {kReg | 6, 1, 0}, 1, reg6, 75, false},
        {1720, {kReg | 6, 1, 1}, 1, reg6, 45, false},
        {2172, {kReg | 6, 1, 2}, 1, reg6, 17, false},
        {2110, {kLocal | 7, 3}, 1, va(&locals[7]), 3, false},
        {2111, {kLocal | 7, 9}, 1, va(&locals[7]), 9, false},
        {2112, {kLocal | 7, 1, 5}, 1, va(&locals[7]), 4, false},
    };
    {
        const std::int64_t local7 = locals[7];
        fp.mode = sf::Mode::shadow;
        const std::uint64_t differed = fp.shadow_differed();
        const std::uint64_t checked = fp.shadow_checked();
        for (const Case& c : newer) {
            locals[7] = 7;
            g_orig = OrigStub{g_orig.calls, c.rax, c.dest_va, c.value, false};
            exec(c.op, c.ops);
        }
        expect(fp.shadow_checked() - checked == newer.size() && fp.shadow_differed() == differed,
               "script fast: inventory, party stack, slot and agent operations give the expected answers");
        // agent_is_ally: agent 1 against the player's agent 3 (teams 0 and 2).
        put32(mis + 0xC0, 3);
        put32(ag1 + 0xC, 1);
        put32(ag3 + 0xC, 3);
        put32(ag1 + 0x9F8, 0);
        put32(ag3 + 0x9F8, 2);
        const auto get32 = [](std::uint64_t p) {
            std::uint32_t v = 0;
            std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p)), 4);
            return v;
        };
        const auto ally = [&](std::uint64_t want) {
            const std::uint64_t d = fp.shadow_differed(), n = fp.shadow_checked();
            g_orig = OrigStub{g_orig.calls, want, 0, 0, false};
            exec(1706, {1});
            return fp.shadow_checked() == n + 1 && fp.shadow_differed() == d;
        };
        const std::uint64_t team_cell = mis + 0x98DC + 4ULL * (2U * 16U + 0U);
        const std::uint32_t cell_before = get32(team_cell);
        put32(team_cell, 1);
        const bool by_team = ally(1);
        put32(team_cell, static_cast<std::uint32_t>(-1));
        const bool by_team_enemy = ally(0);
        const std::int32_t own_ids[1] = {1}, own_rel[1] = {1};
        put32(ag3 + 0x170, 1);
        put64(ag3 + 0x178, va(own_ids));
        put64(ag3 + 0x180, va(own_ids + 1));
        put64(ag3 + 0x190, va(own_rel));
        const bool by_own_list = ally(1);
        put32(ag3 + 0x170, 0);
        put32(team_cell, 1);
        put32(ag1 + 0x9F8, 8);
        const bool no_team = ally(0);
        put32(ag1 + 0x9F8, 0);
        put32(ag1 + 0x28, 1);  // a horse without a rider is on no team
        put32(ag1 + 0x114, static_cast<std::uint32_t>(-1));
        const bool riderless = ally(0);
        put32(ag1 + 0x114, 3);  // ridden by agent 3: team 2 against team 2
        const std::uint32_t alive_before = get32(ag3 + 0x30);
        put32(ag3 + 0x30, 1);
        const std::uint64_t own_cell = mis + 0x98DC + 4ULL * (2U * 16U + 2U);
        const std::uint32_t own_before = get32(own_cell);
        put32(own_cell, 1);
        const bool ridden = ally(1);
        put32(own_cell, own_before);
        put32(ag3 + 0x30, alive_before);
        put32(ag1 + 0x28, 0);
        put32(mis + 0xC0, static_cast<std::uint32_t>(-1));
        const std::uint64_t checked_before = fp.shadow_checked();
        const bool no_player = exec(1706, {1}).orig == 1 && fp.shadow_checked() == checked_before;
        put32(team_cell, cell_before);
        expect(by_team && by_team_enemy && by_own_list && no_team && riderless && ridden && no_player,
               "script fast: agent_is_ally by team, own list and rider; no player agent goes to the game");
        fp.mode = sf::Mode::native;
        locals[7] = local7;
        g_orig = OrigStub{};
        expect(to_game(1543, {1, 6, 9}) && to_game(1544, {1, 6, 3}) && to_game(1652, {kReg | 6, 5, 2}) && to_game(1726, {kReg | 6, 1, 2}),
               "script fast: bad item kinds, used-up items and bad stacks go to the game");
    }

    // Trial operations: the game answers until 256 telling matches of that kind of access, then this
    // code does; one difference switches the operation off. Troop 1 is a hero, troop 0 is not.
    {
        const std::uint64_t t0 = va(troops.data());
        put32(t1 + 0x9B8 + 8 * 3, 501);         // hero, equipment slot 3
        put32(t1 + 0x1A0 + 8 * 29, 502);        // hero, slot 39 (bag 29)
        put32(t0 + 0x1A0 + 8 * 89, 503);        // regular, slot 99 (bag 89)
        put32(t0 + 0x9B8 + 8 * 4, -1);          // an empty slot
        put32(t1 + 0x198, 31);                  // level
        const auto trial = [&](std::uint32_t op, std::vector<std::uint64_t> ops, std::int64_t want, int n) {
            int game = 0;
            g_orig = OrigStub{0, 1, reg6, want, false};
            for (int i = 0; i < n; ++i) {
                put64(reg6, 0);
                const Out o = exec(op, ops);
                game += o.orig;
                if (o.rax != 1 || get64(reg6) != want) return -1;
            }
            return game;
        };
        expect(trial(1541, {kReg | 6, 0, 4}, -1, 400) == 400, "script fast: empty slots never end a trial");
        // The first empty slot counted once (unlike the 0 before it): 255 more.
        expect(trial(1541, {kReg | 6, 1, 3}, 501, 300) == 255 && trial(1541, {kReg | 6, 0, 4}, -1, 5) == 0 &&
                   trial(1541, {kReg | 6, 1, 39}, 502, 300) == 256 && trial(1541, {kReg | 6, 0, 99}, 503, 300) == 256 &&
                   trial(2171, {kReg | 6, 1}, 31, 300) == 256 &&
                   log.find("op1541 troop_get_inventory_slot passed its trial (access 2)") != std::string::npos,
               "script fast: troop_get_inventory_slot and store_character_level pass their trial per kind of access");
        g_orig = OrigStub{};
        expect(to_game(1541, {kReg | 6, 1, 40}) && to_game(1541, {kReg | 6, 0, 100}) && to_game(1541, {kReg | 6, 0, neg(-1)}) &&
                   to_game(1541, {kReg | 6, 2, 0}) && to_game(1541, {kGlobal | 3, 1, 3}) && to_game(2171, {kReg | 6, 2}),
               "script fast: a hero's skill-dependent slots, bad slots, bad troops and global destinations go to the game");
        sf::ScriptFastPath fresh;
        fresh.layout = fp.layout;
        fresh.orig = orig_fn;
        fresh.mode = sf::Mode::native;
        std::uint64_t stmt[4] = {1541ULL | (3ULL << 32), kReg | 6, 1, 3};
        const auto run_fresh = [&](std::int64_t game_value) {
            g_orig = OrigStub{0, 1, reg6, game_value, false};
            CpuState st{};
            stack[1] = 0x140001234ULL;
            st.gpr[4] = va(&stack[1]);
            st.gpr[1] = va(stmt);
            st.gpr[2] = va(locals);
            fresh.execute(&st);
            return g_orig.calls == 1 && get64(reg6) == game_value;
        };
        bool stands = run_fresh(777);
        for (int i = 0; i < 300; ++i) stands = stands && run_fresh(501);
        expect(stands && fresh.is_off_for_test(1541), "script fast: a trial difference keeps the game's value and turns the operation off");
        g_orig = OrigStub{};
    }

    const std::uint64_t checked0 = fp.shadow_checked();
    fp.mode = sf::Mode::shadow;
    bool all_same = true;
    for (const Case& c : cases) {
        g_orig = OrigStub{g_orig.calls, c.rax, c.dest_va, c.value, c.add};
        const Out s = exec(c.op, c.ops);
        all_same = all_same && s.returned && s.orig == 1 && s.rax == c.rax;
    }
    expect(all_same && fp.shadow_checked() - checked0 == cases.size() && fp.shadow_differed() == 0 && locals[3] == 42 && faction_slots[6] == 9,
           "script fast: shadow mode agrees with the game on every new operation (val_add's destination unpoisoned)");

    locals[7] = 100;  // the val_ forms must differ from the stub's fixed values
    bool all_differ = true;
    for (const Case& c : cases) {
        // A different result for conditions, a different value for writes.
        g_orig = OrigStub{g_orig.calls, c.dest_va != 0 ? c.rax : 1U - c.rax, c.dest_va, c.value + 1000, false};
        const std::uint64_t before = fp.shadow_differed();
        const Out s = exec(c.op, c.ops);
        all_differ = all_differ && s.orig == 1 && s.rax == g_orig.rax && fp.shadow_differed() == before + 1;
    }
    g_orig.dest_va = 0;
    fp.mode = sf::Mode::native;
    bool all_off = true;
    for (const Case& c : cases) all_off = all_off && exec(c.op, c.ops).orig == 1;
    expect(all_differ && all_off && log.find("op2105 val_add differs") != std::string::npos,
           "script fast: a differing new operation is logged and left to the game from then on");
}

}  // namespace

// Called by recomp_test.cpp's suite; returns the failures.
int wse_run_script_fast_tests() {
    run_all();
    return g_failures;
}
