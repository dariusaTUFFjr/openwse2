#pragma once
// The host's cores as the game sees them. Phones mix fast and slow cores (the OPPO Reno 11:
// 2 Cortex-A78 + 6 Cortex-A55). The game is told fewer processors than the phone has, and which
// of them are fast, so that
//   - its task scheduler (Microsoft ConcRT, one worker per processor) starts fewer workers: in a
//     150-soldier battle about 40% of all CPU time went to 8 workers searching each other's
//     queues for work, 6 of them on slow cores, competing with the game's own threads;
//   - WSE2's "performance cores" code (GetSystemCpuSetInformation / SetThreadSelectedCpuSets,
//     `shim_crt.h`, `threads.h`) finds the fast cores and puts its threads there, as it does on
//     Windows with performance and efficiency cores.
// Virtual processor `i` of the game is host core `fast[i]` for the first `fast.size()`, then the
// slow cores in order. Only the slowest cluster counts as slow: phones with three clusters
// (Snapdragon 8 Gen 1/2, Dimensity 9300, Tensor: one prime core, a few big, a few little) have
// their big cores counted as fast too, not given to the game as little ones.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace wse::recomp::cpu {

struct Topology {
    unsigned host_cores = 1;         // what the host reports
    std::vector<unsigned> fast;      // host core numbers above the slowest cluster, fastest first
    std::vector<unsigned> slow;      // the slowest cluster (empty: all cores alike)
    unsigned max_fast_mhz = 0, max_slow_mhz = 0;
    unsigned game_processors = 1;    // processors the game is told it has
};

// Splits (host core, maximum kHz) into fast and slow. The slowest core at 80% or more of the
// highest clock: all fast (Snapdragon 8 Elite: 6 x 3.53 + 2 x 4.32 GHz, all big cores). Otherwise
// the cores within 10% of the lowest clock are slow and the rest fast, fastest first (stable, so
// cores of one cluster stay in index order). Chips with little cores sit at 75% or below
// (Snapdragon 7 Gen 1: 1.8 of 2.4 GHz). `low_cap_pct`, when known, is the slowest core's
// cpu_capacity in percent of the highest (0 when unknown or all equal, as on kernels without
// capacity data): it decides "alike" instead of the clocks, because a
// little core can clock close to a big one (Exynos 1380: 2.0 of 2.4 GHz, capacity about 40%).
inline void classify(Topology& t, std::vector<std::pair<unsigned, unsigned long>> khz, unsigned low_cap_pct = 0) {
    if (khz.empty()) return;
    unsigned long top = 0, low = ~0UL;
    for (const auto& [c, f] : khz) {
        top = std::max(top, f);
        low = std::min(low, f);
    }
    std::stable_sort(khz.begin(), khz.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    const bool alike = low_cap_pct != 0 ? low_cap_pct >= 80U : low * 10 >= top * 8;
    for (const auto& [c, f] : khz) {
        const auto mhz = static_cast<unsigned>(f / 1000);
        if (alike || f * 10 > low * 11) {
            t.fast.push_back(c);
            t.max_fast_mhz = std::max(t.max_fast_mhz, mhz);
        } else {
            t.slow.push_back(c);
            t.max_slow_mhz = std::max(t.max_slow_mhz, mhz);
        }
    }
    std::sort(t.slow.begin(), t.slow.end());
}

inline Topology read_topology() {
    Topology t;
    const unsigned hc = std::thread::hardware_concurrency();
    t.host_cores = hc == 0 ? 1 : std::min(hc, 64U);
#if defined(__linux__)
    std::vector<std::pair<unsigned, unsigned long>> khz;
    unsigned long cap_top = 0, cap_low = ~0UL;
    bool caps = true;
    for (unsigned i = 0; i < 64; ++i) {
        const std::string dir = "/sys/devices/system/cpu/cpu" + std::to_string(i);
        std::ifstream in(dir + "/cpufreq/cpuinfo_max_freq");
        unsigned long f = 0;
        if (!(in >> f) || f == 0) continue;
        khz.emplace_back(i, f);
        std::ifstream cin(dir + "/cpu_capacity");
        unsigned long c = 0;
        if (cin >> c && c != 0) {
            cap_top = std::max(cap_top, c);
            cap_low = std::min(cap_low, c);
        } else {
            caps = false;
        }
    }
    const unsigned low_cap_pct =
        caps && cap_low < cap_top ? static_cast<unsigned>(std::max(1UL, cap_low * 100 / cap_top)) : 0U;
    classify(t, std::move(khz), low_cap_pct);
#endif
    if (t.fast.empty()) {
        t.slow.clear();
        for (unsigned i = 0; i < t.host_cores; ++i) t.fast.push_back(i);
    }
    // All cores alike: all of them. Mixed: the fast ones and two slow ones (a worker per fast core
    // plus two for background work); never fewer than two.
    const auto fast_n = static_cast<unsigned>(t.fast.size());
    const auto slow_n = static_cast<unsigned>(t.slow.size());
    t.game_processors = slow_n == 0 ? fast_n : std::max(2U, fast_n + std::min(2U, slow_n));
    if (const char* env = std::getenv("WSE_PROCESSORS")) {  // an experiment's override
        const long n = std::strtol(env, nullptr, 10);
        if (n >= 1 && n <= 64) t.game_processors = static_cast<unsigned>(n);
    }
    return t;
}

inline const Topology& topology() {
    static const Topology t = read_topology();
    return t;
}

// Host core of the game's virtual processor `i`.
inline unsigned host_core(const Topology& t, unsigned i) {
    if (i < t.fast.size()) return t.fast[i];
    if (t.slow.empty()) return t.fast[i % t.fast.size()];
    return t.slow[(i - t.fast.size()) % t.slow.size()];
}

// Windows' EfficiencyClass of virtual processor `i`: higher is faster; all 0 when alike.
inline unsigned efficiency_class(const Topology& t, unsigned i) {
    return !t.slow.empty() && i < t.fast.size() ? 1U : 0U;
}

// Restricts host thread `tid` (0: the calling thread) to the host cores of the game's virtual
// processors in `virtual_mask`. False where the host cannot, or for an empty mask.
inline bool pin_thread(long tid, std::uint64_t virtual_mask) {
#if defined(__linux__)
    const Topology& t = topology();
    cpu_set_t set;
    CPU_ZERO(&set);
    bool any = false;
    for (unsigned i = 0; i < 64; ++i) {
        if ((virtual_mask >> i) & 1U) {
            CPU_SET(host_core(t, i), &set);
            any = true;
        }
    }
    return any && sched_setaffinity(static_cast<pid_t>(tid), sizeof(set), &set) == 0;
#else
    (void)tid;
    (void)virtual_mask;
    return false;
#endif
}

// Lets host thread `tid` (0: the calling thread) run on every host core. The game's threads that
// chose no cores get this, not just the cores of its virtual processors: on the OPPO Reno 11 those
// are two of the six slow ones, and in battle its workers and the audio mixer waited for each other
// there while the other four had almost nothing to do.
inline void unpin_thread(long tid) {
#if defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int i = 0; i < CPU_SETSIZE; ++i) CPU_SET(i, &set);
    (void)sched_setaffinity(static_cast<pid_t>(tid), sizeof(set), &set);
#else
    (void)tid;
#endif
}

// The calling host thread's id for `pin_thread` (0 where there is none).
inline long current_host_tid() {
#if defined(__linux__)
    return static_cast<long>(syscall(SYS_gettid));
#else
    return 0;
#endif
}

// One line for the report: "cpu: 8 cores, fast 6,7 (2600 MHz), slow 0-5 (2000 MHz); the game is told 4".
inline std::string describe(const Topology& t) {
    auto list = [](const std::vector<unsigned>& v) {
        std::string s;
        for (std::size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + std::to_string(v[i]);
        return s;
    };
    std::string s = "cpu: " + std::to_string(t.host_cores) + " cores, fast " + list(t.fast);
    if (t.max_fast_mhz != 0) s += " (" + std::to_string(t.max_fast_mhz) + " MHz)";
    if (!t.slow.empty()) {
        s += ", slow " + list(t.slow);
        if (t.max_slow_mhz != 0) s += " (" + std::to_string(t.max_slow_mhz) + " MHz)";
    }
    return s + "; the game is told " + std::to_string(t.game_processors) + " processors";
}

}  // namespace wse::recomp::cpu
