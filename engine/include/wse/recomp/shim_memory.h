// Win64 memory for translated code (Phase 5 R4, `docs/RECOMP_PLAN.md` "R4 design", family
// "Memory"; v1.1.5.6: Heap* ~30 call sites, Global*/Local* 14, VirtualAlloc & co. from lua5164):
//
//   GetProcessHeap GetProcessHeaps HeapCreate HeapDestroy HeapAlloc HeapReAlloc HeapFree HeapSize
//   HeapValidate HeapCompact HeapLock HeapUnlock HeapWalk HeapSetInformation
//   LocalAlloc LocalReAlloc LocalFree LocalSize GlobalAlloc GlobalReAlloc GlobalFree GlobalSize
//   GlobalLock GlobalUnlock
//   VirtualAlloc VirtualFree VirtualProtect VirtualQuery
//
// Guest memory is host memory. Heap blocks come from the host allocator with a 16-byte header
// (size, owning heap), 16-byte aligned as on Windows x64; Local/Global memory is fixed (the handle
// is the pointer, so `GlobalLock` returns it). Virtual memory is real host address space
// (mmap / VirtualAlloc), reserved and committed read-write; the protection a guest asks for is
// recorded and reported by `VirtualQuery`, not enforced, and a request for a fixed address outside
// a region already reserved fails. Header-only.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <vector>

#include "wse/recomp/cpu_state.h"
#include "wse/recomp/runtime.h"
#include "wse/recomp/teb.h"

#if defined(_WIN32)
extern "C" __declspec(dllimport) void* __stdcall VirtualAlloc(void* address, std::size_t size, unsigned long type,
                                                              unsigned long protect);
extern "C" __declspec(dllimport) int __stdcall VirtualFree(void* address, std::size_t size, unsigned long type);
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace wse::recomp::shim {

inline constexpr std::uint32_t kHeapZeroMemory = 0x8;
inline constexpr std::uint32_t kHeapReallocInPlaceOnly = 0x10;
inline constexpr std::uint32_t kGmemZeroInit = 0x40;  // GMEM_ZEROINIT / LMEM_ZEROINIT
inline constexpr std::uint32_t kMemCommit = 0x1000, kMemReserve = 0x2000, kMemDecommit = 0x4000,
                               kMemRelease = 0x8000, kMemFree = 0x10000, kMemPrivate = 0x20000;
inline constexpr std::uint32_t kErrorNotEnoughMemory = 8;
inline constexpr std::uint32_t kErrorInvalidAddress = 487;
inline constexpr std::uint32_t kErrorNoMoreItems = 259;
inline constexpr std::uint64_t kVirtualGranularity = 65536;

namespace mem_detail {
template <class T>
void put(std::uint64_t va, T v) noexcept {
    std::memcpy(reinterpret_cast<void*>(va), &v, sizeof(T));
}
inline void* host_reserve(std::size_t n) noexcept {
#if defined(_WIN32)
    return VirtualAlloc(nullptr, n, 0x3000, 0x04);  // MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE
#else
    // Windows' allocation granularity is 64 KiB and mmap's is the page: reserve one granule more,
    // then unmap the head and tail around a 64 KiB-aligned block (`n` is a multiple of 64 KiB).
    constexpr std::size_t kGranule = 65536;
    void* p = mmap(nullptr, n + kGranule, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        return nullptr;
    }
    const auto raw = reinterpret_cast<std::uintptr_t>(p);
    const std::uintptr_t aligned = (raw + kGranule - 1) & ~static_cast<std::uintptr_t>(kGranule - 1);
    if (aligned > raw) {
        (void)munmap(p, aligned - raw);
    }
    const std::uintptr_t tail = raw + n + kGranule - (aligned + n);
    if (tail != 0) {
        (void)munmap(reinterpret_cast<void*>(aligned + n), tail);
    }
    return reinterpret_cast<void*>(aligned);
#endif
}
inline void host_release(void* p, std::size_t n) noexcept {
#if defined(_WIN32)
    (void)n;
    (void)VirtualFree(p, 0, 0x8000);
#else
    (void)munmap(p, n);
#endif
}
// Returns whole host pages inside `[p, p + n)` to the OS via MADV_DONTNEED and zeroes any
// unaligned head/tail with memset. Crucial on 16 KiB-page Android devices where Windows 4 KiB
// VirtualFree(MEM_DECOMMIT) ranges can share a host page with live committed neighbors.
inline void host_decommit_pages(void* p, std::size_t n, std::size_t page_size) noexcept {
    if (n == 0) return;
#if !defined(_WIN32)
    if (page_size >= 4096U && (page_size & (page_size - 1U)) == 0U) {
        const auto start = reinterpret_cast<std::uintptr_t>(p);
        const auto end = start + n;
        const std::uintptr_t mask = static_cast<std::uintptr_t>(page_size - 1U);
        const std::uintptr_t aligned_start = (start + mask) & ~mask;
        const std::uintptr_t aligned_end = end & ~mask;
        if (aligned_start >= start && aligned_start < aligned_end) {
            if (aligned_start > start) std::memset(p, 0, aligned_start - start);
            const std::size_t mid = aligned_end - aligned_start;
            if (::madvise(reinterpret_cast<void*>(aligned_start), mid, MADV_DONTNEED) != 0) {
                std::memset(reinterpret_cast<void*>(aligned_start), 0, mid);
            }
            if (end > aligned_end) std::memset(reinterpret_cast<void*>(aligned_end), 0, end - aligned_end);
            return;
        }
    }
#else
    (void)page_size;
#endif
    std::memset(p, 0, n);
}
inline void host_decommit(void* p, std::size_t n) noexcept {
    if (n == 0) return;
#if !defined(_WIN32)
    static const std::size_t kHostPage = []() noexcept -> std::size_t {
        const long ps = ::sysconf(_SC_PAGESIZE);
        return ps >= 4096L ? static_cast<std::size_t>(ps) : 4096U;
    }();
    host_decommit_pages(p, n, kHostPage);
#else
    std::memset(p, 0, n);
#endif
}
}  // namespace mem_detail

class Memory {
public:
    explicit Memory(Runtime& rt) : rt_(rt) { heaps_.insert(kProcessHeap); }
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;
    ~Memory() {
        for (auto& [base, r] : regions_) {
            mem_detail::host_release(reinterpret_cast<void*>(static_cast<std::uintptr_t>(base)), r.size);
        }
    }

    static constexpr std::uint64_t kProcessHeap = 0x0000000000A10000ULL;  // GetProcessHeap's handle
    static constexpr std::uint64_t kDefaultTailGuard = 16ULL;

    // Runtime switch for out-of-band headers on blocks >= kSideThreshold (OFF by default so it can
    // be soak-tested explicitly on device via `<work>/heap_oob.on` / `heap_oob.enable`).
    // Tradeoff on Android 64-bit Scudo (`AndroidSizeClassConfig`): primary size classes are
    // `power_of_2 + 16` (`0x00410..0x10010`, where +16 is Scudo's chunk header), so usable class
    // payloads are exact powers of two (1024..65536). Keeping a 16-byte tail guard (`size + 16`)
    // prevents small game buffer overruns from corrupting the next Scudo chunk header and enables
    // demand-paged `calloc` for `HEAP_ZERO_MEMORY`, while still crossing exact power-of-two classes
    // identically to the inline 16-byte header. Setting `tail_guard = 0` avoids those bumps at the
    // risk of zero tail slack on exact power-of-two buffers.
    static std::atomic<bool>& default_oob_headers() noexcept {
        static std::atomic<bool> enabled{false};
        return enabled;
    }
    static std::atomic<std::uint64_t>& default_oob_tail_guard() noexcept {
        static std::atomic<std::uint64_t> guard{kDefaultTailGuard};
        return guard;
    }
    void set_oob_headers(bool enabled, std::uint64_t tail_guard = kDefaultTailGuard) noexcept {
        oob_headers_ = enabled;
        oob_tail_guard_ = tail_guard;
    }
    [[nodiscard]] bool oob_headers() const noexcept { return oob_headers_; }
    [[nodiscard]] std::uint64_t oob_tail_guard() const noexcept { return oob_tail_guard_; }

    // What the game holds in its heaps, for the memory report: live bytes and blocks per heap
    // (slot 0 the process heap, slot k the k-th HeapCreate; later heaps share the last slot),
    // bytes in blocks of 1 MiB or more, and bytes left in heaps when HeapDestroy ran.
    static constexpr std::size_t kHeapSlots = 64;
    struct HeapStats {
        std::atomic<std::int64_t> bytes[kHeapSlots]{};
        std::atomic<std::int64_t> blocks[kHeapSlots]{};
        std::atomic<std::int64_t> big_bytes{0};
        std::atomic<std::uint32_t> created{0};
        std::atomic<std::uint32_t> destroyed{0};
        std::atomic<std::int64_t> destroyed_bytes{0};  // left in destroyed heaps (never freed)
        // What malloc holds for the game's blocks (`malloc_usable_size`): the blocks with our
        // header, malloc's size-class rounding and blocks shrunk in place at their old size.
        std::atomic<std::int64_t> usable_bytes{0};
    };
    static HeapStats& stats() noexcept {
        static HeapStats s;
        return s;
    }
    static std::size_t heap_slot(std::uint64_t heap) noexcept {
        if (heap < kProcessHeap) return kHeapSlots - 1;
        const std::uint64_t k = (heap - kProcessHeap) / 0x10000;
        return k < kHeapSlots ? static_cast<std::size_t>(k) : kHeapSlots - 1;
    }
    static void account(std::uint64_t heap, std::int64_t bytes, std::int64_t blocks) noexcept {
        auto& st = stats();
        const std::size_t k = heap_slot(heap);
        st.bytes[k].fetch_add(bytes, std::memory_order_relaxed);
        if (blocks != 0) st.blocks[k].fetch_add(blocks, std::memory_order_relaxed);
    }
    static std::int64_t usable_size(void* raw) noexcept {
#if defined(_WIN32)
        return static_cast<std::int64_t>(_msize(raw));
#else
        return static_cast<std::int64_t>(malloc_usable_size(raw));
#endif
    }
    static void account_big(std::uint64_t size, std::int64_t sign) noexcept {
        if (size >= (1ULL << 20)) {
            stats().big_bytes.fetch_add(sign * static_cast<std::int64_t>(size), std::memory_order_relaxed);
        }
    }

    // Host-side allocation as HeapAlloc does (used by other shims, e.g. FormatMessage's buffer).
    // When `oob_headers_` is enabled, blocks >= kSideThreshold keep metadata in a sharded side
    // table and reserve `oob_tail_guard_` (default 16) trailing slack bytes so small game buffer
    // overruns cannot corrupt the next Scudo chunk header; `HEAP_ZERO_MEMORY` uses `calloc`.
    std::uint64_t alloc(std::uint64_t heap, std::uint64_t size, bool zero) {
        if (oob_headers_ && size >= kSideThreshold && size <= ~std::uint64_t{0} - oob_tail_guard_) {
            const std::size_t req = static_cast<std::size_t>(size + oob_tail_guard_);
            void* raw = zero ? std::calloc(1U, req) : std::malloc(req);
            if (raw == nullptr) {
                return 0;
            }
            const auto p = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(raw));
            if ((p & 15U) == 0U) {
                {
                    auto& shard = side_shards_[side_shard_idx(p)];
                    const std::lock_guard<std::mutex> lock(shard.m);
                    shard.map.emplace(p, Header{size, heap ^ kMagic});
                }
                side_count_.fetch_add(1U, std::memory_order_release);
                account(heap, static_cast<std::int64_t>(size), 1);
                stats().usable_bytes.fetch_add(usable_size(raw), std::memory_order_relaxed);
                account_big(size, 1);
                return p;
            }
            std::free(raw);
        }
        // calloc: a big zeroed block straight from the OS takes no memory until the game writes to it.
        const auto total = static_cast<std::size_t>(size + kHeader);
        auto* raw = static_cast<std::uint8_t*>(zero ? std::calloc(1U, total) : std::malloc(total));
        if (raw == nullptr) {
            return 0;
        }
        Header h{size, heap ^ kMagic};
        std::memcpy(raw, &h, sizeof(h));
        account(heap, static_cast<std::int64_t>(size), 1);
        stats().usable_bytes.fetch_add(usable_size(raw), std::memory_order_relaxed);
        account_big(size, 1);
        return reinterpret_cast<std::uintptr_t>(raw) + kHeader;
    }
    // Frees a block from `alloc`; false when it is not one.
    bool free(std::uint64_t p) {
        if (p == 0) {
            return true;
        }
        Header h{};
        if (erase_side(p, h)) {
            account(h.owner ^ kMagic, -static_cast<std::int64_t>(h.size), -1);
            account_big(h.size, -1);
            void* raw = reinterpret_cast<void*>(static_cast<std::uintptr_t>(p));
            stats().usable_bytes.fetch_sub(usable_size(raw), std::memory_order_relaxed);
            std::free(raw);
            return true;
        }
        if (!inline_header(p, h)) {
            return false;
        }
        account(h.owner ^ kMagic, -static_cast<std::int64_t>(h.size), -1);
        account_big(h.size, -1);
        h.owner = 0;
        void* raw = reinterpret_cast<void*>(static_cast<std::uintptr_t>(p - kHeader));
        std::memcpy(raw, &h, sizeof(h));
        stats().usable_bytes.fetch_sub(usable_size(raw), std::memory_order_relaxed);
        std::free(raw);
        return true;
    }
    // The size of a block from `alloc`, or ~0 when it is not one.
    std::uint64_t size_of(std::uint64_t p) const {
        Header h{};
        if (find_side(p, h)) {
            return h.size;
        }
        return inline_header(p, h) ? h.size : ~std::uint64_t{0};
    }

    std::size_t install() {
        std::size_t n = 0;
        auto bind = [&](const char* name, Runtime::ImportShim shim) {
            for (const char* dll : {"KERNEL32.dll", "KERNELBASE.dll"}) {
                n += rt_.set_import(dll, name, shim);
            }
        };
        bind("GetProcessHeap", [](CpuState& s) { win64_return(s, kProcessHeap); });
        bind("GetProcessHeaps", [this](CpuState& s) {
            std::lock_guard<std::mutex> lock(m_);
            const auto count = static_cast<std::uint32_t>(win64_arg(s, 0));
            std::uint32_t i = 0;
            for (const std::uint64_t h : heaps_) {
                if (i < count) {
                    mem_detail::put<std::uint64_t>(win64_arg(s, 1) + 8ULL * i, h);
                }
                ++i;
            }
            win64_return(s, i);
        });
        bind("HeapCreate", [this](CpuState& s) {
            std::lock_guard<std::mutex> lock(m_);
            next_heap_ += 0x10000;
            heaps_.insert(next_heap_);
            stats().created.fetch_add(1, std::memory_order_relaxed);
            win64_return(s, next_heap_);
        });
        bind("HeapDestroy", [this](CpuState& s) {
            std::lock_guard<std::mutex> lock(m_);
            const std::uint64_t h = win64_arg(s, 0);
            const bool ok = h != kProcessHeap && heaps_.erase(h) != 0;  // its blocks are not reclaimed
            if (!ok) teb::set_error(s, teb::kErrorInvalidParameter);
            if (ok) {
                auto& st = stats();
                st.destroyed.fetch_add(1, std::memory_order_relaxed);
                const std::size_t k = heap_slot(h);
                if (k != kHeapSlots - 1) {
                    st.destroyed_bytes.fetch_add(st.bytes[k].exchange(0, std::memory_order_relaxed),
                                                 std::memory_order_relaxed);
                    st.blocks[k].store(0, std::memory_order_relaxed);
                }
            }
            win64_return(s, ok ? 1 : 0);
        });
        bind("HeapAlloc", [this](CpuState& s) {
            const std::uint64_t p = alloc(win64_arg(s, 0), win64_arg(s, 2), (win64_arg(s, 1) & kHeapZeroMemory) != 0);
            if (p == 0) teb::set_error(s, kErrorNotEnoughMemory);
            win64_return(s, p);
        });
        bind("HeapReAlloc", [this](CpuState& s) {
            win64_return(s, realloc(s, win64_arg(s, 0), static_cast<std::uint32_t>(win64_arg(s, 1)), win64_arg(s, 2),
                                    win64_arg(s, 3)));
        });
        bind("HeapFree", [this](CpuState& s) {
            const bool ok = free(win64_arg(s, 2));
            if (!ok) teb::set_error(s, teb::kErrorInvalidParameter);
            win64_return(s, ok ? 1 : 0);
        });
        bind("HeapSize", [this](CpuState& s) { win64_return(s, size_of(win64_arg(s, 2))); });
        bind("HeapValidate", [this](CpuState& s) {
            const std::uint64_t p = win64_arg(s, 2);
            win64_return(s, p == 0 || size_of(p) != ~std::uint64_t{0} ? 1 : 0);
        });
        bind("HeapCompact", [](CpuState& s) { win64_return(s, 1U << 20); });  // largest free block
        bind("HeapLock", [](CpuState& s) { win64_return(s, 1); });
        bind("HeapUnlock", [](CpuState& s) { win64_return(s, 1); });
        bind("HeapSetInformation", [](CpuState& s) { win64_return(s, 1); });
        bind("HeapWalk", [](CpuState& s) {  // the heap is not enumerable: an empty walk
            teb::set_error(s, kErrorNoMoreItems);
            win64_return(s, 0);
        });
        // Local / Global memory: fixed; flags at 0, size at 1 (Alloc) or handle at 0 (others).
        auto local_alloc = [this](CpuState& s) {
            const std::uint64_t p = alloc(kProcessHeap, win64_arg(s, 1), (win64_arg(s, 0) & kGmemZeroInit) != 0);
            if (p == 0) teb::set_error(s, kErrorNotEnoughMemory);
            win64_return(s, p);
        };
        auto local_free = [this](CpuState& s) {
            const std::uint64_t p = win64_arg(s, 0);
            if (free(p)) {
                win64_return(s, 0);  // NULL on success
            } else {
                teb::set_error(s, kErrorInvalidHandle);
                win64_return(s, p);
            }
        };
        auto local_realloc = [this](CpuState& s) {
            const auto flags = static_cast<std::uint32_t>(win64_arg(s, 2));
            win64_return(s, realloc(s, kProcessHeap, (flags & kGmemZeroInit) != 0 ? kHeapZeroMemory : 0, win64_arg(s, 0),
                                    win64_arg(s, 1)));
        };
        auto local_size = [this](CpuState& s) {
            const std::uint64_t n = size_of(win64_arg(s, 0));
            win64_return(s, n == ~std::uint64_t{0} ? 0 : n);
        };
        bind("LocalAlloc", local_alloc);
        bind("GlobalAlloc", local_alloc);
        bind("LocalFree", local_free);
        bind("GlobalFree", local_free);
        bind("LocalReAlloc", local_realloc);
        bind("GlobalReAlloc", local_realloc);
        bind("LocalSize", local_size);
        bind("GlobalSize", local_size);
        bind("GlobalLock", [](CpuState& s) { win64_return(s, win64_arg(s, 0)); });
        bind("GlobalUnlock", [](CpuState& s) {
            teb::set_error(s, 0);  // NO_ERROR: the (fixed) block is unlocked
            win64_return(s, 0);
        });
        bind("VirtualAlloc", [this](CpuState& s) { virtual_alloc(s); });
        bind("VirtualFree", [this](CpuState& s) { virtual_free(s); });
        bind("VirtualProtect", [this](CpuState& s) { virtual_protect(s); });
        bind("VirtualQuery", [this](CpuState& s) { virtual_query(s); });
        return n;
    }

private:
    static constexpr std::uint64_t kHeader = 16;
    static constexpr std::uint64_t kSideThreshold = 1024ULL;
    static constexpr std::size_t kSideShards = 16U;
    static constexpr std::uint64_t kMagic = 0x5E4A11C0C0FFEE00ULL;
    struct Header {
        std::uint64_t size;
        std::uint64_t owner;  // heap ^ kMagic while allocated
    };
    struct SideShard {
        mutable std::mutex m;
        std::unordered_map<std::uint64_t, Header> map;
    };
    static std::size_t side_shard_idx(std::uint64_t p) noexcept {
        return static_cast<std::size_t>(((p >> 16) ^ (p >> 12) ^ (p >> 6)) & (kSideShards - 1U));
    }
    bool find_side(std::uint64_t p, Header& h) const {
        if (p == 0 || (p & 15U) != 0U || side_count_.load(std::memory_order_acquire) == 0U) {
            return false;
        }
        const auto& shard = side_shards_[side_shard_idx(p)];
        const std::lock_guard<std::mutex> lock(shard.m);
        const auto it = shard.map.find(p);
        if (it == shard.map.end()) {
            return false;
        }
        h = it->second;
        return true;
    }
    bool erase_side(std::uint64_t p, Header& h) {
        if (p == 0 || (p & 15U) != 0U || side_count_.load(std::memory_order_acquire) == 0U) {
            return false;
        }
        auto& shard = side_shards_[side_shard_idx(p)];
        const std::lock_guard<std::mutex> lock(shard.m);
        const auto it = shard.map.find(p);
        if (it == shard.map.end()) {
            return false;
        }
        h = it->second;
        shard.map.erase(it);
        side_count_.fetch_sub(1U, std::memory_order_relaxed);
        return true;
    }
    bool inline_header(std::uint64_t p, Header& h) const {
        if (p < kHeader || (p & 15U) != 0U) {
            return false;
        }
        std::memcpy(&h, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p - kHeader)), sizeof(h));
        const std::uint64_t owner = h.owner ^ kMagic;
        if (owner == kProcessHeap) {
            return true;
        }
        std::lock_guard<std::mutex> lock(m_);
        return heaps_.count(owner) != 0;
    }

    std::uint64_t realloc(CpuState& s, std::uint64_t heap, std::uint32_t flags, std::uint64_t p, std::uint64_t n) {
        Header h{};
        bool is_side = find_side(p, h);
        if (!is_side && !inline_header(p, h)) {
            teb::set_error(s, teb::kErrorInvalidParameter);
            return 0;
        }
        const std::uint64_t old = h.size;
        if (n <= old) {
            if ((flags & kHeapZeroMemory) == 0 || n == old) {
                // Shrinking in place: the recorded size follows (HeapSize reports the new size).
                const Header updated{n, heap ^ kMagic};
                if (is_side) {
                    auto& shard = side_shards_[side_shard_idx(p)];
                    const std::lock_guard<std::mutex> lock(shard.m);
                    const auto it = shard.map.find(p);
                    if (it != shard.map.end()) {
                        it->second = updated;
                    }
                } else {
                    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p - kHeader)), &updated,
                                sizeof(updated));
                }
                account(heap, -static_cast<std::int64_t>(old - n), 0);
                account_big(old, -1);
                account_big(n, 1);
                return p;
            }
        }
        if ((flags & kHeapReallocInPlaceOnly) != 0) {
            teb::set_error(s, kErrorNotEnoughMemory);
            return 0;
        }
        const std::uint64_t q = alloc(heap, n, false);
        if (q == 0) {
            teb::set_error(s, kErrorNotEnoughMemory);
            return 0;
        }
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(q)),
                    reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p)),
                    static_cast<std::size_t>(old < n ? old : n));
        if (n > old && (flags & kHeapZeroMemory) != 0) {
            std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(q + old)), 0,
                        static_cast<std::size_t>(n - old));
        }
        (void)free(p);
        return q;
    }

    struct Region {
        std::size_t size = 0;
        std::uint32_t alloc_protect = 0x04;
        std::vector<std::uint32_t> page_state;    // per 4 KiB page: kMemReserve or kMemCommit
        std::vector<std::uint32_t> page_protect;  // per 4 KiB page: protect if committed, else 0
    };
    static constexpr std::uint32_t kErrorInvalidHandle = 6;

    // The region holding [va, va + n), or end().
    std::map<std::uint64_t, Region>::iterator region_of(std::uint64_t va, std::uint64_t n) {
        auto it = regions_.upper_bound(va);
        if (it == regions_.begin()) {
            return regions_.end();
        }
        --it;
        if (n > it->second.size || va - it->first > it->second.size - n) {
            return regions_.end();
        }
        return it;
    }

    // VirtualAlloc(address, size, type, protect). Checked on Windows:
    // - lpAddress == NULL reserves 64 KiB-aligned regions; MEM_RESERVE alone leaves pages with
    //   State = MEM_RESERVE and Protect = 0 (AllocationProtect keeps the requested protect).
    // - Re-reserving an already-reserved address fails with ERROR_INVALID_ADDRESS (487).
    // - MEM_COMMIT on an existing region rounds start down and (start + size) up to 4 KiB pages
    //   and updates only those pages.
    void virtual_alloc(CpuState& s) {
        const std::uint64_t want = win64_arg(s, 0);
        const std::uint64_t size = win64_arg(s, 1);
        const auto type = static_cast<std::uint32_t>(win64_arg(s, 2));
        const auto protect = static_cast<std::uint32_t>(win64_arg(s, 3));
        std::lock_guard<std::mutex> lock(m_);
        if (size == 0 || (type & (kMemCommit | kMemReserve)) == 0) {
            teb::set_error(s, teb::kErrorInvalidParameter);
            win64_return(s, 0);
            return;
        }
        if (want != 0) {
            if ((type & kMemReserve) != 0) {
                teb::set_error(s, kErrorInvalidAddress);
                win64_return(s, 0);
                return;
            }
            const std::uint64_t start = want & ~std::uint64_t{0xFFF};
            if (size > ~std::uint64_t{0} - want || want + size > ~std::uint64_t{0} - 0xFFFULL) {
                teb::set_error(s, kErrorInvalidAddress);
                win64_return(s, 0);
                return;
            }
            const std::uint64_t end = (want + size + 0xFFFULL) & ~std::uint64_t{0xFFF};
            const auto it = region_of(start, end - start);
            if (it == regions_.end()) {
                teb::set_error(s, kErrorInvalidAddress);
                win64_return(s, 0);
                return;
            }
            const std::size_t p0 = static_cast<std::size_t>((start - it->first) >> 12);
            const std::size_t p1 = static_cast<std::size_t>((end - it->first) >> 12);
            for (std::size_t p = p0; p < p1; ++p) {
                it->second.page_state[p] = kMemCommit;
                it->second.page_protect[p] = protect;
            }
            win64_return(s, start);
            return;
        }
        const std::size_t n = static_cast<std::size_t>((size + kVirtualGranularity - 1) & ~(kVirtualGranularity - 1));
        void* p = mem_detail::host_reserve(n);
        if (p == nullptr) {
            teb::set_error(s, kErrorNotEnoughMemory);
            win64_return(s, 0);
            return;
        }
        const bool committed = (type & kMemCommit) != 0;
        const std::size_t pages = n >> 12;
        Region r;
        r.size = n;
        r.alloc_protect = protect;
        r.page_state.assign(pages, committed ? kMemCommit : kMemReserve);
        r.page_protect.assign(pages, committed ? protect : 0);
        const auto va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p));
        regions_[va] = std::move(r);
        win64_return(s, va);
    }

    // VirtualFree(address, size, type). Checked on Windows:
    // - MEM_RELEASE requires size == 0 (else ERROR_INVALID_PARAMETER) and address == AllocationBase
    //   (else ERROR_INVALID_ADDRESS).
    // - MEM_DECOMMIT with size == 0 requires address == AllocationBase (else ERROR_INVALID_ADDRESS);
    //   otherwise rounds [va, va + size) to 4 KiB pages, zeroes them, and sets State = MEM_RESERVE,
    //   Protect = 0.
    void virtual_free(CpuState& s) {
        const std::uint64_t va = win64_arg(s, 0);
        const std::uint64_t size = win64_arg(s, 1);
        const auto type = static_cast<std::uint32_t>(win64_arg(s, 2));
        std::lock_guard<std::mutex> lock(m_);
        if (type == kMemRelease) {
            if (size != 0) {
                teb::set_error(s, teb::kErrorInvalidParameter);
                win64_return(s, 0);
                return;
            }
            const auto it = regions_.find(va);
            if (va == 0 || it == regions_.end()) {
                teb::set_error(s, kErrorInvalidAddress);
                win64_return(s, 0);
                return;
            }
            mem_detail::host_release(reinterpret_cast<void*>(static_cast<std::uintptr_t>(va)), it->second.size);
            regions_.erase(it);
            win64_return(s, 1);
            return;
        }
        if (type != kMemDecommit) {
            teb::set_error(s, teb::kErrorInvalidParameter);
            win64_return(s, 0);
            return;
        }
        if (size == 0) {
            const auto it = regions_.find(va);
            if (va == 0 || it == regions_.end()) {
                teb::set_error(s, kErrorInvalidAddress);
                win64_return(s, 0);
                return;
            }
            mem_detail::host_decommit(reinterpret_cast<void*>(static_cast<std::uintptr_t>(va)), it->second.size);
            std::fill(it->second.page_state.begin(), it->second.page_state.end(), kMemReserve);
            std::fill(it->second.page_protect.begin(), it->second.page_protect.end(), 0);
            win64_return(s, 1);
            return;
        }
        const std::uint64_t start = va & ~std::uint64_t{0xFFF};
        if (size > ~std::uint64_t{0} - va || va + size > ~std::uint64_t{0} - 0xFFFULL) {
            teb::set_error(s, kErrorInvalidAddress);
            win64_return(s, 0);
            return;
        }
        const std::uint64_t end = (va + size + 0xFFFULL) & ~std::uint64_t{0xFFF};
        const auto r = region_of(start, end - start);
        if (r == regions_.end()) {
            teb::set_error(s, kErrorInvalidAddress);
            win64_return(s, 0);
            return;
        }
        mem_detail::host_decommit(reinterpret_cast<void*>(static_cast<std::uintptr_t>(start)), static_cast<std::size_t>(end - start));
        const std::size_t p0 = static_cast<std::size_t>((start - r->first) >> 12);
        const std::size_t p1 = static_cast<std::size_t>((end - r->first) >> 12);
        for (std::size_t p = p0; p < p1; ++p) {
            r->second.page_state[p] = kMemReserve;
            r->second.page_protect[p] = 0;
        }
        win64_return(s, 1);
    }

    // VirtualProtect(address, size, newProtect, *oldProtect). Checked on Windows:
    // - NULL oldProtect fails with ERROR_NOACCESS (998) without changing protection.
    // - Reserved (uncommitted) pages fail with ERROR_INVALID_ADDRESS (487).
    void virtual_protect(CpuState& s) {
        const std::uint64_t va = win64_arg(s, 0);
        const std::uint64_t size = win64_arg(s, 1);
        const auto new_prot = static_cast<std::uint32_t>(win64_arg(s, 2));
        const std::uint64_t old = win64_arg(s, 3);
        if (old == 0) {
            teb::set_error(s, 998);  // ERROR_NOACCESS: Windows requires the out pointer
            win64_return(s, 0);
            return;
        }
        std::lock_guard<std::mutex> lock(m_);
        const std::uint64_t eff = size == 0 ? 1 : size;
        const std::uint64_t start = va & ~std::uint64_t{0xFFF};
        const std::uint64_t end = (va + eff + 0xFFFULL) & ~std::uint64_t{0xFFF};
        const auto r = region_of(start, end - start);
        std::uint32_t before = 0x04;
        if (r != regions_.end()) {
            const std::size_t p0 = static_cast<std::size_t>((start - r->first) >> 12);
            const std::size_t p1 = static_cast<std::size_t>((end - r->first) >> 12);
            for (std::size_t p = p0; p < p1; ++p) {
                if (r->second.page_state[p] != kMemCommit) {
                    teb::set_error(s, kErrorInvalidAddress);
                    win64_return(s, 0);
                    return;
                }
            }
            before = r->second.page_protect[p0];
            for (std::size_t p = p0; p < p1; ++p) {
                r->second.page_protect[p] = new_prot;
            }
        } else {
            before = 0x40;  // image or heap memory: PAGE_EXECUTE_READWRITE (nothing is enforced)
        }
        mem_detail::put<std::uint32_t>(old, before);
        win64_return(s, 1);
    }

    // VirtualQuery(address, *MEMORY_BASIC_INFORMATION, length) -> bytes written (48).
    void virtual_query(CpuState& s) {
        const std::uint64_t va = win64_arg(s, 0);
        const std::uint64_t mbi = win64_arg(s, 1);
        if (win64_arg(s, 2) < 48) {
            teb::set_error(s, 24);  // ERROR_BAD_LENGTH
            win64_return(s, 0);
            return;
        }
        std::lock_guard<std::mutex> lock(m_);
        std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(mbi)), 0, 48);
        const auto r = region_of(va, 1);
        const std::uint64_t page = va & ~std::uint64_t{0xFFF};
        if (r != regions_.end()) {
            const std::size_t idx = static_cast<std::size_t>((page - r->first) >> 12);
            const std::uint32_t st = r->second.page_state[idx];
            const std::uint32_t pr = r->second.page_protect[idx];
            std::size_t end_idx = idx + 1;
            while (end_idx < r->second.page_state.size() && r->second.page_state[end_idx] == st &&
                   r->second.page_protect[end_idx] == pr) {
                ++end_idx;
            }
            mem_detail::put<std::uint64_t>(mbi + 0, page);                                       // BaseAddress
            mem_detail::put<std::uint64_t>(mbi + 8, r->first);                                   // AllocationBase
            mem_detail::put<std::uint32_t>(mbi + 16, r->second.alloc_protect);                   // AllocationProtect
            mem_detail::put<std::uint64_t>(mbi + 24, static_cast<std::uint64_t>(end_idx - idx) << 12);  // RegionSize
            mem_detail::put<std::uint32_t>(mbi + 32, st);                                        // State
            mem_detail::put<std::uint32_t>(mbi + 36, pr);                                        // Protect
            mem_detail::put<std::uint32_t>(mbi + 40, kMemPrivate);                               // Type
        } else {
            // Memory this object did not allocate (the image, heaps, stacks): committed read-write.
            mem_detail::put<std::uint64_t>(mbi + 0, page);
            mem_detail::put<std::uint64_t>(mbi + 8, page);
            mem_detail::put<std::uint32_t>(mbi + 16, 0x04);
            mem_detail::put<std::uint64_t>(mbi + 24, 0x1000);
            mem_detail::put<std::uint32_t>(mbi + 32, kMemCommit);
            mem_detail::put<std::uint32_t>(mbi + 36, 0x04);
            mem_detail::put<std::uint32_t>(mbi + 40, kMemPrivate);
        }
        win64_return(s, 48);
    }

    Runtime& rt_;
    mutable std::mutex m_;
    std::set<std::uint64_t> heaps_;
    std::uint64_t next_heap_ = kProcessHeap;
    std::map<std::uint64_t, Region> regions_;
    bool oob_headers_ = default_oob_headers().load(std::memory_order_relaxed);
    std::uint64_t oob_tail_guard_ = default_oob_tail_guard().load(std::memory_order_relaxed);
    std::array<SideShard, kSideShards> side_shards_;
    std::atomic<std::size_t> side_count_{0};
};

}  // namespace wse::recomp::shim
