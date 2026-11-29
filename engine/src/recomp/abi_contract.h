// Which functions keep the Win64 contract for nonvolatile registers (B1,
// `docs/PERF_AND_MEMORY_PLAN.md`): a caller of such a function need not store rbx, rbp, rsi, rdi,
// r12-r15 and xmm6-15 into the CpuState before the call nor load them after it, because the
// callee never uses their incoming values and puts every one back before it returns.
//
// Checked per function by an abstract run over its decoded instructions. Each register and each
// 8/16-byte stack slot holds "the incoming value of nonvolatile register r", "entry rsp + n", a
// constant, or something unknown. A function keeps the contract when
//   - at every `ret` and every jump out of it, each nonvolatile register holds its own incoming
//     value and rsp is back at entry rsp (the return address), and
//   - no instruction uses a nonvolatile's incoming value except to copy it whole (a save), and
//   - every direct callee it calls while a nonvolatile is still in its register (not saved) keeps
//     the contract too, as does every direct tail-jump target (`depends`, settled by
//     `abi_keepers` over the whole image).
// Measured on WSE2 v1.1.5.6 (2026-11-29): 95.9% of the exe's 11,462 functions; 97.9% of its
// 70,320 direct call sites call one of them.
//
// Why skipping those registers is safe (lift_r1.cpp, `guest_call`): the callee only saves and
// restores them, so their stale CpuState values never reach a computation; unwinding needs only
// rsp and frame registers (a caller with a frame register still stores it); a frame resumed by an
// unwind keeps its own values, which are the values at the call, as on Windows. Calls that read
// or rewrite the whole register state (setjmp, RtlCaptureContext, RtlRestoreContext, ...) go
// through imports or keep the full save.
#pragma once

#include <Zydis.h>

#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "discover.h"
#include "wse/recomp/pe_image.h"

namespace wse::recomp::abi {

inline constexpr int kRegs = 32;  // 16 GPRs, then xmm0-15
constexpr std::uint32_t bit(int i) { return 1U << static_cast<unsigned>(i); }
// rbx rbp rsi rdi r12-r15, xmm6-15
inline constexpr std::uint32_t kNonvolatile =
    bit(3) | bit(5) | bit(6) | bit(7) | bit(12) | bit(13) | bit(14) | bit(15) | (0x3FFU << 22);
// rax rcx rdx r8-r11, xmm0-5
inline constexpr std::uint32_t kVolatile = bit(0) | bit(1) | bit(2) | bit(8) | bit(9) | bit(10) | bit(11) | (0x3FU << 16);

inline int reg_index(ZydisRegister r) {
    if (r == ZYDIS_REGISTER_NONE) return -1;
    const ZydisRegister big = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, r);
    if (big >= ZYDIS_REGISTER_RAX && big <= ZYDIS_REGISTER_R15) return big - ZYDIS_REGISTER_RAX;
    if (big >= ZYDIS_REGISTER_ZMM0 && big <= ZYDIS_REGISTER_ZMM15) return 16 + (big - ZYDIS_REGISTER_ZMM0);
    if (big >= ZYDIS_REGISTER_YMM0 && big <= ZYDIS_REGISTER_YMM15) return 16 + (big - ZYDIS_REGISTER_YMM0);
    if (big >= ZYDIS_REGISTER_XMM0 && big <= ZYDIS_REGISTER_XMM15) return 16 + (big - ZYDIS_REGISTER_XMM0);
    return -1;
}
inline bool is_gpr64(ZydisRegister r) { return r >= ZYDIS_REGISTER_RAX && r <= ZYDIS_REGISTER_R15; }
inline bool is_xmm(ZydisRegister r) { return r >= ZYDIS_REGISTER_XMM0 && r <= ZYDIS_REGISTER_XMM15; }

// What a call (or a jump out of the function) does to the registers the check follows.
enum class CallKind {
    keeps,     // direct callee, import or indirect target: assumed to keep the contract
    noreturn,  // transfers elsewhere for good (RtlUnwindEx, RtlRestoreContext, longjmp, exit)
    chkstk,    // __chkstk / _alloca_probe: preserves every register but r10 and r11, no home area
    reads_context,  // reads the caller's nonvolatile registers (RtlCaptureContext, setjmp): the
                    // calling function is no keeper, so its callers store them before the call
};

// Imports that read the caller's nonvolatile registers as data. A caller that skipped storing
// them (a call to a keeper) would hand over stale CpuState copies.
inline bool import_reads_context(const std::string& name) {
    for (const char* p : {"RtlCaptureContext", "GetThreadContext", "setjmp", "_setjmp", "_setjmpex"}) {
        if (name == p) return true;
    }
    return false;
}

// Imports that never come back to the instruction after the call.
inline bool import_never_returns(const std::string& name) {
    for (const char* p : {"RtlUnwind", "RtlRestoreContext", "longjmp", "ExitProcess", "TerminateProcess", "ExitThread",
                          "FreeLibraryAndExitThread", "_exit", "abort"}) {
        if (name.find(p) != std::string::npos) return true;
    }
    return false;
}

struct Facts {
    bool ok = false;     // keeps the contract if every function in `depends` does
    std::string why;     // otherwise, the first reason it does not
    std::vector<std::uint64_t> depends;
};

namespace detail {

struct Val {
    enum Kind : std::uint8_t { unknown, incoming, stack, constant } kind = unknown;
    std::int64_t n = 0;  // register index, offset from entry rsp, or the constant
    bool operator==(const Val& o) const { return kind == o.kind && (kind == unknown || n == o.n); }
};

struct State {
    bool reached = false;
    Val r[kRegs];
    std::map<std::int64_t, Val> slot8;   // [entry rsp + off], 8 bytes
    std::map<std::int64_t, Val> slot16;  // 16-byte xmm saves

    static State entry() {
        State s;
        s.reached = true;
        for (int i = 0; i < kRegs; ++i) {
            if (((kNonvolatile >> i) & 1U) != 0U) s.r[i] = Val{Val::incoming, i};
        }
        s.r[4] = Val{Val::stack, 0};
        return s;
    }
    // Keeps only what holds on both paths; true when this state changed.
    bool meet(const State& o) {
        if (!o.reached) return false;
        if (!reached) {
            *this = o;
            return true;
        }
        bool changed = false;
        for (int i = 0; i < kRegs; ++i) {
            if (r[i].kind != Val::unknown && !(r[i] == o.r[i])) {
                r[i] = Val{};
                changed = true;
            }
        }
        for (int w = 0; w < 2; ++w) {
            auto& m = w == 0 ? slot8 : slot16;
            const auto& om = w == 0 ? o.slot8 : o.slot16;
            for (auto it = m.begin(); it != m.end();) {
                const auto f = om.find(it->first);
                if (f == om.end() || !(f->second == it->second)) {
                    it = m.erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
        }
        return changed;
    }
    void kill(std::int64_t a, std::int64_t size) {
        for (int w = 0; w < 2; ++w) {
            auto& m = w == 0 ? slot8 : slot16;
            const std::int64_t width = w == 0 ? 8 : 16;
            for (auto it = m.begin(); it != m.end();) {
                if (it->first < a + size && a < it->first + width) it = m.erase(it);
                else ++it;
            }
        }
    }
};

}  // namespace detail

// The abstract run. `classify` says what a `call`, or a `jmp` that leaves the function through a
// register or memory operand, does; direct calls to functions of the image are `keeps`, recorded
// in `depends` when they matter.
template <typename Classify>
Facts check(const DFunction& f, Classify&& classify,
            const std::set<std::uint64_t>* continuations = nullptr) {
    using detail::State;
    using detail::Val;
    Facts res;
    auto fail = [&](const char* why, std::uint64_t va) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%s at 0x%llx", why, static_cast<unsigned long long>(va));
        res.ok = false;
        res.why = buf;
        res.depends.clear();
        return res;
    };
    if (!f.error.empty()) {
        res.why = "decode error";
        return res;
    }
    if (!f.unresolved_indirect_jumps.empty()) {
        res.why = "unresolved indirect jump";
        return res;
    }
    std::vector<std::uint64_t> order;
    std::map<std::uint64_t, std::size_t> idx;
    for (const auto& [va, d] : f.insns) {
        (void)d;
        idx[va] = order.size();
        order.push_back(va);
    }
    const auto e = idx.find(f.entry);
    if (e == idx.end()) {
        res.why = "no entry";
        return res;
    }
    std::map<std::uint64_t, const JumpTable*> tables;
    for (const JumpTable& jt : f.jump_tables) tables[jt.jmp_va] = &jt;
    const std::size_t n = order.size();
    std::vector<State> in(n);
    in[e->second] = State::entry();
    std::vector<std::size_t> work{e->second};
    std::vector<char> queued(n, 0);
    queued[e->second] = 1;
    std::set<std::uint64_t> depends;

    auto mem_addr = [](const State& s, const ZydisDecodedOperand& o) -> std::optional<std::int64_t> {
        if (o.type != ZYDIS_OPERAND_TYPE_MEMORY || o.mem.index != ZYDIS_REGISTER_NONE) return std::nullopt;
        if (o.mem.segment == ZYDIS_REGISTER_FS || o.mem.segment == ZYDIS_REGISTER_GS) return std::nullopt;
        const int b = reg_index(o.mem.base);
        if (b < 0 || !is_gpr64(o.mem.base) || s.r[b].kind != Val::stack) return std::nullopt;
        return s.r[b].n + o.mem.disp.value;
    };
    auto restored = [](const State& s) -> bool {
        if (!(s.r[4] == Val{Val::stack, 0})) return false;
        for (int i = 0; i < kRegs; ++i) {
            if (((kNonvolatile >> i) & 1U) != 0U && !(s.r[i] == Val{Val::incoming, i})) return false;
        }
        return true;
    };
    // A nonvolatile register holding any incoming nonvolatile value (its own, or a copy of
    // another's) relies on the callee preserving it.
    auto nonvol_in_place = [](const State& s) -> bool {
        for (int i = 0; i < kRegs; ++i) {
            if (((kNonvolatile >> i) & 1U) != 0U && s.r[i].kind == Val::incoming) return true;
        }
        return false;
    };

    // An exception continuation (`continuations`, a catch or __except target) is reached after
    // an unwind into some call of this function, with the registers that call left (the
    // resume path reloads only volatile ones): it starts from the meet of every post-call state.
    State after_calls;
    for (;;) {
        while (!work.empty()) {
            const std::size_t i = work.back();
            work.pop_back();
            queued[i] = 0;
            State s = in[i];
            const DInsn& d = f.insns.at(order[i]);
            const auto mn = d.ins.mnemonic;
            const auto cat = d.ins.meta.category;
            const ZydisDecodedOperand* op = d.ops;
            const std::uint8_t vis = d.ins.operand_count_visible;
            auto reg_val = [&](ZydisRegister rg) -> Val {
                const int r = reg_index(rg);
                if (r < 0 || !(is_gpr64(rg) || is_xmm(rg))) return Val{};
                return s.r[r];
            };
            auto set_reg = [&](ZydisRegister rg, Val v) {
                const int r = reg_index(rg);
                if (r >= 0) s.r[r] = (is_gpr64(rg) || is_xmm(rg)) ? v : Val{};
            };
            auto all_ones = [&](const ZydisDecodedOperand& o) -> bool {
                if (o.type == ZYDIS_OPERAND_TYPE_IMMEDIATE) return o.imm.value.s == -1;
                if (o.type != ZYDIS_OPERAND_TYPE_REGISTER) return false;
                const Val v = s.r[reg_index(o.reg.value) < 0 ? 0 : reg_index(o.reg.value)];
                if (reg_index(o.reg.value) < 0 || v.kind != Val::constant) return false;
                const auto mask = o.size >= 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << o.size) - 1U);
                return (static_cast<std::uint64_t>(v.n) & mask) == mask;
            };

            // 1. Uses of an incoming nonvolatile value other than a whole copy.
            const bool same_regs = vis >= 2 && op[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                                   op[1].type == ZYDIS_OPERAND_TYPE_REGISTER && op[0].reg.value == op[1].reg.value;
            const bool write_only_idiom =
                (same_regs && (mn == ZYDIS_MNEMONIC_XOR || mn == ZYDIS_MNEMONIC_SUB || mn == ZYDIS_MNEMONIC_SBB ||
                               mn == ZYDIS_MNEMONIC_PXOR || mn == ZYDIS_MNEMONIC_XORPS || mn == ZYDIS_MNEMONIC_XORPD ||
                               mn == ZYDIS_MNEMONIC_PCMPEQB || mn == ZYDIS_MNEMONIC_PCMPEQW ||
                               mn == ZYDIS_MNEMONIC_PCMPEQD)) ||
                (mn == ZYDIS_MNEMONIC_OR && vis == 2 && all_ones(op[1])) ||
                (mn == ZYDIS_MNEMONIC_AND && vis == 2 && op[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && op[1].imm.value.s == 0);
            const bool copy = mn == ZYDIS_MNEMONIC_MOV || mn == ZYDIS_MNEMONIC_MOVAPS || mn == ZYDIS_MNEMONIC_MOVUPS ||
                              mn == ZYDIS_MNEMONIC_MOVDQA || mn == ZYDIS_MNEMONIC_MOVDQU || mn == ZYDIS_MNEMONIC_MOVAPD ||
                              mn == ZYDIS_MNEMONIC_MOVUPD || mn == ZYDIS_MNEMONIC_PUSH || mn == ZYDIS_MNEMONIC_XCHG;
            // A whole copy is a save only into a register or a stack slot this follows: `setjmp` and
            // context captures, which store the registers through a pointer, use them.
            const bool copy_to_tracked =
                copy && (mn == ZYDIS_MNEMONIC_PUSH ? s.r[4].kind == Val::stack
                                                   : (op[0].type == ZYDIS_OPERAND_TYPE_REGISTER || mem_addr(s, op[0]).has_value()));
            if (!write_only_idiom) {
                for (std::uint8_t k = 0; k < d.ins.operand_count; ++k) {
                    const ZydisDecodedOperand& o = op[k];
                    auto uses = [&](ZydisRegister rg, bool as_address) -> bool {
                        const int r = reg_index(rg);
                        if (r < 0 || r == 4 || s.r[r].kind != Val::incoming) return false;
                        return as_address || !copy_to_tracked || !(is_gpr64(rg) || is_xmm(rg));
                    };
                    if (o.type == ZYDIS_OPERAND_TYPE_REGISTER && (o.actions & ZYDIS_OPERAND_ACTION_MASK_READ) != 0 &&
                        uses(o.reg.value, false)) {
                        return fail("uses an incoming nonvolatile", d.va);
                    }
                    if (o.type == ZYDIS_OPERAND_TYPE_MEMORY && (uses(o.mem.base, true) || uses(o.mem.index, true))) {
                        return fail("addresses with an incoming nonvolatile", d.va);
                    }
                }
            }

            // 2. Transfer. Branches and returns change no register this follows.
            bool handled = cat == ZYDIS_CATEGORY_RET || cat == ZYDIS_CATEGORY_COND_BR || cat == ZYDIS_CATEGORY_UNCOND_BR;
            if (mn == ZYDIS_MNEMONIC_PUSH && vis == 1) {
                const Val v = op[0].type == ZYDIS_OPERAND_TYPE_REGISTER ? reg_val(op[0].reg.value) : Val{};
                if (s.r[4].kind == Val::stack) {
                    s.r[4].n -= 8;
                    s.kill(s.r[4].n, 8);
                    s.slot8[s.r[4].n] = v;
                }
                handled = true;
            } else if (mn == ZYDIS_MNEMONIC_POP && vis == 1) {
                Val v{};
                if (s.r[4].kind == Val::stack) {
                    const auto it = s.slot8.find(s.r[4].n);
                    if (it != s.slot8.end()) v = it->second;
                    s.r[4].n += 8;
                }
                if (op[0].type == ZYDIS_OPERAND_TYPE_REGISTER) set_reg(op[0].reg.value, v);
                handled = true;
            } else if ((mn == ZYDIS_MNEMONIC_SUB || mn == ZYDIS_MNEMONIC_ADD) && vis == 2 &&
                       op[0].type == ZYDIS_OPERAND_TYPE_REGISTER && op[0].reg.value == ZYDIS_REGISTER_RSP) {
                std::optional<std::int64_t> amount;
                if (op[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) amount = op[1].imm.value.s;
                if (op[1].type == ZYDIS_OPERAND_TYPE_REGISTER && reg_val(op[1].reg.value).kind == Val::constant) {
                    amount = reg_val(op[1].reg.value).n;  // `mov eax, N; call __chkstk; sub rsp, rax`
                }
                if (amount && s.r[4].kind == Val::stack) {
                    s.r[4].n += mn == ZYDIS_MNEMONIC_SUB ? -*amount : *amount;
                } else {
                    s.r[4] = Val{};  // until rsp is set from a frame pointer again
                }
                handled = true;
            } else if (mn == ZYDIS_MNEMONIC_LEA && vis == 2 && op[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                const auto a = mem_addr(s, op[1]);
                set_reg(op[0].reg.value, a ? Val{Val::stack, *a} : Val{});
                handled = true;
            } else if ((mn == ZYDIS_MNEMONIC_MOV || mn == ZYDIS_MNEMONIC_OR) && vis == 2 &&
                       op[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                       (op[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE || (mn == ZYDIS_MNEMONIC_OR && all_ones(op[1])))) {
                // A constant: `mov r, imm`, or `or r, -1` (32-bit writes zero-extend).
                const int r = reg_index(op[0].reg.value);
                const ZydisRegister big = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, op[0].reg.value);
                if (mn == ZYDIS_MNEMONIC_OR && !all_ones(op[1])) {
                    if (r >= 0) s.r[r] = Val{};
                } else if (r >= 0 && is_gpr64(big) && (op[0].size == 64 || op[0].size == 32)) {
                    const std::int64_t v = mn == ZYDIS_MNEMONIC_OR ? -1 : op[1].imm.value.s;
                    s.r[r] = Val{Val::constant, op[0].size == 32 ? static_cast<std::int64_t>(static_cast<std::uint32_t>(v)) : v};
                } else if (r >= 0) {
                    s.r[r] = Val{};
                }
                handled = true;
            } else if (copy && mn != ZYDIS_MNEMONIC_PUSH && mn != ZYDIS_MNEMONIC_XCHG && vis == 2) {
                if (op[0].type == ZYDIS_OPERAND_TYPE_REGISTER && op[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                    set_reg(op[0].reg.value, reg_val(op[1].reg.value));
                    handled = true;
                } else if (op[0].type == ZYDIS_OPERAND_TYPE_MEMORY && op[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                    if (const auto a = mem_addr(s, op[0])) {
                        const std::int64_t size = op[0].size / 8;
                        s.kill(*a, size);
                        if (size == 8 && is_gpr64(op[1].reg.value)) s.slot8[*a] = reg_val(op[1].reg.value);
                        if (size == 16 && is_xmm(op[1].reg.value)) s.slot16[*a] = reg_val(op[1].reg.value);
                    }
                    handled = true;
                } else if (op[0].type == ZYDIS_OPERAND_TYPE_REGISTER && op[1].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                    Val v{};
                    if (const auto a = mem_addr(s, op[1])) {
                        if (is_gpr64(op[0].reg.value) && op[1].size == 64) {
                            const auto it = s.slot8.find(*a);
                            if (it != s.slot8.end()) v = it->second;
                        } else if (is_xmm(op[0].reg.value) && op[1].size == 128) {
                            const auto it = s.slot16.find(*a);
                            if (it != s.slot16.end()) v = it->second;
                        }
                    }
                    set_reg(op[0].reg.value, v);
                    handled = true;
                }
            } else if (mn == ZYDIS_MNEMONIC_XCHG && vis == 2 && op[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                       op[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                const Val a = reg_val(op[0].reg.value);
                const Val b = reg_val(op[1].reg.value);
                set_reg(op[0].reg.value, b);
                set_reg(op[1].reg.value, a);
                handled = true;
            }
            bool path_ends = false;
            if (cat == ZYDIS_CATEGORY_CALL) {
                CallKind kind = CallKind::keeps;
                if (op[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                    const std::uint64_t t = d.next() + static_cast<std::uint64_t>(op[0].imm.value.s);
                    kind = classify(d);
                    if (kind == CallKind::keeps && nonvol_in_place(s)) depends.insert(t);
                } else {
                    kind = classify(d);
                }
                if (kind == CallKind::reads_context) return fail("calls a function that reads the caller's registers", d.va);
                path_ends = kind == CallKind::noreturn;
                for (int r = 0; r < kRegs; ++r) {
                    if (kind == CallKind::chkstk ? (r == 10 || r == 11) : ((kVolatile >> r) & 1U) != 0U) s.r[r] = Val{};
                }
                // The callee may write its 32-byte home area and below (not __chkstk).
                if (s.r[4].kind == Val::stack && kind != CallKind::chkstk) {
                    const std::int64_t top = s.r[4].n + 32;
                    for (int w = 0; w < 2; ++w) {
                        auto& m = w == 0 ? s.slot8 : s.slot16;
                        for (auto it = m.begin(); it != m.end();) {
                            if (it->first < top) it = m.erase(it);
                            else ++it;
                        }
                    }
                }
                if (kind != CallKind::chkstk) after_calls.meet(s);  // an unwind may resume after it
            } else if (!handled) {
                // Anything else: registers it writes become unknown; stack writes end saved slots.
                for (std::uint8_t k = 0; k < d.ins.operand_count; ++k) {
                    const ZydisDecodedOperand& o = op[k];
                    if (o.type == ZYDIS_OPERAND_TYPE_REGISTER && (o.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0) {
                        const int r = reg_index(o.reg.value);
                        if (r >= 0) s.r[r] = Val{};
                    } else if (o.type == ZYDIS_OPERAND_TYPE_MEMORY && (o.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0) {
                        if (const auto a = mem_addr(s, o)) s.kill(*a, o.size / 8);
                    }
                }
            }

            // 3. Successors and exits.
            std::vector<std::size_t> succ;
            if (cat == ZYDIS_CATEGORY_RET) {
                if (!restored(s)) return fail("does not restore every nonvolatile and rsp", d.va);
            } else if (cat == ZYDIS_CATEGORY_UNCOND_BR) {
                if (op[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                    const std::uint64_t t = d.next() + static_cast<std::uint64_t>(op[0].imm.value.s);
                    const auto ti = idx.find(t);
                    if (ti != idx.end()) {
                        succ.push_back(ti->second);
                    } else {  // a tail call
                        if (!restored(s)) return fail("tail-jumps before restoring", d.va);
                        depends.insert(t);
                    }
                } else if (const auto jt = tables.find(d.va); jt != tables.end()) {
                    for (const std::uint64_t t : jt->second->targets) {
                        const auto ti = idx.find(t);
                        if (ti != idx.end()) succ.push_back(ti->second);
                    }
                } else if (classify(d) == CallKind::reads_context) {
                    return fail("tail-jumps to a function that reads the caller's registers", d.va);
                } else if (classify(d) != CallKind::noreturn && !restored(s)) {
                    return fail("tail-jumps through memory or a register before restoring", d.va);
                }
            } else if (!path_ends) {
                if (cat == ZYDIS_CATEGORY_COND_BR && op[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                    const auto ti = idx.find(d.next() + static_cast<std::uint64_t>(op[0].imm.value.s));
                    if (ti != idx.end()) succ.push_back(ti->second);
                }
                const auto nx = idx.find(d.next());
                if (nx != idx.end()) succ.push_back(nx->second);
            }
            for (const std::size_t sx : succ) {
                if (in[sx].meet(s) && queued[sx] == 0) {
                    queued[sx] = 1;
                    work.push_back(sx);
                }
            }
        }
        bool seeded = false;
        if (continuations != nullptr && after_calls.reached) {
            for (const std::uint64_t cva : *continuations) {
                const auto ci = idx.find(cva);
                if (ci != idx.end() && in[ci->second].meet(after_calls) && queued[ci->second] == 0) {
                    queued[ci->second] = 1;
                    work.push_back(ci->second);
                    seeded = true;
                }
            }
        }
        if (!seeded) break;
    }
    // A `ret` reached only another way (an exception continuation) was never checked.
    for (std::size_t i = 0; i < n; ++i) {
        if (!in[i].reached && f.insns.at(order[i]).ins.meta.category == ZYDIS_CATEGORY_RET) {
            return fail("returns from code not reached from the entry", order[i]);
        }
    }
    res.ok = true;
    res.depends.assign(depends.begin(), depends.end());
    return res;
}

// The functions that keep the contract: those whose own check passed and whose `depends` all do
// (the greatest such set; a function absent from `facts` does not).
inline std::set<std::uint64_t> keepers(const std::map<std::uint64_t, Facts>& facts) {
    std::set<std::uint64_t> keep;
    for (const auto& [va, f] : facts) {
        if (f.ok) keep.insert(va);
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (auto it = keep.begin(); it != keep.end();) {
            bool all = true;
            for (const std::uint64_t dep : facts.at(*it).depends) {
                if (keep.count(dep) == 0) {
                    all = false;
                    break;
                }
            }
            if (all) {
                ++it;
            } else {
                it = keep.erase(it);
                changed = true;
            }
        }
    }
    return keep;
}

// The frame register a function's unwind info names (UNWIND_INFO.FrameRegister), or -1. `begin`
// is the function's entry RVA; `image` is mapped at `pe.image_base`.
inline int frame_register(const std::uint8_t* image, std::size_t size, const PeImage& pe, std::uint32_t begin) {
    // The range that holds `begin`: a function that starts inside another's range (hand-written
    // assembly such as LuaJIT's VM, `add_interior_resumable`) runs in that range's frame.
    const auto& fns = pe.functions;
    std::size_t lo = 0, hi = fns.size();
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (fns[mid].begin <= begin) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0 || begin >= fns[lo - 1].end) return -1;
    const std::uint32_t uw = fns[lo - 1].unwind;
    if (static_cast<std::size_t>(uw) + 4U > size) return -1;
    const int reg = image[uw + 3] & 0x0F;
    return reg == 0 ? -1 : reg;
}

}  // namespace wse::recomp::abi
