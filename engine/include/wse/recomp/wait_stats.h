// Per-thread Win32 wait-shim timing and Linux `/proc/self/task/<tid>` fault/context-switch parsers.
//
// Used by the Android report's `spike:` and `fps:` lines to explain why the presenting thread
// goes off-CPU (`cpu_ms - rt_cpu_ms`), without cross-thread atomics or lock contention: every
// wait shim accumulates raw monotonic ticks into `thread_local` storage, and `on_frame_presented`
// snapshots the presenting thread directly.

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace wse::recomp::wait_stats {

enum class Kind : std::size_t {
    Sleep = 0,
    SwitchToThread,
    WaitForSingleObject,
    WaitForMultipleObjects,
    EnterCriticalSection,
    SleepConditionVariableCS,
    WaitForThreadpool,
    CreateFile,
    ReadFile,
    WriteFile,
    GetMessage,
    Count,
};

inline constexpr std::size_t kKindCount = static_cast<std::size_t>(Kind::Count);

inline constexpr std::array<const char*, kKindCount> kKindNames = {
    "Sleep",
    "SwitchToThread",
    "WaitForSingleObject",
    "WaitForMultipleObjects",
    "EnterCriticalSection",
    "SleepConditionVariableCS",
    "WaitForThreadpool",
    "CreateFile",
    "ReadFile",
    "WriteFile",
    "GetMessage",
};

inline std::uint64_t clock_ticks() noexcept {
#if defined(__aarch64__)
    std::uint64_t t = 0;
    asm volatile("mrs %0, cntvct_el0" : "=r"(t));
    return t;
#else
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

inline std::uint64_t ticks_to_ns(std::uint64_t ticks) noexcept {
#if defined(__aarch64__)
    static const double ns_per_tick = [] {
        std::uint64_t f = 0;
        asm volatile("mrs %0, cntfrq_el0" : "=r"(f));
        return f != 0 ? 1e9 / static_cast<double>(f) : 1.0;
    }();
    return static_cast<std::uint64_t>(static_cast<double>(ticks) * ns_per_tick);
#else
    return ticks;
#endif
}

struct Entry {
    std::uint64_t ticks = 0;
    std::uint64_t calls = 0;
};

using Snapshot = std::array<Entry, kKindCount>;

inline Snapshot& thread_table() noexcept {
    static thread_local Snapshot table{};
    return table;
}

inline Snapshot current_thread_snapshot() noexcept { return thread_table(); }

inline void reset_current_thread() noexcept { thread_table() = {}; }

struct ScopedWait {
    Kind kind;
    std::uint64_t t0;

    explicit ScopedWait(Kind k) noexcept : kind(k), t0(clock_ticks()) {}
    ScopedWait(const ScopedWait&) = delete;
    ScopedWait& operator=(const ScopedWait&) = delete;
    ~ScopedWait() {
        const std::uint64_t t1 = clock_ticks();
        const std::uint64_t dt = t1 >= t0 ? (t1 - t0) : 0U;
        Entry& e = thread_table()[static_cast<std::size_t>(kind)];
        e.ticks += dt;
        ++e.calls;
    }
};

// Formats up to the top `max_items` Win32 wait shims by elapsed time between `prev` and `cur`.
// `divisor` converts interval totals to per-frame averages (1.0 for a single spike frame, or the
// frame count `nf` for an `fps:` interval). Sets `total_ms_out` to the total wait ms (divided by
// `divisor`). Returns `"none"` when no timed wait calls occurred.
inline std::string format_top_waits(const Snapshot& prev, const Snapshot& cur, double divisor,
                                    double& total_ms_out, std::size_t max_items = 3U) {
    const double div = divisor > 0.0 ? divisor : 1.0;
    struct Row {
        std::size_t idx = 0;
        std::uint64_t ns = 0;
        std::uint64_t calls = 0;
    };
    std::array<Row, kKindCount> rows{};
    std::size_t nrows = 0;
    std::uint64_t total_ns = 0;
    for (std::size_t i = 0; i < kKindCount; ++i) {
        const std::uint64_t dt = cur[i].ticks >= prev[i].ticks ? (cur[i].ticks - prev[i].ticks) : 0U;
        const std::uint64_t dc = cur[i].calls >= prev[i].calls ? (cur[i].calls - prev[i].calls) : 0U;
        if (dc == 0U && dt == 0U) continue;
        const std::uint64_t ns = ticks_to_ns(dt);
        total_ns += ns;
        rows[nrows++] = {i, ns, dc};
    }
    total_ms_out = static_cast<double>(total_ns) / 1e6 / div;
    if (nrows == 0U || max_items == 0U) return "none";
    std::sort(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(nrows), [](const Row& a, const Row& b) {
        if (a.ns != b.ns) return a.ns > b.ns;
        return a.calls > b.calls;
    });
    const std::size_t nshow = std::min(nrows, max_items);
    std::string out;
    for (std::size_t i = 0; i < nshow; ++i) {
        if (i != 0U) out.push_back(',');
        char buf[64]{};
        const double ms = static_cast<double>(rows[i].ns) / 1e6 / div;
        std::snprintf(buf, sizeof(buf), "%.1fms/%llu", ms, static_cast<unsigned long long>(rows[i].calls));
        out += kKindNames[rows[i].idx];
        out.push_back('(');
        out += buf;
        out.push_back(')');
    }
    return out;
}

// Parses `minflt` (field 10) and `majflt` (field 12) from a Linux `/proc/<pid>/task/<tid>/stat` line.
// Handles thread names containing spaces or parentheses by locating the last ')'.
inline bool parse_proc_stat_faults(std::string_view stat_text, std::uint64_t& minflt_out,
                                   std::uint64_t& majflt_out) noexcept {
    const std::size_t rp = stat_text.rfind(')');
    if (rp == std::string_view::npos || rp + 1U >= stat_text.size()) return false;
    std::size_t pos = rp + 1U;
    auto next_tok = [&](std::string_view& tok) -> bool {
        while (pos < stat_text.size() && (stat_text[pos] == ' ' || stat_text[pos] == '\t')) ++pos;
        if (pos >= stat_text.size()) return false;
        const std::size_t start = pos;
        while (pos < stat_text.size() && stat_text[pos] != ' ' && stat_text[pos] != '\t' &&
               stat_text[pos] != '\n' && stat_text[pos] != '\r') {
            ++pos;
        }
        tok = stat_text.substr(start, pos - start);
        return !tok.empty();
    };
    auto parse_u64 = [](std::string_view s, std::uint64_t& out) -> bool {
        if (s.empty()) return false;
        std::uint64_t v = 0U;
        for (char c : s) {
            if (c < '0' || c > '9') return false;
            v = v * 10U + static_cast<std::uint64_t>(c - '0');
        }
        out = v;
        return true;
    };
    // Tokens after ')': 1=state(3), 2=ppid(4), 3=pgrp(5), 4=session(6), 5=tty_nr(7),
    // 6=tpgid(8), 7=flags(9), 8=minflt(10), 9=cminflt(11), 10=majflt(12).
    std::string_view tok;
    std::uint64_t minf = 0U, majf = 0U;
    for (int i = 1; i <= 10; ++i) {
        if (!next_tok(tok)) return false;
        if (i == 8 && !parse_u64(tok, minf)) return false;
        if (i == 10 && !parse_u64(tok, majf)) return false;
    }
    minflt_out = minf;
    majflt_out = majf;
    return true;
}

// Parses `voluntary_ctxt_switches:` and `nonvoluntary_ctxt_switches:` from `/proc/self/task/<tid>/status`.
inline bool parse_proc_status_ctxt_switches(std::string_view status_text, std::uint64_t& voluntary_out,
                                            std::uint64_t& nonvoluntary_out) noexcept {
    bool got_v = false, got_nv = false;
    std::uint64_t v = 0U, nv = 0U;
    auto parse_after = [](std::string_view line, std::string_view prefix, std::uint64_t& out) -> bool {
        if (line.size() < prefix.size() || line.substr(0, prefix.size()) != prefix) return false;
        std::size_t i = prefix.size();
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        if (i >= line.size() || line[i] < '0' || line[i] > '9') return false;
        std::uint64_t val = 0U;
        while (i < line.size() && line[i] >= '0' && line[i] <= '9') {
            val = val * 10U + static_cast<std::uint64_t>(line[i] - '0');
            ++i;
        }
        out = val;
        return true;
    };
    std::size_t pos = 0U;
    while (pos < status_text.size()) {
        std::size_t nl = status_text.find('\n', pos);
        if (nl == std::string_view::npos) nl = status_text.size();
        std::string_view line = status_text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1U);
        if (!got_v && parse_after(line, "voluntary_ctxt_switches:", v)) got_v = true;
        else if (!got_nv && parse_after(line, "nonvoluntary_ctxt_switches:", nv)) got_nv = true;
        if (got_v && got_nv) break;
        pos = nl + 1U;
    }
    if (!got_v || !got_nv) return false;
    voluntary_out = v;
    nonvoluntary_out = nv;
    return true;
}

}  // namespace wse::recomp::wait_stats
