// The native statement-block executor (script_block.h) against the exe's own mbStatementBlock::execute
// x86 bytes, on x86-64 Linux: random script blocks (nested try blocks, else_try chains, range,
// backwards, party and player loops, break_loop / continue_loop, call_script with parameters,
// failing and this_or_next conditions, script errors, Lua-hook and profiling blocks) run by both
// from the same state, compared state by state. mbStatement::execute and the logging functions are
// replaced in the mapped exe by recording stubs; everything else the block calls (startLoop,
// endLoop, canLoop, analyze, parseOperand, returnValue, the party hash vector) is the exe's own.
// Run for every supported build found (WSE_WARBAND_ROOT or the GOG folder: v1.1.5.6;
// WSE_WARBAND_1158_ROOT or the work folder: v1.1.5.8; WSE_WARBAND_1159_ROOT or the work folder: v1.1.5.9).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/pe_image.h"
#include "wse/recomp/runtime.h"
#include "wse/recomp/script_block.h"
#if defined(__x86_64__) && defined(__linux__)
#include <sys/mman.h>
#endif

namespace {

using namespace wse::recomp;
namespace sb = wse::recomp::script_block;

int g_failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::printf("FAIL  %s\n", what);
    }
}

#if defined(__x86_64__) && defined(__linux__)

template <typename T>
T get(std::uint64_t va) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(va)), sizeof(T));
    return v;
}
template <typename T>
void put(std::uint64_t va, T v) {
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(va)), &v, sizeof(T));
}
std::uint64_t va_of(const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); }

// Functions the test stubs or calls that the executor itself does not name, per build.
struct TestVas {
    std::uint64_t analyze, start_profiling, lua_hook, memset_fn, rgl_error, rgl_warning, num_players_limit, mp_data;
};
constexpr TestVas kTestVas[3] = {
    {0x1401F68C0ULL, 0x140351150ULL, 0x14033DE50ULL, 0x14049E430ULL, 0x140330210ULL, 0x14032FDA0ULL, 0x140618458ULL,
     0x14065EFD0ULL},
    {0x1401FD180ULL, 0x14036CEA0ULL, 0x140359BA0ULL, 0x1404B18C0ULL, 0x14034BB40ULL, 0x14034B6D0ULL, 0x1406304D4ULL,
     0x140677270ULL},
    {0x14022D380ULL, 0x1403B7060ULL, 0x1403A3CF0ULL, 0x1404FBB90ULL, 0x140395B80ULL, 0x140395710ULL, 0x140690070ULL,
     0x1406D7FE0ULL},
};

// What the stubs see, the same way in both runs.
struct Rec {
    std::vector<std::uint64_t> log;  // every stub call, flattened
};
Rec g_rec;
sb::Layout g_L{};
std::uint64_t g_given_cs = 0;
std::uint64_t g_top_params = 0;
std::uint8_t g_lua_bool = 1;
std::uint64_t g_lua_ret = 1;

std::uint64_t norm_cs(std::uint64_t cs) { return cs == 0 ? 0 : (cs == g_given_cs ? 1 : 2); }

std::int64_t parse(std::uint64_t st, std::uint64_t locals, int i) {
    const auto raw = get<std::int64_t>(st + 8 + 8ULL * static_cast<unsigned>(i));
    if (raw <= 0) return raw;
    const int tag = static_cast<int>((raw >> 56) & 0x7F);
    const std::int64_t val = raw & 0x00FFFFFFFFFFFFFFLL;
    const auto idx = static_cast<std::int32_t>(val);
    if (tag == 1) return get<std::int64_t>(g_L.registers() + 8 * static_cast<std::int64_t>(idx));
    if (tag == 2) {
        const auto b = get<std::uint64_t>(g_L.globals_vec());
        const auto n = static_cast<std::int32_t>(static_cast<std::int64_t>(get<std::uint64_t>(g_L.globals_vec() + 8) - b) >> 3);
        return idx < 0 || idx >= n ? 0 : get<std::int64_t>(b + 8ULL * static_cast<std::uint32_t>(idx));
    }
    if (tag == 17) return get<std::int64_t>(locals + 8 * static_cast<std::int64_t>(idx));
    return val;
}
std::uint64_t dest(std::uint64_t st, std::uint64_t locals) {
    const int tag = get<std::uint8_t>(st + 0xF) & 0x7F;
    const auto idx = static_cast<std::int64_t>(get<std::int32_t>(st + 8));
    return tag == 1 ? g_L.registers() + 8 * idx : (tag == 17 ? locals + 8 * idx : 0);
}

// A model of mbStatement::execute: deterministic in the state it is given.
__attribute__((ms_abi)) std::uint64_t stub_stmt(std::uint64_t st, std::uint64_t locals, std::uint64_t a, std::uint64_t b) {
    const std::uint32_t w = get<std::uint32_t>(st);
    const std::uint32_t op = w & 0x0FFFFFFFU;
    const std::uint64_t cs = get<std::uint64_t>(g_L.cur_call_stack);
    g_rec.log.insert(g_rec.log.end(), {1, st, a & 0xFFFFFFFFU, b & 0xFF, norm_cs(cs), cs ? static_cast<std::uint64_t>(get<std::int32_t>(cs)) : 99,
                                       cs ? static_cast<std::uint64_t>(get<std::int32_t>(cs + 0xC14)) : 99,
                                       static_cast<std::uint64_t>(get<std::int32_t>(g_L.skip_statement))});
    if (get<std::int32_t>(g_L.skip_statement) != 0) {
        put<std::int32_t>(g_L.skip_statement, (w & 0x40000000U) != 0 ? 1 : 0);
        return 1;
    }
    bool cond = true;
    const std::int64_t v0 = parse(st, locals, 0);
    const std::int64_t v1 = parse(st, locals, 1);
    switch (op) {
        case 30: cond = v0 >= v1; break;
        case 31: cond = v0 == v1; break;
        case 32: cond = v0 > v1; break;
        case 2133:
            if (const std::uint64_t d = dest(st, locals)) put<std::int64_t>(d, v1);
            break;
        case 2105:
            if (const std::uint64_t d = dest(st, locals)) put<std::int64_t>(d, v0 + v1);
            break;
        case 2000: put<std::uint8_t>(g_L.script_error, 1); break;
        case 2001: put<std::uint8_t>(g_L.profiling, 1); break;
        default: break;
    }
    bool res = (w & 0x80000000U) != 0 ? !cond : cond;
    if ((w & 0x40000000U) != 0) {
        if (res) put<std::int32_t>(g_L.skip_statement, 1);
        res = true;
    }
    return res ? 0xABCD00ULL | 1U : 0xABCD00ULL;  // only al counts
}
__attribute__((ms_abi)) std::uint64_t stub_print(std::uint64_t cs) {
    const auto d = get<std::int32_t>(cs);
    g_rec.log.insert(g_rec.log.end(), {2, norm_cs(cs), static_cast<std::uint64_t>(d), static_cast<std::uint64_t>(get<std::int32_t>(cs + 0xC14))});
    for (std::int32_t k = 0; k < d && k < 257; ++k) {
        g_rec.log.push_back(get<std::uint64_t>(cs + 8 + 8ULL * static_cast<std::uint32_t>(k)));
        // statement numbers[0] of the block's own call stack is whatever was on its stack
        if (k > 0 || norm_cs(cs) == 1) g_rec.log.push_back(static_cast<std::uint64_t>(get<std::int32_t>(cs + 0x810 + 4ULL * static_cast<std::uint32_t>(k))));
    }
    return 0;
}
__attribute__((ms_abi)) std::uint64_t stub_script_error(std::uint64_t fmt, std::uint64_t a) {
    g_rec.log.insert(g_rec.log.end(), {3, fmt == g_L.param_error_fmt ? 1U : 0U, a & 0xFFFFFFFFU});
    return 0;
}
__attribute__((ms_abi)) std::uint64_t stub_stop_profiling(std::uint64_t self, std::uint64_t depth) {
    if (get<std::uint8_t>(g_L.profiling) != 0) g_rec.log.insert(g_rec.log.end(), {4, norm_cs(self), depth & 0xFFFFFFFFU});
    return 0;
}
__attribute__((ms_abi)) std::uint64_t stub_start_profiling(std::uint64_t, std::uint64_t blk) {
    if (get<std::uint8_t>(g_L.profiling) != 0) g_rec.log.insert(g_rec.log.end(), {5, blk});
    return 0;
}
__attribute__((ms_abi)) std::uint64_t stub_lua(std::uint64_t, std::uint64_t params, std::uint64_t out, std::uint64_t ref) {
    g_rec.log.insert(g_rec.log.end(), {6, params == g_top_params ? 1U : 2U, ref & 0xFFFFFFFFU});  // a called script's are on the stack
    put<std::uint8_t>(out, g_lua_bool);
    return g_lua_ret;
}
__attribute__((ms_abi)) std::uint64_t stub_memset(std::uint64_t d, std::uint64_t c, std::uint64_t n) {
    std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(d)), static_cast<int>(c & 0xFF), n);
    return d;
}
__attribute__((ms_abi)) std::uint64_t stub_rgl_message(std::uint64_t, std::uint64_t) {
    g_rec.log.push_back(7);
    return 0;
}

// GuestFn bridges into the exe's x86 functions (Win64 call from the guest stack).
using X86Fn = std::uint64_t(__attribute__((ms_abi)) *)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                                                         std::uint64_t, std::uint64_t);
std::uint64_t g_target[8] = {};
std::uint64_t g_bridge_calls[8] = {};
template <int K>
void bridge(CpuState* s) {
    ++g_bridge_calls[K];
    const std::uint64_t rsp = s->gpr[4];
    const std::uint64_t r = reinterpret_cast<X86Fn>(static_cast<std::uintptr_t>(g_target[K]))(
        s->gpr[1], s->gpr[2], s->gpr[8], s->gpr[9], get<std::uint64_t>(rsp + 0x28), get<std::uint64_t>(rsp + 0x30));
    win64_return(*s, r);
}
enum Bridge { kOrig = 0, kStmt, kStart, kEnd, kPrint, kError, kReturnValue, kStop };

sb::StatementBlocks g_blocks;
void native_entry(CpuState* s) { g_blocks.execute(s); }

void patch_jump(std::uint64_t at, const void* fn) {
    auto* p = reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(at));
    p[0] = 0x48;
    p[1] = 0xB8;  // mov rax, imm64
    const std::uint64_t target = va_of(fn);
    std::memcpy(p + 2, &target, 8);
    p[10] = 0xFF;
    p[11] = 0xE0;  // jmp rax
}

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = s;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
    bool chance(int pct) { return below(100) < pct; }
};

constexpr std::uint64_t kReg = 1ULL << 56, kGlobal = 2ULL << 56, kLocal = 17ULL << 56;

struct Stmt {
    std::uint32_t word;
    std::vector<std::uint64_t> ops;
};

// Random structured script bodies.
struct Gen {
    Rng& r;
    int scripts;  // call_script targets: ids >= first_callee
    int first_callee;
    std::vector<Stmt> out;
    int loops = 0;

    std::uint64_t value() {
        switch (r.below(6)) {
            case 0: return kLocal | static_cast<std::uint64_t>(r.below(8));
            case 1: return kReg | static_cast<std::uint64_t>(r.below(12));
            case 2: return kGlobal | static_cast<std::uint64_t>(r.below(70));
            case 3: return static_cast<std::uint64_t>(-static_cast<std::int64_t>(r.below(4)));
            default: return static_cast<std::uint64_t>(r.below(6));
        }
    }
    std::uint64_t lvalue() {
        const int k = r.below(20);
        if (k < 11) return kLocal | static_cast<std::uint64_t>(r.below(8));
        if (k < 19) return kReg | static_cast<std::uint64_t>(r.below(8));
        return kGlobal | static_cast<std::uint64_t>(r.below(60));
    }
    std::uint64_t bound() { return r.chance(80) ? static_cast<std::uint64_t>(r.below(5)) : (kReg | static_cast<std::uint64_t>(8 + r.below(4))); }
    std::uint32_t flags() {
        std::uint32_t f = 0;
        if (r.chance(20)) f |= 0x80000000U;
        if (r.chance(15)) f |= 0x40000000U;
        return f;
    }
    void body(int depth, int budget) {
        const int n = 1 + r.below(5);
        for (int k = 0; k < n && static_cast<int>(out.size()) < budget; ++k) item(depth, budget);
    }
    void item(int depth, int budget) {
        const int c = r.below(100);
        if (c < 22) {
            out.push_back({static_cast<std::uint32_t>(30 + r.below(3)) | flags(), {value(), value()}});
        } else if (c < 34) {
            out.push_back({r.chance(50) ? 2133U : 2105U, {lvalue(), value()}});
        } else if (c < 46 && depth < 4) {
            out.push_back({4, {}});
            body(depth + 1, budget);
            for (int e = r.below(3); e > 0; --e) {
                out.push_back({5, {}});
                body(depth + 1, budget);
            }
            out.push_back({3, {}});
        } else if (c < 60 && depth < 4 && loops < 2) {
            ++loops;
            const int kind = r.below(12);
            if (kind < 4) {
                out.push_back({6, {lvalue(), bound(), bound()}});
            } else if (kind < 6) {
                out.push_back({7, {lvalue(), bound(), bound()}});
            } else if (kind < 9) {
                out.push_back({11, {r.chance(90) ? (kLocal | static_cast<std::uint64_t>(r.below(8))) : (kReg | 3U)}});
            } else if (kind < 11) {
                out.push_back({12, {r.chance(90) ? (kLocal | static_cast<std::uint64_t>(r.below(8))) : (kReg | 4U)}});
            } else {
                out.push_back({17, r.chance(50) ? std::vector<std::uint64_t>{kLocal | 5U}
                                                : std::vector<std::uint64_t>{kLocal | 5U, static_cast<std::uint64_t>(r.below(3))}});
            }
            body(depth + 1, budget);
            out.push_back({3, {}});
            --loops;
        } else if (c < 66) {
            out.push_back({r.chance(50) ? 8U : 9U, {}});
        } else if (c < 76 && first_callee < scripts) {
            std::vector<std::uint64_t> ops;
            const int id = r.chance(6) ? (r.chance(50) ? -1 : scripts + 3) : first_callee + r.below(scripts - first_callee);
            // only the top block takes its script id from a register (a script must not call itself)
            ops.push_back(first_callee > 0 || r.chance(85) ? static_cast<std::uint64_t>(static_cast<std::int64_t>(id)) : (kReg | 11U));
            for (int p = r.below(4); p > 0; --p) ops.push_back(value());
            out.push_back({r.chance(10) ? (1U | 0x80000000U) : 1U, ops});
        } else if (c < 84) {
            const int k = r.below(3);
            if (k == 2) {
                out.push_back({0x17, {lvalue(), static_cast<std::uint64_t>(r.below(5))}});
            } else {
                out.push_back({static_cast<std::uint32_t>(0x15 + k), {lvalue()}});
            }
        } else if (c < 88) {
            out.push_back({2000, {}});
        } else if (c < 89) {
            out.push_back({2001, {}});
        } else if (c < 92) {
            out.push_back({static_cast<std::uint32_t>(0x18 + r.below(6)), {}});
        } else {
            out.push_back({2002U | flags(), {value()}});
        }
    }
};

struct Block {
    std::vector<std::uint8_t> stmts;  // 0x110 each
    std::vector<std::uint8_t> obj;    // mbStatementBlock (0x60)
    std::uint64_t va() const { return va_of(obj.data()); }
};

void build_block(Block& b, const std::vector<Stmt>& code, std::int32_t lua_ref) {
    b.stmts.assign(code.size() * 0x110U + 0x110U, 0);
    b.obj.assign(0x60, 0);
    for (std::size_t i = 0; i < code.size(); ++i) {
        std::uint8_t* s = b.stmts.data() + i * 0x110U;
        std::memcpy(s, &code[i].word, 4);
        const auto n = static_cast<std::int32_t>(code[i].ops.size());
        std::memcpy(s + 4, &n, 4);
        for (std::size_t k = 0; k < code[i].ops.size(); ++k) std::memcpy(s + 8 + 8 * k, &code[i].ops[k], 8);
        const std::int32_t jump = -1;
        std::memcpy(s + 0x108, &jump, 4);
    }
    put<std::uint64_t>(b.va(), va_of(b.stmts.data()));
    put<std::int32_t>(b.va() + 8, static_cast<std::int32_t>(code.size()));
    put<std::int32_t>(b.va() + 0x14, lua_ref);
}

// Everything either run may change, captured for the comparison.
struct World {
    static constexpr int kPool = 8;
    std::vector<std::vector<std::int64_t>> locals;
    std::vector<std::vector<std::uint8_t>> loops;
    std::vector<std::uint64_t> pool_locals, pool_loops;
    std::vector<std::int64_t> globals;
    std::vector<std::uint8_t> call_stack;
    std::vector<std::uint8_t> game;
    std::vector<std::uint8_t> mission;
    std::vector<std::uint8_t> agents;
    std::vector<std::uint64_t> agent_chunks;
    std::vector<std::uint8_t> parties;
    std::vector<std::uint64_t> party_chunks;
    std::vector<std::uint8_t> players;
    std::vector<std::uint8_t> scripts;  // mbScript array (0xB0 each)
    std::vector<std::int64_t> params;

    void init() {
        locals.assign(kPool, std::vector<std::int64_t>(1024, 0));
        loops.assign(kPool, std::vector<std::uint8_t>(0x1C08, 0));
        pool_locals.clear();
        pool_loops.clear();
        for (int k = 0; k < kPool; ++k) {
            pool_locals.push_back(va_of(locals[static_cast<std::size_t>(k)].data()));
            pool_loops.push_back(va_of(loops[static_cast<std::size_t>(k)].data()));
        }
        put<std::uint64_t>(g_L.pool_locals(), va_of(pool_locals.data()));
        put<std::uint64_t>(g_L.pool_locals() + 8, va_of(pool_locals.data() + kPool));
        put<std::uint64_t>(g_L.pool_loops(), va_of(pool_loops.data()));
        put<std::uint64_t>(g_L.pool_loops() + 8, va_of(pool_loops.data() + kPool));
        globals.assign(64, 0);
        put<std::uint64_t>(g_L.globals_vec(), va_of(globals.data()));
        put<std::uint64_t>(g_L.globals_vec() + 8, va_of(globals.data() + globals.size()));
        call_stack.assign(0xC18, 0);
        params.assign(4, 0);
        // Parties: raw 0..13, every third inactive; ids raw*3+1, raw 12 and 13 probed past 0x2717.
        game.assign(0x14000, 0);
        parties.assign(16U * 0x5810U, 0);
        party_chunks = {va_of(parties.data())};
        const std::uint64_t g = va_of(game.data());
        const std::uint64_t hv = g + 0x4F8;
        put<std::uint64_t>(g_L.game, g);
        put<std::int32_t>(hv + 0x138BC, 14);
        put<std::uint64_t>(hv + 0x138D8, va_of(party_chunks.data()));
        std::int32_t max_id = 0;
        for (std::int32_t raw = 0; raw < 14; ++raw) {
            const std::int32_t id = raw < 12 ? raw * 3 + 1 : 2 * 0x2717 + 3 * (raw - 12) + 2;  // the last two by probing
            const std::uint64_t p = va_of(parties.data()) + static_cast<std::uint64_t>(raw) * 0x5810U;
            put<std::int32_t>(p + 8, raw % 3 == 2 ? 0 : 1);
            put<std::int32_t>(p + 0xC, id);
            const std::int32_t slot = id < 0x2717 ? id : (id % 0x2717 + 0x4F) % 0x2717;
            put<std::int32_t>(hv + 8 * static_cast<std::uint64_t>(slot), id);
            put<std::int32_t>(hv + 8 * static_cast<std::uint64_t>(slot) + 4, raw);
            if (id > max_id) max_id = id;
        }
        put<std::int32_t>(hv + 0x138F0, max_id + 1);
        players.assign(8U * 0x408U, 0);
        for (int k : {1, 2, 4}) put<std::int32_t>(va_of(players.data()) + static_cast<std::uint64_t>(k) * 0x408U, 2);
        // Mission agents: 20 slots spanning 2 chunks of 16, with inactive holes (tests try_for_agents).
        mission.assign(0x100, 0);
        agents.assign(32U * static_cast<std::size_t>(g_L.agent_size), 0);
        agent_chunks = {va_of(agents.data()), va_of(agents.data()) + 16U * static_cast<std::size_t>(g_L.agent_size)};
        const std::uint64_t m = va_of(mission.data());
        put<std::uint64_t>(g_L.mission, m);
        put<std::int32_t>(m + 8, 20);
        put<std::int32_t>(m + 0xC, 20);
        put<std::uint64_t>(m + 0x28, va_of(agent_chunks.data()));
        for (int k : {0, 2, 5, 15, 16, 19}) {
            put<std::int32_t>(va_of(agents.data()) + static_cast<std::uint64_t>(k) * g_L.agent_size + 8, 1);
        }
    }
};

struct Snapshot {
    std::vector<std::uint8_t> bytes;
    void add(std::uint64_t va, std::size_t n) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(va));
        bytes.insert(bytes.end(), p, p + n);
    }
};

}  // namespace

namespace {

void run_build(const std::string& exe_path) {
    std::ifstream in(exe_path, std::ios::binary);
    const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    PeImage img;
    std::string err;
    if (file.empty() || !parse_pe(file.data(), file.size(), img, &err) || img.image_base != 0x140000000ULL) {
        std::printf("SKIP  script_block: no exe at %s\n", exe_path.c_str());
        return;
    }
    const std::size_t map_size = (img.size_of_image + 0xFFFU) & ~static_cast<std::size_t>(0xFFF);
    void* map = mmap(nullptr, map_size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED || !map_pe_sections(file.data(), file.size(), img, static_cast<std::uint8_t*>(map))) {
        expect(false, "script_block: the exe maps");
        return;
    }
    const std::uint64_t delta = va_of(map) - 0x140000000ULL;
    int build = -1;
    for (int b = 0; b < 3; ++b) {
        if (sb::detail::code_hash(sb::kBuilds[b], delta) == sb::kBuilds[b].code_hash) build = b;
    }
    if (build < 0) {
        std::printf("SKIP  script_block: %s is not a supported build\n", exe_path.c_str());
        munmap(map, map_size);
        return;
    }
    const sb::Layout& ref = sb::kBuilds[build];
    // select(): the PDB names and the code bytes.
    {
        const auto pdb = [&](const char* name) -> std::uint64_t {
            const std::string n = name;
            if (n == "?g_skipStatement@@3HA") return ref.skip_statement;
            if (n == "?g_scriptError@@3_NA") return ref.script_error;
            if (n == "?g_game@@3PEAVmbGame@@EA") return ref.game;
            if (n == "?g_mission@@3PEAVmbMission@@EA") return ref.mission;
            if (n == "?g_curCallStack@@3PEAVmbCallStack@@EA") return ref.cur_call_stack;
            if (n == "?bShowSimulationStats@General@rglConfig@@2_NA") return ref.show_sim_stats;
            if (n == "?g_simulationStats@@3VmbSimulationStats@@A") return ref.sim_stats;
            if (n == "?g_profiling@@3VWSEProfiling@@A") return ref.profiling;
            if (n == "?m_bTimerInitialized@@3HA") return ref.timer_initialized;
            if (n == "?m_Instance@ParserErrorMsg@mu@@0V12@B") return ref.parser_error_msg;
            if (n == "?bLocalVariablesZeroInitialization@General@rglConfig@@2_NA") return ref.zero_init_locals;
            if (n == "?g_scriptManager@@3VmbScriptManager@@A") return ref.script_manager;
            if (n == "?g_basicGame@@3VmbBasicGame@@A") return ref.basic_game;
            if (n.rfind("?execute@mbStatementBlock@@", 0) == 0) return ref.block_execute;
            if (n.rfind("?endLoop@mbStatementBlock@@", 0) == 0) return ref.end_loop;
            if (n.rfind("?canLoop@mbStatementBlock@@", 0) == 0) return ref.can_loop;
            if (n.rfind("?parseOperand@mbStatement@@", 0) == 0) return ref.parse_operand;
            if (n.rfind("?returnValue@mbStatement@@", 0) == 0) return ref.return_value;
            if (n.rfind("?forward@", 0) == 0) return ref.party_forward;
            if (n.rfind("?getRawIndex@", 0) == 0) return ref.raw_index;
            if (n.rfind("?startLoop@mbStatementBlock@@", 0) == 0) return ref.start_loop;
            if (n == "?print@mbCallStack@@QEAAXXZ") return ref.print;
            if (n == "?mbScriptError@@YAXPEBDZZ") return ref.script_error_fn;
            if (n.rfind("?StopProfilingBlock@", 0) == 0) return ref.stop_profiling;
            if (n == "?execute@mbStatement@@QEAA_NPEA_JH_N@Z") return ref.stmt_execute;
            return 0;
        };
        const sb::Layout* hit = sb::select(pdb, delta);
        auto* code = reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(ref.end_loop + delta + 0x40));
        *code ^= 1U;
        const sb::Layout* changed = sb::select(pdb, delta);
        *code ^= 1U;
        const auto other = [&](const char* n) { return std::string(n) == "?g_game@@3PEAVmbGame@@EA" ? 0x140000000ULL : pdb(n); };
        expect(hit == &ref && changed == nullptr && sb::select(other, delta) == nullptr,
               "script_block: select takes the build whose PDB addresses and code bytes match, nothing else");
    }

    g_L = sb::relocated(ref, delta);
    const TestVas tv = kTestVas[build];
    patch_jump(g_L.stmt_execute, reinterpret_cast<const void*>(&stub_stmt));
    patch_jump(g_L.print, reinterpret_cast<const void*>(&stub_print));
    patch_jump(g_L.script_error_fn, reinterpret_cast<const void*>(&stub_script_error));
    patch_jump(g_L.stop_profiling, reinterpret_cast<const void*>(&stub_stop_profiling));
    patch_jump(tv.start_profiling + delta, reinterpret_cast<const void*>(&stub_start_profiling));
    patch_jump(tv.lua_hook + delta, reinterpret_cast<const void*>(&stub_lua));
    patch_jump(tv.memset_fn + delta, reinterpret_cast<const void*>(&stub_memset));
    patch_jump(tv.rgl_error + delta, reinterpret_cast<const void*>(&stub_rgl_message));
    patch_jump(tv.rgl_warning + delta, reinterpret_cast<const void*>(&stub_rgl_message));
    g_target[kOrig] = g_L.block_execute;
    g_target[kStmt] = g_L.stmt_execute;
    g_target[kStart] = g_L.start_loop;
    g_target[kEnd] = g_L.end_loop;
    g_target[kPrint] = g_L.print;
    g_target[kError] = g_L.script_error_fn;
    g_target[kReturnValue] = g_L.return_value;
    g_target[kStop] = g_L.stop_profiling;
    for (auto& c : g_bridge_calls) c = 0;
    g_blocks = sb::StatementBlocks{};
    g_blocks.layout = g_L;
    g_blocks.on = true;
    g_blocks.orig = &bridge<kOrig>;
    g_blocks.entry = &native_entry;
    g_blocks.stmt = &bridge<kStmt>;
    const GuestFn helpers[] = {&bridge<kStart>, &bridge<kEnd>, &bridge<kPrint>, &bridge<kError>, &bridge<kReturnValue>, &bridge<kStop>};
    const std::uint64_t helper_vas[] = {g_L.start_loop, g_L.end_loop, g_L.print, g_L.script_error_fn, g_L.return_value, g_L.stop_profiling};
    expect(g_blocks.resolve([&](std::uint64_t va) -> GuestFn {
               for (int k = 0; k < 6; ++k) {
                   if (helper_vas[k] == va) return helpers[k];
               }
               return nullptr;
           }),
           "script_block: resolve finds the translated helpers");
    using AnalyzeFn = void(__attribute__((ms_abi)) *)(std::uint64_t);
    const auto x86_analyze = reinterpret_cast<AnalyzeFn>(static_cast<std::uintptr_t>(tv.analyze + delta));
    const auto x86_block = reinterpret_cast<X86Fn>(static_cast<std::uintptr_t>(g_L.block_execute));

    World w;
    w.init();
    put<std::int32_t>(tv.num_players_limit + delta, 6);
    put<std::uint64_t>(tv.mp_data + delta + 0x108, va_of(w.players.data()));
    std::vector<std::uint8_t> guest_stack(1U << 20, 0);

    Rng rng{0x5EEDULL + static_cast<std::uint64_t>(build)};
    std::uint64_t runs = 0, mismatches = 0, statements = 0, delegated_blocks = 0, native_blocks = 0;
    std::uint64_t bridge_before[8] = {};
    constexpr int kPrograms = 400;
    constexpr int kScripts = 6;
    for (int prog = 0; prog < kPrograms; ++prog) {
        // Scripts: script k calls only scripts above k; the main block calls any of them.
        std::vector<Block> blocks(kScripts + 1);
        w.scripts.assign(kScripts * 0xB0U, 0);
        for (int k = kScripts; k >= 0; --k) {
            Gen gen{rng, kScripts, k == kScripts ? 0 : k + 1, {}, 0};
            if (k < kScripts) {  // a script reads its parameters first
                for (int p = rng.below(3); p > 0; --p) gen.out.push_back({static_cast<std::uint32_t>(0x15 + rng.below(3)), {gen.lvalue(), 1}});
            }
            gen.body(0, 40);
            if (rng.chance(30)) gen.body(0, 50);
            const std::int32_t lua = rng.chance(3) ? 7 : -2;
            Block& b = blocks[static_cast<std::size_t>(k)];
            build_block(b, gen.out, lua);
            x86_analyze(b.va());
            if (k < kScripts) {
                // mbScript: the block at +0x50, copied in (its statements stay in `b`).
                std::memcpy(w.scripts.data() + static_cast<std::size_t>(k) * 0xB0U + 0x50, b.obj.data(), 0x60);
            }
        }
        put<std::uint64_t>(g_L.script_manager, va_of(w.scripts.data()));
        put<std::int32_t>(g_L.script_manager + 8, kScripts);
        const Block& top = blocks[kScripts];

        for (int rep = 0; rep < 8; ++rep) {
            // The starting state.
            for (auto& l : w.locals) {
                for (auto& v : l) v = rng.below(7) - 1;
            }
            for (auto& l : w.loops) {
                for (auto& v : l) v = static_cast<std::uint8_t>(rng.next());
                put<std::int32_t>(va_of(l.data()) + 0x1C00, rng.below(3));
            }
            for (auto& v : w.globals) v = rng.below(7) - 1;
            for (auto& v : w.params) v = rng.below(9) - 2;
            for (int k = 0; k < 128; ++k) put<std::int64_t>(g_L.registers() + 8U * static_cast<unsigned>(k), rng.below(6));
            put<std::int64_t>(g_L.registers() + 8 * 11, rng.chance(80) ? rng.below(kScripts) : 40);
            for (auto& v : w.call_stack) v = static_cast<std::uint8_t>(rng.next());
            put<std::int32_t>(va_of(w.call_stack.data()), rng.below(3));
            put<std::int32_t>(g_L.skip_statement, rng.chance(10) ? 1 : 0);
            put<std::uint8_t>(g_L.script_error, rng.chance(10) ? 1 : 0);
            put<std::uint64_t>(g_L.cur_call_stack, 0);
            put<std::int32_t>(g_L.pool_index(), rng.below(2));
            put<double>(g_L.sim_stats + 0xE0, 3.0);
            put<std::uint8_t>(g_L.show_sim_stats, rng.chance(50) ? 1 : 0);
            put<std::uint8_t>(g_L.zero_init_locals, rng.chance(50) ? 1 : 0);
            put<std::uint8_t>(g_L.profiling, rng.chance(3) ? 1 : 0);
            g_lua_bool = rng.chance(50) ? 1 : 0;
            g_lua_ret = rng.chance(70) ? 1 : 0;
            const bool unanalyzed = rng.chance(4);
            const std::uint64_t cs = rng.chance(60) ? va_of(w.call_stack.data()) : 0;
            g_given_cs = cs;
            g_top_params = va_of(w.params.data());
            const std::uint32_t arg = static_cast<std::uint32_t>(rng.next());
            const std::int32_t depth = rng.chance(10) ? 0xFE : rng.below(3);
            const std::int32_t nparams = rng.below(4);

            // Saved: every byte either run may change.
            const auto save = [&](Snapshot& s) {
                for (auto& l : w.locals) s.add(va_of(l.data()), l.size() * 8);
                for (auto& l : w.loops) {
                    s.add(va_of(l.data()) + 0x1C00, 4);
                    for (int e = 0; e < 128; ++e) s.add(va_of(l.data()) + 0x38U * static_cast<unsigned>(e), 8);
                }
                s.add(va_of(w.globals.data()), w.globals.size() * 8);
                s.add(g_L.registers(), 128 * 8);
                if (cs != 0) s.add(cs, 0xC18);
                s.add(g_L.skip_statement, 4);
                s.add(g_L.script_error, 1);
                s.add(g_L.pool_index(), 4);
                s.add(g_L.sim_stats + 0xE0, 8);
                s.add(g_L.profiling, 1);
                const std::uint64_t cur = norm_cs(get<std::uint64_t>(g_L.cur_call_stack));
                s.add(va_of(&cur), 8);
                for (const Block& b : blocks) s.add(va_of(b.stmts.data()), b.stmts.size());
            };
            std::vector<std::vector<std::int64_t>> locals0 = w.locals;
            std::vector<std::vector<std::uint8_t>> loops0 = w.loops;
            std::vector<std::int64_t> globals0 = w.globals;
            std::vector<std::uint8_t> cs0 = w.call_stack;
            std::vector<std::uint8_t> regs0(128 * 8);
            std::memcpy(regs0.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(g_L.registers())), regs0.size());
            const std::int32_t skip0 = get<std::int32_t>(g_L.skip_statement);
            const std::uint8_t err0 = get<std::uint8_t>(g_L.script_error);
            const std::int32_t pool0 = get<std::int32_t>(g_L.pool_index());
            const std::uint8_t prof0 = get<std::uint8_t>(g_L.profiling);
            std::vector<std::vector<std::uint8_t>> stmts0;
            for (const Block& b : blocks) stmts0.push_back(b.stmts);
            const auto restore = [&] {
                for (std::size_t k = 0; k < w.locals.size(); ++k) std::memcpy(w.locals[k].data(), locals0[k].data(), locals0[k].size() * 8);
                for (std::size_t k = 0; k < w.loops.size(); ++k) std::memcpy(w.loops[k].data(), loops0[k].data(), loops0[k].size());
                std::memcpy(w.globals.data(), globals0.data(), globals0.size() * 8);
                std::memcpy(w.call_stack.data(), cs0.data(), cs0.size());
                std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(g_L.registers())), regs0.data(), regs0.size());
                put<std::int32_t>(g_L.skip_statement, skip0);
                put<std::uint8_t>(g_L.script_error, err0);
                put<std::int32_t>(g_L.pool_index(), pool0);
                put<std::uint8_t>(g_L.profiling, prof0);
                put<double>(g_L.sim_stats + 0xE0, 3.0);
                put<std::uint64_t>(g_L.cur_call_stack, 0);
                for (std::size_t k = 0; k < blocks.size(); ++k) std::memcpy(blocks[k].stmts.data(), stmts0[k].data(), stmts0[k].size());
                put<std::uint8_t>(top.va() + 0xC, unanalyzed ? 0 : 1);
                g_rec.log.clear();
            };

            // The exe.
            restore();
            const std::uint64_t x86_ret = x86_block(top.va(), arg, static_cast<std::uint32_t>(depth), static_cast<std::uint32_t>(nparams),
                                                    va_of(w.params.data()), cs) & 0xFFU;
            Snapshot a;
            save(a);
            const std::vector<std::uint64_t> log_a = g_rec.log;

            // The native executor.
            restore();
            for (int k = 0; k < 8; ++k) bridge_before[k] = g_bridge_calls[k];
            CpuState st{};
            const std::uint64_t rsp = (va_of(guest_stack.data() + guest_stack.size() - 0x100) & ~std::uint64_t{15}) - 8;
            put<std::uint64_t>(rsp, 0x140001234ULL);
            put<std::uint64_t>(rsp + 0x28, va_of(w.params.data()));
            put<std::uint64_t>(rsp + 0x30, cs);
            st.gpr[4] = rsp;
            st.gpr[1] = top.va();
            st.gpr[2] = 0xFFFFFFFF00000000ULL | arg;
            st.gpr[8] = static_cast<std::uint32_t>(depth);
            st.gpr[9] = static_cast<std::uint32_t>(nparams);
            g_blocks.execute(&st);
            Snapshot b;
            save(b);
            const bool returned = st.rip == 0x140001234ULL && st.gpr[4] == rsp + 8 && st.unwind_rsp == 0;
            if (g_bridge_calls[kOrig] > bridge_before[kOrig]) {
                ++delegated_blocks;
            } else {
                ++native_blocks;
            }
            statements += g_bridge_calls[kStmt] - bridge_before[kStmt];
            ++runs;
            if (!returned || st.gpr[0] != x86_ret || a.bytes != b.bytes || log_a != g_rec.log) {
                if (++mismatches <= 5) {
                    std::printf("script_block %s: program %d run %d differs (ret x86 %llu native %llu, state %s, log %zu/%zu)\n",
                                ref.build, prog, rep, static_cast<unsigned long long>(x86_ret),
                                static_cast<unsigned long long>(st.gpr[0]), a.bytes == b.bytes ? "same" : "differs", log_a.size(),
                                g_rec.log.size());
                    std::size_t k = 0;
                    while (k < log_a.size() && k < g_rec.log.size() && log_a[k] == g_rec.log[k]) ++k;
                    std::printf("  returned %d, first log difference at %zu:", returned ? 1 : 0, k);
                    for (std::size_t j = k > 4 ? k - 4 : 0; j < k + 4 && j < log_a.size(); ++j) std::printf(" %llx", static_cast<unsigned long long>(log_a[j]));
                    std::printf(" | native");
                    for (std::size_t j = k > 4 ? k - 4 : 0; j < k + 4 && j < g_rec.log.size(); ++j) std::printf(" %llx", static_cast<unsigned long long>(g_rec.log[j]));
                    std::printf("\n");
                }
            }
        }
    }
    std::printf("script_block %s: %llu block runs (%llu all native, %llu with a block handed to the exe), %llu statements, "
                "endLoop to the exe %llu, startLoop %llu: %llu mismatches\n",
                ref.build, static_cast<unsigned long long>(runs), static_cast<unsigned long long>(native_blocks),
                static_cast<unsigned long long>(delegated_blocks), static_cast<unsigned long long>(statements),
                static_cast<unsigned long long>(g_bridge_calls[kEnd]), static_cast<unsigned long long>(g_bridge_calls[kStart]),
                static_cast<unsigned long long>(mismatches));
    expect(mismatches == 0 && native_blocks > runs / 3 && statements > runs * 5 && g_bridge_calls[kEnd] > 0,
           "script_block: the native block executor matches the exe's mbStatementBlock::execute state by state");

    // A call that would grow the locals pool goes to the translated function, before any change.
    {
        static int orig_calls = 0;
        orig_calls = 0;
        g_blocks.orig = [](CpuState* s) {
            ++orig_calls;
            win64_return(*s, 1);
        };
        put<std::uint8_t>(g_L.profiling, 0);
        put<std::int32_t>(g_L.pool_index(), World::kPool);
        put<std::uint64_t>(g_L.cur_call_stack, 0);
        CpuState st{};
        const std::uint64_t rsp = (va_of(guest_stack.data() + guest_stack.size() - 0x100) & ~std::uint64_t{15}) - 8;
        put<std::uint64_t>(rsp, 0x140001234ULL);
        put<std::uint64_t>(rsp + 0x30, 0);
        st.gpr[4] = rsp;
        Block b;
        build_block(b, {{31, {1, 1}}}, -2);
        put<std::uint8_t>(b.va() + 0xC, 1);
        st.gpr[1] = b.va();
        g_blocks.execute(&st);
        expect(orig_calls == 1 && get<std::int32_t>(g_L.pool_index()) == World::kPool && get<std::uint64_t>(g_L.cur_call_stack) == 0 &&
                   st.rip == 0x140001234ULL,
               "script_block: a full locals pool goes to the game's own execute before anything changes");

        // An exception unwinding out of a statement: the executor returns at once, as the
        // translated frame does (the pool stays taken, like the game's).
        g_blocks.stmt = [](CpuState* s) { s->unwind_rsp = 0x1234; };
        put<std::int32_t>(g_L.pool_index(), 0);
        CpuState st2{};
        put<std::uint64_t>(rsp, 0x140001234ULL);
        st2.gpr[4] = rsp;
        st2.gpr[1] = b.va();
        g_blocks.execute(&st2);
        expect(st2.unwind_rsp == 0x1234 && st2.rip != 0x140001234ULL && get<std::int32_t>(g_L.pool_index()) == 1,
               "script_block: an exception unwinding through a statement leaves the block at once");
        put<std::int32_t>(g_L.pool_index(), 0);
        g_blocks.on = false;
        orig_calls = 0;
        CpuState st3{};
        put<std::uint64_t>(rsp, 0x140001234ULL);
        st3.gpr[4] = rsp;
        st3.gpr[1] = b.va();
        g_blocks.execute(&st3);
        expect(orig_calls == 1, "script_block: switched off, every block goes to the game's own execute");
    }
    munmap(map, map_size);
}

#endif

void run_all() {
#if defined(__x86_64__) && defined(__linux__)
    const char* root = std::getenv("WSE_WARBAND_ROOT");
    run_build(std::string(root != nullptr ? root : "/mnt/c/GOG Games/Mount and Blade - Warband") + "/mb_warband_wse2_x64.exe");
    const char* root8 = std::getenv("WSE_WARBAND_1158_ROOT");
    run_build(std::string(root8 != nullptr ? root8 : ".") +
              "/mb_warband_wse2_x64.exe");
    const char* root9 = std::getenv("WSE_WARBAND_1159_ROOT");
    run_build(std::string(root9 != nullptr ? root9 : ".") +
              "/mb_warband_wse2_x64.exe");
#else
    std::printf("SKIP  script_block: the exe comparison runs on x86-64 Linux only\n");
#endif
    // The builds' layouts stay distinct and complete.
    expect(sb::kBuilds[0].code_hash != sb::kBuilds[1].code_hash && sb::kBuilds[0].block_execute == 0x1401F6B50ULL &&
               sb::kBuilds[1].block_execute == 0x1401FD410ULL && sb::kBuilds[2].block_execute == 0x14022D610ULL &&
               sb::kBuilds[2].code_hash != sb::kBuilds[1].code_hash,
           "script_block: three builds, v1.1.5.6, v1.1.5.8 and v1.1.5.9");
}

}  // namespace

// Called by recomp_test.cpp's suite; returns the failures.
int wse_run_script_block_tests() {
    run_all();
    return g_failures;
}
