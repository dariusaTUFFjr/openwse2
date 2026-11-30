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
// slow cores in order.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace wse::recomp::cpu {

struct Topology {
    unsigned host_cores = 1;         // what the host reports
    std::vector<unsigned> fast;      // host core numbers with the highest maximum clock
    std::vector<unsigned> slow;      // the others (empty: all cores alike)
    unsigned max_fast_mhz = 0, max_slow_mhz = 0;
    unsigned game_processors = 1;    // processors the game is told it has
};

// Cores whose maximum clock is within 10% of the highest count as fast.
inline Topology read_topology() {
    Topology t;
    const unsigned hc = std::thread::hardware_concurrency();
    t.host_cores = hc == 0 ? 1 : std::min(hc, 64U);
#if defined(__linux__)
    std::vector<std::pair<unsigned, unsigned long>> khz;
    for (unsigned i = 0; i < 64; ++i) {
        std::ifstream in("/sys/devices/system/cpu/cpu" + std::to_string(i) + "/cpufreq/cpuinfo_max_freq");
        unsigned long f = 0;
        if (in >> f && f != 0) khz.emplace_back(i, f);
    }
    if (!khz.empty()) {
        unsigned long top = 0;
        for (const auto& [c, f] : khz) top = std::max(top, f);
        for (const auto& [c, f] : khz) {
            if (f * 10 >= top * 9) {
                t.fast.push_back(c);
                t.max_fast_mhz = std::max<unsigned>(t.max_fast_mhz, static_cast<unsigned>(f / 1000));
            } else {
                t.slow.push_back(c);
                t.max_slow_mhz = std::max<unsigned>(t.max_slow_mhz, static_cast<unsigned>(f / 1000));
            }
        }
    }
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
