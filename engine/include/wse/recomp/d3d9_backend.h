// Phase 5 R5a step 4 (`docs/RECOMP_PLAN.md` "R5 — Graphics"): D3D9-shaped rendering backend
// interface, shared D3D9 state/effect/stateblock logic, and capture replayer.
//
// Header-only and STL-only: `<vulkan/vulkan.h>` stays isolated inside `platform/vulkan/`
// (`d3d9_vulkan.{h,cpp}`) so portable engine headers and host tests incur zero Vulkan header
// dependencies. Both `shim::D3d9` (live recompiled game) and `tools/r5_replay_vulkan.cpp`
// (offline capture comparison against `r5_replay_d3d9.cpp`) drive the same `D3d9Backend` seam.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "wse/recomp/d3d9_capture.h"
#include "wse/recomp/d3d9_shader.h"
#include "wse/recomp/fx_effect.h"
#include "wse/recomp/screen.h"

namespace wse::recomp {

// D3DVERTEXELEMENT9 (8 bytes).
struct D3d9VertexElement {
    std::uint16_t stream = 0;
    std::uint16_t offset = 0;
    std::uint8_t type = 0;
    std::uint8_t method = 0;
    std::uint8_t usage = 0;
    std::uint8_t usage_index = 0;
};

// Bytes of a D3DDECLTYPE; 0 for UNUSED or an unknown type.
[[nodiscard]] inline std::uint32_t decl_type_bytes(std::uint8_t type) noexcept {
    switch (type) {
    case 0: case 4: case 5: case 6: case 8: case 9: case 11: case 13: case 14: case 15: return 4U;
    case 1: case 7: case 10: case 12: case 16: return 8U;
    case 2: return 12U;
    case 3: return 16U;
    default: return 0U;
    }
}

// The position stream of a skinned vertex layout. A Mali GPU shades vertices in two phases:
// position first, for every vertex, then the other outputs for the vertices of triangles that
// survive culling. With one interleaved stream (World of Vasnar: 92 bytes per skinned vertex) the
// position phase fetches the whole vertex. The backend adds a copy of stream 0 that packs only
// POSITION, BLENDWEIGHT and BLENDINDICES; the position phase reads those from it, and everything
// else still comes from the original buffer.
struct PositionStreamLayout {
    static constexpr std::uint32_t kMaxRuns = 4U;
    struct Run {
        std::uint32_t src = 0;  // offset in the original vertex
        std::uint32_t len = 0;
        std::uint32_t dst = 0;  // offset in the packed vertex
    };
    std::uint32_t src_stride = 0;
    std::uint32_t stride = 0;  // bytes per packed vertex, a multiple of 4
    std::uint32_t runs = 0;
    std::array<Run, kMaxRuns> run{};

    [[nodiscard]] static bool packs(std::uint8_t usage) noexcept { return usage <= 2U; }  // POSITION, BLENDWEIGHT, BLENDINDICES
    // The packed offset of the byte at `src_offset` of the original vertex (in a run).
    [[nodiscard]] std::uint32_t packed_offset(std::uint32_t src_offset) const noexcept {
        for (std::uint32_t i = 0; i < runs; ++i) {
            if (src_offset >= run[i].src && src_offset < run[i].src + run[i].len) return run[i].dst + (src_offset - run[i].src);
        }
        return 0U;
    }
};

// False when the layout has no skinning inputs on stream 0, nothing else there to leave out, an
// element of unknown size, or an element past `src_stride`.
[[nodiscard]] inline bool position_stream_layout(std::span<const D3d9VertexElement> elems, std::uint32_t src_stride,
                                                 PositionStreamLayout& out) {
    out = PositionStreamLayout{};
    if (src_stride == 0U) return false;
    std::array<std::pair<std::uint32_t, std::uint32_t>, PositionStreamLayout::kMaxRuns> packed{};  // offset, end
    std::uint32_t n = 0;
    bool skinned = false;
    bool other = false;
    for (const D3d9VertexElement& e : elems) {
        if (e.stream == 0xFFU || e.stream == 0xFFFFU) break;  // D3DDECL_END
        if (e.stream == 14U) return false;  // the backend binds the packed stream there
        if (e.stream != 0U) continue;
        const std::uint32_t bytes = decl_type_bytes(e.type);
        if (bytes == 0U || e.method != 0U || std::uint32_t{e.offset} + bytes > src_stride) return false;
        if (!PositionStreamLayout::packs(e.usage)) {
            other = true;
            continue;
        }
        if (e.usage != 0U) skinned = true;
        if (n == packed.size()) return false;
        packed[n++] = {e.offset, std::uint32_t{e.offset} + bytes};
    }
    if (!skinned || !other) return false;
    std::sort(packed.begin(), packed.begin() + n);
    std::uint32_t dst = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        if (out.runs != 0U) {
            PositionStreamLayout::Run& last = out.run[out.runs - 1U];
            if (packed[i].first <= last.src + last.len) {  // overlapping or adjacent: one run
                const std::uint32_t end = std::max(last.src + last.len, packed[i].second);
                dst += end - (last.src + last.len);
                last.len = end - last.src;
                continue;
            }
        }
        dst = (dst + 3U) & ~3U;
        out.run[out.runs++] = {packed[i].first, packed[i].second - packed[i].first, dst};
        dst += packed[i].second - packed[i].first;
    }
    out.src_stride = src_stride;
    out.stride = (dst + 3U) & ~3U;
    return out.stride < src_stride;
}

// One copy into the position stream: `size` bytes from `src` in the packed bytes to `dst` in it.
struct PositionStreamCopy {
    std::size_t src = 0;
    std::size_t dst = 0;
    std::size_t size = 0;
};

// The game wrote `bytes` at byte `off` of a buffer whose position stream holds `verts` vertices:
// fills `packed` with the packed bytes of the vertices the write touches and `copies` with where
// they go. A vertex the write covers whole is copied whole; one it covers in part gets only the
// packed bytes inside the write, so the rest of it keeps what it had.
inline void position_stream_write(const PositionStreamLayout& lay, std::size_t verts, std::size_t off,
                                  std::span<const std::uint8_t> bytes, std::vector<std::uint8_t>& packed,
                                  std::vector<PositionStreamCopy>& copies) {
    packed.clear();
    copies.clear();
    const std::size_t S = lay.src_stride;
    const std::size_t P = lay.stride;
    if (S == 0U || P == 0U || bytes.empty()) return;
    const std::size_t end = off + bytes.size();
    const std::size_t v0 = off / S;
    const std::size_t v1 = std::min(verts, (end + S - 1U) / S);
    if (v0 >= v1) return;
    packed.assign((v1 - v0) * P, 0U);  // packed vertex v at (v - v0) * P
    auto add = [&](std::size_t dst, std::size_t n) {
        if (!copies.empty() && copies.back().dst + copies.back().size == dst) {
            copies.back().size += n;
        } else {
            copies.push_back({dst - v0 * P, dst, n});
        }
    };
    for (std::size_t v = v0; v < v1; ++v) {
        const bool whole = v * S >= off && (v + 1U) * S <= end;
        for (std::uint32_t r = 0; r < lay.runs; ++r) {
            const std::size_t src_lo = v * S + lay.run[r].src;
            const std::size_t lo = std::max(src_lo, off);
            const std::size_t hi = std::min(src_lo + lay.run[r].len, end);
            if (lo >= hi) continue;
            const std::size_t dst = v * P + lay.run[r].dst + (lo - src_lo);
            std::memcpy(packed.data() + (dst - v0 * P), bytes.data() + (lo - off), hi - lo);
            if (!whole) add(dst, hi - lo);
        }
        if (whole) add(v * P, P);
    }
}

struct D3d9SamplerState {
    std::uint32_t address_u = 1;       // D3DTADDRESS_WRAP
    std::uint32_t address_v = 1;       // D3DTADDRESS_WRAP
    std::uint32_t address_w = 1;       // D3DTADDRESS_WRAP
    std::uint32_t border_color = 0;    // ARGB
    std::uint32_t mag_filter = 1;      // D3DTEXF_POINT
    std::uint32_t min_filter = 1;      // D3DTEXF_POINT
    std::uint32_t mip_filter = 0;      // D3DTEXF_NONE
    float lod_bias = 0.0F;
    std::uint32_t max_mip_level = 0;
    std::uint32_t max_anisotropy = 1;
    std::uint32_t srgb_texture = 0;

    bool set(std::uint32_t type, std::uint32_t value) noexcept {
        auto assign = [](std::uint32_t& dst, std::uint32_t v) noexcept -> bool {
            if (dst == v) return false;
            dst = v;
            return true;
        };
        switch (type) {
        case 1: return assign(address_u, value);
        case 2: return assign(address_v, value);
        case 3: return assign(address_w, value);
        case 4: return assign(border_color, value);
        case 5: return assign(mag_filter, value);
        case 6: return assign(min_filter, value);
        case 7: return assign(mip_filter, value);
        case 8: {
            std::uint32_t cur = 0;
            std::memcpy(&cur, &lod_bias, 4);
            if (cur == value) return false;
            std::memcpy(&lod_bias, &value, 4);
            return true;
        }
        case 9: return assign(max_mip_level, value);
        case 10: return assign(max_anisotropy, value);
        case 11: return assign(srgb_texture, value);
        default: return false;
        }
    }
};

struct D3d9StageConstants {
    std::array<float, 1024> c{};        // 256 vec4 float registers
    std::array<std::int32_t, 64> i{};   // 16 ivec4 int registers
    std::array<std::int32_t, 64> b{};   // 16 ivec4 bool registers (stored in lane .x)
};

struct D3d9StreamBinding {
    std::uint64_t buffer = 0;
    std::uint32_t offset = 0;
    std::uint32_t stride = 0;
    std::uint32_t freq = 1;  // D3DSTREAMSOURCE_* flags | divider
};

struct D3d9Viewport {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    float min_z = 0.0F;
    float max_z = 1.0F;
};

struct D3d9Rect {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
};

// `D3d9DrawState::depth_stencil` when the game set no depth-stencil surface
// (`SetDepthStencilSurface(NULL)`); 0 means the device's automatic one.
inline constexpr std::uint64_t kNoDepthStencil = ~0ULL;

struct D3d9DrawState {
    std::uint64_t vs = 0;
    std::uint64_t ps = 0;
    std::uint64_t decl = 0;
    std::uint64_t indices = 0;
    std::uint64_t render_target = 0;  // 0 = backbuffer
    std::uint64_t depth_stencil = 0;  // 0 = default auto depth-stencil
    D3d9Viewport viewport{};
    D3d9Rect scissor{};
    std::array<D3d9StreamBinding, 16> streams{};
    std::array<std::uint64_t, 16> textures{};
    std::array<D3d9SamplerState, 16> samplers{};
    std::array<std::uint32_t, 256> rs{};
    D3d9StageConstants vs_const{};
    D3d9StageConstants ps_const{};
    // Monotonic generation counters bumped by tracked callers (`shim::D3d9` / `D3d9EffectInstance`)
    // so the Vulkan backend can skip unchanged UBO/sampler/pipeline comparisons without memcmp.
    // Zero means "untracked" (e.g. direct tests / capture replayer), falling back to full compare.
    std::uint64_t vs_const_gen = 0;
    std::uint64_t ps_const_gen = 0;
    std::uint64_t sampler_gen = 0;
    std::uint64_t pipeline_gen = 0;
    std::uint16_t stream_mask = 0;  // bit s set iff streams[s].buffer != 0 (valid when pipeline_gen != 0)
    // During a DrawPrimitiveUP of a strip of two triangles: its four vertices (stream 0), so the
    // backend can tell a quad that covers the whole target. Null for every other draw.
    const std::uint8_t* quad_vertices = nullptr;

    D3d9DrawState() { reset_defaults(); }

    void reset_defaults() noexcept {
        vs = ps = decl = indices = 0;
        render_target = depth_stencil = 0;
        streams = {};
        textures = {};
        for (D3d9SamplerState& s : samplers) s = D3d9SamplerState{};
        rs.fill(0);
        // Official Direct3D 9 default render state values.
        rs[7] = 1;    // D3DRS_ZENABLE = TRUE
        rs[8] = 3;    // D3DRS_FILLMODE = D3DFILL_SOLID
        rs[9] = 2;    // D3DRS_SHADEMODE = D3DSHADE_GOURAUD
        rs[14] = 1;   // D3DRS_ZWRITEENABLE = TRUE
        rs[15] = 0;   // D3DRS_ALPHATESTENABLE = FALSE
        rs[19] = 2;   // D3DRS_SRCBLEND = D3DBLEND_ONE
        rs[20] = 1;   // D3DRS_DESTBLEND = D3DBLEND_ZERO
        rs[22] = 3;   // D3DRS_CULLMODE = D3DCULL_CCW
        rs[23] = 4;   // D3DRS_ZFUNC = D3DCMP_LESSEQUAL
        rs[24] = 0;   // D3DRS_ALPHAREF = 0
        rs[25] = 8;   // D3DRS_ALPHAFUNC = D3DCMP_ALWAYS
        rs[27] = 0;   // D3DRS_ALPHABLENDENABLE = FALSE
        rs[168] = 0xF;  // D3DRS_COLORWRITEENABLE = RGBA
        rs[171] = 1;  // D3DRS_BLENDOP = D3DBLENDOP_ADD
        rs[174] = 0;  // D3DRS_SCISSORTESTENABLE = FALSE
        rs[175] = 0;  // D3DRS_SLOPESCALEDEPTHBIAS = 0.0f
        rs[195] = 0;  // D3DRS_DEPTHBIAS = 0.0f
        rs[206] = 0;  // D3DRS_SEPARATEALPHABLENDENABLE = FALSE
        rs[207] = 2;  // D3DRS_SRCBLENDALPHA = D3DBLEND_ONE
        rs[208] = 1;  // D3DRS_DESTBLENDALPHA = D3DBLEND_ZERO
        rs[209] = 1;  // D3DRS_BLENDOPALPHA = D3DBLENDOP_ADD
        vs_const = {};
        ps_const = {};
        vs_const_gen = ps_const_gen = sampler_gen = pipeline_gen = 0;
        stream_mask = 0;
        quad_vertices = nullptr;
    }
};

// Driver capability report written on Vulkan device init (`docs/RECOMP_PLAN.md` R5a step 5).
struct D3d9DriverReport {
    bool ok = false;
    bool is_mock = false;
    std::string driver_mode;
    std::string device_name;
    std::string api_version;
    std::string driver_version;
    std::string presentation_path;
    std::uint32_t vendor_id = 0;
    std::uint32_t device_id = 0;
    std::uint32_t max_image_dimension_2d = 0;
    std::uint32_t max_bound_descriptor_sets = 0;
    std::uint32_t max_per_stage_samplers = 0;
    std::uint32_t max_vertex_output_components = 0;
    bool texture_compression_bc = false;
    bool texture_compression_etc2 = false;
    bool bgra_vertex_format = false;
    bool ubyte4_vertex_format = true;   // R8G8B8A8_USCALED vertex fetch (else UNORM rescaled in the shader)
    bool short_vertex_format = true;    // R16G16(B16A16)_SSCALED vertex fetch (else SNORM rescaled)
    bool pipeline_cache_active = false;
    std::string render_summary;
    std::vector<std::string> missing_features;
    std::string error;

    [[nodiscard]] std::string format_summary() const {
        std::string s = "Vulkan D3D9: " + device_name + " (" + driver_mode + ", API " + api_version +
                        ", driver " + driver_version + ", " + presentation_path + ")";
        s += "\n  limits: max2D=" + std::to_string(max_image_dimension_2d) +
             " sets=" + std::to_string(max_bound_descriptor_sets) +
             " samplers/stage=" + std::to_string(max_per_stage_samplers) +
             " vs_out_comp=" + std::to_string(max_vertex_output_components);
        s += std::string("\n  features: BC=") + (texture_compression_bc ? "yes" : "no(RGBA8)") +
             " ETC2=" + (texture_compression_etc2 ? "yes" : "no") +
             " bgra_vtx=" + (bgra_vertex_format ? "yes" : "no(swizzle)") +
             " pipeline_cache=" + (pipeline_cache_active ? "yes" : "no");
        if (!render_summary.empty()) {
            s += "\n  render: " + render_summary;
        }
        if (!missing_features.empty()) {
            s += "\n  missing/fallbacks:";
            for (const std::string& m : missing_features) s += " [" + m + "]";
        }
        return s;
    }
};

// Abstract rendering backend implemented by `platform/vulkan/d3d9_vulkan.cpp`.
class D3d9Backend {
public:
    virtual ~D3d9Backend() = default;

    virtual bool init(std::uint32_t width, std::uint32_t height, std::uint32_t color_fmt,
                      std::uint32_t depth_fmt, std::string* error_out = nullptr) = 0;
    virtual bool reset(std::uint32_t width, std::uint32_t height, std::uint32_t color_fmt,
                       std::uint32_t depth_fmt, std::string* error_out = nullptr) = 0;
    [[nodiscard]] virtual const D3d9DriverReport& report() const noexcept = 0;

    virtual void create_buffer(std::uint64_t id, bool is_index, std::uint32_t size,
                               bool dynamic, std::uint32_t fmt) = 0;
    // The bytes the game wrote under one Lock/Unlock: `offset` and `bytes` cover the locked range
    // (or, for a capture replay, the bytes that changed in it); `lock_flags` are the Lock's
    // D3DLOCK_* flags (DISCARD 0x2000, NOOVERWRITE 0x1000), which say whether queued draws may
    // still read the buffer's old contents.
    virtual void update_buffer(std::uint64_t id, std::uint32_t offset,
                               std::span<const std::uint8_t> bytes, std::uint32_t lock_flags) = 0;
    // Optional direct-map Lock/Unlock for dynamic buffers: returns a pointer into GPU-visible
    // memory at `offset` (or nullptr to fall back to the shim's CPU buffer + `update_buffer`).
    // When non-null is returned, `unlock_buffer` is called on Unlock instead of `update_buffer`.
    virtual void* lock_buffer(std::uint64_t id, std::uint32_t offset, std::uint32_t size,
                              std::uint32_t lock_flags) {
        (void)id;
        (void)offset;
        (void)size;
        (void)lock_flags;
        return nullptr;
    }
    virtual void unlock_buffer(std::uint64_t id, std::uint32_t offset, std::uint32_t size,
                               std::uint32_t lock_flags) {
        (void)id;
        (void)offset;
        (void)size;
        (void)lock_flags;
    }
    // Every byte of static buffer `id` as the GPU will draw it (waits for the GPU when only the
    // GPU has them). Lets the shim free its copy of a buffer the game no longer locks and refill
    // it when the game locks it again. False when the backend cannot (the default).
    virtual bool read_buffer(std::uint64_t id, std::vector<std::uint8_t>& out) {
        (void)id;
        (void)out;
        return false;
    }
    [[nodiscard]] virtual bool can_read_buffers() const noexcept { return false; }
    virtual void destroy_buffer(std::uint64_t id) = 0;

    // kind: 0 = 2D texture, 1 = Cube texture, 2 = Volume texture.
    virtual void create_texture(std::uint64_t id, int kind, std::uint32_t width, std::uint32_t height,
                                std::uint32_t depth, std::uint32_t levels, std::uint32_t fmt,
                                std::uint32_t usage) = 0;
    virtual void upload_texture_level(std::uint64_t id, std::uint32_t face, std::uint32_t level,
                                      std::span<const std::uint8_t> bytes, std::uint32_t row_pitch) = 0;
    virtual void upload_texture_dds(std::uint64_t id, std::span<const std::uint8_t> dds_bytes) = 0;
    // Generates mip levels 1..(levels-1) from level 0 (`GenerateMipSubLevels`, `D3DXFilterTexture`,
    // `D3DUSAGE_AUTOGENMIPMAP`).
    virtual void generate_mipmaps(std::uint64_t id) { (void)id; }
    virtual void destroy_texture(std::uint64_t id) = 0;

    // `samples` > 1: a multisampled standalone render target or depth-stencil surface (MSAA).
    virtual void create_surface(std::uint64_t id, std::uint32_t width, std::uint32_t height,
                                std::uint32_t fmt, std::uint32_t usage,
                                std::uint64_t parent_tex, std::uint32_t face, std::uint32_t level,
                                std::uint32_t samples = 1U) = 0;
    virtual void destroy_surface(std::uint64_t id) = 0;
    // GetRenderTargetData: the texels of render-target surface `id` (a standalone target, or one
    // level/face of a render-target texture) as the D3D9 format lays them out in memory
    // (A8R8G8B8/X8R8G8B8: B G R A bytes; A16B16G16R16F: R G B A halves), rows packed. Waits for
    // the GPU. False when the backend cannot (the default) or the surface was never drawn.
    virtual bool read_surface(std::uint64_t id, std::vector<std::uint8_t>& texels, std::uint32_t& width,
                              std::uint32_t& height) {
        (void)id;
        (void)texels;
        (void)width;
        (void)height;
        return false;
    }
    // CheckDeviceMultiSampleType: whether render targets (or depth-stencil surfaces) of D3D9
    // format `fmt` can have `samples` samples. False by default: no multisampling.
    [[nodiscard]] virtual bool supports_multisample(std::uint32_t fmt, std::uint32_t samples) {
        (void)fmt;
        (void)samples;
        return false;
    }
    // StretchRect from multisampled render target `src` into single-sample surface `dst` of the
    // same format: resolves the samples (WSE2 draws its scene into a multisampled target with MSAA
    // on, then resolves it into the texture its post effects read). A null rectangle is the whole
    // surface. Does nothing by default.
    virtual void stretch_rect(std::uint64_t src, const D3d9Rect* src_rect, std::uint64_t dst, const D3d9Rect* dst_rect) {
        (void)src;
        (void)src_rect;
        (void)dst;
        (void)dst_rect;
    }

    virtual void create_vertex_decl(std::uint64_t id, std::span<const D3d9VertexElement> elems) = 0;
    virtual void destroy_vertex_decl(std::uint64_t id) = 0;

    virtual void create_shader(std::uint64_t id, bool is_pixel, std::span<const std::uint8_t> bytecode) = 0;
    virtual void destroy_shader(std::uint64_t id) = 0;

    virtual void clear(const D3d9DrawState& state, std::uint32_t flags, std::uint32_t argb,
                       float z, std::uint32_t stencil, std::span<const D3d9Rect> rects) = 0;
    virtual void draw_indexed(const D3d9DrawState& state, std::uint32_t prim_type,
                              std::int32_t base_vertex, std::uint32_t min_v, std::uint32_t num_v,
                              std::uint32_t start_index, std::uint32_t prim_count) = 0;
    virtual void draw_primitive(const D3d9DrawState& state, std::uint32_t prim_type,
                                std::uint32_t start_vertex, std::uint32_t prim_count) = 0;
    virtual bool present(std::vector<std::uint8_t>* out_rgba8 = nullptr,
                         std::uint32_t* out_width = nullptr,
                         std::uint32_t* out_height = nullptr) = 0;
};

// --- Shared fx_2_0 effect -> D3D9 shader constants & samplers binder -------------------------

namespace d3d9_fx_detail {

inline void pack_ctab_entry(const d3d9sh::CtabEntry& e,
                            std::span<const std::uint8_t> val,
                            std::uint32_t src_rows,
                            std::uint32_t src_cols,
                            std::uint32_t src_type,
                            D3d9StageConstants& dst,
                            std::uint32_t el_begin = 0U,
                            std::uint32_t el_end = ~0U) {
    if (e.reg_count == 0 || val.empty()) return;
    auto read_word = [&](std::size_t idx) -> std::uint32_t {
        if (idx * 4U + 4U > val.size()) return 0U;
        std::uint32_t w = 0;
        std::memcpy(&w, val.data() + idx * 4U, 4);
        return w;
    };
    auto word_to_float = [&](std::uint32_t w, std::uint32_t ty) -> float {
        if (ty == 1U) return w != 0U ? 1.0F : 0.0F;
        if (ty == 2U) return static_cast<float>(static_cast<std::int32_t>(w));
        float f = 0.0F;
        std::memcpy(&f, &w, 4);
        return f;
    };
    const std::uint32_t val_ty = src_type != 0 ? src_type : e.type;
    const std::uint32_t elems = std::max<std::uint32_t>(1U, e.elements);

    if (e.reg_set == 0U) {  // bool registers b#
        const std::uint32_t n = std::min<std::uint32_t>(elems, e.reg_count);
        for (std::uint32_t k = 0; k < n && static_cast<std::uint32_t>(e.reg_index) + k < 16U; ++k) {
            dst.b[(static_cast<std::size_t>(e.reg_index) + k) * 4U] = read_word(k) != 0U ? 1 : 0;
        }
        return;
    }
    if (e.reg_set == 1U) {  // int4 registers i#
        const std::uint32_t comps = std::max<std::uint32_t>(1U, std::min<std::uint32_t>(4U, e.cols > 0 ? e.cols : 1U));
        const std::uint32_t n = std::min<std::uint32_t>(elems, e.reg_count);
        for (std::uint32_t k = 0; k < n && static_cast<std::uint32_t>(e.reg_index) + k < 16U; ++k) {
            const std::size_t rbase = (static_cast<std::size_t>(e.reg_index) + k) * 4U;
            dst.i[rbase] = dst.i[rbase + 1] = dst.i[rbase + 2] = dst.i[rbase + 3] = 0;
            // A scalar int in an i# register is a loop count: native D3DX9 writes {count, 0, 1, 0}, so
            // `loop aL, i#` steps by 1 (checked against d3dx9_43.dll on Windows).
            if (comps == 1U) dst.i[rbase + 2] = 1;
            for (std::uint32_t c = 0; c < comps; ++c) {
                dst.i[rbase + c] = static_cast<std::int32_t>(read_word(static_cast<std::size_t>(k) * comps + c));
            }
        }
        return;
    }
    if (e.reg_set != 2U) return;  // float4 registers c#

    if (e.cls == 2U || e.cls == 3U) {  // matrix_rows (2) or matrix_columns (3)
        const std::uint32_t rows = std::clamp<std::uint32_t>(src_rows != 0 ? src_rows : e.rows, 1U, 4U);
        const std::uint32_t cols = std::clamp<std::uint32_t>(src_cols != 0 ? src_cols : e.cols, 1U, 4U);
        const bool col_major = (e.cls == 3U);
        const std::uint32_t regs_per_elem = col_major ? std::clamp<std::uint32_t>(e.cols, 1U, 4U)
                                                      : std::clamp<std::uint32_t>(e.rows, 1U, 4U);
        const std::uint32_t first_el = std::min(el_begin, elems);
        const std::uint32_t last_el = std::min(el_end, elems);
        if (first_el >= last_el) return;

        // Fast float 4x4 matrix path (covers world/view/proj/bone palette arrays).
        if (val_ty == 3U && rows == 4U && cols == 4U && (regs_per_elem == 4U || (col_major && regs_per_elem == 3U))) {
            const std::uint32_t full_els_by_reg = e.reg_count / regs_per_elem;
            const std::uint32_t full_els_by_dst =
                static_cast<std::uint32_t>(e.reg_index) < 256U ? (256U - static_cast<std::uint32_t>(e.reg_index)) / regs_per_elem : 0U;
            const std::uint32_t full_els_by_val = static_cast<std::uint32_t>(val.size() / 64U);
            const std::uint32_t fast_end = std::min({last_el, full_els_by_reg, full_els_by_dst, full_els_by_val});
            const std::uint8_t* base_src = val.data();
            for (std::uint32_t el = first_el; el < fast_end; ++el) {
                const std::size_t rbase = static_cast<std::size_t>(e.reg_index) + static_cast<std::size_t>(el) * regs_per_elem;
                float* out = &dst.c[rbase * 4U];
                if (!col_major) {
                    std::memcpy(out, base_src + static_cast<std::size_t>(el) * 64U, 64U);
                } else {
                    float m[16];
                    std::memcpy(m, base_src + static_cast<std::size_t>(el) * 64U, 64U);
                    out[0] = m[0]; out[1] = m[4]; out[2] = m[8];  out[3] = m[12];
                    out[4] = m[1]; out[5] = m[5]; out[6] = m[9];  out[7] = m[13];
                    out[8] = m[2]; out[9] = m[6]; out[10] = m[10]; out[11] = m[14];
                    if (regs_per_elem == 4U) {
                        out[12] = m[3]; out[13] = m[7]; out[14] = m[11]; out[15] = m[15];
                    }
                }
            }
            if (fast_end >= last_el) return;
            // Fall through for any remaining partial/tail element starting at `max(first_el, fast_end)`.
            el_begin = std::max(first_el, fast_end);
        }

        const std::size_t words_per_elem = static_cast<std::size_t>(rows) * cols;
        const std::uint32_t start_el = std::min(el_begin, last_el);
        std::uint32_t reg_written = start_el * regs_per_elem;
        for (std::uint32_t el = start_el; el < last_el && reg_written < e.reg_count; ++el) {
            const std::size_t base_w = static_cast<std::size_t>(el) * words_per_elem;
            for (std::uint32_t v = 0; v < regs_per_elem && reg_written < e.reg_count; ++v, ++reg_written) {
                const std::uint32_t ridx = static_cast<std::uint32_t>(e.reg_index) + reg_written;
                if (ridx >= 256U) return;
                float* out4 = &dst.c[static_cast<std::size_t>(ridx) * 4U];
                out4[0] = out4[1] = out4[2] = out4[3] = 0.0F;
                if (col_major) {
                    // Column `v` of row-major stored value V[r][v].
                    for (std::uint32_t r = 0; r < rows; ++r) {
                        out4[r] = word_to_float(read_word(base_w + static_cast<std::size_t>(r) * cols + v), val_ty);
                    }
                } else {
                    // Row `v` of row-major stored value V[v][c].
                    for (std::uint32_t c = 0; c < cols; ++c) {
                        out4[c] = word_to_float(read_word(base_w + static_cast<std::size_t>(v) * cols + c), val_ty);
                    }
                }
            }
        }
        return;
    }

    // Scalar (cls 0) or vector (cls 1), single or array.
    const std::uint32_t src_w = std::clamp<std::uint32_t>(
        (src_rows != 0 && src_cols != 0) ? (src_rows * src_cols) : std::max<std::uint32_t>(1U, e.cols), 1U, 4U);
    const std::uint32_t n = std::min<std::uint32_t>(elems, e.reg_count);
    const std::uint32_t first_el = std::min(el_begin, n);
    const std::uint32_t last_el = std::min(el_end, n);
    if (first_el >= last_el) return;

    if (val_ty == 3U) {
        const std::uint32_t dst_cap =
            static_cast<std::uint32_t>(e.reg_index) < 256U ? (256U - static_cast<std::uint32_t>(e.reg_index)) : 0U;
        const std::size_t bpe = static_cast<std::size_t>(src_w) * 4U;
        const std::uint32_t val_cap = static_cast<std::uint32_t>(val.size() / bpe);
        const std::uint32_t fast_end = std::min({last_el, dst_cap, val_cap});
        if (src_w == 4U && first_el < fast_end) {
            std::memcpy(&dst.c[(static_cast<std::size_t>(e.reg_index) + first_el) * 4U],
                        val.data() + static_cast<std::size_t>(first_el) * 16U,
                        static_cast<std::size_t>(fast_end - first_el) * 16U);
            if (fast_end >= last_el) return;
        } else if (first_el < fast_end) {
            for (std::uint32_t el = first_el; el < fast_end; ++el) {
                float* out4 = &dst.c[(static_cast<std::size_t>(e.reg_index) + el) * 4U];
                std::memcpy(out4, val.data() + static_cast<std::size_t>(el) * bpe, bpe);
                for (std::uint32_t c = src_w; c < 4U; ++c) out4[c] = 0.0F;
            }
            if (fast_end >= last_el) return;
        }
        el_begin = std::max(first_el, fast_end);
    }

    for (std::uint32_t el = std::min(el_begin, last_el); el < last_el; ++el) {
        const std::uint32_t ridx = static_cast<std::uint32_t>(e.reg_index) + el;
        if (ridx >= 256U) return;
        float* out4 = &dst.c[static_cast<std::size_t>(ridx) * 4U];
        out4[0] = out4[1] = out4[2] = out4[3] = 0.0F;
        for (std::uint32_t c = 0; c < src_w; ++c) {
            out4[c] = word_to_float(read_word(static_cast<std::size_t>(el) * src_w + c), val_ty);
        }
    }
}

}  // namespace d3d9_fx_detail

// Runtime representation of a parsed `fx_2_0` effect: pre-parsed pass shaders (CTAB + PRES),
// sampler-to-texture links, and live parameter values. Used by both `D3d9CaptureReplayer` and
// `shim::D3d9` when a `D3d9Backend` is attached.
// CommitChanges calls that kept a texture the game had set on the device itself (SetTexture, a
// state block) where the effect's own texture parameter, unchanged, names another one: D3DX
// leaves those alone, and re-binding them drew the wrong texture (the report's "effect textures:").
inline std::atomic<std::uint64_t> g_fx_kept_device_textures{0};

struct D3d9EffectInstance {
    struct SamplerBinding {
        std::uint32_t reg_index = 0;
        int param_index = -1;
    };
    struct PassShader {
        std::uint64_t shader_id = 0;
        d3d9sh::Ctab ctab;
        d3d9sh::Preshader preshader;
        // The effect parameter of each `ctab` / `preshader.ctab` entry (-1: none), found once
        // here: `commit` runs for every draw, and finding them by name there cost a string compare
        // per parameter per entry per draw.
        std::vector<int> params;
        std::vector<int> pre_params;
        // Pre-indexed lookups for `commit_changes`: sampler bindings (reg_set==3), parameter ->
        // ctab entry index (-1 if unused in this stage), and whether a parameter feeds the preshader.
        std::vector<SamplerBinding> sampler_entries;
        std::vector<int> param_to_ctab;
        std::vector<std::uint8_t> param_is_pre;
        bool has_dup_param = false;
        std::uint32_t pre_in_floats = 0;
    };
    struct PassCompiled {
        PassShader vs;
        PassShader ps;
    };

    fx::Effect effect;
    std::vector<std::vector<std::uint8_t>> values;
    std::vector<std::uint64_t> textures;
    std::vector<std::uint8_t> texture_dirty;    // set_texture since the last commit, per parameter
    std::vector<fx::ResolvedSampler> samplers;  // indexed by parameter index
    std::vector<std::vector<PassCompiled>> compiled;  // [tech][pass]
    std::uint32_t current_tech = 0;
    std::uint32_t current_pass = 0;
    bool in_pass = false;
    // When each parameter last changed (`set_param_bytes` / `set_matrix_transpose`), plus the
    // compact list of dirty parameters and dirty byte bounds [dirty_lo, dirty_hi) since the last
    // commit: CommitChanges visits only dirty parameters and packs only touched array elements.
    std::vector<std::uint64_t> param_gen;
    std::vector<std::size_t> dirty_lo;
    std::vector<std::size_t> dirty_hi;
    std::vector<int> dirty_list;
    D3d9StageConstants pre_in_{};
    std::uint64_t gen = 1;
    std::uint64_t committed_gen = 0;

    void init(fx::Effect parsed, D3d9Backend& backend, std::uint64_t& next_shader_id) {
        effect = std::move(parsed);
        values.clear();
        textures.clear();
        samplers.clear();
        compiled.clear();
        dirty_list.clear();
        const std::size_t nparams = effect.parameters.size();
        values.reserve(nparams);
        param_gen.assign(nparams, 1);
        dirty_lo.assign(nparams, ~static_cast<std::size_t>(0));
        dirty_hi.assign(nparams, 0);
        dirty_list.reserve(nparams);
        gen = 1;
        committed_gen = 0;
        textures.assign(nparams, 0);
        texture_dirty.assign(nparams, 0U);
        samplers.resize(nparams);
        for (std::uint32_t i = 0; i < nparams; ++i) {
            values.push_back(effect.parameters[i].value);
            if (effect.parameters[i].type.is_sampler()) {
                samplers[i] = fx::resolve_sampler(effect, i);
            }
        }
        // Deduplicate identical shader bytecodes within this effect by pointer/size.
        std::map<std::pair<const std::uint8_t*, std::size_t>, PassShader> cache;
        auto compile_one = [&](std::span<const std::uint8_t> code, bool is_pixel) -> PassShader {
            if (code.empty()) return {};
            const auto key = std::make_pair(code.data(), code.size());
            if (const auto it = cache.find(key); it != cache.end()) return it->second;
            PassShader ps;
            ps.shader_id = ++next_shader_id;
            (void)d3d9sh::parse_ctab(code, ps.ctab);
            (void)d3d9sh::parse_preshader(code, ps.preshader);
            ps.params.reserve(ps.ctab.entries.size());
            ps.param_to_ctab.assign(nparams, -1);
            ps.param_is_pre.assign(nparams, 0U);
            for (std::size_t ei = 0; ei < ps.ctab.entries.size(); ++ei) {
                const d3d9sh::CtabEntry& e = ps.ctab.entries[ei];
                const int pi = find_param(e.name);
                ps.params.push_back(pi);
                if (e.reg_set == 3U) {
                    if (pi >= 0 && e.reg_index < 16U) {
                        ps.sampler_entries.push_back({e.reg_index, pi});
                    }
                } else if (pi >= 0 && static_cast<std::size_t>(pi) < nparams) {
                    if (ps.param_to_ctab[static_cast<std::size_t>(pi)] != -1) {
                        ps.has_dup_param = true;
                    } else {
                        ps.param_to_ctab[static_cast<std::size_t>(pi)] = static_cast<int>(ei);
                    }
                }
            }
            ps.pre_params.reserve(ps.preshader.ctab.entries.size());
            std::uint32_t max_pre_in = 0U;
            for (const d3d9sh::CtabEntry& e : ps.preshader.ctab.entries) {
                const int pi = find_param(e.name);
                ps.pre_params.push_back(pi);
                if (pi >= 0 && static_cast<std::size_t>(pi) < nparams) {
                    ps.param_is_pre[static_cast<std::size_t>(pi)] = 1U;
                }
                if (e.reg_set == 2U) {
                    max_pre_in = std::max<std::uint32_t>(
                        max_pre_in, (static_cast<std::uint32_t>(e.reg_index) + e.reg_count) * 4U);
                }
            }
            for (const d3d9sh::PreshaderInsn& ins : ps.preshader.insns) {
                const std::uint32_t lanes = std::max<std::uint32_t>(4U, ins.op & 0xFFU);
                auto touch_in_op = [&](const d3d9sh::PreshaderOperand& op, bool is_dst) {
                    if (!is_dst && op.reg_type == 2U) {
                        if (op.indexed) {
                            max_pre_in = 1024U;
                        } else if (op.reg_num < 1024U) {
                            max_pre_in = std::max<std::uint32_t>(
                                max_pre_in, std::min<std::uint32_t>(1024U, op.reg_num + lanes));
                        }
                    }
                    if (op.indexed && op.idx_type == 2U && op.idx_num < 1024U) {
                        max_pre_in = std::max<std::uint32_t>(max_pre_in, op.idx_num + 1U);
                    }
                };
                for (std::uint32_t si = 0; si < ins.nsrc && si < 4U; ++si) {
                    touch_in_op(ins.src[si], false);
                }
                touch_in_op(ins.dst, true);
            }
            ps.pre_in_floats = std::min<std::uint32_t>(1024U, max_pre_in);
            backend.create_shader(ps.shader_id, is_pixel, code);
            cache.emplace(key, ps);
            return ps;
        };
        compiled.resize(effect.techniques.size());
        for (std::uint32_t t = 0; t < effect.techniques.size(); ++t) {
            compiled[t].resize(effect.techniques[t].passes.size());
            for (std::uint32_t p = 0; p < effect.techniques[t].passes.size(); ++p) {
                const auto vs_bytes = fx::resolve_pass_shader(effect, t, p, 146U);
                const auto ps_bytes = fx::resolve_pass_shader(effect, t, p, 147U);
                compiled[t][p].vs = compile_one(vs_bytes, false);
                compiled[t][p].ps = compile_one(ps_bytes, true);
            }
        }
    }

    [[nodiscard]] int find_param(std::string_view name) const noexcept {
        for (std::size_t i = 0; i < effect.parameters.size(); ++i) {
            if (effect.parameters[i].type.name == name) return static_cast<int>(i);
        }
        return -1;
    }

    [[nodiscard]] int find_tech(std::string_view name) const noexcept {
        for (std::size_t i = 0; i < effect.techniques.size(); ++i) {
            if (effect.techniques[i].name == name) return static_cast<int>(i);
        }
        return -1;
    }

    void mark_dirty(std::size_t idx, std::size_t lo, std::size_t hi) {
        if (idx >= dirty_lo.size() || lo >= hi) return;
        if (dirty_hi[idx] <= dirty_lo[idx]) {
            dirty_list.push_back(static_cast<int>(idx));
            dirty_lo[idx] = lo;
            dirty_hi[idx] = hi;
        } else {
            if (lo < dirty_lo[idx]) dirty_lo[idx] = lo;
            if (hi > dirty_hi[idx]) dirty_hi[idx] = hi;
        }
    }

    // `offset`: where in the value the bytes go (an array element's handle, `name[i]`).
    void set_param_bytes(int pi, const void* src, std::size_t n, std::size_t offset = 0) {
        if (pi < 0 || static_cast<std::size_t>(pi) >= values.size() || src == nullptr) return;
        const auto idx = static_cast<std::size_t>(pi);
        std::vector<std::uint8_t>& v = values[idx];
        if (offset >= v.size()) return;
        const std::size_t count = std::min(n, v.size() - offset);
        if (count != 0) {
            // Always mark dirty even if the bytes match `values[pi]`: another effect or raw
            // Set*ShaderConstant* may have overwritten the register mid-pass, so CommitChanges
            // must still repack explicitly set parameters (matching D3DX9 / ae46145).
            std::memcpy(v.data() + offset, src, count);
            mark_dirty(idx, offset, offset + count);
        } else if (!v.empty()) {
            mark_dirty(idx, 0U, v.size());
        }
        if (idx < param_gen.size()) param_gen[idx] = ++gen;
    }

    // Transposes `matrix_count` 4x4 float matrices directly into `values[pi]` at `offset`,
    // avoiding intermediate scratch buffers.
    void set_matrix_transpose(int pi, const void* src, std::size_t matrix_count, std::size_t offset = 0) {
        if (pi < 0 || static_cast<std::size_t>(pi) >= values.size() || src == nullptr) return;
        const auto idx = static_cast<std::size_t>(pi);
        std::vector<std::uint8_t>& v = values[idx];
        if (offset >= v.size()) return;
        if (matrix_count == 0) {
            if (!v.empty()) mark_dirty(idx, 0U, v.size());
            if (idx < param_gen.size()) param_gen[idx] = ++gen;
            return;
        }
        const std::size_t avail = v.size() - offset;
        const std::size_t total = (matrix_count > avail / 64U) ? avail : (matrix_count * 64U);
        const std::size_t full_mats = total / 64U;
        const auto* sbytes = static_cast<const std::uint8_t*>(src);
        std::uint8_t* dbytes = v.data() + offset;
        for (std::size_t k = 0; k < full_mats; ++k) {
            float s[16], t[16];
            std::memcpy(s, sbytes + k * 64U, 64U);
            t[0] = s[0];  t[1] = s[4];  t[2] = s[8];   t[3] = s[12];
            t[4] = s[1];  t[5] = s[5];  t[6] = s[9];   t[7] = s[13];
            t[8] = s[2];  t[9] = s[6];  t[10] = s[10]; t[11] = s[14];
            t[12] = s[3]; t[13] = s[7]; t[14] = s[11]; t[15] = s[15];
            std::memcpy(dbytes + k * 64U, t, 64U);
        }
        const std::size_t rem = total - full_mats * 64U;
        if (rem != 0 && full_mats < matrix_count) {
            float s[16], t[16];
            std::memcpy(s, sbytes + full_mats * 64U, 64U);
            t[0] = s[0];  t[1] = s[4];  t[2] = s[8];   t[3] = s[12];
            t[4] = s[1];  t[5] = s[5];  t[6] = s[9];   t[7] = s[13];
            t[8] = s[2];  t[9] = s[6];  t[10] = s[10]; t[11] = s[14];
            t[12] = s[3]; t[13] = s[7]; t[14] = s[11]; t[15] = s[15];
            std::memcpy(dbytes + full_mats * 64U, t, rem);
        }
        if (total != 0) mark_dirty(idx, offset, offset + total);
        if (idx < param_gen.size()) param_gen[idx] = ++gen;
    }

    void set_texture(int pi, std::uint64_t tex) noexcept {
        if (pi >= 0 && static_cast<std::size_t>(pi) < textures.size()) {
            textures[static_cast<std::size_t>(pi)] = tex;
            texture_dirty[static_cast<std::size_t>(pi)] = 1U;
        }
    }

    // Commits the active pass's VS/PS shaders, CTAB constants, PRES preshader outputs, and samplers
    // onto `draw_state` (BeginPass).
    void commit(D3d9DrawState& draw_state) { commit_impl(draw_state, false); }
    // CommitChanges: what changed since the last commit. The constants of unchanged parameters are
    // already in `draw_state` (D3DX also sets only the changed ones); so are the textures and
    // sampler states, unless a texture parameter was set since (the game may have put a texture
    // on the device in between, which D3DX keeps); a preshader runs again when one of its inputs
    // changed. A stage whose shader another effect replaced is committed in full.
    void commit_changes(D3d9DrawState& draw_state) { commit_impl(draw_state, true); }

    void commit_impl(D3d9DrawState& draw_state, bool changed_only) {
        if (!in_pass || current_tech >= compiled.size() || current_pass >= compiled[current_tech].size()) return;
        const PassCompiled& pass = compiled[current_tech][current_pass];
        bool vs_restored = false;
        bool ps_restored = false;
        if (pass.vs.shader_id != 0 && draw_state.vs != pass.vs.shader_id) {
            draw_state.vs = pass.vs.shader_id;
            if (draw_state.pipeline_gen != 0U) ++draw_state.pipeline_gen;
            vs_restored = true;
        }
        if (pass.ps.shader_id != 0 && draw_state.ps != pass.ps.shader_id) {
            draw_state.ps = pass.ps.shader_id;
            if (draw_state.pipeline_gen != 0U) ++draw_state.pipeline_gen;
            ps_restored = true;
        }

        auto pack_entry_range = [&](const d3d9sh::CtabEntry& e, int pi, D3d9StageConstants& sc,
                                    std::size_t lo, std::size_t hi) {
            const fx::TypeDef& td = effect.parameters[static_cast<std::size_t>(pi)].type;
            std::uint32_t el_lo = 0U, el_hi = ~0U;
            if (e.reg_set == 2U && lo < hi) {
                std::size_t bpe = 0;
                if (e.cls == 2U || e.cls == 3U) {
                    const std::uint32_t rows = std::clamp<std::uint32_t>(td.rows != 0 ? td.rows : e.rows, 1U, 4U);
                    const std::uint32_t cols = std::clamp<std::uint32_t>(td.columns != 0 ? td.columns : e.cols, 1U, 4U);
                    bpe = static_cast<std::size_t>(rows) * cols * 4U;
                } else {
                    const std::uint32_t src_w = std::clamp<std::uint32_t>(
                        (td.rows != 0 && td.columns != 0) ? (td.rows * td.columns) : std::max<std::uint32_t>(1U, e.cols),
                        1U, 4U);
                    bpe = static_cast<std::size_t>(src_w) * 4U;
                }
                if (bpe > 0U) {
                    el_lo = static_cast<std::uint32_t>(lo / bpe);
                    el_hi = static_cast<std::uint32_t>((hi + bpe - 1U) / bpe);
                }
            }
            d3d9_fx_detail::pack_ctab_entry(
                e, values[static_cast<std::size_t>(pi)], td.rows, td.columns, td.type, sc, el_lo, el_hi);
        };

        auto bind_full_ctab = [&](const d3d9sh::Ctab& ctab, const std::vector<int>& params, D3d9StageConstants& sc) -> bool {
            bool wrote = false;
            for (std::size_t ei = 0; ei < ctab.entries.size(); ++ei) {
                const d3d9sh::CtabEntry& e = ctab.entries[ei];
                if (e.reg_set == 3U) continue;
                const int pi = ei < params.size() ? params[ei] : find_param(e.name);
                if (pi >= 0) {
                    const fx::TypeDef& td = effect.parameters[static_cast<std::size_t>(pi)].type;
                    d3d9_fx_detail::pack_ctab_entry(
                        e, values[static_cast<std::size_t>(pi)], td.rows, td.columns, td.type, sc);
                    wrote = true;
                } else if (!e.default_value.empty()) {
                    d3d9_fx_detail::pack_ctab_entry(e, e.default_value, e.rows, e.cols, e.type, sc);
                    wrote = true;
                }
            }
            return wrote;
        };

        auto apply_stage = [&](const PassShader& sh, D3d9StageConstants& sc, bool is_vs, bool force_full) {
            if (sh.shader_id == 0) return;
            const bool full_stage = !changed_only || force_full;
            bool consts_written = false;
            bool samplers_changed = false;

            if (full_stage) {
                consts_written = bind_full_ctab(sh.ctab, sh.params, sc);
            } else if (!dirty_list.empty()) {
                if (!sh.has_dup_param) {
                    for (int pi : dirty_list) {
                        const auto idx = static_cast<std::size_t>(pi);
                        if (idx >= sh.param_to_ctab.size()) continue;
                        const int ei = sh.param_to_ctab[idx];
                        if (ei < 0) continue;
                        pack_entry_range(sh.ctab.entries[static_cast<std::size_t>(ei)], pi, sc,
                                         dirty_lo[idx], dirty_hi[idx]);
                        consts_written = true;
                    }
                } else {
                    for (std::size_t ei = 0; ei < sh.ctab.entries.size(); ++ei) {
                        const d3d9sh::CtabEntry& e = sh.ctab.entries[ei];
                        if (e.reg_set == 3U) continue;
                        const int pi = sh.params[ei];
                        if (pi < 0 || static_cast<std::size_t>(pi) >= dirty_lo.size()) continue;
                        const auto idx = static_cast<std::size_t>(pi);
                        if (dirty_hi[idx] <= dirty_lo[idx]) continue;
                        pack_entry_range(e, pi, sc, dirty_lo[idx], dirty_hi[idx]);
                        consts_written = true;
                    }
                }
            }

            // Bind samplers (typically 0 for VS, 2-3 for PS).
            for (const SamplerBinding& sb : sh.sampler_entries) {
                const fx::ResolvedSampler& rs = samplers[static_cast<std::size_t>(sb.param_index)];
                const bool has_tex = rs.texture_param >= 0 && static_cast<std::size_t>(rs.texture_param) < textures.size();
                const auto ti = static_cast<std::size_t>(has_tex ? rs.texture_param : 0);
                if (!full_stage && (!has_tex || texture_dirty[ti] == 0U)) {
                    if (has_tex && draw_state.textures[sb.reg_index] != textures[ti]) {
                        g_fx_kept_device_textures.fetch_add(1U, std::memory_order_relaxed);
                    }
                    continue;
                }
                if (has_tex) draw_state.textures[sb.reg_index] = textures[ti];
                for (const auto& [stype, sval] : rs.sampler_states) {
                    if (draw_state.samplers[sb.reg_index].set(stype, sval)) samplers_changed = true;
                }
            }

            if (!sh.preshader.empty()) {
                bool rerun = full_stage;
                if (!rerun) {
                    for (int pi : dirty_list) {
                        const auto idx = static_cast<std::size_t>(pi);
                        if (idx < sh.param_is_pre.size() && sh.param_is_pre[idx] != 0U) {
                            rerun = true;
                            break;
                        }
                    }
                }
                if (rerun) {
                    if (sh.pre_in_floats != 0U) {
                        std::memset(pre_in_.c.data(), 0, static_cast<std::size_t>(sh.pre_in_floats) * sizeof(float));
                    }
                    (void)bind_full_ctab(sh.preshader.ctab, sh.pre_params, pre_in_);
                    d3d9sh::eval_preshader(sh.preshader, pre_in_.c, sc.c, sc.i, sc.b);
                    consts_written = true;
                }
            }

            if (consts_written) {
                if (is_vs) {
                    if (draw_state.vs_const_gen != 0U) ++draw_state.vs_const_gen;
                } else {
                    if (draw_state.ps_const_gen != 0U) ++draw_state.ps_const_gen;
                }
            }
            if (samplers_changed && draw_state.sampler_gen != 0U) ++draw_state.sampler_gen;
        };

        apply_stage(pass.vs, draw_state.vs_const, true, vs_restored);
        apply_stage(pass.ps, draw_state.ps_const, false, ps_restored);
        std::fill(texture_dirty.begin(), texture_dirty.end(), std::uint8_t{0});
        for (int pi : dirty_list) {
            const auto idx = static_cast<std::size_t>(pi);
            dirty_lo[idx] = ~static_cast<std::size_t>(0);
            dirty_hi[idx] = 0;
        }
        dirty_list.clear();
        committed_gen = gen;
    }
};

// Replays a `d3dcap::Call` recording (`wse/recomp/d3d9_capture.h`) onto any `D3d9Backend`.
// Used by `tools/r5_replay_vulkan.cpp` (comparing against `tools/r5_replay_d3d9.cpp` on the user's
// PC) and by host tests with synthetic captures.
class D3d9CaptureReplayer {
public:
    explicit D3d9CaptureReplayer(D3d9Backend& backend) : backend_(backend) {}

    // Callback to read install files (`.dds`, `.fxo`) referenced by path in the capture.
    std::function<bool(const std::string& path, std::vector<std::uint8_t>& out)> read_file;

    // Called at every Present (frame 1, 2, ...). Return true to read back the frame RGBA8 into
    // `on_frame` (skipped on frames that don't need readback, keeping replay fast).
    std::function<bool(std::uint64_t frame)> want_frame;
    std::function<void(std::uint64_t frame, std::uint32_t w, std::uint32_t h, const std::vector<std::uint8_t>& rgba8)> on_frame;

    [[nodiscard]] std::uint64_t frames() const noexcept { return frame_; }
    [[nodiscard]] std::size_t draws() const noexcept { return draws_; }
    [[nodiscard]] std::size_t calls() const noexcept { return calls_; }
    [[nodiscard]] const D3d9DrawState& state() const noexcept { return state_; }

    bool run_call(const d3dcap::Call& c, std::string* error_out = nullptr) {
        ++calls_;
        const std::string& m = c.method;

        auto u64_out = [&](int arg_idx) -> std::uint64_t {
            const d3dcap::Data* d = c.find(d3dcap::kTagOut + static_cast<std::uint32_t>(arg_idx));
            if (d == nullptr || d->bytes.size() < 8) return 0;
            std::uint64_t v = 0;
            std::memcpy(&v, d->bytes.data(), 8);
            return v;
        };
        auto str_arg = [&](int arg_idx) -> std::string {
            const d3dcap::Data* d = c.find(d3dcap::kTagArg + static_cast<std::uint32_t>(arg_idx));
            if (d == nullptr) return {};
            return std::string(d->bytes.begin(), d->bytes.end());
        };

        // Device creation / Reset
        if ((c.iface == "IDirect3D9" && m == "CreateDevice") || (c.iface == "IDirect3DDevice9" && m == "Reset")) {
            const d3dcap::Data* d = c.find(d3dcap::kTagArg + (m == "Reset" ? 0U : 4U));
            std::uint32_t w = 1920, h = 1080, fmt = 22, dfmt = 75;
            if (d != nullptr && d->bytes.size() >= 52) {
                std::memcpy(&w, d->bytes.data(), 4);
                std::memcpy(&h, d->bytes.data() + 4, 4);
                std::memcpy(&fmt, d->bytes.data() + 8, 4);
                std::memcpy(&dfmt, d->bytes.data() + 48, 4);
            }
            // A zero size (windowed: "the window's size") is the screen the recording device
            // reported (`screen.h`; replay tools take it as --screen, since a capture of a
            // widescreen run has 0 here).
            if (w == 0) w = static_cast<std::uint32_t>(wse::recomp::shim::screen_size().width);
            if (h == 0) h = static_cast<std::uint32_t>(wse::recomp::shim::screen_size().height);
            if (fmt == 0) fmt = 22;
            if (dfmt == 0) dfmt = 75;
            state_.reset_defaults();
            state_.viewport = {0, 0, w, h, 0.0F, 1.0F};
            state_.scissor = {0, 0, static_cast<std::int32_t>(w), static_cast<std::int32_t>(h)};
            bb_size_ = {w, h};
            if (m == "CreateDevice") {
                if (!backend_.init(w, h, fmt, dfmt, error_out)) return false;
            } else {
                if (!backend_.reset(w, h, fmt, dfmt, error_out)) return false;
            }
            return true;
        }

        // State block recording: record device state mutations without mutating live state.
        if (c.iface == "IDirect3DDevice9" && m == "BeginStateBlock") {
            recording_sb_ = true;
            open_sb_.clear();
            return true;
        }
        if (c.iface == "IDirect3DDevice9" && m == "EndStateBlock") {
            recording_sb_ = false;
            const std::uint64_t sb = u64_out(0);
            if (sb != 0) state_blocks_[sb] = std::move(open_sb_);
            open_sb_.clear();
            return true;
        }
        if (c.iface == "IDirect3DStateBlock9" && m == "Apply") {
            const auto it = state_blocks_.find(c.self);
            if (it != state_blocks_.end()) {
                for (const RecordedOp& op : it->second) apply_recorded_op(op);
            }
            return true;
        }
        if (c.iface == "IDirect3DStateBlock9" && m == "Release") {
            // Keep state block if still referenced; D3D9 games rarely reuse captured addresses.
            return true;
        }

        // D3DX texture / effect creation
        if (c.iface == "d3dx9_43.dll") {
            if (m == "D3DXCreateTextureFromFileExA" || m == "D3DXCreateCubeTextureFromFileExA") {
                const bool is_cube = (m == "D3DXCreateCubeTextureFromFileExA");
                const std::uint64_t id = u64_out(is_cube ? 12 : 13);
                const std::string path = str_arg(1);
                if (id != 0 && read_file) {
                    std::vector<std::uint8_t> bytes;
                    if (read_file(path, bytes) && !bytes.empty()) {
                        backend_.create_texture(id, is_cube ? 1 : 0, 1, 1, 1, 1, 0, 0);
                        backend_.upload_texture_dds(id, bytes);
                    }
                }
                return true;
            }
            if (m == "D3DXCreateTextureFromFileInMemoryEx") {
                const std::uint64_t id = u64_out(14);
                const d3dcap::Data* d = c.find(d3dcap::kTagArg + 1);
                if (id != 0 && d != nullptr && !d->bytes.empty()) {
                    backend_.create_texture(id, 0, 1, 1, 1, 1, 0, 0);
                    backend_.upload_texture_dds(id, d->bytes);
                }
                return true;
            }
            if (m == "D3DXCreateTexture") {
                const std::uint64_t id = u64_out(7);
                if (id != 0) {
                    const auto w = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(c.args[1]));
                    const auto h = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(c.args[2]));
                    const auto lv = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(c.args[3]));
                    const auto usg = static_cast<std::uint32_t>(c.args[4]);
                    const auto fmt = static_cast<std::uint32_t>(c.args[5]);
                    tex_meta_[id] = {w, h, lv, fmt};
                    backend_.create_texture(id, 0, w, h, 1, lv, fmt == 0 || fmt == 0xFFFFFFFFU ? 21U : fmt, usg);
                }
                return true;
            }
            if (m == "D3DXCreateEffectFromFileA") {
                const std::uint64_t id = u64_out(6);
                const std::string path = str_arg(1);
                if (id != 0 && read_file) {
                    std::vector<std::uint8_t> bytes;
                    if (read_file(path, bytes) && bytes.size() >= 4) {
                        std::uint32_t tag = 0;
                        std::memcpy(&tag, bytes.data(), 4);
                        if (tag == fx::kFx20Tag) {
                            fx::Effect parsed;
                            if (fx::parse(bytes, parsed)) {
                                auto inst = std::make_unique<D3d9EffectInstance>();
                                inst->init(std::move(parsed), backend_, next_internal_shader_);
                                effects_[id] = std::move(inst);
                            }
                        }
                    }
                }
                return true;
            }
            return true;
        }

        // ID3DXEffect methods
        if (c.iface == "ID3DXEffect") {
            const auto eit = effects_.find(c.self);
            if (eit == effects_.end()) return true;
            D3d9EffectInstance& fx = *eit->second;

            auto resolve_p = [&]() -> int {
                if (const d3dcap::Data* dn = c.find(d3dcap::kTagName); dn != nullptr) {
                    return fx.find_param(std::string_view(reinterpret_cast<const char*>(dn->bytes.data()), dn->bytes.size()));
                }
                const auto it = effect_param_handles_.find({c.self, c.args[0]});
                return it != effect_param_handles_.end() ? it->second : -1;
            };
            auto resolve_t = [&]() -> int {
                if (const d3dcap::Data* dn = c.find(d3dcap::kTagName); dn != nullptr) {
                    return fx.find_tech(std::string_view(reinterpret_cast<const char*>(dn->bytes.data()), dn->bytes.size()));
                }
                const auto it = effect_tech_handles_.find({c.self, c.args[0]});
                return it != effect_tech_handles_.end() ? it->second : -1;
            };

            if (m == "GetParameterByName") {
                const std::string name = str_arg(1);
                const int idx = fx.find_param(name);
                if (idx >= 0 && c.ret != 0) effect_param_handles_[{c.self, c.ret}] = idx;
            } else if (m == "GetParameterBySemantic") {
                const std::string want = str_arg(1);
                for (std::size_t i = 0; i < fx.effect.parameters.size(); ++i) {
                    const std::string& have = fx.effect.parameters[i].type.semantic;
                    if (have.size() == want.size() && std::equal(have.begin(), have.end(), want.begin(),
                                                                 [](char a, char b) { return (a | 0x20) == (b | 0x20); })) {
                        if (c.ret != 0) effect_param_handles_[{c.self, c.ret}] = static_cast<int>(i);
                        break;
                    }
                }
            } else if (m == "GetParameter") {
                const auto idx = static_cast<std::uint32_t>(c.args[1]);
                if (c.args[0] == 0 && idx < fx.effect.parameters.size() && c.ret != 0) {
                    effect_param_handles_[{c.self, c.ret}] = static_cast<int>(idx);
                }
            } else if (m == "GetTechniqueByName") {
                const std::string name = str_arg(0);
                const int idx = fx.find_tech(name);
                if (idx >= 0 && c.ret != 0) effect_tech_handles_[{c.self, c.ret}] = idx;
            } else if (m == "GetTechnique") {
                const auto idx = static_cast<std::uint32_t>(c.args[0]);
                if (idx < fx.effect.techniques.size() && c.ret != 0) {
                    effect_tech_handles_[{c.self, c.ret}] = static_cast<int>(idx);
                }
            } else if (m == "SetTechnique") {
                const int t = resolve_t();
                if (t >= 0) fx.current_tech = static_cast<std::uint32_t>(t);
            } else if (m == "Begin") {
                fx.in_pass = false;
            } else if (m == "BeginPass") {
                fx.current_pass = static_cast<std::uint32_t>(c.args[0]);
                fx.in_pass = true;
                fx.commit(state_);
            } else if (m == "CommitChanges") {
                fx.commit_changes(state_);
            } else if (m == "EndPass") {
                fx.in_pass = false;
            } else if (m == "End") {
                fx.in_pass = false;
            } else if (m == "SetBool" || m == "SetInt") {
                const auto v = static_cast<std::uint32_t>(c.args[1]);
                fx.set_param_bytes(resolve_p(), &v, 4);
            } else if (m == "SetFloat") {
                fx.set_param_bytes(resolve_p(), &c.xmm[1], 4);
            } else if (m == "SetVector" || m == "SetMatrix" || m == "SetValue" ||
                       m == "SetFloatArray" || m == "SetIntArray" || m == "SetBoolArray" ||
                       m == "SetVectorArray" || m == "SetMatrixArray") {
                if (const d3dcap::Data* d = c.find(d3dcap::kTagArg + 1); d != nullptr) {
                    fx.set_param_bytes(resolve_p(), d->bytes.data(), d->bytes.size());
                }
            } else if (m == "SetMatrixTranspose") {
                if (const d3dcap::Data* d = c.find(d3dcap::kTagArg + 1); d != nullptr && d->bytes.size() >= 64) {
                    float src[16], tr[16];
                    std::memcpy(src, d->bytes.data(), 64);
                    for (int r = 0; r < 4; ++r) {
                        for (int col = 0; col < 4; ++col) tr[r * 4 + col] = src[col * 4 + r];
                    }
                    fx.set_param_bytes(resolve_p(), tr, 64);
                }
            } else if (m == "SetMatrixTransposeArray") {
                if (const d3dcap::Data* d = c.find(d3dcap::kTagArg + 1); d != nullptr) {
                    const std::size_t count = d->bytes.size() / 64;
                    std::vector<float> tr(count * 16);
                    for (std::size_t k = 0; k < count; ++k) {
                        float src[16];
                        std::memcpy(src, d->bytes.data() + k * 64, 64);
                        for (int r = 0; r < 4; ++r) {
                            for (int col = 0; col < 4; ++col) tr[k * 16 + r * 4 + col] = src[col * 4 + r];
                        }
                    }
                    fx.set_param_bytes(resolve_p(), tr.data(), tr.size() * 4);
                }
            } else if (m == "SetTexture") {
                const int pi = resolve_p();
                if (pi >= 0) fx.set_texture(static_cast<std::size_t>(pi), c.args[1]);
            }
            return true;
        }

        // Buffers (Lock/Unlock with delta shadow)
        if (c.iface == "IDirect3DVertexBuffer9" || c.iface == "IDirect3DIndexBuffer9") {
            if (m == "Lock") {
                buf_lock_flags_[c.self] = static_cast<std::uint32_t>(c.args[3]);
                buf_lock_range_[c.self] = {static_cast<std::uint32_t>(c.args[0]), static_cast<std::uint32_t>(c.args[1])};
            } else if (m == "Unlock") {
                const d3dcap::Data* d = c.find(d3dcap::kTagLocked);
                if (d != nullptr && d->bytes.size() >= 8) {
                    std::uint32_t off = 0, n = 0;
                    std::memcpy(&off, d->bytes.data(), 4);
                    std::memcpy(&n, d->bytes.data() + 4, 4);
                    std::vector<std::uint8_t>& full = buf_shadow_[c.self];
                    const std::size_t avail = std::min<std::size_t>(n, d->bytes.size() - 8);
                    if (full.size() < static_cast<std::size_t>(off) + avail) {
                        full.resize(static_cast<std::size_t>(off) + avail, 0);
                    }
                    if (avail != 0) std::memcpy(full.data() + off, d->bytes.data() + 8, avail);
                    const std::uint32_t flags = buf_lock_flags_[c.self];
                    if ((flags & 0x2000U) != 0U) {  // D3DLOCK_DISCARD: the whole locked range is new
                        const auto [lo, size] = buf_lock_range_[c.self];
                        const std::size_t from = std::min<std::size_t>(lo, full.size());
                        const std::size_t n = size == 0 ? full.size() - from : std::min<std::size_t>(size, full.size() - from);
                        if (n != 0) backend_.update_buffer(c.self, static_cast<std::uint32_t>(from), std::span<const std::uint8_t>(full.data() + from, n), flags);
                    } else if (avail != 0) {
                        backend_.update_buffer(c.self, off, std::span<const std::uint8_t>(full.data() + off, avail), flags);
                    }
                }
            }
            return true;
        }

        // Textures / surfaces (UnlockRect)
        if (m == "UnlockRect") {
            const d3dcap::Data* d = c.find(d3dcap::kTagLocked);
            if (d != nullptr && d->bytes.size() > 4) {
                std::uint32_t index = 0;
                std::memcpy(&index, d->bytes.data(), 4);
                const auto it = tex_meta_.find(c.self);
                if (it != tex_meta_.end()) {
                    const TexMeta& tm = it->second;
                    const std::uint32_t level = (c.iface == "IDirect3DCubeTexture9")
                                                    ? (index % std::max<std::uint32_t>(1U, tm.levels))
                                                    : index;
                    const std::uint32_t face = (c.iface == "IDirect3DCubeTexture9")
                                                   ? (index / std::max<std::uint32_t>(1U, tm.levels))
                                                   : 0U;
                    const std::uint32_t lw = std::max<std::uint32_t>(1U, tm.width >> level);
                    const std::uint32_t rp = tight_pitch(tm.format, lw);
                    backend_.upload_texture_level(c.self, face, level,
                                                  std::span<const std::uint8_t>(d->bytes.data() + 4, d->bytes.size() - 4),
                                                  rp);
                }
            }
            return true;
        }

        // IDirect3DDevice9 calls
        if (c.iface == "IDirect3DDevice9") {
            if (m == "CreateVertexBuffer" || m == "CreateIndexBuffer") {
                const std::uint64_t id = u64_out(4);
                if (id != 0) {
                    const auto sz = static_cast<std::uint32_t>(c.args[0]);
                    const auto usage = static_cast<std::uint32_t>(c.args[1]);
                    const auto fmt = static_cast<std::uint32_t>(c.args[2]);
                    buf_shadow_[id].assign(sz, 0);
                    backend_.create_buffer(id, m == "CreateIndexBuffer", sz, (usage & 0x200U) != 0U, fmt);
                }
            } else if (m == "CreateTexture") {
                const std::uint64_t id = u64_out(6);
                if (id != 0) {
                    const auto w = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(c.args[0]));
                    const auto h = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(c.args[1]));
                    const auto lv = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(c.args[2]));
                    const auto usg = static_cast<std::uint32_t>(c.args[3]);
                    const auto fmt = static_cast<std::uint32_t>(c.args[4]);
                    tex_meta_[id] = {w, h, lv, fmt, usg};
                    backend_.create_texture(id, 0, w, h, 1, lv, fmt, usg);
                }
            } else if (m == "CreateCubeTexture") {
                const std::uint64_t id = u64_out(5);
                if (id != 0) {
                    const auto e = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(c.args[0]));
                    const auto lv = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(c.args[1]));
                    const auto usg = static_cast<std::uint32_t>(c.args[2]);
                    const auto fmt = static_cast<std::uint32_t>(c.args[3]);
                    tex_meta_[id] = {e, e, lv, fmt, usg};
                    backend_.create_texture(id, 1, e, e, 1, lv, fmt, usg);
                }
            } else if (m == "CreateRenderTarget" || m == "CreateDepthStencilSurface") {
                const std::uint64_t id = u64_out(6);
                if (id != 0) {
                    surface_size_[id] = {static_cast<std::uint32_t>(c.args[0]), static_cast<std::uint32_t>(c.args[1])};
                    const auto ms = static_cast<std::uint32_t>(c.args[3]);  // D3DMULTISAMPLE_TYPE
                    backend_.create_surface(id, static_cast<std::uint32_t>(c.args[0]),
                                            static_cast<std::uint32_t>(c.args[1]),
                                            static_cast<std::uint32_t>(c.args[2]),
                                            m == "CreateRenderTarget" ? 1U : 2U, 0, 0, 0, ms > 1U ? ms : 1U);
                }
            } else if (m == "GetSurfaceLevel" || m == "GetCubeMapSurface") {
                // A texture level (or cube face) as a surface the game may draw into.
                const bool cube = m == "GetCubeMapSurface";
                const std::uint64_t id = u64_out(cube ? 2 : 1);
                const auto tm = tex_meta_.find(c.self);
                if (id != 0 && tm != tex_meta_.end()) {
                    const auto face = cube ? static_cast<std::uint32_t>(c.args[0]) : 0U;
                    const auto level = static_cast<std::uint32_t>(c.args[cube ? 1 : 0]);
                    const std::uint32_t w = std::max<std::uint32_t>(1U, tm->second.width >> level);
                    const std::uint32_t hh = std::max<std::uint32_t>(1U, tm->second.height >> level);
                    surface_size_[id] = {w, hh};
                    backend_.create_surface(id, w, hh, tm->second.format, tm->second.usage, c.self, face, level);
                }
            } else if (m == "CreateVertexDeclaration") {
                const std::uint64_t id = u64_out(1);
                const d3dcap::Data* d = c.find(d3dcap::kTagArg);
                if (id != 0 && d != nullptr) {
                    std::vector<D3d9VertexElement> elems;
                    for (std::size_t off = 0; off + 8 <= d->bytes.size(); off += 8) {
                        D3d9VertexElement el{};
                        std::memcpy(&el.stream, d->bytes.data() + off, 2);
                        std::memcpy(&el.offset, d->bytes.data() + off + 2, 2);
                        el.type = d->bytes[off + 4];
                        el.method = d->bytes[off + 5];
                        el.usage = d->bytes[off + 6];
                        el.usage_index = d->bytes[off + 7];
                        if (el.stream == 0xFF) break;
                        elems.push_back(el);
                    }
                    backend_.create_vertex_decl(id, elems);
                }
            } else if (m == "CreateVertexShader" || m == "CreatePixelShader") {
                const std::uint64_t id = u64_out(1);
                const d3dcap::Data* d = c.find(d3dcap::kTagArg);
                if (id != 0 && d != nullptr) {
                    backend_.create_shader(id, m == "CreatePixelShader", d->bytes);
                }
            } else if (m == "SetRenderState") {
                emit_or_apply(RecordedOp{OpKind::render_state, static_cast<std::uint32_t>(c.args[0]),
                                         static_cast<std::uint32_t>(c.args[1]), 0, 0});
            } else if (m == "SetSamplerState") {
                emit_or_apply(RecordedOp{OpKind::sampler_state, static_cast<std::uint32_t>(c.args[0]),
                                         static_cast<std::uint32_t>(c.args[1]), static_cast<std::uint32_t>(c.args[2]), 0});
            } else if (m == "SetTexture") {
                emit_or_apply(RecordedOp{OpKind::texture, static_cast<std::uint32_t>(c.args[0]), 0, 0, c.args[1]});
            } else if (m == "SetVertexDeclaration") {
                emit_or_apply(RecordedOp{OpKind::decl, 0, 0, 0, c.args[0]});
            } else if (m == "SetVertexShader") {
                emit_or_apply(RecordedOp{OpKind::vs, 0, 0, 0, c.args[0]});
            } else if (m == "SetPixelShader") {
                emit_or_apply(RecordedOp{OpKind::ps, 0, 0, 0, c.args[0]});
            } else if (m == "SetIndices") {
                emit_or_apply(RecordedOp{OpKind::indices, 0, 0, 0, c.args[0]});
            } else if (m == "SetStreamSource") {
                emit_or_apply(RecordedOp{OpKind::stream, static_cast<std::uint32_t>(c.args[0]),
                                         static_cast<std::uint32_t>(c.args[2]), static_cast<std::uint32_t>(c.args[3]),
                                         c.args[1]});
            } else if (m == "SetStreamSourceFreq") {
                emit_or_apply(RecordedOp{OpKind::stream_freq, static_cast<std::uint32_t>(c.args[0]),
                                         static_cast<std::uint32_t>(c.args[1]), 0, 0});
            } else if (m == "SetViewport") {
                if (const d3dcap::Data* d = c.find(d3dcap::kTagArg); d != nullptr && d->bytes.size() >= 24) {
                    D3d9Viewport vp{};
                    std::memcpy(&vp.x, d->bytes.data(), 4);
                    std::memcpy(&vp.y, d->bytes.data() + 4, 4);
                    std::memcpy(&vp.width, d->bytes.data() + 8, 4);
                    std::memcpy(&vp.height, d->bytes.data() + 12, 4);
                    std::memcpy(&vp.min_z, d->bytes.data() + 16, 4);
                    std::memcpy(&vp.max_z, d->bytes.data() + 20, 4);
                    state_.viewport = vp;
                }
            } else if (m == "SetScissorRect") {
                if (const d3dcap::Data* d = c.find(d3dcap::kTagArg); d != nullptr && d->bytes.size() >= 16) {
                    D3d9Rect r{};
                    std::memcpy(&r, d->bytes.data(), 16);
                    state_.scissor = r;
                }
            } else if (m == "SetRenderTarget") {
                if (c.args[0] == 0) {
                    state_.render_target = (c.args[1] == backbuffer_id_) ? 0 : c.args[1];
                    // D3D9 resets the viewport (and the scissor rectangle) to the new target.
                    auto size = bb_size_;
                    if (const auto it = surface_size_.find(state_.render_target); state_.render_target != 0 && it != surface_size_.end()) {
                        size = it->second;
                    }
                    state_.viewport = {0, 0, size.first, size.second, 0.0F, 1.0F};
                    state_.scissor = {0, 0, static_cast<std::int32_t>(size.first), static_cast<std::int32_t>(size.second)};
                }
            } else if (m == "SetDepthStencilSurface") {
                state_.depth_stencil = c.args[0] == 0 ? kNoDepthStencil : (c.args[0] == depth_id_) ? 0 : c.args[0];
            } else if (m == "GetBackBuffer") {
                const std::uint64_t id = u64_out(3);
                if (id != 0) backbuffer_id_ = id;
            } else if (m == "GetDepthStencilSurface") {
                const std::uint64_t id = u64_out(0);
                if (id != 0) depth_id_ = id;
            } else if (m == "SetVertexShaderConstantF" || m == "SetPixelShaderConstantF") {
                if (const d3dcap::Data* d = c.find(d3dcap::kTagArg + 1); d != nullptr) {
                    auto& dst = (m == "SetVertexShaderConstantF") ? state_.vs_const.c : state_.ps_const.c;
                    const std::size_t start = static_cast<std::size_t>(c.args[0]) * 4U;
                    const std::size_t nflt = std::min<std::size_t>(d->bytes.size() / 4U,
                                                                   start < dst.size() ? dst.size() - start : 0U);
                    if (nflt != 0) std::memcpy(dst.data() + start, d->bytes.data(), nflt * 4U);
                }
            } else if (m == "SetVertexShaderConstantI" || m == "SetPixelShaderConstantI") {
                if (const d3dcap::Data* d = c.find(d3dcap::kTagArg + 1); d != nullptr) {
                    auto& dst = (m == "SetVertexShaderConstantI") ? state_.vs_const.i : state_.ps_const.i;
                    const std::size_t start = static_cast<std::size_t>(c.args[0]) * 4U;
                    const std::size_t nint = std::min<std::size_t>(d->bytes.size() / 4U,
                                                                   start < dst.size() ? dst.size() - start : 0U);
                    if (nint != 0) std::memcpy(dst.data() + start, d->bytes.data(), nint * 4U);
                }
            } else if (m == "SetVertexShaderConstantB" || m == "SetPixelShaderConstantB") {
                if (const d3dcap::Data* d = c.find(d3dcap::kTagArg + 1); d != nullptr) {
                    auto& dst = (m == "SetVertexShaderConstantB") ? state_.vs_const.b : state_.ps_const.b;
                    const std::size_t start = static_cast<std::size_t>(c.args[0]);
                    const std::size_t nbool = d->bytes.size() / 4U;
                    for (std::size_t k = 0; k < nbool && start + k < 16U; ++k) {
                        std::uint32_t v = 0;
                        std::memcpy(&v, d->bytes.data() + k * 4U, 4);
                        dst[(start + k) * 4U] = v != 0U ? 1 : 0;
                    }
                }
            } else if (m == "StretchRect") {
                // StretchRect(src, pSrcRect, dst, pDstRect, filter); a rectangle not recorded is null.
                D3d9Rect sr{}, dr{};
                const d3dcap::Data* ds = c.find(d3dcap::kTagArg + 1);
                const d3dcap::Data* dd = c.find(d3dcap::kTagArg + 3);
                const bool has_s = ds != nullptr && ds->bytes.size() >= 16U;
                const bool has_d = dd != nullptr && dd->bytes.size() >= 16U;
                if (has_s) std::memcpy(&sr, ds->bytes.data(), 16U);
                if (has_d) std::memcpy(&dr, dd->bytes.data(), 16U);
                const std::uint64_t src = c.args[0] == backbuffer_id_ ? 0U : c.args[0];
                const std::uint64_t dst = c.args[2] == backbuffer_id_ ? 0U : c.args[2];
                backend_.stretch_rect(src, has_s ? &sr : nullptr, dst, has_d ? &dr : nullptr);
            } else if (m == "Clear") {
                const auto flags = static_cast<std::uint32_t>(c.args[2]);
                const auto argb = static_cast<std::uint32_t>(c.args[3]);
                float z = 1.0F;
                // D3D9 Clear(Count, pRects, Flags, Color, float Z, DWORD Stencil): Z is arg 4 (float in stack slot on Win64!).
                const auto zbits = static_cast<std::uint32_t>(c.args[4]);
                std::memcpy(&z, &zbits, 4);
                const auto stencil = static_cast<std::uint32_t>(c.args[5]);
                std::vector<D3d9Rect> rects;
                if (const d3dcap::Data* d = c.find(d3dcap::kTagArg + 1); d != nullptr && c.args[0] > 0) {
                    const std::size_t cnt = std::min<std::size_t>(static_cast<std::size_t>(c.args[0]), d->bytes.size() / 16U);
                    rects.resize(cnt);
                    if (cnt != 0) std::memcpy(rects.data(), d->bytes.data(), cnt * 16U);
                }
                backend_.clear(state_, flags, argb, z, stencil, rects);
            } else if (m == "DrawIndexedPrimitive") {
                ++draws_;
                backend_.draw_indexed(state_, static_cast<std::uint32_t>(c.args[0]),
                                      static_cast<std::int32_t>(c.args[1]),
                                      static_cast<std::uint32_t>(c.args[2]),
                                      static_cast<std::uint32_t>(c.args[3]),
                                      static_cast<std::uint32_t>(c.args[4]),
                                      static_cast<std::uint32_t>(c.args[5]));
            } else if (m == "DrawPrimitive") {
                ++draws_;
                backend_.draw_primitive(state_, static_cast<std::uint32_t>(c.args[0]),
                                        static_cast<std::uint32_t>(c.args[1]),
                                        static_cast<std::uint32_t>(c.args[2]));
            } else if (m == "Present") {
                ++frame_;
                const bool readback = want_frame && want_frame(frame_);
                std::vector<std::uint8_t> rgba;
                std::uint32_t w = 0, h = 0;
                if (!backend_.present(readback ? &rgba : nullptr, &w, &h)) {
                    if (error_out != nullptr) *error_out = "D3d9Backend::present failed";
                    return false;
                }
                if (readback && on_frame && !rgba.empty()) on_frame(frame_, w, h, rgba);
            }
            return true;
        }

        if (c.iface == "IDirect3DSwapChain9" && m == "Present") {
            ++frame_;
            const bool readback = want_frame && want_frame(frame_);
            std::vector<std::uint8_t> rgba;
            std::uint32_t w = 0, h = 0;
            if (!backend_.present(readback ? &rgba : nullptr, &w, &h)) {
                if (error_out != nullptr) *error_out = "D3d9Backend::present failed";
                return false;
            }
            if (readback && on_frame && !rgba.empty()) on_frame(frame_, w, h, rgba);
            return true;
        }

        return true;
    }

private:
    enum class OpKind { render_state, sampler_state, texture, decl, vs, ps, indices, stream, stream_freq };
    struct RecordedOp {
        OpKind kind = OpKind::render_state;
        std::uint32_t a = 0;
        std::uint32_t b = 0;
        std::uint32_t c = 0;
        std::uint64_t obj = 0;
    };
    struct TexMeta {
        std::uint32_t width = 1, height = 1, levels = 1, format = 21, usage = 0;
    };
    std::map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t>> surface_size_;  // surface -> width, height
    std::pair<std::uint32_t, std::uint32_t> bb_size_{1920U, 1080U};

    static bool is_dxt(std::uint32_t f) noexcept {
        return f >= 0x31545844U && f <= 0x35545844U && (f & 0xFFFFFFU) == 0x545844U;
    }
    static std::uint32_t bpp(std::uint32_t f) noexcept {
        switch (f) {
        case 28: case 50: case 41: return 1;
        case 23: case 24: case 25: case 26: case 51: case 80: case 111: return 2;
        case 113: case 115: return 8;
        case 116: return 16;
        default: return 4;
        }
    }
    static std::uint32_t tight_pitch(std::uint32_t f, std::uint32_t w) noexcept {
        if (is_dxt(f)) return std::max<std::uint32_t>(1U, (w + 3U) / 4U) * (f == 0x31545844U ? 8U : 16U);
        return std::max<std::uint32_t>(1U, w) * bpp(f);
    }

    void emit_or_apply(const RecordedOp& op) {
        if (recording_sb_) {
            open_sb_.push_back(op);
        } else {
            apply_recorded_op(op);
        }
    }

    void apply_recorded_op(const RecordedOp& op) {
        switch (op.kind) {
        case OpKind::render_state:
            if (op.a < state_.rs.size()) state_.rs[op.a] = op.b;
            break;
        case OpKind::sampler_state:
            if (op.a < state_.samplers.size()) state_.samplers[op.a].set(op.b, op.c);
            break;
        case OpKind::texture:
            if (op.a < state_.textures.size()) state_.textures[op.a] = op.obj;
            break;
        case OpKind::decl: state_.decl = op.obj; break;
        case OpKind::vs: state_.vs = op.obj; break;
        case OpKind::ps: state_.ps = op.obj; break;
        case OpKind::indices: state_.indices = op.obj; break;
        case OpKind::stream:
            if (op.a < state_.streams.size()) {
                state_.streams[op.a].buffer = op.obj;
                state_.streams[op.a].offset = op.b;
                state_.streams[op.a].stride = op.c;
            }
            break;
        case OpKind::stream_freq:
            if (op.a < state_.streams.size()) state_.streams[op.a].freq = op.b;
            break;
        }
    }

    D3d9Backend& backend_;
    D3d9DrawState state_;
    std::uint64_t frame_ = 0;
    std::size_t draws_ = 0;
    std::size_t calls_ = 0;
    std::uint64_t next_internal_shader_ = 0xF000000000000000ULL;
    std::uint64_t backbuffer_id_ = 0;
    std::uint64_t depth_id_ = 0;
    bool recording_sb_ = false;
    std::vector<RecordedOp> open_sb_;
    std::map<std::uint64_t, std::vector<RecordedOp>> state_blocks_;
    std::map<std::uint64_t, std::vector<std::uint8_t>> buf_shadow_;
    std::map<std::uint64_t, std::uint32_t> buf_lock_flags_;
    std::map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t>> buf_lock_range_;  // offset, size
    std::map<std::uint64_t, TexMeta> tex_meta_;
    std::map<std::uint64_t, std::unique_ptr<D3d9EffectInstance>> effects_;
    std::map<std::pair<std::uint64_t, std::uint64_t>, int> effect_param_handles_;
    std::map<std::pair<std::uint64_t, std::uint64_t>, int> effect_tech_handles_;
};

}  // namespace wse::recomp
