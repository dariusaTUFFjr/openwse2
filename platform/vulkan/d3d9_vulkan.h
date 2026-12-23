// Phase 5 R5a step 4 (`docs/RECOMP_PLAN.md` "R5 — Graphics"): Vulkan 1.1 D3D9 backend
// built directly over `VulkanDriverLoader` (System Vulkan, PanVK, Turnip, Android HAL, and
// Mock ICD). `<vulkan/vulkan.h>` stays private inside `d3d9_vulkan.cpp`.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "driver_loader.h"
#include "wse/platform/performance.h"
#include "wse/platform/rhi_geometry.h"
#include "wse/recomp/d3d9_backend.h"

namespace wse::platform {

struct VulkanD3d9Config {
    std::string pipeline_cache_path{};     // optional on-disk VkPipelineCache file
    std::string spirv_cache_dir{};         // optional: glslang's SPIR-V per GLSL text, kept across runs
    std::uint32_t max_texture_size = 0U;   // optional P10.7 mip-cap for RGBA8 fallback (0 = uncapped)
    bool prefer_bc_compression = true;     // upload BC1/BC2/BC3 natively when supported
    bool prefer_bgra_vertex_format = true; // use B8G8R8A8_UNORM vertex fetch when supported (false forces shader swizzle)
    bool prefer_scaled_vertex_formats = true; // USCALED/SSCALED vertex fetch when supported (false forces shader rescale)
    bool eager_shader_compile = false;     // false: compile shaders lazily on first draw; true: compile at create_shader
    void* native_window = nullptr;         // Android ANativeWindow* (non-owning; null = offscreen)
    // Custom drivers (PanVK/Turnip) show frames through a CPU copy unless this is set: on the
    // reference phone (Mali-G68, PanVK FristOneRR v3.7.0) the zero-copy AHardwareBuffer path drew
    // grey static and stalled the GPU for seconds per frame (2026-11-22). The launcher sets it for
    // Turnip unless the player chose otherwise.
    bool custom_driver_shared_buffers = false;
    // The CPU copy into the window runs on its own thread, so the game thread goes on with the
    // next frame meanwhile (on the reference phone that copy took the game thread ~22 ms per
    // frame on PanVK, 2026-11-29). Off: the game thread copies at the end of `present()`.
    bool cpu_present_thread = true;
    // Free the backend's CPU copy of a static vertex/index buffer once its Vulkan buffer holds the
    // bytes (`docs/PERF_AND_MEMORY_PLAN.md` P1); later updates are staged from the new bytes.
    bool free_static_buffer_copies = true;
    // A packed copy of the position and skinning inputs of skinned vertex buffers, for the GPU's
    // position phase (`PositionStreamLayout`).
    bool position_streams = true;
    // Optional callback invoked once per presented frame (outside internal locks).
    std::function<void(std::uint64_t frame, double inst_fps, double avg_fps,
                       std::string_view presentation_path)>
        on_frame_presented{};
    std::string texture_cache_dir{};       // optional on-disk ETC2 cache directory (empty = no disk cache)
    // LRU cap for texture_cache_dir (0 = uncapped). The PC-prepared pack alone is ~620 MB for
    // Native (every size cap) and larger mods convert more, so the cap must sit well above a
    // module's working set or each start deletes textures the next load converts again.
    std::uint64_t max_texture_cache_bytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    bool prefer_etc2 = true;               // transcode DDS to ETC2 when BC is not used and ETC2 is supported
    bool simulate_etc2 = false;            // PC check: transcode to ETC2, decode back to RGBA8 and upload RGBA8
    bool rgba8_bc3 = false;                // test: BC3 (DXT5) textures load uncompressed, at most 512 px
    std::string shader_dump_dir{};         // diagnostics: each translated shader's GLSL written here (empty = off)
    unsigned etc2_threads = 0U;            // 0 = min(4, hardware_concurrency)
    // R5b sharpening (RCAS) and FXAA.
    float target_fps = 60.0F;
    float sharpness = 0.0F;          // 0 = off; RCAS strength in FSR stops (e.g. 0.2)
    bool fxaa = false;
    // Diagnostics: per kind of draw, its draws, triangles and the pixels that passed the depth
    // test (an occlusion query around every draw; draws are not merged). `take_draw_census()`.
    bool draw_census = false;
    // Diagnostics: a file read every 60 frames that holds a number, bits: 1 = shadow-map reads
    // skipped (a test: no shadows), 2 = depth pre-pass, 4 = blending off where it is ONE, ZERO, ADD,
    // 8 = a skinned vertex's unused bones read too, 16 = half of each skinned mesh,
    // 32 = three frames in flight, 64 = GPU time per render pass (the "gpu passes:" lines),
    // 128 = the game's drawing loops do not read ahead, 256 = post effects load the picture they
    // draw over, 512 = they clear it to magenta instead of black (any seen means they do not
    // cover it), 1024 = the small shadows under soldiers are not drawn (a test: how much they cost),
    // 2048 = each of them in a render pass of its own. On Android the property
    // `debug.wse2.perfmode` overrides it (adb shell setprop).
    std::string perf_mode_file;
    std::uint32_t perf_mode = 0U;  // the number to start with
    std::function<void(std::uint32_t mode)> on_perf_mode{};  // called when the file changes it
    // R6 full-resolution touch overlay pass (drawn after FSR/RCAS/FXAA so icons stay razor-sharp).
    std::function<bool(GeometryFrame& out_frame, std::uint32_t width, std::uint32_t height)>
        build_touch_overlay{};
    // R6 / P14.5 menu pinch-to-zoom query: returns {zoom, pan_x, pan_y}; zoom <= 1.01 disables.
    std::function<std::array<float, 3>()> query_menu_zoom{};
};

class VulkanD3d9Backend final : public wse::recomp::D3d9Backend {
public:
    explicit VulkanD3d9Backend(std::shared_ptr<VulkanDriverLoader> loader,
                               VulkanD3d9Config config = {});
    ~VulkanD3d9Backend() override;

    VulkanD3d9Backend(const VulkanD3d9Backend&) = delete;
    VulkanD3d9Backend& operator=(const VulkanD3d9Backend&) = delete;

    bool init(std::uint32_t width, std::uint32_t height, std::uint32_t color_fmt,
              std::uint32_t depth_fmt, std::string* error_out = nullptr) override;
    bool reset(std::uint32_t width, std::uint32_t height, std::uint32_t color_fmt,
               std::uint32_t depth_fmt, std::string* error_out = nullptr) override;
    [[nodiscard]] const wse::recomp::D3d9DriverReport& report() const noexcept override;

    void create_buffer(std::uint64_t id, bool is_index, std::uint32_t size,
                       bool dynamic, std::uint32_t fmt) override;
    void update_buffer(std::uint64_t id, std::uint32_t offset,
                       std::span<const std::uint8_t> bytes, std::uint32_t lock_flags) override;
    void* lock_buffer(std::uint64_t id, std::uint32_t offset, std::uint32_t size,
                      std::uint32_t lock_flags) override;
    void unlock_buffer(std::uint64_t id, std::uint32_t offset, std::uint32_t size,
                       std::uint32_t lock_flags) override;
    void destroy_buffer(std::uint64_t id) override;

    void create_texture(std::uint64_t id, int kind, std::uint32_t width, std::uint32_t height,
                        std::uint32_t depth, std::uint32_t levels, std::uint32_t fmt,
                        std::uint32_t usage) override;
    void upload_texture_level(std::uint64_t id, std::uint32_t face, std::uint32_t level,
                              std::span<const std::uint8_t> bytes, std::uint32_t row_pitch) override;
    void upload_texture_dds(std::uint64_t id, std::span<const std::uint8_t> dds_bytes) override;
    void generate_mipmaps(std::uint64_t id) override;
    bool read_buffer(std::uint64_t id, std::vector<std::uint8_t>& out) override;
    [[nodiscard]] bool can_read_buffers() const noexcept override { return true; }
    bool read_surface(std::uint64_t id, std::vector<std::uint8_t>& texels, std::uint32_t& width,
                      std::uint32_t& height) override;
    void destroy_texture(std::uint64_t id) override;

    void create_surface(std::uint64_t id, std::uint32_t width, std::uint32_t height,
                        std::uint32_t fmt, std::uint32_t usage,
                        std::uint64_t parent_tex, std::uint32_t face, std::uint32_t level,
                        std::uint32_t samples = 1U) override;
    [[nodiscard]] bool supports_multisample(std::uint32_t fmt, std::uint32_t samples) override;
    void stretch_rect(std::uint64_t src, const wse::recomp::D3d9Rect* src_rect, std::uint64_t dst,
                      const wse::recomp::D3d9Rect* dst_rect) override;
    void destroy_surface(std::uint64_t id) override;

    void create_vertex_decl(std::uint64_t id,
                            std::span<const wse::recomp::D3d9VertexElement> elems) override;
    void destroy_vertex_decl(std::uint64_t id) override;

    void create_shader(std::uint64_t id, bool is_pixel,
                       std::span<const std::uint8_t> bytecode) override;
    void destroy_shader(std::uint64_t id) override;

    void clear(const wse::recomp::D3d9DrawState& state, std::uint32_t flags, std::uint32_t argb,
               float z, std::uint32_t stencil,
               std::span<const wse::recomp::D3d9Rect> rects) override;
    void draw_indexed(const wse::recomp::D3d9DrawState& state, std::uint32_t prim_type,
                      std::int32_t base_vertex, std::uint32_t min_v, std::uint32_t num_v,
                      std::uint32_t start_index, std::uint32_t prim_count) override;
    void draw_primitive(const wse::recomp::D3d9DrawState& state, std::uint32_t prim_type,
                        std::uint32_t start_vertex, std::uint32_t prim_count) override;
    bool present(std::vector<std::uint8_t>* out_rgba8 = nullptr,
                 std::uint32_t* out_width = nullptr,
                 std::uint32_t* out_height = nullptr) override;

    // Thread-safe Android ANativeWindow* attachment (pass nullptr on surfaceDestroyed).
    // Safe no-op on non-Android platforms.
    void set_native_window(void* native_window) noexcept;
    // Updates the thermal status reported in `FrameTimings::thermal` (default ThermalStatus::None).
    void set_thermal_status(ThermalStatus status) noexcept;
    // P14.2 live in-game quick-settings drawer update (thread-safe, applies on next frame).
    void set_graphics_options(float sharpness, bool fxaa, float target_fps) noexcept;
    // P14.4 per-frame CPU/GPU/thermal telemetry snapshot.
    struct FrameTimings {
        double frame_ms = 0.0;
        double cpu_ms = 0.0;
        double gpu_ms = -1.0;  // <0 when VkQueryPool timestamps are unavailable
        ThermalStatus thermal = ThermalStatus::None;
        // Where `present()`'s own time goes, averaged over the last FPS window (~0.5 s). The frame
        // time is about `cpu_ms + present_ms`.
        double present_ms = 0.0;     // wall time inside present()
        double fence_wait_ms = 0.0;  // of which: waiting for the previous frame's GPU work
        // CPU-copy presentation only (<0 on other paths): per window write, wherever it ran.
        double window_lock_ms = -1.0;  // ANativeWindow_lock (waiting for a free window buffer)
        double window_copy_ms = -1.0;  // invalidating the readback and copying it into the window
        double window_post_ms = -1.0;  // ANativeWindow_unlockAndPost
        double shown_fps = -1.0;       // frames written to the window per second
        bool present_thread = false;   // the window copy runs on the presenter thread
        // GPU time per frame from fence completion, averaged over the frames whose fence the game
        // thread had to wait for (<0: none, or System Vulkan, whose queue also waits for vsync).
        // Custom drivers' timestamp queries can read far too low (PanVK: 0.3 ms for a full-screen
        // frame); this is what the frame actually cost the GPU when the GPU is the limit.
        double gpu_busy_ms = -1.0;
        std::uint32_t output_width = 0U;   // the size shown in the window (CPU copy: render size)
        std::uint32_t output_height = 0U;
        // CPU time the presenting thread itself used between two presents (<0: not measured on
        // this platform). `cpu_ms` minus this is the time it waited (on the game's other
        // threads, a lock, the loader).
        double thread_cpu_ms = -1.0;
        // Per-frame (most recent present) durations, not window-averaged, for stutter spike reports.
        double last_present_ms = 0.0;
        double last_fence_wait_ms = 0.0;
    };
    [[nodiscard]] FrameTimings last_frame_timings() const noexcept;
    struct DrawStats {
        std::uint64_t draws = 0;
        std::uint64_t merged_draws = 0;
        std::uint64_t triangles = 0;
        std::uint64_t skinned_draws = 0;
        std::uint64_t skinned_triangles = 0;
        std::uint64_t pipeline_binds = 0;
        std::uint64_t vb_binds = 0;
        std::uint64_t ubo_uploads_vs = 0;
        std::uint64_t ubo_uploads_ps = 0;
        std::uint64_t ubo_reused_vs = 0;
        std::uint64_t ubo_reused_ps = 0;
        std::uint64_t ubo_bytes_vs = 0;   // vertex constant bytes uploaded
        std::uint64_t state_binds_skipped = 0;
        std::uint64_t render_passes = 0;  // game render passes begun (each loads and stores its targets)
        std::uint64_t draw_ns = 0;  // wall time inside draw_indexed / draw_primitive, waiting for the lock included
        std::uint64_t mip_gens = 0;       // generate_mipmaps executions (vkCmdBlitImage mip chains)
        double mip_gen_gpu_ms = 0.0;      // cumulative GPU ms of mipgen passes (from timestamps when supported)
    };
    [[nodiscard]] DrawStats draw_stats() const noexcept;
    // What the device holds in memory (on a phone, GPU memory is system RAM), for the report's
    // `mem:` line (`docs/PERF_AND_MEMORY_PLAN.md` M1).
    struct MemoryStats {
        std::uint64_t vk_reserved = 0;      // VkDeviceMemory blocks allocated
        std::uint64_t vk_in_use = 0;        // of which handed out
        std::uint64_t vk_images = 0;        // in use by images (textures, targets)
        std::uint64_t vk_host_visible = 0;  // host-visible blocks (rings, readbacks, staging)
        std::uint64_t buffer_shadow = 0;    // CPU copies of vertex/index buffers (`BufferObj::shadow`)
        std::uint64_t staging = 0;          // staging rings, all frame slots
        std::uint64_t textures_live = 0;    // texture objects alive (created and not destroyed)
        std::uint64_t pos_streams = 0;      // packed position streams of skinned vertex buffers
        std::uint64_t pos_stream_buffers = 0;
        std::uint64_t sampler_pools = 0;    // descriptor pools of sampler sets (256 sets each)
    };
    [[nodiscard]] MemoryStats memory_stats() const noexcept;
    // "gpu passes: frames=N screen 12.10+0.20ms x3.0 rt1024x1024 1.80+0.30ms x1.0 ...": GPU
    // work+gap ms and passes per frame for each kind of render target since the last call (empty
    // without timestamp queries).
    [[nodiscard]] std::string take_gpu_pass_summary();
    // "gpu frame: start 0.10 | rt1024x1024 1.80+0.30 d12 | resolve1024x1024 0.40+0.00 d0 | ...":
    // the last measured frame's passes in order, with work+gap ms and draws each (empty when none
    // was measured since the last call).
    [[nodiscard]] std::string take_gpu_frame_passes();
    // With `VulkanD3d9Config::draw_census`: "draw census: ..." and one "census: ..." line per kind
    // of draw (most covered pixels first) since the last call; empty otherwise.
    [[nodiscard]] std::string take_draw_census();
    // Persists VkPipelineCache to `config.pipeline_cache_path` (safe to call before process exit).
    void flush_pipeline_cache() noexcept;
    [[nodiscard]] std::string active_presentation_path() const;

    // Diagnostics for tests and reports.
    [[nodiscard]] std::size_t compiled_shader_count() const noexcept;
    // Time spent turning game textures into GPU images (decoding `.dds` to RGBA8 where the GPU
    // has no BC support, and staging the upload), for the load-time breakdown in reports.
    struct TextureTimings {
        double seconds = 0.0;
        std::uint64_t textures = 0;
        std::uint64_t bytes = 0;  // uploaded
        std::uint64_t etc2_textures = 0;
        std::uint64_t etc2_cached = 0;
        double etc2_transcode_ms = 0.0;
        std::uint64_t etc2_cache_read_failures = 0;
        std::uint64_t etc2_cache_write_failures = 0;
        std::uint64_t rgba8_fallbacks = 0;
        std::uint64_t level_rgba8_fallbacks = 0;
    };
    [[nodiscard]] TextureTimings texture_timings() const;
    [[nodiscard]] std::size_t failed_shader_count() const noexcept;
    [[nodiscard]] std::size_t cached_pipeline_count() const noexcept;
    [[nodiscard]] std::size_t cached_sampler_count() const noexcept;
    [[nodiscard]] std::size_t cached_descriptor_set_count() const noexcept;
    [[nodiscard]] const std::string& last_error() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wse::platform
