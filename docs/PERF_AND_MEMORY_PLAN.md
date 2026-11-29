# Engine Performance, Memory & PanVK Plan

Scope:
1. Heavy modules killed mid-load (e.g. `Paradigm Chronotest`, out of memory),
2. Low FPS on PanVK (`Mali-G68 MC4`, direct ICD), and
3. CPU, D3D9 shim, Vulkan renderer and translator costs.

Revised 2026-11-29 after a review against the code (first version: `e5e1a74`). Every number below is
labelled with where it comes from; "not measured" means nobody has a log line for it yet.

**Translator fingerprint.** The translated-code cache is keyed by `WSE_LIFTER_SOURCES_HASH`, a hash of the
files in `_wse_lifter_sources` (`CMakeLists.txt:671-679`). That list includes
`engine/include/wse/recomp/runtime.h` and `engine/src/recomp/r4_startup.cpp`, so any edit to either one,
even a comment, makes every prepared cache stale. The LLVM optimization level is also part of each cache key
(`r4_startup.cpp:303-305`), so changing a default level makes the cache miss too, without changing the
fingerprint. Current fingerprint on `main`: `8fc568bc7e9567fd`.

| Phase | Files it may touch | Cache |
|---|---|---|
| 0 Measure | `r4_jni.cpp`, `shim_d3d9.h`, `d3d9_vulkan.{h,cpp}` | kept |
| 1 APK-only fixes | `shim_d3d9.h`, `d3d9_vulkan.{h,cpp}`, `r4_jni.cpp` | kept |
| 2 One rebuild | `runtime.h`, `r4_startup.cpp`, `lift_r1*.cpp`, opt-level defaults | rebuilt once |

---

## 1. What is known

### Out of memory while loading heavy modules
- `lmkd` kills with `SIGKILL`, which no handler sees, so `on_signal` / `on_fault` in `r4_startup.cpp` never
  run. The report log stops mid-line while `D3DXCreateTextureFromFileExA` calls ramp up
  (`Paradigm Chronotest` run).
- Peak memory on the R4 phone run (Native, menu): 812 MiB (`STATUS.md:176`). No breakdown by kind exists yet.
- The ~362 MiB of translated code is loaded from `.so` files: its pages are file-backed and clean, so the
  kernel can drop and re-read them. It does not press on memory the way the game's own allocations do.
  Anonymous memory (`RssAnon`) is the number that matters for `lmkd`.

Confirmed in the code (sizes not measured):

1. **Static vertex/index buffers are held three times.** The shim's copy that `Lock` hands the game
   (`Obj::memory[0]`, allocated on first lock, `shim_d3d9.h:670-675`), the Vulkan backend's copy
   (`BufferObj::shadow`, `d3d9_vulkan.cpp:5861-5875`), and the `DEVICE_LOCAL` `VkBuffer`
   (`d3d9_vulkan.cpp:5152-5168`), which on a phone also sits in system RAM.
2. **The staging ring never shrinks.** `stage_bytes` (`d3d9_vulkan.cpp:2689-2709`) doubles the ring until it
   reaches 64 MiB per frame slot (2 slots, so up to 128 MiB of host-visible memory) and keeps it for the rest
   of the run.
3. **Textures the game locks keep their CPU copy** in `Obj::memory` (`shim_d3d9.h:1763-1778`). Textures loaded
   from `.dds` files, the bulk of a module, do not: `texture_from_image` sends the file straight to
   `upload_texture_dds` and never allocates `Obj::memory` (`shim_d3d9.h:845-864`).
4. **Startup buffers stay alive.** `r4_jni.cpp:584-586` reads `o.exe`, `o.lua` and `o.pdb` whole, and they live
   for the whole run: startup keeps `&o.exe` / `&o.lua` (`r4_startup.cpp:1021-1022`), although the image the
   game runs from is a separate copy (`exe.mapped`). The PDB publics are also turned into two tables,
   `g_pdb_syms` (`r4_startup.cpp:1063-1070`) and `names` (`r4_startup.cpp:1315-1320`). Sizes of the three files
   on the user's install: not recorded here yet.

### PanVK frame rate
- User-reported: ~5–10 FPS on PanVK (in chat; not in a log yet).
- **Measured in a field battle (2026-11-29, HUD screenshots, same village scene):**

  | Driver | FPS | Frame | Game CPU (`cpu_ms`) | GPU (`gpu_ms`) | Inside `present()` | Scale |
  |---|---|---|---|---|---|---|
  | System Vulkan (swapchain) | 57.7 | 17.3 ms | 15.5 ms | 16.4 ms | ~1.8 ms | 50% |
  | PanVK FristOneRR (CPU copy) | 26.8 | 37.3 ms | 14.8 ms | 11.3 ms | **~22.5 ms** | 75% |

  `cpu_ms` is the game thread's work from the end of one `present()` to the next
  (`d3d9_vulkan.cpp`, `reported_cpu_ms`), so the rest of the frame is spent inside `present()`. On
  PanVK that is ~22 ms per frame, more than the GPU's 11.3 ms: the CPU copy into the window, on the
  game thread. PanVK's GPU drew 2.25× the pixels of System Vulkan (75% against 50%) in less time.
  Single readings of different moments; Warband's own counter showed 40 and 26.
- PanVK presents through the CPU copy (`native_window_cpu_fallback(ANativeWindow_lock)`): the probe reports
  `swapchain=no`, `ahb=yes`, and the zero-copy path is off by default.
- **The zero-copy path is off on purpose.** On the user's Reno 11 it drew grey static and stalled the whole
  phone (60 frames at 153/s, then 30 frames in over a minute), most likely a gralloc layout (AFBC) the
  compositor does not read (`STATUS.md:204`, `d3d9_vulkan.h:72-75`). With the CPU copy, both went away
  (`STATUS.md:205`). It is already a launcher switch: Advanced > "Custom driver zero-copy buffers".
- **The CPU copy does not stall the GPU.** Each frame slot reads back into its own buffer (preferring
  `HOST_CACHED` memory), and the window gets a frame only after its fence has signalled
  (`d3d9_vulkan.cpp:2185-2229`, `2337-2345`, `show_finished_cpu_locked`).
- **Measured:** while loading, PanVK through the CPU copy ran faster than System Vulkan on a real swapchain:
  12 presents/s against 8–9 (`STATUS.md:203-205`). The readback alone does not explain 5–10 FPS.
- Not yet looked at: `ANativeWindow_lock` can wait for a free window buffer, and `write_window_locked` runs
  under `api_mutex`, so the game thread could wait on it.

### Per-call CPU costs (not measured)
- **Every D3D9 COM call** goes through: `Runtime::hook_dispatch` (a hash-table miss, then `import_names_` and
  `callables_` `std::map` lookups, `runtime.h:365-381`), a `std::function`, `obj(self)` (mutex + `std::map`,
  `shim_d3d9.h:625-629`), the `captured(...)` wrapper (`shim_d3d9.h:931-939`), another `std::function`, and
  often `first_call(...)` (a `std::string` built from a literal, a mutex, a `std::set<std::string>` lookup,
  `shim_d3d9.h:583-590`). `apply_sb_op` also writes `std::map` mirrors (`render`, `sampler`, `textures`,
  `streams`) next to the flat `DeviceState::draw` arrays (`shim_d3d9.h:684-726`).
- **Win32 imports** add `trace_import` (`r4_startup.cpp:1090-1103`): an atomic add, a ring write and an
  `unordered_map` lookup. The R4 phone run made 506,064 import calls over 1,000 frames (`STATUS.md:176`),
  about 500 per frame, so this is small. The ring is also what the crash report lists as recent imports.
  Keep it.
- **Translated calls:** every call that is not a fast-ABI call stores and reloads all 16 GPRs, all 16 XMM
  registers and the flags through `CpuState` (`Ctx::flush` / `Ctx::reload`, `lift_r1.cpp:454-486`).
  1,341 of 11,544 exe functions qualify for the fast ABI (`Paradigm Chronotest` log; rules in
  `is_fast_abi_eligible`, `lift_r1.cpp:887-920`: no calls, a small register set).
- **Optimization levels** (`translate`, `r4_startup.cpp`): without a profile, an address-window batch
  holding a function from the hot-symbol list (Bullet, `rglSkeleton`, `rglMatrix`, ..., `lua`, `WSE`) gets
  `-O2` (`StartupOptions::opt`) and every other window `-O1` (`cold_opt`); **with any profile, every window
  batch gets `cold_opt`**, so loading a profile moved all non-hot code from `-O2` to `-O1`, and only the
  profile's hot functions (`<tag>_hot_<n>`) get `-O3`. In the `Paradigm Chronotest` run, the 455-sample
  startup PGO profile produced 88 exe batches (80 windows plus 8 hot `-O3` batches), and 80 of the 88 were
  `-O1`. The profile was taken at startup, so battle code is not in it.

---

## 2. Phase 0 — Measure (no cache change)

The `fps:` report line already has `cpu_ms`, `gpu_ms` (Vulkan timestamps), `scale`, `thermal` and `path`
(`r4_jni.cpp:901-919`); the `load:` line has file, texture and CPU time. Missing:

- **M1. Memory line.** Every `fps:` interval, log `mem:` with `VmRSS`, `RssAnon`, `RssFile`, `VmHWM` from
  `/proc/self/status`, plus byte counters: shim `Obj::memory` total (buffers and textures separately),
  backend `BufferObj::shadow` total, Vulkan memory allocated per heap, staging ring capacity per slot.
  Write it with a flush, so a run killed by `lmkd` still has its last line.
  **Done (2026-11-29, `perf/memory`; not run on the phone):** every 5 s, from its own thread (loading
  presents few frames), the report gets `mem: rss= anon= file= shmem= peak= swap= MiB | vk=<in use>/<reserved>
  img= host= vb_copy= staging= | shim_vb= shim_tex= shim_other= MiB` (`VulkanD3d9Backend::memory_stats`,
  `shim::D3d9::cpu_memory_bytes`, `/proc/self/status`). Every report line is flushed.
- **M2. Present wait.** Time spent in `ANativeWindow_lock` + copy + `unlockAndPost` per frame on the CPU-copy
  path, and the time the game thread waited for `api_mutex`.
  **Done (2026-11-29, not yet run on the phone):** the `fps:` line now has `present_ms` (inside
  `present()`), `fence_ms` (of which waiting for the previous frame's GPU work) and, on the CPU-copy
  path, `shown` (frames written to the window per second), `win_lock_ms`, `win_copy_ms`,
  `win_post_ms` and `present_thread`; the HUD adds `/P:<present_ms>` and "shown N" when fewer
  frames reach the window than the game draws. Not done: the `api_mutex` wait.
- **M3. Call counts.** COM calls per frame (total and the top 10 methods) and imports per frame, logged next
  to `fps:`. Counting is one relaxed atomic add per call in the shim; no change to `runtime.h`.

Runs: one `Paradigm Chronotest` load until it is killed (or reaches the menu), and one field battle on each
of PanVK and System Vulkan, same module, same settings.

**Done when** a report from each run has `mem:` lines up to the end, present-wait and call counts, and the
numbers are written into this section: which kind of memory grows during the heavy load, and whether PanVK's
frame time is CPU, GPU or present wait.

---

## 3. Phase 1 — APK-only fixes (cache kept)

Order by what Phase 0 shows; each item says what would make it worth doing.

### P1. Memory
- **One CPU copy of each static buffer, not two.** Keep the shim's `Obj::memory` (a later `Lock` without
  `DISCARD`, or a partial lock, must see the old bytes; texture sub-surfaces share their parent's memory,
  `shim_d3d9.h:676-681`). Drop the backend's `BufferObj::shadow` for a **static** buffer once it has been
  uploaded to its `VkBuffer`, and stage later partial updates from the bytes `update_buffer` receives. Keep
  `shadow` for dynamic buffers (`dyn_write` reads it, `d3d9_vulkan.cpp:2783`) and for anything written before
  `gpu_ready` (`upload_static_buffer` returns early, `d3d9_vulkan.cpp:5150`).
  Saves about a third of static-buffer RAM. *Worth it if* M1 shows shadow bytes in the tens of MiB.
  *Done when* host tests cover: re-lock without `DISCARD` returns the old bytes; partial update after the
  shadow is gone draws the right data; a buffer created before `gpu_ready` still uploads.
  **Done (2026-11-29, `perf/apk-fixes`; not run on the phone):** after the upload that fills its `VkBuffer`,
  a static buffer's `shadow` is freed (`VulkanD3d9Config::free_static_buffer_copies`, on); later updates
  are staged from the new bytes (`write_static_direct`). Dynamic buffers and buffers written before
  `gpu_ready` keep it (unchanged). GPU test (`WSE_TEST_SYSTEM_VULKAN=1`): the copy is freed after the first
  draw, four 4-byte updates after it draw the new colour, a draw recorded before them in the same frame keeps
  the old one, and the next frame keeps the new one. The shim's lock semantics are unchanged.
- **Shrink the staging ring.** When a slot's ring is above 4 MiB and the last N frames (e.g. 120) staged less
  than a quarter of it, retire it through `retired_bufs` and start again at 4 MiB.
  **Done (2026-11-29, `perf/memory`):** checked when the slot's cursor resets, after its fence (the GPU is
  done with that ring), so the ring is destroyed there directly and the next upload makes a 4 MiB one.
  *Done when* the M1 staging capacity drops back after loading in the phone report, and a host test shows the
  ring is replaced only through `retired_bufs`.
- Not in this phase: dropping `Obj::memory` after `Unlock` (breaks D3D9 lock semantics, see above), and freeing
  `o.exe` / `o.lua` / `o.pdb` or the second PDB table (both need `r4_startup.cpp`: Phase 2).

### P2. Per-call CPU cost in the shim (`shim_d3d9.h` only)
- `first_call`: one `std::atomic<bool>` per method, captured by its lambda, instead of building a
  `std::string` and locking a `std::set` on every call.
- `obj(self)`: a lookup without the global mutex (e.g. a flat open-addressed table keyed by the 64-byte block
  address, or the `Obj*` kept in the block after the vtable word if nothing in the game reads past the
  vtable pointer; check with the R5 capture before relying on it).
- `apply_sb_op`: drop the `std::map` mirrors where `DeviceState::draw` already holds the value, keeping the
  `Get*` methods working from the flat arrays.
  **Done (2026-11-29):** `first_call` takes no lock after a name's first call (`perf/panvk-gpu`).
  `perf/apk-fixes`: `obj(self)` reads a lock-free open-addressed index (`ObjIndex`; objects are never
  erased and their blocks never reused, so it only grows); the `render`, `sampler`, `textures` and
  `streams` mirrors are arrays for the usual keys (`FlatKeyed`: render states below 256, samplers 0-15,
  stages and streams 0-15) with a map for the rest, so `Get*` still returns the last value set or zero.
  Test: 2000 more objects stay found as the index grows; `Get*` for unset, array and far keys
  (`D3DVERTEXTEXTURESAMPLER0`).
- The `hook_dispatch` map lookups are in `runtime.h`: Phase 2.

*Worth it if* M3 shows thousands of COM calls per frame in battle. *Done when* `recomp_test` / shim tests
pass and the battle `cpu_ms` drops in a phone report with the same scene.

### P3. Vulkan
- **Draw-state dirty bits** in `prepare_draw` (`d3d9_vulkan.cpp:5477-5797`): skip pipeline-key, sampler-set
  and constant uploads (`memcmp`) that did not change since the last draw.
  **Done (2026-11-29, `perf/apk-fixes`):** binds and constant uploads were already skipped when unchanged.
  Added one-entry caches for the work before them: the shader pair (four hash lookups), the pipeline
  (hashing a ~100-byte key) and the sampler set (a texture lookup and a sampler lookup per stage, then a
  hash of the set). `draw_cache_gen` drops them when a texture view is made or destroyed, a shader id
  changes or the caches behind them are cleared; the sampler set is reused only within a frame (it marks
  its textures used). GPU test: a texture recreated between two identical draws of one frame is sampled
  (checked to fail with the invalidation removed).
- **Depth store.** The backend ends and reopens render passes inside a frame (flushes, uploads, render-target
  switches) and reopens them with depth loaded (`d3d9_vulkan.cpp:4061-4064`), so `STORE_OP_DONT_CARE` would
  lose depth between passes of the same frame. It is safe only for a depth surface's last pass before its next
  clear, which the backend only knows at `Clear` / `Present`. Do it only with that tracking; *done when* a
  host test that splits a frame mid-way still depth-tests correctly.
- **Touch overlay pass** (`d3d9_vulkan.cpp:3324-3355`): draw the overlay inside the last scene pass when no
  post-FX pass (FXAA / EASU / RCAS / menu zoom) runs, instead of a separate full-screen `LOAD_OP_LOAD` pass.
  *Worth it if* `gpu_ms` is the bottleneck.
- **CPU-copy present: done (2026-11-29, not yet run on the phone).** The battle reading above showed
  ~22 ms per frame inside `present()` on PanVK. The window copy now runs on a presenter thread
  (`wse/platform/frame_presenter.h`: three readback buffers, only the newest finished frame is
  shown, a window change waits for a copy in progress), so the game thread goes on with the next
  frame. `VulkanD3d9Config::cpu_present_thread` (on) turns it off. Also fixed: a frame counted as
  finished when a mid-frame flush of the same frame number had finished, so the window (and the
  zero-copy path) could read a readback the GPU was still writing; frames are now keyed by a
  per-submit serial. *Done when* a PanVK battle report shows `present_ms` near `fence_ms` and the
  frame time near `max(cpu_ms, gpu_ms)`, with `shown` close to the FPS.
  **Phone result (2026-11-29, APK `f3a95c2`, power saving on, `moderate` thermal):** the window copy
  left the game thread (lock 1.5 + copy 5 + post 2.5 ms per frame on the presenter thread; `shown` =
  FPS), but `present_ms` ~ `fence_ms` (~10 ms at 50% scale, ~18 ms at 70%): the game thread waits for
  the GPU. PanVK's timestamp queries read 0.3-2 ms for full-screen menu frames that still made the
  game wait 7-13 ms, so `gpu_ms` is wrong on PanVK and the GPU, not the copy, is the limit (about
  30 ms per frame at 50%; the earlier "PanVK's GPU is faster" reading came from those timestamps).
- **CPU-copy readback at the render size and GPU time from fences: built (2026-11-29,
  `perf/panvk-gpu` on top of `perf/present-thread`; not run on the phone).** With the CPU copy, the
  frame is read back at the size it was rendered and the compositor scales it to the window
  (`VulkanD3d9Config::cpu_copy_render_size`, on): no EASU upscale to 2412x1080, RCAS on the rendered
  region only (`kFsrRcas` clamps to `con.zw`), the touch overlay drawn into that region; at 50% a
  quarter of the readback bytes and of the presenter's copy. Not with FXAA or the menu zoom (both
  sample the whole image; FXAA at a reduced scale sampled the whole image on the full-size path; fixed
  2026-11-29 on `perf/apk-fixes`: it reads only the rendered region, GPU test at 50%). GPU time from fences: when the game thread has to wait for a frame,
  the GPU took from max(previous frame's end, its submit) to the wait's end (`gpu_busy_ms` in the
  report, the HUD's `G:` shows the larger of that and the timestamps, and dynamic resolution uses it);
  CPU-copy and shared-buffer paths only (a swapchain's queue also waits for vsync). *Done when* a
  PanVK battle at the same scale shows a lower `fence_ms` and higher FPS than the `f3a95c2` report.
- **Zero-copy on PanVK:** stays off. Turning it on again needs a fix for the static and the stall first (e.g.
  gralloc usage flags that rule out AFBC, explicit release fences); test it behind the existing switch.

---

## 4. Phase 2 — One cache rebuild

Batch everything that touches the fingerprint, or the optimization level, into one change, and say the old
and new fingerprint before pushing it (the user may have a prepared cache).

- **R1. `runtime.h` dispatch:** flat tables (or direct function pointers) for `imports_`, `import_names_` and
  `callables_` (`runtime.h:522-527`), and COM thunks checked before the import-name lookup in
  `hook_dispatch`.
- **R2. `r4_startup.cpp` memory:** one PDB table instead of two (`names` built from `g_pdb_syms`), and
  `o.exe` / `o.lua` / `o.pdb` released once translation and loading are done (nothing reads them after
  `exe.mapped` / `lua.mapped` exist; check the PGO and crash-report paths first). `trace_import` stays.
- **B1. Register traffic around calls:** keep Win64 callee-saved registers (rbx, rbp, rdi, rsi, r12-r15,
  xmm6-15) in host registers across calls instead of the full flush/reload, and widen fast-ABI eligibility.
  Must keep the unwind path in `guest_call` working (`lift_r1.cpp:670-690`).
  **Built (2026-11-29, `perf/b1-abi` on top of `perf/battle-pgo`; CI and phone not run).** Measured first
  on the user's v1.1.5.6 exe with the translator's own discovery: a whole-call-graph register summary
  does not work (78% of functions reach an indirect call or a context capture through the statically
  linked CRT's error paths: `_callnewh`, `__report_gsfailure`, `_CxxThrowException`). Checked per callee
  instead (`engine/src/recomp/abi_contract.h`): an abstract run proves a function never uses an incoming
  nonvolatile value except to save it on the stack (or in a register) and restores every one and rsp at
  each return; a callee it calls while a nonvolatile is still in its register must keep the contract too.
  Result: 11,301 of 11,462 functions (98.6%), 70,092 of 70,322 direct call sites (99.7%). A call to one
  stores and reloads only rax/rcx/rdx/r8-r11, xmm0-5, rsp, the flags and the caller's frame register
  (about 57% fewer register bytes per such call, static). The resume path of a frame with handlers now
  reloads only volatile registers and rsp. Computed only when a batch is translated. Fingerprint
  `8fc568bc7e9567fd` -> `d177f8b65b39e459` (one cache rebuild, shared with the `cold_opt` change).
- **B2. Inline cache for indirect calls:** a one-entry cache per `call [reg+off]` site in front of
  `Runtime::hook_dispatch`.
- **B3. Optimization levels:** a PGO profile recorded in a battle, not only at startup. Raising `cold_opt`
  to 2 makes translation slower and needs more memory; the phone already ran out of memory translating the
  three largest batches side by side (`STATUS.md:176`). Because the level is in the cache key, the PC
  preparation and the phone must use the same levels, or every phone start misses the cache.
  **Built (2026-11-29, `perf/battle-pgo`, held until the present-thread phone test; nothing run yet):**
  `cold_opt` defaults to 2 (`r4_startup.h`; the PC and the phone both take the default), so every batch
  is at least `-O2`, with or without a profile. Recording samples only while a battle or scene
  (`mbTacticalWindow`) is on screen: `r4_jni.cpp` turns the 1 kHz `ITIMER_PROF` off elsewhere, without
  touching `r4_startup.cpp`. Advanced > "Save performance profile" writes `wse_pgo.txt`, and
  `tools/prepare_for_phone.ps1` translates with `Downloads\wse_pgo.txt` (or `-PgoProfile`) and puts it in
  the zip. The translator fingerprint stays `8fc568bc7e9567fd`, but the cache keys of the window batches
  change (`opt2` instead of `opt1`), so the cache is prepared again once.

*Done when* `build_host.ps1` and CI pass, the R2 differential is no worse than on the current fingerprint,
the user has rebuilt the cache once, and a battle report shows the `cpu_ms` change against Phase 1.

---

## 5. Order

1. Phase 0 (measure), then this document is updated with the numbers.
2. Phase 1 items that the numbers point to.
3. Phase 2 as one change, with the fingerprint change announced first.
