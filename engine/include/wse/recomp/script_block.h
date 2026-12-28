// A host version of `mbStatementBlock::execute`: walks a script block's statements itself, in
// place of the translated function, and calls the game's `mbStatement::execute` (through the
// statement hooks: telemetry, then the script fast path) for each operation.
//
// Why (2026-12-13, OPPO Reno 11, World of Vasnar world map): trigger 36 runs ~650k operations in
// 55-72 ms, ~100 ns each, while its operations themselves (party_slot_eq, eq) take ~15 ms on the
// fast path. The rest is the per-statement work around them: the translated block loop, the
// runtime's hook dispatch into the statement override, and the translated `endLoop` / `canLoop`
// of each try_for iteration (simpleperf: block 3.8%, endLoop 2.4%, canLoop 1.1%, hook_dispatch
// 1.2%; ~45% of the game thread in the stutter windows).
//
// It does what the retail function does (read from its disassembly; identical in WSE2 v1.1.5.6 and
// v1.1.5.8, VAs below are v1.1.5.6's): the call stack push and pop, the pooled locals and loop
// manager, try_begin / else_try / try_end, break_loop, continue_loop, call_script and the
// store_script_param operations, the script-error report, the return value. The loop starts
// (`startLoop`, once per loop) are the translated function's; `endLoop` is done here for
// try_for_range, try_for_range_backwards, try_for_parties and try_begin, and handed to the
// translated function for the other loop kinds (agents, prop instances, players, dict keys).
//
// Handed whole to the translated function, before anything changes: a block the game has not
// analysed yet (its first run), a block with a Lua hook (`m_luaHookRef` != -2, the
// `WSELuaManager::OnOperationMgrExecute` path), any block while WSE2 profiling is on, and a call
// that would grow the locals pool (an allocation). These are the block's own fields and two
// globals: four loads, cheaper than any per-block cache.
//
// Only for the builds below: `select` checks the PDB addresses and the bytes of every
// function whose behaviour is copied here before anything is turned on.

#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <string>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/runtime.h"
#include "wse/recomp/seh.h"

namespace wse::recomp::script_block {

// Where the block executor's globals and helpers are in one WSE2 build (PDB publics).
struct Layout {
    const char* build;
    std::uint64_t skip_statement;     // ?g_skipStatement@@3HA (int)
    std::uint64_t script_error;       // ?g_scriptError@@3_NA (bool)
    std::uint64_t game;               // ?g_game@@3PEAVmbGame@@EA
    std::uint64_t mission;            // ?g_mission@@3PEAVmbMission@@EA
    std::uint64_t cur_call_stack;     // ?g_curCallStack@@3PEAVmbCallStack@@EA
    std::uint64_t show_sim_stats;     // ?bShowSimulationStats@General@rglConfig@@2_NA (bool)
    std::uint64_t sim_stats;          // ?g_simulationStats@@3VmbSimulationStats@@A (+0xE0: blocks run, double)
    std::uint64_t profiling;          // ?g_profiling@@3VWSEProfiling@@A (+0: on, bool)
    std::uint64_t timer_initialized;  // ?m_bTimerInitialized@@3HA (+4: the pool depth, int; no public of its own)
    std::uint64_t parser_error_msg;   // ?m_Instance@ParserErrorMsg@mu@@0V12@B (+0x18: locals pool, +0x30: loop managers)
    std::uint64_t zero_init_locals;   // ?bLocalVariablesZeroInitialization@General@rglConfig@@2_NA (bool)
    std::uint64_t script_manager;     // ?g_scriptManager@@3VmbScriptManager@@A (+0 scripts, +8 count)
    std::uint64_t basic_game;         // ?g_basicGame@@3VmbBasicGame@@A (+0x258 globals, +0x270 registers)
    std::uint64_t param_error_fmt;    // "Invalid Script Parameter ID: %d" (the block's own string)
    // Functions.
    std::uint64_t block_execute;  // ?execute@mbStatementBlock@@QEAA_NHHHPEA_JPEAVmbCallStack@@@Z
    std::uint64_t end_loop;       // ?endLoop@mbStatementBlock@@...
    std::uint64_t can_loop;       // ?canLoop@mbStatementBlock@@...
    std::uint64_t parse_operand;  // ?parseOperand@mbStatement@@QEAA_JPEA_JHAEAH@Z
    std::uint64_t return_value;   // ?returnValue@mbStatement@@QEAAXPEA_JAEB_J@Z
    std::uint64_t party_forward;  // ?forward@?$rglHashVector@VmbParty@@@@QEBAXAEAH@Z
    std::uint64_t raw_index;      // ?getRawIndex@?$rglHashVector@VmbParty@@@@QEBA?BHH@Z
    std::uint64_t start_loop;     // ?startLoop@mbStatementBlock@@...
    std::uint64_t print;          // ?print@mbCallStack@@QEAAXXZ
    std::uint64_t script_error_fn;  // ?mbScriptError@@YAXPEBDZZ
    std::uint64_t stop_profiling;   // ?StopProfilingBlock@WSEProfiling@@QEAAXH@Z
    std::uint64_t stmt_execute;     // ?execute@mbStatement@@QEAA_NPEA_JH_N@Z
    // FNV-1a 64 of the bytes of block_execute .. raw_index (sizes in kHashedSizes).
    std::uint64_t code_hash;
    // sizeof(mbAgent): 0x9620 in v1.1.5.6, 0x9640 since v1.1.5.8 (not a VA, not relocated).
    std::uint64_t agent_size;

    std::uint64_t pool_index() const { return timer_initialized + 4; }
    std::uint64_t pool_locals() const { return parser_error_msg + 0x18; }  // std::vector<__int64*>
    std::uint64_t pool_loops() const { return parser_error_msg + 0x30; }   // std::vector<mbLoopManager*>
    std::uint64_t registers() const { return basic_game + 0x270; }
    std::uint64_t globals_vec() const { return basic_game + 0x258; }
};

// The bytes hashed, in Layout order from block_execute: execute, endLoop, canLoop (to its jump
// table), parseOperand, returnValue, forward, getRawIndex.
inline constexpr std::uint32_t kHashedSizes[7] = {0x8C0, 0x5A6, 0x1BC, 0x88, 0x46, 0x78, 0x8F};

inline constexpr Layout kBuilds[3] = {
    {"1.1.5.6", 0x14061FEBCULL, 0x14061FE83ULL, 0x140620070ULL, 0x140620078ULL, 0x14061FEC0ULL, 0x14061FF3FULL,
     0x1406B4D20ULL, 0x1406B58C0ULL, 0x14061FEB0ULL, 0x1406226A0ULL, 0x140618819ULL, 0x1406A0AF0ULL, 0x1406639F0ULL,
     0x14055B8A8ULL, 0x1401F6B50ULL, 0x1401F7A90ULL, 0x1401F8080ULL, 0x1401C61F0ULL, 0x1401C6280ULL, 0x140085680ULL,
     0x140085710ULL, 0x1401F7410ULL, 0x1401C6110ULL, 0x1401C4E30ULL, 0x1403513C0ULL, 0x1401C62D0ULL,
     0x6CD01F2CE069546BULL, 0x9620ULL},
    {"1.1.5.8", 0x140637FD0ULL, 0x140637F87ULL, 0x1406381A0ULL, 0x1406381A8ULL, 0x140637FC8ULL, 0x140638074ULL,
     0x1406CD040ULL, 0x1406CDBE0ULL, 0x140637FBCULL, 0x14063A7C8ULL, 0x14063064EULL, 0x1406B8DA0ULL, 0x14067BCA0ULL,
     0x1405709E8ULL, 0x1401FD410ULL, 0x1401FE350ULL, 0x1401FE940ULL, 0x1401CC770ULL, 0x1401CC800ULL, 0x140086150ULL,
     0x1400861E0ULL, 0x1401FDCD0ULL, 0x1401CC690ULL, 0x1401CB3B0ULL, 0x14036D110ULL, 0x1401CC850ULL,
     0xDFE3F1CDBDB6395BULL, 0x9640ULL},
    {"1.1.5.9", 0x140697C70ULL, 0x140697C74ULL, 0x140697E40ULL, 0x140697E48ULL, 0x140697C68ULL, 0x140697D1BULL,
     0x14072DD60ULL, 0x14072E900ULL, 0x140697C5CULL, 0x14069A9E0ULL, 0x14068DEE8ULL, 0x140719B30ULL, 0x1406DCA10ULL,
     0x1405C44A0ULL, 0x14022D610ULL, 0x14022E550ULL, 0x14022EB40ULL, 0x1401FD6E0ULL, 0x1401FD770ULL, 0x1400860D0ULL,
     0x140086160ULL, 0x14022DED0ULL, 0x1401FD600ULL, 0x1401FC320ULL, 0x1403B72D0ULL, 0x1401FD7C0ULL,
     0xDA06A93FA29483E3ULL, 0x9640ULL},
};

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

inline std::uint64_t code_hash(const Layout& l, std::uint64_t delta) {
    const std::uint64_t vas[7] = {l.block_execute, l.end_loop, l.can_loop, l.parse_operand, l.return_value, l.party_forward,
                                  l.raw_index};
    std::uint64_t h = 0xCBF29CE484222325ULL;
    for (int f = 0; f < 7; ++f) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(vas[f] + delta));
        for (std::uint32_t i = 0; i < kHashedSizes[f]; ++i) h = (h ^ p[i]) * 0x100000001B3ULL;
    }
    return h;
}

}  // namespace detail

// Each address of `l` moved by `delta` (the tests map the exe elsewhere).
inline Layout relocated(Layout l, std::uint64_t delta) {
    for (std::uint64_t* a : {&l.skip_statement, &l.script_error, &l.game, &l.mission, &l.cur_call_stack, &l.show_sim_stats, &l.sim_stats,
                             &l.profiling, &l.timer_initialized, &l.parser_error_msg, &l.zero_init_locals, &l.script_manager,
                             &l.basic_game, &l.param_error_fmt, &l.block_execute, &l.end_loop, &l.can_loop, &l.parse_operand,
                             &l.return_value, &l.party_forward, &l.raw_index, &l.start_loop, &l.print, &l.script_error_fn,
                             &l.stop_profiling, &l.stmt_execute}) {
        *a += delta;
    }
    return l;
}

// This build's layout, or null. `pdb_va(name)` gives a PDB public's VA (0: missing); the image's
// bytes are read at their VA (+ `delta`).
inline const Layout* select(const std::function<std::uint64_t(const char*)>& pdb_va, std::uint64_t delta = 0) {
    for (const Layout& l : kBuilds) {
        if (pdb_va("?g_skipStatement@@3HA") != l.skip_statement || pdb_va("?g_scriptError@@3_NA") != l.script_error ||
            pdb_va("?g_game@@3PEAVmbGame@@EA") != l.game || pdb_va("?g_mission@@3PEAVmbMission@@EA") != l.mission ||
            pdb_va("?g_curCallStack@@3PEAVmbCallStack@@EA") != l.cur_call_stack ||
            pdb_va("?bShowSimulationStats@General@rglConfig@@2_NA") != l.show_sim_stats ||
            pdb_va("?g_simulationStats@@3VmbSimulationStats@@A") != l.sim_stats ||
            pdb_va("?g_profiling@@3VWSEProfiling@@A") != l.profiling || pdb_va("?m_bTimerInitialized@@3HA") != l.timer_initialized ||
            pdb_va("?m_Instance@ParserErrorMsg@mu@@0V12@B") != l.parser_error_msg ||
            pdb_va("?bLocalVariablesZeroInitialization@General@rglConfig@@2_NA") != l.zero_init_locals ||
            pdb_va("?g_scriptManager@@3VmbScriptManager@@A") != l.script_manager ||
            pdb_va("?g_basicGame@@3VmbBasicGame@@A") != l.basic_game ||
            pdb_va("?execute@mbStatementBlock@@QEAA_NHHHPEA_JPEAVmbCallStack@@@Z") != l.block_execute ||
            pdb_va("?endLoop@mbStatementBlock@@QEAAXPEA_JAEAVmbLoopManager@@AEAH@Z") != l.end_loop ||
            pdb_va("?canLoop@mbStatementBlock@@QEAA_NPEA_JAEAVmbLoopManager@@@Z") != l.can_loop ||
            pdb_va("?parseOperand@mbStatement@@QEAA_JPEA_JHAEAH@Z") != l.parse_operand ||
            pdb_va("?returnValue@mbStatement@@QEAAXPEA_JAEB_J@Z") != l.return_value ||
            pdb_va("?forward@?$rglHashVector@VmbParty@@@@QEBAXAEAH@Z") != l.party_forward ||
            pdb_va("?getRawIndex@?$rglHashVector@VmbParty@@@@QEBA?BHH@Z") != l.raw_index ||
            pdb_va("?startLoop@mbStatementBlock@@QEAAXPEA_JAEAVmbLoopManager@@AEAH@Z") != l.start_loop ||
            pdb_va("?print@mbCallStack@@QEAAXXZ") != l.print || pdb_va("?mbScriptError@@YAXPEBDZZ") != l.script_error_fn ||
            pdb_va("?StopProfilingBlock@WSEProfiling@@QEAAXH@Z") != l.stop_profiling ||
            pdb_va("?execute@mbStatement@@QEAA_NPEA_JH_N@Z") != l.stmt_execute) {
            continue;
        }
        if (detail::code_hash(l, delta) == l.code_hash) return &l;
    }
    return nullptr;
}

class StatementBlocks {
public:
    Layout layout{};
    bool on = false;
    GuestFn orig = nullptr;   // the translated mbStatementBlock::execute (whole-block fallback)
    GuestFn entry = nullptr;  // what a guest call of mbStatementBlock::execute reaches (call_script)
    GuestFn stmt = nullptr;   // what a guest call of mbStatement::execute reaches (hooks, fast path)
    // The translated helpers, called as the retail block calls them.
    GuestFn start_loop = nullptr;
    GuestFn end_loop = nullptr;
    GuestFn print = nullptr;
    GuestFn script_error = nullptr;
    GuestFn return_value = nullptr;
    GuestFn stop_profiling = nullptr;

    // Fills the helpers from `find(va)` (the translated functions); false when one is missing.
    bool resolve(const std::function<GuestFn(std::uint64_t)>& find) {
        game_build::own_has_trigger = find(game_build::current().has_trigger);
        start_loop = find(layout.start_loop);
        end_loop = find(layout.end_loop);
        print = find(layout.print);
        script_error = find(layout.script_error_fn);
        return_value = find(layout.return_value);
        stop_profiling = find(layout.stop_profiling);
        return start_loop != nullptr && end_loop != nullptr && print != nullptr && script_error != nullptr &&
               return_value != nullptr && stop_profiling != nullptr;
    }

    // The override of mbStatementBlock::execute(this = rcx, edx, depth = r8d, params count = r9d,
    // params = [rsp+0x28], mbCallStack* = [rsp+0x30]) -> bool.
    void execute(CpuState* s) {
        const std::uint64_t blk = s->gpr[1];
        const std::uint64_t rsp = s->gpr[4];
        const Layout& L = layout;
        // 0x1401F6BEE..0x1401F6E48: profiling, pool growth, analyze and the Lua hook, decided first.
        if (!on || detail::rd<std::uint8_t>(blk + 0xC) == 0 || detail::rd<std::int32_t>(blk + 0x14) != -2 ||
            detail::rd<std::uint8_t>(L.profiling) != 0 ||
            detail::rd<std::int32_t>(L.pool_index()) >=
                static_cast<std::int32_t>(static_cast<std::int64_t>(detail::rd<std::uint64_t>(L.pool_locals() + 8) -
                                                                    detail::rd<std::uint64_t>(L.pool_locals())) >> 3)) {
            orig(s);
            return;
        }
        Frame f;
        f.blk = blk;
        f.arg = static_cast<std::uint32_t>(s->gpr[2]);
        f.depth = static_cast<std::int32_t>(s->gpr[8]);
        f.nparams = static_cast<std::int32_t>(s->gpr[9]);
        f.params = detail::rd<std::uint64_t>(rsp + 0x28);
        // Below the caller's stack: the outgoing calls' area (0x40), call_script's operands
        // (0x100), a call stack when the caller passes none (sizeof(mbCallStack) = 0xC18).
        f.sp = (rsp - 0xD60) & ~std::uint64_t{15};
        bool ret = false;
        // A guest exception raised under this block is searched for in the block's callers, as
        // through the original's frame (it has no handler of its own).
        CpuState caller = *s;
        caller.rip = detail::rd<std::uint64_t>(rsp);
        caller.gpr[4] = rsp + 8;
        const seh::Exceptions::HostFrame frame(caller);
        if (!run(s, f, detail::rd<std::uint64_t>(rsp + 0x30), ret)) return;  // an exception is unwinding
        s->gpr[4] = rsp;
        win64_return(*s, ret ? 1U : 0U);
    }

private:
    struct Frame {
        std::uint64_t blk = 0;
        std::uint32_t arg = 0;  // edx, passed on to every statement and called script
        std::int32_t depth = 0;
        std::int32_t nparams = 0;
        std::uint64_t params = 0;
        std::uint64_t sp = 0;  // the guest rsp of the calls made from here (16-aligned)
        std::uint64_t i_slot() const { return sp + 0x38; }
        std::uint64_t args() const { return sp + 0x40; }
        std::uint64_t own_call_stack() const { return sp + 0x140; }
    };

    // A Win64 call of a guest function from here; false when an exception is unwinding past it.
    static bool call(CpuState* s, GuestFn fn, std::uint64_t sp, std::uint64_t a, std::uint64_t b, std::uint64_t c,
                     std::uint64_t d) {
        s->gpr[1] = a;
        s->gpr[2] = b;
        s->gpr[8] = c;
        s->gpr[9] = d;
        detail::wr<std::uint64_t>(sp - 8, Runtime::kCallbackReturn);
        s->gpr[4] = sp - 8;
        fn(s);
        return s->unwind_rsp == 0;
    }

    // `parseOperand` (0x1401C61F0): tag 1 a register, 2 a global variable (0 outside the
    // vector), 17 a local variable; any other tag or an operand <= 0 is the value itself.
    std::int64_t operand(std::uint64_t st, std::uint64_t locals, int i) const {
        const auto raw = detail::rd<std::int64_t>(st + 8 + 8ULL * static_cast<unsigned>(i));
        if (raw <= 0) return raw;
        const int tag = static_cast<int>((raw >> 56) & 0x7F);
        const std::int64_t val = raw & 0x00FFFFFFFFFFFFFFLL;
        const auto idx = static_cast<std::int32_t>(val);
        if (tag == 1) return detail::rd<std::int64_t>(layout.registers() + 8 * static_cast<std::int64_t>(idx));
        if (tag == 2) {
            const auto begin = detail::rd<std::uint64_t>(layout.globals_vec());
            const auto n = static_cast<std::int32_t>(static_cast<std::int64_t>(detail::rd<std::uint64_t>(layout.globals_vec() + 8) - begin) >> 3);
            if (idx < 0 || idx >= n) return 0;
            return detail::rd<std::int64_t>(begin + 8ULL * static_cast<std::uint32_t>(idx));
        }
        if (tag == 17) return detail::rd<std::int64_t>(locals + 8 * static_cast<std::int64_t>(idx));
        return val;
    }

    // The lvalue of `st` (operand 0) for `returnValue` (0x1401C6280) and endLoop: a register or a
    // local variable; 0 for a global variable (`mbSlots::set` may grow the vector) or an error.
    std::uint64_t lvalue(std::uint64_t st, std::uint64_t locals) const {
        const int tag = detail::rd<std::uint8_t>(st + 0xF) & 0x7F;
        const auto idx = static_cast<std::int64_t>(detail::rd<std::int32_t>(st + 8));
        if (tag == 1) return layout.registers() + 8 * idx;
        if (tag == 17) return locals + 8 * idx;
        return 0;
    }

    // `rglHashVector<mbParty>::getRawIndex` (0x140085710): the direct slot, then linear probing by
    // 0x4F over 0x2717 slots, 1000 probes; -1 when not found.
    static std::int32_t raw_index(std::uint64_t hv, std::int32_t id) {
        constexpr std::int32_t kSlots = 0x2717;
        if (id < kSlots && detail::rd<std::int32_t>(hv + 8 * static_cast<std::int64_t>(id)) == id) {
            return detail::rd<std::int32_t>(hv + 8 * static_cast<std::int64_t>(id) + 4);
        }
        std::int32_t h = id % kSlots;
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

    // `rglHashVector<mbParty>::forward` (0x140085680): the next active party after `id` (by raw
    // index; 0x5810-byte parties in chunks of 16), or the id count when there is none.
    static std::int32_t party_forward(std::uint64_t hv, std::int32_t id) {
        const std::int32_t n = detail::rd<std::int32_t>(hv + 0x138BC);
        const auto chunks = detail::rd<std::uint64_t>(hv + 0x138D8);
        for (std::int32_t r = raw_index(hv, id) + 1; r < n; ++r) {
            const std::uint64_t p = detail::rd<std::uint64_t>(chunks + 8 * static_cast<std::int64_t>(r >> 4)) +
                                    static_cast<std::uint64_t>(r & 0xF) * 0x5810ULL;
            if (detail::rd<std::int32_t>(p + 8) == 1) return detail::rd<std::int32_t>(p + 0xC);
        }
        return detail::rd<std::int32_t>(hv + 0x138F0);
    }

    // `mbStatementBlock::endLoop` (0x1401F7A90) with its `canLoop` (0x1401F8080) for try_begin,
    // try_for_range, try_for_range_backwards, try_for_parties and plain try_for_agents (<= 1
    // operand, no radius/grid filter) into a register or local; false (nothing changed) for the
    // other loops, left to the translated endLoop.
    bool end_loop_here(std::uint64_t blk, std::uint64_t locals, std::uint64_t lm, std::int32_t& i) const {
        const std::int32_t n = detail::rd<std::int32_t>(lm + 0x1C00);
        if (n == 0) {
            ++i;
            return true;
        }
        const std::uint64_t e = lm + 0x38 * static_cast<std::int64_t>(n - 1);  // mbLoop: +0 start, +4 value
        const std::uint64_t st = detail::rd<std::uint64_t>(blk) + 0x110 * static_cast<std::int64_t>(detail::rd<std::int32_t>(e));
        const std::uint32_t w = detail::rd<std::uint32_t>(st);  // the whole word, as its jump table
        switch (w) {
            case 4:
            case 5:  // try_begin: popped
                ++i;
                if (n > 0) detail::wr<std::int32_t>(lm + 0x1C00, n - 1);
                return true;
            case 6:
            case 7:
            case 11: break;
            case 12:  // try_for_agents: native for plain 1-operand form; radius/grid form goes to game
                if (detail::rd<std::int32_t>(st + 4) > 1) return false;
                break;
            case 16:
            case 17:
            case 18: return false;
            default: ++i; return true;  // nothing else
        }
        const std::uint64_t dst = lvalue(st, locals);
        if (dst == 0 || (w == 11 && detail::rd<std::uint64_t>(layout.game) == 0)) return false;
        if (w == 12) {
            if (detail::rd<std::uint64_t>(layout.mission) == 0 ||
                static_cast<std::int32_t>(detail::rd<std::int32_t>(e + 4)) < -1) {
                return false;
            }
        }
        ++i;
        auto v = static_cast<std::uint32_t>(detail::rd<std::int32_t>(e + 4));
        bool can = false;
        if (w == 6) {  // try_for_range: value < operand 2
            ++v;
            detail::wr<std::uint32_t>(e + 4, v);
            can = static_cast<std::int64_t>(static_cast<std::int32_t>(v)) < operand(st, locals, 2);
        } else if (w == 7) {  // try_for_range_backwards: value >= operand 1
            --v;
            detail::wr<std::uint32_t>(e + 4, v);
            can = static_cast<std::int64_t>(static_cast<std::int32_t>(v)) >= operand(st, locals, 1);
        } else if (w == 11) {  // try_for_parties: the next party, below the id count (g_game+0x13DE8)
            const std::uint64_t g = detail::rd<std::uint64_t>(layout.game);
            v = static_cast<std::uint32_t>(party_forward(g + 0x4F8, static_cast<std::int32_t>(v)));
            detail::wr<std::uint32_t>(e + 4, v);
            can = static_cast<std::int32_t>(v) < detail::rd<std::int32_t>(g + 0x13DE8);
        } else {  // try_for_agents (0x1401F7B9C / 0x1401FE45C): next active agent slot below m+8
            const std::uint64_t m = detail::rd<std::uint64_t>(layout.mission);
            std::int32_t vi = static_cast<std::int32_t>(v) + 1;
            const std::int32_t n_agents = detail::rd<std::int32_t>(m + 8);
            if (vi < n_agents) {
                const std::uint64_t chunks = detail::rd<std::uint64_t>(m + 0x28);
                while (vi < n_agents) {
                    const std::uint64_t a =
                        detail::rd<std::uint64_t>(chunks + 8ULL * static_cast<std::uint32_t>(vi >> 4)) +
                        static_cast<std::uint64_t>(vi & 0xF) * layout.agent_size;
                    if (detail::rd<std::int32_t>(a + 8) != 0) break;
                    ++vi;
                }
            }
            v = static_cast<std::uint32_t>(vi);
            detail::wr<std::uint32_t>(e + 4, v);
            can = vi < n_agents;
        }
        if (can) {
            detail::wr<std::int64_t>(dst, static_cast<std::int32_t>(v));
            i = detail::rd<std::int32_t>(e) + 1;
        } else {
            const std::int32_t c = detail::rd<std::int32_t>(lm + 0x1C00);
            if (c > 0) detail::wr<std::int32_t>(lm + 0x1C00, c - 1);
        }
        return true;
    }

    // The block (0x1401F6B50 from its call stack push to its pool release); false when an
    // exception is unwinding past a call (the translated frame returns at once too).
    bool run(CpuState* s, const Frame& f, std::uint64_t cs_arg, bool& ret) {
        const Layout& L = layout;
        const std::uint64_t blk = f.blk;
        std::uint64_t cs = cs_arg;
        if (cs == 0) {
            cs = f.own_call_stack();
            detail::wr<std::int32_t>(cs, 0);
        }
        // mbCallStack: +0 depth, +8 blocks[257], +0x810 statement numbers[257], +0xC14 the statement now.
        detail::wr<std::uint64_t>(L.cur_call_stack, cs);
        const std::int32_t d = detail::rd<std::int32_t>(cs);
        detail::wr<std::uint64_t>(cs + 8 + 8 * static_cast<std::int64_t>(d), blk);
        detail::wr<std::int32_t>(cs + 0x810 + 4 * static_cast<std::int64_t>(d), detail::rd<std::int32_t>(cs + 0xC14));
        detail::wr<std::int32_t>(cs, d + 1);
        detail::wr<std::int32_t>(cs + 0xC14, -1);
        if (detail::rd<std::uint8_t>(L.show_sim_stats) != 0) {
            detail::wr<double>(L.sim_stats + 0xE0, detail::rd<double>(L.sim_stats + 0xE0) + 1.0);
        }
        const std::int32_t pool = detail::rd<std::int32_t>(L.pool_index());
        detail::wr<std::uint8_t>(L.script_error, 0);
        detail::wr<std::int32_t>(L.pool_index(), pool + 1);
        const std::uint64_t locals = detail::rd<std::uint64_t>(detail::rd<std::uint64_t>(L.pool_locals()) + 8 * static_cast<std::int64_t>(pool));
        const std::uint64_t lm = detail::rd<std::uint64_t>(detail::rd<std::uint64_t>(L.pool_loops()) + 8 * static_cast<std::int64_t>(pool));
        if (detail::rd<std::uint8_t>(L.zero_init_locals) != 0) {
            std::int32_t n = detail::rd<std::int32_t>(blk + 0x10);
            n = n < 0x20 ? 0x20 : (n > 0x400 ? 0x400 : n);
            std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(locals)), 0, 8U * static_cast<std::uint32_t>(n));
        }
        detail::wr<std::int32_t>(lm + 0x1C00, 0);
        detail::wr<std::int32_t>(L.skip_statement, 0);

        ret = true;
        bool else_flag = true;  // false after a failed condition: the next else_try is entered
        std::int32_t i = 0;
        if (detail::rd<std::int32_t>(blk + 8) > 0) {
            for (;;) {
                detail::wr<std::int32_t>(cs + 0xC14, i);
                const std::uint64_t stmts = detail::rd<std::uint64_t>(blk);
                const std::uint64_t st = stmts + 0x110 * static_cast<std::int64_t>(i);
                const std::uint32_t w = detail::rd<std::uint32_t>(st);
                const std::uint32_t op = w & 0x0FFFFFFFU;
                bool last = true;  // the condition the block returns outside any try
                if (op != 1 && op < 0x15) {
                    // Control words, compared whole (a flagged one starts a loop).
                    if (w == 8 || w == 9) {  // break_loop / continue_loop: the innermost loop (not a try_begin)
                        bool found = false;
                        for (std::int32_t c = detail::rd<std::int32_t>(lm + 0x1C00) - 1; c >= 0 && !found; --c) {
                            const std::uint64_t ls = stmts + 0x110 * static_cast<std::int64_t>(detail::rd<std::int32_t>(lm + 0x38 * static_cast<std::int64_t>(c)));
                            if (detail::rd<std::uint32_t>(ls) != 4) {
                                i = detail::rd<std::int32_t>(ls + 0x108);
                                detail::wr<std::int32_t>(lm + 0x1C00, w == 8 ? c : c + 1);
                                found = true;
                            }
                        }
                        if (w == 8 || !found) ++i;  // break: past the loop's try_end; continue: at it
                    } else if (w == 3) {  // try_end
                        else_flag = true;
                        if (!end_loop_here(blk, locals, lm, i)) {
                            detail::wr<std::int32_t>(f.i_slot(), i);
                            if (!call(s, end_loop, f.sp, blk, locals, lm, f.i_slot())) return false;
                            i = detail::rd<std::int32_t>(f.i_slot());
                        }
                    } else if (w == 4) {  // try_begin
                        else_flag = true;
                        const std::int32_t c = detail::rd<std::int32_t>(lm + 0x1C00);
                        if (static_cast<std::uint32_t>(c) <= 0x7FU) {
                            detail::wr<std::int32_t>(lm + 0x38 * static_cast<std::int64_t>(c), i);
                            detail::wr<std::int32_t>(lm + 0x38 * static_cast<std::int64_t>(c) + 4, 0);
                            detail::wr<std::int32_t>(lm + 0x1C00, c + 1);
                        }
                        ++i;
                    } else if (w == 5) {  // else_try
                        if (else_flag) {
                            i = detail::rd<std::int32_t>(st + 0x108);
                        } else {
                            else_flag = true;
                            ++i;
                        }
                    } else {  // try_for_*: the translated startLoop
                        else_flag = true;
                        detail::wr<std::int32_t>(f.i_slot(), i);
                        if (!call(s, start_loop, f.sp, blk, locals, lm, f.i_slot())) return false;
                        i = detail::rd<std::int32_t>(f.i_slot());
                    }
                } else if (op >= 0x1E || op == 1) {
                    bool r = false;
                    bool bad_script = false;
                    if (op != 1) {  // an operation: mbStatement::execute(st, locals, edx, false)
                        if (!call(s, stmt, f.sp, st, locals, f.arg, 0)) return false;
                        r = (s->gpr[0] & 0xFFU) != 0;
                    } else {  // call_script (0x1401F712E): script id, then its parameters
                        const auto id32 = static_cast<std::int32_t>(operand(st, locals, 0));
                        bad_script = id32 < 0 || id32 >= detail::rd<std::int32_t>(L.script_manager + 8) || f.depth >= 0x100;
                        if (bad_script) {
                            r = false;  // no such script, or 256 deep: fails without touching else_try
                        } else {
                            const std::int32_t n_ops = detail::rd<std::int32_t>(st + 4);
                            for (std::int32_t k = 1; k < n_ops && k <= 32; ++k) {
                                detail::wr<std::int64_t>(f.args() + 8 * static_cast<std::int64_t>(k - 1), operand(st, locals, k));
                            }
                            detail::wr<std::uint64_t>(f.sp + 0x20, f.args());
                            detail::wr<std::uint64_t>(f.sp + 0x28, cs);
                            const std::uint64_t script = detail::rd<std::uint64_t>(L.script_manager) + 0x50 + 0xB0 * static_cast<std::int64_t>(id32);
                            if (!call(s, entry, f.sp, script, f.arg, static_cast<std::uint32_t>(f.depth + 1),
                                      static_cast<std::uint32_t>(n_ops - 1))) {
                                return false;
                            }
                            r = (s->gpr[0] & 0xFFU) != 0;
                        }
                    }
                    last = r;
                    if (r) {
                        ++i;
                    } else {
                        i = detail::rd<std::int32_t>(st + 0x108);
                        if (!bad_script) else_flag = false;
                    }
                } else if (op <= 0x17) {  // store_script_param_1, _2, store_script_param
                    std::int32_t k = op == 0x15 ? 0 : 1;
                    auto bad = static_cast<std::int32_t>(op - 0x15U);
                    if (op == 0x17) {  // the error names the index asked for (0x1401F7390)
                        k = static_cast<std::int32_t>(static_cast<std::uint32_t>(operand(st, locals, 1)) - 1U);
                        bad = k;
                    }
                    if (k < 0 || k >= f.nparams) {
                        if (!call(s, script_error, f.sp, L.param_error_fmt, static_cast<std::uint32_t>(bad), 0, 0)) return false;
                    } else {
                        const std::uint64_t src = f.params + 8 * static_cast<std::int64_t>(k);
                        if (const std::uint64_t dst = lvalue(st, locals); dst != 0) {
                            detail::wr<std::int64_t>(dst, detail::rd<std::int64_t>(src));
                        } else if (!call(s, return_value, f.sp, st, locals, src, 0)) {
                            return false;
                        }
                    }
                    ++i;
                } else {
                    ++i;  // 0x18..0x1D: nothing
                }
                if (detail::rd<std::int32_t>(lm + 0x1C00) == 0) ret = last;
                if (detail::rd<std::uint8_t>(L.script_error) != 0) {
                    if (!call(s, print, f.sp, cs, 0, 0, 0)) return false;
                    detail::wr<std::uint8_t>(L.script_error, 0);
                }
                if (!ret || i >= detail::rd<std::int32_t>(blk + 8)) break;
            }
        }
        // 0x1401F73CE: pop the call stack, the profiling block, the pool.
        const std::int32_t depth_now = detail::rd<std::int32_t>(cs) - 1;
        detail::wr<std::int32_t>(cs, depth_now);
        const std::uint64_t cur = depth_now <= 0 ? 0 : detail::rd<std::uint64_t>(L.cur_call_stack);
        detail::wr<std::uint64_t>(L.cur_call_stack, cur);
        if (detail::rd<std::uint8_t>(L.profiling) != 0 &&
            !call(s, stop_profiling, f.sp, cur, static_cast<std::uint32_t>(f.depth), 0, 0)) {
            return false;
        }
        detail::wr<std::int32_t>(L.pool_index(), detail::rd<std::int32_t>(L.pool_index()) - 1);
        return true;
    }
};

}  // namespace wse::recomp::script_block
