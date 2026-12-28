// Internal context of the R1 lifter, shared by the instruction-family files
// (`lift_r1_int.cpp`, `lift_r1_sse.cpp`, `lift_r1_string.cpp`). Includes LLVM headers.
//
// Conventions every family follows:
// - Operands are read and written through `read()` / `write()` with Zydis operand sizes; a
//   32-bit GPR write zero-extends, 8/16-bit writes merge, AH..BH are bits 8..15.
// - Flags live in i1 slots (`flag()` / `set_flag()`); helpers compute them exactly as x86 does.
//   AF is computed by the arithmetic helpers; families that leave a flag undefined by the SDM
//   may leave it unchanged.
// - XMM registers are `<16 x i8>`-sized i128 slots (`xmm()` / `set_xmm()`); MXCSR is in state.
// - A family returns `Lifted::yes` after emitting the instruction, `Lifted::not_mine` when it
//   does not handle the mnemonic (the next family is tried), or `Lifted::unsupported` with a
//   reason in `why` (the instruction becomes a call to the `unsupported` hook).
// - Families never emit terminators; control flow belongs to `lift_r1.cpp`.

#pragma once

#include <cstdint>
#include <map>
#include <string>

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Module.h>

#include "discover.h"
#include "lift_r1.h"
#include "wse/recomp/cpu_state.h"

namespace wse::recomp::r1 {

enum class Lifted { yes, not_mine, unsupported };

// How a guest memory access is ordered (`docs/RECOMP_PLAN.md` "R3 design"): `stack` accesses stay
// plain; `shared` ones keep x86's TSO order on a weak CPU; `automatic` takes the kind from the most
// recent `address()` (an `rsp`-based operand is `stack`).
enum class Mem { automatic, stack, shared };

enum Flag : int { CF = 0, PF, AF, ZF, SF, OF, DF, kFlagCount };

class Ctx {
public:
    Ctx(llvm::Module& m, llvm::Function* f, const DFunction& fn, const ImageInfo& image);

    llvm::LLVMContext& C;
    llvm::Module& M;
    llvm::IRBuilder<> B;
    llvm::Function* F;
    const DFunction& fn;
    const ImageInfo& image;
    llvm::Value* state = nullptr;
    std::string why;  // reason for Lifted::unsupported

    // --- types ---------------------------------------------------------------------------
    llvm::IntegerType* ity(unsigned bits) { return B.getIntNTy(bits); }
    llvm::Type* i128() { return B.getInt128Ty(); }
    llvm::FixedVectorType* v2i64() { return llvm::FixedVectorType::get(B.getInt64Ty(), 2); }
    llvm::Type* ptr() { return llvm::PointerType::getUnqual(C); }

    // --- registers -----------------------------------------------------------------------
    // GPR of any width (AL..R15Q, AH..BH). Returns an iN of the register's width.
    llvm::Value* gpr(ZydisRegister r);
    void set_gpr(ZydisRegister r, llvm::Value* v);
    llvm::Value* gpr64(int index);
    void set_gpr64(int index, llvm::Value* v);
    static int gpr_index(ZydisRegister r);  // 0..15, or -1 when not a GPR
    llvm::Value* xmm_vec(int index);         // native <2 x i64> (stays in NEON v0..v31 on AArch64)
    llvm::Value* xmm(int index);             // i128 view of xmm_vec(index)
    void set_xmm(int index, llvm::Value* v); // accepts 128-bit vector or integer (zero-extended)
    static int xmm_index(ZydisRegister r);   // 0..15, or -1

    // --- flags ---------------------------------------------------------------------------
    llvm::Value* flag(Flag f);
    void set_flag(Flag f, llvm::Value* v);
    void set_szp(llvm::Value* result);  // ZF SF PF of a result of any width
    void set_add_flags(llvm::Value* a, llvm::Value* b, llvm::Value* r, llvm::Value* carry_in = nullptr);
    void set_sub_flags(llvm::Value* a, llvm::Value* b, llvm::Value* r, llvm::Value* borrow_in = nullptr);
    void set_logic_flags(llvm::Value* r);  // CF = OF = 0, AF unchanged (undefined), SZP
    // x86 condition of a Jcc / SETcc / CMOVcc mnemonic (the condition code in the opcode).
    llvm::Value* condition(ZydisMnemonic m);

    // --- operands ------------------------------------------------------------------------
    llvm::Value* address(const DInsn& d, const ZydisDecodedOperand& o);  // i64 effective address
    llvm::Value* host_ptr(llvm::Value* addr64);
    llvm::Value* load(llvm::Value* addr64, unsigned bits, Mem kind = Mem::automatic);
    llvm::Value* load_vec128(llvm::Value* addr64, Mem kind = Mem::automatic);
    void store(llvm::Value* addr64, llvm::Value* v, Mem kind = Mem::automatic);
    bool last_address_stack = false;     // set by `address()`, read by the next automatic access
    bool last_address_readonly = false;  // set by `address()` for RIP-relative loads in read-only PE sections
    bool fn_relaxed_tso = false;         // true when this function omits per-access TSO fences
    // A relaxed shared access is volatile only where that matters (`load`): inside a loop with
    // no call (a spin on a flag another thread sets, a counter another thread polls), or in a
    // function that can resume after an exception (its memory must be as the x86 code left it
    // at any faulting instruction). Elsewhere it is a plain access LLVM may combine, hoist past
    // other plain accesses, pair (LDP/STP) and vectorise: a call in the loop already makes LLVM
    // load again after it, since the call may write any memory.
    bool in_spin_loop = false;
    bool keep_volatile = false;
    [[nodiscard]] bool volatile_shared() const { return in_spin_loop || keep_volatile; }
    bool rbp_is_frame_ptr = false;       // true when `rbp` is a stable frame pointer in this function
    bool is_fast_abi = false;            // true when lifting a register-passing `wse_fast_<va>` body
    // GPRs a register-passing body receives and returns: rax, rcx, rdx, rsp, r8-r11.
    static constexpr std::uint16_t kFastGprMask = (1U << 0) | (1U << 1) | (1U << 2) | (1U << 4) | (1U << 8) |
                                                  (1U << 9) | (1U << 10) | (1U << 11);
    // Whether flush()/reload() carry this register (a fast body leaves the caller's others alone).
    [[nodiscard]] bool owns_gpr(int r) const;
    [[nodiscard]] bool owns_xmm(int r) const;
    std::uint16_t stack_reg_mask = (1U << 4);  // bitmask of GPRs currently holding stack-derived pointers
    // Operand `i` as an iN of its size (immediates are truncated/sign-extended per Zydis).
    llvm::Value* read(const DInsn& d, int i);
    // Writes `v` (any int width, truncated/extended to the operand's size) to operand `i`.
    void write(const DInsn& d, int i, llvm::Value* v);
    unsigned bits(const DInsn& d, int i) const { return d.ops[i].size; }

    // --- state and hooks ------------------------------------------------------------------
    llvm::Value* state_ptr(std::size_t offset);
    void flush();   // slots -> CpuState (before anything that may read or change the state)
    void reload();  // CpuState -> slots (after it)
    // Only the registers in `mask` (bit r: GPR r, bit 16 + r: xmm r), and the flags.
    // `arith_flags` false: CF PF AF ZF SF OF stay in their slots (DF always travels). The Win64
    // calling convention leaves those six undefined across a call, so a call between functions
    // that keep the convention need not store or load them (`guest_call`, `ret`).
    void flush(std::uint32_t mask, bool arith_flags = true);
    void reload(std::uint32_t mask, bool arith_flags = true);
    // The registers this function can read or write (`function_register_mask`, same bits as
    // `mask`). flush()/reload() carry only these: a register the function never names keeps its
    // value in CpuState the whole time, where callees and the caller read it.
    std::uint32_t used_regs = 0xFFFFFFFFU;
    // This function keeps the Win64 contract (`ImageInfo::abi_keepers`): its `ret` leaves the
    // arithmetic flags out (its callers do not read them).
    bool abi_keeper = false;
    // What a direct call to a function in `ImageInfo::abi_keepers` stores and reloads: the
    // volatile registers, rsp and this function's frame register (set in `lift_body`).
    std::uint32_t abi_call_mask = 0xFFFFFFFFU;
    // The resume path after a restore that names every register (`Seh::kUnwindFullContext`):
    // reloads them all, where `resume` keeps this frame's nonvolatile values.
    llvm::BasicBlock* resume_full = nullptr;
    // Calls hook `offset` of `RuntimeHooks` (`offsetof`) with (state, extra args...).
    llvm::CallInst* call_hook(std::size_t offset, llvm::ArrayRef<llvm::Value*> extra,
                              llvm::ArrayRef<llvm::Type*> extra_types, llvm::Type* ret = nullptr);
    // hook + unreachable; `store_registers` false when the CpuState already holds the right ones
    void emit_unsupported(std::uint64_t va, const std::string& what, bool store_registers = true);

    // Slots, created in the entry block.
    llvm::AllocaInst* gpr_slot[16] = {};
    llvm::AllocaInst* flag_slot[kFlagCount] = {};
    llvm::AllocaInst* xmm_slot[16] = {};
};

// Instruction families (each tries one decoded instruction).
Lifted lift_int(Ctx& c, const DInsn& d);
Lifted lift_sse(Ctx& c, const DInsn& d);
Lifted lift_string(Ctx& c, const DInsn& d);

}  // namespace wse::recomp::r1
