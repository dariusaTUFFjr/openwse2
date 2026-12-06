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
#include <cstring>
#include <string>
#include <string_view>

#if defined(__linux__)
#include <cerrno>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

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

// --- Detailed WaitForSingleObject attribution (creator, signaller, work time, CPU/priority) ---

inline long current_host_tid() noexcept {
#if defined(__linux__)
    return static_cast<long>(syscall(SYS_gettid));
#else
    return 0;
#endif
}

inline bool current_thread_cpu_ns(std::uint64_t& ns_out) noexcept {
#if defined(__linux__)
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0) {
        ns_out = static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL +
                 static_cast<std::uint64_t>(ts.tv_nsec);
        return true;
    }
#endif
    ns_out = 0U;
    return false;
}

inline int current_cpu_core() noexcept {
#if defined(__linux__)
    return sched_getcpu();
#else
    return -1;
#endif
}

inline bool current_thread_nice(int& nice_out) noexcept {
#if defined(__linux__)
    const int saved_errno = errno;
    errno = 0;
    const int v = getpriority(PRIO_PROCESS, 0);
    const int err = errno;
    errno = saved_errno;
    if (v == -1 && err != 0) return false;
    nice_out = v;
    return true;
#else
    (void)nice_out;
    return false;
#endif
}

inline bool current_thread_affinity_mask(std::uint64_t& mask_out) noexcept {
#if defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) != 0) {
        mask_out = 0U;
        return false;
    }
    std::uint64_t mask = 0U;
    const int limit = CPU_SETSIZE < 64 ? CPU_SETSIZE : 64;
    for (int i = 0; i < limit; ++i) {
        if (CPU_ISSET(i, &set)) mask |= (std::uint64_t{1} << i);
    }
    mask_out = mask;
    return true;
#else
    mask_out = 0U;
    return false;
#endif
}

inline void copy_thread_name(char* dst, std::size_t cap, std::string_view src) noexcept {
    if (dst == nullptr || cap == 0U) return;
    std::size_t n = std::min(src.size(), cap - 1U);
    for (std::size_t i = 0; i < n; ++i) {
        char c = src[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '(' || c == ')' || c == ',') c = '_';
        dst[i] = c;
    }
    dst[n] = '\0';
}

struct ThreadMeta {
    long host_tid = 0;
    std::uint64_t guest_start = 0;
    char name[24]{};
    bool initialized = false;
    std::uint64_t work_wall_ticks = 0;
    std::uint64_t work_cpu_ns = 0;
    bool work_cpu_ok = false;
    bool work_from_wake = true;
    // Cached per-thread samples (see `thread_sample`): CPU time and core at most every 1 ms,
    // nice and affinity at most every 100 ms, so signals and wakes cost no syscalls in between.
    std::uint64_t cpu_sample_ticks = 0;
    std::uint64_t cpu_ns = 0;
    bool cpu_ok = false;
    int core = -1;
    std::uint64_t sched_sample_ticks = 0;
    int nice = 0;
    bool nice_ok = false;
    std::uint64_t aff = 0;
    bool aff_ok = false;
};

inline constexpr std::uint64_t kCpuSampleRefreshNs = 1'000'000ULL;      // 1 ms
inline constexpr std::uint64_t kSchedSampleRefreshNs = 100'000'000ULL;  // 100 ms

inline ThreadMeta& thread_meta_raw() noexcept {
    static thread_local ThreadMeta meta{};
    return meta;
}

inline ThreadMeta& current_thread_meta() noexcept {
    ThreadMeta& m = thread_meta_raw();
    if (!m.initialized) {
        m.initialized = true;
        m.host_tid = current_host_tid();
#if defined(__linux__)
        char nbuf[16]{};
        if (pthread_getname_np(pthread_self(), nbuf, sizeof(nbuf)) == 0 && nbuf[0] != '\0') {
            copy_thread_name(m.name, sizeof(m.name), nbuf);
        } else {
            copy_thread_name(m.name, sizeof(m.name), "main");
        }
#else
        copy_thread_name(m.name, sizeof(m.name), "main");
#endif
        m.work_wall_ticks = clock_ticks();
        m.work_cpu_ok = current_thread_cpu_ns(m.work_cpu_ns);
        m.work_from_wake = true;
    }
    return m;
}

inline void register_current_thread(long host_tid, std::uint64_t guest_start, std::string_view name) noexcept {
    ThreadMeta& m = thread_meta_raw();
    m.initialized = true;
    m.host_tid = host_tid != 0 ? host_tid : current_host_tid();
    m.guest_start = guest_start;
    copy_thread_name(m.name, sizeof(m.name), name.empty() ? "guest" : name);
    m.work_wall_ticks = clock_ticks();
    m.work_cpu_ok = current_thread_cpu_ns(m.work_cpu_ns);
    m.work_from_wake = true;
    m.cpu_ns = m.work_cpu_ns;
    m.cpu_ok = m.work_cpu_ok;
    m.cpu_sample_ticks = 0U;
    m.sched_sample_ticks = 0U;
}

// Refreshes `m`'s cached CPU time / core / nice / affinity when they are older than the limits
// above. The kernel calls this while holding its lock on every signal with waiters, and every
// wake calls it, so the syscalls must stay rare: a stale value is off by at most 1 ms of CPU.
inline ThreadMeta& thread_sample(ThreadMeta& m, std::uint64_t now_ticks) noexcept {
    if (m.cpu_sample_ticks == 0U || now_ticks < m.cpu_sample_ticks ||
        ticks_to_ns(now_ticks - m.cpu_sample_ticks) >= kCpuSampleRefreshNs) {
        m.cpu_sample_ticks = now_ticks;
        m.cpu_ok = current_thread_cpu_ns(m.cpu_ns);
        m.core = current_cpu_core();
    }
    if (m.sched_sample_ticks == 0U || now_ticks < m.sched_sample_ticks ||
        ticks_to_ns(now_ticks - m.sched_sample_ticks) >= kSchedSampleRefreshNs) {
        m.sched_sample_ticks = now_ticks;
        m.nice_ok = current_thread_nice(m.nice);
        m.aff_ok = current_thread_affinity_mask(m.aff);
    }
    return m;
}

inline void mark_thread_woke() noexcept {
    ThreadMeta& m = current_thread_meta();
    const std::uint64_t now = clock_ticks();
    thread_sample(m, now);
    m.work_wall_ticks = now;
    m.work_cpu_ns = m.cpu_ns;
    m.work_cpu_ok = m.cpu_ok;
    m.work_from_wake = true;
}

inline constexpr std::size_t kMaxFrameWaits = 8U;
inline constexpr std::uint64_t kRecordWaitMinNs = 500'000ULL;  // 0.5 ms

struct WaitDetail {
    std::uint64_t handle = 0;
    std::uint64_t wait_ns = 0;
    std::uint32_t timeout_ms = 0;
    std::uint32_t wait_result = 0;
    std::uint64_t wait_rip = 0;
    std::uint8_t obj_kind = 0;  // matches kernel::Kind ordinal
    bool manual_reset = false;
    bool blocked = false;
    // Creator of the waited-on kernel object
    std::uint64_t create_rip = 0;
    std::uint64_t creator_start = 0;
    long creator_host_tid = 0;
    char creator_name[24]{};
    std::uint64_t target_thread_start = 0;
    // Signaller that unblocked the object
    bool has_sig = false;
    bool sig_new = false;
    std::uint64_t sig_rip = 0;
    std::uint64_t sig_start = 0;
    long sig_host_tid = 0;
    char sig_name[24]{};
    std::uint64_t sig_work_wall_ns = 0;
    std::uint64_t sig_work_cpu_ns = 0;
    bool sig_work_cpu_ok = false;
    bool sig_work_from_wake = false;
    int sig_cpu = -1;
    int sig_nice = 0;
    bool sig_nice_ok = false;
    std::int32_t sig_win_prio = 0;
    std::uint64_t sig_aff = 0;
    bool sig_aff_ok = false;
};

struct FrameWaits {
    std::array<WaitDetail, kMaxFrameWaits> items{};
    std::size_t count = 0;
    std::uint64_t total_recorded = 0;
};

inline FrameWaits& frame_waits_slot() noexcept {
    static thread_local FrameWaits fw{};
    return fw;
}

inline bool has_frame_waits() noexcept {
    return frame_waits_slot().count != 0U;
}

inline void record_wait_detail(const WaitDetail& d, std::uint64_t min_ns = kRecordWaitMinNs) noexcept {
    if (d.wait_ns < min_ns) return;
    FrameWaits& fw = frame_waits_slot();
    ++fw.total_recorded;
    if (fw.count < kMaxFrameWaits) {
        fw.items[fw.count++] = d;
        return;
    }
    std::size_t min_i = 0;
    for (std::size_t i = 1; i < kMaxFrameWaits; ++i) {
        if (fw.items[i].wait_ns < fw.items[min_i].wait_ns) min_i = i;
    }
    if (d.wait_ns > fw.items[min_i].wait_ns) {
        fw.items[min_i] = d;
    }
}

inline FrameWaits take_frame_waits() noexcept {
    FrameWaits& fw = frame_waits_slot();
    if (fw.count == 0U && fw.total_recorded == 0U) return {};
    FrameWaits out = fw;
    fw.count = 0;
    fw.total_recorded = 0;
    return out;
}

inline void clear_frame_waits() noexcept {
    FrameWaits& fw = frame_waits_slot();
    fw.count = 0;
    fw.total_recorded = 0;
}

inline std::string format_wait_detail(const WaitDetail& d, char (*core_tag)(int) = nullptr) {
    const char* res_str = "OTHER";
    if (d.wait_result == 0U) res_str = "OBJ0";
    else if (d.wait_result == 0x102U) res_str = "TIMEOUT";
    else if (d.wait_result == 0x80U) res_str = "ABANDONED";
    else if (d.wait_result == 0xFFFFFFFFU) res_str = "FAILED";

    char kind_buf[48]{};
    switch (d.obj_kind) {
    case 0:
        std::snprintf(kind_buf, sizeof(kind_buf), "thread(start=0x%llx)",
                      static_cast<unsigned long long>(d.target_thread_start));
        break;
    case 1:
        std::snprintf(kind_buf, sizeof(kind_buf), "event(%s)", d.manual_reset ? "manual" : "auto");
        break;
    case 2:
        std::snprintf(kind_buf, sizeof(kind_buf), "mutex");
        break;
    case 3:
        std::snprintf(kind_buf, sizeof(kind_buf), "semaphore");
        break;
    case 4:
        std::snprintf(kind_buf, sizeof(kind_buf), "process");
        break;
    case 5:
        std::snprintf(kind_buf, sizeof(kind_buf), "file");
        break;
    case 6:
        std::snprintf(kind_buf, sizeof(kind_buf), "mapping");
        break;
    default:
        std::snprintf(kind_buf, sizeof(kind_buf), "kind%u", static_cast<unsigned>(d.obj_kind));
        break;
    }

    const char* cname = d.creator_name[0] != '\0' ? d.creator_name : "?";
    char head[320]{};
    std::snprintf(head, sizeof(head),
                  "wait_ms=%.1f res=%s blk=%d h=0x%llx kind=%s wait_rip=0x%llx "
                  "creator=%s(tid=%ld,start=0x%llx,rip=0x%llx)",
                  static_cast<double>(d.wait_ns) / 1e6, res_str, d.blocked ? 1 : 0,
                  static_cast<unsigned long long>(d.handle), kind_buf,
                  static_cast<unsigned long long>(d.wait_rip), cname, d.creator_host_tid,
                  static_cast<unsigned long long>(d.creator_start),
                  static_cast<unsigned long long>(d.create_rip));

    std::string out(head);
    if (!d.has_sig) {
        out += " sig=none";
        return out;
    }

    const char* sname = d.sig_name[0] != '\0' ? d.sig_name : "?";
    char cpu_buf[24]{};
    if (d.sig_cpu < 0) {
        std::snprintf(cpu_buf, sizeof(cpu_buf), "?");
    } else if (core_tag != nullptr) {
        std::snprintf(cpu_buf, sizeof(cpu_buf), "%d(%c)", d.sig_cpu, core_tag(d.sig_cpu));
    } else {
        std::snprintf(cpu_buf, sizeof(cpu_buf), "%d", d.sig_cpu);
    }
    char nice_buf[16]{};
    if (d.sig_nice_ok) {
        std::snprintf(nice_buf, sizeof(nice_buf), "%d", d.sig_nice);
    } else {
        std::snprintf(nice_buf, sizeof(nice_buf), "?");
    }
    char work_cpu_buf[24]{};
    if (d.sig_work_cpu_ok) {
        std::snprintf(work_cpu_buf, sizeof(work_cpu_buf), "%.1f", static_cast<double>(d.sig_work_cpu_ns) / 1e6);
    } else {
        std::snprintf(work_cpu_buf, sizeof(work_cpu_buf), "?");
    }
    char aff_buf[24]{};
    if (d.sig_aff_ok) {
        std::snprintf(aff_buf, sizeof(aff_buf), "0x%llx", static_cast<unsigned long long>(d.sig_aff));
    } else {
        std::snprintf(aff_buf, sizeof(aff_buf), "?");
    }

    char tail[320]{};
    std::snprintf(tail, sizeof(tail),
                  " sig=%s(tid=%ld,start=0x%llx,rip=0x%llx,new=%d) "
                  "sig_work=%s/%.1fms(%s) sig_cpu=%s sig_nice=%s sig_winprio=%d sig_aff=%s",
                  sname, d.sig_host_tid, static_cast<unsigned long long>(d.sig_start),
                  static_cast<unsigned long long>(d.sig_rip), d.sig_new ? 1 : 0, work_cpu_buf,
                  static_cast<double>(d.sig_work_wall_ns) / 1e6,
                  d.sig_work_from_wake ? "wake" : "cont", cpu_buf, nice_buf,
                  static_cast<int>(d.sig_win_prio), aff_buf);
    out += tail;
    return out;
}

}  // namespace wse::recomp::wait_stats
