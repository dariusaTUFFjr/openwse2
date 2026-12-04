// Per-batch translation memory budget and leaf-inlining policy for the R4 translator.
//
// Shared by `engine/src/recomp/r4_startup.cpp` (Linux/Android/WSL translation) and
// `engine/tests/recomp_test.cpp` (host unit test gate), so any policy change is verified
// on every platform build.
//
// Background (2026-12-03, commit 7e5c7d1): promoting giant resumable functions such as
// `mbStatement::execute` (4,154 calls, ~500-case switch) into a solo `-O3` batch while
// bypassing the `weight > 1200` leaf-inlining guard cloned up to 64 `InlineHint` leaves
// across hundreds of call sites, exploding LLVM's optimizer/codegen peak RSS to 3.43 GiB
// and >37 min on a 1-thread PC phone prep. Bounding giant batches to `-O2` plus a capped
// leaf-expansion budget keeps every batch well within the 1.5 GiB per-thread memory target.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace wse::recomp {

// Target peak RSS ceiling for any single translated batch on one worker thread (~1.5 GiB).
inline constexpr std::uint64_t kPerThreadBatchRssBudgetBytes = 1500ULL * 1024ULL * 1024ULL;

// Call count threshold above which a batch is treated as "giant" for optimization & inlining.
inline constexpr std::size_t kGiantBatchCallThreshold = 1200U;
// Single resumable function call count threshold for giant resumable classification.
inline constexpr std::size_t kGiantResumableFnCalls = 1000U;

// Leaf-inlining caps for normal (-O2/-O3, <= 1200 calls) vs giant PGO-hot batches.
inline constexpr std::size_t kMaxLeavesNormalBatch = 32U;
inline constexpr std::size_t kMaxLeafExpansionNormalInsns = 6000U;
inline constexpr std::size_t kMaxSingleLeafExpansionNormalInsns = 1500U;

inline constexpr std::size_t kMaxLeavesGiantBatch = 12U;
inline constexpr std::size_t kMaxLeafExpansionGiantInsns = 1200U;
inline constexpr std::size_t kMaxSingleLeafExpansionGiantInsns = 400U;

struct LeafCandidate {
    std::uint64_t va = 0;
    std::uint64_t pgo_hits = 0;
    std::size_t call_sites_in_batch = 1;
    std::size_t insn_count = 1;

    [[nodiscard]] std::size_t expansion_insns() const noexcept {
        return call_sites_in_batch * insn_count;
    }
};

struct BatchBudgetInput {
    std::size_t optimized_calls = 0;      // calls in non-light functions in this batch
    std::size_t light_calls = 0;          // calls in `light` (-O0) functions in this batch
    std::size_t max_fn_calls = 0;         // largest single non-light function's call count
    bool has_giant_resumable = false;     // any non-light resumable function with > 1000 calls
    bool is_pgo_hot_batch = false;
    int requested_opt = 2;
    std::vector<LeafCandidate> leaf_candidates;
};

struct BatchBudgetPlan {
    int opt_level = 2;
    std::vector<std::uint64_t> selected_leaves;  // sorted ascending by VA
    std::size_t expanded_insns = 0;
    std::uint64_t estimated_rss_bytes = 0;
    bool opt_downgraded = false;
    bool leaves_capped = false;
};

// Conservative RSS estimate for translating one batch on one worker thread.
// Calibrated against WSL measurements of the retail x64 exe with LLVM 18:
// - `exe_w28` (mbStatement::execute + neighbors, ~4,500 calls, resumable, -O2, 0 leaves): 304 MiB, 26 s
// - `exe_hot_8` (mbStatement::execute, 4,154 calls, resumable, -O3 + 64 InlineHint leaves): >3,425 MiB, >37 min (OOM)
// - `exe_w8` (1,860 calls, -O2): ~770 MiB above baseline
// Peak RSS per batch, one thread, VmHWM (WSE_BATCH_RSS, WSL, 2026-12-05):
// - -O2 only: exe_w10000 4,154 calls 1,020 MiB (est 1,102); exe_w76 1,756 calls 541 (est 540);
//   exe_w0 1,418 calls 436 (est 460): 240 KiB a call holds.
// - light (-O0) functions: exe_w38 300 + 3,756 light calls 1,701 MiB; exe_w39 3,471 light calls
//   1,571 MiB. The light functions here are the giant ones (rglConfig::load), whose -O0 code
//   generation costs ~430 KiB a call, more than -O2 does for ordinary ones (the old 40 KiB
//   estimated 345 and 264 MiB: two such batches then ran together).
inline std::uint64_t estimate_batch_rss_bytes(std::size_t optimized_calls, std::size_t light_calls, int opt_level,
                                              bool has_giant_resumable, std::size_t expanded_insns) noexcept {
    constexpr std::uint64_t kKiB = 1024ULL;
    constexpr std::uint64_t kBaseBytes = 192ULL * 1024ULL * kKiB;  // the process before a batch: 144-194 MiB measured
    constexpr std::uint64_t kLightCallBytes = 432ULL * kKiB;

    const int opt = std::clamp(opt_level, 0, 3);
    std::uint64_t per_call_bytes = 40ULL * kKiB;
    std::uint64_t per_expanded_insn_bytes = 0ULL;
    switch (opt) {
        case 0:
            per_call_bytes = 40ULL * kKiB;
            per_expanded_insn_bytes = 0ULL;
            break;
        case 1:
            per_call_bytes = 110ULL * kKiB;
            per_expanded_insn_bytes = 0ULL;
            break;
        case 2:
            per_call_bytes = 240ULL * kKiB;
            per_expanded_insn_bytes = 80ULL * kKiB;
            break;
        default:  // 3
            per_call_bytes = has_giant_resumable ? (840ULL * kKiB) : (420ULL * kKiB);
            per_expanded_insn_bytes = has_giant_resumable ? (320ULL * kKiB) : (160ULL * kKiB);
            break;
    }
    return kBaseBytes + static_cast<std::uint64_t>(optimized_calls) * per_call_bytes +
           static_cast<std::uint64_t>(light_calls) * kLightCallBytes +
           static_cast<std::uint64_t>(expanded_insns) * per_expanded_insn_bytes;
}

// Chooses the batch's LLVM optimization level and bounded set of cloned inline leaves so the
// batch's estimated RSS stays at or below `rss_budget_bytes`.
inline BatchBudgetPlan plan_batch_budget(const BatchBudgetInput& in,
                                         std::uint64_t rss_budget_bytes = kPerThreadBatchRssBudgetBytes) {
    BatchBudgetPlan plan;
    int opt = std::clamp(in.requested_opt, 0, 3);
    const bool is_giant = in.optimized_calls > kGiantBatchCallThreshold ||
                          in.max_fn_calls > kGiantResumableFnCalls || in.has_giant_resumable;

    // Never run LLVM -O3 (Aggressive codegen + full pass pipeline) on giant batches or giant
    // resumable functions: fall back to -O2 plus bounded PGO-hot leaves.
    if (is_giant && opt > 2) {
        opt = 2;
        plan.opt_downgraded = true;
    }

    // Step down optimization level further if even 0 inlined leaves would exceed the RSS budget,
    // as far as that can help: a batch over budget even at -O0 (its light functions alone) keeps
    // its level, and the scheduler runs it with nothing else beside it.
    const bool fits_at_o0 =
        estimate_batch_rss_bytes(in.optimized_calls, in.light_calls, 0, in.has_giant_resumable, 0) <= rss_budget_bytes;
    while (fits_at_o0 && opt > 0 &&
           estimate_batch_rss_bytes(in.optimized_calls, in.light_calls, opt, in.has_giant_resumable, 0) >
               rss_budget_bytes) {
        --opt;
        plan.opt_downgraded = true;
    }
    plan.opt_level = opt;

    // Select bounded inline leaves when opt >= 2 (cold giant batches stay at 0 leaves).
    if (opt >= 2 && (!is_giant || in.is_pgo_hot_batch) && !in.leaf_candidates.empty()) {
        const std::size_t max_leaves = is_giant ? kMaxLeavesGiantBatch : kMaxLeavesNormalBatch;
        const std::size_t max_total_exp =
            is_giant ? kMaxLeafExpansionGiantInsns : kMaxLeafExpansionNormalInsns;
        const std::size_t max_single_exp =
            is_giant ? kMaxSingleLeafExpansionGiantInsns : kMaxSingleLeafExpansionNormalInsns;

        std::vector<LeafCandidate> ordered;
        ordered.reserve(in.leaf_candidates.size());
        for (const LeafCandidate& c : in.leaf_candidates) {
            // For giant resumable batches, only inline leaves with observed PGO samples (if any
            // exist) and reject leaves whose call-site multiplicity would bloat the CFG.
            if (c.expansion_insns() > max_single_exp) {
                plan.leaves_capped = true;
                continue;
            }
            ordered.push_back(c);
        }

        // If any candidate has PGO hits on a giant batch, restrict giant-batch inlining to
        // PGO-observed leaves so cold helpers never inflate the giant CFG.
        if (is_giant) {
            const bool any_pgo = std::any_of(ordered.begin(), ordered.end(),
                                             [](const LeafCandidate& c) { return c.pgo_hits > 0; });
            if (any_pgo) {
                const std::size_t before = ordered.size();
                ordered.erase(std::remove_if(ordered.begin(), ordered.end(),
                                             [](const LeafCandidate& c) { return c.pgo_hits == 0; }),
                              ordered.end());
                if (ordered.size() != before) plan.leaves_capped = true;
            }
        }

        std::sort(ordered.begin(), ordered.end(), [](const LeafCandidate& a, const LeafCandidate& b) {
            if (a.pgo_hits != b.pgo_hits) return a.pgo_hits > b.pgo_hits;
            const std::size_t ea = a.expansion_insns();
            const std::size_t eb = b.expansion_insns();
            if (ea != eb) return ea < eb;
            return a.va < b.va;
        });

        for (const LeafCandidate& c : ordered) {
            if (plan.selected_leaves.size() >= max_leaves) {
                plan.leaves_capped = true;
                break;
            }
            const std::size_t exp = c.expansion_insns();
            if (plan.expanded_insns + exp > max_total_exp) {
                plan.leaves_capped = true;
                continue;
            }
            const std::uint64_t next_rss = estimate_batch_rss_bytes(
                in.optimized_calls, in.light_calls, opt, in.has_giant_resumable, plan.expanded_insns + exp);
            if (next_rss > rss_budget_bytes) {
                plan.leaves_capped = true;
                continue;
            }
            plan.selected_leaves.push_back(c.va);
            plan.expanded_insns += exp;
        }
        std::sort(plan.selected_leaves.begin(), plan.selected_leaves.end());
    } else if (!in.leaf_candidates.empty()) {
        plan.leaves_capped = true;
    }

    plan.estimated_rss_bytes = estimate_batch_rss_bytes(
        in.optimized_calls, in.light_calls, plan.opt_level, in.has_giant_resumable, plan.expanded_insns);
    return plan;
}

}  // namespace wse::recomp
