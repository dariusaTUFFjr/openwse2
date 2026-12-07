// Bullet Physics' ConcRT task scheduler (`btTaskSchedulerPPL`) run on the calling thread.
//
// WSE2 makes a multithreaded physics world when `rglConfig::Threads::bThreadedPhysics` is on
// (`rglPhysicsManager::createWorld`), which its first-run setup turns on for 4 or more cores
// (`WinMain`). Bullet then runs its parallel loops on Microsoft's Concurrency Runtime. Translated,
// ConcRT's idle workers mostly search for work: in a 200 vs 200 battle on the phone, its 4 workers
// took 19.1% of the process's CPU samples, most of it in `WorkSearchContext` and
// `FindVirtualProcessor`, little in Bullet.
//
// These replace the scheduler's three methods (v1.1.5.6 x64, checked by address before they are
// installed):
//   parallelFor(this, begin, end, grain, body)  -> body->forLoop(begin, end), vtable slot 1
//   parallelSum(this, begin, end, grain, body)  -> body->sumLoop(begin, end), vtable slot 1
//   setNumThreads(this, n)                      -> the count, without a ConcRT scheduler
// What the original does for a range no larger than `grain`. Each loop's iterations are
// independent (Bullet runs them on any thread in any order), so one call over the whole range
// gives the same results; a sum is added in one of the orders ConcRT may use.
#pragma once

#include "wse/recomp/runtime.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace wse::recomp::bullet {

inline constexpr std::uint64_t kParallelFor = 0x14048d310;    // ?parallelFor@btTaskSchedulerPPL@@...
inline constexpr std::uint64_t kParallelSum = 0x14048d4f0;    // ?parallelSum@btTaskSchedulerPPL@@...
inline constexpr std::uint64_t kSetNumThreads = 0x14048d6f0;  // ?setNumThreads@btTaskSchedulerPPL@@UEAAXH@Z
inline constexpr std::uint64_t kSchedulerGlobal = 0x140611698;  // the int setNumThreads clears (unnamed)

inline Runtime* g_rt = nullptr;

namespace detail {
// body->vtable[1], or 0.
inline std::uint64_t slot1(std::uint64_t body) {
    if (body == 0) return 0;
    std::uint64_t vt = 0, fn = 0;
    std::memcpy(&vt, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(body)), 8);
    if (vt == 0) return 0;
    std::memcpy(&fn, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(vt + 8)), 8);
    return fn;
}
}  // namespace detail

inline void parallel_for(CpuState* s) {
    const auto begin = static_cast<std::int32_t>(win64_arg(*s, 1));
    const auto end = static_cast<std::int32_t>(win64_arg(*s, 2));
    const std::uint64_t body = win64_arg(*s, 4);
    const std::uint64_t fn = detail::slot1(body);
    if (begin < end && fn != 0 && g_rt != nullptr) {
        (void)g_rt->call_guest(*s, fn, {body, static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(end)});
        if (s->unwind_rsp != 0) return;
    }
    win64_return(*s, 0);
}

inline void parallel_sum(CpuState* s) {
    const auto begin = static_cast<std::int32_t>(win64_arg(*s, 1));
    const auto end = static_cast<std::int32_t>(win64_arg(*s, 2));
    const std::uint64_t body = win64_arg(*s, 4);
    const std::uint64_t fn = detail::slot1(body);
    float sum = 0.0F;  // the original's per-thread total starts at 0 and adds the loop's
    if (begin < end && fn != 0 && g_rt != nullptr) {
        std::uint8_t xmm0[16]{};
        (void)g_rt->call_guest(*s, fn, {body, static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(end)},
                               nullptr, xmm0);
        if (s->unwind_rsp != 0) return;
        float v = 0.0F;
        std::memcpy(&v, xmm0, 4);
        sum += v;
    }
    std::memcpy(s->xmm[0], &sum, 4);
    win64_return(*s, 0);
}

inline void set_num_threads(CpuState* s) {
    const std::uint64_t self = win64_arg(*s, 0);
    const auto n = static_cast<std::int32_t>(win64_arg(*s, 1));
    if (self != 0) {
        auto* p = reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(self));
        const std::int32_t count = std::max(1, std::min(n, 31));
        const std::int32_t zero = 0;
        std::memcpy(p + 0x18, &count, 4);
        std::memcpy(p + 0x10, &zero, 4);
        if (p[0x14] != 0) std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(kSchedulerGlobal)), &zero, 4);
    }
    win64_return(*s, 0);
}

}  // namespace wse::recomp::bullet
