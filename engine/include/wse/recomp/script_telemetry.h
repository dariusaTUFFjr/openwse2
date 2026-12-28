// Script burst / opcode telemetry and `rglAsyncTaskPool::endBatch` host replacement.
//
// In Chronotest battle profiles (`09e1a5f`), the game logic thread ran Warband module scripts in
// ~55-60 ms bursts every ~0.6 s (`mbStatement::execute`, `mbStatementBlock::execute`) while
// `rglAsyncTaskPool::endBatch` spent ~3.2% self CPU busy-spinning (`pause; lock cmpxchg`) on fast
// cores, starving `nice 0` `AsyncTaskThread` workers.
//
// This header provides:
//   1. `ScriptTelemetry`: lightweight hooks around `mbTriggerManager::execute`,
//      `mbStatementBlock::execute`, and `mbStatement::execute` that log `trigger_burst:` whenever a
//      top-level script/trigger block takes more than 10 ms, and arm a rate-limited one-shot
//      self-time opcode trace (`trigger_opcodes:`) on the next run of that bursting block. When not
//      actively tracing opcodes, `on_statement_execute` does one relaxed atomic load and forwards
//      directly to the original translated function.
//   2. `run_async_task_pool_end_batch`: exact host replacement for `rglAsyncTaskPool::endBatch`
//      that steals queued tasks directly via `Kernel::try_acquire_now`, then yields/sleeps instead
//      of busy-spinning while in-flight `AsyncTaskThread` workers complete.
//
// Header-only (no LLVM dependency) so the host `recomp` test suite verifies struct decoding,
// self-time opcode accounting, burst formatting, and `endBatch` worker completion directly.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/game_build.h"
#include "wse/recomp/kernel.h"
#include "wse/recomp/r0_inputs.h"
#include "wse/recomp/runtime.h"
#include "wse/recomp/wait_stats.h"

namespace wse::recomp {

namespace script_layout {
// Verified against WSE2 x64 (v1.1.5.6) PDB types (`docs/SYMBOL_MAP.json`) and disassembly of:
//   mbMission::getTemplate (0x1401290f0), mbMission::frameMove (0x1401320e2),
//   mbMissionTemplate::mbMissionTemplate (0x140179ea0), mbTriggerManager::execute (0x140244e50),
//   mbTrigger::mbTrigger (0x140244600), mbStatementBlock::mbStatementBlock (0x1401f6390),
//   mbStatement::execute (0x1401c62d0).
// rglString: +0x00 m_cursor, +0x08 m_buffer, +0x10 m_bufferLength, +0x14 m_strLength, +0x18 m_staticBuffer[48].
inline constexpr std::uint64_t kRglStringDataOff = 0x08;
inline constexpr std::uint64_t kRglStringLenOff = 0x14;
inline constexpr std::uint64_t kRglStringSize = 0x48;

inline constexpr std::uint64_t kMissionTemplateNoOff = 0x9ae8;
inline constexpr std::uint64_t kMissionTemplateIdOff = 0x00;
inline constexpr std::uint64_t kMissionTemplateTriggerMgrOff = 0xf0;

inline constexpr std::uint64_t kTriggerMgrNumOff = 0x00;
inline constexpr std::uint64_t kTriggerMgrPtrOff = 0x08;
inline constexpr std::uint64_t kTriggerMgrSize = 0x10;

inline constexpr std::uint64_t kTriggerSize = 0x100;
inline constexpr std::uint64_t kTriggerCheckIntervalOff = 0x00;
inline constexpr std::uint64_t kTriggerCondBlockOff = 0x10;
inline constexpr std::uint64_t kTriggerConseqBlockOff = 0x70;

inline constexpr std::uint64_t kBlockNumStmtsOff = 0x08;
inline constexpr std::uint64_t kBlockNameStrOff = 0x18;
inline constexpr std::uint64_t kBlockSize = 0x60;

inline constexpr std::uint32_t kStatementOpcodeMask = 0x0FFFFFFFU;

// Verified against `rglAsyncTaskPool::endBatch` and `AsyncTaskThread` disassembly (resolved by PDB name).
inline constexpr std::uint64_t kTaskPoolArgsBeginOff = 0x18;
inline constexpr std::uint64_t kTaskPoolArgsEndOff = 0x20;
inline constexpr std::uint64_t kTaskPoolFnsBeginOff = 0x30;
inline constexpr std::uint64_t kTaskPoolFnsEndOff = 0x38;
inline constexpr std::uint64_t kTaskPoolSemHandleOff = 0x48;
inline constexpr std::uint64_t kTaskPoolTotalOff = 0x78;
inline constexpr std::uint64_t kTaskPoolNextIdxOff = 0x7c;
inline constexpr std::uint64_t kTaskPoolCompletedOff = 0x80;
inline constexpr std::uint64_t kTaskPoolInBatchOff = 0x84;
inline constexpr std::uint64_t kTaskPoolSpan = 0x88;
}  // namespace script_layout

[[nodiscard]] inline bool is_valid_guest_ptr(std::uint64_t va, std::uint64_t span = 0x10000ULL) noexcept {
    return va >= 0x10000ULL && va <= (~std::uint64_t{0} - span);
}

struct TriggerBurstInfo {
    std::string template_name = "?";
    std::int32_t trigger_idx = -1;
    float interval_s = -1.0F;
    const char* phase = "script";
    std::string block_name = "?";
    std::int32_t num_stmts = 0;
    double ms = 0.0;
};

// Fixed-size open-addressed per-opcode self-time accumulator (zero heap allocations on the hot
// path). Stores up to 256 distinct opcodes per burst trace.
class OpcodeTracker {
public:
    static constexpr std::size_t kSlots = 256;

    struct Entry {
        std::uint32_t op = 0;
        std::uint32_t calls = 0;
        std::uint64_t ticks = 0;
        bool used = false;
    };

    void reset() noexcept {
        entries_.fill(Entry{});
        total_calls_ = 0;
        total_ticks_ = 0;
        overflow_calls_ = 0;
        overflow_ticks_ = 0;
    }

    void record(std::uint32_t op, std::uint64_t dt_ticks) noexcept {
        ++total_calls_;
        total_ticks_ += dt_ticks;
        std::size_t idx = (static_cast<std::size_t>(op) * 2654435761ULL) & (kSlots - 1U);
        for (std::size_t probe = 0; probe < kSlots; ++probe) {
            Entry& e = entries_[idx];
            if (!e.used) {
                e.used = true;
                e.op = op;
                e.calls = 1;
                e.ticks = dt_ticks;
                return;
            }
            if (e.op == op) {
                ++e.calls;
                e.ticks += dt_ticks;
                return;
            }
            idx = (idx + 1U) & (kSlots - 1U);
        }
        ++overflow_calls_;
        overflow_ticks_ += dt_ticks;
    }

    [[nodiscard]] std::uint64_t total_calls() const noexcept { return total_calls_; }
    [[nodiscard]] std::uint64_t total_ticks() const noexcept { return total_ticks_; }
    [[nodiscard]] std::uint32_t overflow_calls() const noexcept { return overflow_calls_; }

    [[nodiscard]] std::vector<Entry> top_entries(std::size_t max_entries = 10) const {
        std::vector<Entry> out;
        out.reserve(64);
        for (const Entry& e : entries_) {
            if (e.used) out.push_back(e);
        }
        std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
            if (a.ticks != b.ticks) return a.ticks > b.ticks;
            if (a.calls != b.calls) return a.calls > b.calls;
            return a.op < b.op;
        });
        if (out.size() > max_entries) out.resize(max_entries);
        return out;
    }

    [[nodiscard]] std::string format_top(std::size_t max_entries = 10) const {
        const std::vector<Entry> top = top_entries(max_entries);
        if (top.empty()) return "none";
        std::string s;
        char buf[64];
        for (std::size_t i = 0; i < top.size(); ++i) {
            const double ms = static_cast<double>(wait_stats::ticks_to_ns(top[i].ticks)) / 1e6;
            std::snprintf(buf, sizeof(buf), "%sop%u(%.1fms/%u)", i == 0 ? "" : ",", top[i].op, ms, top[i].calls);
            s += buf;
        }
        if (overflow_calls_ != 0) {
            const double ms = static_cast<double>(wait_stats::ticks_to_ns(overflow_ticks_)) / 1e6;
            std::snprintf(buf, sizeof(buf), ",other(%.1fms/%u)", ms, overflow_calls_);
            s += buf;
        }
        return s;
    }

private:
    std::array<Entry, kSlots> entries_{};
    std::uint64_t total_calls_ = 0;
    std::uint64_t total_ticks_ = 0;
    std::uint32_t overflow_calls_ = 0;
    std::uint64_t overflow_ticks_ = 0;
};

[[nodiscard]] inline std::string sanitize_log_token(const char* raw, std::size_t max_len) {
    if (raw == nullptr || max_len == 0) return "?";
    std::string out;
    out.reserve(std::min<std::size_t>(max_len, 64));
    for (std::size_t i = 0; i < max_len && i < 64 && raw[i] != '\0'; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c > 0x20 && c < 0x7F && c != '=' && c != ',') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? "?" : out;
}

[[nodiscard]] inline std::string read_rgl_string(std::uint64_t rgl_str_va) {
    if (!is_valid_guest_ptr(rgl_str_va, script_layout::kRglStringSize)) return "?";
    std::int32_t len = 0;
    std::uint64_t data_ptr = 0;
    std::memcpy(&len, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(rgl_str_va + script_layout::kRglStringLenOff)), 4);
    std::memcpy(&data_ptr, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(rgl_str_va + script_layout::kRglStringDataOff)), 8);
    if (len <= 0 || len > 256 || !is_valid_guest_ptr(data_ptr, static_cast<std::uint64_t>(len))) return "?";
    return sanitize_log_token(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(data_ptr)),
                              static_cast<std::size_t>(len));
}

[[nodiscard]] inline std::string format_trigger_burst_line(const TriggerBurstInfo& info) {
    char buf[384];
    char trig_buf[24];
    char iv_buf[24];
    if (info.trigger_idx >= 0) {
        std::snprintf(trig_buf, sizeof(trig_buf), "#%d", info.trigger_idx);
        if (std::isfinite(info.interval_s)) {
            std::snprintf(iv_buf, sizeof(iv_buf), "%.2fs", static_cast<double>(info.interval_s));
        } else {
            std::snprintf(iv_buf, sizeof(iv_buf), "?");
        }
    } else {
        std::snprintf(trig_buf, sizeof(trig_buf), "none");
        std::snprintf(iv_buf, sizeof(iv_buf), "-");
    }
    std::snprintf(buf, sizeof(buf),
                  "trigger_burst: template=%s trig=%s interval=%s phase=%s block=%s stmts=%d ms=%.1f\n",
                  info.template_name.c_str(), trig_buf, iv_buf, info.phase != nullptr ? info.phase : "script",
                  info.block_name.c_str(), info.num_stmts, info.ms);
    return std::string(buf);
}

[[nodiscard]] inline std::string format_trigger_opcodes_line(const TriggerBurstInfo& info,
                                                             const OpcodeTracker& tracker) {
    char buf[384];
    char trig_buf[24];
    char iv_buf[24];
    if (info.trigger_idx >= 0) {
        std::snprintf(trig_buf, sizeof(trig_buf), "#%d", info.trigger_idx);
        if (std::isfinite(info.interval_s)) {
            std::snprintf(iv_buf, sizeof(iv_buf), "%.2fs", static_cast<double>(info.interval_s));
        } else {
            std::snprintf(iv_buf, sizeof(iv_buf), "?");
        }
    } else {
        std::snprintf(trig_buf, sizeof(trig_buf), "none");
        std::snprintf(iv_buf, sizeof(iv_buf), "-");
    }
    const std::string top = tracker.format_top(10);
    std::snprintf(buf, sizeof(buf),
                  "trigger_opcodes: template=%s trig=%s interval=%s phase=%s block=%s stmts=%d ms=%.1f ops=%llu top=",
                  info.template_name.c_str(), trig_buf, iv_buf, info.phase != nullptr ? info.phase : "script",
                  info.block_name.c_str(), info.num_stmts, info.ms,
                  static_cast<unsigned long long>(tracker.total_calls()));
    return std::string(buf) + top + "\n";
}

class ScriptTelemetry {
public:
    static constexpr double kDefaultBurstThresholdMs = 10.0;
    static constexpr std::uint64_t kDefaultOpcodeCooldownNs = 3'000'000'000ULL;
    static constexpr std::uint32_t kMaxBurstLines = 400;
    static constexpr std::uint32_t kMaxOpcodeLines = 80;

    std::uint64_t g_mission_va = 0;
    std::uint64_t g_mission_templates_va = 0;
    GuestFn orig_trigger_mgr = nullptr;
    GuestFn orig_block_exec = nullptr;
    GuestFn orig_stmt_exec = nullptr;
    double burst_threshold_ms = kDefaultBurstThresholdMs;
    std::uint64_t opcode_trace_cooldown_ns = kDefaultOpcodeCooldownNs;
    std::function<void(const std::string&)> log_fn;

    void on_trigger_manager_execute(CpuState* s) {
        if (orig_trigger_mgr == nullptr) return;
        ThreadState& ts = tls();
        const bool pushed = ts.tm_depth < kMaxTmDepth;
        if (pushed) {
            TmFrame& f = ts.tm_stack[ts.tm_depth++];
            f = TmFrame{};
            const std::uint64_t tm_va = s->gpr[1];
            f.tm_va = tm_va;
            if (is_valid_guest_ptr(tm_va, script_layout::kTriggerMgrSize)) {
                std::memcpy(&f.num_triggers,
                            reinterpret_cast<const void*>(static_cast<std::uintptr_t>(tm_va + script_layout::kTriggerMgrNumOff)), 4);
                std::memcpy(&f.triggers_ptr,
                            reinterpret_cast<const void*>(static_cast<std::uintptr_t>(tm_va + script_layout::kTriggerMgrPtrOff)), 8);
            }
            f.template_name = read_current_template_name(tm_va);
        }
        struct PopGuard {
            ThreadState& st;
            bool active;
            ~PopGuard() {
                if (active && st.tm_depth > 0) --st.tm_depth;
            }
        } guard{ts, pushed};
        orig_trigger_mgr(s);
    }

    void on_block_execute(CpuState* s) {
        if (orig_block_exec == nullptr) return;
        ThreadState& ts = tls();
        const std::uint32_t depth = ts.block_depth++;
        struct DepthGuard {
            ThreadState& st;
            ~DepthGuard() {
                if (st.block_depth > 0) --st.block_depth;
            }
        } depth_guard{ts};

        if (depth != 0) {
            orig_block_exec(s);
            return;
        }

        const std::uint64_t block_va = s->gpr[1];
        const std::uint64_t t0 = wait_stats::clock_ticks();
        const bool start_trace = consume_armed_block(ts, block_va);

        struct TraceGuard {
            ScriptTelemetry& owner;
            ThreadState& st;
            bool active;
            ~TraceGuard() {
                if (active) {
                    st.tracing = false;
                    st.stmt_depth = 0;
                    owner.trace_active_.fetch_sub(1, std::memory_order_relaxed);
                }
            }
        } trace_guard{*this, ts, start_trace};

        if (start_trace) {
            ts.tracker.reset();
            ts.stmt_depth = 0;
            ts.tracing = true;
            trace_active_.fetch_add(1, std::memory_order_relaxed);
        }

        orig_block_exec(s);

        if (s->unwind_rsp != 0) return;
        const std::uint64_t t1 = wait_stats::clock_ticks();
        const std::uint64_t dt_ns = wait_stats::ticks_to_ns(t1 >= t0 ? (t1 - t0) : 0U);
        const double dt_ms = static_cast<double>(dt_ns) / 1e6;

        if (!start_trace && dt_ms <= burst_threshold_ms) return;

        const TriggerBurstInfo info = describe_block(ts, block_va, dt_ms);
        if (start_trace) {
            ts.last_opcode_trace_ns = wait_stats::ticks_to_ns(t1);
            const std::uint32_t n = opcode_lines_.fetch_add(1, std::memory_order_relaxed);
            if (n < kMaxOpcodeLines && log_fn) {
                log_fn(format_trigger_opcodes_line(info, ts.tracker));
            }
        } else if (dt_ms > burst_threshold_ms) {
            const std::uint32_t n = burst_lines_.fetch_add(1, std::memory_order_relaxed);
            if (n < kMaxBurstLines && log_fn) {
                log_fn(format_trigger_burst_line(info));
            }
            const std::uint64_t now_ns = wait_stats::ticks_to_ns(t1);
            if (opcode_lines_.load(std::memory_order_relaxed) < kMaxOpcodeLines &&
                (ts.last_opcode_trace_ns == 0 ||
                 now_ns >= ts.last_opcode_trace_ns + opcode_trace_cooldown_ns)) {
                arm_block(ts, block_va);
            }
        }
    }

    void on_statement_execute(CpuState* s) {
        if (orig_stmt_exec == nullptr) return;
        // Fast path: 1 relaxed atomic load when no burst opcode trace is running.
        if (trace_active_.load(std::memory_order_relaxed) == 0) {
            orig_stmt_exec(s);
            return;
        }
        ThreadState& ts = tls();
        if (!ts.tracing) {
            orig_stmt_exec(s);
            return;
        }
        const std::uint64_t stmt_va = s->gpr[1];
        std::uint32_t raw_op = 0;
        if (is_valid_guest_ptr(stmt_va, 4)) {
            std::memcpy(&raw_op, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(stmt_va)), 4);
        }
        const std::uint32_t op = raw_op & script_layout::kStatementOpcodeMask;
        const std::uint32_t d = ts.stmt_depth++;
        if (d < kMaxStmtDepth) ts.stmt_child_ticks[d] = 0;
        struct StmtGuard {
            ThreadState& st;
            ~StmtGuard() {
                if (st.stmt_depth > 0) --st.stmt_depth;
            }
        } guard{ts};

        const std::uint64_t t0 = wait_stats::clock_ticks();
        orig_stmt_exec(s);
        const std::uint64_t t1 = wait_stats::clock_ticks();
        const std::uint64_t gross = t1 >= t0 ? (t1 - t0) : 0U;
        const std::uint64_t child = d < kMaxStmtDepth ? ts.stmt_child_ticks[d] : 0U;
        const std::uint64_t self = gross >= child ? (gross - child) : 0U;
        if (d > 0 && (d - 1U) < kMaxStmtDepth) {
            ts.stmt_child_ticks[d - 1U] += gross;
        }
        ts.tracker.record(op, self);
    }

    // Resets thread-local and atomic counters (used by host unit tests).
    void reset_for_test() noexcept {
        trace_active_.store(0, std::memory_order_relaxed);
        burst_lines_.store(0, std::memory_order_relaxed);
        opcode_lines_.store(0, std::memory_order_relaxed);
        tls() = ThreadState{};
    }

private:
    static constexpr std::size_t kMaxTmDepth = 8;
    static constexpr std::size_t kMaxArmedBlocks = 4;
    static constexpr std::size_t kMaxStmtDepth = 16;

    struct TmFrame {
        std::uint64_t tm_va = 0;
        std::uint64_t triggers_ptr = 0;
        std::int32_t num_triggers = 0;
        std::string template_name = "?";
    };

    struct ThreadState {
        std::array<TmFrame, kMaxTmDepth> tm_stack{};
        std::size_t tm_depth = 0;
        std::uint32_t block_depth = 0;
        std::array<std::uint64_t, kMaxArmedBlocks> armed_blocks{};
        std::size_t armed_count = 0;
        std::uint64_t last_opcode_trace_ns = 0;
        bool tracing = false;
        std::uint32_t stmt_depth = 0;
        std::array<std::uint64_t, kMaxStmtDepth> stmt_child_ticks{};
        OpcodeTracker tracker{};
    };

    static ThreadState& tls() noexcept {
        thread_local ThreadState state;
        return state;
    }

    [[nodiscard]] std::string read_current_template_name(std::uint64_t tm_va) const {
        if (!is_valid_guest_ptr(g_mission_va, 8) || !is_valid_guest_ptr(g_mission_templates_va, 8)) return "?";
        std::uint64_t mission_ptr = 0;
        std::uint64_t tpls_ptr = 0;
        std::memcpy(&mission_ptr, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(g_mission_va)), 8);
        std::memcpy(&tpls_ptr, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(g_mission_templates_va)), 8);
        if (!is_valid_guest_ptr(mission_ptr, script_layout::kMissionTemplateNoOff + 4) ||
            !is_valid_guest_ptr(tpls_ptr, game_build::current().mission_template_size)) {
            return "?";
        }
        std::int32_t tpl_no = -1;
        std::memcpy(&tpl_no,
                    reinterpret_cast<const void*>(static_cast<std::uintptr_t>(mission_ptr + script_layout::kMissionTemplateNoOff)), 4);
        if (tpl_no < 0 || tpl_no >= 4096) return "?";
        const std::uint64_t tpl_off = static_cast<std::uint64_t>(tpl_no) * game_build::current().mission_template_size;
        if (!is_valid_guest_ptr(tpls_ptr, tpl_off + game_build::current().mission_template_size)) return "?";
        const std::uint64_t tpl_va = tpls_ptr + tpl_off;
        if (tm_va != 0 && tpl_va + script_layout::kMissionTemplateTriggerMgrOff != tm_va) {
            return "non_mission";
        }
        return read_rgl_string(tpl_va + script_layout::kMissionTemplateIdOff);
    }

    [[nodiscard]] TriggerBurstInfo describe_block(const ThreadState& ts, std::uint64_t block_va, double dt_ms) const {
        TriggerBurstInfo info;
        info.ms = dt_ms;
        if (is_valid_guest_ptr(block_va, script_layout::kBlockSize)) {
            std::memcpy(&info.num_stmts,
                        reinterpret_cast<const void*>(static_cast<std::uintptr_t>(block_va + script_layout::kBlockNumStmtsOff)), 4);
            info.block_name = read_rgl_string(block_va + script_layout::kBlockNameStrOff);
        }
        if (ts.tm_depth > 0) {
            const TmFrame& f = ts.tm_stack[ts.tm_depth - 1U];
            info.template_name = f.template_name;
            if (f.num_triggers > 0 && f.num_triggers <= 65536) {
                const std::uint64_t span = static_cast<std::uint64_t>(f.num_triggers) * script_layout::kTriggerSize;
                if (is_valid_guest_ptr(f.triggers_ptr, span) && block_va >= f.triggers_ptr) {
                    const std::uint64_t delta = block_va - f.triggers_ptr;
                    if (delta < span) {
                        const std::uint64_t idx = delta / script_layout::kTriggerSize;
                        const std::uint64_t off = delta % script_layout::kTriggerSize;
                        info.trigger_idx = static_cast<std::int32_t>(idx);
                        if (off == script_layout::kTriggerCondBlockOff) {
                            info.phase = "cond";
                        } else if (off == script_layout::kTriggerConseqBlockOff) {
                            info.phase = "conseq";
                        } else {
                            info.phase = "trig";
                        }
                        const std::uint64_t trig_va = f.triggers_ptr + idx * script_layout::kTriggerSize;
                        std::memcpy(&info.interval_s,
                                    reinterpret_cast<const void*>(static_cast<std::uintptr_t>(trig_va + script_layout::kTriggerCheckIntervalOff)), 4);
                    }
                }
            }
        } else {
            info.template_name = read_current_template_name(0);
        }
        return info;
    }

    static void arm_block(ThreadState& ts, std::uint64_t block_va) noexcept {
        if (block_va == 0) return;
        for (std::size_t i = 0; i < ts.armed_count; ++i) {
            if (ts.armed_blocks[i] == block_va) return;
        }
        if (ts.armed_count < kMaxArmedBlocks) {
            ts.armed_blocks[ts.armed_count++] = block_va;
        } else {
            ts.armed_blocks[0] = block_va;
        }
    }

    static bool consume_armed_block(ThreadState& ts, std::uint64_t block_va) noexcept {
        for (std::size_t i = 0; i < ts.armed_count; ++i) {
            if (ts.armed_blocks[i] == block_va) {
                ts.armed_blocks[i] = ts.armed_blocks[ts.armed_count - 1U];
                --ts.armed_count;
                return true;
            }
        }
        return false;
    }

    std::atomic<std::uint32_t> trace_active_{0};
    std::atomic<std::uint32_t> burst_lines_{0};
    std::atomic<std::uint32_t> opcode_lines_{0};
};

namespace detail {

inline void cpu_relax() noexcept {
#if defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#elif defined(_M_ARM64) && defined(_MSC_VER)
    __yield();
#elif defined(__x86_64__) || defined(_M_X64)
#if defined(_MSC_VER) && !defined(__clang__)
    _mm_pause();
#else
    __asm__ __volatile__("pause" ::: "memory");
#endif
#else
    std::this_thread::yield();
#endif
}

inline std::int32_t atomic_fetch_add_i32(std::int32_t* p, std::int32_t v) noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
    return static_cast<std::int32_t>(_InterlockedExchangeAdd(reinterpret_cast<volatile long*>(p), static_cast<long>(v)));
#else
    return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
#endif
}

inline std::int32_t atomic_load_acquire_i32(const std::int32_t* p) noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
#if defined(_M_ARM64)
    const std::int32_t v = __iso_volatile_load32(reinterpret_cast<const volatile int*>(p));
    __dmb(_ARM64_BARRIER_ISH);
    return v;
#else
    const long v = *reinterpret_cast<const volatile long*>(p);
    _ReadWriteBarrier();
    return static_cast<std::int32_t>(v);
#endif
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

}  // namespace detail

// Host replacement for `rglAsyncTaskPool::endBatch` (resolved by PDB name `?endBatch@rglAsyncTaskPool@@QEAAXXZ`).
// Matches the exact guest state machine:
//   1. Steals queued tasks while `try_acquire_now(sem)` succeeds, calling `fns[idx](args[idx])`
//      and atomically incrementing `completed`.
//   2. Waits until `completed >= total` using a brief spin (64 relaxes), then `yield()` (up to 256
//      iterations), then 50 us sleep — eliminating the 100% `pause; lock cmpxchg` spin that starved
//      `nice 0` `AsyncTaskThread` workers on big cores.
//   3. Clears `in_batch = 0` and resets both task vectors (`fns._Mylast = fns._Myfirst`,
//      `args._Mylast = args._Myfirst`), then returns to the guest caller (`win64_return`).
//   1.1.5.8 (`m_tasksUnreleased` at +0x7C, the later fields 4 further on): addTask wakes the
//   workers eight tasks at a time, so endBatch first releases the semaphore for the tasks still
//   unreleased (ReleaseSemaphore(sem, n, NULL), then n = 0), as its own first instructions do.
//   1.1.5.9: the batch belongs to one thread (`Build::pool_owner`); any other returns at once.
inline void run_async_task_pool_end_batch(CpuState& s, Runtime& rt, kernel::Kernel& kern, std::uint64_t pool_va) {
    const game_build::Build& b = game_build::current();
    if (!is_valid_guest_ptr(pool_va, b.pool_span)) {
        win64_return(s, 0);
        return;
    }
    auto* const owner = reinterpret_cast<std::uint32_t*>(static_cast<std::uintptr_t>(pool_va + b.pool_in_batch_off));
    if (b.pool_owner && std::atomic_ref(*owner).load(std::memory_order_acquire) != kernel::Kernel::tid_of(s)) {
        win64_return(s, 0);
        return;
    }
    std::uint64_t sem = 0;
    std::memcpy(&sem, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolSemHandleOff)), 8);
    if (b.pool_unreleased_off != 0) {
        auto* unreleased = reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(pool_va + b.pool_unreleased_off));
        if (*unreleased != 0) {
            kern.release_semaphore_now(s, sem, *unreleased);
            *unreleased = 0;
        }
    }
    auto* next_idx_ptr = reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(pool_va + b.pool_started_off));
    auto* completed_ptr = reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(pool_va + b.pool_completed_off));
    const auto* total_ptr = reinterpret_cast<const std::int32_t*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolTotalOff));

    while (sem != 0 && kern.try_acquire_now(s, sem)) {
        const std::int32_t idx = detail::atomic_fetch_add_i32(next_idx_ptr, 1);
        std::uint64_t args_base = 0;
        std::uint64_t args_end = 0;
        std::uint64_t fns_base = 0;
        std::uint64_t fns_end = 0;
        std::memcpy(&args_base, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolArgsBeginOff)), 8);
        std::memcpy(&args_end, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolArgsEndOff)), 8);
        std::memcpy(&fns_base, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolFnsBeginOff)), 8);
        std::memcpy(&fns_end, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolFnsEndOff)), 8);
        // A claimed task that cannot run still counts as completed, or the wait below never ends.
        if (idx < 0 || !is_valid_guest_ptr(args_base, 8) || !is_valid_guest_ptr(fns_base, 8) ||
            args_end <= args_base || fns_end <= fns_base) {
            (void)detail::atomic_fetch_add_i32(completed_ptr, 1);
            break;
        }
        const std::uint64_t elem_off = static_cast<std::uint64_t>(idx) * 8ULL;
        if (elem_off + 8ULL > args_end - args_base || elem_off + 8ULL > fns_end - fns_base ||
            !is_valid_guest_ptr(args_base, elem_off + 8ULL) || !is_valid_guest_ptr(fns_base, elem_off + 8ULL)) {
            (void)detail::atomic_fetch_add_i32(completed_ptr, 1);
            break;
        }
        std::uint64_t arg = 0;
        std::uint64_t fn_va = 0;
        std::memcpy(&arg, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(args_base + elem_off)), 8);
        std::memcpy(&fn_va, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(fns_base + elem_off)), 8);
        if (fn_va == 0) {
            (void)detail::atomic_fetch_add_i32(completed_ptr, 1);
            continue;
        }
        bool ok = false;
        (void)rt.call_guest(s, fn_va, {arg}, &ok);
        if (s.unwind_rsp != 0) return;
        (void)detail::atomic_fetch_add_i32(completed_ptr, 1);
    }

    std::uint32_t spins = 0;
    while (detail::atomic_load_acquire_i32(completed_ptr) < detail::atomic_load_acquire_i32(total_ptr)) {
        if (spins < 64U) {
            detail::cpu_relax();
        } else if (spins < 256U) {
            std::this_thread::yield();
        } else {
            // TerminateThread on this thread ends the wait (exiting() starts the guest thread exit).
            if (kern.exiting(s)) return;
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
        ++spins;
    }

    const std::uint8_t zero = 0;
    if (!b.pool_owner) std::memcpy(owner, &zero, 1);
    std::uint64_t fns_begin = 0;
    std::uint64_t args_begin = 0;
    std::memcpy(&fns_begin, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolFnsBeginOff)), 8);
    std::memcpy(&args_begin, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolArgsBeginOff)), 8);
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolFnsEndOff)), &fns_begin, 8);
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(pool_va + script_layout::kTaskPoolArgsEndOff)), &args_begin, 8);
    // Last: from here on another thread may start its batch.
    if (b.pool_owner) std::atomic_ref(*owner).store(0, std::memory_order_seq_cst);
    win64_return(s, 0);
}

}  // namespace wse::recomp
