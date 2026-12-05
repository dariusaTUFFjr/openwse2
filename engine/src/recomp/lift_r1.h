// R1 lifter: Zydis-decoded x86-64 functions -> LLVM IR (`docs/RECOMP_PLAN.md` "R1 design").
//
// Public API used by the spike runner, the coverage meter and the tests. LLVM stays inside the
// `.cpp` files; the family files share `lift_r1_ctx.h`.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "discover.h"
#include "recomp_llvm.h"

namespace wse::recomp {

struct AddrRange {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};

struct ImageInfo {
    std::uint64_t base = 0;
    std::uint64_t iat_begin = 0;  // import address table range (calls through it are imports)
    std::uint64_t iat_end = 0;
    // Functions that can catch (a `.pdata` exception or termination handler): they get a resume
    // switch so an unwind can continue them at any of their blocks (`docs/RECOMP_PLAN.md` "R3").
    std::set<std::uint64_t> resumable;
    // Optional narrowed resume targets for C++ EH3 functions (`__CxxFrameHandler3` /
    // `__GSHandlerCheck_EH` without `setjmp`/`RtlCaptureContext`): `RtlUnwindEx` only ever
    // consolidates to the `catch` continuations in this set, avoiding thousands of spurious
    // resume-switch back-edges into giant functions such as `mbStatement::execute`.
    std::map<std::uint64_t, std::set<std::uint64_t>> resume_targets;
    // Non-writable PE sections (.rdata, .pdata, .rsrc): RIP-relative loads from these ranges are
    // immutable and omit TSO fences/alignment branches even under strict TSO.
    std::vector<AddrRange> readonly_ranges;
    // IAT slots of synchronization/threading imports: functions calling them stay strictly ordered.
    std::set<std::uint64_t> sync_iat_slots;
    // Functions forced to strict TSO (threading, atomics, allocators, LuaJIT).
    std::set<std::uint64_t> strict_tso_fns;
    // R9 selective TSO relaxation: non-sync functions emit plain loads/stores on AArch64.
    bool relaxed_tso = true;
    // SSE arithmetic without x86's NaN rules (which NaN of the operands comes back, the negative
    // "indefinite" NaN of an invalid operation): one native FADD/FMUL/... instead of three
    // compares and selects around each. Results differ from x86 only in a NaN's bits, never in
    // whether a value is NaN; the game's math does not read NaN bits. Off by default (the
    // differential tests compare bits); `r4_startup.cpp` turns it on for the game.
    bool fast_nan = false;
    // Cross-batch functions eligible for the R9 register-passing fast ABI (`wse_fast_<va>`).
    std::set<std::uint64_t> fast_abi_vas;
    // Functions that keep the Win64 contract for nonvolatile registers (`abi_contract.h`): a direct
    // call to one stores and reloads only the volatile registers, rsp, the flags and the caller's
    // frame register, not rbx/rbp/rsi/rdi/r12-r15/xmm6-15 (empty: every call saves everything).
    std::set<std::uint64_t> abi_keepers;
    // Frame registers named by `.pdata` unwind info (function entry -> GPR index), kept stored at
    // such calls so an unwind can find the frame.
    std::map<std::uint64_t, int> frame_regs;
    // The stack-probe helper (`__chkstk` / `_alloca_probe`, found by PDB name): a direct call to it
    // is lifted inline (`lift_r1.cpp`, `emit_chkstk_inline`), without storing and reloading the
    // caller's registers around a call.
    std::set<std::uint64_t> chkstk_vas;
};

struct LiftReport {
    std::size_t attempted = 0;
    std::size_t lifted = 0;
    // mnemonic (or reason) -> number of functions that failed on it first
    std::map<std::string, std::size_t> unsupported;
    // Instructions lifted as a run-time fault rather than failures: traps (`int3` after a
    // no-return call, `int 0x29` fast-fail, `ud2`, `hlt`) and code the fixed CPU profile does
    // not advertise (AVX/FMA/SSE4.2, behind a `cpuid` check), by reason.
    std::size_t traps = 0;
    std::map<std::string, std::size_t> gated;
};

// One module of translated functions. Each function `F` at VA `v` becomes the external symbol
// `wse_fn_<v hex>`; the module also exports `wse_fn_table` (sorted {va, fn} pairs) and
// `wse_fn_table_count` for the runtime dispatcher.
class R1Translator {
public:
    explicit R1Translator(const ImageInfo& image);
    ~R1Translator();
    R1Translator(const R1Translator&) = delete;
    R1Translator& operator=(const R1Translator&) = delete;

    [[nodiscard]] const std::string& init_error() const noexcept;

    // Declares every function that will be in this module (calls between them become direct).
    void declare(const std::vector<std::uint64_t>& entries);
    // Lifts one discovered function; on failure the function body becomes a call to the
    // `unsupported` hook at the first instruction that could not be lifted, and `why` names it.
    bool lift(const DFunction& fn, std::string* why);
    // Clones a small external leaf function into this module as an internal inline candidate.
    void add_inline_leaf(const DFunction& fn);

    // Functions translated without optimisation (LLVM `optnone`: unoptimised IR and fast code
    // generation) while the rest of the module gets `opt_level`: for functions that run rarely and
    // cost the most to optimise (`r4_startup.cpp` picks them).
    void set_light(const std::set<std::uint64_t>& vas);

    // Emits the dispatch table, optimizes and emits an object (then resets the module). With
    // `ir_hash`, it first receives the finished module's hash (`llvm_common::module_hash`); when
    // that equals `*keep_if`, the module is dropped unoptimised, `object` is left empty and the
    // call returns true (the caller keeps the object it already has for that IR).
    bool emit_object(int opt_level, std::vector<char>& object, TranslateTimings* timings,
                     std::string* error, std::string* ir_hash = nullptr, const std::string* keep_if = nullptr);

    [[nodiscard]] const LiftReport& report() const noexcept;
    // Drops the module lifted so far without emitting it (the coverage meter lifts in batches).
    void discard();
    // Time spent in `lift()` since construction (all batches).
    [[nodiscard]] double total_lift_ms() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::string r1_symbol(std::uint64_t va);
[[nodiscard]] std::string r1_fast_symbol(std::uint64_t va);
[[nodiscard]] bool is_fast_abi_eligible(const DFunction& fn, const ImageInfo& image);
// Adds `fn` to `image.resumable` when it makes calls and starts inside a `.pdata` range with an
// exception or termination handler, not at the range's start. Hand-written assembly covers many
// functions with one range (LuaJIT's VM: one entry for all of `lj_vm_*`), and its handler can
// unwind to any of their call sites (`lj_err_unwind_win`). `ranges` sorted by `begin`, as `.pdata`
// is. Call before `is_fast_abi_eligible`.
void add_interior_resumable(ImageInfo& image, const std::vector<PeFunctionRange>& ranges, const std::uint8_t* mapped,
                            std::size_t mapped_size, const DFunction& fn);

}  // namespace wse::recomp
