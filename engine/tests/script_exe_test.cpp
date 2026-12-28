// The script fast path (script_fast_path.h) against the exe's own mbStatement::execute, for every
// build found (WSE_WARBAND_ROOT, WSE_WARBAND_ROOT_1158, WSE_WARBAND_ROOT_1159), on x86-64 Linux: a
// small synthetic game, laid out as that build has it, and random operands. Whatever the fast path
// says it handles, the original x86 code runs too, from the same state: the result, the skip flag, the
// registers, the positions and all of the game's memory must agree. Operations a build runs with its
// own fast version are compared as well, since the code here is the same for every build.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "wse/recomp/pe_image.h"
#include "wse/recomp/script_fast_path.h"
#if defined(__x86_64__) && defined(__linux__)
#include <sys/mman.h>
#endif

namespace {

using namespace wse::recomp;
namespace sf = wse::recomp::script_fast;
using u64 = std::uint64_t;

int g_failures = 0;
void expect(bool ok, const std::string& what) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL  %s\n", what.c_str());
}

#if defined(__x86_64__) && defined(__linux__)

std::mt19937 rng(1159);
int pick(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }
float real(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); }

template <typename T>
void put(u64 va, T v) { std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(va)), &v, sizeof v); }

alignas(64) std::uint8_t arena[2U << 20];
std::size_t used = 0;
u64 make(std::size_t n) {
    const u64 at = reinterpret_cast<std::uintptr_t>(arena + used);
    used += (n + 63) & ~std::size_t{63};
    if (used > sizeof arena) std::abort();
    return at;
}
void put_slots(u64 at) {  // a std::vector of 8 script values
    const u64 data = make(64);
    for (unsigned i = 0; i < 8; ++i) put<std::int64_t>(data + 8 * i, pick(-3, 6));
    put(at, data);
    put(at + 8, data + 64);
    put(at + 16, data + 64);
}

constexpr int kTroops = 4, kFactions = 3, kItems = 5, kQuests = 3, kParties = 4, kAgents = 6;

// A new game: every field an operation reads is random, the rest is zero, so a read from another place shows.
void make_game(const sf::Layout& l) {
    std::memset(arena, 0, used);
    used = 0;
    const u64 g = make(0x14100), hv = g + 0x4F8;
    put(l.game, g);
    put(l.skip_statement, std::int32_t{0});
    put(l.script_error, std::uint8_t{0});
    put(l.basic_game + 0x1F8, pick(0, 3) == 0 ? 100 : pick(1, 1000));
    const u64 globals = make(64);
    for (unsigned i = 0; i < 8; ++i) put<std::int64_t>(globals + 8 * i, pick(-5, 9));
    put(l.globals_vec(), globals);
    put(l.globals_vec() + 8, globals + 64);
    for (unsigned i = 0; i < 128; ++i) {
        put<std::int64_t>(l.registers() + 8 * i, pick(-5, 9));
        for (unsigned k = 0; k < 16; ++k) put(l.positions() + 64 * i + 4 * k, real(-50, 50));
    }
    for (unsigned i = 0; i < 3; ++i) put<std::int64_t>(l.basic_game + 0x170 + 8 * i, pick(-99, 99));

    const u64 items = make(kItems * l.item_kind_size);
    put(l.item_kinds, items);
    put(l.num_item_kinds, std::int32_t{kItems});
    for (unsigned i = 0; i < kItems; ++i) {
        const u64 it = items + i * l.item_kind_size;
        put_slots(it + 0x120);
        put(it + 0x6C0, static_cast<std::uint32_t>(pick(0, 25)) | (pick(0, 1) != 0 ? 1U << 29 : 0U));
        for (const unsigned f : {0x6F0U, 0x6F4U, 0x6F8U, 0x704U}) put(it + f, pick(0, 90));
        put(it + 0x6FC, real(0, 30));
    }
    const auto item = [&](u64 at) {
        put(at, pick(-1, kItems - 1));
        put(at + 4, static_cast<std::uint8_t>(pick(0, 1) != 0 ? pick(0, 60) : 0));
        put(at + 7, static_cast<std::uint8_t>(pick(0, 0x2A)));
    };
    const u64 troops = make(kTroops * 0xA28);
    put(g + 0x13E30 + l.game_shift, troops);
    put(g + 0x13E38 + l.game_shift, std::int32_t{kTroops});
    for (unsigned i = 0; i < kTroops; ++i) {
        const u64 t = troops + 0xA28U * i;
        put(t + 0x128, static_cast<std::uint32_t>(rng()));
        put(t + 0x134, pick(0, kFactions - 1));
        for (unsigned k = 0; k < 4; ++k) put(t + 0x140 + 4 * k, pick(0, 40));
        for (unsigned k = 0; k < 7; ++k) put(t + 0x168 + 4 * k, real(0, 500));
        put(t + 0x198, pick(1, 60));
        for (unsigned k = 0; k < 90; ++k) item(t + 0x1A0 + 8 * k);
        for (unsigned k = 0; k < 10; ++k) item(t + 0x9B8 + 8 * k);
        put_slots(t + 0xA08);
        put(t + 0xA20, pick(0, 9));
    }
    const u64 factions = make(kFactions * 0x5C0);
    put(g + 0x13E70 + l.game_shift, factions);
    put(g + 0x13E78 + l.game_shift, std::int32_t{kFactions});
    for (unsigned i = 0; i < kFactions; ++i) {
        const u64 f = factions + 0x5C0U * i, relations = make(16);
        for (unsigned k = 0; k < kFactions; ++k) put(relations + 4 * k, real(-1, 1));
        put(f + 0xA0, relations);
        put(f + 0xA8, relations + 4 * kFactions);
        put(f + 0xB0, relations + 4 * kFactions);
        put_slots(f + 0xE0);
    }
    const u64 quests = make(kQuests * 0x6B8);
    put(g + 0x13E90 + l.game_shift, quests);
    put(g + 0x13E98 + l.game_shift, std::int32_t{kQuests});
    for (unsigned i = 0; i < kQuests; ++i) put_slots(quests + 0x6B8U * i + 0x6A0);

    const u64 parties = make(kParties * 0x5810), party_chunks = make(8);
    put(party_chunks, parties);
    for (unsigned i = 0; i < 0x2717; ++i) put(hv + 8 * i, std::int32_t{-1});
    put(hv + 0x138D8, party_chunks);
    put(hv + 0x138E0, party_chunks + 8);
    put(hv + 0x138BC, std::int32_t{kParties});
    put(hv + 0x138F0, std::int32_t{kParties + 1});
    for (unsigned i = 0; i < kParties; ++i) {  // party i in place kParties - 1 - i
        const u64 p = parties + 0x5810U * (kParties - 1 - i);
        put(hv + 8 * i, static_cast<std::int32_t>(i));
        put(hv + 8 * i + 4, static_cast<std::int32_t>(kParties - 1 - i));
        put(p + 8, i == 3 && pick(0, 1) != 0 ? 0 : 1);
        for (unsigned k = 0; k < 4; ++k) put(p + 0xA8 + 4 * k, real(-90, 90));
        put(p + 0x11C, pick(0, kFactions - 1));
        put(p + 0x134, pick(0, 50));
        put(p + 0x158, pick(0, 1) != 0 ? 0U : static_cast<std::uint32_t>(rng()));
        const int n = pick(0, 5);
        const u64 stacks = make(6 * 0x1C);
        for (int k = 0; k < n; ++k) {
            const u64 st = stacks + 0x1CU * static_cast<unsigned>(k);
            put(st, pick(1, 99));
            put(st + 4, pick(0, kTroops - 1));
            put(st + 8, static_cast<std::uint8_t>(k > 2 ? 1 : 0));
            put(st + 0x10, pick(0, 20));
        }
        put(p + 0x160, stacks);
        put(p + 0x178, n);
        put(p + 0x1A8, pick(-1, kParties - 1));
        put_slots(p + 0x52D0);
        put(p + 0x5268, pick(0, 15));
    }

    const u64 mission = make(0xB000), agents = make(kAgents * l.agent_size), agent_chunks = make(8);
    put(l.mission, mission);
    put(agent_chunks, agents);
    put(mission + 8, std::int32_t{kAgents});
    put(mission + 0xC, std::int32_t{kAgents});
    put(mission + 0x28, agent_chunks);
    put(mission + 0x30, agent_chunks + 8);
    put(mission + 0xC0, pick(0, 2));
    for (unsigned i = 0; i < 8; ++i) {
        for (unsigned k = 0; k < 8; ++k) put(mission + 0x98DC + 4 * (16 * i + k), pick(-1, 1));
        put_slots(mission + 0x98D8 + 0x40 * i + 0x28);
    }
    for (unsigned i = 0; i < kAgents; ++i) {
        const u64 a = agents + l.agent_size * i;
        put(a + 8, i == 5 ? 0 : 1);
        put(a + 0xC, static_cast<std::int32_t>(i));
        put(a + 0x28, i == 4 ? 1 : 0);  // a horse
        put(a + 0x30, pick(0, 2));
        for (unsigned k = 0; k < 4; ++k) put(a + 0x3C + 4 * k, real(-50, 50));
        put_slots(a + 0xF8);
        put(a + 0x114, i == 4 ? pick(-1, 1) : -1);
        put(a + 0x2A0, pick(0, 2));
        put(a + 0x2C8, pick(0, kTroops - 1));
        put(a + 0x9F8, pick(-1, 7));
        put(a + 0x9FC, pick(0, 9));
        for (unsigned k = 0; k < 8; ++k) item(a + 0xA1C + 8 * k);
        for (unsigned k = 0; k < 2; ++k) put(a + 0xA78 + 4 * k, pick(-1, 3));
        put(a + 0xA88, static_cast<std::uint8_t>(pick(0, 1)));
        for (unsigned k = 0; k < 4; ++k) put(a + 0xA8C + 4 * k, pick(0, 1));
        if (pick(0, 1) != 0) {
            const u64 entity = make(0x320);
            for (unsigned k = 0; k < 16; ++k) put(entity + 0x60 + 4 * k, real(-50, 50));
            put(a + 0xAB0, entity);
        }
        put(a + 0x9028, 3);
        for (unsigned k = 0; k < 3; ++k) put(a + 0x8CBC + 0x38 * k, pick(0, kAgents - 1));
        put(a + 0x92E4, real(30, 99));
        put(a + 0x92E8, real(0, 99));
    }
}

int g_script_errors = 0;
__attribute__((ms_abi)) void script_error_stub() { ++g_script_errors; }

int g_to_game = 0;
void to_game(CpuState* s) {
    ++g_to_game;
    win64_return(*s, 0);
}

void run_build(const char* env, int build, u64 script_error_fn, u64 stack_probe_fn) {
    const char* root = std::getenv(env);
    const sf::BuildRef ref = sf::build_ref(build);
    if (root == nullptr) {
        std::printf("SKIP  script_exe: %s (%s is not set)\n", ref.name, env);
        return;
    }
    std::ifstream in(std::string(root) + "/mb_warband_wse2_x64.exe", std::ios::binary);
    const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    PeImage img;
    std::string err;
    if (file.empty() || !parse_pe(file.data(), file.size(), img, &err)) {
        std::printf("SKIP  script_exe: no exe under %s\n", root);
        return;
    }
    const std::size_t size = (img.size_of_image + 0xFFFU) & ~std::size_t{0xFFF};
    void* const base = reinterpret_cast<void*>(static_cast<std::uintptr_t>(img.image_base));
    void* const map = mmap(base, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (map != base || !map_pe_sections(file.data(), file.size(), img, static_cast<std::uint8_t*>(map))) {
        expect(false, "script_exe: the exe maps at its base");
        if (map != MAP_FAILED) munmap(map, size);
        return;
    }
    std::uint32_t entry = 0;
    std::memcpy(&entry, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(ref.jump_table + 4ULL * (2281U - ref.first_opcode))), 4);
    const sf::Handled& probe = sf::kHandled[static_cast<std::size_t>(sf::detail::handled_index(2281))];
    if (img.image_base + entry != probe.handler(build)) {
        expect(false, std::string("script_exe: ") + env + " holds " + ref.name);
        munmap(map, size);
        return;
    }
    // Errors are only counted: mov rax, stub; jmp rax.
    const std::uint8_t mov[2] = {0x48, 0xB8}, jmp[2] = {0xFF, 0xE0};
    put(script_error_fn, mov);
    put(script_error_fn + 2, static_cast<u64>(reinterpret_cast<std::uintptr_t>(&script_error_stub)));
    put(script_error_fn + 10, jmp);
    put(stack_probe_fn, std::uint8_t{0xC3});  // __chkstk reads the TEB; this stack grows by itself
    const sf::Layout& l = ref.layout;
    for (unsigned op = 0; op < 2800; ++op) put(l.op_override_table + 0xA0 + 4 * op, std::int32_t{-2});
    for (unsigned r = 0; r < 4; ++r) for (unsigned c = 0; c < 4; ++c) put(l.identity_rows + 16 * r + 4 * c, r == c ? 1.0F : 0.0F);

    using Execute = bool(__attribute__((ms_abi)) *)(u64 stmt, u64 locals, std::int32_t, bool);
    const auto original = reinterpret_cast<Execute>(static_cast<std::uintptr_t>(ref.execute));
    sf::ScriptFastPath fp;
    fp.layout = l;
    fp.mode = sf::Mode::native;
    fp.orig = &to_game;
    fp.pass_trials_for_test();

    alignas(16) std::uint64_t stmt[6], locals[8], locals_a[8], stack[4];
    const u64 state = l.basic_game + 0x170, state_size = 0x670 + 128 * 64 - 0x170;
    const auto* const live = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(state));
    std::vector<std::uint8_t> before, before_state(state_size), after, after_state(state_size);
    std::map<std::uint32_t, int> compared, wrong;
    for (int world = 0; world < 60; ++world) {
        make_game(l);
        before.assign(arena, arena + used);
        std::memcpy(before_state.data(), live, state_size);
        for (const sf::Handled& h : sf::kHandled) {
            for (int i = 0; i < 40; ++i) {
                const std::uint32_t flags = (pick(0, 4) == 0 ? 0x80000000U : 0U) | (pick(0, 4) == 0 ? 0x40000000U : 0U);
                stmt[0] = (h.opcode | flags) | (std::uint64_t{4} << 32);
                stmt[5] = 0;
                for (int k = 1; k < 5; ++k) {
                    const int kind = pick(0, 9);
                    const u64 tag = kind < 6 ? 0 : kind == 6 ? 1 : kind == 7 ? 2 : 17;
                    // Operand 0 is most often a destination, or an object's number.
                    const u64 with = k == 1 && tag == 0 && pick(0, 1) != 0 ? 1 : tag;
                    const int most = pick(0, 9) == 0 ? 100 : pick(0, 1) != 0 ? 3 : 7;
                    stmt[k] = with != 0 ? (with << 56) | static_cast<unsigned>(pick(0, 7)) : static_cast<u64>(static_cast<std::int64_t>(pick(pick(0, 9) == 0 ? -300 : 0, most)));
                }
                for (u64& v : locals) v = static_cast<u64>(static_cast<std::int64_t>(pick(-3, 9)));
                std::memcpy(locals_a, locals, sizeof locals);
                CpuState s{};
                stack[1] = 0x1234;
                s.gpr[4] = reinterpret_cast<std::uintptr_t>(&stack[1]);
                s.gpr[1] = reinterpret_cast<std::uintptr_t>(stmt);
                s.gpr[2] = reinterpret_cast<std::uintptr_t>(locals);
                g_to_game = 0;
                fp.execute(&s);
                if (g_to_game != 0) continue;  // nothing was changed; the game does it
                const bool ours = (s.gpr[0] & 0xFFU) != 0;
                std::int32_t skip = 0, skip_a = 0;
                const auto take_skip = [&l](std::int32_t& to) {
                    std::memcpy(&to, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(l.skip_statement)), 4);
                    put(l.skip_statement, std::int32_t{0});
                };
                take_skip(skip);
                after.assign(arena, arena + used);
                std::memcpy(after_state.data(), live, state_size);
                std::memcpy(arena, before.data(), used);
                std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(state)), before_state.data(), state_size);
                g_script_errors = 0;
                const bool theirs = original(reinterpret_cast<std::uintptr_t>(stmt), reinterpret_cast<std::uintptr_t>(locals_a), 0, false);
                take_skip(skip_a);
                ++compared[h.opcode];
                const bool same = ours == theirs && skip == skip_a && g_script_errors == 0 && std::memcmp(locals, locals_a, sizeof locals) == 0 &&
                                  std::memcmp(arena, after.data(), used) == 0 && std::memcmp(live, after_state.data(), state_size) == 0;
                if (!same && ++wrong[h.opcode] == 1) {
                    std::printf("      %s %s: result %d %d, skip %d %d, errors %d, operands %llx %llx %llx, value %lld %lld\n", ref.name, h.name, ours, theirs,
                                skip, skip_a, g_script_errors, static_cast<unsigned long long>(stmt[1]), static_cast<unsigned long long>(stmt[2]),
                                static_cast<unsigned long long>(stmt[3]), static_cast<long long>(locals[stmt[1] & 7]), static_cast<long long>(locals_a[stmt[1] & 7]));
                }
                std::memcpy(arena, before.data(), used);
                std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(state)), before_state.data(), state_size);
            }
        }
    }
    int total = 0;
    for (const sf::Handled& h : sf::kHandled) {
        total += compared[h.opcode];
        expect(compared[h.opcode] >= 20, std::string("script_exe ") + ref.name + ": " + h.name + " was compared only " + std::to_string(compared[h.opcode]) + " times");
        expect(wrong[h.opcode] == 0, std::string("script_exe ") + ref.name + ": " + h.name + " differs from the game's own in " + std::to_string(wrong[h.opcode]) + " of " +
                                         std::to_string(compared[h.opcode]));
    }
    std::printf("INFO  script_exe: %s, %d statements compared with the exe's own code\n", ref.name, total);
    munmap(map, size);
}

#endif

}  // namespace

int wse_run_script_exe_tests() {
#if defined(__x86_64__) && defined(__linux__)
    run_build("WSE_WARBAND_ROOT", 0, 0x1401C4E30ULL, 0x14049E2F0ULL);
    run_build("WSE_WARBAND_ROOT_1158", 1, 0x1401CB3B0ULL, 0x1404B1780ULL);
    run_build("WSE_WARBAND_ROOT_1159", 2, 0x1401FC320ULL, 0x1404FBA50ULL);
#else
    std::printf("SKIP  script_exe: the exe comparison runs on x86-64 Linux only\n");
#endif
    return g_failures;
}
