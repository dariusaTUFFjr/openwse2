# Engine Performance, Memory & PanVK Diagnostic Plan

This document captures the root-cause findings and prioritized engineering roadmap for:
1. Heavy-module mid-loading OOM kills (e.g. `Paradigm Chronotest`),
2. Low FPS (~5–10 FPS) on direct-ICD PanVK (`Mali-G68 MC4`), and
3. Genuine CPU, D3D9 shim, Vulkan renderer, and LLVM recompiler performance improvements.

---

## 1. Heavy-Mod Mid-Loading OOM Root Causes

When loading large modules (e.g. 500+ MiB of module assets on top of ~362 MiB of translated `.so` code), Android's `lmkd` (Low Memory Killer) can terminate the process mid-load without triggering `on_signal` or `on_fault` in `engine/src/recomp/r4_startup.cpp` (evidenced by mid-line log truncation right as `D3DXCreateTextureFromFileExA` ramps up).

Four concrete memory-bloat bugs in the engine and Vulkan backend drive peak RSS far higher than necessary:

1. **3× Static Vertex/Index Buffer Duplication:**
   - `engine/include/wse/recomp/shim_d3d9.h:670-675` allocates `Obj::memory[0]` on `Lock()` and retains it permanently after `Unlock()`.
   - `platform/vulkan/d3d9_vulkan.cpp:5861-5875` keeps a second permanent CPU copy in `BufferObj::shadow` even after `upload_static_buffer()` completes.
   - `platform/vulkan/d3d9_vulkan.cpp:5152-5168` allocates the `DEVICE_LOCAL` `vk_buf` (which shares physical system RAM on unified-memory mobile SoCs).
   - Large BRF mesh packs therefore consume ~3× their actual size in RAM.
2. **Unbounded Staging Ring Retention:**
   - `stage_ring` (`platform/vulkan/d3d9_vulkan.cpp:2689-2709`) grows up to `64 MiB` per frame-in-flight slot (`2 × 64 MiB = 128 MiB`) during asset loading bursts and never shrinks back down afterward.
3. **Retained CPU Texture Copies:**
   - Locked textures retain their CPU buffer in `Obj::memory` (`engine/include/wse/recomp/shim_d3d9.h:1768-1778`) even after GPU upload.
4. **Resident Startup Buffers & Duplicate PDB Symbol Tables:**
   - `platform/android/r4_jni.cpp:584-586` keeps raw `o.exe`, `o.lua`, and `o.pdb` file buffers alive for the entire process lifetime.
   - `engine/src/recomp/r4_startup.cpp:1063-1070` (`g_pdb_syms`) and `engine/src/recomp/r4_startup.cpp:1315-1320` (`names`) build two separate full copies of all 23,137 PDB symbol entries.

---

## 2. PanVK Low-FPS Diagnosis (`Mali-G68 MC4`)

Probing direct-ICD PanVK reports `swapchain=no`, `ahb=yes`.

- In `platform/vulkan/d3d9_vulkan.cpp:1793-1821` (`setup_android_presentation_locked`), Tier 2 zero-copy presentation (`AHardwareBuffer + ASurfaceControl`) is opt-in and defaults to `custom_driver_shared_buffers = false`.
- Consequently, PanVK silently falls back to Tier 3 `native_window_cpu_fallback(ANativeWindow_lock)` (`platform/vulkan/d3d9_vulkan.cpp:2285-2346`).
- Every frame performs a full-resolution (`2412×1080` RGBA8 ≈ 10.4 MB/frame) GPU→CPU readback (`vkCmdCopyImageToBuffer`), memory invalidation, and CPU `memcpy` into `ANativeWindow_lock`, stalling the pipeline and capping throughput to ~5–10 FPS.
- Enabling Tier 2 (`AHardwareBuffer + ASurfaceControl`) eliminates the per-frame CPU readback; ARM System Vulkan (`49.1.0`) uses Tier 1 native `android_surface_wsi(swapchain)`.

---

## 3. Tier A — Runtime, D3D9 Shim, Vulkan Renderer & Memory Fixes (Zero Cache Invalidation)

All Tier A improvements preserve the existing translated `.so` cache (APK-only update):

### A1. Strip Per-Call Overhead from `Runtime` & `shim_d3d9.h`
- **`Runtime` lookup tables (`engine/include/wse/recomp/runtime.h:365-401, 522-527`):** Replace `std::map` (`imports_`, `import_names_`, `callables_`) with flat open-addressed hash tables + direct function pointers to eliminate red-black tree pointer chasing on every Win32 import and COM call.
- **Opt-in import tracing (`engine/src/recomp/r4_startup.cpp:1090-1103`):** Make `rt.trace_import` opt-in/lightweight for live runs instead of running atomic counters + `unordered_map::find` on every Win32 call (`EnterCriticalSection`, `HeapAlloc`, etc.).
- **Zero-lock COM object dispatch (`engine/include/wse/recomp/shim_d3d9.h:931-939`):** Store `Obj*` directly inside the 64-byte guest COM block right after the vtable pointer and cache the single `DeviceState*`, removing per-COM-call `std::mutex` locking and `std::map` lookups in `obj(self)`.
- **Fast `first_call` & flat `DeviceState` (`engine/include/wse/recomp/shim_d3d9.h:583-590, 684-726`):** Replace `first_call()` (`std::string` construction + mutex + `std::set<std::string>` lookup on every draw/constant call) with a per-method `bool`, and replace `DeviceState` `std::map` mirrors (`render`, `sampler`, `textures`, `streams`) in `apply_sb_op()` with flat arrays.

### A2. Vulkan State Dirty-Flagging & Mali Tile-Bandwidth Cuts (`platform/vulkan/d3d9_vulkan.cpp`)
- **Draw-state dirty bits (`prepare_draw`, `platform/vulkan/d3d9_vulkan.cpp:5477-5797`):** Track dirty flags on `D3d9DrawState` so unchanged pipeline keys, sampler sets (`get_sampler` / `get_sampler_set`), and UBO constant slices (`memcmp`) are skipped on consecutive draws.
- **Avoid Mali depth store DRAM traffic (`platform/vulkan/d3d9_vulkan.cpp:4045-4065`):** Use `VK_ATTACHMENT_STORE_OP_DONT_CARE` for unsampled backbuffer depth/stencil attachments so tile-based GPUs do not flush ~10.4 MB of depth data to DRAM every frame/pass.
- **Eliminate redundant full-screen passes (`platform/vulkan/d3d9_vulkan.cpp:1945-1964, 3324-3355`):** Merge the touch overlay pass or render directly to the swapchain when no post-FX passes (FXAA / EASU / RCAS / menu zoom) are active, avoiding full-screen `LOAD_OP_LOAD` + `vkCmdCopyImage` DRAM round-trips.

### A3. Memory Reclamation
- Drop static `BufferObj::shadow` immediately after `upload_static_buffer()` completes.
- Drop static `Obj::memory` immediately after `Unlock()` / `UnlockRect()` uploads to the backend.
- Shrink `stage_ring` back to 4 MiB after loading bursts instead of retaining 128 MiB permanently.
- Release raw `o.exe`, `o.lua`, and `o.pdb` buffers after startup initialization, and remove the duplicate `names` PDB map.

---

## 4. Tier B — LLVM x86_64 → ARM64 Recompiler Improvements (One-Time Cache Rebuild)

Tier B changes touch code generation and bump the lifter fingerprint (requiring one cache rebuild):

- **B1. Win64-Aware Register Preservation & Expanded Fast-ABI (`engine/src/recomp/lift_r1.cpp:678-686, 887-920`):** Currently only 1,341 / 11,544 functions (~11.6%) qualify for Fast-ABI (strict leaf functions using a small register subset). All other calls flush and reload all 16 GPRs + 16 XMMs (384+ bytes) to/from `CpuState` on every call. Expanding Fast-ABI eligibility and preserving Win64 callee-saved registers across calls in ARM64 registers will substantially reduce translated memory traffic.
- **B2. Monomorphic Inline Caching (IC) for Indirect/Virtual Calls (`engine/src/recomp/lift_r1.cpp`, `engine/include/wse/recomp/runtime.h`):** Warband's C++ engine relies heavily on virtual calls (`call [rax+offset]`). A 1-slot inline cache at indirect call sites bypasses `Runtime::hook_dispatch` hash-table lookups on repeated targets.
- **B3. In-Battle Optimization Coverage (`engine/src/recomp/r4_startup.cpp:300-323`):** With a 455-sample startup PGO profile, 80/88 batches (~90% of the binary, including battle AI/combat/rendering loops) are compiled at `-O1`. Defaulting non-hot batches to `-O2` (keeping `-O3` for PGO hot functions) and capturing a real in-battle PGO profile unlocks full optimization across active gameplay.

---

## 5. Rollout Order

1. **Phase 1 (Tier A):** Ship runtime, D3D9 shim, Vulkan tile-bandwidth, and memory reclamation fixes first (APK-only, zero cache invalidation) to resolve the heavy-mod OOM crash and cut CPU/GPU frame overhead.
2. **Phase 2 (Tier B):** Batch recompiler ABI, indirect-call IC, and `-O2`/battle PGO improvements together so the translated cache only needs to be rebuilt once.
