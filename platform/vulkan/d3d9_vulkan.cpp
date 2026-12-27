// Phase 5 R5a step 4 (`docs/RECOMP_PLAN.md` "R5 — Graphics"): Vulkan 1.1 D3D9 backend.
// Targets System Vulkan, direct-ICD PanVK (Mali), direct-ICD Turnip (Adreno), Android HAL,
// and Mock ICD using Vulkan 1.1 core features only (<= 2 descriptor sets, <= 16 samplers/stage,
// <= 23 varying locations, zero geometry/tessellation shaders, graceful fallbacks for missing
// BC compression, BGRA vertex fetch, anisotropy, wireframe, and VkPipelineCache).

#include "d3d9_vulkan.h"
#include "driver_loader_internal.h"

#include "wse/asset/dds.h"
#include "wse/asset/etc2.h"
#include "wse/asset/etc2_decode.h"
#include "wse/asset/shader.h"
#include "wse/asset/shader_compiler.h"
#include "wse/asset/texture_cache.h"
#include "wse/platform/frame_presenter.h"
#include "wse/platform/postfx_shaders.h"
#include "wse/recomp/d3d9_shader.h"
#include "wse/recomp/d3d9_shader_patch.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <system_error>
#include <thread>
#include <time.h>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <android/surface_control.h>
#include <sys/system_properties.h>
#endif

namespace wse::platform {

namespace {

using namespace wse::recomp;

constexpr std::uint32_t kMaxSamplers = 16U;
constexpr std::uint32_t kDummyVertexBinding = 15U;
// The packed position stream of a skinned stream 0 (`PositionStreamLayout`), when the draw leaves
// D3D9 stream 14 unused.
constexpr std::uint32_t kPosStreamBinding = 14U;
constexpr VkDeviceSize kInitialUboRingBytes = 2ULL * 1024ULL * 1024ULL;    // 2 MiB, doubles as needed, shrinks when quiet
constexpr VkDeviceSize kInitialDynGeomBytes = 256ULL * 1024ULL;            // unused by draws since the 2026-11-22 pass
// Frames the CPU may record ahead of the GPU (2026-11-22 performance pass): the game prepares
// frame N+1 while the GPU draws frame N. Each slot owns its command buffers, fence and host rings.
// The third is used only in perf mode 32 (`three_frames`).
constexpr std::size_t kFramesInFlight = 3U;
// GPU time per render pass (the report's "gpu passes:" line): two timestamps per pass (before
// begin and after end, outside the pass), in queries 2.., after frame start (0) and end (1).
// Passes past `kMaxPassTimestamps` go uncounted.
constexpr std::uint32_t kMaxPassTimestamps = 128U;  // 48 overflowed with 40+ shadow passes
constexpr std::uint32_t kPassQueryCount = 2U + 2U * kMaxPassTimestamps;
// Raw monotonic ticks for hot draw-call timing (avoids clock_gettime syscalls on ARM64).
inline std::uint64_t vk_clock_ticks() noexcept {
#if defined(__aarch64__)
    std::uint64_t t = 0;
    asm volatile("mrs %0, cntvct_el0" : "=r"(t));
    return t;
#else
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

inline std::uint64_t vk_ticks_to_ns(std::uint64_t ticks) noexcept {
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

// What a pass draws into, for that line: kind in the top 4 bits, then width and height.
// Resolve: StretchRect's MSAA resolve (vkCmdResolveImage) with its layout barriers, sized as the copy.
enum class PassKind : std::uint32_t { Start = 0, Screen = 1, Target = 2, PostFx = 3, Overlay = 4, MipGen = 5, Resolve = 6 };
constexpr std::uint32_t pass_key(PassKind k, std::uint32_t w = 0U, std::uint32_t h = 0U) noexcept {
    return (static_cast<std::uint32_t>(k) << 28U) | ((w & 0x3FFFU) << 14U) | (h & 0x3FFFU);
}
std::string pass_name(std::uint32_t key) {
    const std::string size = std::to_string((key >> 14U) & 0x3FFFU) + "x" + std::to_string(key & 0x3FFFU);
    switch (static_cast<PassKind>(key >> 28U)) {
    case PassKind::Start: return "start";
    case PassKind::Screen: return "screen";
    case PassKind::Target: return "rt" + size;
    case PassKind::PostFx: return "postfx";
    case PassKind::Overlay: return "overlay";
    case PassKind::MipGen: return "mipgen";
    case PassKind::Resolve: return "resolve" + size;
    }
    return "?";
}
// A fence wait at least this long means the GPU held the frame back (`advance_frame_slot`).
constexpr double kGpuLimitedWaitMs = 1.0;
// Upload staging per frame slot: grows as needed; past this size an upload first waits for the
// frame so far (long loads that never present would otherwise grow it without bound).
constexpr VkDeviceSize kInitialStagingBytes = 4ULL * 1024ULL * 1024ULL;
constexpr VkDeviceSize kStagingFlushBytes = 64ULL * 1024ULL * 1024ULL;
// How long a grown ring's frames must use under a quarter of it before it shrinks back. Time, not
// frames: right after a battle loads, memory is shortest and the frames are slowest.
constexpr std::chrono::seconds kRingShrinkAfter{4};
// D3DLOCK_* flags passed to `update_buffer` / `lock_buffer`.
constexpr std::uint32_t kLockReadOnly = 0x10U;
constexpr std::uint32_t kLockNoOverwrite = 0x1000U;
constexpr std::uint32_t kLockDiscard = 0x2000U;
// A dynamic buffer keeps at most this many renamed copies before it waits for the GPU.
constexpr std::size_t kMaxDynInstances = 64U;
constexpr VkDeviceSize kSharedAllocBlockBytes = 16ULL * 1024ULL * 1024ULL; // 16 MiB device blocks
// Images share smaller blocks: a block is freed only once every image in it is, and thousands of
// textures released (a reload, textures on demand) left 16 MiB blocks pinned by a few survivors.
constexpr VkDeviceSize kSharedImageBlockBytes = 4ULL * 1024ULL * 1024ULL;
// Retired texture images freed at once (the GPU waited for) when this many wait, so a reload with
// no frame shown in between does not hold the old images until the next one.
constexpr std::size_t kRetiredImagesFlush = 256U;

struct StageUboData {
    float posfix[4];
    float c[256][4];
    std::int32_t i[16][4];
    std::int32_t b[16][4];
};
static_assert(sizeof(StageUboData) == 4624U, "StageUboData must match d3d9_shader.h std140 block");
static_assert(offsetof(StageUboData, posfix) == 0U, "posfix must be at offset 0 for compact UBO packing");
static_assert(offsetof(StageUboData, c) == 16U, "c[0] must follow posfix at offset 16");

// Writes `path` through a temporary file and a rename, so a process killed mid-write leaves the
// old file whole. An empty `data` writes nothing.
bool write_file_atomic(const std::string& path, const std::vector<std::uint8_t>& data) noexcept {
    if (data.empty() || path.empty()) return false;
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        out.flush();
        if (!out) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    return !ec;
}

[[nodiscard]] VkDeviceSize align_up(VkDeviceSize v, VkDeviceSize a) noexcept {
    if (a <= 1U) return v;
    const VkDeviceSize r = v % a;
    return r == 0U ? v : v + (a - r);
}

[[nodiscard]] std::uint64_t fnv1a_bytes(std::span<const std::uint8_t> data) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (std::uint8_t b : data) {
        h ^= b;
        h *= 1099511628211ULL;
    }
    return h;
}

void hash_mix(std::uint64_t& h, std::uint64_t v) noexcept {
    h ^= v;
    h *= 1099511628211ULL;
}

void set_err(std::string* out, std::string msg) {
    if (out != nullptr) *out = std::move(msg);
}

[[nodiscard]] bool has_stencil_aspect(VkFormat fmt) noexcept {
    return fmt == VK_FORMAT_D24_UNORM_S8_UINT || fmt == VK_FORMAT_D32_SFLOAT_S8_UINT ||
           fmt == VK_FORMAT_D16_UNORM_S8_UINT;
}

[[nodiscard]] VkCompareOp map_compare_op(std::uint32_t d3d_cmp) noexcept {
    switch (d3d_cmp) {
    case 1: return VK_COMPARE_OP_NEVER;
    case 2: return VK_COMPARE_OP_LESS;
    case 3: return VK_COMPARE_OP_EQUAL;
    case 4: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case 5: return VK_COMPARE_OP_GREATER;
    case 6: return VK_COMPARE_OP_NOT_EQUAL;
    case 7: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case 8: return VK_COMPARE_OP_ALWAYS;
    default: return VK_COMPARE_OP_LESS_OR_EQUAL;
    }
}

[[nodiscard]] VkBlendFactor map_blend_factor(std::uint32_t d3d_blend) noexcept {
    switch (d3d_blend) {
    case 1: return VK_BLEND_FACTOR_ZERO;
    case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA;
    case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 14: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 15: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    default: return VK_BLEND_FACTOR_ONE;
    }
}

[[nodiscard]] VkBlendOp map_blend_op(std::uint32_t d3d_op) noexcept {
    switch (d3d_op) {
    case 1: return VK_BLEND_OP_ADD;
    case 2: return VK_BLEND_OP_SUBTRACT;
    case 3: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case 4: return VK_BLEND_OP_MIN;
    case 5: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

[[nodiscard]] VkSamplerAddressMode map_address_mode(std::uint32_t m) noexcept {
    switch (m) {
    case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;  // MIRRORONCE core fallback
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

[[nodiscard]] VkFilter map_filter(std::uint32_t f) noexcept {
    return (f == 2U || f == 3U) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
}

[[nodiscard]] VkPrimitiveTopology map_topology(std::uint32_t prim_type) noexcept {
    switch (prim_type) {
    case 1: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case 2: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case 4: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case 6: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

[[nodiscard]] std::uint32_t vertex_count_for_prims(std::uint32_t prim_type, std::uint32_t prim_count) noexcept {
    if (prim_count == 0U) return 0U;
    switch (prim_type) {
    case 1: return prim_count;
    case 2: return prim_count * 2U;
    case 3: return prim_count + 1U;
    case 4: return prim_count * 3U;
    case 5: return prim_count + 2U;
    case 6: return prim_count + 2U;
    default: return 0U;
    }
}

[[nodiscard]] std::uint64_t triangle_count_for_prims(std::uint32_t prim_type, std::uint32_t prim_count,
                                                     std::uint32_t inst_count) noexcept {
    return (prim_type >= 4U && prim_type <= 6U)
               ? static_cast<std::uint64_t>(prim_count) * static_cast<std::uint64_t>(inst_count)
               : 0ULL;
}

// Vertex formats the device can fetch; those it cannot are fetched in a format it can and fixed
// in the vertex shader (`VertexFix`, spec constants in `d3d9_shader.h`).
struct VertexFetch {
    bool bgra = true;     // B8G8R8A8_UNORM
    bool ubyte4 = true;   // R8G8B8A8_USCALED
    bool shorts = true;   // R16G16_SSCALED and R16G16B16A16_SSCALED (optional in Vulkan)
};

enum class VertexFix : std::uint8_t { none, bgra, u8, s16_2, s16_4 };

[[nodiscard]] VkFormat map_decl_type(std::uint8_t type, const VertexFetch& hw, VertexFix& fix) noexcept {
    fix = VertexFix::none;
    switch (type) {
    case 0: return VK_FORMAT_R32_SFLOAT;                 // FLOAT1
    case 1: return VK_FORMAT_R32G32_SFLOAT;              // FLOAT2
    case 2: return VK_FORMAT_R32G32B32_SFLOAT;           // FLOAT3
    case 3: return VK_FORMAT_R32G32B32A32_SFLOAT;        // FLOAT4
    case 4:                                              // D3DCOLOR (BGRA8 UNORM)
        if (hw.bgra) return VK_FORMAT_B8G8R8A8_UNORM;
        fix = VertexFix::bgra;
        return VK_FORMAT_R8G8B8A8_UNORM;
    case 5:                                              // UBYTE4
        if (hw.ubyte4) return VK_FORMAT_R8G8B8A8_USCALED;
        fix = VertexFix::u8;
        return VK_FORMAT_R8G8B8A8_UNORM;
    case 6:                                              // SHORT2
        if (hw.shorts) return VK_FORMAT_R16G16_SSCALED;
        fix = VertexFix::s16_2;
        return VK_FORMAT_R16G16_SNORM;
    case 7:                                              // SHORT4
        if (hw.shorts) return VK_FORMAT_R16G16B16A16_SSCALED;
        fix = VertexFix::s16_4;
        return VK_FORMAT_R16G16B16A16_SNORM;
    case 8: return VK_FORMAT_R8G8B8A8_UNORM;             // UBYTE4N
    case 9: return VK_FORMAT_R16G16_SNORM;               // SHORT2N
    case 10: return VK_FORMAT_R16G16B16A16_SNORM;        // SHORT4N
    case 11: return VK_FORMAT_R16G16_UNORM;              // USHORT2N
    case 12: return VK_FORMAT_R16G16B16A16_UNORM;        // USHORT4N
    case 15: return VK_FORMAT_R16G16_SFLOAT;             // FLOAT16_2
    case 16: return VK_FORMAT_R16G16B16A16_SFLOAT;       // FLOAT16_4
    default: return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
}

[[nodiscard]] bool is_dxt_d3dfmt(std::uint32_t fmt) noexcept {
    return fmt == 0x31545844U || fmt == 0x32545844U || fmt == 0x33545844U ||
           fmt == 0x34545844U || fmt == 0x35545844U;
}

[[nodiscard]] VkFormat dxt_d3dfmt_to_vk(std::uint32_t fmt) noexcept {
    if (fmt == 0x31545844U) return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    if (fmt == 0x32545844U || fmt == 0x33545844U) return VK_FORMAT_BC2_UNORM_BLOCK;
    if (fmt == 0x34545844U || fmt == 0x35545844U) return VK_FORMAT_BC3_UNORM_BLOCK;
    return VK_FORMAT_R8G8B8A8_UNORM;
}

[[nodiscard]] VkFormat dds_bc_to_vk(wse::asset::DdsFormat fmt) noexcept {
    switch (fmt) {
    case wse::asset::DdsFormat::BC1_UNORM: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case wse::asset::DdsFormat::BC2_UNORM: return VK_FORMAT_BC2_UNORM_BLOCK;
    case wse::asset::DdsFormat::BC3_UNORM: return VK_FORMAT_BC3_UNORM_BLOCK;
    default: return VK_FORMAT_UNDEFINED;
    }
}

// Converts a CPU-locked D3D9 surface level into tightly packed RGBA8 pixels.
void convert_d3d9_level_to_rgba8(std::uint32_t fmt, std::uint32_t w, std::uint32_t h,
                                 std::span<const std::uint8_t> src, std::uint32_t row_pitch,
                                 std::vector<std::uint8_t>& out) {
    out.assign(static_cast<std::size_t>(w) * h * 4U, 0);
    if (src.empty() || w == 0U || h == 0U) return;
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::size_t row_off = static_cast<std::size_t>(y) * row_pitch;
        if (row_off >= src.size()) break;
        const std::uint8_t* r = src.data() + row_off;
        const std::size_t rem = src.size() - row_off;
        std::uint8_t* d = out.data() + static_cast<std::size_t>(y) * w * 4U;
        switch (fmt) {
        case 21:  // D3DFMT_A8R8G8B8 (BGRA)
            for (std::uint32_t x = 0; x < w && static_cast<std::size_t>(x) * 4U + 4U <= rem; ++x) {
                d[4 * x + 0] = r[4 * x + 2];
                d[4 * x + 1] = r[4 * x + 1];
                d[4 * x + 2] = r[4 * x + 0];
                d[4 * x + 3] = r[4 * x + 3];
            }
            break;
        case 22:  // D3DFMT_X8R8G8B8 (BGRX)
            for (std::uint32_t x = 0; x < w && static_cast<std::size_t>(x) * 4U + 4U <= rem; ++x) {
                d[4 * x + 0] = r[4 * x + 2];
                d[4 * x + 1] = r[4 * x + 1];
                d[4 * x + 2] = r[4 * x + 0];
                d[4 * x + 3] = 255U;
            }
            break;
        case 32:  // D3DFMT_A8B8G8R8 (RGBA)
            for (std::uint32_t x = 0; x < w && static_cast<std::size_t>(x) * 4U + 4U <= rem; ++x) {
                std::memcpy(d + 4 * x, r + 4 * x, 4);
            }
            break;
        case 23:  // D3DFMT_R5G6B5
            for (std::uint32_t x = 0; x < w && static_cast<std::size_t>(x) * 2U + 2U <= rem; ++x) {
                const std::uint16_t p = static_cast<std::uint16_t>(r[2 * x] | (r[2 * x + 1] << 8));
                const std::uint8_t r5 = static_cast<std::uint8_t>((p >> 11) & 0x1FU);
                const std::uint8_t g6 = static_cast<std::uint8_t>((p >> 5) & 0x3FU);
                const std::uint8_t b5 = static_cast<std::uint8_t>(p & 0x1FU);
                d[4 * x + 0] = static_cast<std::uint8_t>((r5 << 3) | (r5 >> 2));
                d[4 * x + 1] = static_cast<std::uint8_t>((g6 << 2) | (g6 >> 4));
                d[4 * x + 2] = static_cast<std::uint8_t>((b5 << 3) | (b5 >> 2));
                d[4 * x + 3] = 255U;
            }
            break;
        case 28:  // D3DFMT_A8
            for (std::uint32_t x = 0; x < w && x < rem; ++x) {
                d[4 * x + 0] = 0U;
                d[4 * x + 1] = 0U;
                d[4 * x + 2] = 0U;
                d[4 * x + 3] = r[x];
            }
            break;
        case 50:  // D3DFMT_L8
            for (std::uint32_t x = 0; x < w && x < rem; ++x) {
                d[4 * x + 0] = r[x];
                d[4 * x + 1] = r[x];
                d[4 * x + 2] = r[x];
                d[4 * x + 3] = 255U;
            }
            break;
        case 51:  // D3DFMT_A8L8
            for (std::uint32_t x = 0; x < w && static_cast<std::size_t>(x) * 2U + 2U <= rem; ++x) {
                d[4 * x + 0] = r[2 * x];
                d[4 * x + 1] = r[2 * x];
                d[4 * x + 2] = r[2 * x];
                d[4 * x + 3] = r[2 * x + 1];
            }
            break;
        default:
            for (std::uint32_t x = 0; x < w && static_cast<std::size_t>(x) * 4U + 4U <= rem; ++x) {
                d[4 * x + 0] = r[4 * x + 2];
                d[4 * x + 1] = r[4 * x + 1];
                d[4 * x + 2] = r[4 * x + 0];
                d[4 * x + 3] = r[4 * x + 3];
            }
            break;
        }
    }
}

struct VkProcs {
    PFN_vkGetPhysicalDeviceProperties get_phys_props = nullptr;
    PFN_vkGetPhysicalDeviceFeatures get_phys_features = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties get_phys_mem_props = nullptr;
    PFN_vkGetPhysicalDeviceFormatProperties get_phys_format_props = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties get_phys_queue_family_props = nullptr;

    PFN_vkDeviceWaitIdle device_wait_idle = nullptr;
    PFN_vkAllocateMemory allocate_memory = nullptr;
    PFN_vkFreeMemory free_memory = nullptr;
    PFN_vkMapMemory map_memory = nullptr;
    PFN_vkUnmapMemory unmap_memory = nullptr;
    PFN_vkFlushMappedMemoryRanges flush_memory = nullptr;
    PFN_vkInvalidateMappedMemoryRanges invalidate_memory = nullptr;

    PFN_vkCreateBuffer create_buffer = nullptr;
    PFN_vkDestroyBuffer destroy_buffer = nullptr;
    PFN_vkGetBufferMemoryRequirements get_buffer_mem_reqs = nullptr;
    PFN_vkBindBufferMemory bind_buffer_memory = nullptr;

    PFN_vkCreateImage create_image = nullptr;
    PFN_vkDestroyImage destroy_image = nullptr;
    PFN_vkGetImageMemoryRequirements get_image_mem_reqs = nullptr;
    PFN_vkBindImageMemory bind_image_memory = nullptr;
    PFN_vkCreateImageView create_image_view = nullptr;
    PFN_vkDestroyImageView destroy_image_view = nullptr;
    PFN_vkCreateSampler create_sampler = nullptr;
    PFN_vkDestroySampler destroy_sampler = nullptr;

    PFN_vkCreateShaderModule create_shader_module = nullptr;
    PFN_vkDestroyShaderModule destroy_shader_module = nullptr;
    PFN_vkCreatePipelineCache create_pipeline_cache = nullptr;
    PFN_vkDestroyPipelineCache destroy_pipeline_cache = nullptr;
    PFN_vkGetPipelineCacheData get_pipeline_cache_data = nullptr;
    PFN_vkCreateDescriptorSetLayout create_desc_set_layout = nullptr;
    PFN_vkDestroyDescriptorSetLayout destroy_desc_set_layout = nullptr;
    PFN_vkCreateDescriptorPool create_desc_pool = nullptr;
    PFN_vkDestroyDescriptorPool destroy_desc_pool = nullptr;
    PFN_vkResetDescriptorPool reset_desc_pool = nullptr;
    PFN_vkAllocateDescriptorSets allocate_desc_sets = nullptr;
    PFN_vkUpdateDescriptorSets update_desc_sets = nullptr;
    PFN_vkCreatePipelineLayout create_pipeline_layout = nullptr;
    PFN_vkDestroyPipelineLayout destroy_pipeline_layout = nullptr;
    PFN_vkCreateRenderPass create_render_pass = nullptr;
    PFN_vkDestroyRenderPass destroy_render_pass = nullptr;
    PFN_vkCreateFramebuffer create_framebuffer = nullptr;
    PFN_vkDestroyFramebuffer destroy_framebuffer = nullptr;
    PFN_vkCreateGraphicsPipelines create_graphics_pipelines = nullptr;
    PFN_vkDestroyPipeline destroy_pipeline = nullptr;

    PFN_vkAllocateCommandBuffers allocate_cmd_buffers = nullptr;
    PFN_vkFreeCommandBuffers free_cmd_buffers = nullptr;
    PFN_vkBeginCommandBuffer begin_cmd_buffer = nullptr;
    PFN_vkEndCommandBuffer end_cmd_buffer = nullptr;
    PFN_vkResetCommandBuffer reset_cmd_buffer = nullptr;
    PFN_vkQueueSubmit queue_submit = nullptr;
    PFN_vkCreateFence create_fence = nullptr;
    PFN_vkDestroyFence destroy_fence = nullptr;
    PFN_vkWaitForFences wait_for_fences = nullptr;
    PFN_vkGetFenceStatus get_fence_status = nullptr;  // optional: GPU time from fence completion
    PFN_vkResetFences reset_fences = nullptr;
    PFN_vkCreateSemaphore create_semaphore = nullptr;
    PFN_vkDestroySemaphore destroy_semaphore = nullptr;

    PFN_vkCmdPipelineBarrier cmd_pipeline_barrier = nullptr;
    PFN_vkCmdCopyBuffer cmd_copy_buffer = nullptr;
    PFN_vkCmdCopyBufferToImage cmd_copy_buffer_to_image = nullptr;
    PFN_vkCmdCopyImageToBuffer cmd_copy_image_to_buffer = nullptr;
    PFN_vkCmdCopyImage cmd_copy_image = nullptr;
    PFN_vkCmdBlitImage cmd_blit_image = nullptr;
    PFN_vkCmdClearColorImage cmd_clear_color_image = nullptr;
    PFN_vkCmdClearDepthStencilImage cmd_clear_depth_stencil_image = nullptr;
    PFN_vkCmdResolveImage cmd_resolve_image = nullptr;
    PFN_vkCmdBeginRenderPass cmd_begin_render_pass = nullptr;
    PFN_vkCmdEndRenderPass cmd_end_render_pass = nullptr;
    PFN_vkCmdClearAttachments cmd_clear_attachments = nullptr;
    PFN_vkCmdBindPipeline cmd_bind_pipeline = nullptr;
    PFN_vkCmdSetViewport cmd_set_viewport = nullptr;
    PFN_vkCmdSetScissor cmd_set_scissor = nullptr;
    PFN_vkCmdSetDepthBias cmd_set_depth_bias = nullptr;
    PFN_vkCmdSetBlendConstants cmd_set_blend_constants = nullptr;
    PFN_vkCmdBindDescriptorSets cmd_bind_desc_sets = nullptr;
    PFN_vkCmdBindVertexBuffers cmd_bind_vertex_buffers = nullptr;
    PFN_vkCmdBindIndexBuffer cmd_bind_index_buffer = nullptr;
    PFN_vkCmdDraw cmd_draw = nullptr;
    PFN_vkCmdDrawIndexed cmd_draw_indexed = nullptr;
    PFN_vkCmdPushConstants cmd_push_constants = nullptr;
    PFN_vkCreateQueryPool create_query_pool = nullptr;
    PFN_vkDestroyQueryPool destroy_query_pool = nullptr;
    PFN_vkGetQueryPoolResults get_query_pool_results = nullptr;
    PFN_vkCmdResetQueryPool cmd_reset_query_pool = nullptr;
    PFN_vkCmdBeginQuery cmd_begin_query = nullptr;  // the draw census only
    PFN_vkCmdEndQuery cmd_end_query = nullptr;
    PFN_vkCmdExecuteCommands cmd_execute_commands = nullptr;  // the depth pre-pass only
    PFN_vkCmdWriteTimestamp cmd_write_timestamp = nullptr;

#ifdef __ANDROID__
    // Optional WSI + Android AHardwareBuffer presentation entry points.
    PFN_vkCreateAndroidSurfaceKHR create_android_surface = nullptr;
    PFN_vkDestroySurfaceKHR destroy_surface = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR get_phys_surface_support = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR get_phys_surface_caps = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR get_phys_surface_formats = nullptr;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR get_phys_surface_present_modes = nullptr;
    PFN_vkCreateSwapchainKHR create_swapchain = nullptr;
    PFN_vkDestroySwapchainKHR destroy_swapchain = nullptr;
    PFN_vkGetSwapchainImagesKHR get_swapchain_images = nullptr;
    PFN_vkAcquireNextImageKHR acquire_next_image = nullptr;
    PFN_vkQueuePresentKHR queue_present = nullptr;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_ahb_props = nullptr;
#endif

    void resolve(const VulkanRawHandles& h) noexcept {
        auto ri = [&](const char* name, auto& fn) {
            fn = (h.gipa != nullptr && h.instance != VK_NULL_HANDLE)
                     ? reinterpret_cast<std::remove_reference_t<decltype(fn)>>(h.gipa(h.instance, name))
                     : nullptr;
        };
        auto rd = [&](const char* name, auto& fn) {
            fn = nullptr;
            if (h.gdpa != nullptr && h.device != VK_NULL_HANDLE) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(h.gdpa(h.device, name));
            }
            if (fn == nullptr && h.gipa != nullptr && h.instance != VK_NULL_HANDLE) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(h.gipa(h.instance, name));
            }
        };
        ri("vkGetPhysicalDeviceProperties", get_phys_props);
        ri("vkGetPhysicalDeviceFeatures", get_phys_features);
        ri("vkGetPhysicalDeviceMemoryProperties", get_phys_mem_props);
        ri("vkGetPhysicalDeviceFormatProperties", get_phys_format_props);
        ri("vkGetPhysicalDeviceQueueFamilyProperties", get_phys_queue_family_props);

        rd("vkDeviceWaitIdle", device_wait_idle);
        rd("vkAllocateMemory", allocate_memory);
        rd("vkFreeMemory", free_memory);
        rd("vkMapMemory", map_memory);
        rd("vkUnmapMemory", unmap_memory);
        rd("vkFlushMappedMemoryRanges", flush_memory);
        rd("vkInvalidateMappedMemoryRanges", invalidate_memory);

        rd("vkCreateBuffer", create_buffer);
        rd("vkDestroyBuffer", destroy_buffer);
        rd("vkGetBufferMemoryRequirements", get_buffer_mem_reqs);
        rd("vkBindBufferMemory", bind_buffer_memory);

        rd("vkCreateImage", create_image);
        rd("vkDestroyImage", destroy_image);
        rd("vkGetImageMemoryRequirements", get_image_mem_reqs);
        rd("vkBindImageMemory", bind_image_memory);
        rd("vkCreateImageView", create_image_view);
        rd("vkDestroyImageView", destroy_image_view);
        rd("vkCreateSampler", create_sampler);
        rd("vkDestroySampler", destroy_sampler);

        rd("vkCreateShaderModule", create_shader_module);
        rd("vkDestroyShaderModule", destroy_shader_module);
        rd("vkCreatePipelineCache", create_pipeline_cache);
        rd("vkDestroyPipelineCache", destroy_pipeline_cache);
        rd("vkGetPipelineCacheData", get_pipeline_cache_data);
        rd("vkCreateDescriptorSetLayout", create_desc_set_layout);
        rd("vkDestroyDescriptorSetLayout", destroy_desc_set_layout);
        rd("vkCreateDescriptorPool", create_desc_pool);
        rd("vkDestroyDescriptorPool", destroy_desc_pool);
        rd("vkResetDescriptorPool", reset_desc_pool);
        rd("vkAllocateDescriptorSets", allocate_desc_sets);
        rd("vkUpdateDescriptorSets", update_desc_sets);
        rd("vkCreatePipelineLayout", create_pipeline_layout);
        rd("vkDestroyPipelineLayout", destroy_pipeline_layout);
        rd("vkCreateRenderPass", create_render_pass);
        rd("vkDestroyRenderPass", destroy_render_pass);
        rd("vkCreateFramebuffer", create_framebuffer);
        rd("vkDestroyFramebuffer", destroy_framebuffer);
        rd("vkCreateGraphicsPipelines", create_graphics_pipelines);
        rd("vkDestroyPipeline", destroy_pipeline);

        rd("vkAllocateCommandBuffers", allocate_cmd_buffers);
        rd("vkFreeCommandBuffers", free_cmd_buffers);
        rd("vkBeginCommandBuffer", begin_cmd_buffer);
        rd("vkEndCommandBuffer", end_cmd_buffer);
        rd("vkResetCommandBuffer", reset_cmd_buffer);
        rd("vkQueueSubmit", queue_submit);
        rd("vkCreateFence", create_fence);
        rd("vkDestroyFence", destroy_fence);
        rd("vkWaitForFences", wait_for_fences);
        rd("vkGetFenceStatus", get_fence_status);
        rd("vkResetFences", reset_fences);
        rd("vkCreateSemaphore", create_semaphore);
        rd("vkDestroySemaphore", destroy_semaphore);

        rd("vkCmdPipelineBarrier", cmd_pipeline_barrier);
        rd("vkCmdCopyBuffer", cmd_copy_buffer);
        rd("vkCmdCopyBufferToImage", cmd_copy_buffer_to_image);
        rd("vkCmdCopyImageToBuffer", cmd_copy_image_to_buffer);
        rd("vkCmdCopyImage", cmd_copy_image);
        rd("vkCmdBlitImage", cmd_blit_image);
        rd("vkCmdClearColorImage", cmd_clear_color_image);
        rd("vkCmdClearDepthStencilImage", cmd_clear_depth_stencil_image);
        rd("vkCmdResolveImage", cmd_resolve_image);
        rd("vkCmdBeginRenderPass", cmd_begin_render_pass);
        rd("vkCmdEndRenderPass", cmd_end_render_pass);
        rd("vkCmdClearAttachments", cmd_clear_attachments);
        rd("vkCmdBindPipeline", cmd_bind_pipeline);
        rd("vkCmdSetViewport", cmd_set_viewport);
        rd("vkCmdSetScissor", cmd_set_scissor);
        rd("vkCmdSetDepthBias", cmd_set_depth_bias);
        rd("vkCmdSetBlendConstants", cmd_set_blend_constants);
        rd("vkCmdBindDescriptorSets", cmd_bind_desc_sets);
        rd("vkCmdBindVertexBuffers", cmd_bind_vertex_buffers);
        rd("vkCmdBindIndexBuffer", cmd_bind_index_buffer);
        rd("vkCmdDraw", cmd_draw);
        rd("vkCmdDrawIndexed", cmd_draw_indexed);
        rd("vkCmdPushConstants", cmd_push_constants);
        rd("vkCreateQueryPool", create_query_pool);
        rd("vkDestroyQueryPool", destroy_query_pool);
        rd("vkGetQueryPoolResults", get_query_pool_results);
        rd("vkCmdResetQueryPool", cmd_reset_query_pool);
        rd("vkCmdWriteTimestamp", cmd_write_timestamp);
        rd("vkCmdBeginQuery", cmd_begin_query);
        rd("vkCmdEndQuery", cmd_end_query);
        rd("vkCmdExecuteCommands", cmd_execute_commands);

#ifdef __ANDROID__
        ri("vkCreateAndroidSurfaceKHR", create_android_surface);
        ri("vkDestroySurfaceKHR", destroy_surface);
        ri("vkGetPhysicalDeviceSurfaceSupportKHR", get_phys_surface_support);
        ri("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", get_phys_surface_caps);
        ri("vkGetPhysicalDeviceSurfaceFormatsKHR", get_phys_surface_formats);
        ri("vkGetPhysicalDeviceSurfacePresentModesKHR", get_phys_surface_present_modes);
        rd("vkCreateSwapchainKHR", create_swapchain);
        rd("vkDestroySwapchainKHR", destroy_swapchain);
        rd("vkGetSwapchainImagesKHR", get_swapchain_images);
        rd("vkAcquireNextImageKHR", acquire_next_image);
        rd("vkQueuePresentKHR", queue_present);
        rd("vkGetAndroidHardwareBufferPropertiesANDROID", get_ahb_props);
#endif
    }

    [[nodiscard]] bool has_core_gpu() const noexcept {
        return get_phys_props && get_phys_mem_props && get_phys_format_props && device_wait_idle &&
               allocate_memory && free_memory && map_memory && unmap_memory && flush_memory &&
               invalidate_memory && create_buffer && destroy_buffer && get_buffer_mem_reqs &&
               bind_buffer_memory && create_image && destroy_image && get_image_mem_reqs &&
               bind_image_memory && create_image_view && destroy_image_view && create_sampler &&
               destroy_sampler && create_shader_module && destroy_shader_module &&
               create_desc_set_layout && destroy_desc_set_layout && create_desc_pool &&
               destroy_desc_pool && reset_desc_pool && allocate_desc_sets && update_desc_sets &&
               create_pipeline_layout && destroy_pipeline_layout && create_render_pass &&
               destroy_render_pass && create_framebuffer && destroy_framebuffer &&
               create_graphics_pipelines && destroy_pipeline && allocate_cmd_buffers &&
               free_cmd_buffers && begin_cmd_buffer && end_cmd_buffer && reset_cmd_buffer &&
               queue_submit && create_fence && destroy_fence && wait_for_fences && reset_fences &&
               cmd_pipeline_barrier && cmd_copy_buffer && cmd_copy_buffer_to_image &&
               cmd_copy_image_to_buffer && cmd_begin_render_pass && cmd_end_render_pass &&
               cmd_clear_attachments && cmd_bind_pipeline && cmd_set_viewport && cmd_set_scissor &&
               cmd_bind_desc_sets && cmd_bind_vertex_buffers && cmd_bind_index_buffer &&
               cmd_draw && cmd_draw_indexed;
    }
};

struct MemAlloc {
    std::size_t block = 0;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
    bool coherent = false;

    [[nodiscard]] bool valid() const noexcept { return memory != VK_NULL_HANDLE; }
};

class D3d9MemAllocator {
public:
    void init(VkDevice dev, const VkProcs* vk, VkPhysicalDevice phys, VkDeviceSize atom_size) noexcept {
        dev_ = dev;
        vk_ = vk;
        atom_ = std::max<VkDeviceSize>(1U, atom_size);
        std::memset(&props_, 0, sizeof(props_));
        if (vk_ != nullptr && vk_->get_phys_mem_props != nullptr && phys != VK_NULL_HANDLE) {
            vk_->get_phys_mem_props(phys, &props_);
        }
    }

    [[nodiscard]] bool alloc(const VkMemoryRequirements& reqs, bool is_image,
                             VkMemoryPropertyFlags req_flags, VkMemoryPropertyFlags pref_flags,
                             MemAlloc& out, std::string* err) {
        out = MemAlloc{};
        if (dev_ == VK_NULL_HANDLE || vk_ == nullptr || reqs.size == 0U) {
            set_err(err, "invalid Vulkan memory allocation request");
            return false;
        }
        const std::uint32_t ti = find_type(reqs.memoryTypeBits, req_flags, pref_flags);
        if (ti == UINT32_MAX) {
            set_err(err, "no compatible Vulkan memory type");
            return false;
        }
        const VkMemoryPropertyFlags flags = props_.memoryTypes[ti].propertyFlags;
        // Only map blocks whose caller asked for HOST_VISIBLE: on unified-memory mobile GPUs,
        // DEVICE_LOCAL memory types also expose HOST_VISIBLE, and mapping every texture/RT/VB
        // block wastes hundreds of MiB of CPU virtual mappings and kernel page tables.
        const bool host_vis =
            ((req_flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0U) &&
            ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0U);
        const bool coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0U;
        VkDeviceSize align = std::max<VkDeviceSize>(1U, reqs.alignment);
        VkDeviceSize size = reqs.size;
        if (host_vis && !coherent) {
            align = std::max(align, atom_);
            size = align_up(size, atom_);
        }

        const VkDeviceSize block_bytes = is_image ? kSharedImageBlockBytes : kSharedAllocBlockBytes;
        const bool try_shared = size <= block_bytes / 2U;
        if (try_shared) {
            for (std::size_t bi = 0; bi < blocks_.size(); ++bi) {
                Block& b = blocks_[bi];
                if (b.memory == VK_NULL_HANDLE || b.dedicated || b.type_index != ti || b.is_image != is_image ||
                    b.host_vis != host_vis) {
                    continue;
                }
                if (carve(bi, b, size, align, out)) return true;
            }
        }

        bool dedicated = !try_shared;
        VkDeviceSize bsize = dedicated ? size : block_bytes;
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = bsize;
        ai.memoryTypeIndex = ti;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkResult r = vk_->allocate_memory(dev_, &ai, nullptr, &mem);
        if ((r != VK_SUCCESS || mem == VK_NULL_HANDLE) && !dedicated) {
            dedicated = true;
            bsize = size;
            ai.allocationSize = size;
            r = vk_->allocate_memory(dev_, &ai, nullptr, &mem);
        }
        if (r != VK_SUCCESS || mem == VK_NULL_HANDLE) {
            set_err(err, "vkAllocateMemory failed: " + std::to_string(static_cast<int>(r)));
            return false;
        }
        void* mapped = nullptr;
        if (host_vis) {
            const VkResult mr = vk_->map_memory(dev_, mem, 0U, VK_WHOLE_SIZE, 0U, &mapped);
            if (mr != VK_SUCCESS || mapped == nullptr) {
                vk_->free_memory(dev_, mem, nullptr);
                set_err(err, "vkMapMemory failed: " + std::to_string(static_cast<int>(mr)));
                return false;
            }
        }

        Block blk{};
        blk.memory = mem;
        blk.size = bsize;
        blk.type_index = ti;
        blk.is_image = is_image;
        blk.host_vis = host_vis;
        blk.coherent = coherent;
        blk.dedicated = dedicated;
        blk.mapped = mapped;
        if (!dedicated && bsize > size) blk.free.push_back({size, bsize - size});

        std::size_t bi = 0;
        if (!free_slots_.empty()) {
            bi = free_slots_.back();
            free_slots_.pop_back();
            blocks_[bi] = std::move(blk);
        } else {
            bi = blocks_.size();
            blocks_.push_back(std::move(blk));
        }

        out = MemAlloc{bi, mem, 0U, size, mapped, coherent};
        return true;
    }

    void free(MemAlloc& a) noexcept {
        if (!a.valid() || dev_ == VK_NULL_HANDLE || a.block >= blocks_.size()) {
            a = MemAlloc{};
            return;
        }
        Block& b = blocks_[a.block];
        if (b.memory != a.memory) {
            a = MemAlloc{};
            return;
        }
        if (b.dedicated) {
            free_block(a.block);
            a = MemAlloc{};
            return;
        }
        b.free.push_back({a.offset, a.size});
        std::sort(b.free.begin(), b.free.end(), [](const Range& x, const Range& y) { return x.off < y.off; });
        std::size_t w = 0;
        for (std::size_t i = 0; i < b.free.size(); ++i) {
            if (w > 0 && b.free[w - 1].off + b.free[w - 1].len == b.free[i].off) {
                b.free[w - 1].len += b.free[i].len;
            } else {
                b.free[w++] = b.free[i];
            }
        }
        b.free.resize(w);
        if (b.free.size() == 1U && b.free[0].off == 0U && b.free[0].len == b.size) {
            bool sibling = false;
            for (std::size_t j = 0; j < blocks_.size(); ++j) {
                if (j != a.block && blocks_[j].memory != VK_NULL_HANDLE && !blocks_[j].dedicated &&
                    blocks_[j].type_index == b.type_index && blocks_[j].is_image == b.is_image) {
                    sibling = true;
                    break;
                }
            }
            if (sibling) free_block(a.block);
        }
        a = MemAlloc{};
    }

    void flush(const MemAlloc& a, VkDeviceSize local_off, VkDeviceSize len) const noexcept {
        if (!a.valid() || a.coherent || len == 0U || dev_ == VK_NULL_HANDLE || a.block >= blocks_.size()) return;
        const Block& b = blocks_[a.block];
        const VkDeviceSize start = ((a.offset + local_off) / atom_) * atom_;
        const VkDeviceSize end = std::min(b.size, align_up(a.offset + local_off + len, atom_));
        VkMappedMemoryRange rng{};
        rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        rng.memory = b.memory;
        rng.offset = start;
        rng.size = end >= b.size ? VK_WHOLE_SIZE : (end - start);
        (void)vk_->flush_memory(dev_, 1U, &rng);
    }

    void invalidate(const MemAlloc& a, VkDeviceSize local_off, VkDeviceSize len) const noexcept {
        VkMappedMemoryRange rng{};
        if (invalidate_range(a, local_off, len, rng)) (void)vk_->invalidate_memory(dev_, 1U, &rng);
    }
    // The range `invalidate` would pass (false: coherent memory, nothing to do), for a thread that
    // invalidates without touching the allocator (the CPU-copy presenter thread).
    [[nodiscard]] bool invalidate_range(const MemAlloc& a, VkDeviceSize local_off, VkDeviceSize len,
                                        VkMappedMemoryRange& rng) const noexcept {
        if (!a.valid() || a.coherent || len == 0U || dev_ == VK_NULL_HANDLE || a.block >= blocks_.size()) return false;
        const Block& b = blocks_[a.block];
        const VkDeviceSize start = ((a.offset + local_off) / atom_) * atom_;
        const VkDeviceSize end = std::min(b.size, align_up(a.offset + local_off + len, atom_));
        rng = VkMappedMemoryRange{};
        rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        rng.memory = b.memory;
        rng.offset = start;
        rng.size = end >= b.size ? VK_WHOLE_SIZE : (end - start);
        return true;
    }

    [[nodiscard]] std::uint32_t find_memory_type(std::uint32_t bits, VkMemoryPropertyFlags req,
                                                 VkMemoryPropertyFlags pref) const noexcept {
        return find_type(bits, req, pref);
    }

    // Bytes in VkDeviceMemory blocks (reserved) and handed out (in use); of those, in use by
    // images and in host-visible blocks.
    struct Usage {
        VkDeviceSize reserved = 0, in_use = 0, images = 0, host_visible = 0;
    };
    [[nodiscard]] Usage usage() const noexcept {
        Usage u;
        for (const Block& b : blocks_) {
            if (b.memory == VK_NULL_HANDLE) continue;
            VkDeviceSize free_bytes = 0;
            for (const Range& r : b.free) free_bytes += r.len;
            const VkDeviceSize used = b.size > free_bytes ? b.size - free_bytes : 0U;
            u.reserved += b.size;
            u.in_use += used;
            if (b.is_image) u.images += used;
            if (b.host_vis) u.host_visible += b.size;
        }
        return u;
    }

    void release_all() noexcept {
        if (dev_ != VK_NULL_HANDLE && vk_ != nullptr) {
            for (std::size_t i = 0; i < blocks_.size(); ++i) free_block(i);
        }
        blocks_.clear();
        free_slots_.clear();
    }

private:
    struct Range {
        VkDeviceSize off = 0, len = 0;
    };
    struct Block {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        std::uint32_t type_index = 0;
        bool is_image = false, host_vis = false, coherent = false, dedicated = false;
        void* mapped = nullptr;
        std::vector<Range> free;
    };

    [[nodiscard]] std::uint32_t find_type(std::uint32_t bits, VkMemoryPropertyFlags req,
                                          VkMemoryPropertyFlags pref) const noexcept {
        const VkMemoryPropertyFlags both = req | pref;
        for (std::uint32_t i = 0; i < props_.memoryTypeCount; ++i) {
            if ((bits & (1U << i)) != 0U && (props_.memoryTypes[i].propertyFlags & both) == both) return i;
        }
        for (std::uint32_t i = 0; i < props_.memoryTypeCount; ++i) {
            if ((bits & (1U << i)) != 0U && (props_.memoryTypes[i].propertyFlags & req) == req) return i;
        }
        return UINT32_MAX;
    }

    [[nodiscard]] bool carve(std::size_t bi, Block& b, VkDeviceSize sz, VkDeviceSize al, MemAlloc& out) {
        for (std::size_t ri = 0; ri < b.free.size(); ++ri) {
            const Range r = b.free[ri];
            const VkDeviceSize aligned = align_up(r.off, al);
            if (aligned < r.off || aligned > r.off + r.len || sz > (r.off + r.len) - aligned) continue;
            const VkDeviceSize pre = aligned - r.off;
            const VkDeviceSize suf_start = aligned + sz;
            const VkDeviceSize suf = (r.off + r.len) - suf_start;
            b.free.erase(b.free.begin() + static_cast<std::ptrdiff_t>(ri));
            if (pre > 0U) {
                b.free.insert(b.free.begin() + static_cast<std::ptrdiff_t>(ri), Range{r.off, pre});
                ++ri;
            }
            if (suf > 0U) {
                b.free.insert(b.free.begin() + static_cast<std::ptrdiff_t>(ri), Range{suf_start, suf});
            }
            out = MemAlloc{bi, b.memory, aligned, sz,
                           b.mapped != nullptr ? static_cast<std::uint8_t*>(b.mapped) + aligned : nullptr,
                           b.coherent};
            return true;
        }
        return false;
    }

    void free_block(std::size_t bi) noexcept {
        Block& b = blocks_[bi];
        if (b.memory != VK_NULL_HANDLE) {
            if (b.mapped != nullptr && vk_->unmap_memory != nullptr) vk_->unmap_memory(dev_, b.memory);
            if (vk_->free_memory != nullptr) vk_->free_memory(dev_, b.memory, nullptr);
        }
        b = Block{};
        free_slots_.push_back(bi);
    }

    VkDevice dev_ = VK_NULL_HANDLE;
    const VkProcs* vk_ = nullptr;
    VkDeviceSize atom_ = 1U;
    VkPhysicalDeviceMemoryProperties props_{};
    std::vector<Block> blocks_;
    std::vector<std::size_t> free_slots_;
};

struct SamplerKey {
    std::uint32_t addr_u = 1, addr_v = 1, addr_w = 1;
    std::uint32_t mag = 1, min = 1, mip = 0;
    std::uint32_t max_aniso = 1;
    std::uint32_t border = 0;
    std::uint32_t lod_bias_bits = 0;
    std::uint32_t compare = 0;  // 1: a shadow-map sampler (depth compare, LESS_OR_EQUAL)
    bool operator==(const SamplerKey& o) const noexcept = default;
};

struct SamplerKeyHash {
    std::size_t operator()(const SamplerKey& k) const noexcept {
        std::uint64_t h = 14695981039346656037ULL;
        hash_mix(h, k.addr_u); hash_mix(h, k.addr_v); hash_mix(h, k.addr_w);
        hash_mix(h, k.mag); hash_mix(h, k.min); hash_mix(h, k.mip);
        hash_mix(h, k.max_aniso); hash_mix(h, k.border); hash_mix(h, k.lod_bias_bits);
        hash_mix(h, k.compare);
        return static_cast<std::size_t>(h);
    }
};

struct SamplerSetKey {
    std::array<std::uint64_t, kMaxSamplers> views{};
    std::array<std::uint64_t, kMaxSamplers> samplers{};
    bool operator==(const SamplerSetKey& o) const noexcept = default;
};

struct SamplerSetKeyHash {
    std::size_t operator()(const SamplerSetKey& k) const noexcept {
        std::uint64_t h = 14695981039346656037ULL;
        for (std::uint32_t i = 0; i < kMaxSamplers; ++i) {
            hash_mix(h, k.views[i]);
            hash_mix(h, k.samplers[i]);
        }
        return static_cast<std::size_t>(h);
    }
};

struct PipelineKey {
    std::uint64_t vs_hash = 0;
    std::uint64_t ps_hash = 0;
    std::uint64_t decl_hash = 0;
    std::array<std::uint32_t, 16> stream_strides{};
    std::uint16_t instance_mask = 0;
    std::uint16_t stream_present_mask = 0;
    VkFormat color_fmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat depth_fmt = VK_FORMAT_UNDEFINED;
    std::uint8_t prim_type = 4;
    std::uint8_t cull_mode = 3;
    std::uint8_t fill_mode = 3;
    std::uint8_t depth_enable = 1;
    std::uint8_t depth_write = 1;
    std::uint8_t depth_func = 4;
    std::uint8_t depth_bias_enable = 0;
    std::uint8_t blend_enable = 0;
    std::uint8_t src_blend = 2;
    std::uint8_t dst_blend = 1;
    std::uint8_t blend_op = 1;
    std::uint8_t sep_alpha = 0;
    std::uint8_t src_alpha = 2;
    std::uint8_t dst_alpha = 1;
    std::uint8_t op_alpha = 1;
    std::uint8_t color_mask = 0xF;
    std::uint8_t alpha_func = 0;
    std::uint8_t samples = 1;  // rasterization samples: the render pass's (MSAA)
    std::uint8_t ps_fog = 0;   // D3D9 vertex fog after a ps_1_x/2_x pixel shader (wse_fog)
    std::uint8_t ps_sat = 0;   // clamp the pixel shader's colour outputs to [0,1] (wse_sat)
    std::uint8_t depth_only = 0;  // the depth pre-pass: vertex shader only, no colour
    std::uint32_t bgra_swz_mask = 0;  // vertex shader inputs per VertexFix (bit = input register)
    std::uint32_t u8_fix_mask = 0;
    std::uint32_t s16_fix_mask = 0;
    std::uint32_t s16_2_fix_mask = 0;
    // Constant-dependent specialization (d3d9sh::Shader::bool_regs / cmp_conds).
    std::uint16_t vs_bool_mask = 0;
    std::uint16_t ps_bool_mask = 0;
    std::uint16_t ps_cmp_spec = 0;
    std::uint8_t all_bones = 0;  // test: unused bones read too (perf mode 8)
    bool operator==(const PipelineKey& o) const noexcept = default;
};

// wse_bool_mask for a shader: bit N = bool register N is true, for the registers it reads.
inline std::uint16_t bool_spec(const d3d9sh::Shader& s, const D3d9StageConstants& c) noexcept {
    std::uint32_t m = 0U;
    for (std::uint32_t r = s.bool_regs; r != 0U; r &= r - 1U) {
        const auto n = static_cast<std::uint32_t>(std::countr_zero(r));
        if (c.b[n * 4U] != 0) m |= 1U << n;
    }
    return static_cast<std::uint16_t>(m);
}

// wse_cmp_spec for a pixel shader: for cmp_conds[k], bit k = known and bit 8+k = (+/-c) >= 0, as
// the shader's own `greaterThanEqual` would find it. NaN and denormal values are left to the
// shader (a GPU may flush denormals to zero).
inline std::uint16_t cmp_spec(const d3d9sh::Shader& s, const D3d9StageConstants& c) noexcept {
    std::uint32_t m = 0U;
    for (std::uint32_t k = 0; k < s.cmp_count; ++k) {
        const d3d9sh::CmpCond& cc = s.cmp_conds[k];
        float v = c.c[static_cast<std::size_t>(cc.reg) * 4U + cc.comp];
        if (cc.neg) v = -v;
        if (std::isnan(v) || (v != 0.0F && std::fabs(v) < std::numeric_limits<float>::min())) continue;
        m |= 1U << k;
        if (v >= 0.0F) m |= 1U << (8U + k);
    }
    return static_cast<std::uint16_t>(m);
}

struct PipelineKeyHash {
    std::size_t operator()(const PipelineKey& k) const noexcept {
        std::uint64_t h = 14695981039346656037ULL;
        hash_mix(h, k.vs_hash);
        hash_mix(h, k.ps_hash);
        hash_mix(h, k.decl_hash);
        for (std::uint32_t s : k.stream_strides) hash_mix(h, s);
        hash_mix(h, (static_cast<std::uint64_t>(k.instance_mask) << 16) | k.stream_present_mask);
        hash_mix(h, static_cast<std::uint64_t>(k.color_fmt));
        hash_mix(h, static_cast<std::uint64_t>(k.depth_fmt));
        const std::uint64_t packed =
            static_cast<std::uint64_t>(k.prim_type) | (static_cast<std::uint64_t>(k.cull_mode) << 4) |
            (static_cast<std::uint64_t>(k.fill_mode) << 8) | (static_cast<std::uint64_t>(k.depth_enable) << 12) |
            (static_cast<std::uint64_t>(k.depth_write) << 13) | (static_cast<std::uint64_t>(k.depth_func) << 14) |
            (static_cast<std::uint64_t>(k.depth_bias_enable) << 18) | (static_cast<std::uint64_t>(k.blend_enable) << 19) |
            (static_cast<std::uint64_t>(k.src_blend) << 20) | (static_cast<std::uint64_t>(k.dst_blend) << 24) |
            (static_cast<std::uint64_t>(k.blend_op) << 28) | (static_cast<std::uint64_t>(k.sep_alpha) << 32) |
            (static_cast<std::uint64_t>(k.src_alpha) << 33) | (static_cast<std::uint64_t>(k.dst_alpha) << 37) |
            (static_cast<std::uint64_t>(k.op_alpha) << 41) | (static_cast<std::uint64_t>(k.color_mask) << 45) |
            (static_cast<std::uint64_t>(k.alpha_func) << 49) | (static_cast<std::uint64_t>(k.samples) << 53) |
            (static_cast<std::uint64_t>(k.ps_fog) << 61) | (static_cast<std::uint64_t>(k.ps_sat) << 62) |
            (static_cast<std::uint64_t>(k.depth_only) << 63);
        hash_mix(h, packed);
        hash_mix(h, (static_cast<std::uint64_t>(k.bgra_swz_mask) << 32) | k.s16_2_fix_mask);
        hash_mix(h, (static_cast<std::uint64_t>(k.u8_fix_mask) << 32) | k.s16_fix_mask);
        hash_mix(h, (static_cast<std::uint64_t>(k.all_bones) << 48) | (static_cast<std::uint64_t>(k.vs_bool_mask) << 32) |
                        (static_cast<std::uint64_t>(k.ps_bool_mask) << 16) |
                        k.ps_cmp_spec);
        return static_cast<std::size_t>(h);
    }
};

struct RenderPassKey {
    VkFormat color_fmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat depth_fmt = VK_FORMAT_UNDEFINED;
    bool clear_color = false;
    bool clear_depth = false;
    std::uint8_t samples = 1;  // of both attachments (MSAA)
    bool operator==(const RenderPassKey& o) const noexcept = default;
};

struct RenderPassKeyHash {
    std::size_t operator()(const RenderPassKey& k) const noexcept {
        std::uint64_t h = 14695981039346656037ULL;
        hash_mix(h, static_cast<std::uint64_t>(k.color_fmt));
        hash_mix(h, static_cast<std::uint64_t>(k.depth_fmt));
        hash_mix(h, (k.clear_color ? 1U : 0U) | (k.clear_depth ? 2U : 0U) | (static_cast<std::uint64_t>(k.samples) << 8));
        return static_cast<std::size_t>(h);
    }
};

// The calling thread's CPU time in ms (<0 where the platform has no per-thread clock here).
double thread_cpu_ms_now() noexcept {
#if defined(__unix__) || defined(__APPLE__)
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return -1.0;
    return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) / 1e6;
#else
    return -1.0;
#endif
}

}  // namespace

struct VulkanD3d9Backend::Impl {
    std::shared_ptr<VulkanDriverLoader> loader;
    VulkanD3d9Config config;
    VulkanRawHandles h{};
    VkProcs vk{};
    D3d9MemAllocator alloc{};
    D3d9DriverReport report{};
    std::string last_error;
    std::shared_ptr<wse::asset::SpirvCompilerBackend> compiler;

    bool initialized = false;
    bool gpu_ready = false;
    bool device_lost_seen = false;
    std::uint32_t vk_err_logs = 0U;

    void note_vk_result_locked(const char* op, VkResult r) {
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) return;
        const bool lost = (r == VK_ERROR_DEVICE_LOST);
        const bool first_loss = lost && !device_lost_seen;
        if (!device_lost_seen) {
            const std::string msg = std::string(op) + " returned VkResult=" + std::to_string(static_cast<int>(r));
            last_error = msg;
            if (first_loss || vk_err_logs < 8U) {
                ++vk_err_logs;
                std::fprintf(stderr, "vulkan-err: %s\n", msg.c_str());
                std::fflush(stderr);
                report.missing_features.push_back(msg);
            }
        }
        if (lost) {
            device_lost_seen = true;
            gpu_ready = false;
        }
    }

    VkPhysicalDeviceProperties phys_props{};
    VkPhysicalDeviceFeatures phys_features{};
    VkDeviceSize min_ubo_align = 256U;
    VkDeviceSize ubo_stride = 4864U;
    std::uint32_t sampler_binding_count = kMaxSamplers;
    VkFormat default_depth_fmt = VK_FORMAT_D24_UNORM_S8_UINT;
    // Vulkan format for D3DFMT_A16B16G16R16 render targets: R16G16B16A16_UNORM where the device
    // can render, blend and filter it, else R16G16B16A16_SFLOAT with writes clamped to [0,1].
    VkFormat rgba16_target_fmt = VK_FORMAT_R16G16B16A16_SFLOAT;

    VkCommandBuffer upload_cmd = VK_NULL_HANDLE;
    VkCommandBuffer frame_cmd = VK_NULL_HANDLE;
    VkFence upload_fence = VK_NULL_HANDLE;
    VkFence frame_fence = VK_NULL_HANDLE;
    bool frame_recording = false;
    // The stages that read textures: a barrier for a texture the GPU wrote (a render target, an upload)
    // waits for these only. The vertex stage joins once a vertex shader samples (vertex texture fetch);
    // until then a later pass's geometry may run while an earlier pass is still drawing pixels.
    VkPipelineStageFlags shader_read_stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    bool vs_read_sync_pending = false;  // set when the vertex stage joins: one full barrier first
    bool render_pass_active = false;
    bool frame_touched_rt = false;
    bool pending_clear_color = false;
    bool pending_clear_depth = false;
    std::array<float, 4> clear_color_val{0.0F, 0.0F, 0.0F, 1.0F};
    float clear_depth_val = 1.0F;
    std::uint32_t clear_stencil_val = 0U;
    // A full backbuffer clear not yet run when the game turned to an offscreen target (character
    // shadows are drawn after the frame's clear and before the scene). It becomes the clear of
    // the backbuffer's next pass, instead of a pass of its own that stores the cleared image for
    // the next one to load. `ds`: the depth surface it clears.
    struct HeldClear {
        bool color = false;
        bool depth = false;
        std::array<float, 4> color_val{};
        float depth_val = 1.0F;
        std::uint32_t stencil_val = 0U;
        std::uint64_t ds = 0U;
    } held_bb_clear;

    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_ubo = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_samplers = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;

    VkDescriptorPool ubo_desc_pool = VK_NULL_HANDLE;
    VkDescriptorSet ubo_desc_set = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> sampler_desc_pools;
    // The pool sets come from; a reset empties every pool and starts again at the first.
    std::size_t sampler_pool_cur = 0;
    std::unordered_map<SamplerSetKey, VkDescriptorSet, SamplerSetKeyHash> sampler_set_cache;

    // Growable per-frame UBO ring buffer.
    struct RingBuf {
        VkBuffer buf = VK_NULL_HANDLE;
        MemAlloc mem{};
        VkDeviceSize cap = 0;
        VkDeviceSize cursor = 0;
        VkDeviceSize flushed = 0;  // ubo_ring: end offset already flushed to GPU memory
        // Since when every frame used under a quarter of `cap` (zero: the last one used more).
        std::chrono::steady_clock::time_point quiet_since{};
        bool quiet_long(std::chrono::steady_clock::time_point now) {
            if (quiet_since == std::chrono::steady_clock::time_point{}) quiet_since = now;
            return now - quiet_since >= kRingShrinkAfter;
        }
    };
    RingBuf ubo_ring{};
    RingBuf dyn_geom_ring{};
    struct RetiredBuf {
        VkBuffer buf = VK_NULL_HANDLE;
        MemAlloc mem{};
        // A texture's image and view, freed with the slot like a buffer (`retire_texture_image_locked`).
        VkImage img = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer fb = VK_NULL_HANDLE;  // a render target's framebuffer
        VkDescriptorSet ubo_set = VK_NULL_HANDLE;  // retired UBO descriptor set, recycled after fence
    };
    std::vector<VkDescriptorSet> free_ubo_sets;
    void free_retired_one(RetiredBuf& rb) noexcept {
        if (rb.fb != VK_NULL_HANDLE) vk.destroy_framebuffer(h.device, rb.fb, nullptr);
        if (rb.view != VK_NULL_HANDLE) vk.destroy_image_view(h.device, rb.view, nullptr);
        if (rb.img != VK_NULL_HANDLE) vk.destroy_image(h.device, rb.img, nullptr);
        if (rb.buf != VK_NULL_HANDLE) vk.destroy_buffer(h.device, rb.buf, nullptr);
        if (rb.ubo_set != VK_NULL_HANDLE && ubo_desc_pool != VK_NULL_HANDLE) {
            try { free_ubo_sets.push_back(rb.ubo_set); } catch (...) {}
        }
        alloc.free(rb.mem);
    }
    std::vector<RetiredBuf> retired_bufs;

    // Draw census (`VulkanD3d9Config::draw_census`): per kind of draw (shaders, depth, blend and
    // alpha-test state, target width), its draws, triangles and the samples that passed the
    // depth/stencil test (an occlusion query around each draw).
    struct CensusRow {
        std::uint64_t draws = 0, tris = 0, samples = 0;
    };
    using CensusKey = std::tuple<std::uint64_t, std::uint64_t, std::uint32_t, std::uint32_t>;
    static constexpr std::uint32_t kCensusQueries = 4096U;  // per frame slot
    std::map<CensusKey, CensusRow> census;  // never erased: the slots hold pointers to its rows
    CensusRow* census_row = nullptr;        // the kind of the draw being prepared
    std::uint32_t census_q = UINT32_MAX;    // its open query
    std::uint32_t census_frames = 0U;       // frames whose queries were read
    bool census_precise = false;

    // Perf modes: the bits of `VulkanD3d9Config::perf_mode_file` (read every 60 frames).
    std::uint32_t perf_mode = 0U;
    std::uint32_t perf_poll = 0U;
    std::uint64_t pre_draw_count = 0U;  // depth pre-pass draws since the last pass summary
    // Time in each swapchain call since the last pass summary: which one waits.
    double wsi_acquire_ms = 0.0, wsi_submit_ms = 0.0, wsi_present_ms = 0.0;
    std::uint32_t wsi_frames = 0U, wsi_images = 0U;
    [[nodiscard]] static double ms_since(std::chrono::steady_clock::time_point t) noexcept {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
    }
    // Depth pre-pass: a render pass with depth records into two secondary command buffers.
    // `pre_cmd` gets a depth-only copy of every draw that qualifies (depth test LESS_EQUAL with
    // writes, no blending, alpha test or discard) and runs first; the main one (`frame_cmd` while
    // the pass lasts, `pre_primary` holding the frame's own) draws those without writing depth, so
    // only the nearest surface is shaded. The picture is the same.
    bool pre_active = false;
    VkCommandBuffer pre_primary = VK_NULL_HANDLE;
    VkCommandBuffer pre_cmd = VK_NULL_HANDLE;
    VkPipeline pre_pip = VK_NULL_HANDLE;  // the prepared draw's depth-only pipeline, or none
    VkPipeline pre_b_pip = VK_NULL_HANDLE;
    VkViewport pre_b_vp{};
    VkRect2D pre_b_sci{};
    bool pre_has_vp = false, pre_has_sci = false, pre_has_bias = false, pre_b_dummy = false;
    float pre_b_bias = 0.0F, pre_b_slope = 0.0F;
    std::array<std::uint32_t, 2> pre_b_ubo{UINT32_MAX, UINT32_MAX};
    std::array<VkBuffer, 16> pre_b_vbs{};
    std::array<VkDeviceSize, 16> pre_b_vb_offs{};
    VkBuffer pre_b_ib = VK_NULL_HANDLE;
    VkDeviceSize pre_b_ib_off = 0U;
    VkIndexType pre_b_ib_type = VK_INDEX_TYPE_UINT16;
    VkViewport pre_vp{};  // the prepared draw's dynamic state
    VkRect2D pre_sci{};
    float pre_bias = 0.0F, pre_slope = 0.0F;
    bool pre_use_bias = false;

    // Frames in flight. `frame_cmd`, `frame_fence`, `up_cmd`, `ubo_ring`, `dyn_geom_ring`,
    // `stage_ring`, `ubo_desc_set` and `retired_bufs` always hold the current slot's; the other
    // slots are parked in `slots` and swapped in by `advance_frame_slot()`.
    struct FrameSlot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkCommandBuffer up_cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        bool in_flight = false;
        std::uint64_t fence_frame = 0;
        std::uint64_t fence_serial = 0;
        std::chrono::steady_clock::time_point submit_tp{};
        RingBuf ubo{};
        RingBuf geom{};
        RingBuf stage{};
        VkDescriptorSet ubo_set = VK_NULL_HANDLE;
        std::vector<RetiredBuf> retired;
        VkQueryPool query_pool = VK_NULL_HANDLE;
        bool has_timestamps = false;
        std::uint32_t pass_ts_n = 0U;                               // pass timestamps written
        std::array<std::uint32_t, kMaxPassTimestamps> pass_ts_key{};  // `pass_key` of each
        std::array<std::uint32_t, kMaxPassTimestamps> pass_ts_draws{};  // draws each recorded
        VkQueryPool occ_pool = VK_NULL_HANDLE;  // the draw census's occlusion queries
        std::uint32_t occ_n = 0U;
        std::vector<CensusRow*> occ_rows;
        std::vector<VkCommandBuffer> sec;  // secondary command buffers (the depth pre-pass)
        std::uint32_t sec_n = 0U;
#ifdef __ANDROID__
        // Safe to reuse once this slot's fence has signaled: the submit that waited on it is done.
        VkSemaphore sc_acquire = VK_NULL_HANDLE;
#endif
    };
    std::array<FrameSlot, kFramesInFlight> slots{};
    std::size_t cur_slot = 0;
    VkCommandBuffer up_cmd = VK_NULL_HANDLE;  // uploads submitted just before this frame's draws
    bool up_recording = false;
    RingBuf stage_ring{};
    bool frame_in_flight = false;      // `frame_fence` is pending
    std::uint64_t fence_frame = 0;     // the frame `frame_fence` covers
    std::uint64_t completed_frame = 0; // every frame up to this one has finished on the GPU
    // Every queue submit gets its own serial. A frame's number is shared by its mid-frame flushes,
    // so "frame N finished" can be true of a flush while N's last submit (with its readback) still
    // runs; a frame shown to the window is keyed by the serial of the submit that read it back.
    std::uint64_t submit_serial = 0;
    std::uint64_t fence_serial = 0;      // the submit `frame_fence` covers
    std::uint64_t completed_serial = 0;  // every submit up to this one has finished on the GPU
    // When the current slot's last submit went to the queue, when the last waited-for frame
    // finished, and that frame's GPU time measured by its fence (<0: not measured).
    std::chrono::steady_clock::time_point submit_tp{};
    std::chrono::steady_clock::time_point last_fence_done_tp{};
    double last_gpu_busy_ms = -1.0;
    double win_gpu_busy_sum = 0.0;
    std::uint64_t win_gpu_busy_n = 0U;
    double reported_gpu_busy_ms = -1.0;
    std::uint32_t last_output_w = 0U, last_output_h = 0U;
    // Mid-frame flushes that waited for the GPU: a draw of the current frame recorded before the
    // latest one has finished, so its dynamic buffer copy is free again.
    std::uint64_t drains = 0;

    // Load-time breakdown (`texture_timings()`).
    std::uint64_t tex_ns = 0, tex_count = 0, tex_bytes = 0;
    std::uint64_t etc2_textures = 0, etc2_cached = 0, etc2_transcode_ns = 0;
    std::uint64_t etc2_cache_read_failures = 0, etc2_cache_write_failures = 0;
    std::uint64_t rgba8_fallbacks = 0, level_rgba8_fallbacks = 0;
    // Time inside the draw calls (`DrawStats::draw_ns`). Atomic: it starts before the API lock is
    // taken, so the wait for it counts, and ends after the lock is let go. Raw ticks on ARM64.
    std::atomic<std::uint64_t> draw_ticks{0};
    struct DrawTimer {
        std::atomic<std::uint64_t>& out;
        std::uint64_t t0 = vk_clock_ticks();
        ~DrawTimer() {
            out.fetch_add(vk_clock_ticks() - t0, std::memory_order_relaxed);
        }
    };
    double last_present_end_tcpu_ms = -1.0;  // the presenting thread's CPU time when present() last ended
    double reported_thread_cpu_ms = -1.0;
    struct TexTimer {
        Impl& impl;
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~TexTimer() {
            impl.tex_ns += static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
            ++impl.tex_count;
        }
    };

    // Staging upload & readback buffers.
    VkBuffer staging_buf = VK_NULL_HANDLE;
    MemAlloc staging_mem{};
    VkDeviceSize staging_cap = 0;
    VkBuffer readback_buf = VK_NULL_HANDLE;
    MemAlloc readback_mem{};
    VkDeviceSize readback_cap = 0;

    // 16-byte dummy vertex buffer `{0, 0, 0, 1}` for missing attributes.
    VkBuffer dummy_vb = VK_NULL_HANDLE;
    MemAlloc dummy_vb_mem{};

    // 1x1 dummy textures + default sampler. White (2D, Cube, 3D): a texture that is not ready to
    // draw with. Black (0, 0, 0, 1): a sampler with no texture set, which reads (0, 0, 0, 1) in
    // D3D9. World of Vasnar's sky exposure map fails to load (as on Windows); white there made
    // the sky 1024 times too bright, and the auto exposure then darkened the whole map.
    struct DummyTex {
        VkImage img = VK_NULL_HANDLE;
        MemAlloc mem{};
        VkImageView view = VK_NULL_HANDLE;
    };
    DummyTex dummy_2d{};
    DummyTex dummy_cube{};
    DummyTex dummy_3d{};
    DummyTex unbound_2d{};
    DummyTex unbound_cube{};
    DummyTex unbound_3d{};
    VkSampler default_sampler = VK_NULL_HANDLE;

    // Backbuffer + auto depth-stencil.
    std::uint32_t bb_width = 0, bb_height = 0;
    VkImage bb_img = VK_NULL_HANDLE;
    MemAlloc bb_mem{};
    VkImageView bb_view = VK_NULL_HANDLE;
    VkImageLayout bb_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage depth_img = VK_NULL_HANDLE;
    MemAlloc depth_mem{};
    VkImageView depth_view = VK_NULL_HANDLE;
    VkImageLayout depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkFramebuffer bb_fb = VK_NULL_HANDLE;

    struct CompiledShader {
        std::vector<std::uint8_t> bytecode;
        bool is_pixel = false;
        bool attempted = false;
        VkShaderModule mod = VK_NULL_HANDLE;
        d3d9sh::Shader info;
        std::uint16_t shadow_samplers = 0U;  // translated with these samplers as shadow maps
        bool no_shadow = false;  // perf test (perf mode bit 1): shadow-map reads are 1 (lit)
        bool kills = false;      // texkill or a depth write: never in the depth pre-pass
        bool monochrome_out = false;  // writes equal RGBA channels (e.g. render_character_shadow)
        bool reads_position = false;  // pixel shader: reads where on the target it draws
        bool passes_position = false;  // vertex shader: the output position is the input position
        std::uint16_t sampler_mask = 0U;  // bit i set iff info.samplers[i] != 0
        bool valid = false;
    };
    std::unordered_map<std::uint64_t, CompiledShader> shader_by_hash;
    std::unordered_map<std::uint64_t, std::uint64_t> shader_id_to_hash;

    struct BufferObj {
        bool is_index = false;
        bool is_index32 = false;
        bool dynamic = false;
        std::uint32_t size = 0;
        std::vector<std::uint8_t> shadow;
        bool dirty = false;
        // Static buffer storage:
        VkBuffer vk_buf = VK_NULL_HANDLE;
        MemAlloc vk_mem{};
        // Changed bytes not yet copied to `vk_buf` (static buffers).
        std::size_t dirty_lo = SIZE_MAX, dirty_hi = 0;
        // Static buffers: once `vk_buf` holds the bytes, `shadow` is freed (the D3D9 shim keeps
        // the copy the game locks, so a third one here only cost RAM, which on a phone is also
        // where `vk_buf` lives). Later updates are staged from the bytes `update_buffer` gets.
        bool shadow_dropped = false;
        VkDeviceSize vk_size = 0;
        // Static vertex buffers: the packed position stream (`PositionStreamLayout`) for the layout
        // `pos_decl` with stride `pos_src_stride`, built from `shadow` at the first draw. A later
        // write is packed into it too (`write_pos_stream`); one past its end retires it, and it is
        // built again only while `shadow` has every byte.
        VkBuffer pos_buf = VK_NULL_HANDLE;
        MemAlloc pos_mem{};
        VkDeviceSize pos_size = 0;
        std::uint64_t pos_decl = 0;
        std::uint32_t pos_src_stride = 0;
        std::uint32_t pos_builds = 0;
        PositionStreamLayout pos_lay{};  // the layout `pos_buf` was packed with
        std::uint64_t last_used_frame = 0;  // the frame whose draws last read `vk_buf`
        // Dynamic buffers: persistent host-visible copies, renamed like a D3D9 driver does. A
        // NOOVERWRITE lock writes the current copy in place; a DISCARD (or a plain lock of a copy
        // the GPU may still read) moves to a free copy.
        struct DynInst {
            VkBuffer buf = VK_NULL_HANDLE;
            MemAlloc mem{};
            std::uint64_t last_used = 0;  // frame of the last draw that read it (0: never)
            std::uint64_t used_drain = 0;  // `drains` when that draw was recorded
        };
        std::vector<DynInst> insts;
        int cur = -1;
        // Dynamic: `update_buffer` wrote the game's bytes straight into `insts[cur]`, so `shadow`
        // is older than that copy. `dyn_sync_shadow` brings it up to date when a new copy must
        // start from the old contents (rare: WSE2 locks its dynamic buffers with DISCARD or
        // NOOVERWRITE).
        bool shadow_stale = false;
    };
    std::unordered_map<std::uint64_t, BufferObj> buffers;

    struct TextureObj {
        int kind = 0;  // 0 2D, 1 Cube, 2 Volume
        std::uint32_t width = 1, height = 1, depth = 1, levels = 1, d3d_fmt = 21, usage = 0;
        VkFormat vk_fmt = VK_FORMAT_R8G8B8A8_UNORM;
        bool is_bc = false;
        VkImage img = VK_NULL_HANDLE;
        MemAlloc mem{};
        VkImageView view = VK_NULL_HANDLE;
        std::uint64_t view_uid = 0;  // names `view` in sampler set keys; never reused (`next_view_uid`)
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        std::uint64_t last_used_frame = 0;  // the frame whose draws last sampled it
        bool render_target = false;  // created with D3DUSAGE_RENDERTARGET: drawn into, then sampled
        bool can_blit_mips = false;  // created with TRANSFER_SRC + blittable format for vkCmdBlitImage mips
        bool mips_dirty = false;     // mip 0 was written since mips 1..(levels-1) were last generated
        bool depth_tex = false;      // D3DUSAGE_DEPTHSTENCIL: a depth image, drawn into, sampled as a shadow map
        bool force_rgba8 = false;    // A8/L8 RT promoted to RGBA8 after non-monochrome/blended use
        bool has_r8_draws = false;   // R8_UNORM RT has live draws since last full clear
    };
    // Ids of the depth textures sampled as shadow maps (not INTZ): few, so a draw checks its
    // samplers against them cheaply.
    std::vector<std::uint64_t> shadow_textures;

    // Render targets (R5b): `IDirect3DSurface9` objects the game draws into. A surface is a level
    // (and cube face) of a render-target texture, or a standalone render target / depth-stencil
    // surface with its own image (CreateRenderTarget / CreateDepthStencilSurface).
    struct SurfaceObj {
        std::uint64_t parent_tex = 0;
        std::uint32_t face = 0, level = 0;
        std::uint32_t width = 0, height = 0, d3d_fmt = 0, usage = 0;
        bool depth = false;
        std::uint32_t samples = 1U;  // >1: a multisampled render target or depth-stencil surface (MSAA)
        VkFormat vk_fmt = VK_FORMAT_UNDEFINED;
        VkImage img = VK_NULL_HANDLE;  // own image (standalone surfaces only)
        MemAlloc mem{};
        VkImageView view = VK_NULL_HANDLE;  // attachment view: the own image, or one level/face of the parent
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;  // own image only (a texture level uses the texture's)
        bool force_rgba8 = false;
        bool has_r8_draws = false;
    };
    std::unordered_map<std::uint64_t, SurfaceObj> surfaces;
    // What the current (or next) render pass draws into: `D3d9DrawState::render_target` and
    // `depth_stencil` (0 = backbuffer / auto depth, `kNoDepthStencil` = none).
    std::uint64_t active_rt = 0, active_ds = 0;
    // The open render pass's attachment formats and size (pipelines, viewports and clears use them).
    VkFormat rp_color_fmt = VK_FORMAT_R8G8B8A8_UNORM;
    bool rp_saturate = false;  // the active colour target is a UNORM format held in a float image
    VkFormat rp_depth_fmt = VK_FORMAT_UNDEFINED;
    std::uint32_t rp_samples = 1U;
    std::uint32_t rp_width = 0, rp_height = 0;
    std::int32_t rp_x = 0, rp_y = 0;  // where the target is in the pass's image (a tile of `tile_sheet`)
    // The small shadows under soldiers: a picture per soldier, 20 and more in some battle frames,
    // each a render pass of its own in D3D9. They are drawn into the tiles of one image in one pass
    // and copied to their textures when it ends (`end_render_pass_locked`).
    static constexpr std::uint32_t kTilesPerSide = 4U;
    static constexpr std::uint32_t kMaxTileSize = 512U;
    static constexpr std::uint32_t kMinTilesPerFrame = 3U;  // fewer in each recent frame: not worth the copies
    static constexpr std::uint64_t kRecentFrames = 120U;    // the game skips frames between updates of the shadows
    SurfaceObj tile_sheet{};
    std::vector<std::uint64_t> tiles;  // the open pass's tiles, in order: their textures (empty: an ordinary pass)
    float tile_clear = 0.0F;           // what the open pass cleared them to
    bool tiles_parked = false;         // the open pass is between two tiles: no target is being drawn into
    std::uint64_t tile_frame = 0U;     // the frame `tiles_now` counts
    std::uint32_t tiles_now = 0U;
    std::uint64_t busy_frame = 0U;     // the last frame with `kMinTilesPerFrame` of them (0: none yet)
    struct FbEntry {
        VkImageView color = VK_NULL_HANDLE, depth = VK_NULL_HANDLE;
        std::uint32_t width = 0, height = 0;
        VkFramebuffer fb = VK_NULL_HANDLE;
    };
    std::vector<FbEntry> target_fbs;  // framebuffers for targets other than the backbuffer
    std::unordered_map<std::uint32_t, bool> blendable_formats;  // VkFormat -> COLOR_ATTACHMENT_BLEND support
    std::unordered_map<std::uint32_t, std::uint8_t> blittable_formats;  // VkFormat -> bit0 blit, bit1 linear
    std::unordered_map<std::uint64_t, TextureObj> textures;

    struct VertexDeclObj {
        std::vector<D3d9VertexElement> elems;
        std::uint64_t hash = 0;
    };
    std::unordered_map<std::uint64_t, VertexDeclObj> decls;
    // The last layout `pos_layout_for` worked out (per draw, a layout changes rarely).
    const VertexDeclObj* pos_cache_decl = nullptr;
    std::uint64_t pos_cache_hash = 0;
    std::uint32_t pos_cache_stride = 0;
    bool pos_cache_ok = false;
    PositionStreamLayout pos_cache{};
    const PositionStreamLayout* pos_layout_for(const VertexDeclObj& d, std::uint32_t stride) {
        if (pos_cache_decl != &d || pos_cache_hash != d.hash || pos_cache_stride != stride) {
            pos_cache_decl = &d;
            pos_cache_hash = d.hash;
            pos_cache_stride = stride;
            pos_cache_ok = config.position_streams && position_stream_layout(d.elems, stride, pos_cache);
        }
        return pos_cache_ok ? &pos_cache : nullptr;
    }

    std::unordered_map<RenderPassKey, VkRenderPass, RenderPassKeyHash> render_passes;
    std::unordered_map<SamplerKey, VkSampler, SamplerKeyHash> sampler_cache;
    std::unordered_map<PipelineKey, VkPipeline, PipelineKeyHash> pipeline_cache_map;

    std::uint64_t frame_index = 1;
    VkPipeline bound_pipeline = VK_NULL_HANDLE;
    VkDescriptorSet bound_sampler_set = VK_NULL_HANDLE;
    bool has_bound_vp = false;
    VkViewport bound_vp{};
    bool has_bound_sci = false;
    VkRect2D bound_sci{};
    bool has_bound_bias = false;
    float bound_bias = 0.0F;
    float bound_slope = 0.0F;
    bool has_bound_blend = false;
    std::array<float, 4> bound_blend{};
    std::array<std::uint32_t, 2> bound_ubo_offs{UINT32_MAX, UINT32_MAX};
    std::array<VkBuffer, kDummyVertexBinding> bound_vbs{};
    std::array<VkDeviceSize, kDummyVertexBinding> bound_vb_offs{};
    bool bound_dummy_vb = false;
    VkBuffer bound_ib = VK_NULL_HANDLE;
    VkDeviceSize bound_ib_off = 0U;
    VkIndexType bound_ib_type = VK_INDEX_TYPE_UINT16;

    bool has_last_vs_ubo = false;
    bool has_last_ps_ubo = false;
    std::uint32_t last_vs_valid_c = 0U;
    std::uint32_t last_ps_valid_c = 0U;
    bool last_vs_valid_i = false;
    bool last_vs_valid_b = false;
    bool last_ps_valid_i = false;
    bool last_ps_valid_b = false;
    std::uint64_t last_vs_const_gen = 0U;
    std::uint64_t last_ps_const_gen = 0U;
    float last_vs_pf[4]{};
    float last_ps_pf[4]{};
    StageUboData last_vs_ubo{};
    StageUboData last_ps_ubo{};
    VkDeviceSize last_vs_off = 0U;
    VkDeviceSize last_ps_off = 0U;

    struct PendingDraw {
        bool active = false;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet sampler_set = VK_NULL_HANDLE;
        VkDeviceSize vs_off = 0U;
        VkDeviceSize ps_off = 0U;
        VkBuffer ib = VK_NULL_HANDLE;
        VkDeviceSize ib_off = 0U;
        VkIndexType ib_type = VK_INDEX_TYPE_UINT16;
        std::uint64_t vb_hash = 0U;
        std::int32_t base_vertex = 0;
        std::uint32_t first_index = 0U;
        std::uint32_t index_count = 0U;
        bool skinned = false;
    } pending_draw;

    // One-entry caches in `prepare_draw` for what consecutive draws repeat: the shader pair, the
    // pipeline for an unchanged key, and the sampler set for unchanged textures and samplers.
    // `draw_cache_gen` changes whenever what they could return changes (a texture view made or
    // destroyed, a shader id changed, the caches behind them cleared), which drops them.
    std::uint64_t draw_cache_gen = 1U;
    struct ShaderPairCache {
        std::uint64_t gen = 0, vs_id = 0, ps_id = 0, vs_hash = 0, ps_hash = 0;
        const CompiledShader* vs = nullptr;
        const CompiledShader* ps = nullptr;
    } last_shaders;
    struct DeclHit {
        std::uint64_t gen = 0, id = 0;
        const VertexDeclObj* decl = nullptr;
    } last_decl;
    struct BufHit {
        std::uint64_t gen = 0, id = 0;
        BufferObj* buf = nullptr;
    } last_ib_buf, last_vb0_buf;
    struct TexHit {
        std::uint64_t gen = 0, id = 0;
        TextureObj* tex = nullptr;
    };
    std::array<TexHit, kMaxSamplers> last_tex_hit{};
    std::uint64_t cached_sampler_cache_gen = 0U;
    std::uint64_t cached_sampler_gen = 0U;
    std::uint16_t cached_sampler_valid_mask = 0U;
    std::array<VkSampler, kMaxSamplers> cached_vk_samplers{};
    struct PipelineHit {
        std::uint64_t gen = 0;
        std::uint64_t state_gen = 0;
        std::uint32_t prim_type = 0;
        std::uint16_t present_mask = 0;
        std::uint16_t inst_mask = 0;
        VkFormat color_fmt = VK_FORMAT_UNDEFINED;
        VkFormat depth_fmt = VK_FORMAT_UNDEFINED;
        std::uint8_t alpha_func = 0;
        bool saturate = false;
        std::uint32_t samples = 1U;
        std::uint16_t vs_bool_mask = 0U, ps_bool_mask = 0U, ps_cmp_spec = 0U;
        std::uint64_t ps_hash = 0U;  // the pixel shader translation (a shadow-map variant has its own)
        PipelineKey key{};
        VkPipeline pip = VK_NULL_HANDLE;
        VkPipeline pre_pip = VK_NULL_HANDLE;
        bool pre_active = false;
    } last_pipeline;
    struct SamplerSetHit {
        std::uint64_t gen = 0, frame = 0, sampler_gen = 0;
        const void* vs = nullptr;
        const void* ps = nullptr;
        std::array<std::uint64_t, kMaxSamplers> textures{};
        std::array<D3d9SamplerState, kMaxSamplers> samplers{};
        VkDescriptorSet set = VK_NULL_HANDLE;
    } last_sampler_set;

    VulkanD3d9Backend::DrawStats draw_stats{};
    // Texture view names for sampler set keys (1-3: the dummy views).
    std::uint64_t next_view_uid = 16U;
    std::uint32_t retired_views_since_reset = 0U;
    static constexpr std::uint32_t kRetiredViewsPerPoolReset = 4096U;
    std::uint64_t etc2_cache_bytes = 0U;  // size of texture_cache_dir as last measured + this run's writes

    void reset_bound_state() noexcept {
        bound_pipeline = VK_NULL_HANDLE;
        bound_sampler_set = VK_NULL_HANDLE;
        has_bound_vp = false;
        has_bound_sci = false;
        has_bound_bias = false;
        has_bound_blend = false;
        bound_ubo_offs = {UINT32_MAX, UINT32_MAX};
        bound_vbs.fill(VK_NULL_HANDLE);
        bound_vb_offs.fill(0U);
        bound_dummy_vb = false;
        bound_ib = VK_NULL_HANDLE;
        bound_ib_off = 0U;
        has_last_vs_ubo = false;
        has_last_ps_ubo = false;
        last_vs_valid_c = 0U;
        last_ps_valid_c = 0U;
        last_vs_valid_i = false;
        last_vs_valid_b = false;
        last_ps_valid_i = false;
        last_ps_valid_b = false;
        last_vs_const_gen = 0U;
        last_ps_const_gen = 0U;
    }

    // A secondary command buffer of the current frame slot, begun inside render pass `rp`.
    VkCommandBuffer begin_secondary(VkRenderPass rp, VkFramebuffer fb) {
        FrameSlot& s = slots[cur_slot];
        if (s.sec_n == s.sec.size()) {
            VkCommandBufferAllocateInfo cbai{};
            cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            cbai.commandPool = h.command_pool;
            cbai.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
            cbai.commandBufferCount = 1U;
            VkCommandBuffer cb = VK_NULL_HANDLE;
            if (vk.allocate_cmd_buffers(h.device, &cbai, &cb) != VK_SUCCESS || cb == VK_NULL_HANDLE) return VK_NULL_HANDLE;
            s.sec.push_back(cb);
        }
        const VkCommandBuffer cb = s.sec[s.sec_n++];
        VkCommandBufferInheritanceInfo inh{};
        inh.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
        inh.renderPass = rp;
        inh.subpass = 0U;
        inh.framebuffer = fb;
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT | VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        bi.pInheritanceInfo = &inh;
        if (vk.begin_cmd_buffer(cb, &bi) != VK_SUCCESS) return VK_NULL_HANDLE;
        return cb;
    }

    // The depth pre-pass's copy of the prepared draw's state (`pre_pip` set).
    void record_pre_binds(const std::array<std::uint32_t, 2>& ubo_offs, std::uint16_t present_mask,
                          const std::array<VkBuffer, 16>& bufs, const std::array<VkDeviceSize, 16>& offs) {
        const VkCommandBuffer pc = pre_cmd;
        if (pre_b_pip != pre_pip) {
            vk.cmd_bind_pipeline(pc, VK_PIPELINE_BIND_POINT_GRAPHICS, pre_pip);
            pre_b_pip = pre_pip;
        }
        if (!pre_has_vp || std::memcmp(&pre_b_vp, &pre_vp, sizeof(pre_vp)) != 0) {
            vk.cmd_set_viewport(pc, 0U, 1U, &pre_vp);
            pre_b_vp = pre_vp;
            pre_has_vp = true;
        }
        if (!pre_has_sci || std::memcmp(&pre_b_sci, &pre_sci, sizeof(pre_sci)) != 0) {
            vk.cmd_set_scissor(pc, 0U, 1U, &pre_sci);
            pre_b_sci = pre_sci;
            pre_has_sci = true;
        }
        if (pre_use_bias && (!pre_has_bias || pre_b_bias != pre_bias || pre_b_slope != pre_slope)) {
            vk.cmd_set_depth_bias(pc, pre_bias, 0.0F, pre_slope);
            pre_b_bias = pre_bias;
            pre_b_slope = pre_slope;
            pre_has_bias = true;
        }
        if (pre_b_ubo != ubo_offs) {
            vk.cmd_bind_desc_sets(pc, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0U, 1U, &ubo_desc_set, 2U,
                                  ubo_offs.data());
            pre_b_ubo = ubo_offs;
        }
        for (std::uint16_t pm = present_mask; pm != 0U;) {
            const std::uint32_t s = static_cast<std::uint32_t>(std::countr_zero(pm));
            pm &= static_cast<std::uint16_t>(pm - 1U);
            if (pre_b_vbs[s] != bufs[s] || pre_b_vb_offs[s] != offs[s]) {
                vk.cmd_bind_vertex_buffers(pc, s, 1U, &bufs[s], &offs[s]);
                pre_b_vbs[s] = bufs[s];
                pre_b_vb_offs[s] = offs[s];
            }
        }
        if (!pre_b_dummy) {
            const VkDeviceSize zero_off = 0U;
            vk.cmd_bind_vertex_buffers(pc, kDummyVertexBinding, 1U, &dummy_vb, &zero_off);
            pre_b_dummy = true;
        }
    }
    void pre_draw_indexed(VkBuffer ib, VkDeviceSize ib_off, VkIndexType ib_type, std::uint32_t n,
                          std::uint32_t inst, std::uint32_t first, std::int32_t base) {
        if (pre_b_ib != ib || pre_b_ib_off != ib_off || pre_b_ib_type != ib_type) {
            vk.cmd_bind_index_buffer(pre_cmd, ib, ib_off, ib_type);
            pre_b_ib = ib;
            pre_b_ib_off = ib_off;
            pre_b_ib_type = ib_type;
        }
        vk.cmd_draw_indexed(pre_cmd, n, inst, first, base, 0U);
        ++pre_draw_count;
    }

    // The draw census around one draw (`census_row` is its kind).
    void census_begin() {
        census_q = UINT32_MAX;
        if (!config.draw_census || census_row == nullptr) return;
        FrameSlot& s = slots[cur_slot];
        if (s.occ_pool == VK_NULL_HANDLE || s.occ_n >= kCensusQueries) return;
        census_q = s.occ_n++;
        s.occ_rows[census_q] = census_row;
        vk.cmd_begin_query(frame_cmd, s.occ_pool, census_q, census_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0U);
    }
    void census_end(std::uint64_t tris) {
        if (!config.draw_census || census_row == nullptr) return;
        ++census_row->draws;
        census_row->tris += tris;
        if (census_q != UINT32_MAX) vk.cmd_end_query(frame_cmd, slots[cur_slot].occ_pool, census_q);
        census_q = UINT32_MAX;
    }

    void flush_pending_draw() noexcept {
        if (!pending_draw.active) return;
        pending_draw.active = false;
        // Test: half of each skinned mesh, to see what fewer triangles would bring. It looks broken.
        if ((perf_mode & 16U) != 0U && pending_draw.skinned) {
            pending_draw.index_count = std::max(pending_draw.index_count / 6U, 1U) * 3U;
        }
        if (bound_ib != pending_draw.ib || bound_ib_off != pending_draw.ib_off || bound_ib_type != pending_draw.ib_type) {
            vk.cmd_bind_index_buffer(frame_cmd, pending_draw.ib, pending_draw.ib_off, pending_draw.ib_type);
            bound_ib = pending_draw.ib;
            bound_ib_off = pending_draw.ib_off;
            bound_ib_type = pending_draw.ib_type;
        } else {
            ++draw_stats.state_binds_skipped;
        }
        vk.cmd_draw_indexed(frame_cmd, pending_draw.index_count, 1U, pending_draw.first_index, pending_draw.base_vertex, 0U);
        ++draw_stats.draws;
        const std::uint64_t tris = pending_draw.index_count / 3U;
        draw_stats.triangles += tris;
        if (pending_draw.skinned) {
            ++draw_stats.skinned_draws;
            draw_stats.skinned_triangles += tris;
        }
    }

    mutable std::mutex api_mutex;

    // Frame timing / FPS telemetry for on_frame_presented callback.
    bool fps_started = false;
    std::chrono::steady_clock::time_point fps_first_tp{};
    std::chrono::steady_clock::time_point fps_win_tp{};
    std::uint64_t presented_frames = 0;
    std::uint64_t fps_win_frames = 0;
    double last_inst_fps = 0.0;

    // R5b sharpening (RCAS), FXAA, and thermal/GPU timing telemetry.
    ThermalStatus thermal_status = ThermalStatus::None;
    bool timestamp_queries_supported = false;
    float timestamp_period_ns = 0.0F;
    bool frame_has_start_ts = false;
    bool pass_ts_open = false;
    // GPU work and post-pass gap ms per `pass_key`, plus pass count, summed over `pass_frames`
    // frames since the last `take_gpu_pass_summary()`.
    struct PassGpuStats {
        double work_ms = 0.0;
        double gap_ms = 0.0;
        std::uint32_t count = 0U;
    };
    std::map<std::uint32_t, PassGpuStats> pass_gpu_sum;
    // The last measured frame's passes in order ("gpu frame:" line): key, work ms, gap ms, draws.
    struct FramePass {
        std::uint32_t key = 0U;
        double work_ms = 0.0;
        double gap_ms = 0.0;
        std::uint32_t draws = 0U;
    };
    std::vector<FramePass> last_frame_passes;
    double last_frame_start_ms = 0.0;
    std::uint32_t pass_frames = 0U;
    double last_gpu_frame_ms = -1.0;
    double reported_gpu_ms = -1.0;
    double reported_frame_ms = 0.0;
    double reported_cpu_ms = 0.0;
    // present()'s own time over the current FPS window, and its averages over the last one.
    double win_present_ms_sum = 0.0;
    double win_fence_ms_sum = 0.0;
    double reported_present_ms = 0.0;
    double reported_fence_ms = 0.0;
    double last_frame_present_ms = 0.0;
    double last_frame_fence_ms = 0.0;
    double reported_win_lock_ms = -1.0;
    double reported_win_copy_ms = -1.0;
    double reported_win_post_ms = -1.0;
    double reported_shown_fps = -1.0;
    bool reported_present_thread = false;
    // Whether a blocked fence wait measures GPU work: not with a swapchain, whose submits also
    // wait for an acquired image (vsync), nor off Android.
    bool fence_timing_applies() const {
#ifdef __ANDROID__
        return android_path == AndroidPresentPath::native_window_cpu ||
               android_path == AndroidPresentPath::ahb_surface_control;
#else
        return false;
#endif
    }
    // Closes an FPS window of `win_s` seconds for the CPU-copy window writes.
    void roll_cpu_window_stats_locked(double win_s) {
#ifdef __ANDROID__
        if (android_path != AndroidPresentPath::native_window_cpu) {
            reported_win_lock_ms = reported_win_copy_ms = reported_win_post_ms = reported_shown_fps = -1.0;
            reported_present_thread = false;
            return;
        }
        CpuWindowStats s;
        {
            const std::lock_guard<std::mutex> lock(cpu_stats_m);
            s = cpu_stats;
            cpu_stats = CpuWindowStats{};
        }
        const double n = static_cast<double>(s.writes);
        reported_win_lock_ms = n > 0.0 ? s.lock_ms / n : 0.0;
        reported_win_copy_ms = n > 0.0 ? s.copy_ms / n : 0.0;
        reported_win_post_ms = n > 0.0 ? s.post_ms / n : 0.0;
        reported_shown_fps = win_s > 0.0 ? n / win_s : 0.0;
        reported_present_thread = static_cast<bool>(cpu_presenter);
#else
        (void)win_s;
#endif
    }
    bool has_last_present_tp = false;
    std::chrono::steady_clock::time_point last_present_tp{};
    // When the previous present() returned: the game thread's CPU work for a frame is the time
    // from there to the next present() call (waits for the GPU and the display are not work).
    bool has_last_present_end = false;
    std::chrono::steady_clock::time_point last_present_end_tp{};

    bool post_shaders_attempted = false;
    bool post_shaders_ok = false;
    std::string post_shader_status = "unused";
    VkShaderModule post_vs = VK_NULL_HANDLE;
    VkShaderModule post_rcas_fs = VK_NULL_HANDLE;
    VkShaderModule post_fxaa_fs = VK_NULL_HANDLE;
    VkShaderModule post_copy_fs = VK_NULL_HANDLE;
    VkDescriptorSetLayout post_dsl = VK_NULL_HANDLE;
    VkPipelineLayout post_pipeline_layout = VK_NULL_HANDLE;
    VkRenderPass post_rp = VK_NULL_HANDLE;
    // Compatible with `post_rp` (same single R8G8B8A8_UNORM attachment, 0 dependencies), ending in
    // PRESENT_SRC_KHR so the final post/overlay pass can draw straight into a swapchain image.
    VkRenderPass post_present_rp = VK_NULL_HANDLE;
    VkSampler post_sampler = VK_NULL_HANDLE;
    VkPipeline post_rcas_pip = VK_NULL_HANDLE;
    VkPipeline post_fxaa_pip = VK_NULL_HANDLE;
    VkPipeline post_copy_pip = VK_NULL_HANDLE;
    VkDescriptorPool post_desc_pool = VK_NULL_HANDLE;
    struct PostImg {
        VkImage img = VK_NULL_HANDLE;
        MemAlloc mem{};
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer fb = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkDescriptorSet ds = VK_NULL_HANDLE;
    };
    std::array<PostImg, 2> post_imgs{};
    VkDescriptorSet post_bb_ds = VK_NULL_HANDLE;
    struct DirectPresentTarget {
        VkImage img = VK_NULL_HANDLE;
        VkFramebuffer fb = VK_NULL_HANDLE;
        VkRenderPass rp = VK_NULL_HANDLE;
        std::uint32_t width = 0U;   // the swapchain image's own size
        std::uint32_t height = 0U;
        std::uint32_t rot = 0U;     // kPostVertex `rot`: the swapchain's pre-rotation
        bool wrote = false;
    };

    // R6 full-resolution procedural touch overlay & menu pinch-to-zoom pass. One ring per frame in
    // flight; whatever does not fit is cut off. With feathered (anti-aliased) shapes the worst
    // battle overlay (all 37 battle buttons at the largest size and button scale, labels on, the
    // orders wheel open) is about 34k vertices / 146k indices with the stock labels and 73k / 294k
    // with 14-character labels of the heaviest glyph on every button, which still fits here.
    static constexpr VkDeviceSize kOverlayVbBytes = 2048ULL * 1024ULL;  // 87381 vertices of 24 B
    static constexpr VkDeviceSize kOverlayIbBytes = 1536ULL * 1024ULL;  // 393216 indices
    struct OverlayVertex {
        float x, y, r, g, b, a;
    };
    bool overlay_attempted = false;
    bool overlay_ok = false;
    bool overlay_post_pip_attempted = false;
    bool post_zoom_attempted = false;
    VkShaderModule overlay_vs = VK_NULL_HANDLE;
    VkShaderModule overlay_fs = VK_NULL_HANDLE;
    VkShaderModule post_zoom_fs = VK_NULL_HANDLE;
    VkPipelineLayout overlay_pipeline_layout = VK_NULL_HANDLE;
    VkRenderPass overlay_rp = VK_NULL_HANDLE;
    VkPipeline overlay_pip = VK_NULL_HANDLE;
    VkPipeline overlay_post_pip = VK_NULL_HANDLE;  // `overlay_pip` for `post_rp`
    VkPipeline post_zoom_pip = VK_NULL_HANDLE;
    VkFramebuffer overlay_bb_fb = VK_NULL_HANDLE;
    std::array<VkFramebuffer, 2> overlay_post_fbs{VK_NULL_HANDLE, VK_NULL_HANDLE};
    std::array<RingBuf, kFramesInFlight> overlay_vb{};
    std::array<RingBuf, kFramesInFlight> overlay_ib{};
    GeometryFrame overlay_frame{};

#ifdef __ANDROID__
    enum class AndroidPresentPath { none, swapchain, ahb_surface_control, native_window_cpu };
    AndroidPresentPath android_path = AndroidPresentPath::none;
    ANativeWindow* active_window = nullptr;

    // Path A: VK_KHR_android_surface + VK_KHR_swapchain (System Vulkan).
    VkSurfaceKHR vk_surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat sc_format = VK_FORMAT_R8G8B8A8_UNORM;
    VkExtent2D sc_extent{0U, 0U};
    VkSurfaceTransformFlagBitsKHR sc_pre_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    // Pre-rotation: on a phone whose display is mounted portrait, the landscape frame is drawn
    // already turned (by the last post pass, `DirectPresentTarget::rot`) into a swapchain in the
    // display's own orientation, so the compositor does not rotate every frame. A frame that
    // cannot take that pass (a readback, a letterboxed back buffer) turns it off for the session
    // and the swapchain is rebuilt unrotated, as before.
    // Off until it is checked on a device: on the reference phone (OPPO Reno 11, Mali-G68,
    // 2026-12-05) the picture came out turned and squeezed into a 1080-pixel strip, with garbage
    // beside it, and no frame failed so the fallback never ran.
    bool prerotate_off = true;
    std::vector<VkImage> sc_images;
    std::vector<VkImageView> sc_views;
    std::vector<VkFramebuffer> sc_post_fbs;
    // Render-done semaphores, one per swapchain image: a present's wait on its semaphore is not
    // covered by any fence, so a semaphore is only known to be free again once its image comes
    // back from vkAcquireNextImageKHR (Vulkan's swapchain semaphore reuse rule).
    std::vector<VkSemaphore> sc_done_img;
    bool sc_dirty = false;
    // VK_SUBOPTIMAL_KHR also means "the surface is rotated and you did not pre-rotate": a landscape
    // game on a portrait-first phone gets it on every frame, because the swapchain asks for the
    // identity transform and lets the compositor rotate. Rebuilding then (with a device-wide wait)
    // fixes nothing and repeats every frame, so a suboptimal result only rebuilds the swapchain
    // when the surface's size or rotation changed since the swapchain was made.
    VkSurfaceTransformFlagBitsKHR sc_made_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    VkExtent2D sc_made_extent{0U, 0U};
    bool sc_check = false;
    std::uint32_t sc_check_wait = 0U;

    // Path B: Zero-copy AHardwareBuffer + ASurfaceControl (PanVK / Turnip).
    static constexpr std::size_t kAhbRingSize = 3U;
    struct AhbSlot {
        AHardwareBuffer* ahb = nullptr;
        VkImage img = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
    };
    std::array<AhbSlot, kAhbRingSize> ahb_slots{};
    std::size_t ahb_slot_idx = 0U;
    std::uint32_t ahb_width = 0U;
    std::uint32_t ahb_height = 0U;
    ASurfaceControl* ahb_surface_control = nullptr;

    // Path C: Universal CPU readback + ANativeWindow_lock fallback (`cpu_rb` and the presenter
    // thread, below).

    static void compute_letterbox_rect(std::int32_t src_w, std::int32_t src_h,
                                       std::int32_t dst_w, std::int32_t dst_h,
                                       std::int32_t& out_x, std::int32_t& out_y,
                                       std::int32_t& out_w, std::int32_t& out_h) noexcept {
        if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
            out_x = 0;
            out_y = 0;
            out_w = std::max<std::int32_t>(1, dst_w);
            out_h = std::max<std::int32_t>(1, dst_h);
            return;
        }
        const std::int64_t lhs = static_cast<std::int64_t>(dst_w) * src_h;
        const std::int64_t rhs = static_cast<std::int64_t>(dst_h) * src_w;
        if (lhs > rhs) {
            out_h = dst_h;
            out_w = static_cast<std::int32_t>(std::max<std::int64_t>(1, rhs / src_h));
            out_x = (dst_w - out_w) / 2;
            out_y = 0;
        } else {
            out_w = dst_w;
            out_h = static_cast<std::int32_t>(std::max<std::int64_t>(1, lhs / src_w));
            out_x = 0;
            out_y = (dst_h - out_h) / 2;
        }
    }

    void destroy_swapchain_views_locked() noexcept {
        for (VkFramebuffer& fb : sc_post_fbs) {
            if (fb != VK_NULL_HANDLE && h.device != VK_NULL_HANDLE && vk.destroy_framebuffer != nullptr) {
                vk.destroy_framebuffer(h.device, fb, nullptr);
            }
        }
        sc_post_fbs.clear();
        for (VkImageView& v : sc_views) {
            if (v != VK_NULL_HANDLE && h.device != VK_NULL_HANDLE && vk.destroy_image_view != nullptr) {
                vk.destroy_image_view(h.device, v, nullptr);
            }
        }
        sc_views.clear();
    }

    bool ensure_swapchain_post_fbs_locked() {
        if (swapchain == VK_NULL_HANDLE || sc_images.empty() ||
            sc_extent.width == 0U || sc_extent.height == 0U) {
            return false;
        }
        // Only draw straight into the swapchain when its format matches `post_present_rp`
        // (R8G8B8A8_UNORM, avoiding BGRA/sRGB mismatch or colour shift). A pre-rotated swapchain
        // is drawn turned by the same pass (`sc_rot()`).
        if (sc_format != VK_FORMAT_R8G8B8A8_UNORM) return false;
        if (!init_postfx_locked() || post_present_rp == VK_NULL_HANDLE) return false;
        if (sc_post_fbs.size() == sc_images.size() && !sc_post_fbs.empty()) return true;

        destroy_swapchain_views_locked();
        sc_views.assign(sc_images.size(), VK_NULL_HANDLE);
        sc_post_fbs.assign(sc_images.size(), VK_NULL_HANDLE);
        for (std::size_t i = 0; i < sc_images.size(); ++i) {
            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = sc_images[i];
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = sc_format;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
            if (vk.create_image_view(h.device, &ivci, nullptr, &sc_views[i]) != VK_SUCCESS ||
                sc_views[i] == VK_NULL_HANDLE) {
                destroy_swapchain_views_locked();
                return false;
            }
            VkFramebufferCreateInfo fbci{};
            fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fbci.renderPass = post_present_rp;
            fbci.attachmentCount = 1U;
            fbci.pAttachments = &sc_views[i];
            fbci.width = sc_extent.width;
            fbci.height = sc_extent.height;
            fbci.layers = 1U;
            if (vk.create_framebuffer(h.device, &fbci, nullptr, &sc_post_fbs[i]) != VK_SUCCESS ||
                sc_post_fbs[i] == VK_NULL_HANDLE) {
                destroy_swapchain_views_locked();
                return false;
            }
        }
        return true;
    }

    void destroy_swapchain_only_locked() noexcept {
        destroy_swapchain_views_locked();
        if (swapchain != VK_NULL_HANDLE && h.device != VK_NULL_HANDLE && vk.destroy_swapchain != nullptr) {
            vk.destroy_swapchain(h.device, swapchain, nullptr);
        }
        swapchain = VK_NULL_HANDLE;
        sc_images.clear();
        destroy_done_semaphores_locked();
        sc_extent = {0U, 0U};
        sc_pre_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        sc_dirty = false;
        sc_check = false;
    }

    void destroy_done_semaphores_locked() noexcept {
        for (VkSemaphore& sem : sc_done_img) {
            if (sem != VK_NULL_HANDLE && h.device != VK_NULL_HANDLE && vk.destroy_semaphore != nullptr) {
                vk.destroy_semaphore(h.device, sem, nullptr);
            }
        }
        sc_done_img.clear();
    }

    // kPostVertex `rot` for the swapchain's pre-transform: 0 identity, 1/2/3 = 90/180/270.
    [[nodiscard]] std::uint32_t sc_rot() const noexcept {
        switch (sc_pre_transform) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: return 1U;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: return 2U;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: return 3U;
        default: return 0U;
        }
    }

    // The swapchain's size as the frame sees it (landscape): its images are stored turned by
    // 90 or 270 degrees when pre-rotated.
    [[nodiscard]] VkExtent2D sc_frame_extent() const noexcept {
        const std::uint32_t r = sc_rot();
        return (r == 1U || r == 3U) ? VkExtent2D{sc_extent.height, sc_extent.width} : sc_extent;
    }

    // Whether the surface changed size or rotation since the swapchain was made (see sc_check).
    [[nodiscard]] bool surface_changed_locked() {
        VkSurfaceCapabilitiesKHR caps{};
        if (vk.get_phys_surface_caps == nullptr ||
            vk.get_phys_surface_caps(h.physical_device, vk_surface, &caps) != VK_SUCCESS) {
            return true;
        }
        if (caps.currentTransform != sc_made_transform) return true;
        return caps.currentExtent.width != sc_made_extent.width || caps.currentExtent.height != sc_made_extent.height;
    }

    void destroy_ahb_ring_locked() noexcept {
        // Queued frames may still write these images, and pending entries name their slots.
        if (gpu_ready && h.device != VK_NULL_HANDLE && vk.device_wait_idle != nullptr) (void)vk.device_wait_idle(h.device);
        ahb_pending_count = 0;
        if (ahb_surface_control != nullptr) {
            if (ASurfaceTransaction* tx = ASurfaceTransaction_create()) {
                ASurfaceTransaction_setVisibility(tx, ahb_surface_control, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
                ASurfaceTransaction_reparent(tx, ahb_surface_control, nullptr);
                ASurfaceTransaction_apply(tx);
                ASurfaceTransaction_delete(tx);
            }
            ASurfaceControl_release(ahb_surface_control);
            ahb_surface_control = nullptr;
        }
        for (AhbSlot& s : ahb_slots) {
            if (s.img != VK_NULL_HANDLE && h.device != VK_NULL_HANDLE && vk.destroy_image != nullptr) {
                vk.destroy_image(h.device, s.img, nullptr);
            }
            if (s.mem != VK_NULL_HANDLE && h.device != VK_NULL_HANDLE && vk.free_memory != nullptr) {
                vk.free_memory(h.device, s.mem, nullptr);
            }
            if (s.ahb != nullptr) {
                AHardwareBuffer_release(s.ahb);
            }
            s = AhbSlot{};
        }
        ahb_slot_idx = 0U;
        ahb_width = 0U;
        ahb_height = 0U;
    }

    void teardown_android_presentation_locked() noexcept {
        if (gpu_ready && h.device != VK_NULL_HANDLE && vk.device_wait_idle != nullptr) {
            (void)vk.device_wait_idle(h.device);
        }
        destroy_swapchain_only_locked();
        for (FrameSlot& s : slots) {
            if (s.sc_acquire != VK_NULL_HANDLE && h.device != VK_NULL_HANDLE && vk.destroy_semaphore != nullptr) {
                vk.destroy_semaphore(h.device, s.sc_acquire, nullptr);
            }
            s.sc_acquire = VK_NULL_HANDLE;
        }
        if (vk_surface != VK_NULL_HANDLE && h.instance != VK_NULL_HANDLE && vk.destroy_surface != nullptr) {
            vk.destroy_surface(h.instance, vk_surface, nullptr);
        }
        vk_surface = VK_NULL_HANDLE;
        destroy_ahb_ring_locked();
        destroy_cpu_readback_locked();
        android_path = AndroidPresentPath::none;
    }

    bool create_swapchain_for_surface_locked() {
        if (vk_surface == VK_NULL_HANDLE || vk.get_phys_surface_caps == nullptr ||
            vk.get_phys_surface_formats == nullptr || vk.create_swapchain == nullptr ||
            vk.get_swapchain_images == nullptr) {
            return false;
        }
        VkSurfaceCapabilitiesKHR caps{};
        if (vk.get_phys_surface_caps(h.physical_device, vk_surface, &caps) != VK_SUCCESS) {
            return false;
        }
        if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0U) {
            report.missing_features.push_back("swapchain lacks TRANSFER_DST_BIT");
            return false;
        }

        std::uint32_t fmt_cnt = 0U;
        if (vk.get_phys_surface_formats(h.physical_device, vk_surface, &fmt_cnt, nullptr) != VK_SUCCESS ||
            fmt_cnt == 0U) {
            return false;
        }
        std::vector<VkSurfaceFormatKHR> fmts(fmt_cnt);
        if (vk.get_phys_surface_formats(h.physical_device, vk_surface, &fmt_cnt, fmts.data()) != VK_SUCCESS ||
            fmt_cnt == 0U) {
            return false;
        }
        fmts.resize(fmt_cnt);
        VkSurfaceFormatKHR chosen_fmt = fmts[0];
        for (const VkSurfaceFormatKHR& f : fmts) {
            if (f.format == VK_FORMAT_R8G8B8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                chosen_fmt = f;
                break;
            }
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                chosen_fmt = f;
            }
        }

        VkExtent2D extent = caps.currentExtent;
        if (extent.width == UINT32_MAX || extent.height == UINT32_MAX || extent.width == 0U || extent.height == 0U) {
            const std::uint32_t ww = active_window != nullptr
                                         ? static_cast<std::uint32_t>(std::max<std::int32_t>(1, ANativeWindow_getWidth(active_window)))
                                         : bb_width;
            const std::uint32_t wh = active_window != nullptr
                                         ? static_cast<std::uint32_t>(std::max<std::int32_t>(1, ANativeWindow_getHeight(active_window)))
                                         : bb_height;
            extent.width = std::clamp(ww, caps.minImageExtent.width, caps.maxImageExtent.width);
            extent.height = std::clamp(wh, caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        if (extent.width == 0U || extent.height == 0U) return false;

        std::uint32_t img_count = std::max<std::uint32_t>(caps.minImageCount, (perf_mode & 32U) != 0U ? 5U : 3U);
        if (caps.maxImageCount > 0U && img_count > caps.maxImageCount) {
            img_count = caps.maxImageCount;
        }

        VkSurfaceTransformFlagBitsKHR pre_transform = caps.currentTransform;
        const bool turned = caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
                            caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ||
                            caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
        // Pre-rotate only where the last post pass can draw straight into an RGBA8 swapchain.
        const bool prerotate = turned && !prerotate_off && (caps.supportedTransforms & caps.currentTransform) != 0U &&
                               chosen_fmt.format == VK_FORMAT_R8G8B8A8_UNORM && init_postfx_locked() &&
                               post_present_rp != VK_NULL_HANDLE && post_copy_pip != VK_NULL_HANDLE;
        if (!prerotate && (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0U) {
            pre_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        }
        // currentExtent is the frame's (landscape) size; a 90/270 pre-rotated swapchain stores
        // its images in the display's own orientation.
        if (prerotate && caps.currentTransform != VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR) {
            std::swap(extent.width, extent.height);
            if (extent.width < caps.minImageExtent.width || extent.width > caps.maxImageExtent.width ||
                extent.height < caps.minImageExtent.height || extent.height > caps.maxImageExtent.height) {
                std::swap(extent.width, extent.height);
                pre_transform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0U
                                    ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                    : caps.currentTransform;
            }
        }

        VkCompositeAlphaFlagBitsKHR comp_alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) != 0U) {
            comp_alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        } else if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) != 0U) {
            comp_alpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        } else if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0U) {
            comp_alpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
        } else if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR) != 0U) {
            comp_alpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
        }

        VkSwapchainKHR old_sc = swapchain;
        VkSwapchainCreateInfoKHR sci{};
        sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        sci.surface = vk_surface;
        sci.minImageCount = img_count;
        sci.imageFormat = chosen_fmt.format;
        sci.imageColorSpace = chosen_fmt.colorSpace;
        sci.imageExtent = extent;
        sci.imageArrayLayers = 1U;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sci.preTransform = pre_transform;
        sci.compositeAlpha = comp_alpha;
        sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        sci.clipped = VK_TRUE;
        sci.oldSwapchain = old_sc;

        VkSwapchainKHR next_sc = VK_NULL_HANDLE;
        const VkResult r = vk.create_swapchain(h.device, &sci, nullptr, &next_sc);
        // Views and framebuffers reference `old_sc`'s images; destroy them before `old_sc`.
        destroy_swapchain_views_locked();
        if (old_sc != VK_NULL_HANDLE && vk.destroy_swapchain != nullptr) {
            vk.destroy_swapchain(h.device, old_sc, nullptr);
        }
        swapchain = VK_NULL_HANDLE;
        sc_images.clear();
        if (r != VK_SUCCESS || next_sc == VK_NULL_HANDLE) {
            report.missing_features.push_back("vkCreateSwapchainKHR failed (" + std::to_string(static_cast<int>(r)) + ")");
            return false;
        }

        std::uint32_t sc_cnt = 0U;
        if (vk.get_swapchain_images(h.device, next_sc, &sc_cnt, nullptr) != VK_SUCCESS || sc_cnt == 0U) {
            vk.destroy_swapchain(h.device, next_sc, nullptr);
            return false;
        }
        sc_images.resize(sc_cnt);
        if (vk.get_swapchain_images(h.device, next_sc, &sc_cnt, sc_images.data()) != VK_SUCCESS || sc_cnt == 0U) {
            sc_images.clear();
            vk.destroy_swapchain(h.device, next_sc, nullptr);
            return false;
        }
        sc_images.resize(sc_cnt);
        // Every caller waited for the device first, so the old images' presents are done.
        destroy_done_semaphores_locked();
        VkSemaphoreCreateInfo done_ci{};
        done_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        sc_done_img.assign(sc_cnt, VK_NULL_HANDLE);
        for (VkSemaphore& sem : sc_done_img) {
            if (vk.create_semaphore(h.device, &done_ci, nullptr, &sem) != VK_SUCCESS) {
                sem = VK_NULL_HANDLE;
                destroy_done_semaphores_locked();
                sc_images.clear();
                vk.destroy_swapchain(h.device, next_sc, nullptr);
                return false;
            }
        }
        swapchain = next_sc;
        sc_format = chosen_fmt.format;
        sc_extent = extent;
        sc_pre_transform = pre_transform;
        sc_made_transform = caps.currentTransform;
        sc_made_extent = caps.currentExtent;
        sc_dirty = false;
        sc_check = false;
        return true;
    }

    bool setup_swapchain_locked() {
        if (active_window == nullptr || vk.create_android_surface == nullptr || vk.destroy_surface == nullptr ||
            vk.get_phys_surface_support == nullptr || vk.create_semaphore == nullptr ||
            vk.destroy_semaphore == nullptr || vk.acquire_next_image == nullptr || vk.queue_present == nullptr) {
            report.missing_features.push_back("missing Android WSI/swapchain procs");
            return false;
        }
        VkAndroidSurfaceCreateInfoKHR asci{};
        asci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
        asci.window = active_window;
        const VkResult sr = vk.create_android_surface(h.instance, &asci, nullptr, &vk_surface);
        if (sr != VK_SUCCESS || vk_surface == VK_NULL_HANDLE) {
            vk_surface = VK_NULL_HANDLE;
            report.missing_features.push_back("vkCreateAndroidSurfaceKHR failed (" +
                                              std::to_string(static_cast<int>(sr)) + ")");
            return false;
        }
        VkBool32 supported = VK_FALSE;
        if (vk.get_phys_surface_support(h.physical_device, h.graphics_queue_family, vk_surface, &supported) !=
                VK_SUCCESS ||
            supported != VK_TRUE) {
            teardown_android_presentation_locked();
            report.missing_features.push_back("graphics queue lacks surface present support");
            return false;
        }
        VkSemaphoreCreateInfo sem_ci{};
        sem_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        for (FrameSlot& s : slots) {
            if (vk.create_semaphore(h.device, &sem_ci, nullptr, &s.sc_acquire) != VK_SUCCESS) {
                teardown_android_presentation_locked();
                return false;
            }
        }
        if (!create_swapchain_for_surface_locked()) {
            teardown_android_presentation_locked();
            return false;
        }
        return true;
    }

    bool setup_ahb_surface_control_locked() {
        if (active_window == nullptr || !h.ahb_external_memory || vk.get_ahb_props == nullptr ||
            bb_width == 0U || bb_height == 0U) {
            return false;
        }
        destroy_ahb_ring_locked();

        ahb_surface_control = ASurfaceControl_createFromWindow(active_window, "WSE2-R5");
        if (ahb_surface_control == nullptr) {
            report.missing_features.push_back("ASurfaceControl_createFromWindow failed -> ANativeWindow_lock");
            return false;
        }

        for (std::size_t i = 0; i < kAhbRingSize; ++i) {
            AhbSlot& slot = ahb_slots[i];
            AHardwareBuffer_Desc desc{};
            desc.width = bb_width;
            desc.height = bb_height;
            desc.layers = 1U;
            desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
            desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                         AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
                         AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
            if (AHardwareBuffer_allocate(&desc, &slot.ahb) != 0 || slot.ahb == nullptr) {
                desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER;
                if (AHardwareBuffer_allocate(&desc, &slot.ahb) != 0 || slot.ahb == nullptr) {
                    report.missing_features.push_back("AHardwareBuffer_allocate failed -> ANativeWindow_lock");
                    destroy_ahb_ring_locked();
                    return false;
                }
            }

            VkAndroidHardwareBufferFormatPropertiesANDROID fmt_props{};
            fmt_props.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID;
            VkAndroidHardwareBufferPropertiesANDROID ahb_props{};
            ahb_props.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
            ahb_props.pNext = &fmt_props;
            const VkResult pr = vk.get_ahb_props(h.device, slot.ahb, &ahb_props);
            if (pr != VK_SUCCESS || ahb_props.allocationSize == 0U || ahb_props.memoryTypeBits == 0U) {
                report.missing_features.push_back("vkGetAndroidHardwareBufferPropertiesANDROID failed (" +
                                                  std::to_string(static_cast<int>(pr)) + ") -> ANativeWindow_lock");
                destroy_ahb_ring_locked();
                return false;
            }

            slot.fmt = (fmt_props.format != VK_FORMAT_UNDEFINED) ? fmt_props.format : VK_FORMAT_R8G8B8A8_UNORM;
            VkExternalMemoryImageCreateInfo ext_img{};
            ext_img.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
            ext_img.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;

            // Match AHB usage bits (`GPU_SAMPLED_IMAGE | GPU_FRAMEBUFFER | COMPOSER_OVERLAY`)
            // per Vulkan AHB VUID-VkImageCreateInfo-pNext-02396 so Mali/PanVK Gralloc AFBC/tiling
            // negotiation agrees between Vulkan and SurfaceFlinger (R5c).
            VkImageCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            ici.pNext = &ext_img;
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = slot.fmt;
            ici.extent = {bb_width, bb_height, 1U};
            ici.mipLevels = 1U;
            ici.arrayLayers = 1U;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            VkResult ir = vk.create_image(h.device, &ici, nullptr, &slot.img);
            if (ir != VK_SUCCESS || slot.img == VK_NULL_HANDLE) {
                ici.tiling = VK_IMAGE_TILING_LINEAR;
                ir = vk.create_image(h.device, &ici, nullptr, &slot.img);
            }
            if (ir != VK_SUCCESS || slot.img == VK_NULL_HANDLE) {
                report.missing_features.push_back("vkCreateImage(AHB) failed (" +
                                                  std::to_string(static_cast<int>(ir)) + ") -> ANativeWindow_lock");
                destroy_ahb_ring_locked();
                return false;
            }

            std::uint32_t mem_type = alloc.find_memory_type(ahb_props.memoryTypeBits, 0U,
                                                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (mem_type == UINT32_MAX) {
                for (std::uint32_t bit = 0; bit < 32U; ++bit) {
                    if ((ahb_props.memoryTypeBits & (1U << bit)) != 0U) {
                        mem_type = bit;
                        break;
                    }
                }
            }
            if (mem_type == UINT32_MAX) {
                report.missing_features.push_back("no memoryType for AHB import -> ANativeWindow_lock");
                destroy_ahb_ring_locked();
                return false;
            }

            VkImportAndroidHardwareBufferInfoANDROID import_info{};
            import_info.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
            import_info.buffer = slot.ahb;

            VkMemoryDedicatedAllocateInfo ded_info{};
            ded_info.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
            ded_info.pNext = &import_info;
            ded_info.image = slot.img;

            VkMemoryAllocateInfo mai{};
            mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mai.pNext = &ded_info;
            mai.allocationSize = ahb_props.allocationSize;
            mai.memoryTypeIndex = mem_type;

            const VkResult ar = vk.allocate_memory(h.device, &mai, nullptr, &slot.mem);
            if (ar != VK_SUCCESS || slot.mem == VK_NULL_HANDLE ||
                vk.bind_image_memory(h.device, slot.img, slot.mem, 0U) != VK_SUCCESS) {
                report.missing_features.push_back("vkAllocateMemory/Bind(AHB) failed (" +
                                                  std::to_string(static_cast<int>(ar)) + ") -> ANativeWindow_lock");
                destroy_ahb_ring_locked();
                return false;
            }
        }
        ahb_width = bb_width;
        ahb_height = bb_height;
        ahb_slot_idx = 0U;
        return true;
    }

    void setup_android_presentation_locked() {
        teardown_android_presentation_locked();
        if (!gpu_ready || active_window == nullptr) return;

        // Tier 1: System Vulkan WSI (VK_KHR_android_surface + VK_KHR_swapchain).
        if (h.probe.presentation_path == PresentationPath::android_surface_wsi &&
            h.probe.swapchain_extension_enabled) {
            if (setup_swapchain_locked()) {
                android_path = AndroidPresentPath::swapchain;
                report.presentation_path = "android_surface_wsi(swapchain)";
                return;
            }
        }

        // Tier 2: Zero-copy AHardwareBuffer + ASurfaceControl (PanVK / Turnip), opt-in: see
        // `VulkanD3d9Config::custom_driver_shared_buffers`.
        if (!config.custom_driver_shared_buffers && h.ahb_external_memory) {
            report.missing_features.push_back("shared AHardwareBuffer frames off for custom drivers -> ANativeWindow_lock");
        } else if (h.ahb_external_memory && vk.get_ahb_props != nullptr) {
            if (setup_ahb_surface_control_locked()) {
                android_path = AndroidPresentPath::ahb_surface_control;
                report.presentation_path = "offscreen_hardware_buffer_bridge(ahb+ASurfaceControl)";
                return;
            }
        } else if (h.probe.presentation_path == PresentationPath::offscreen_hardware_buffer_bridge) {
            report.missing_features.push_back(
                "VK_ANDROID_external_memory_android_hardware_buffer unavailable -> ANativeWindow_lock");
        }

        // Tier 3: Universal CPU readback + ANativeWindow_lock fallback.
        android_path = AndroidPresentPath::native_window_cpu;
        report.presentation_path = "native_window_cpu_fallback(ANativeWindow_lock)";
    }

    bool present_to_android_locked(std::vector<std::uint8_t>* out_rgba8) {
        if (active_window == nullptr || android_path == AndroidPresentPath::none) return false;
        last_output_w = bb_width;  // the CPU copy sets its own
        last_output_h = bb_height;

        const VkDeviceSize rb_bytes = static_cast<VkDeviceSize>(bb_width) * bb_height * 4U;

        if (android_path == AndroidPresentPath::swapchain) {
            // A suboptimal result: look at the surface at most every 30 frames (see sc_check).
            if (sc_check && !sc_dirty && swapchain != VK_NULL_HANDLE) {
                if (sc_check_wait == 0U) {
                    sc_check = false;
                    sc_check_wait = 30U;
                    if (surface_changed_locked()) sc_dirty = true;
                } else {
                    --sc_check_wait;
                }
            }
            if (sc_dirty || swapchain == VK_NULL_HANDLE) {
                if (vk.device_wait_idle != nullptr) {
                    note_vk_result_locked("vkDeviceWaitIdle(recreate)", vk.device_wait_idle(h.device));
                    if (!gpu_ready) return false;
                }
                if (!create_swapchain_for_surface_locked()) {
                    // Fall back to CPU window upload if swapchain cannot be recreated.
                    teardown_android_presentation_locked();
                    android_path = AndroidPresentPath::native_window_cpu;
                    report.presentation_path = "native_window_cpu_fallback(ANativeWindow_lock)";
                    return present_to_android_locked(out_rgba8);
                }
            }

            std::uint32_t img_idx = 0U;
            // Acquire semaphores go per frame slot, render-done ones per swapchain image.
            const VkSemaphore acquire_sem = slots[cur_slot].sc_acquire;
            const auto acquire_t0 = std::chrono::steady_clock::now();
            VkResult ar = vk.acquire_next_image(h.device, swapchain, 1'000'000'000ULL,
                                                acquire_sem, VK_NULL_HANDLE, &img_idx);
            if (ar == VK_ERROR_OUT_OF_DATE_KHR) {
                if (vk.device_wait_idle != nullptr) {
                    note_vk_result_locked("vkDeviceWaitIdle(acquire)", vk.device_wait_idle(h.device));
                    if (!gpu_ready) return false;
                }
                if (!create_swapchain_for_surface_locked()) return true;
                ar = vk.acquire_next_image(h.device, swapchain, 1'000'000'000ULL,
                                           acquire_sem, VK_NULL_HANDLE, &img_idx);
            }
            if ((ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) || img_idx >= sc_images.size()) {
                note_vk_result_locked("vkAcquireNextImageKHR", ar);
                if (ar == VK_ERROR_DEVICE_LOST) return false;
                if (ar == VK_ERROR_SURFACE_LOST_KHR) teardown_android_presentation_locked();
                return true;
            }
            if (ar == VK_SUBOPTIMAL_KHR) sc_check = true;
            wsi_acquire_ms += ms_since(acquire_t0);
            ++wsi_frames;
            wsi_images = static_cast<std::uint32_t>(sc_images.size());
            const VkSemaphore done_sem = sc_done_img[img_idx];  // same size as sc_images

            if (!ensure_frame_recording()) return false;
            flush_pending_draw();
            end_render_pass_locked();
            VkImage src_img = bb_img;
            VkImageLayout src_layout = bb_layout;
            const bool do_rb = (out_rgba8 != nullptr) && ensure_readback(rb_bytes, &last_error);

            const VkExtent2D frame_ext = sc_frame_extent();
            std::int32_t dst_x = 0, dst_y = 0, dst_w = 0, dst_h = 0;
            compute_letterbox_rect(static_cast<std::int32_t>(bb_width), static_cast<std::int32_t>(bb_height),
                                   static_cast<std::int32_t>(frame_ext.width), static_cast<std::int32_t>(frame_ext.height),
                                   dst_x, dst_y, dst_w, dst_h);
            const bool letterboxed = (dst_x > 0 || dst_y > 0 ||
                                      static_cast<std::uint32_t>(dst_w) < frame_ext.width ||
                                      static_cast<std::uint32_t>(dst_h) < frame_ext.height);

            // Fast path: draw the final post/overlay pass straight into the swapchain image when
            // no readback or scaling/letterboxing is needed and the swapchain is 1:1 RGBA8 identity.
            DirectPresentTarget direct{};
            if (!do_rb && !letterboxed && bb_layout != VK_IMAGE_LAYOUT_UNDEFINED &&
                frame_ext.width == bb_width && frame_ext.height == bb_height &&
                ensure_swapchain_post_fbs_locked() &&
                img_idx < sc_post_fbs.size() && sc_post_fbs[img_idx] != VK_NULL_HANDLE) {
                direct.img = sc_images[img_idx];
                direct.fb = sc_post_fbs[img_idx];
                direct.rp = post_present_rp;
                direct.width = sc_extent.width;
                direct.height = sc_extent.height;
                direct.rot = sc_rot();
            }

            run_postfx_passes_locked(src_img, src_layout, direct.fb != VK_NULL_HANDLE ? &direct : nullptr);
            if (sc_rot() != 0U && !direct.wrote && !prerotate_off) {
                // The copy below cannot turn the picture: this frame shows unturned, and the
                // swapchain is rebuilt without pre-rotation for the rest of the session.
                prerotate_off = true;
                sc_dirty = true;
                report.missing_features.push_back("pre-rotated swapchain off (frame without direct pass)");
            }

            if (direct.wrote) {
                // Swapchain image is already in PRESENT_SRC_KHR via `post_present_rp`.
                const auto submit_t0 = std::chrono::steady_clock::now();
                if (!submit_frame_locked(acquire_sem, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, done_sem, false)) {
                    return false;
                }
                wsi_submit_ms += ms_since(submit_t0);
            } else {
                std::array<VkImageMemoryBarrier, 2> pre_bars{};
                pre_bars[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                pre_bars[0].oldLayout = src_layout;
                pre_bars[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                pre_bars[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre_bars[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre_bars[0].image = src_img;
                pre_bars[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                pre_bars[0].srcAccessMask =
                    (src_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0U;
                pre_bars[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

                pre_bars[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                pre_bars[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                pre_bars[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                pre_bars[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre_bars[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre_bars[1].image = sc_images[img_idx];
                pre_bars[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                pre_bars[1].srcAccessMask = 0U;
                pre_bars[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

                // TRANSFER is in the first scope so the swapchain image's layout change waits for
                // the acquire semaphore (waited at TRANSFER below).
                vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr,
                                        2U, pre_bars.data());

                if (do_rb) {
                    VkBufferImageCopy cpy{};
                    cpy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                    cpy.imageExtent = {bb_width, bb_height, 1U};
                    vk.cmd_copy_image_to_buffer(frame_cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                readback_buf, 1U, &cpy);
                }

                if (letterboxed && vk.cmd_clear_color_image != nullptr) {
                    VkClearColorValue black{};
                    black.float32[0] = 0.0F;
                    black.float32[1] = 0.0F;
                    black.float32[2] = 0.0F;
                    black.float32[3] = 1.0F;
                    VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                    vk.cmd_clear_color_image(frame_cmd, sc_images[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                             &black, 1U, &rng);
                    VkImageMemoryBarrier clr_bar{};
                    clr_bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    clr_bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    clr_bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    clr_bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    clr_bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    clr_bar.image = sc_images[img_idx];
                    clr_bar.subresourceRange = rng;
                    clr_bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    clr_bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                            0U, 0U, nullptr, 0U, nullptr, 1U, &clr_bar);
                }

                if (!letterboxed && static_cast<std::uint32_t>(dst_w) == bb_width &&
                    static_cast<std::uint32_t>(dst_h) == bb_height && sc_format == VK_FORMAT_R8G8B8A8_UNORM &&
                    vk.cmd_copy_image != nullptr) {
                    VkImageCopy ic{};
                    ic.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                    ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                    ic.extent = {bb_width, bb_height, 1U};
                    vk.cmd_copy_image(frame_cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                      sc_images[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &ic);
                } else if (vk.cmd_blit_image != nullptr) {
                    VkImageBlit bl{};
                    bl.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                    bl.srcOffsets[0] = {0, 0, 0};
                    bl.srcOffsets[1] = {static_cast<std::int32_t>(bb_width), static_cast<std::int32_t>(bb_height), 1};
                    bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                    bl.dstOffsets[0] = {dst_x, dst_y, 0};
                    bl.dstOffsets[1] = {dst_x + dst_w, dst_y + dst_h, 1};
                    vk.cmd_blit_image(frame_cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                      sc_images[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &bl, VK_FILTER_LINEAR);
                }

                std::array<VkImageMemoryBarrier, 2> post_bars{};
                post_bars[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                post_bars[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                post_bars[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                post_bars[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                post_bars[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                post_bars[0].image = src_img;
                post_bars[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                post_bars[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                post_bars[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

                post_bars[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                post_bars[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                post_bars[1].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                post_bars[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                post_bars[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                post_bars[1].image = sc_images[img_idx];
                post_bars[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                post_bars[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                post_bars[1].dstAccessMask = 0U;

                vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0U, 0U, nullptr, 0U, nullptr,
                                        2U, post_bars.data());
                if (src_img == bb_img) bb_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

                // No wait here: the next frame records while this one draws (readback alone waits).
                if (!submit_frame_locked(acquire_sem, VK_PIPELINE_STAGE_TRANSFER_BIT, done_sem, do_rb)) return false;
            }

            VkPresentInfoKHR pi{};
            pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            pi.waitSemaphoreCount = 1U;
            pi.pWaitSemaphores = &done_sem;
            pi.swapchainCount = 1U;
            pi.pSwapchains = &swapchain;
            pi.pImageIndices = &img_idx;
            const auto present_t0 = std::chrono::steady_clock::now();
            const VkResult pr = vk.queue_present(h.graphics_queue, &pi);
            wsi_present_ms += ms_since(present_t0);
            if (pr == VK_ERROR_OUT_OF_DATE_KHR) {
                sc_dirty = true;
            } else if (pr == VK_SUBOPTIMAL_KHR) {
                sc_check = true;
            } else if (pr != VK_SUCCESS) {
                note_vk_result_locked("vkQueuePresentKHR", pr);
                if (pr == VK_ERROR_DEVICE_LOST) return false;
            }

            if (do_rb) {
                alloc.invalidate(readback_mem, 0U, rb_bytes);
                out_rgba8->resize(static_cast<std::size_t>(rb_bytes));
                std::memcpy(out_rgba8->data(), readback_mem.mapped, static_cast<std::size_t>(rb_bytes));
            }
            return true;
        }

        if (android_path == AndroidPresentPath::ahb_surface_control) {
            if (ahb_width != bb_width || ahb_height != bb_height) {
                if (!setup_ahb_surface_control_locked()) {
                    android_path = AndroidPresentPath::native_window_cpu;
                    report.presentation_path = "native_window_cpu_fallback(ANativeWindow_lock)";
                    return present_to_android_locked(out_rgba8);
                }
            }

            AhbSlot& slot = ahb_slots[ahb_slot_idx];
            ahb_slot_idx = (ahb_slot_idx + 1U) % kAhbRingSize;
            if (!ensure_frame_recording()) return false;
            flush_pending_draw();
            end_render_pass_locked();
            VkImage src_img = bb_img;
            VkImageLayout src_layout = bb_layout;
            run_postfx_passes_locked(src_img, src_layout);
            const bool do_rb = (out_rgba8 != nullptr) && ensure_readback(rb_bytes, &last_error);

            std::array<VkImageMemoryBarrier, 2> pre_bars{};
            pre_bars[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            pre_bars[0].oldLayout = src_layout;
            pre_bars[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            pre_bars[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            pre_bars[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            pre_bars[0].image = src_img;
            pre_bars[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
            pre_bars[0].srcAccessMask =
                (src_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0U;
            pre_bars[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

            pre_bars[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            pre_bars[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            pre_bars[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            pre_bars[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            pre_bars[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            pre_bars[1].image = slot.img;
            pre_bars[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
            pre_bars[1].srcAccessMask = 0U;
            pre_bars[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

            vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                    VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr,
                                    2U, pre_bars.data());

            if (do_rb) {
                VkBufferImageCopy cpy{};
                cpy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                cpy.imageExtent = {bb_width, bb_height, 1U};
                vk.cmd_copy_image_to_buffer(frame_cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                            readback_buf, 1U, &cpy);
            }

            if (slot.fmt == VK_FORMAT_R8G8B8A8_UNORM && vk.cmd_copy_image != nullptr) {
                VkImageCopy ic{};
                ic.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                ic.extent = {bb_width, bb_height, 1U};
                vk.cmd_copy_image(frame_cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                  slot.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &ic);
            } else if (vk.cmd_blit_image != nullptr) {
                VkImageBlit bl{};
                bl.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                bl.srcOffsets[0] = {0, 0, 0};
                bl.srcOffsets[1] = {static_cast<std::int32_t>(bb_width), static_cast<std::int32_t>(bb_height), 1};
                bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                bl.dstOffsets[0] = {0, 0, 0};
                bl.dstOffsets[1] = {static_cast<std::int32_t>(bb_width), static_cast<std::int32_t>(bb_height), 1};
                vk.cmd_blit_image(frame_cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                  slot.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &bl, VK_FILTER_NEAREST);
            }

            std::array<VkImageMemoryBarrier, 2> post_bars{};
            post_bars[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            post_bars[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            post_bars[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            post_bars[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            post_bars[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            post_bars[0].image = src_img;
            post_bars[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
            post_bars[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            post_bars[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

            post_bars[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            post_bars[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            post_bars[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            post_bars[1].srcQueueFamilyIndex = h.queue_family_foreign ? h.graphics_queue_family : VK_QUEUE_FAMILY_IGNORED;
            post_bars[1].dstQueueFamilyIndex = h.queue_family_foreign ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_IGNORED;
            post_bars[1].image = slot.img;
            post_bars[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
            post_bars[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            post_bars[1].dstAccessMask = 0U;

            vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |  // the source image is drawn to again
                                        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                    0U, 0U, nullptr, 0U, nullptr,
                                    2U, post_bars.data());
            if (src_img == bb_img) bb_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

            // The compositor gets no GPU fence, so a buffer is handed over only once its frame has
            // finished: `advance_frame_slot()` waits for the previous frame, then
            // `show_finished_ahb_locked()` shows it (one frame of latency, no stall).
            if (!submit_frame_locked(VK_NULL_HANDLE, 0U, VK_NULL_HANDLE, do_rb)) return false;
            ahb_pending[ahb_pending_count < ahb_pending.size() ? ahb_pending_count++ : ahb_pending.size() - 1U] =
                {&slot - ahb_slots.data(), fence_serial};

            if (do_rb) {
                alloc.invalidate(readback_mem, 0U, rb_bytes);
                out_rgba8->resize(static_cast<std::size_t>(rb_bytes));
                std::memcpy(out_rgba8->data(), readback_mem.mapped, static_cast<std::size_t>(rb_bytes));
            }
            return true;
        }

        // Tier 3: CPU readback + ANativeWindow_lock upload.
        return present_cpu_window_locked(rb_bytes, out_rgba8);
    }

    // AHB slots whose frames were submitted but not yet shown (oldest first).
    struct AhbPending {
        std::ptrdiff_t slot = 0;
        std::uint64_t serial = 0;  // the submit that drew it (`fence_serial`)
    };
    std::array<AhbPending, kFramesInFlight + 1U> ahb_pending{};
    std::size_t ahb_pending_count = 0;

    // Shows every pending AHB slot whose frame has finished on the GPU.
    void show_finished_ahb_locked() {
        std::size_t done = 0;
        while (done < ahb_pending_count && ahb_pending[done].serial <= completed_serial) {
            show_ahb_slot_locked(ahb_slots[static_cast<std::size_t>(ahb_pending[done].slot)]);
            ++done;
        }
        for (std::size_t i = done; i < ahb_pending_count; ++i) ahb_pending[i - done] = ahb_pending[i];
        ahb_pending_count -= done;
    }

    void show_ahb_slot_locked(AhbSlot& slot) {
        {
            if (ahb_surface_control != nullptr) {
                const std::int32_t win_w = std::max<std::int32_t>(1, ANativeWindow_getWidth(active_window));
                const std::int32_t win_h = std::max<std::int32_t>(1, ANativeWindow_getHeight(active_window));
                std::int32_t dst_x = 0, dst_y = 0, dst_w = 0, dst_h = 0;
                compute_letterbox_rect(static_cast<std::int32_t>(bb_width), static_cast<std::int32_t>(bb_height),
                                       win_w, win_h, dst_x, dst_y, dst_w, dst_h);
                const ARect src_rc{0, 0, static_cast<std::int32_t>(bb_width), static_cast<std::int32_t>(bb_height)};
                const ARect dst_rc{dst_x, dst_y, dst_x + dst_w, dst_y + dst_h};
                if (ASurfaceTransaction* tx = ASurfaceTransaction_create()) {
                    ASurfaceTransaction_setVisibility(tx, ahb_surface_control, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
                    ASurfaceTransaction_setZOrder(tx, ahb_surface_control, 0);
                    ASurfaceTransaction_setBufferTransparency(tx, ahb_surface_control,
                                                              ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE);
                    ASurfaceTransaction_setBuffer(tx, ahb_surface_control, slot.ahb, -1);
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
                    ASurfaceTransaction_setGeometry(tx, ahb_surface_control, src_rc, dst_rc, 0);
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
                    ASurfaceTransaction_apply(tx);
                    ASurfaceTransaction_delete(tx);
                }
            }
        }
    }

    // Tier 3: CPU readback + ANativeWindow_lock upload.
    // Each frame is read back into one of `cpu_rb` (the mailbox says which is free). Once it has
    // finished on the GPU (after `advance_frame_slot()`), the presenter thread copies it into the
    // window while the game thread goes on with the next frame: on the user's phone that copy
    // (lock, 10 MB copy, post) took the game thread ~22 ms per frame (2026-11-29). With
    // `VulkanD3d9Config::cpu_present_thread` off, the game thread copies it at the end of
    // `present()`, as before. A caller that wants the pixels (`out_rgba8`) waits for its frame.
    struct CpuReadback {
        VkBuffer buf = VK_NULL_HANDLE;
        MemAlloc mem{};
        VkDeviceSize cap = 0;
        // Set when a frame is submitted into it (under `api_mutex`): the range to invalidate before
        // the CPU reads it, so the presenter thread never touches the allocator.
        VkMappedMemoryRange range{};
        bool needs_invalidate = false;
    };
    // Two frames in flight, one being shown, one waiting: `FrameMailbox` never runs out with three.
    static constexpr std::size_t kCpuReadbackBuffers = 3U;
    std::array<CpuReadback, kCpuReadbackBuffers> cpu_rb{};
    wse::platform::FrameMailbox cpu_inline_box{kCpuReadbackBuffers};  // used without the thread
    // Window geometry last set by a writer; `cpu_win_epoch` changes when the window or the back
    // buffer does, so the next write sets it again.
    struct WindowWriter {
        void* win = nullptr;
        std::uint32_t w = 0U, h = 0U;
        std::uint64_t epoch = 0U;
    };
    std::uint64_t cpu_win_epoch = 1U;
    WindowWriter cpu_inline_writer{};
    WindowWriter cpu_thread_writer{};  // presenter thread only
    // Where the window copy's time goes, added by whichever thread writes the window.
    struct CpuWindowStats {
        double lock_ms = 0.0;  // ANativeWindow_lock: waiting for a free window buffer
        double copy_ms = 0.0;  // invalidating the readback and copying it into the window buffer
        double post_ms = 0.0;  // ANativeWindow_unlockAndPost
        std::uint64_t writes = 0U;
    };
    std::mutex cpu_stats_m;
    CpuWindowStats cpu_stats{};
    // Declared after everything its thread uses, so it is joined before they are destroyed.
    std::unique_ptr<wse::platform::FramePresenter> cpu_presenter;
    bool cpu_presenter_failed = false;

    wse::platform::FrameMailbox& cpu_box() noexcept {
        return cpu_presenter ? cpu_presenter->mailbox() : cpu_inline_box;
    }
    // Started at the first CPU-copy present, while no frame is in either mailbox; it then stays
    // until shutdown (a window change only quiesces it).
    void start_cpu_presenter_locked() {
        if (cpu_presenter || cpu_presenter_failed || !config.cpu_present_thread) return;
        try {
            cpu_presenter = std::make_unique<wse::platform::FramePresenter>(
                kCpuReadbackBuffers, [this](const wse::platform::FrameMailbox::Job& j) {
                    return write_window_frame(cpu_thread_writer, j);
                });
        } catch (...) {  // no thread: the game thread copies, as before
            cpu_presenter.reset();
            cpu_presenter_failed = true;
            report.missing_features.push_back("present thread could not start -> window copy on the game thread");
        }
    }
    // Stops the presenter thread (before the device or a window it may hold goes away). The
    // caller holds `api_mutex`; the thread never takes it.
    void stop_cpu_presenter_locked() noexcept { cpu_presenter.reset(); }

    bool ensure_cpu_readback(CpuReadback& r, VkDeviceSize needed) {
        if (r.buf != VK_NULL_HANDLE && r.cap >= needed) return true;
        if (r.buf != VK_NULL_HANDLE) vk.destroy_buffer(h.device, r.buf, nullptr);
        r.buf = VK_NULL_HANDLE;
        alloc.free(r.mem);
        r.cap = 0;
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = needed;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vk.create_buffer(h.device, &bi, nullptr, &r.buf) != VK_SUCCESS) {
            r.buf = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_buffer_mem_reqs(h.device, r.buf, &reqs);
        if (!alloc.alloc(reqs, false, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                         VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, r.mem, &last_error) ||
            vk.bind_buffer_memory(h.device, r.buf, r.mem.memory, r.mem.offset) != VK_SUCCESS) {
            vk.destroy_buffer(h.device, r.buf, nullptr);
            r.buf = VK_NULL_HANDLE;
            alloc.free(r.mem);
            return false;
        }
        r.cap = needed;
        return true;
    }

    // Called after the GPU is idle (teardown): waits for a window copy in progress, then forgets
    // every frame, so no buffer is read while it is destroyed and no frame goes to an old window.
    void destroy_cpu_readback_locked() noexcept {
        try {
            cpu_box().quiesce(true);
        } catch (...) {
        }
        for (CpuReadback& r : cpu_rb) {
            if (r.buf != VK_NULL_HANDLE && h.device != VK_NULL_HANDLE) vk.destroy_buffer(h.device, r.buf, nullptr);
            r.buf = VK_NULL_HANDLE;
            alloc.free(r.mem);
            r.cap = 0;
            r.needs_invalidate = false;
        }
        ++cpu_win_epoch;
    }

    // Copies the frame `j` (read back into `cpu_rb[j.index]`) into the window it was submitted
    // for. Runs on the presenter thread, or on the game thread without one: it reads only that
    // buffer (the mailbox keeps it from being reused meanwhile), `vk` and `h.device`, and never
    // takes `api_mutex`.
    bool write_window_frame(WindowWriter& wr, const wse::platform::FrameMailbox::Job& j) {
        auto* win = static_cast<ANativeWindow*>(j.target);
        if (win == nullptr || j.index >= cpu_rb.size()) return false;
        const CpuReadback& r = cpu_rb[j.index];
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(j.width) * j.height * 4U;
        if (r.buf == VK_NULL_HANDLE || r.mem.mapped == nullptr || r.cap < bytes || bytes == 0U) return false;
        using clock = std::chrono::steady_clock;
        const auto t0 = clock::now();
        if (r.needs_invalidate) (void)vk.invalidate_memory(h.device, 1U, &r.range);
        if (wr.win != win || wr.w != j.width || wr.h != j.height || wr.epoch != j.epoch) {
            (void)ANativeWindow_setBuffersGeometry(win, static_cast<std::int32_t>(j.width),
                                                   static_cast<std::int32_t>(j.height), WINDOW_FORMAT_RGBA_8888);
            wr = WindowWriter{win, j.width, j.height, j.epoch};
        }
        const auto t1 = clock::now();
        ANativeWindow_Buffer wb{};
        if (ANativeWindow_lock(win, &wb, nullptr) != 0 || wb.bits == nullptr) return false;
        const auto t2 = clock::now();
        const auto* src = static_cast<const std::uint8_t*>(r.mem.mapped);
        const std::uint32_t copy_w = std::min<std::uint32_t>(j.width, static_cast<std::uint32_t>(std::max<std::int32_t>(0, wb.width)));
        const std::uint32_t copy_h = std::min<std::uint32_t>(j.height, static_cast<std::uint32_t>(std::max<std::int32_t>(0, wb.height)));
        auto* dst = static_cast<std::uint8_t*>(wb.bits);
        const std::size_t src_stride = static_cast<std::size_t>(j.width) * 4U;
        const std::size_t dst_stride = static_cast<std::size_t>(std::max<std::int32_t>(0, wb.stride)) * 4U;
        const std::size_t row_bytes = static_cast<std::size_t>(copy_w) * 4U;
        if (row_bytes > 0U && dst_stride >= row_bytes) {
            if (dst_stride == src_stride && copy_w == j.width) {
                std::memcpy(dst, src, src_stride * copy_h);
            } else {
                for (std::uint32_t y = 0; y < copy_h; ++y) std::memcpy(dst + y * dst_stride, src + y * src_stride, row_bytes);
            }
        }
        const auto t3 = clock::now();
        (void)ANativeWindow_unlockAndPost(win);
        const auto t4 = clock::now();
        const auto ms = [](clock::time_point a, clock::time_point b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        const std::lock_guard<std::mutex> lock(cpu_stats_m);
        cpu_stats.lock_ms += ms(t1, t2);
        cpu_stats.copy_ms += ms(t0, t1) + ms(t2, t3);
        cpu_stats.post_ms += ms(t3, t4);
        ++cpu_stats.writes;
        return true;
    }

    // Frames whose readback has finished become showable (only the newest is worth showing);
    // without the presenter thread the game thread copies it now.
    void show_finished_cpu_locked() {
        if (android_path != AndroidPresentPath::native_window_cpu) return;
        cpu_box().completed(completed_serial);
        if (cpu_presenter) return;
        wse::platform::FrameMailbox::Job j;
        if (!cpu_inline_box.try_take(j)) return;
        const bool shown = write_window_frame(cpu_inline_writer, j);
        cpu_inline_box.done(j.index, shown);
    }

    bool present_cpu_window_locked(VkDeviceSize rb_bytes, std::vector<std::uint8_t>* out_rgba8) {
        start_cpu_presenter_locked();
        if (!ensure_frame_recording()) return false;
        flush_pending_draw();
        end_render_pass_locked();
        VkImage src_img = bb_img;
        VkImageLayout src_layout = bb_layout;
        run_postfx_passes_locked(src_img, src_layout);
        last_output_w = bb_width;
        last_output_h = bb_height;
        wse::platform::FrameMailbox& box = cpu_box();
        const std::size_t rb_index = box.acquire();
        const bool rb_ok = rb_index < cpu_rb.size() && ensure_cpu_readback(cpu_rb[rb_index], rb_bytes);
        if (rb_ok) {
            CpuReadback& slot_rb = cpu_rb[rb_index];
            VkImageMemoryBarrier bar{};
            bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            bar.oldLayout = src_layout;
            bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bar.image = src_img;
            bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
            bar.srcAccessMask =
                (src_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0U;
            bar.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                    VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
            VkBufferImageCopy cpy{};
            cpy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
            cpy.imageExtent = {bb_width, bb_height, 1U};
            vk.cmd_copy_image_to_buffer(frame_cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                        slot_rb.buf, 1U, &cpy);
            bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            bar.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            bar.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            bar.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
            // The copy is read by the CPU once the frame's fence has signalled.
            VkMemoryBarrier hb{};
            hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0U, 1U, &hb,
                                    0U, nullptr, 0U, nullptr);
            if (src_img == bb_img) bb_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        const bool want_pixels = out_rgba8 != nullptr;
        if (!submit_frame_locked(VK_NULL_HANDLE, 0U, VK_NULL_HANDLE, want_pixels && rb_ok)) return false;
        if (!rb_ok) return true;
        CpuReadback& rb = cpu_rb[rb_index];
        rb.needs_invalidate = alloc.invalidate_range(rb.mem, 0U, rb_bytes, rb.range);
        box.submitted(rb_index, fence_serial, bb_width, bb_height, active_window, cpu_win_epoch);
        if (want_pixels) {  // waited: hand the pixels back, then show the frame like any other
            if (rb.needs_invalidate) (void)vk.invalidate_memory(h.device, 1U, &rb.range);
            const auto* src = static_cast<const std::uint8_t*>(rb.mem.mapped);
            out_rgba8->assign(src, src + static_cast<std::size_t>(rb_bytes));
            box.completed(completed_serial);
        }
        return true;
    }
#endif

    Impl(std::shared_ptr<VulkanDriverLoader> ldr, VulkanD3d9Config cfg)
        : loader(std::move(ldr)), config(std::move(cfg)) {
        perf_mode = config.perf_mode;
#ifdef __ANDROID__
        if (config.native_window != nullptr) {
            active_window = static_cast<ANativeWindow*>(config.native_window);
            ANativeWindow_acquire(active_window);
        }
#endif
    }

    ~Impl() {
        const std::lock_guard<std::mutex> lock(api_mutex);
        shutdown();
#ifdef __ANDROID__
        if (active_window != nullptr) {
            ANativeWindow_release(active_window);
            active_window = nullptr;
        }
#endif
    }

    void shutdown() noexcept {
        if (!initialized) return;
#ifdef __ANDROID__
        if (!gpu_ready) stop_cpu_presenter_locked();  // the device was lost: nothing below stops it
#endif
        if (gpu_ready && h.device != VK_NULL_HANDLE) {
            if (vk.device_wait_idle != nullptr) (void)vk.device_wait_idle(h.device);
#ifdef __ANDROID__
            teardown_android_presentation_locked();
            stop_cpu_presenter_locked();
#endif
            save_pipeline_cache();
            stash_slot();
            for (FrameSlot& s : slots) {
                for (RetiredBuf& rb : s.retired) free_retired_one(rb);
                s.retired.clear();
                s.in_flight = false;
            }

            for (auto& [k, pip] : pipeline_cache_map) {
                (void)k;
                if (pip != VK_NULL_HANDLE) vk.destroy_pipeline(h.device, pip, nullptr);
            }
            pipeline_cache_map.clear();
            ++draw_cache_gen;

            if (pipeline_cache != VK_NULL_HANDLE && vk.destroy_pipeline_cache != nullptr) {
                vk.destroy_pipeline_cache(h.device, pipeline_cache, nullptr);
                pipeline_cache = VK_NULL_HANDLE;
            }
            if (pipeline_layout != VK_NULL_HANDLE) {
                vk.destroy_pipeline_layout(h.device, pipeline_layout, nullptr);
                pipeline_layout = VK_NULL_HANDLE;
            }
            for (VkDescriptorPool p : sampler_desc_pools) {
                if (p != VK_NULL_HANDLE) vk.destroy_desc_pool(h.device, p, nullptr);
            }
            sampler_desc_pools.clear();
            sampler_pool_cur = 0U;
            sampler_set_cache.clear();
            if (ubo_desc_pool != VK_NULL_HANDLE) {
                vk.destroy_desc_pool(h.device, ubo_desc_pool, nullptr);
                ubo_desc_pool = VK_NULL_HANDLE;
                ubo_desc_set = VK_NULL_HANDLE;
            }
            free_ubo_sets.clear();
            if (dsl_samplers != VK_NULL_HANDLE) {
                vk.destroy_desc_set_layout(h.device, dsl_samplers, nullptr);
                dsl_samplers = VK_NULL_HANDLE;
            }
            if (dsl_ubo != VK_NULL_HANDLE) {
                vk.destroy_desc_set_layout(h.device, dsl_ubo, nullptr);
                dsl_ubo = VK_NULL_HANDLE;
            }

            destroy_postfx_pipelines();
            destroy_backbuffer();
            for (auto& [k, rp] : render_passes) {
                (void)k;
                if (rp != VK_NULL_HANDLE) vk.destroy_render_pass(h.device, rp, nullptr);
            }
            render_passes.clear();

            for (auto& [id, tex] : textures) {
                (void)id;
                destroy_texture_gpu(tex);
            }
            textures.clear();
            blendable_formats.clear();
            blittable_formats.clear();

            destroy_dummy_tex(dummy_2d);
            destroy_dummy_tex(dummy_cube);
            destroy_dummy_tex(dummy_3d);
            destroy_dummy_tex(unbound_2d);
            destroy_dummy_tex(unbound_cube);
            destroy_dummy_tex(unbound_3d);

            for (auto& [k, smp] : sampler_cache) {
                (void)k;
                if (smp != VK_NULL_HANDLE) vk.destroy_sampler(h.device, smp, nullptr);
            }
            sampler_cache.clear();
            default_sampler = VK_NULL_HANDLE;

            destroy_target_framebuffers();
            for (auto& [sid, s] : surfaces) {
                (void)sid;
                destroy_surface_gpu(s);
            }
            surfaces.clear();
            destroy_surface_gpu(tile_sheet);
            for (auto& [id, buf] : buffers) {
                (void)id;
                destroy_buffer_gpu(buf);
            }
            buffers.clear();

            for (FrameSlot& s : slots) {
                destroy_ring(s.ubo);
                destroy_ring(s.geom);
                destroy_ring(s.stage);
                s.ubo_set = VK_NULL_HANDLE;
            }
            if (staging_buf != VK_NULL_HANDLE) {
                vk.destroy_buffer(h.device, staging_buf, nullptr);
                staging_buf = VK_NULL_HANDLE;
            }
            alloc.free(staging_mem);
            staging_cap = 0;
            if (readback_buf != VK_NULL_HANDLE) {
                vk.destroy_buffer(h.device, readback_buf, nullptr);
                readback_buf = VK_NULL_HANDLE;
            }
            alloc.free(readback_mem);
            readback_cap = 0;
            if (dummy_vb != VK_NULL_HANDLE) {
                vk.destroy_buffer(h.device, dummy_vb, nullptr);
                dummy_vb = VK_NULL_HANDLE;
            }
            alloc.free(dummy_vb_mem);

            for (auto& [hash, sh] : shader_by_hash) {
                (void)hash;
                if (sh.mod != VK_NULL_HANDLE) vk.destroy_shader_module(h.device, sh.mod, nullptr);
            }
            shader_by_hash.clear();
            shader_id_to_hash.clear();
            ++draw_cache_gen;

            if (upload_fence != VK_NULL_HANDLE) {
                vk.destroy_fence(h.device, upload_fence, nullptr);
                upload_fence = VK_NULL_HANDLE;
            }
            for (FrameSlot& s : slots) {
                if (s.query_pool != VK_NULL_HANDLE && vk.destroy_query_pool != nullptr) {
                    vk.destroy_query_pool(h.device, s.query_pool, nullptr);
                    s.query_pool = VK_NULL_HANDLE;
                }
                if (s.occ_pool != VK_NULL_HANDLE && vk.destroy_query_pool != nullptr) {
                    vk.destroy_query_pool(h.device, s.occ_pool, nullptr);
                    s.occ_pool = VK_NULL_HANDLE;
                }
                s.occ_n = 0U;
                s.has_timestamps = false;
                if (s.fence != VK_NULL_HANDLE) vk.destroy_fence(h.device, s.fence, nullptr);
                s.fence = VK_NULL_HANDLE;
            }
            timestamp_queries_supported = false;
            frame_has_start_ts = false;
            if (h.command_pool != VK_NULL_HANDLE) {
                std::vector<VkCommandBuffer> cbs;
                if (upload_cmd != VK_NULL_HANDLE) cbs.push_back(upload_cmd);
                for (FrameSlot& s : slots) {
                    if (s.cmd != VK_NULL_HANDLE) cbs.push_back(s.cmd);
                    if (s.up_cmd != VK_NULL_HANDLE) cbs.push_back(s.up_cmd);
                    s.cmd = s.up_cmd = VK_NULL_HANDLE;
                }
                if (!cbs.empty()) vk.free_cmd_buffers(h.device, h.command_pool, static_cast<std::uint32_t>(cbs.size()), cbs.data());
                upload_cmd = VK_NULL_HANDLE;
            }
            load_slot();  // all null now
            alloc.release_all();
        }
        gpu_ready = false;
        initialized = false;
    }

    void destroy_ring(RingBuf& r) noexcept {
        if (r.buf != VK_NULL_HANDLE) {
            vk.destroy_buffer(h.device, r.buf, nullptr);
            r.buf = VK_NULL_HANDLE;
        }
        alloc.free(r.mem);
        r.cap = 0;
        r.cursor = 0;
        r.flushed = 0;
        r.quiet_since = {};
    }

    void free_retired() noexcept {
        for (RetiredBuf& rb : retired_bufs) free_retired_one(rb);
        retired_bufs.clear();
    }

    // Releasing a buffer or surface: its Vulkan objects go to the current slot's retired list and
    // are freed once the frames that may read them have finished, instead of waiting for the GPU
    // to go idle on every release (thousands of waits when a battle is left).
    void retire_flush_if_full() {
        if (retired_bufs.size() >= kRetiredImagesFlush) wait_all_locked();  // frees them
    }
    void retire_buffer_gpu(BufferObj& b) {
        dyn_sync_shadow(b, false);
        if (b.vk_buf != VK_NULL_HANDLE || b.vk_mem.memory != VK_NULL_HANDLE) retired_bufs.push_back({b.vk_buf, b.vk_mem});
        retire_pos_stream(b);
        b.vk_buf = VK_NULL_HANDLE;
        b.vk_mem = {};
        for (BufferObj::DynInst& d : b.insts) retired_bufs.push_back({d.buf, d.mem});
        b.insts.clear();
        b.cur = -1;
        retire_flush_if_full();
    }
    void retire_pos_stream(BufferObj& b) {
        if (b.pos_buf != VK_NULL_HANDLE || b.pos_mem.memory != VK_NULL_HANDLE) retired_bufs.push_back({b.pos_buf, b.pos_mem});
        b.pos_buf = VK_NULL_HANDLE;
        b.pos_mem = {};
        b.pos_size = 0;
        b.pos_decl = 0;
        b.pos_src_stride = 0;
    }
    // Retires the cached framebuffers that use `view`; the others stay cached.
    void retire_target_framebuffers(VkImageView view) {
        std::erase_if(target_fbs, [&](const FbEntry& e) {
            if (e.color != view && e.depth != view) return false;
            RetiredBuf rb{};
            rb.fb = e.fb;
            retired_bufs.push_back(rb);
            return true;
        });
    }
    // `in_use`: the surface is the current colour or depth target, so the open render pass is
    // ended first, as the idle wait used to do.
    void retire_surface_gpu(SurfaceObj& s, bool in_use) {
        if (in_use) end_render_pass_locked();
        if (s.view != VK_NULL_HANDLE) retire_target_framebuffers(s.view);
        RetiredBuf rb{};
        rb.mem = s.mem;
        rb.img = s.img;
        rb.view = s.view;
        retired_bufs.push_back(rb);
        s.view = VK_NULL_HANDLE;
        s.img = VK_NULL_HANDLE;
        s.mem = {};
        ++draw_cache_gen;
        retire_flush_if_full();
    }
    void destroy_buffer_gpu(BufferObj& b) noexcept {
        dyn_sync_shadow(b, false);  // keep existing shadow bytes if allocated; never allocate on teardown
        if (b.vk_buf != VK_NULL_HANDLE) vk.destroy_buffer(h.device, b.vk_buf, nullptr);
        b.vk_buf = VK_NULL_HANDLE;
        alloc.free(b.vk_mem);
        for (BufferObj::DynInst& d : b.insts) {
            if (d.buf != VK_NULL_HANDLE) vk.destroy_buffer(h.device, d.buf, nullptr);
            alloc.free(d.mem);
        }
        b.insts.clear();
        b.cur = -1;
    }

    // --- frames in flight ------------------------------------------------------------------------
    void stash_slot() {
        FrameSlot& s = slots[cur_slot];
        s.cmd = frame_cmd;
        s.up_cmd = up_cmd;
        s.fence = frame_fence;
        s.in_flight = frame_in_flight;
        s.fence_frame = fence_frame;
        s.fence_serial = fence_serial;
        s.submit_tp = submit_tp;
        s.ubo = ubo_ring;
        s.geom = dyn_geom_ring;
        s.stage = stage_ring;
        s.ubo_set = ubo_desc_set;
        s.retired = std::move(retired_bufs);
        retired_bufs.clear();
    }
    void load_slot() {
        FrameSlot& s = slots[cur_slot];
        frame_cmd = s.cmd;
        up_cmd = s.up_cmd;
        frame_fence = s.fence;
        frame_in_flight = s.in_flight;
        fence_frame = s.fence_frame;
        fence_serial = s.fence_serial;
        submit_tp = s.submit_tp;
        ubo_ring = s.ubo;
        dyn_geom_ring = s.geom;
        stage_ring = s.stage;
        ubo_desc_set = s.ubo_set;
        retired_bufs = std::move(s.retired);
        s.retired.clear();
    }
    // Waits for the current slot's last submit and frees what it retired.
    void wait_current_slot() {
        if (frame_in_flight) {
            const VkResult wr = vk.wait_for_fences(h.device, 1U, &frame_fence, VK_TRUE, 10'000'000'000ULL);
            if (wr != VK_SUCCESS) {
                note_vk_result_locked("vkWaitForFences(frame)", wr);
                return;
            }
            frame_in_flight = false;
            // After a mid-frame flush the current frame still has a later submit to come.
            completed_frame = std::max(completed_frame, std::min(fence_frame, frame_index - 1U));
            completed_serial = std::max(completed_serial, fence_serial);
        }
        free_retired();
    }
    // Ends and submits the current slot's uploads and frame commands (uploads first), signalling
    // `frame_fence`. `wait`: block until they finish (readback, mid-frame flush).
    bool submit_frame_locked(VkSemaphore wait_sem, VkPipelineStageFlags wait_stage, VkSemaphore signal_sem, bool wait) {
        if (!gpu_ready) return false;
        flush_pending_draw();
        std::array<VkCommandBuffer, 2> cbs{};
        std::uint32_t n = 0;
        if (up_recording) {
            up_recording = false;
            const VkResult uer = vk.end_cmd_buffer(up_cmd);
            if (uer == VK_SUCCESS) {
                cbs[n++] = up_cmd;
            } else {
                note_vk_result_locked("vkEndCommandBuffer(up)", uer);
                return false;
            }
        }
        end_render_pass_locked();
        if (frame_recording) {
            if (pass_ts_open) mark_pass_end();
            if (frame_has_start_ts && slots[cur_slot].query_pool != VK_NULL_HANDLE &&
                vk.cmd_write_timestamp != nullptr) {
                vk.cmd_write_timestamp(frame_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                       slots[cur_slot].query_pool, 1U);
                slots[cur_slot].has_timestamps = true;
                frame_has_start_ts = false;
            }
            frame_recording = false;
            const VkResult fer = vk.end_cmd_buffer(frame_cmd);
            if (fer != VK_SUCCESS) {
                note_vk_result_locked("vkEndCommandBuffer(frame)", fer);
                return false;
            }
            cbs[n++] = frame_cmd;
        }
        if (n == 0U && wait_sem == VK_NULL_HANDLE && signal_sem == VK_NULL_HANDLE) return true;
        if (frame_in_flight) wait_current_slot();  // a mid-frame flush may have left it pending
        if (ubo_ring.buf != VK_NULL_HANDLE && ubo_ring.cursor > ubo_ring.flushed) {
            alloc.flush(ubo_ring.mem, ubo_ring.flushed, ubo_ring.cursor - ubo_ring.flushed);
            ubo_ring.flushed = ubo_ring.cursor;
        }
        const VkResult rfr = vk.reset_fences(h.device, 1U, &frame_fence);
        if (rfr != VK_SUCCESS) {
            note_vk_result_locked("vkResetFences(frame)", rfr);
            return false;
        }
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        if (wait_sem != VK_NULL_HANDLE) {
            si.waitSemaphoreCount = 1U;
            si.pWaitSemaphores = &wait_sem;
            si.pWaitDstStageMask = &wait_stage;
        }
        si.commandBufferCount = n;
        si.pCommandBuffers = cbs.data();
        if (signal_sem != VK_NULL_HANDLE) {
            si.signalSemaphoreCount = 1U;
            si.pSignalSemaphores = &signal_sem;
        }
        const VkResult sr = vk.queue_submit(h.graphics_queue, 1U, &si, frame_fence);
        if (sr != VK_SUCCESS) {
            note_vk_result_locked("vkQueueSubmit(frame)", sr);
            return false;
        }
        frame_in_flight = true;
        fence_frame = frame_index;
        fence_serial = ++submit_serial;
        submit_tp = std::chrono::steady_clock::now();
        reset_bound_state();
        if (wait) wait_current_slot();
        return true;
    }
    // Perf mode 32, a test: may a third queued frame and two more swapchain images let the GPU run
    // this frame's vertex work beside the previous frame's pixel work more often?
    [[nodiscard]] bool three_frames() const noexcept {
#ifdef __ANDROID__
        return (perf_mode & 32U) != 0U && android_path == AndroidPresentPath::swapchain;
#else
        return (perf_mode & 32U) != 0U;
#endif
    }
    // After a present: park this slot, take the next one and wait for the frame before this one
    // (`three_frames`: the one before that), so at most two (three) frames are queued.
    void advance_frame_slot() {
        // A present that returned early (no swapchain image) leaves commands recorded: submit them,
        // since recording state is not parked with the slot.
        if (frame_recording || up_recording) (void)submit_frame_locked(VK_NULL_HANDLE, 0U, VK_NULL_HANDLE, false);
        stash_slot();
        cur_slot = (cur_slot + 1U) % (three_frames() ? kFramesInFlight : 2U);
        load_slot();
        // The frame this waits for: when it went to the GPU, and whether it is still running. If
        // the wait blocks, the GPU took from max(the previous frame's end, this submit) to now.
        // (A frame that already ended counts its end as now: never more than the truth.)
        const bool measure = frame_in_flight && vk.get_fence_status != nullptr && fence_timing_applies();
        const bool blocked = measure && vk.get_fence_status(h.device, frame_fence) == VK_NOT_READY;
        const auto submitted = submit_tp;
        const auto wait_start = std::chrono::steady_clock::now();
        wait_current_slot();
        if (measure) {
            const auto done = std::chrono::steady_clock::now();
            // A wait that barely blocked only says the GPU ended about when the CPU did: at a frame
            // cap the game paces itself to (WSE2's iMaxFrameRate), every GPU frame then "takes" a
            // whole frame (PanVK menus read 16.7 ms at 60 FPS, 2026-11-29), and dynamic resolution
            // dropped a menu that held 60 FPS from 95% to 50%. Only a wait of
            // `kGpuLimitedWaitMs` or more shows the GPU holding the frame back.
            const double waited = std::chrono::duration<double, std::milli>(done - wait_start).count();
            if (blocked && waited >= kGpuLimitedWaitMs) {
                const auto start = std::max(last_fence_done_tp, submitted);
                last_gpu_busy_ms = std::chrono::duration<double, std::milli>(done - start).count();
                win_gpu_busy_sum += last_gpu_busy_ms;
                ++win_gpu_busy_n;
            } else {
                last_gpu_busy_ms = -1.0;
            }
            last_fence_done_tp = done;
        }
        if (slots[cur_slot].query_pool != VK_NULL_HANDLE && slots[cur_slot].has_timestamps &&
            vk.get_query_pool_results != nullptr && timestamp_period_ns > 0.0F) {
            FrameSlot& s = slots[cur_slot];
            std::array<std::uint64_t, kPassQueryCount> ts{};
            const std::uint32_t nq = 2U + 2U * s.pass_ts_n;
            const VkResult qr = vk.get_query_pool_results(h.device, s.query_pool, 0U, nq,
                                                          nq * sizeof(std::uint64_t), ts.data(),
                                                          sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT);
            const double to_ms = static_cast<double>(timestamp_period_ns) / 1e6;
            if (qr == VK_SUCCESS && ts[1] >= ts[0]) {
                last_gpu_frame_ms = static_cast<double>(ts[1] - ts[0]) * to_ms;
                if (s.pass_ts_n != 0U) {
                    auto& st_entry = pass_gpu_sum[pass_key(PassKind::Start)];
                    last_frame_start_ms = ts[2] >= ts[0] ? static_cast<double>(ts[2] - ts[0]) * to_ms : 0.0;
                    st_entry.work_ms += last_frame_start_ms;
                    ++st_entry.count;
                    last_frame_passes.clear();
                    for (std::uint32_t i = 0; i < s.pass_ts_n; ++i) {
                        const std::uint64_t t_beg = ts[2U + 2U * i];
                        const std::uint64_t t_end = ts[2U + 2U * i + 1U];
                        const std::uint64_t t_next = (i + 1U < s.pass_ts_n) ? ts[2U + 2U * (i + 1U)] : ts[1];
                        const double work_ms = t_end >= t_beg ? static_cast<double>(t_end - t_beg) * to_ms : 0.0;
                        auto& e = pass_gpu_sum[s.pass_ts_key[i]];
                        const double gap_ms = t_next >= t_end ? static_cast<double>(t_next - t_end) * to_ms : 0.0;
                        e.work_ms += work_ms;
                        e.gap_ms += gap_ms;
                        ++e.count;
                        last_frame_passes.push_back({s.pass_ts_key[i], work_ms, gap_ms, s.pass_ts_draws[i]});
                        if (static_cast<PassKind>(s.pass_ts_key[i] >> 28U) == PassKind::MipGen) {
                            draw_stats.mip_gen_gpu_ms += work_ms;
                        }
                    }
                    ++pass_frames;
                }
            }
            s.has_timestamps = false;
            s.pass_ts_n = 0U;
        }
        if (FrameSlot& s = slots[cur_slot]; s.occ_n != 0U) {
            std::vector<std::uint64_t> res(s.occ_n);
            if (vk.get_query_pool_results(h.device, s.occ_pool, 0U, s.occ_n, res.size() * sizeof(std::uint64_t),
                                          res.data(), sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                for (std::uint32_t i = 0; i < s.occ_n; ++i) s.occ_rows[i]->samples += res[i];
                ++census_frames;
            }
            s.occ_n = 0U;
        }
        // Shrink grown UBO and dynamic-geometry rings back to their initial sizes after
        // `kRingShrinkAfter` of quiet frames (the GPU finished this slot's work above, so
        // `ubo_desc_set` can be updated in place without allocating from `ubo_desc_pool`).
        const auto ring_now = std::chrono::steady_clock::now();
        if (ubo_ring.cap > kInitialUboRingBytes && ubo_ring.cursor < ubo_ring.cap / 4U) {
            if (ubo_ring.quiet_long(ring_now)) {
                RingBuf shrunk{};
                if (create_host_ring(shrunk, kInitialUboRingBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &last_error)) {
                    destroy_ring(ubo_ring);
                    ubo_ring = shrunk;
                    update_ubo_desc_set(ubo_desc_set, ubo_ring.buf);
                } else {
                    ubo_ring.quiet_since = {};
                }
            }
        } else {
            ubo_ring.quiet_since = {};
        }
        ubo_ring.cursor = 0U;
        ubo_ring.flushed = 0U;
        if (dyn_geom_ring.cap > kInitialDynGeomBytes && dyn_geom_ring.cursor < dyn_geom_ring.cap / 4U) {
            if (dyn_geom_ring.quiet_long(ring_now)) {
                RingBuf shrunk{};
                if (create_host_ring(shrunk, kInitialDynGeomBytes,
                                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                     &last_error)) {
                    destroy_ring(dyn_geom_ring);
                    dyn_geom_ring = shrunk;
                } else {
                    dyn_geom_ring.quiet_since = {};
                }
            }
        } else {
            dyn_geom_ring.quiet_since = {};
        }
        dyn_geom_ring.cursor = 0U;
        // A staging ring a loading burst grew (doubling up to 64 MiB per slot, 128 MiB in all)
        // was kept for the rest of the run. Once this slot's frames used under a quarter of it
        // for `kRingShrinkAfter`, it goes (the GPU finished this slot's work above) and the next
        // upload makes a ring of the first size again.
        if (stage_ring.cap > kInitialStagingBytes && stage_ring.cursor < stage_ring.cap / 4U) {
            if (stage_ring.quiet_long(ring_now)) destroy_ring(stage_ring);
        } else {
            stage_ring.quiet_since = {};
        }
        stage_ring.cursor = 0U;
    }
    // Waits until the GPU has finished everything (before destroying or replacing a resource that
    // a queued frame may still read). Rare: object destruction and device reset.
    void wait_all_locked() {
        flush_frame_if_recording();
        for (std::size_t i = 0; i < kFramesInFlight; ++i) {
            if (i == cur_slot) continue;
            FrameSlot& s = slots[i];
            if (s.in_flight) {
                const VkResult wr = vk.wait_for_fences(h.device, 1U, &s.fence, VK_TRUE, 10'000'000'000ULL);
                if (wr != VK_SUCCESS) {
                    note_vk_result_locked("vkWaitForFences(slot)", wr);
                    continue;
                }
                s.in_flight = false;
                completed_frame = std::max(completed_frame, s.fence_frame);
                completed_serial = std::max(completed_serial, s.fence_serial);
            }
            for (RetiredBuf& rb : s.retired) free_retired_one(rb);
            s.retired.clear();
        }
        wait_current_slot();
    }

    // --- uploads without stalls ----------------------------------------------------------------
    // Copies `bytes` into the current slot's staging ring. Call before `begin_upload_locked`: a
    // full ring first waits for the frame so far.
    bool stage_bytes(std::span<const std::uint8_t> bytes, VkBuffer& out_buf, VkDeviceSize& out_off) {
        const VkDeviceSize aligned = align_up(std::max<VkDeviceSize>(bytes.size(), 16U), 16U);
        if (stage_ring.cursor + aligned > stage_ring.cap) {
            if (stage_ring.cap >= kStagingFlushBytes && stage_ring.cursor > 0U) {
                flush_frame_if_recording();  // the staged copies are done: reuse the ring
                stage_ring.cursor = 0U;
            }
            if (stage_ring.cursor + aligned > stage_ring.cap) {
                const VkDeviceSize cap = std::max(stage_ring.cap * 2U, align_up(aligned + stage_ring.cursor, kInitialStagingBytes));
                RingBuf next{};
                if (!create_host_ring(next, cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &last_error)) return false;
                if (stage_ring.buf != VK_NULL_HANDLE) retired_bufs.push_back({stage_ring.buf, stage_ring.mem});
                stage_ring = next;
            }
        }
        out_buf = stage_ring.buf;
        out_off = stage_ring.cursor;
        std::memcpy(static_cast<std::uint8_t*>(stage_ring.mem.mapped) + out_off, bytes.data(), bytes.size());
        alloc.flush(stage_ring.mem, out_off, bytes.size());
        stage_ring.cursor += aligned;
        return true;
    }
    // The command buffer an upload records into: the slot's upload buffer, submitted just before
    // this frame's draws, when no draw of this frame has read the resource yet; else the frame's
    // own commands at this point (outside the render pass), so earlier draws keep the old data.
    VkCommandBuffer begin_upload_locked(bool used_this_frame) {
        if (!ensure_frame_recording()) return VK_NULL_HANDLE;
        if (used_this_frame) {
            flush_pending_draw();
            if (render_pass_active) {
                end_render_pass_locked();
                bound_pipeline = VK_NULL_HANDLE;
                bound_sampler_set = VK_NULL_HANDLE;
            }
            return frame_cmd;
        }
        if (!up_recording) {
            if (vk.reset_cmd_buffer(up_cmd, 0U) != VK_SUCCESS) return VK_NULL_HANDLE;
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (vk.begin_cmd_buffer(up_cmd, &bi) != VK_SUCCESS) return VK_NULL_HANDLE;
            up_recording = true;
        }
        return up_cmd;
    }
    // Replacing or releasing an existing image: queued frames may still sample it. A sampled
    // texture's image goes with this frame's retired objects, freed once the slot's fence has
    // signaled, and no cached sampler set can match it again (their keys hold `view_uid`, not the
    // view handle a new view could reuse). This used to wait for the GPU to go idle and drop every
    // cached sampler set: with on-demand textures the game swaps thousands of stand-ins for the
    // real ones, so each swap stalled the frame. The sets that named a retired view stay in their
    // pool until the pools are reset, every `kRetiredViewsPerPoolReset` views.
    void retire_texture_image_locked(TextureObj& t) {
        if (t.img == VK_NULL_HANDLE) return;
        if (!tiles.empty() && t.render_target) {  // may be one of them
            flush_pending_draw();
            end_render_pass_locked();
        }
        if (!t.render_target) {
            RetiredBuf rb{};
            rb.mem = t.mem;
            rb.img = t.img;
            rb.view = t.view;
            retired_bufs.push_back(rb);
            t.img = VK_NULL_HANDLE;
            t.view = VK_NULL_HANDLE;
            t.mem = {};
            t.view_uid = 0U;
            t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
            t.can_blit_mips = false;
            t.mips_dirty = false;
            ++draw_cache_gen;
            if (++retired_views_since_reset < kRetiredViewsPerPoolReset) {
                if (retired_bufs.size() >= kRetiredImagesFlush) wait_all_locked();  // frees them
                return;
            }
            retired_views_since_reset = 0U;
            wait_all_locked();
            sampler_set_cache.clear();
            for (VkDescriptorPool p : sampler_desc_pools) (void)vk.reset_desc_pool(h.device, p, 0U);
            sampler_pool_cur = 0U;
            return;
        }
        wait_all_locked();
        retired_views_since_reset = 0U;
        sampler_set_cache.clear();
        ++draw_cache_gen;
        for (VkDescriptorPool p : sampler_desc_pools) (void)vk.reset_desc_pool(h.device, p, 0U);
        sampler_pool_cur = 0U;
        destroy_target_framebuffers();
        for (auto& [sid, s] : surfaces) {
            (void)sid;
            if (s.parent_tex == 0U || s.view == VK_NULL_HANDLE) continue;
            const auto pt = textures.find(s.parent_tex);
            if (pt != textures.end() && pt->second.img == t.img) {
                vk.destroy_image_view(h.device, s.view, nullptr);
                s.view = VK_NULL_HANDLE;
            }
        }
        destroy_texture_gpu(t);
    }

    // --- dynamic buffers ---------------------------------------------------------------------
    [[nodiscard]] bool dyn_busy(const BufferObj::DynInst& d) const noexcept {
        if (d.last_used == 0U) return false;
        if (d.last_used == frame_index) return d.used_drain == drains;
        return d.last_used > completed_frame;
    }
    // A copy no queued frame reads (a new one when all are busy). -1 on failure.
    int dyn_acquire(BufferObj& b) {
        for (int pass = 0; pass < 2; ++pass) {
            for (std::size_t i = 0; i < b.insts.size(); ++i) {
                if (static_cast<int>(i) != b.cur && !dyn_busy(b.insts[i])) return static_cast<int>(i);
            }
            if (b.insts.size() < kMaxDynInstances) break;
            wait_all_locked();  // rare: very many discards in flight
        }
        if (b.insts.size() >= kMaxDynInstances) return -1;
        RingBuf r{};
        if (!create_host_ring(r, std::max<VkDeviceSize>(b.size, 16U),
                              VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &last_error)) {
            return -1;
        }
        b.insts.push_back({r.buf, r.mem, 0U});
        return static_cast<int>(b.insts.size() - 1U);
    }
    void dyn_write(BufferObj& b, BufferObj::DynInst& d, std::size_t off, std::size_t n) {
        if (off >= b.shadow.size() || d.mem.mapped == nullptr) return;
        n = std::min(n, b.shadow.size() - off);
        n = std::min<std::size_t>(n, std::max<std::size_t>(b.size, 16U) - std::min<std::size_t>(off, b.size));
        if (n == 0U) return;
        std::memcpy(static_cast<std::uint8_t*>(d.mem.mapped) + off, b.shadow.data() + off, n);
        alloc.flush(d.mem, off, n);
    }
    // Writes the game's bytes straight into copy `d` (no stop in `shadow`).
    void dyn_write_bytes(BufferObj& b, BufferObj::DynInst& d, std::size_t off, std::span<const std::uint8_t> bytes) {
        const std::size_t cap = std::max<std::size_t>(b.size, 16U);
        if (off >= cap || d.mem.mapped == nullptr) return;
        const std::size_t n = std::min(bytes.size(), cap - off);
        if (n == 0U) return;
        std::memcpy(static_cast<std::uint8_t*>(d.mem.mapped) + off, bytes.data(), n);
        alloc.flush(d.mem, off, n);
        b.shadow_stale = true;
    }
    // `shadow` = the current copy's bytes, when `dyn_write_bytes` or `lock_buffer` made it older.
    // The copy was written by the CPU, so it can be read back without an invalidate.
    void dyn_sync_shadow(BufferObj& b, bool alloc_if_empty = true) noexcept {
        if (!b.shadow_stale) return;
        if (b.cur < 0 || b.size == 0U) {
            b.shadow_stale = false;
            return;
        }
        const BufferObj::DynInst& d = b.insts[static_cast<std::size_t>(b.cur)];
        if (d.mem.mapped == nullptr) return;
        if (b.shadow.size() < b.size) {
            if (!alloc_if_empty) return;
            try {
                b.shadow.resize(b.size, 0U);
            } catch (...) {
                return;
            }
        }
        const std::size_t n = std::min<std::size_t>(b.shadow.size(), std::max<std::size_t>(b.size, 16U));
        std::memcpy(b.shadow.data(), d.mem.mapped, n);
        b.shadow_stale = false;
    }

    void destroy_dummy_tex(DummyTex& d) noexcept {
        if (d.view != VK_NULL_HANDLE) {
            vk.destroy_image_view(h.device, d.view, nullptr);
            d.view = VK_NULL_HANDLE;
        }
        if (d.img != VK_NULL_HANDLE) {
            vk.destroy_image(h.device, d.img, nullptr);
            d.img = VK_NULL_HANDLE;
        }
        alloc.free(d.mem);
    }

    void destroy_texture_gpu(TextureObj& t) noexcept {
        ++draw_cache_gen;
        t.view_uid = 0U;
        if (t.view != VK_NULL_HANDLE) {
            vk.destroy_image_view(h.device, t.view, nullptr);
            t.view = VK_NULL_HANDLE;
        }
        if (t.img != VK_NULL_HANDLE) {
            vk.destroy_image(h.device, t.img, nullptr);
            t.img = VK_NULL_HANDLE;
        }
        alloc.free(t.mem);
        t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        t.can_blit_mips = false;
        t.mips_dirty = false;
    }

    void destroy_postfx_targets() noexcept {
        for (PostImg& p : post_imgs) {
            if (p.fb != VK_NULL_HANDLE) {
                vk.destroy_framebuffer(h.device, p.fb, nullptr);
                p.fb = VK_NULL_HANDLE;
            }
            if (p.view != VK_NULL_HANDLE) {
                vk.destroy_image_view(h.device, p.view, nullptr);
                p.view = VK_NULL_HANDLE;
            }
            if (p.img != VK_NULL_HANDLE) {
                vk.destroy_image(h.device, p.img, nullptr);
                p.img = VK_NULL_HANDLE;
            }
            alloc.free(p.mem);
            p.layout = VK_IMAGE_LAYOUT_UNDEFINED;
            p.ds = VK_NULL_HANDLE;
        }
        post_bb_ds = VK_NULL_HANDLE;
        if (overlay_bb_fb != VK_NULL_HANDLE) {
            vk.destroy_framebuffer(h.device, overlay_bb_fb, nullptr);
            overlay_bb_fb = VK_NULL_HANDLE;
        }
        for (VkFramebuffer& fb : overlay_post_fbs) {
            if (fb != VK_NULL_HANDLE) {
                vk.destroy_framebuffer(h.device, fb, nullptr);
                fb = VK_NULL_HANDLE;
            }
        }
        if (post_desc_pool != VK_NULL_HANDLE) {
            vk.destroy_desc_pool(h.device, post_desc_pool, nullptr);
            post_desc_pool = VK_NULL_HANDLE;
        }
    }

    void destroy_postfx_pipelines() noexcept {
#ifdef __ANDROID__
        destroy_swapchain_views_locked();
#endif
        destroy_postfx_targets();
        for (VkPipeline* p : {&post_rcas_pip, &post_fxaa_pip, &post_copy_pip, &post_zoom_pip, &overlay_pip, &overlay_post_pip}) {
            if (*p != VK_NULL_HANDLE) {
                vk.destroy_pipeline(h.device, *p, nullptr);
                *p = VK_NULL_HANDLE;
            }
        }
        for (VkShaderModule* m : {&post_vs, &post_rcas_fs, &post_fxaa_fs, &post_copy_fs,
                                  &post_zoom_fs, &overlay_vs, &overlay_fs}) {
            if (*m != VK_NULL_HANDLE) {
                vk.destroy_shader_module(h.device, *m, nullptr);
                *m = VK_NULL_HANDLE;
            }
        }
        if (overlay_rp != VK_NULL_HANDLE) {
            vk.destroy_render_pass(h.device, overlay_rp, nullptr);
            overlay_rp = VK_NULL_HANDLE;
        }
        if (overlay_pipeline_layout != VK_NULL_HANDLE) {
            vk.destroy_pipeline_layout(h.device, overlay_pipeline_layout, nullptr);
            overlay_pipeline_layout = VK_NULL_HANDLE;
        }
        for (std::size_t i = 0; i < kFramesInFlight; ++i) {
            destroy_ring(overlay_vb[i]);
            destroy_ring(overlay_ib[i]);
        }
        overlay_attempted = false;
        overlay_ok = false;
        overlay_post_pip_attempted = false;
        post_zoom_attempted = false;
        if (post_present_rp != VK_NULL_HANDLE) {
            vk.destroy_render_pass(h.device, post_present_rp, nullptr);
            post_present_rp = VK_NULL_HANDLE;
        }
        if (post_rp != VK_NULL_HANDLE) {
            vk.destroy_render_pass(h.device, post_rp, nullptr);
            post_rp = VK_NULL_HANDLE;
        }
        if (post_pipeline_layout != VK_NULL_HANDLE) {
            vk.destroy_pipeline_layout(h.device, post_pipeline_layout, nullptr);
            post_pipeline_layout = VK_NULL_HANDLE;
        }
        if (post_dsl != VK_NULL_HANDLE) {
            vk.destroy_desc_set_layout(h.device, post_dsl, nullptr);
            post_dsl = VK_NULL_HANDLE;
        }
        if (post_sampler != VK_NULL_HANDLE) {
            vk.destroy_sampler(h.device, post_sampler, nullptr);
            post_sampler = VK_NULL_HANDLE;
        }
        post_shaders_attempted = false;
        post_shaders_ok = false;
        post_shader_status = "unused";
    }

    void update_render_report() {
        std::string passes;
        auto add_pass = [&](std::string_view name) {
            if (!passes.empty()) passes += '+';
            passes += name;
        };
        if (config.fxaa) add_pass("fxaa");
        if (config.sharpness > 0.0F) add_pass("rcas");
        if (passes.empty()) passes = "none";
        report.render_summary = "passes=" + passes + " post_shaders=" + post_shader_status;
    }

    bool compile_post_shader(std::string_view glsl, wse::asset::SpirvStage stage, VkShaderModule& out_mod,
                             std::string& err_out) {
        if (!compiler) {
            err_out = "compiler unavailable";
            return false;
        }
        std::vector<std::uint32_t> spv;
        std::string log;
        if (!compiler->compile_vulkan_glsl_to_spirv(glsl, stage, "main", spv, nullptr, &log) || spv.empty()) {
            err_out = log.empty() ? "glslang compile failed" : log;
            return false;
        }
        if (!gpu_ready) return true;
        VkShaderModuleCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = spv.size() * sizeof(std::uint32_t);
        ci.pCode = spv.data();
        if (vk.create_shader_module(h.device, &ci, nullptr, &out_mod) != VK_SUCCESS || out_mod == VK_NULL_HANDLE) {
            err_out = "vkCreateShaderModule failed";
            return false;
        }
        return true;
    }

    bool init_postfx_locked() {
        if (post_shaders_attempted) return post_shaders_ok;
        post_shaders_attempted = true;
        post_shaders_ok = false;

        static constexpr std::string_view kOverlayVert = R"(
#version 450
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aColor;
layout(push_constant) uniform PC { vec2 invExtent; uint rot; } pc;
layout(location = 0) out vec4 vColor;
void main() {
    vec2 q = aPos * pc.invExtent - 1.0;
    if (pc.rot == 1u) q = vec2(-q.y, q.x);
    else if (pc.rot == 2u) q = -q;
    else if (pc.rot == 3u) q = vec2(q.y, -q.x);
    gl_Position = vec4(q, 0.0, 1.0);
    vColor = aColor;
}
)";
        static constexpr std::string_view kOverlayFrag = R"(
#version 450
layout(location = 0) in vec4 vColor;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = vColor;
}
)";
        static constexpr std::string_view kMenuZoomFrag = R"(
#version 450
layout(set = 0, binding = 0) uniform sampler2D srcTex;
layout(push_constant) uniform PC { vec4 zoomPan; } pc;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
void main() {
    vec2 uv = pc.zoomPan.yz + (vUv - 0.5) / max(pc.zoomPan.x, 1.0);
    outColor = texture(srcTex, clamp(uv, vec2(0.0), vec2(1.0)));
}
)";

        // Cleanup helper that only tears down postfx-owned objects, never destroying live
        // overlay objects if `ensure_overlay_locked()` already initialized earlier in the run.
        auto fail_postfx = [&](std::string status) -> bool {
            for (VkPipeline* p : {&post_rcas_pip, &post_fxaa_pip, &post_copy_pip}) {
                if (*p != VK_NULL_HANDLE) {
                    vk.destroy_pipeline(h.device, *p, nullptr);
                    *p = VK_NULL_HANDLE;
                }
            }
            for (VkShaderModule* m : {&post_vs, &post_rcas_fs, &post_fxaa_fs, &post_copy_fs}) {
                if (*m != VK_NULL_HANDLE) {
                    vk.destroy_shader_module(h.device, *m, nullptr);
                    *m = VK_NULL_HANDLE;
                }
            }
            if (post_present_rp != VK_NULL_HANDLE) {
                vk.destroy_render_pass(h.device, post_present_rp, nullptr);
                post_present_rp = VK_NULL_HANDLE;
            }
            if (post_rp != VK_NULL_HANDLE) {
                vk.destroy_render_pass(h.device, post_rp, nullptr);
                post_rp = VK_NULL_HANDLE;
            }
            if (post_pipeline_layout != VK_NULL_HANDLE) {
                vk.destroy_pipeline_layout(h.device, post_pipeline_layout, nullptr);
                post_pipeline_layout = VK_NULL_HANDLE;
            }
            if (post_dsl != VK_NULL_HANDLE) {
                vk.destroy_desc_set_layout(h.device, post_dsl, nullptr);
                post_dsl = VK_NULL_HANDLE;
            }
            if (post_sampler != VK_NULL_HANDLE) {
                vk.destroy_sampler(h.device, post_sampler, nullptr);
                post_sampler = VK_NULL_HANDLE;
            }
            post_shaders_attempted = true;
            post_shaders_ok = false;
            post_shader_status = std::move(status);
            return false;
        };

        std::string err_msg;
        if (!compile_post_shader(kPostVertex, wse::asset::SpirvStage::Vertex, post_vs, err_msg) ||
            !compile_post_shader(kFsrRcas, wse::asset::SpirvStage::Fragment, post_rcas_fs, err_msg) ||
            !compile_post_shader(kFxaa, wse::asset::SpirvStage::Fragment, post_fxaa_fs, err_msg) ||
            !compile_post_shader(kPostCopy, wse::asset::SpirvStage::Fragment, post_copy_fs, err_msg) ||
            (overlay_vs == VK_NULL_HANDLE &&
             !compile_post_shader(kOverlayVert, wse::asset::SpirvStage::Vertex, overlay_vs, err_msg)) ||
            (overlay_fs == VK_NULL_HANDLE &&
             !compile_post_shader(kOverlayFrag, wse::asset::SpirvStage::Fragment, overlay_fs, err_msg)) ||
            (post_zoom_fs == VK_NULL_HANDLE &&
             !compile_post_shader(kMenuZoomFrag, wse::asset::SpirvStage::Fragment, post_zoom_fs, err_msg))) {
            report.missing_features.push_back("postfx_shaders: " + err_msg);
            return fail_postfx("failed(" + err_msg + ")");
        }

        if (!gpu_ready) {
            post_shaders_ok = true;
            post_shader_status = "ok";
            return true;
        }

        if (vk.cmd_push_constants == nullptr) {
            report.missing_features.push_back("postfx_shaders: missing vkCmdPushConstants");
            return fail_postfx("failed(missing vkCmdPushConstants)");
        }

        VkDescriptorSetLayoutBinding b{};
        b.binding = 0U;
        b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b.descriptorCount = 1U;
        b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo dsl_ci{};
        dsl_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dsl_ci.bindingCount = 1U;
        dsl_ci.pBindings = &b;
        if (vk.create_desc_set_layout(h.device, &dsl_ci, nullptr, &post_dsl) != VK_SUCCESS) {
            return fail_postfx("failed(post_dsl)");
        }

        static_assert(sizeof(RcasConstants) <= kPostVertexRotOffset, "post push-constant ranges overlap");
        std::array<VkPushConstantRange, 2> pcr{};
        pcr[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pcr[0].offset = 0U;
        pcr[0].size = sizeof(RcasConstants);
        pcr[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;  // kPostVertex's `rot`
        pcr[1].offset = kPostVertexRotOffset;
        pcr[1].size = sizeof(std::uint32_t);
        VkPipelineLayoutCreateInfo pl_ci{};
        pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pl_ci.setLayoutCount = 1U;
        pl_ci.pSetLayouts = &post_dsl;
        pl_ci.pushConstantRangeCount = static_cast<std::uint32_t>(pcr.size());
        pl_ci.pPushConstantRanges = pcr.data();
        if (vk.create_pipeline_layout(h.device, &pl_ci, nullptr, &post_pipeline_layout) != VK_SUCCESS) {
            return fail_postfx("failed(post_pipeline_layout)");
        }

        VkAttachmentDescription att{};
        att.format = VK_FORMAT_R8G8B8A8_UNORM;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkAttachmentReference cref{0U, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1U;
        sub.pColorAttachments = &cref;
        // External dependency guards against cross-frame WAR on reused `post_imgs[]` when a
        // previous frame read the attachment in FRAGMENT_SHADER_BIT before this frame overwrites it.
        VkSubpassDependency post_dep{};
        post_dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        post_dep.dstSubpass = 0U;
        post_dep.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        post_dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        post_dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        post_dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo rp_ci{};
        rp_ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rp_ci.attachmentCount = 1U;
        rp_ci.pAttachments = &att;
        rp_ci.subpassCount = 1U;
        rp_ci.pSubpasses = &sub;
        rp_ci.dependencyCount = 1U;
        rp_ci.pDependencies = &post_dep;
        if (vk.create_render_pass(h.device, &rp_ci, nullptr, &post_rp) != VK_SUCCESS) {
            return fail_postfx("failed(post_rp)");
        }
        // Swapchain-present variant of `post_rp`: only created when VK_KHR_swapchain is enabled
        // (PRESENT_SRC_KHR is a swapchain-extension layout). Same single R8G8B8A8_UNORM attachment
        // -> compatible with `post_rp` pipelines per Vulkan spec §8.2 (dependencies do not affect
        // compatibility).
        if (h.probe.swapchain_extension_enabled) {
            att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            rp_ci.dependencyCount = 0U;
            rp_ci.pDependencies = nullptr;
            if (vk.create_render_pass(h.device, &rp_ci, nullptr, &post_present_rp) != VK_SUCCESS) {
                post_present_rp = VK_NULL_HANDLE;
            }
        }

        VkSamplerCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxAnisotropy = 1.0F;
        if (vk.create_sampler(h.device, &sci, nullptr, &post_sampler) != VK_SUCCESS) {
            return fail_postfx("failed(post_sampler)");
        }

        auto make_pip = [&](VkShaderModule fs, VkPipeline& out_pip) -> bool {
            std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = post_vs;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fs;
            stages[1].pName = "main";

            VkPipelineVertexInputStateCreateInfo vi{};
            vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            VkPipelineInputAssemblyStateCreateInfo ia{};
            ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp{};
            vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            vp.viewportCount = 1U;
            vp.scissorCount = 1U;
            VkPipelineRasterizationStateCreateInfo rs{};
            rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rs.lineWidth = 1.0F;
            VkPipelineMultisampleStateCreateInfo ms{};
            ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo ds{};
            ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
            VkPipelineColorBlendAttachmentState cba{};
            cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            VkPipelineColorBlendStateCreateInfo cb{};
            cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            cb.attachmentCount = 1U;
            cb.pAttachments = &cba;
            std::array<VkDynamicState, 2> dyn_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dy{};
            dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dy.dynamicStateCount = 2U;
            dy.pDynamicStates = dyn_states.data();

            VkGraphicsPipelineCreateInfo gpci{};
            gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            gpci.stageCount = 2U;
            gpci.pStages = stages.data();
            gpci.pVertexInputState = &vi;
            gpci.pInputAssemblyState = &ia;
            gpci.pViewportState = &vp;
            gpci.pRasterizationState = &rs;
            gpci.pMultisampleState = &ms;
            gpci.pDepthStencilState = &ds;
            gpci.pColorBlendState = &cb;
            gpci.pDynamicState = &dy;
            gpci.layout = post_pipeline_layout;
            gpci.renderPass = post_rp;
            return vk.create_graphics_pipelines(h.device, pipeline_cache, 1U, &gpci, nullptr, &out_pip) == VK_SUCCESS;
        };

        if (!make_pip(post_rcas_fs, post_rcas_pip) ||
            !make_pip(post_fxaa_fs, post_fxaa_pip) ||
            !make_pip(post_copy_fs, post_copy_pip)) {
            return fail_postfx("failed(post_pipeline)");
        }

        post_shaders_ok = true;
        post_shader_status = "ok";
        return true;
    }

    bool ensure_postfx_targets_locked(bool need_offscreen_imgs = true) {
        if (!gpu_ready || bb_img == VK_NULL_HANDLE || bb_view == VK_NULL_HANDLE) return false;
        if (!init_postfx_locked()) return false;
        if (post_bb_ds == VK_NULL_HANDLE) {
            // Only manage `post_desc_pool` here — never destroy a live `overlay_bb_fb` that may
            // still be in flight from an earlier overlay-only frame.
            auto cleanup_post_desc_pool = [&]() noexcept {
                post_bb_ds = VK_NULL_HANDLE;
                post_imgs[0].ds = VK_NULL_HANDLE;
                post_imgs[1].ds = VK_NULL_HANDLE;
                if (post_desc_pool != VK_NULL_HANDLE) {
                    vk.destroy_desc_pool(h.device, post_desc_pool, nullptr);
                    post_desc_pool = VK_NULL_HANDLE;
                }
            };
            cleanup_post_desc_pool();
            VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3U};
            VkDescriptorPoolCreateInfo dpci{};
            dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            dpci.maxSets = 3U;
            dpci.poolSizeCount = 1U;
            dpci.pPoolSizes = &ps;
            if (vk.create_desc_pool(h.device, &dpci, nullptr, &post_desc_pool) != VK_SUCCESS) {
                cleanup_post_desc_pool();
                return false;
            }
            std::array<VkDescriptorSetLayout, 3> layouts{post_dsl, post_dsl, post_dsl};
            std::array<VkDescriptorSet, 3> sets{};
            VkDescriptorSetAllocateInfo dsai{};
            dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            dsai.descriptorPool = post_desc_pool;
            dsai.descriptorSetCount = 3U;
            dsai.pSetLayouts = layouts.data();
            if (vk.allocate_desc_sets(h.device, &dsai, sets.data()) != VK_SUCCESS) {
                cleanup_post_desc_pool();
                return false;
            }
            post_bb_ds = sets[0];
            post_imgs[0].ds = sets[1];
            post_imgs[1].ds = sets[2];
            VkDescriptorImageInfo bb_dii{post_sampler, bb_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet w{};
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = post_bb_ds;
            w.dstBinding = 0U;
            w.descriptorCount = 1U;
            w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w.pImageInfo = &bb_dii;
            vk.update_desc_sets(h.device, 1U, &w, 0U, nullptr);
        }
        if (!need_offscreen_imgs) return true;
        if (post_imgs[0].img != VK_NULL_HANDLE && post_imgs[1].img != VK_NULL_HANDLE) {
            return true;
        }

        // On failure allocating `post_imgs[]`, only tear down `post_imgs[]` so live in-flight
        // `post_desc_pool` / `post_bb_ds` / `overlay_bb_fb` from prior frames are never touched.
        auto cleanup_post_imgs = [&]() noexcept {
            for (PostImg& p : post_imgs) {
                if (p.fb != VK_NULL_HANDLE) {
                    vk.destroy_framebuffer(h.device, p.fb, nullptr);
                    p.fb = VK_NULL_HANDLE;
                }
                if (p.view != VK_NULL_HANDLE) {
                    vk.destroy_image_view(h.device, p.view, nullptr);
                    p.view = VK_NULL_HANDLE;
                }
                if (p.img != VK_NULL_HANDLE) {
                    vk.destroy_image(h.device, p.img, nullptr);
                    p.img = VK_NULL_HANDLE;
                }
                alloc.free(p.mem);
                p.layout = VK_IMAGE_LAYOUT_UNDEFINED;
            }
        };

        for (std::size_t i = 0; i < 2U; ++i) {
            PostImg& p = post_imgs[i];
            if (p.img != VK_NULL_HANDLE) continue;
            VkImageCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = VK_FORMAT_R8G8B8A8_UNORM;
            ici.extent = {bb_width, bb_height, 1U};
            ici.mipLevels = 1U;
            ici.arrayLayers = 1U;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (vk.create_image(h.device, &ici, nullptr, &p.img) != VK_SUCCESS) {
                cleanup_post_imgs();
                return false;
            }
            VkMemoryRequirements reqs{};
            vk.get_image_mem_reqs(h.device, p.img, &reqs);
            if (!alloc.alloc(reqs, true, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, p.mem, &last_error) ||
                vk.bind_image_memory(h.device, p.img, p.mem.memory, p.mem.offset) != VK_SUCCESS) {
                cleanup_post_imgs();
                return false;
            }
            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = p.img;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
            if (vk.create_image_view(h.device, &ivci, nullptr, &p.view) != VK_SUCCESS) {
                cleanup_post_imgs();
                return false;
            }
            VkFramebufferCreateInfo fbci{};
            fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fbci.renderPass = post_rp;
            fbci.attachmentCount = 1U;
            fbci.pAttachments = &p.view;
            fbci.width = bb_width;
            fbci.height = bb_height;
            fbci.layers = 1U;
            if (vk.create_framebuffer(h.device, &fbci, nullptr, &p.fb) != VK_SUCCESS) {
                cleanup_post_imgs();
                return false;
            }
            p.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        }

        std::array<VkDescriptorImageInfo, 2> dii{
            VkDescriptorImageInfo{post_sampler, post_imgs[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            VkDescriptorImageInfo{post_sampler, post_imgs[1].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        };
        std::array<VkWriteDescriptorSet, 2> writes{};
        for (std::size_t i = 0; i < 2U; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = post_imgs[i].ds;
            writes[i].dstBinding = 0U;
            writes[i].descriptorCount = 1U;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &dii[i];
        }
        vk.update_desc_sets(h.device, 2U, writes.data(), 0U, nullptr);
        return true;
    }

    bool ensure_overlay_locked() {
        if (!gpu_ready || bb_img == VK_NULL_HANDLE || bb_view == VK_NULL_HANDLE) return false;
        auto make_overlay_pip = [&](VkRenderPass rp, VkPipeline& out_pip) -> bool {
            std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = overlay_vs;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = overlay_fs;
            stages[1].pName = "main";

            VkVertexInputBindingDescription vbind{0U, sizeof(OverlayVertex), VK_VERTEX_INPUT_RATE_VERTEX};
            std::array<VkVertexInputAttributeDescription, 2> vattrs{
                VkVertexInputAttributeDescription{0U, 0U, VK_FORMAT_R32G32_SFLOAT, 0U},
                VkVertexInputAttributeDescription{1U, 0U, VK_FORMAT_R32G32B32A32_SFLOAT,
                                                  static_cast<std::uint32_t>(sizeof(float) * 2U)},
            };
            VkPipelineVertexInputStateCreateInfo vi{};
            vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            vi.vertexBindingDescriptionCount = 1U;
            vi.pVertexBindingDescriptions = &vbind;
            vi.vertexAttributeDescriptionCount = 2U;
            vi.pVertexAttributeDescriptions = vattrs.data();

            VkPipelineInputAssemblyStateCreateInfo ia{};
            ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

            VkPipelineViewportStateCreateInfo vp{};
            vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            vp.viewportCount = 1U;
            vp.scissorCount = 1U;

            VkPipelineRasterizationStateCreateInfo rs{};
            rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
            rs.lineWidth = 1.0F;

            VkPipelineMultisampleStateCreateInfo ms{};
            ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

            VkPipelineDepthStencilStateCreateInfo ds{};
            ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

            VkPipelineColorBlendAttachmentState cba{};
            cba.blendEnable = VK_TRUE;
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.colorBlendOp = VK_BLEND_OP_ADD;
            cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.alphaBlendOp = VK_BLEND_OP_ADD;
            cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            VkPipelineColorBlendStateCreateInfo cb{};
            cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            cb.attachmentCount = 1U;
            cb.pAttachments = &cba;

            std::array<VkDynamicState, 2> dyn_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dy{};
            dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dy.dynamicStateCount = 2U;
            dy.pDynamicStates = dyn_states.data();

            VkGraphicsPipelineCreateInfo gpci{};
            gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            gpci.stageCount = 2U;
            gpci.pStages = stages.data();
            gpci.pVertexInputState = &vi;
            gpci.pInputAssemblyState = &ia;
            gpci.pViewportState = &vp;
            gpci.pRasterizationState = &rs;
            gpci.pMultisampleState = &ms;
            gpci.pDepthStencilState = &ds;
            gpci.pColorBlendState = &cb;
            gpci.pDynamicState = &dy;
            gpci.layout = overlay_pipeline_layout;
            gpci.renderPass = rp;
            return vk.create_graphics_pipelines(h.device, pipeline_cache, 1U, &gpci, nullptr, &out_pip) == VK_SUCCESS;
        };
        if (!overlay_attempted) {
            overlay_attempted = true;
            overlay_ok = false;
            static constexpr std::string_view kOverlayVert = R"(
#version 450
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec4 aColor;
layout(push_constant) uniform PC { vec2 invExtent; uint rot; } pc;
layout(location = 0) out vec4 vColor;
void main() {
    vec2 q = aPos * pc.invExtent - 1.0;
    if (pc.rot == 1u) q = vec2(-q.y, q.x);
    else if (pc.rot == 2u) q = -q;
    else if (pc.rot == 3u) q = vec2(q.y, -q.x);
    gl_Position = vec4(q, 0.0, 1.0);
    vColor = aColor;
}
)";
            static constexpr std::string_view kOverlayFrag = R"(
#version 450
layout(location = 0) in vec4 vColor;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = vColor;
}
)";
            std::string err_msg;
            if ((overlay_vs == VK_NULL_HANDLE &&
                 !compile_post_shader(kOverlayVert, wse::asset::SpirvStage::Vertex, overlay_vs, err_msg)) ||
                (overlay_fs == VK_NULL_HANDLE &&
                 !compile_post_shader(kOverlayFrag, wse::asset::SpirvStage::Fragment, overlay_fs, err_msg))) {
                return false;
            }
            if (vk.cmd_push_constants == nullptr) return false;

            VkPushConstantRange pcr{};
            pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
            pcr.offset = 0U;
            pcr.size = sizeof(float) * 2U + sizeof(std::uint32_t);  // invExtent, rot
            VkPipelineLayoutCreateInfo pl_ci{};
            pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            pl_ci.pushConstantRangeCount = 1U;
            pl_ci.pPushConstantRanges = &pcr;
            if (vk.create_pipeline_layout(h.device, &pl_ci, nullptr, &overlay_pipeline_layout) != VK_SUCCESS) {
                return false;
            }

            VkAttachmentDescription att{};
            att.format = VK_FORMAT_R8G8B8A8_UNORM;
            att.samples = VK_SAMPLE_COUNT_1_BIT;
            att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            VkAttachmentReference cref{0U, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription sub{};
            sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sub.colorAttachmentCount = 1U;
            sub.pColorAttachments = &cref;
            // Explicit external dependency so tile-based GPUs (Mali/Adreno) finish the preceding
            // scene/post-FX color-attachment write before LOAD_OP_LOAD blends the touch overlay.
            VkSubpassDependency dep{};
            dep.srcSubpass = VK_SUBPASS_EXTERNAL;
            dep.dstSubpass = 0U;
            dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            VkRenderPassCreateInfo rp_ci{};
            rp_ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
            rp_ci.attachmentCount = 1U;
            rp_ci.pAttachments = &att;
            rp_ci.subpassCount = 1U;
            rp_ci.pSubpasses = &sub;
            rp_ci.dependencyCount = 1U;
            rp_ci.pDependencies = &dep;
            if (vk.create_render_pass(h.device, &rp_ci, nullptr, &overlay_rp) != VK_SUCCESS) {
                return false;
            }
            if (!make_overlay_pip(overlay_rp, overlay_pip)) {
                return false;
            }
            for (std::size_t i = 0; i < kFramesInFlight; ++i) {
                if (!create_host_ring(overlay_vb[i], kOverlayVbBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &last_error) ||
                    !create_host_ring(overlay_ib[i], kOverlayIbBytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &last_error)) {
                    return false;
                }
            }
            overlay_frame.vertices.reserve(4096U);
            overlay_frame.indices.reserve(12288U);
            overlay_ok = true;
        }
        if (!overlay_ok) return false;
        // Lazily create `overlay_post_pip` once when `post_rp` exists (even if overlay initialized
        // before postfx, e.g. FXAA toggled on mid-run or direct swapchain present activated later).
        if (!overlay_post_pip_attempted && overlay_post_pip == VK_NULL_HANDLE && post_rp != VK_NULL_HANDLE &&
            overlay_vs != VK_NULL_HANDLE && overlay_fs != VK_NULL_HANDLE &&
            overlay_pipeline_layout != VK_NULL_HANDLE) {
            overlay_post_pip_attempted = true;
            if (!make_overlay_pip(post_rp, overlay_post_pip)) {
                overlay_post_pip = VK_NULL_HANDLE;
            }
        }

        auto make_fb = [&](VkImageView view, VkFramebuffer& dst) -> bool {
            if (dst != VK_NULL_HANDLE || view == VK_NULL_HANDLE) return dst != VK_NULL_HANDLE;
            VkFramebufferCreateInfo fbci{};
            fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fbci.renderPass = overlay_rp;
            fbci.attachmentCount = 1U;
            fbci.pAttachments = &view;
            fbci.width = bb_width;
            fbci.height = bb_height;
            fbci.layers = 1U;
            return vk.create_framebuffer(h.device, &fbci, nullptr, &dst) == VK_SUCCESS;
        };
        if (!make_fb(bb_view, overlay_bb_fb)) return false;
        for (std::size_t i = 0; i < 2U; ++i) {
            if (post_imgs[i].view != VK_NULL_HANDLE) {
                (void)make_fb(post_imgs[i].view, overlay_post_fbs[i]);
            }
        }
        return true;
    }

    bool ensure_menu_zoom_pipeline_locked() {
        if (post_zoom_pip != VK_NULL_HANDLE) return true;
        if (post_zoom_attempted) return false;
        if (!init_postfx_locked()) return false;
        post_zoom_attempted = true;
        static constexpr std::string_view kMenuZoomFrag = R"(
#version 450
layout(set = 0, binding = 0) uniform sampler2D srcTex;
layout(push_constant) uniform PC { vec4 zoomPan; } pc;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
void main() {
    vec2 uv = pc.zoomPan.yz + (vUv - 0.5) / max(pc.zoomPan.x, 1.0);
    outColor = texture(srcTex, clamp(uv, vec2(0.0), vec2(1.0)));
}
)";
        std::string err_msg;
        if (post_zoom_fs == VK_NULL_HANDLE &&
            !compile_post_shader(kMenuZoomFrag, wse::asset::SpirvStage::Fragment, post_zoom_fs, err_msg)) {
            return false;
        }
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = post_vs;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = post_zoom_fs;
        stages[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1U;
        vp.scissorCount = 1U;
        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
        rs.lineWidth = 1.0F;
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1U;
        cb.pAttachments = &cba;
        std::array<VkDynamicState, 2> dyn_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dy{};
        dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dy.dynamicStateCount = 2U;
        dy.pDynamicStates = dyn_states.data();
        VkGraphicsPipelineCreateInfo gpci{};
        gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpci.stageCount = 2U;
        gpci.pStages = stages.data();
        gpci.pVertexInputState = &vi;
        gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vp;
        gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms;
        gpci.pDepthStencilState = &ds;
        gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &dy;
        gpci.layout = post_pipeline_layout;
        gpci.renderPass = post_rp;
        return vk.create_graphics_pipelines(h.device, pipeline_cache, 1U, &gpci, nullptr, &post_zoom_pip) == VK_SUCCESS;
    }

    // `out_w` x `out_h`: the region of the output image the frame occupies (the back buffer's
    // size, or the render size when the CPU copy reads back at the render size): the overlay,
    // built in back-buffer pixels, is drawn scaled into it.
    // Builds this frame's touch overlay into the slot's ring buffers: the number of indices to draw
    // (0: nothing to draw).
    std::uint32_t prepare_touch_overlay_locked() {
        if (!config.build_touch_overlay || !gpu_ready || bb_width == 0U || bb_height == 0U) return 0U;
        if (!config.build_touch_overlay(overlay_frame, bb_width, bb_height)) return 0U;
        if (overlay_frame.vertices.empty() || overlay_frame.indices.empty()) return 0U;
        if (!ensure_overlay_locked() || !ensure_frame_recording()) return 0U;

        const std::size_t slot = cur_slot % kFramesInFlight;
        RingBuf& vb = overlay_vb[slot];
        RingBuf& ib = overlay_ib[slot];
        if (vb.mem.mapped == nullptr || ib.mem.mapped == nullptr) return 0U;

        const std::size_t max_v = static_cast<std::size_t>(kOverlayVbBytes / sizeof(OverlayVertex));
        const std::size_t max_i = static_cast<std::size_t>(kOverlayIbBytes / sizeof(std::uint32_t));
        const std::size_t v_count = std::min(overlay_frame.vertices.size(), max_v);
        const std::size_t i_count = std::min(overlay_frame.indices.size(), max_i);
        if (v_count == 0U || i_count == 0U) return 0U;

        auto* vdst = static_cast<OverlayVertex*>(vb.mem.mapped);
        for (std::size_t i = 0U; i < v_count; ++i) {
            const GeometryVertex& s = overlay_frame.vertices[i];
            vdst[i] = OverlayVertex{s.x, s.y, s.r, s.g, s.b, s.a};
        }
        auto* idst = static_cast<std::uint32_t*>(ib.mem.mapped);
        std::size_t valid_indices = 0U;
        for (std::size_t i = 0U; i + 2U < i_count; i += 3U) {
            const std::int32_t i0 = overlay_frame.indices[i];
            const std::int32_t i1 = overlay_frame.indices[i + 1U];
            const std::int32_t i2 = overlay_frame.indices[i + 2U];
            if (i0 < 0 || i1 < 0 || i2 < 0 ||
                static_cast<std::size_t>(i0) >= v_count ||
                static_cast<std::size_t>(i1) >= v_count ||
                static_cast<std::size_t>(i2) >= v_count) {
                continue;
            }
            idst[valid_indices++] = static_cast<std::uint32_t>(i0);
            idst[valid_indices++] = static_cast<std::uint32_t>(i1);
            idst[valid_indices++] = static_cast<std::uint32_t>(i2);
        }
        if (valid_indices == 0U) return 0U;

        alloc.flush(vb.mem, 0U, v_count * sizeof(OverlayVertex));
        alloc.flush(ib.mem, 0U, valid_indices * sizeof(std::uint32_t));
        return static_cast<std::uint32_t>(valid_indices);
    }

    // Draws the prepared overlay (`index_count` from `prepare_touch_overlay_locked`) inside the
    // render pass being recorded, scaled into `out_w` x `out_h`. The overlay pipeline is made for
    // `overlay_rp`; it can run in `post_rp` too, as both have one R8G8B8A8 attachment.
    void record_touch_overlay_locked(std::uint32_t index_count, std::uint32_t out_w, std::uint32_t out_h,
                                     VkPipeline pip, std::uint32_t rot = 0U) {
        const std::size_t slot = cur_slot % kFramesInFlight;
        vk.cmd_bind_pipeline(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pip);
        VkViewport vp{0.0F, 0.0F, static_cast<float>(out_w), static_cast<float>(out_h), 0.0F, 1.0F};
        VkRect2D sc{{0, 0}, {out_w, out_h}};
        vk.cmd_set_viewport(frame_cmd, 0U, 1U, &vp);
        vk.cmd_set_scissor(frame_cmd, 0U, 1U, &sc);
        struct {
            float inv_ext[2];
            std::uint32_t rot;
        } const pc{{2.0F / static_cast<float>(bb_width), 2.0F / static_cast<float>(bb_height)}, rot};
        vk.cmd_push_constants(frame_cmd, overlay_pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0U, sizeof(pc), &pc);
        const VkDeviceSize zero_off = 0U;
        vk.cmd_bind_vertex_buffers(frame_cmd, 0U, 1U, &overlay_vb[slot].buf, &zero_off);
        vk.cmd_bind_index_buffer(frame_cmd, overlay_ib[slot].buf, 0U, VK_INDEX_TYPE_UINT32);
        vk.cmd_draw_indexed(frame_cmd, index_count, 1U, 0U, 0, 0U);
    }

    // The overlay as a render pass of its own, for a frame no post pass ends (no upscale, FXAA,
    // sharpening or zoom): it loads and stores the whole output image once more.
    void run_touch_overlay_pass_locked(VkImage& out_img, VkImageLayout& out_layout, std::uint32_t out_w,
                                       std::uint32_t out_h, std::uint32_t prepared_index_count = UINT32_MAX) {
        if (out_w == 0U || out_h == 0U || out_layout == VK_IMAGE_LAYOUT_UNDEFINED) return;
        const std::uint32_t index_count =
            (prepared_index_count != UINT32_MAX) ? prepared_index_count : prepare_touch_overlay_locked();
        if (index_count == 0U) return;
        // Ensure `overlay_post_fbs[]` exist even if `post_imgs[]` were lazily created after
        // `prepare_touch_overlay_locked()` ran.
        if (!ensure_overlay_locked()) return;
        VkFramebuffer target_fb = VK_NULL_HANDLE;
        if (out_img == bb_img) {
            target_fb = overlay_bb_fb;
        } else if (out_img == post_imgs[0].img) {
            target_fb = overlay_post_fbs[0];
        } else if (out_img == post_imgs[1].img) {
            target_fb = overlay_post_fbs[1];
        }
        if (target_fb == VK_NULL_HANDLE) return;
        if (out_layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
            VkImageMemoryBarrier bar{};
            bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            bar.oldLayout = out_layout;
            bar.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bar.image = out_img;
            bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
            const bool from_shader_read = (out_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            bar.srcAccessMask = from_shader_read ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            bar.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            vk.cmd_pipeline_barrier(frame_cmd,
                                    from_shader_read ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                                     : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
            out_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            if (out_img == bb_img) bb_layout = out_layout;
        }

        VkRenderPassBeginInfo rpbi{};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = overlay_rp;
        rpbi.framebuffer = target_fb;
        rpbi.renderArea = {{0, 0}, {out_w, out_h}};
        mark_pass_start(pass_key(PassKind::Overlay));
        vk.cmd_begin_render_pass(frame_cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        record_touch_overlay_locked(index_count, out_w, out_h, overlay_pip);
        vk.cmd_end_render_pass(frame_cmd);
        mark_pass_end();

        // The overlay bound its own vertex/index buffers, viewport and scissor: forget every
        // cached binding, not just the pipeline, or the next game draw would skip rebinding them.
        reset_bound_state();
    }

    void run_postfx_passes_locked(VkImage& out_img, VkImageLayout& out_layout,
                                  DirectPresentTarget* direct = nullptr) {
        out_img = bb_img;
        out_layout = bb_layout;
        const bool do_fxaa = config.fxaa;
        const bool do_rcas = (config.sharpness > 0.0F);
        std::array<float, 3> zoom_pan{1.0F, 0.5F, 0.5F};
        if (config.query_menu_zoom) {
            zoom_pan = config.query_menu_zoom();
        }
        const bool do_zoom = (zoom_pan[0] > 1.01F);
        const bool want_direct = (direct != nullptr && direct->img != VK_NULL_HANDLE &&
                                  direct->fb != VK_NULL_HANDLE && direct->rp != VK_NULL_HANDLE);

        // The touch overlay is drawn inside the last post pass when there is one: as a pass of its own
        // it loaded and stored the whole 2412x1080 output once more (1.6 ms of GPU a frame on a
        // Mali-G68, 2026-12-02 "gpu passes:"). When `direct` is set, the last pass (or a 1:1 copy
        // pass when no postfx is active) renders straight into the swapchain image, skipping the
        // extra post-image store + vkCmdCopyImage (~1.2-1.5 ms on Mali-G68).
        bool overlay_done = false;
        std::uint32_t prepared_overlay_n = UINT32_MAX;
        if (do_fxaa || do_rcas || do_zoom || want_direct) {
            if (ensure_postfx_targets_locked(false) && ensure_frame_recording()) {
                const std::uint32_t overlay_n = prepare_touch_overlay_locked();
                prepared_overlay_n = overlay_n;
                const bool can_overlay_in_post = (overlay_n == 0U || overlay_post_pip != VK_NULL_HANDLE);
                const bool use_direct = want_direct && can_overlay_in_post && (post_copy_pip != VK_NULL_HANDLE);
                const bool will_zoom = do_zoom && ensure_menu_zoom_pipeline_locked();
                const int fx_passes = (do_fxaa ? 1 : 0) + (do_rcas ? 1 : 0) + (will_zoom ? 1 : 0);
                const bool any_fx = (fx_passes > 0);
                // Only allocate the two full-screen offscreen `post_imgs[]` (~21 MiB at 2412x1080)
                // when an intermediate or offscreen post pass actually needs them.
                const bool need_offscreen = (!use_direct && any_fx) || (fx_passes >= 2);
                const bool targets_ok = !need_offscreen || ensure_postfx_targets_locked(true);

                if (targets_ok && (any_fx || use_direct)) {
                    VkImage src_img = bb_img;
                    VkImageLayout src_layout = bb_layout;
                    VkDescriptorSet src_ds = post_bb_ds;
                    int dst_idx = 0;

                    auto run_pass = [&](VkPipeline pip, VkDescriptorSet ds, const void* pc_data,
                                        std::uint32_t pc_size, bool last, PassKind kind) {
                        if (src_layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                            VkImageMemoryBarrier bar{};
                            bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                            bar.oldLayout = src_layout;
                            bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                            bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                            bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                            bar.image = src_img;
                            bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                            bar.srcAccessMask = (src_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
                                                    ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                                    : 0U;
                            bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                            vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, nullptr, 0U, nullptr,
                                                    1U, &bar);
                            if (src_img == bb_img) bb_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                            else if (src_img == post_imgs[0].img) post_imgs[0].layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                            else if (src_img == post_imgs[1].img) post_imgs[1].layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                        }

                        const bool to_direct = (last && use_direct);
                        PostImg& dst = post_imgs[static_cast<std::size_t>(dst_idx)];
                        const std::uint32_t pass_w = to_direct ? direct->width : bb_width;
                        const std::uint32_t pass_h = to_direct ? direct->height : bb_height;
                        if (to_direct) {
                            // Transition swapchain image UNDEFINED -> COLOR_ATTACHMENT_OPTIMAL.
                            // srcStage = COLOR_ATTACHMENT_OUTPUT_BIT chains after the acquire
                            // semaphore wait at COLOR_ATTACHMENT_OUTPUT_BIT in vkQueueSubmit.
                            VkImageMemoryBarrier sc_bar{};
                            sc_bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                            sc_bar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                            sc_bar.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                            sc_bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                            sc_bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                            sc_bar.image = direct->img;
                            sc_bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                            sc_bar.srcAccessMask = 0U;
                            sc_bar.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                            vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0U, 0U, nullptr,
                                                    0U, nullptr, 1U, &sc_bar);
                        }

                        VkRenderPassBeginInfo rpbi{};
                        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
                        rpbi.renderPass = to_direct ? direct->rp : post_rp;
                        rpbi.framebuffer = to_direct ? direct->fb : dst.fb;
                        rpbi.renderArea = {{0, 0}, {pass_w, pass_h}};
                        mark_pass_start(pass_key(kind));
                        vk.cmd_begin_render_pass(frame_cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
                        vk.cmd_bind_pipeline(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pip);
                        VkViewport vp{0.0F, 0.0F, static_cast<float>(pass_w), static_cast<float>(pass_h), 0.0F, 1.0F};
                        VkRect2D sc{{0, 0}, {pass_w, pass_h}};
                        vk.cmd_set_viewport(frame_cmd, 0U, 1U, &vp);
                        vk.cmd_set_scissor(frame_cmd, 0U, 1U, &sc);
                        vk.cmd_bind_desc_sets(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, post_pipeline_layout,
                                              0U, 1U, &ds, 0U, nullptr);
                        if (pc_size > 0U && pc_data != nullptr) {
                            vk.cmd_push_constants(frame_cmd, post_pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT,
                                                  0U, pc_size, pc_data);
                        }
                        const std::uint32_t rot = to_direct ? direct->rot : 0U;
                        vk.cmd_push_constants(frame_cmd, post_pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT,
                                              kPostVertexRotOffset, sizeof(rot), &rot);
                        vk.cmd_draw(frame_cmd, 3U, 1U, 0U, 0U);
                        if (last && overlay_n != 0U && overlay_post_pip != VK_NULL_HANDLE) {
                            record_touch_overlay_locked(overlay_n, pass_w, pass_h, overlay_post_pip, rot);
                            overlay_done = true;
                        }
                        vk.cmd_end_render_pass(frame_cmd);
                        mark_pass_end();

                        if (to_direct) {
                            direct->wrote = true;
                            src_img = direct->img;
                            src_layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                        } else {
                            dst.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                            src_img = dst.img;
                            src_layout = dst.layout;
                            src_ds = dst.ds;
                            dst_idx = 1 - dst_idx;
                        }
                    };

                    if (any_fx) {
                        if (do_fxaa) {
                            const float fxaa_pc[2] = {0.166F, 0.0833F};
                            static_assert(sizeof(fxaa_pc) <= sizeof(RcasConstants), "post push-constant range");
                            run_pass(post_fxaa_pip, src_ds, fxaa_pc, sizeof(fxaa_pc), !do_rcas && !will_zoom,
                                     PassKind::PostFx);
                        }
                        if (do_rcas) {
                            const RcasConstants con = rcas_constants(config.sharpness);
                            run_pass(post_rcas_pip, src_ds, con.con, sizeof(con.con), !will_zoom,
                                     PassKind::PostFx);
                        }
                        if (will_zoom) {
                            const float zpc[4] = {zoom_pan[0], zoom_pan[1], zoom_pan[2], 0.0F};
                            static_assert(sizeof(zpc) <= sizeof(RcasConstants), "post push-constant range");
                            run_pass(post_zoom_pip, src_ds, zpc, sizeof(zpc), true, PassKind::PostFx);
                        }
                    } else {
                        // Direct copy (+ optional touch overlay) straight into the swapchain.
                        run_pass(post_copy_pip, src_ds, nullptr, 0U, true,
                                 overlay_n != 0U ? PassKind::Overlay : PassKind::PostFx);
                    }

                    // Post passes bound descriptor set 0 with another layout (disturbing the game's
                    // UBO set), their viewport and scissor: forget every cached binding.
                    reset_bound_state();
                    out_img = src_img;
                    out_layout = src_layout;
                }
            }
        }

        // Otherwise a touch overlay pass of its own at full resolution.
        if (!overlay_done && (direct == nullptr || !direct->wrote)) {
            run_touch_overlay_pass_locked(out_img, out_layout, bb_width, bb_height, prepared_overlay_n);
        }
    }

    void destroy_backbuffer() noexcept {
        destroy_target_framebuffers();
        destroy_postfx_targets();
        if (bb_fb != VK_NULL_HANDLE) {
            vk.destroy_framebuffer(h.device, bb_fb, nullptr);
            bb_fb = VK_NULL_HANDLE;
        }
        if (bb_view != VK_NULL_HANDLE) {
            vk.destroy_image_view(h.device, bb_view, nullptr);
            bb_view = VK_NULL_HANDLE;
        }
        if (bb_img != VK_NULL_HANDLE) {
            vk.destroy_image(h.device, bb_img, nullptr);
            bb_img = VK_NULL_HANDLE;
        }
        alloc.free(bb_mem);
        bb_layout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (depth_view != VK_NULL_HANDLE) {
            vk.destroy_image_view(h.device, depth_view, nullptr);
            depth_view = VK_NULL_HANDLE;
        }
        if (depth_img != VK_NULL_HANDLE) {
            vk.destroy_image(h.device, depth_img, nullptr);
            depth_img = VK_NULL_HANDLE;
        }
        alloc.free(depth_mem);
        depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }

    void load_pipeline_cache() {
        if (vk.create_pipeline_cache == nullptr) {
            report.pipeline_cache_active = false;
            report.missing_features.push_back("VkPipelineCache(missing proc)");
            return;
        }
        std::vector<std::uint8_t> init_data;
        if (!config.pipeline_cache_path.empty()) {
            std::ifstream in(config.pipeline_cache_path, std::ios::binary);
            if (in) {
                init_data.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            }
        }
        VkPipelineCacheCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
        ci.initialDataSize = init_data.size();
        ci.pInitialData = init_data.empty() ? nullptr : init_data.data();
        if (vk.create_pipeline_cache(h.device, &ci, nullptr, &pipeline_cache) == VK_SUCCESS &&
            pipeline_cache != VK_NULL_HANDLE) {
            report.pipeline_cache_active = true;
        } else {
            pipeline_cache = VK_NULL_HANDLE;
            report.pipeline_cache_active = false;
            report.missing_features.push_back("VkPipelineCache(fallback none)");
        }
    }

    [[nodiscard]] std::vector<std::uint8_t> pipeline_cache_data() noexcept {
        std::vector<std::uint8_t> data;
        if (pipeline_cache == VK_NULL_HANDLE || vk.get_pipeline_cache_data == nullptr) return data;
        std::size_t sz = 0;
        if (vk.get_pipeline_cache_data(h.device, pipeline_cache, &sz, nullptr) != VK_SUCCESS || sz == 0) return data;
        data.resize(sz);
        if (vk.get_pipeline_cache_data(h.device, pipeline_cache, &sz, data.data()) != VK_SUCCESS) data.clear();
        data.resize(std::min(sz, data.size()));
        return data;
    }

    void save_pipeline_cache() noexcept {
        if (config.pipeline_cache_path.empty()) return;
        (void)write_file_atomic(config.pipeline_cache_path, pipeline_cache_data());
    }

    bool submit_upload(VkCommandBuffer cmd, std::string* err = nullptr) {
        const VkResult urfr = vk.reset_fences(h.device, 1U, &upload_fence);
        if (urfr != VK_SUCCESS) {
            note_vk_result_locked("vkResetFences(upload)", urfr);
            if (err != nullptr && err != &last_error) *err = last_error;
            return false;
        }
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1U;
        si.pCommandBuffers = &cmd;
        const VkResult usr = vk.queue_submit(h.graphics_queue, 1U, &si, upload_fence);
        if (usr != VK_SUCCESS) {
            note_vk_result_locked("vkQueueSubmit(upload)", usr);
            if (err != nullptr && err != &last_error) *err = last_error;
            return false;
        }
        const VkResult uwr = vk.wait_for_fences(h.device, 1U, &upload_fence, VK_TRUE, 10'000'000'000ULL);
        if (uwr != VK_SUCCESS) {
            note_vk_result_locked("vkWaitForFences(upload)", uwr);
            if (err != nullptr && err != &last_error) *err = last_error;
            return false;
        }
        return true;
    }

    bool ensure_staging(VkDeviceSize needed, std::string* err = nullptr) {
        if (staging_buf != VK_NULL_HANDLE && staging_cap >= needed) return true;
        if (staging_buf != VK_NULL_HANDLE) {
            vk.destroy_buffer(h.device, staging_buf, nullptr);
            staging_buf = VK_NULL_HANDLE;
        }
        alloc.free(staging_mem);
        staging_cap = 0;
        const VkDeviceSize cap = std::max<VkDeviceSize>(needed, 1024ULL * 1024ULL);
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = cap;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vk.create_buffer(h.device, &bi, nullptr, &staging_buf) != VK_SUCCESS) {
            set_err(err, "vkCreateBuffer(staging) failed");
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_buffer_mem_reqs(h.device, staging_buf, &reqs);
        if (!alloc.alloc(reqs, false, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging_mem, err) ||
            vk.bind_buffer_memory(h.device, staging_buf, staging_mem.memory, staging_mem.offset) != VK_SUCCESS) {
            vk.destroy_buffer(h.device, staging_buf, nullptr);
            staging_buf = VK_NULL_HANDLE;
            alloc.free(staging_mem);
            return false;
        }
        staging_cap = cap;
        return true;
    }

    bool ensure_readback(VkDeviceSize needed, std::string* err = nullptr) {
        if (readback_buf != VK_NULL_HANDLE && readback_cap >= needed) return true;
        if (readback_buf != VK_NULL_HANDLE) {
            vk.destroy_buffer(h.device, readback_buf, nullptr);
            readback_buf = VK_NULL_HANDLE;
        }
        alloc.free(readback_mem);
        readback_cap = 0;
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = needed;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vk.create_buffer(h.device, &bi, nullptr, &readback_buf) != VK_SUCCESS) {
            set_err(err, "vkCreateBuffer(readback) failed");
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_buffer_mem_reqs(h.device, readback_buf, &reqs);
        if (!alloc.alloc(reqs, false, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                         VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                         readback_mem, err) ||
            vk.bind_buffer_memory(h.device, readback_buf, readback_mem.memory, readback_mem.offset) != VK_SUCCESS) {
            vk.destroy_buffer(h.device, readback_buf, nullptr);
            readback_buf = VK_NULL_HANDLE;
            alloc.free(readback_mem);
            return false;
        }
        readback_cap = needed;
        return true;
    }

    bool create_host_ring(RingBuf& ring, VkDeviceSize cap, VkBufferUsageFlags usage, std::string* err = nullptr) {
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = cap;
        bi.usage = usage;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer buf = VK_NULL_HANDLE;
        if (vk.create_buffer(h.device, &bi, nullptr, &buf) != VK_SUCCESS) {
            set_err(err, "vkCreateBuffer(ring) failed");
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_buffer_mem_reqs(h.device, buf, &reqs);
        MemAlloc mem{};
        if (!alloc.alloc(reqs, false, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, mem, err) ||
            vk.bind_buffer_memory(h.device, buf, mem.memory, mem.offset) != VK_SUCCESS) {
            vk.destroy_buffer(h.device, buf, nullptr);
            alloc.free(mem);
            return false;
        }
        ring = RingBuf{buf, mem, cap, 0};
        return true;
    }

    void update_ubo_desc_set(VkDescriptorSet ds, VkBuffer ubo_buf) {
        VkDescriptorBufferInfo bi{};
        bi.buffer = ubo_buf;
        bi.offset = 0;
        bi.range = sizeof(StageUboData);
        std::array<VkWriteDescriptorSet, 2> w{};
        for (std::uint32_t i = 0; i < 2U; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = ds;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1U;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            w[i].pBufferInfo = &bi;
        }
        vk.update_desc_sets(h.device, 2U, w.data(), 0U, nullptr);
    }

    bool bind_ubo_desc_set(VkBuffer ubo_buf, VkDescriptorSet& out_set, std::string* err = nullptr) {
        VkDescriptorSet ds = VK_NULL_HANDLE;
        if (!free_ubo_sets.empty()) {
            ds = free_ubo_sets.back();
            free_ubo_sets.pop_back();
        } else {
            VkDescriptorSetAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            ai.descriptorPool = ubo_desc_pool;
            ai.descriptorSetCount = 1U;
            ai.pSetLayouts = &dsl_ubo;
            if (vk.allocate_desc_sets(h.device, &ai, &ds) != VK_SUCCESS) {
                set_err(err, "vkAllocateDescriptorSets(ubo) failed");
                return false;
            }
        }
        update_ubo_desc_set(ds, ubo_buf);
        out_set = ds;
        return true;
    }

    // Compact per-stage UBO slice stride: posfix is at offset 0 followed by c[0..c_regs-1], i, b,
    // so draws only advance `ubo_ring.cursor` by the live prefix rounded up to `min_ubo_align`.
    // Every returned dynamic offset still satisfies `off + sizeof(StageUboData) <= ubo_ring.cap`.
    [[nodiscard]] VkDeviceSize ubo_slice_bytes(std::uint32_t c_regs, bool uses_i, bool uses_b) const noexcept {
        VkDeviceSize live = offsetof(StageUboData, c) + static_cast<VkDeviceSize>(c_regs) * 16U;
        if (uses_i) live = std::max<VkDeviceSize>(live, offsetof(StageUboData, i) + sizeof(StageUboData::i));
        if (uses_b) live = std::max<VkDeviceSize>(live, offsetof(StageUboData, b) + sizeof(StageUboData::b));
        return std::max<VkDeviceSize>(align_up(live, min_ubo_align), min_ubo_align);
    }

    bool grow_ubo_ring_locked(VkDeviceSize min_need) {
        flush_pending_draw();
        if (ubo_ring.buf != VK_NULL_HANDLE && ubo_ring.cursor > ubo_ring.flushed) {
            alloc.flush(ubo_ring.mem, ubo_ring.flushed, ubo_ring.cursor - ubo_ring.flushed);
            ubo_ring.flushed = ubo_ring.cursor;
        }
        const VkDeviceSize new_cap = std::max(ubo_ring.cap * 2U, align_up(min_need * 2U, 1024ULL * 1024ULL));
        RingBuf next{};
        if (!create_host_ring(next, new_cap, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &last_error)) return false;
        VkDescriptorSet next_set = VK_NULL_HANDLE;
        if (!bind_ubo_desc_set(next.buf, next_set, &last_error)) {
            destroy_ring(next);
            return false;
        }
        if (ubo_ring.buf != VK_NULL_HANDLE || ubo_desc_set != VK_NULL_HANDLE) {
            RetiredBuf rb{};
            rb.buf = ubo_ring.buf;
            rb.mem = ubo_ring.mem;
            rb.ubo_set = ubo_desc_set;
            retired_bufs.push_back(rb);
        }
        ubo_ring = next;
        ubo_desc_set = next_set;
        has_last_vs_ubo = false;
        has_last_ps_ubo = false;
        last_vs_valid_c = 0U;
        last_ps_valid_c = 0U;
        last_vs_valid_i = false;
        last_vs_valid_b = false;
        last_ps_valid_i = false;
        last_ps_valid_b = false;
        last_vs_const_gen = 0U;
        last_ps_const_gen = 0U;
        bound_ubo_offs = {UINT32_MAX, UINT32_MAX};
        pre_b_ubo = {UINT32_MAX, UINT32_MAX};
        return true;
    }

    bool alloc_single_ubo(VkDeviceSize step, VkDeviceSize& out_off) {
        const VkDeviceSize step_al = std::max<VkDeviceSize>(align_up(step, min_ubo_align), min_ubo_align);
        const VkDeviceSize tail = std::max<VkDeviceSize>(step_al, sizeof(StageUboData));
        if (ubo_ring.cursor + tail > ubo_ring.cap) {
            if (!grow_ubo_ring_locked(tail)) return false;
        }
        out_off = ubo_ring.cursor;
        ubo_ring.cursor += step_al;
        return true;
    }

    bool alloc_ubo_pair(VkDeviceSize vs_step, VkDeviceSize ps_step, VkDeviceSize& vs_off, VkDeviceSize& ps_off) {
        const VkDeviceSize vs_al = std::max<VkDeviceSize>(align_up(vs_step, min_ubo_align), min_ubo_align);
        const VkDeviceSize ps_al = std::max<VkDeviceSize>(align_up(ps_step, min_ubo_align), min_ubo_align);
        const VkDeviceSize tail = vs_al + std::max<VkDeviceSize>(ps_al, sizeof(StageUboData));
        if (ubo_ring.cursor + tail > ubo_ring.cap) {
            if (!grow_ubo_ring_locked(tail)) return false;
        }
        vs_off = ubo_ring.cursor;
        ps_off = ubo_ring.cursor + vs_al;
        ubo_ring.cursor += vs_al + ps_al;
        return true;
    }

    bool alloc_dyn_geom(VkDeviceSize bytes, VkBuffer& out_buf, VkDeviceSize& out_off) {
        const VkDeviceSize aligned = align_up(std::max<VkDeviceSize>(bytes, 16U), 256U);
        if (dyn_geom_ring.cursor + aligned > dyn_geom_ring.cap) {
            const VkDeviceSize new_cap = std::max(dyn_geom_ring.cap * 2U, align_up(aligned * 2U, 4ULL * 1024ULL * 1024ULL));
            RingBuf next{};
            if (!create_host_ring(next, new_cap,
                                  VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                  &last_error)) {
                return false;
            }
            if (dyn_geom_ring.buf != VK_NULL_HANDLE) retired_bufs.push_back({dyn_geom_ring.buf, dyn_geom_ring.mem});
            dyn_geom_ring = next;
        }
        out_buf = dyn_geom_ring.buf;
        out_off = dyn_geom_ring.cursor;
        dyn_geom_ring.cursor += aligned;
        return true;
    }

    VkRenderPass get_render_pass(const RenderPassKey& key) {
        if (const auto it = render_passes.find(key); it != render_passes.end()) return it->second;
        std::array<VkAttachmentDescription, 2> atts{};
        atts[0].format = key.color_fmt;
        atts[0].samples = static_cast<VkSampleCountFlagBits>(key.samples);
        atts[0].loadOp = key.clear_color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        atts[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        atts[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        atts[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        atts[0].initialLayout = key.clear_color ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        atts[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkAttachmentReference color_ref{0U, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference depth_ref{1U, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

        std::uint32_t att_cnt = 1U;
        const bool has_d = key.depth_fmt != VK_FORMAT_UNDEFINED;
        if (has_d) {
            att_cnt = 2U;
            atts[1].format = key.depth_fmt;
            atts[1].samples = static_cast<VkSampleCountFlagBits>(key.samples);
            atts[1].loadOp = key.clear_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            atts[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            // Stencil test/write is never enabled by our pipelines (`stencilTestEnable` is always
            // false), so loading/storing stencil wastes tile/DRAM bandwidth on D24S8 targets.
            atts[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            atts[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            atts[1].initialLayout =
                key.clear_depth ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            atts[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        }

        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1U;
        sub.pColorAttachments = &color_ref;
        sub.pDepthStencilAttachment = has_d ? &depth_ref : nullptr;

        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0U;
        // Depth is written (and stored) in the late fragment tests stage: a pass that uses depth
        // waits for earlier depth writes. Depthless passes omit depth stages so independent
        // offscreen/PostFX passes do not serialize on the default depth buffer.
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           (has_d ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                     VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)
                                  : 0U);
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           (has_d ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                     VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)
                                  : 0U);
        dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            (has_d ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0U);
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            (has_d ? (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)
                                   : 0U);

        VkRenderPassCreateInfo rpci{};
        rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpci.attachmentCount = att_cnt;
        rpci.pAttachments = atts.data();
        rpci.subpassCount = 1U;
        rpci.pSubpasses = &sub;
        rpci.dependencyCount = 1U;
        rpci.pDependencies = &dep;

        VkRenderPass rp = VK_NULL_HANDLE;
        if (vk.create_render_pass(h.device, &rpci, nullptr, &rp) != VK_SUCCESS) {
            last_error = "vkCreateRenderPass failed";
            return VK_NULL_HANDLE;
        }
        render_passes.emplace(key, rp);
        return rp;
    }

    bool create_backbuffer(std::uint32_t w, std::uint32_t ht, std::string* err) {
        destroy_backbuffer();
        bb_width = std::max<std::uint32_t>(1U, w);
        bb_height = std::max<std::uint32_t>(1U, ht);

        // Color target (RGBA8 UNORM); a transfer destination for MSAA resolves (StretchRect).
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {bb_width, bb_height, 1U};
        ici.mipLevels = 1U;
        ici.arrayLayers = 1U;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vk.create_image(h.device, &ici, nullptr, &bb_img) != VK_SUCCESS) {
            set_err(err, "vkCreateImage(backbuffer) failed");
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_image_mem_reqs(h.device, bb_img, &reqs);
        if (!alloc.alloc(reqs, true, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, bb_mem, err) ||
            vk.bind_image_memory(h.device, bb_img, bb_mem.memory, bb_mem.offset) != VK_SUCCESS) {
            destroy_backbuffer();
            return false;
        }
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = bb_img;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
        if (vk.create_image_view(h.device, &ivci, nullptr, &bb_view) != VK_SUCCESS) {
            set_err(err, "vkCreateImageView(backbuffer) failed");
            destroy_backbuffer();
            return false;
        }
        bb_layout = VK_IMAGE_LAYOUT_UNDEFINED;

        // Depth target.
        ici.format = default_depth_fmt;
        ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (vk.create_image(h.device, &ici, nullptr, &depth_img) != VK_SUCCESS) {
            set_err(err, "vkCreateImage(depth) failed");
            destroy_backbuffer();
            return false;
        }
        vk.get_image_mem_reqs(h.device, depth_img, &reqs);
        if (!alloc.alloc(reqs, true, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, depth_mem, err) ||
            vk.bind_image_memory(h.device, depth_img, depth_mem.memory, depth_mem.offset) != VK_SUCCESS) {
            destroy_backbuffer();
            return false;
        }
        ivci.image = depth_img;
        ivci.format = default_depth_fmt;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0U, 1U, 0U, 1U};
        if (vk.create_image_view(h.device, &ivci, nullptr, &depth_view) != VK_SUCCESS) {
            set_err(err, "vkCreateImageView(depth) failed");
            destroy_backbuffer();
            return false;
        }
        depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;

        VkRenderPass compat_rp = get_render_pass({VK_FORMAT_R8G8B8A8_UNORM, default_depth_fmt, true, true});
        if (compat_rp == VK_NULL_HANDLE) {
            set_err(err, last_error);
            destroy_backbuffer();
            return false;
        }
        std::array<VkImageView, 2> views{bb_view, depth_view};
        VkFramebufferCreateInfo fbci{};
        fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass = compat_rp;
        fbci.attachmentCount = 2U;
        fbci.pAttachments = views.data();
        fbci.width = bb_width;
        fbci.height = bb_height;
        fbci.layers = 1U;
        if (vk.create_framebuffer(h.device, &fbci, nullptr, &bb_fb) != VK_SUCCESS) {
            set_err(err, "vkCreateFramebuffer(backbuffer) failed");
            destroy_backbuffer();
            return false;
        }
        return true;
    }

    bool create_dummy_texture(int kind, DummyTex& dst, std::string* err, std::uint8_t rgb = 255U) {
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = (kind == 2) ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        ici.flags = (kind == 1) ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0U;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {1U, 1U, 1U};
        ici.mipLevels = 1U;
        ici.arrayLayers = (kind == 1) ? 6U : 1U;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vk.create_image(h.device, &ici, nullptr, &dst.img) != VK_SUCCESS) {
            set_err(err, "vkCreateImage(dummy) failed");
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_image_mem_reqs(h.device, dst.img, &reqs);
        if (!alloc.alloc(reqs, true, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, dst.mem, err) ||
            vk.bind_image_memory(h.device, dst.img, dst.mem.memory, dst.mem.offset) != VK_SUCCESS) {
            destroy_dummy_tex(dst);
            return false;
        }
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = dst.img;
        ivci.viewType = (kind == 1) ? VK_IMAGE_VIEW_TYPE_CUBE : (kind == 2) ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, ici.arrayLayers};
        if (vk.create_image_view(h.device, &ivci, nullptr, &dst.view) != VK_SUCCESS) {
            set_err(err, "vkCreateImageView(dummy) failed");
            destroy_dummy_tex(dst);
            return false;
        }
        std::vector<std::uint8_t> px(ici.arrayLayers * 4U, 255U);
        for (std::size_t i = 0; i < px.size(); i += 4U) px[i] = px[i + 1U] = px[i + 2U] = rgb;
        if (!ensure_staging(px.size(), err)) return false;
        std::memcpy(staging_mem.mapped, px.data(), px.size());
        alloc.flush(staging_mem, 0, px.size());

        (void)vk.reset_cmd_buffer(upload_cmd, 0U);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vk.begin_cmd_buffer(upload_cmd, &bi) != VK_SUCCESS) return false;
        VkImageMemoryBarrier bar{};
        bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        bar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.image = dst.img;
        bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, ici.arrayLayers};
        bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vk.cmd_pipeline_barrier(upload_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
        VkBufferImageCopy cpy{};
        cpy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, ici.arrayLayers};
        cpy.imageExtent = {1U, 1U, 1U};
        vk.cmd_copy_buffer_to_image(upload_cmd, staging_buf, dst.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &cpy);
        bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vk.cmd_pipeline_barrier(upload_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                shader_read_stages,
                                0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
        if (vk.end_cmd_buffer(upload_cmd) != VK_SUCCESS) return false;
        return submit_upload(upload_cmd, err);
    }

    bool init(std::uint32_t w, std::uint32_t ht, std::string* err) {
        shutdown();
        report = D3d9DriverReport{};
        etc2_cache_bytes = 0U;
        if (!config.texture_cache_dir.empty() && config.max_texture_cache_bytes > 0U) {
            etc2_cache_bytes =
                wse::asset::prune_texture_cache_lru(config.texture_cache_dir, config.max_texture_cache_bytes)
                    .remaining_bytes;
        }
        if (!loader || !vulkan_loader_extract_handles(*loader, h)) {
            report.ok = false;
            report.error = "VulkanDriverLoader has no active VkDevice";
            set_err(err, report.error);
            return false;
        }
        vk.resolve(h);
        report.is_mock = h.is_mock;
        report.driver_mode = std::string(driver_mode_name(h.probe.mode));
        report.device_name = h.probe.device_name;
        report.api_version = format_vulkan_version(h.probe.api_version);
        report.driver_version = format_vulkan_version(h.probe.driver_version);
        report.presentation_path =
            (h.probe.presentation_path == PresentationPath::android_surface_wsi)
                ? "android_surface_wsi"
                : "offscreen_hardware_buffer_bridge";
        report.vendor_id = h.probe.vendor_id;
        report.device_id = h.probe.device_id;
        report.max_image_dimension_2d = h.probe.max_image_dimension_2d;
        report.texture_compression_bc = h.probe.texture_compression_bc;

        compiler = wse::asset::create_glslang_shader_compiler();
        if (!compiler) {
            report.error = "glslang shader compiler unavailable";
            set_err(err, report.error);
            return false;
        }

        if (vk.get_phys_props != nullptr && h.physical_device != VK_NULL_HANDLE) {
            vk.get_phys_props(h.physical_device, &phys_props);
            report.max_image_dimension_2d = phys_props.limits.maxImageDimension2D;
            report.max_bound_descriptor_sets = phys_props.limits.maxBoundDescriptorSets;
            report.max_per_stage_samplers = phys_props.limits.maxPerStageDescriptorSamplers;
            report.max_vertex_output_components = phys_props.limits.maxVertexOutputComponents;
            min_ubo_align = std::max<VkDeviceSize>(16U, phys_props.limits.minUniformBufferOffsetAlignment);
            ubo_stride = align_up(sizeof(StageUboData), min_ubo_align);
        }
        if (vk.get_phys_features != nullptr && h.physical_device != VK_NULL_HANDLE) {
            vk.get_phys_features(h.physical_device, &phys_features);
        }

        has_last_present_tp = false;
        has_last_present_end = false;
        last_gpu_frame_ms = -1.0;

        // Mock / non-executing device: record capability report and return ok without allocating GPU resources.
        if (h.is_mock || !h.can_execute_gpu || !vk.has_core_gpu()) {
            report.texture_compression_etc2 = (phys_features.textureCompressionETC2 == VK_TRUE);
            if (!report.texture_compression_bc) report.missing_features.push_back("textureCompressionBC -> RGBA8");
            if (!h.is_mock && !vk.has_core_gpu()) report.missing_features.push_back("missing core Vulkan GPU procs");
            if (config.sharpness > 0.0F || config.fxaa) {
                (void)init_postfx_locked();
            }
            update_render_report();
            report.ok = true;
            initialized = true;
            gpu_ready = false;
            bb_width = std::max<std::uint32_t>(1U, w);
            bb_height = std::max<std::uint32_t>(1U, ht);
            return true;
        }

        // Check Vulkan 1.1 limits & optional formats required for PanVK / Turnip / System Vulkan.
        if (report.max_bound_descriptor_sets < 2U) {
            report.missing_features.push_back("maxBoundDescriptorSets<2");
        }
        if (report.max_per_stage_samplers > 0U && report.max_per_stage_samplers < kMaxSamplers) {
            sampler_binding_count = report.max_per_stage_samplers;
            report.missing_features.push_back("maxPerStageDescriptorSamplers=" +
                                              std::to_string(report.max_per_stage_samplers));
        } else {
            sampler_binding_count = kMaxSamplers;
        }
        if (report.max_vertex_output_components > 0U && report.max_vertex_output_components < 64U) {
            report.missing_features.push_back("maxVertexOutputComponents=" +
                                              std::to_string(report.max_vertex_output_components));
        }

        // Probe BC1/BC2/BC3 sampling support.
        bool bc_ok = (phys_features.textureCompressionBC == VK_TRUE);
        if (bc_ok) {
            for (VkFormat f : {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK}) {
                VkFormatProperties fp{};
                vk.get_phys_format_props(h.physical_device, f, &fp);
                if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0U) bc_ok = false;
            }
        }
        report.texture_compression_bc = bc_ok && config.prefer_bc_compression;
        if (!bc_ok) {
            report.missing_features.push_back("textureCompressionBC -> RGBA8");
        } else if (!config.prefer_bc_compression) {
            report.missing_features.push_back("textureCompressionBC disabled -> RGBA8");
        }

        // Probe ETC2 RGB8/RGBA8 sampling support.
        bool etc2_ok = (phys_features.textureCompressionETC2 == VK_TRUE);
        if (etc2_ok) {
            for (VkFormat f : {VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK}) {
                VkFormatProperties fp{};
                vk.get_phys_format_props(h.physical_device, f, &fp);
                if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0U) etc2_ok = false;
            }
        }
        report.texture_compression_etc2 = etc2_ok;

        // Probe BGRA8 vertex attribute support (D3DDECLTYPE_D3DCOLOR).
        {
            VkFormatProperties fp{};
            vk.get_phys_format_props(h.physical_device, VK_FORMAT_B8G8R8A8_UNORM, &fp);
            const bool hw_bgra = (fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0U;
            report.bgra_vertex_format = hw_bgra && config.prefer_bgra_vertex_format;
            if (!hw_bgra) {
                report.missing_features.push_back("B8G8R8A8_UNORM vertex -> shader swizzle");
            } else if (!config.prefer_bgra_vertex_format) {
                report.missing_features.push_back("B8G8R8A8_UNORM vertex disabled -> shader swizzle");
            }
        }
        // Probe scaled integer vertex attribute support (UBYTE4 / SHORT2 / SHORT4).
        for (const auto [fmt, name] : std::array<std::pair<VkFormat, const char*>, 3>{{
                 {VK_FORMAT_R8G8B8A8_USCALED, "R8G8B8A8_USCALED vertex"},
                 {VK_FORMAT_R16G16_SSCALED, "R16G16_SSCALED vertex"},
                 {VK_FORMAT_R16G16B16A16_SSCALED, "R16G16B16A16_SSCALED vertex"},
             }}) {
            VkFormatProperties fp{};
            vk.get_phys_format_props(h.physical_device, fmt, &fp);
            if ((fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) == 0U) {
                report.missing_features.push_back(std::string(name) + " -> shader rescale");
                if (fmt == VK_FORMAT_R8G8B8A8_USCALED) {
                    report.ubyte4_vertex_format = false;
                } else {
                    report.short_vertex_format = false;
                }
            }
        }
        if (!config.prefer_scaled_vertex_formats) {
            report.ubyte4_vertex_format = false;
            report.short_vertex_format = false;
        }
        if (!h.sampler_anisotropy) report.missing_features.push_back("samplerAnisotropy -> 1x");
        {
            VkFormatProperties fp{};
            vk.get_phys_format_props(h.physical_device, VK_FORMAT_R16G16B16A16_UNORM, &fp);
            const VkFormatFeatureFlags need =
                VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if ((fp.optimalTilingFeatures & need) == need) {
                rgba16_target_fmt = VK_FORMAT_R16G16B16A16_UNORM;
            } else {
                rgba16_target_fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
                report.missing_features.push_back("R16G16B16A16_UNORM target -> SFLOAT, clamped");
            }
        }
        if (!h.fill_mode_non_solid) report.missing_features.push_back("fillModeNonSolid -> solid");

        // Probe depth format.
        default_depth_fmt = VK_FORMAT_UNDEFINED;
        for (VkFormat f : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT,
                           VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM}) {
            VkFormatProperties fp{};
            vk.get_phys_format_props(h.physical_device, f, &fp);
            if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U) {
                default_depth_fmt = f;
                break;
            }
        }
        if (default_depth_fmt == VK_FORMAT_UNDEFINED) {
            report.error = "no supported Vulkan depth format";
            set_err(err, report.error);
            return false;
        }

        alloc.init(h.device, &vk, h.physical_device, phys_props.limits.nonCoherentAtomSize);
        initialized = true;
        gpu_ready = true;

        // Allocate upload & frame command buffers + fences.
        {
            VkCommandBufferAllocateInfo cbai{};
            cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            cbai.commandPool = h.command_pool;
            cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cbai.commandBufferCount = 2U;
            VkCommandBuffer cbs[2]{};
            if (vk.allocate_cmd_buffers(h.device, &cbai, cbs) != VK_SUCCESS) {
                report.error = "vkAllocateCommandBuffers failed";
                set_err(err, report.error);
                shutdown();
                return false;
            }
            upload_cmd = cbs[0];
            frame_cmd = cbs[1];
            VkFenceCreateInfo fci{};
            fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            if (vk.create_fence(h.device, &fci, nullptr, &upload_fence) != VK_SUCCESS ||
                vk.create_fence(h.device, &fci, nullptr, &frame_fence) != VK_SUCCESS) {
                report.error = "vkCreateFence failed";
                set_err(err, report.error);
                shutdown();
                return false;
            }
            // Slot 0 is the current one (`frame_cmd`/`frame_fence` above); the rest are parked.
            cbai.commandBufferCount = 1U;
            if (vk.allocate_cmd_buffers(h.device, &cbai, &up_cmd) != VK_SUCCESS) {
                report.error = "vkAllocateCommandBuffers failed";
                set_err(err, report.error);
                shutdown();
                return false;
            }
            for (std::size_t i = 1; i < kFramesInFlight; ++i) {
                FrameSlot& s = slots[i];
                VkCommandBuffer two[2]{};
                cbai.commandBufferCount = 2U;
                if (vk.allocate_cmd_buffers(h.device, &cbai, two) != VK_SUCCESS ||
                    vk.create_fence(h.device, &fci, nullptr, &s.fence) != VK_SUCCESS) {
                    report.error = "frame slot allocation failed";
                    set_err(err, report.error);
                    shutdown();
                    return false;
                }
                s.cmd = two[0];
                s.up_cmd = two[1];
            }
        }

        load_pipeline_cache();

        // Descriptor set layouts: set 0 (VS + PS dynamic UBOs), set 1 (16 combined image samplers).
        {
            std::array<VkDescriptorSetLayoutBinding, 2> b0{};
            b0[0] = {0U, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1U, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
            b0[1] = {1U, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1U, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            VkDescriptorSetLayoutCreateInfo ci0{};
            ci0.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            ci0.bindingCount = 2U;
            ci0.pBindings = b0.data();
            if (vk.create_desc_set_layout(h.device, &ci0, nullptr, &dsl_ubo) != VK_SUCCESS) {
                report.error = "vkCreateDescriptorSetLayout(ubo) failed";
                set_err(err, report.error);
                shutdown();
                return false;
            }

            std::vector<VkDescriptorSetLayoutBinding> b1(sampler_binding_count);
            for (std::uint32_t i = 0; i < sampler_binding_count; ++i) {
                b1[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1U,
                         VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            }
            VkDescriptorSetLayoutCreateInfo ci1{};
            ci1.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            ci1.bindingCount = sampler_binding_count;
            ci1.pBindings = b1.data();
            if (vk.create_desc_set_layout(h.device, &ci1, nullptr, &dsl_samplers) != VK_SUCCESS) {
                report.error = "vkCreateDescriptorSetLayout(samplers) failed";
                set_err(err, report.error);
                shutdown();
                return false;
            }

            std::array<VkDescriptorSetLayout, 2> sets{dsl_ubo, dsl_samplers};
            VkPipelineLayoutCreateInfo plci{};
            plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            plci.setLayoutCount = 2U;
            plci.pSetLayouts = sets.data();
            if (vk.create_pipeline_layout(h.device, &plci, nullptr, &pipeline_layout) != VK_SUCCESS) {
                report.error = "vkCreatePipelineLayout failed";
                set_err(err, report.error);
                shutdown();
                return false;
            }
        }

        // UBO descriptor pool (allows growth reallocations).
        {
            VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 512U};
            VkDescriptorPoolCreateInfo pci{};
            pci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            pci.maxSets = 256U;
            pci.poolSizeCount = 1U;
            pci.pPoolSizes = &ps;
            if (vk.create_desc_pool(h.device, &pci, nullptr, &ubo_desc_pool) != VK_SUCCESS) {
                report.error = "vkCreateDescriptorPool(ubo) failed";
                set_err(err, report.error);
                shutdown();
                return false;
            }
        }

        bool rings_ok = create_host_ring(ubo_ring, kInitialUboRingBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, err) &&
                        bind_ubo_desc_set(ubo_ring.buf, ubo_desc_set, err) &&
                        create_host_ring(dyn_geom_ring, kInitialDynGeomBytes,
                                         VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, err);
        for (std::size_t i = 1; rings_ok && i < kFramesInFlight; ++i) {
            FrameSlot& s = slots[i];
            rings_ok = create_host_ring(s.ubo, kInitialUboRingBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, err) &&
                       bind_ubo_desc_set(s.ubo.buf, s.ubo_set, err) &&
                       create_host_ring(s.geom, kInitialDynGeomBytes,
                                        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, err);
        }
        if (!rings_ok) {
            report.error = err != nullptr ? *err : "ring allocation failed";
            shutdown();
            return false;
        }

        // Dummy 16-byte vertex buffer {0, 0, 0, 1}.
        {
            VkBufferCreateInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bi.size = 16U;
            bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (vk.create_buffer(h.device, &bi, nullptr, &dummy_vb) != VK_SUCCESS) {
                shutdown();
                return false;
            }
            VkMemoryRequirements reqs{};
            vk.get_buffer_mem_reqs(h.device, dummy_vb, &reqs);
            if (!alloc.alloc(reqs, false, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, dummy_vb_mem, err) ||
                vk.bind_buffer_memory(h.device, dummy_vb, dummy_vb_mem.memory, dummy_vb_mem.offset) != VK_SUCCESS) {
                shutdown();
                return false;
            }
            const float v[4] = {0.0F, 0.0F, 0.0F, 1.0F};
            std::memcpy(dummy_vb_mem.mapped, v, 16);
            alloc.flush(dummy_vb_mem, 0, 16);
        }

        default_sampler = get_sampler(D3d9SamplerState{});
        if (default_sampler == VK_NULL_HANDLE ||
            !create_dummy_texture(0, dummy_2d, err) ||
            !create_dummy_texture(1, dummy_cube, err) ||
            !create_dummy_texture(2, dummy_3d, err) ||
            !create_dummy_texture(0, unbound_2d, err, 0U) ||
            !create_dummy_texture(1, unbound_cube, err, 0U) ||
            !create_dummy_texture(2, unbound_3d, err, 0U) ||
            !create_backbuffer(w, ht, err)) {
            report.error = err != nullptr ? *err : "backbuffer/dummy init failed";
            shutdown();
            return false;
        }

        if (config.draw_census && vk.create_query_pool != nullptr && vk.get_query_pool_results != nullptr &&
            vk.cmd_reset_query_pool != nullptr && vk.cmd_begin_query != nullptr && vk.cmd_end_query != nullptr) {
            census_precise = phys_features.occlusionQueryPrecise == VK_TRUE;
            for (FrameSlot& s : slots) {
                VkQueryPoolCreateInfo qpci{};
                qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
                qpci.queryType = VK_QUERY_TYPE_OCCLUSION;
                qpci.queryCount = kCensusQueries;
                if (vk.create_query_pool(h.device, &qpci, nullptr, &s.occ_pool) != VK_SUCCESS) s.occ_pool = VK_NULL_HANDLE;
                s.occ_rows.assign(kCensusQueries, nullptr);
                s.occ_n = 0U;
            }
        }

        // Probe GPU timestamp query support.
        timestamp_queries_supported = false;
        timestamp_period_ns = phys_props.limits.timestampPeriod;
        if (timestamp_period_ns > 0.0F && vk.get_phys_queue_family_props != nullptr &&
            vk.create_query_pool != nullptr && vk.destroy_query_pool != nullptr &&
            vk.get_query_pool_results != nullptr && vk.cmd_reset_query_pool != nullptr &&
            vk.cmd_write_timestamp != nullptr && h.physical_device != VK_NULL_HANDLE) {
            std::uint32_t qcnt = 0U;
            vk.get_phys_queue_family_props(h.physical_device, &qcnt, nullptr);
            if (qcnt > h.graphics_queue_family) {
                std::vector<VkQueueFamilyProperties> qprops(qcnt);
                vk.get_phys_queue_family_props(h.physical_device, &qcnt, qprops.data());
                if (qprops[h.graphics_queue_family].timestampValidBits > 0U) {
                    timestamp_queries_supported = true;
                    for (FrameSlot& s : slots) {
                        VkQueryPoolCreateInfo qpci{};
                        qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
                        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
                        qpci.queryCount = kPassQueryCount;
                        if (vk.create_query_pool(h.device, &qpci, nullptr, &s.query_pool) != VK_SUCCESS) {
                            s.query_pool = VK_NULL_HANDLE;
                            timestamp_queries_supported = false;
                            break;
                        }
                        s.has_timestamps = false;
                    }
                    if (!timestamp_queries_supported) {
                        for (FrameSlot& s : slots) {
                            if (s.query_pool != VK_NULL_HANDLE) {
                                vk.destroy_query_pool(h.device, s.query_pool, nullptr);
                                s.query_pool = VK_NULL_HANDLE;
                            }
                        }
                    }
                }
            }
        }

        if (config.sharpness > 0.0F || config.fxaa) {
            (void)init_postfx_locked();
        }
        update_render_report();

#ifdef __ANDROID__
        if (active_window != nullptr) {
            setup_android_presentation_locked();
        }
#endif

        report.ok = true;
        return true;
    }

    VkSampler get_sampler(const D3d9SamplerState& s, bool compare = false) {
        SamplerKey key{};
        key.compare = compare ? 1U : 0U;
        key.addr_u = s.address_u;
        key.addr_v = s.address_v;
        key.addr_w = s.address_w;
        key.mag = s.mag_filter;
        key.min = s.min_filter;
        key.mip = s.mip_filter;
        key.max_aniso = h.sampler_anisotropy ? s.max_anisotropy : 1U;
        key.border = s.border_color;
        std::memcpy(&key.lod_bias_bits, &s.lod_bias, 4);
        if (const auto it = sampler_cache.find(key); it != sampler_cache.end()) return it->second;

        VkSamplerCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        ci.magFilter = map_filter(s.mag_filter);
        ci.minFilter = map_filter(s.min_filter);
        ci.mipmapMode = (s.mip_filter == 2U) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.addressModeU = map_address_mode(s.address_u);
        ci.addressModeV = map_address_mode(s.address_v);
        ci.addressModeW = map_address_mode(s.address_w);
        ci.mipLodBias = s.lod_bias;
        const bool want_aniso = h.sampler_anisotropy && (s.min_filter == 3U || s.mag_filter == 3U) && s.max_anisotropy > 1U;
        ci.anisotropyEnable = want_aniso ? VK_TRUE : VK_FALSE;
        ci.maxAnisotropy = want_aniso
                               ? std::min<float>(static_cast<float>(s.max_anisotropy), phys_props.limits.maxSamplerAnisotropy)
                               : 1.0F;
        ci.minLod = 0.0F;
        ci.maxLod = (s.mip_filter == 0U) ? 0.0F : VK_LOD_CLAMP_NONE;
        if (compare) {
            // D3D9 drivers' shadow-map lookup: lit (1) where the coordinate's depth <= the stored one.
            ci.compareEnable = VK_TRUE;
            ci.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
            ci.anisotropyEnable = VK_FALSE;
            ci.maxAnisotropy = 1.0F;
        }
        ci.borderColor = (s.border_color == 0U)             ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                         : (s.border_color == 0xFF000000U) ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                                            : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        VkSampler smp = VK_NULL_HANDLE;
        if (vk.create_sampler(h.device, &ci, nullptr, &smp) != VK_SUCCESS) return VK_NULL_HANDLE;
        sampler_cache.emplace(key, smp);
        return smp;
    }

    VkDescriptorSet get_sampler_set(const D3d9DrawState& st, const d3d9sh::Shader& vs, const d3d9sh::Shader& ps,
                                    std::uint16_t active_mask) {
        const bool use_smp_cache = (st.sampler_gen != 0U);
        if (use_smp_cache && (cached_sampler_cache_gen != draw_cache_gen || cached_sampler_gen != st.sampler_gen)) {
            cached_sampler_cache_gen = draw_cache_gen;
            cached_sampler_gen = st.sampler_gen;
            cached_sampler_valid_mask = 0U;
        }
        SamplerSetKey key{};
        std::uint64_t def_sh = 0U;
        std::memcpy(&def_sh, &default_sampler, sizeof(default_sampler));
        for (std::uint32_t i = 0; i < sampler_binding_count; ++i) {
            key.views[i] = 3U;
            key.samplers[i] = def_sh;
        }
        std::array<VkDescriptorImageInfo, kMaxSamplers> infos{};

        auto resolve_slot = [&](std::uint32_t i, VkImageView& out_view, std::uint64_t& out_uid, VkSampler& out_smp) {
            const int need_dim = ps.samplers[i] != 0 ? ps.samplers[i] : vs.samplers[i];
            if (st.textures[i] == 0U) {  // no texture set: D3D9 reads (0, 0, 0, 1)
                out_view = (need_dim == 3) ? unbound_cube.view : (need_dim == 4) ? unbound_3d.view : unbound_2d.view;
                out_uid = (need_dim == 3) ? 4U : (need_dim == 4) ? 5U : 6U;
            } else {
                out_view = (need_dim == 3) ? dummy_cube.view : (need_dim == 4) ? dummy_3d.view : dummy_2d.view;
                out_uid = (need_dim == 3) ? 1U : (need_dim == 4) ? 2U : 3U;
            }
            out_smp = default_sampler;
            if (need_dim != 0 && st.textures[i] != 0U) {
                TextureObj* tex = nullptr;
                TexHit& th = last_tex_hit[i];
                if (th.gen == draw_cache_gen && th.id == st.textures[i] && th.tex != nullptr) {
                    tex = th.tex;
                } else if (const auto tit = textures.find(st.textures[i]); tit != textures.end()) {
                    tex = &tit->second;
                    th = {draw_cache_gen, st.textures[i], tex};
                }
                if (tex != nullptr) {
                    tex->last_used_frame = frame_index;
                    if (tex->view != VK_NULL_HANDLE) {
                        const bool kind_match = (need_dim == 3 && tex->kind == 1) ||
                                                (need_dim == 4 && tex->kind == 2) ||
                                                (need_dim != 3 && need_dim != 4 && tex->kind == 0);
                        if (kind_match) {
                            out_view = tex->view;
                            out_uid = tex->view_uid;
                        }
                    }
                }
                VkSampler smp = VK_NULL_HANDLE;
                if (tex != nullptr && tex->depth_tex) {
                    smp = get_sampler(st.samplers[i], ((ps.shadow_samplers >> i) & 1U) != 0U);
                    if (smp == VK_NULL_HANDLE) smp = default_sampler;
                } else if (use_smp_cache && ((cached_sampler_valid_mask >> i) & 1U) != 0U) {
                    smp = cached_vk_samplers[i];
                } else {
                    smp = get_sampler(st.samplers[i]);
                    if (smp == VK_NULL_HANDLE) smp = default_sampler;
                    if (use_smp_cache) {
                        cached_vk_samplers[i] = smp;
                        cached_sampler_valid_mask |= static_cast<std::uint16_t>(1U << i);
                    }
                }
                out_smp = smp;
            }
        };

        std::array<VkImageView, kMaxSamplers> active_views{};
        std::array<VkSampler, kMaxSamplers> active_smps{};
        for (std::uint16_t am = active_mask; am != 0U;) {
            const std::uint32_t i = static_cast<std::uint32_t>(std::countr_zero(am));
            am &= static_cast<std::uint16_t>(am - 1U);
            VkImageView view = VK_NULL_HANDLE;
            std::uint64_t view_uid = 3U;
            VkSampler smp = default_sampler;
            resolve_slot(i, view, view_uid, smp);
            active_views[i] = view;
            active_smps[i] = smp;
            std::uint64_t sh = 0U;
            std::memcpy(&sh, &smp, sizeof(smp));
            key.views[i] = view_uid;
            key.samplers[i] = sh;
        }
        if (const auto it = sampler_set_cache.find(key); it != sampler_set_cache.end()) return it->second;

        for (std::uint32_t i = 0; i < sampler_binding_count; ++i) {
            if (((active_mask >> i) & 1U) != 0U) {
                infos[i] = {active_smps[i], active_views[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            } else {
                infos[i] = {default_sampler, dummy_2d.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            }
        }

        auto alloc_from_pool = [&](VkDescriptorPool pool) -> VkDescriptorSet {
            VkDescriptorSetAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            ai.descriptorPool = pool;
            ai.descriptorSetCount = 1U;
            ai.pSetLayouts = &dsl_samplers;
            VkDescriptorSet ds = VK_NULL_HANDLE;
            return vk.allocate_desc_sets(h.device, &ai, &ds) == VK_SUCCESS ? ds : VK_NULL_HANDLE;
        };

        VkDescriptorSet ds = VK_NULL_HANDLE;
        while (ds == VK_NULL_HANDLE && sampler_pool_cur < sampler_desc_pools.size()) {
            ds = alloc_from_pool(sampler_desc_pools[sampler_pool_cur]);
            if (ds == VK_NULL_HANDLE) ++sampler_pool_cur;  // full until the next reset
        }
        if (ds == VK_NULL_HANDLE) {
            constexpr std::uint32_t kSetsPerPool = 256U;
            VkDescriptorPoolSize ps_sz{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool * sampler_binding_count};
            VkDescriptorPoolCreateInfo pci{};
            pci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            pci.maxSets = kSetsPerPool;
            pci.poolSizeCount = 1U;
            pci.pPoolSizes = &ps_sz;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vk.create_desc_pool(h.device, &pci, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
            sampler_desc_pools.push_back(pool);
            sampler_pool_cur = sampler_desc_pools.size() - 1U;
            ds = alloc_from_pool(pool);
            if (ds == VK_NULL_HANDLE) return VK_NULL_HANDLE;
        }

        std::array<VkWriteDescriptorSet, kMaxSamplers> writes{};
        for (std::uint32_t i = 0; i < sampler_binding_count; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = ds;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1U;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &infos[i];
        }
        vk.update_desc_sets(h.device, sampler_binding_count, writes.data(), 0U, nullptr);
        sampler_set_cache.emplace(key, ds);
        return ds;
    }

    // Submits what this frame has recorded so far and waits for it (rare since the 2026-11-22
    // pass: object destruction, window changes, a full staging ring).
    void flush_frame_if_recording() {
        if (!gpu_ready || (!frame_recording && !up_recording)) return;
        if (submit_frame_locked(VK_NULL_HANDLE, 0U, VK_NULL_HANDLE, true)) ++drains;
    }

    bool ensure_frame_recording() {
        if (!gpu_ready) return false;
        if (frame_recording) return true;
        if (vk.reset_cmd_buffer(frame_cmd, 0U) != VK_SUCCESS) return false;
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vk.begin_cmd_buffer(frame_cmd, &bi) != VK_SUCCESS) return false;
        frame_recording = true;
        // A fresh command buffer has nothing bound. A successful submit already reset the
        // caches; a failed one (end or submit error) did not.
        reset_bound_state();
        slots[cur_slot].sec_n = 0U;
        if (!config.perf_mode_file.empty() && ++perf_poll >= 60U) {
            perf_poll = 0U;
            std::uint32_t m = 0U;
            if (std::ifstream f(config.perf_mode_file); f) f >> m;
#if defined(__ANDROID__)
            // A release build's files are out of adb's reach: `adb shell setprop debug.wse2.perfmode N`.
            if (char prop[PROP_VALUE_MAX]{}; __system_property_get("debug.wse2.perfmode", prop) > 0) {
                m = static_cast<std::uint32_t>(std::strtoul(prop, nullptr, 10));
            }
#endif
            if (m != perf_mode) {
#ifdef __ANDROID__
                if (((m ^ perf_mode) & 32U) != 0U) sc_dirty = true;  // another number of images
#endif
                perf_mode = m;
                if (config.on_perf_mode) config.on_perf_mode(m);
                ++draw_cache_gen;
            }
        }
        if (slots[cur_slot].occ_pool != VK_NULL_HANDLE) {
            vk.cmd_reset_query_pool(frame_cmd, slots[cur_slot].occ_pool, 0U, kCensusQueries);
            slots[cur_slot].occ_n = 0U;
        }
        if (slots[cur_slot].query_pool != VK_NULL_HANDLE && !frame_has_start_ts &&
            vk.cmd_reset_query_pool != nullptr && vk.cmd_write_timestamp != nullptr) {
            vk.cmd_reset_query_pool(frame_cmd, slots[cur_slot].query_pool, 0U, kPassQueryCount);
            vk.cmd_write_timestamp(frame_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                   slots[cur_slot].query_pool, 0U);
            slots[cur_slot].pass_ts_n = 0U;
            pass_ts_open = false;
            frame_has_start_ts = true;
        }
        return true;
    }

    // Marks the start of a render pass for the "gpu passes:" line (only in perf mode 64: a battle has
    // 20-30 passes, and Mali may finish the work before each of these writes before it goes on).
    // BOTTOM_OF_PIPE records when prior work/copies finish, so `start - prev_end` isolates inter-pass
    // gaps and `end - start` measures pass work. Call outside a render pass, just before beginning one.
    void mark_pass_start(std::uint32_t key) {
        FrameSlot& s = slots[cur_slot];
        if ((perf_mode & 64U) == 0U || !frame_has_start_ts || s.query_pool == VK_NULL_HANDLE ||
            s.pass_ts_n >= kMaxPassTimestamps) {
            pass_ts_open = false;
            return;
        }
        vk.cmd_write_timestamp(frame_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.query_pool,
                               2U + 2U * s.pass_ts_n);
        s.pass_ts_key[s.pass_ts_n] = key;
        s.pass_ts_draws[s.pass_ts_n++] = static_cast<std::uint32_t>(draw_stats.draws);
        pass_ts_open = true;
    }

    // Marks the end of a render pass (call immediately after `vkCmdEndRenderPass`, outside the pass).
    void mark_pass_end() {
        if (!pass_ts_open) return;
        pass_ts_open = false;
        FrameSlot& s = slots[cur_slot];
        if (s.query_pool == VK_NULL_HANDLE || s.pass_ts_n == 0U) return;
        vk.cmd_write_timestamp(frame_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.query_pool,
                               2U + 2U * (s.pass_ts_n - 1U) + 1U);
        std::uint32_t& d = s.pass_ts_draws[s.pass_ts_n - 1U];
        d = static_cast<std::uint32_t>(draw_stats.draws) - d;
    }

    void end_render_pass_locked() {
        if (!render_pass_active) return;
        if (pre_active) {
            flush_pending_draw();
            vk.end_cmd_buffer(pre_cmd);
            vk.end_cmd_buffer(frame_cmd);
            const std::array<VkCommandBuffer, 2> secs{pre_cmd, frame_cmd};
            frame_cmd = pre_primary;
            vk.cmd_execute_commands(frame_cmd, 2U, secs.data());
            pre_active = false;
            pre_pip = VK_NULL_HANDLE;
            reset_bound_state();
        }
        vk.cmd_end_render_pass(frame_cmd);
        render_pass_active = false;
        if (!tiles.empty()) copy_tiles_out();
        mark_pass_end();
    }

    // --- render targets -------------------------------------------------------------------------
    struct Target {
        VkImage img = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat fmt = VK_FORMAT_UNDEFINED;
        std::uint32_t width = 0, height = 0, levels = 1, layers = 1;
        VkImageLayout* layout = nullptr;
        std::uint32_t samples = 1U;
        bool saturate = false;  // see rp_saturate
    };

    // D3DFORMAT of a render target or depth-stencil surface -> Vulkan format (`depth` set for depth).
    // On Windows D3D9, D3DXCreateTexture silently promotes D3DFMT_A8 (28) / D3DFMT_L8 (50) render
    // targets to A8R8G8B8 (which is why character_shadow* reads both .r and .a from s12). We keep
    // them in R8_UNORM + {R,R,R,R} while every clear/draw is strictly monochrome-equivalent to
    // A8R8G8B8, and promote to R8G8B8A8_UNORM (`force_rgba8`) on any colored/asymmetric/DST_ALPHA use.
    VkFormat target_format(std::uint32_t fmt, bool& depth, bool force_rgba8 = false) const {
        depth = false;
        switch (fmt) {
        case 28: case 50: return force_rgba8 ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R8_UNORM;
        case 111: return VK_FORMAT_R16_SFLOAT;           // D3DFMT_R16F
        case 112: return VK_FORMAT_R16G16_SFLOAT;        // D3DFMT_G16R16F
        case 36: return rgba16_target_fmt;               // D3DFMT_A16B16G16R16 (16-bit UNORM)
        case 113: return VK_FORMAT_R16G16B16A16_SFLOAT;  // D3DFMT_A16B16G16R16F
        case 114: return VK_FORMAT_R32_SFLOAT;           // D3DFMT_R32F
        case 115: return VK_FORMAT_R32G32_SFLOAT;        // D3DFMT_G32R32F
        case 116: return VK_FORMAT_R32G32B32A32_SFLOAT;  // D3DFMT_A32B32G32R32F
        case 70: case 71: case 73: case 75: case 77: case 79: case 80: case 82: case 83:  // D3DFMT_D*
        case 0x5A544E49U:  // 'INTZ'
            depth = true;
            return default_depth_fmt;
        default: return VK_FORMAT_R8G8B8A8_UNORM;  // A8R8G8B8, X8R8G8B8 and the rest, as the backbuffer
        }
    }
    // Sampling view swizzle: D3D9 returns 1 for the channels a format lacks (R16F reads (r, 1, 1, 1)).
    // Monochrome-promoted A8/L8 RTs stored in R8_UNORM replicate R across all 4 channels so both .r
    // and .a match Windows D3D9's A8R8G8B8 promotion; once promoted to RGBA8, identity is used.
    static VkComponentMapping sample_swizzle(std::uint32_t fmt, VkFormat vk_fmt = VK_FORMAT_UNDEFINED) {
        VkComponentMapping m{VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                             VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
        if ((fmt == 28 || fmt == 50) && vk_fmt == VK_FORMAT_R8_UNORM) {
            return {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R};
        }
        if (fmt == 111 || fmt == 114) m.g = m.b = m.a = VK_COMPONENT_SWIZZLE_ONE;
        if (fmt == 112 || fmt == 115) m.b = m.a = VK_COMPONENT_SWIZZLE_ONE;
        if (fmt == 22) m.a = VK_COMPONENT_SWIZZLE_ONE;  // X8R8G8B8
        return m;
    }

    void image_barrier(VkImage img, VkImageAspectFlags aspect, std::uint32_t levels, std::uint32_t layers,
                       VkImageLayout from, VkImageLayout to, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
                       VkPipelineStageFlags dst_stage, VkAccessFlags dst_access) {
        VkImageMemoryBarrier bar{};
        bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        bar.oldLayout = from;
        bar.newLayout = to;
        bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.image = img;
        bar.subresourceRange = {aspect, 0U, levels, 0U, layers};
        bar.srcAccessMask = src_access;
        bar.dstAccessMask = dst_access;
        vk.cmd_pipeline_barrier(frame_cmd, src_stage, dst_stage, 0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
    }

    // Gives a D3DUSAGE_RENDERTARGET texture its image now (drawn into before any upload), cleared to
    // zero and ready to sample. Depth textures (INTZ) are not supported yet: they sample as the dummy.
    // The Vulkan format for a depth texture: drawn into as depth and sampled (with linear
    // filtering, for the PCF of D3D9 shadow maps, where the device has it).
    VkFormat sampled_depth_format(std::uint32_t d3d_fmt) {
        const bool d16 = d3d_fmt == 80U;  // D3DFMT_D16
        const std::array<VkFormat, 4> order =
            d16 ? std::array<VkFormat, 4>{VK_FORMAT_D16_UNORM, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT,
                                          VK_FORMAT_D32_SFLOAT}
                : std::array<VkFormat, 4>{VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D32_SFLOAT,
                                          VK_FORMAT_D16_UNORM};
        for (const bool need_linear : {true, false}) {
            for (const VkFormat f : order) {
                VkFormatProperties fp{};
                vk.get_phys_format_props(h.physical_device, f, &fp);
                VkFormatFeatureFlags need =
                    VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
                if (need_linear) need |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
                if ((fp.optimalTilingFeatures & need) == need) return f;
            }
        }
        return VK_FORMAT_UNDEFINED;
    }

    static bool has_stencil(VkFormat f) {
        return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D16_UNORM_S8_UINT;
    }

    // A D3DUSAGE_DEPTHSTENCIL texture (shadow maps): its level surface is a depth-stencil target,
    // and it samples as depth. Starts cleared to 1.0 (far).
    bool make_depth_texture(TextureObj& t) {
        if (t.kind != 0) return false;
        const VkFormat fmt = sampled_depth_format(t.d3d_fmt);
        if (fmt == VK_FORMAT_UNDEFINED) return false;
        destroy_texture_gpu(t);
        t.levels = 1U;
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = fmt;
        ici.extent = {t.width, t.height, 1U};
        ici.mipLevels = 1U;
        ici.arrayLayers = 1U;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vk.create_image(h.device, &ici, nullptr, &t.img) != VK_SUCCESS) {
            t.img = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_image_mem_reqs(h.device, t.img, &reqs);
        if (!alloc.alloc(reqs, true, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, t.mem, &last_error) ||
            vk.bind_image_memory(h.device, t.img, t.mem.memory, t.mem.offset) != VK_SUCCESS) {
            destroy_texture_gpu(t);
            return false;
        }
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = t.img;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = fmt;
        if (t.d3d_fmt == 0x5A544E49U) {  // INTZ reads the depth value itself, in every channel
            ivci.components = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R,
                               VK_COMPONENT_SWIZZLE_R};
        }
        ivci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0U, 1U, 0U, 1U};
        if (vk.create_image_view(h.device, &ivci, nullptr, &t.view) != VK_SUCCESS) {
            destroy_texture_gpu(t);
            return false;
        }
        t.view_uid = ++next_view_uid;
        ++draw_cache_gen;
        t.vk_fmt = fmt;
        t.is_bc = false;
        t.render_target = true;
        t.depth_tex = true;
        t.can_blit_mips = false;
        t.mips_dirty = false;
        const VkCommandBuffer cmd = begin_upload_locked(false);
        if (cmd == VK_NULL_HANDLE) return false;
        const VkImageAspectFlags aspects = VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil(fmt) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0U);
        VkImageMemoryBarrier bar{};
        bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        bar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.image = t.img;
        bar.subresourceRange = {aspects, 0U, 1U, 0U, 1U};
        bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr,
                                0U, nullptr, 1U, &bar);
        const VkClearDepthStencilValue far_depth{1.0F, 0U};
        if (vk.cmd_clear_depth_stencil_image != nullptr) {
            vk.cmd_clear_depth_stencil_image(cmd, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &far_depth, 1U,
                                             &bar.subresourceRange);
        }
        bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                                0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
        t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return true;
    }

    bool make_target_texture(TextureObj& t) {
        bool depth = false;
        const VkFormat fmt = target_format(t.d3d_fmt, depth, t.force_rgba8);
        if (depth) return false;
        destroy_texture_gpu(t);
        bool linear_ok = false;
        const bool can_blit = (vk.cmd_blit_image != nullptr) && format_blittable(fmt, linear_ok);
        if (t.levels > 1U && !can_blit) t.levels = 1U;
        const std::uint32_t layers = (t.kind == 1) ? 6U : 1U;
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.flags = (t.kind == 1) ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0U;
        ici.format = fmt;
        ici.extent = {t.width, t.height, 1U};
        ici.mipLevels = t.levels;
        ici.arrayLayers = layers;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vk.create_image(h.device, &ici, nullptr, &t.img) != VK_SUCCESS) {
            t.img = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_image_mem_reqs(h.device, t.img, &reqs);
        if (!alloc.alloc(reqs, true, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, t.mem, &last_error) ||
            vk.bind_image_memory(h.device, t.img, t.mem.memory, t.mem.offset) != VK_SUCCESS) {
            destroy_texture_gpu(t);
            return false;
        }
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = t.img;
        ivci.viewType = (t.kind == 1) ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = fmt;
        ivci.components = sample_swizzle(t.d3d_fmt, fmt);
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, t.levels, 0U, layers};
        if (vk.create_image_view(h.device, &ivci, nullptr, &t.view) != VK_SUCCESS) {
            destroy_texture_gpu(t);
            return false;
        }
        t.view_uid = ++next_view_uid;
        ++draw_cache_gen;
        t.vk_fmt = fmt;
        t.is_bc = false;
        t.render_target = true;
        t.can_blit_mips = (t.levels > 1U && can_blit);
        t.mips_dirty = false;
        // Cleared with the frame's uploads, before its draws.
        const VkCommandBuffer cmd = begin_upload_locked(false);
        if (cmd == VK_NULL_HANDLE) return false;
        VkImageMemoryBarrier bar{};
        bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        bar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.image = t.img;
        bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, t.levels, 0U, layers};
        bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr,
                                0U, nullptr, 1U, &bar);
        const VkClearColorValue zero{};
        vk.cmd_clear_color_image(cmd, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1U, &bar.subresourceRange);
        bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                shader_read_stages |
                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
        t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return true;
    }

    bool create_surface_image(SurfaceObj& s) {
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = s.vk_fmt;
        ici.extent = {std::max<std::uint32_t>(1U, s.width), std::max<std::uint32_t>(1U, s.height), 1U};
        ici.mipLevels = 1U;
        ici.arrayLayers = 1U;
        ici.samples = static_cast<VkSampleCountFlagBits>(s.samples);
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        // A multisampled target is only drawn into and resolved (StretchRect), never sampled.
        ici.usage = s.depth          ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                    : s.samples > 1U ? (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
                                     : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vk.create_image(h.device, &ici, nullptr, &s.img) != VK_SUCCESS) {
            s.img = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_image_mem_reqs(h.device, s.img, &reqs);
        if (!alloc.alloc(reqs, true, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, s.mem, &last_error) ||
            vk.bind_image_memory(h.device, s.img, s.mem.memory, s.mem.offset) != VK_SUCCESS) {
            vk.destroy_image(h.device, s.img, nullptr);
            s.img = VK_NULL_HANDLE;
            alloc.free(s.mem);
            return false;
        }
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = s.img;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = s.vk_fmt;
        ivci.subresourceRange = {static_cast<VkImageAspectFlags>(s.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT),
                                 0U, 1U, 0U, 1U};
        if (vk.create_image_view(h.device, &ivci, nullptr, &s.view) != VK_SUCCESS) {
            destroy_surface_gpu(s);
            return false;
        }
        s.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        return true;
    }

    void destroy_surface_gpu(SurfaceObj& s) noexcept {
        if (s.view != VK_NULL_HANDLE) vk.destroy_image_view(h.device, s.view, nullptr);
        s.view = VK_NULL_HANDLE;
        if (s.img != VK_NULL_HANDLE) vk.destroy_image(h.device, s.img, nullptr);
        s.img = VK_NULL_HANDLE;
        alloc.free(s.mem);
    }

    void destroy_target_framebuffers() noexcept {
        for (FbEntry& e : target_fbs) {
            if (e.fb != VK_NULL_HANDLE) vk.destroy_framebuffer(h.device, e.fb, nullptr);
        }
        target_fbs.clear();
    }

    // Color target `id` (0 = backbuffer). False when it cannot be drawn into.
    bool color_target(std::uint64_t id, Target& out) {
        if (id == 0U) {
            out = {bb_img, bb_view, VK_FORMAT_R8G8B8A8_UNORM, bb_width, bb_height, 1U, 1U, &bb_layout};
            return bb_img != VK_NULL_HANDLE;
        }
        const auto it = surfaces.find(id);
        if (it == surfaces.end() || it->second.depth) return false;
        SurfaceObj& s = it->second;
        if (s.parent_tex == 0U) {
            if (s.view == VK_NULL_HANDLE) return false;
            out = {s.img, s.view, s.vk_fmt, s.width, s.height, 1U, 1U, &s.layout, s.samples,
                   saturates(s.d3d_fmt, s.vk_fmt)};
            return true;
        }
        const auto tex = textures.find(s.parent_tex);
        if (tex == textures.end() || !tex->second.render_target || tex->second.img == VK_NULL_HANDLE) return false;
        TextureObj& t = tex->second;
        const std::uint32_t layers = (t.kind == 1) ? 6U : 1U;
        if (s.level >= t.levels || s.face >= layers) return false;
        if (s.view == VK_NULL_HANDLE) {
            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = t.img;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = t.vk_fmt;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, s.level, 1U, s.face, 1U};
            if (vk.create_image_view(h.device, &ivci, nullptr, &s.view) != VK_SUCCESS) {
                s.view = VK_NULL_HANDLE;
                return false;
            }
        }
        out = {t.img, s.view, t.vk_fmt, std::max<std::uint32_t>(1U, t.width >> s.level),
               std::max<std::uint32_t>(1U, t.height >> s.level), t.levels, layers, &t.layout, 1U,
               saturates(t.d3d_fmt, t.vk_fmt)};
        return true;
    }
    // D3D9 clamps what is written to a UNORM target; a float image standing in for one does not.
    static bool saturates(std::uint32_t d3d_fmt, VkFormat vk_fmt) {
        return d3d_fmt == 36U && vk_fmt == VK_FORMAT_R16G16B16A16_SFLOAT;
    }

    static bool blend_reads_dst_alpha(std::uint32_t f) noexcept {
        return f == 7U || f == 8U || f == 11U;  // DESTALPHA, INVDESTALPHA, SRCALPHASAT
    }

    // True when drawing `st`/`ps` into a 1-channel R8_UNORM stand-in could differ from Windows
    // D3D9's A8R8G8B8 promotion (colored output, fog, partial write mask, DST_ALPHA, or separate
    // colour/alpha blend equations).
    static bool r8_draw_needs_rgba8(const wse::recomp::D3d9DrawState& st, const CompiledShader& ps) noexcept {
        if (!ps.monochrome_out) return true;
        if (st.rs[28] != 0U && st.rs[35] == 0U && ps.info.major < 3) return true;
        const std::uint32_t cm = st.rs[168] & 0xFU;
        if (cm != 0xFU && cm != 0U) return true;
        if (st.rs[27] != 0U) {
            const std::uint32_t sb = st.rs[19], db = st.rs[20], op = st.rs[171];
            const bool noop = sb == 2U && db == 1U && op == 1U &&
                              (st.rs[206] == 0U || (st.rs[207] == 2U && st.rs[208] == 1U && st.rs[209] == 1U));
            if (!noop) {
                if (blend_reads_dst_alpha(sb) || blend_reads_dst_alpha(db)) return true;
                if (sb == 14U || sb == 15U || db == 14U || db == 15U) {
                    const std::uint32_t bf = st.rs[193];
                    const std::uint32_t b0 = bf & 0xFFU;
                    if (((bf >> 8U) & 0xFFU) != b0 || ((bf >> 16U) & 0xFFU) != b0 || ((bf >> 24U) & 0xFFU) != b0) {
                        return true;
                    }
                }
                if (st.rs[206] != 0U && (st.rs[207] != sb || st.rs[208] != db || st.rs[209] != op)) return true;
            }
        }
        return false;
    }

    // Promotes an R8_UNORM A8/L8 render target in-place to R8G8B8A8_UNORM (identity swizzle),
    // expanding any already-drawn monochrome R8 pixels to (v,v,v,v) so nothing is lost.
    void promote_r8_target_to_rgba8(std::uint64_t rt_id) {
        if (rt_id == 0U || !gpu_ready) return;
        const auto sit = surfaces.find(rt_id);
        if (sit == surfaces.end() || sit->second.depth) return;
        SurfaceObj& s = sit->second;
        if (s.parent_tex == 0U) {
            if (s.vk_fmt != VK_FORMAT_R8_UNORM) return;
            flush_pending_draw();
            end_render_pass_locked();
            flush_frame_if_recording();
            wait_all_locked();
            destroy_target_framebuffers();
            destroy_surface_gpu(s);
            s.force_rgba8 = true;
            s.has_r8_draws = false;
            s.vk_fmt = VK_FORMAT_R8G8B8A8_UNORM;
            (void)create_surface_image(s);
            return;
        }
        const auto tit = textures.find(s.parent_tex);
        if (tit == textures.end() || tit->second.vk_fmt != VK_FORMAT_R8_UNORM) return;
        TextureObj& t = tit->second;
        flush_pending_draw();
        end_render_pass_locked();
        std::vector<std::uint8_t> expanded_rgba;
        if (t.has_r8_draws && !pending_clear_color && t.img != VK_NULL_HANDLE &&
            t.layout != VK_IMAGE_LAYOUT_UNDEFINED && t.width > 0U && t.height > 0U) {
            const std::size_t n_px = static_cast<std::size_t>(t.width) * t.height;
            if (ensure_readback(n_px, &last_error)) {
                const VkCommandBuffer cmd = begin_upload_locked(true);
                if (cmd != VK_NULL_HANDLE) {
                    VkImageMemoryBarrier bar{};
                    bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    bar.oldLayout = t.layout;
                    bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                    bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    bar.image = t.img;
                    bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                    bar.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
                    bar.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                    vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                            0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
                    VkBufferImageCopy reg{};
                    reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                    reg.imageExtent = {t.width, t.height, 1U};
                    vk.cmd_copy_image_to_buffer(cmd, t.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_buf, 1U, &reg);
                    VkMemoryBarrier hb{};
                    hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                    vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                            0U, 1U, &hb, 0U, nullptr, 0U, nullptr);
                    if (submit_frame_locked(VK_NULL_HANDLE, 0U, VK_NULL_HANDLE, true) && readback_mem.mapped != nullptr) {
                        alloc.invalidate(readback_mem, 0U, n_px);
                        const auto* src = static_cast<const std::uint8_t*>(readback_mem.mapped);
                        expanded_rgba.resize(n_px * 4U);
                        for (std::size_t i = 0; i < n_px; ++i) {
                            const std::uint8_t v = src[i];
                            expanded_rgba[i * 4U + 0U] = v;
                            expanded_rgba[i * 4U + 1U] = v;
                            expanded_rgba[i * 4U + 2U] = v;
                            expanded_rgba[i * 4U + 3U] = v;
                        }
                    }
                }
            }
        }
        flush_frame_if_recording();
        retire_texture_image_locked(t);
        t.force_rgba8 = true;
        t.has_r8_draws = false;
        (void)make_target_texture(t);
        if (!expanded_rgba.empty() && t.img != VK_NULL_HANDLE) {
            VkBuffer sbuf = VK_NULL_HANDLE;
            VkDeviceSize soff = 0U;
            if (stage_bytes(expanded_rgba, sbuf, soff)) {
                const VkCommandBuffer cmd = begin_upload_locked(false);
                if (cmd != VK_NULL_HANDLE) {
                    VkImageMemoryBarrier bar{};
                    bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    bar.oldLayout = t.layout;
                    bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    bar.image = t.img;
                    bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                    bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                            0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
                    VkBufferImageCopy reg{};
                    reg.bufferOffset = soff;
                    reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                    reg.imageExtent = {t.width, t.height, 1U};
                    vk.cmd_copy_buffer_to_image(cmd, sbuf, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &reg);
                    bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                    vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                            shader_read_stages | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                            0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
                    t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                }
            }
        }
    }

    void mark_r8_target_drawn(std::uint64_t rt_id, bool drawn) {
        if (rt_id == 0U) return;
        const auto sit = surfaces.find(rt_id);
        if (sit == surfaces.end() || sit->second.depth) return;
        if (sit->second.parent_tex == 0U) {
            if (sit->second.vk_fmt == VK_FORMAT_R8_UNORM) sit->second.has_r8_draws = drawn;
            return;
        }
        const auto tit = textures.find(sit->second.parent_tex);
        if (tit != textures.end() && tit->second.vk_fmt == VK_FORMAT_R8_UNORM) {
            tit->second.has_r8_draws = drawn;
        }
    }

    // Depth target `id` (0 = the automatic depth surface, `kNoDepthStencil` = none).
    bool depth_target(std::uint64_t id, Target& out) {
        if (id == wse::recomp::kNoDepthStencil) return false;
        if (id == 0U) {
            out = {depth_img, depth_view, default_depth_fmt, bb_width, bb_height, 1U, 1U, &depth_layout};
            return depth_img != VK_NULL_HANDLE;
        }
        const auto it = surfaces.find(id);
        if (it == surfaces.end() || !it->second.depth) return false;
        SurfaceObj& s = it->second;
        if (s.parent_tex != 0U) {
            const auto tex = textures.find(s.parent_tex);
            if (tex == textures.end() || !tex->second.depth_tex || tex->second.img == VK_NULL_HANDLE || s.level != 0U) {
                return false;
            }
            TextureObj& t = tex->second;
            if (s.view == VK_NULL_HANDLE) {
                VkImageViewCreateInfo ivci{};
                ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                ivci.image = t.img;
                ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
                ivci.format = t.vk_fmt;
                ivci.subresourceRange = {
                    VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil(t.vk_fmt) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0U), 0U, 1U, 0U, 1U};
                if (vk.create_image_view(h.device, &ivci, nullptr, &s.view) != VK_SUCCESS) {
                    s.view = VK_NULL_HANDLE;
                    return false;
                }
            }
            out = {t.img, s.view, t.vk_fmt, t.width, t.height, 1U, 1U, &t.layout};
            return true;
        }
        if (s.view == VK_NULL_HANDLE) return false;
        out = {s.img, s.view, s.vk_fmt, s.width, s.height, 1U, 1U, &s.layout, s.samples};
        return true;
    }

    VkFramebuffer target_framebuffer(const Target& c, const Target* d) {
        const VkImageView dv = d != nullptr ? d->view : VK_NULL_HANDLE;
        for (const FbEntry& e : target_fbs) {
            if (e.color == c.view && e.depth == dv && e.width == c.width && e.height == c.height) return e.fb;
        }
        VkRenderPass compat = get_render_pass(
            {c.fmt, d != nullptr ? d->fmt : VK_FORMAT_UNDEFINED, true, true, static_cast<std::uint8_t>(c.samples)});
        if (compat == VK_NULL_HANDLE) return VK_NULL_HANDLE;
        std::array<VkImageView, 2> views{c.view, dv};
        VkFramebufferCreateInfo fbci{};
        fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass = compat;
        fbci.attachmentCount = d != nullptr ? 2U : 1U;
        fbci.pAttachments = views.data();
        fbci.width = c.width;
        fbci.height = c.height;
        fbci.layers = 1U;
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (vk.create_framebuffer(h.device, &fbci, nullptr, &fb) != VK_SUCCESS) return VK_NULL_HANDLE;
        target_fbs.push_back({c.view, dv, c.width, c.height, fb});
        return fb;
    }

    // Generates mip levels 1..(t.levels - 1) from mip 0 using vkCmdBlitImage. Leaves all levels
    // in `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`. Caller must have closed any active render pass.
    void generate_mipmaps_locked(TextureObj& t) {
        if (!gpu_ready || t.img == VK_NULL_HANDLE || t.levels <= 1U || !t.can_blit_mips ||
            t.layout == VK_IMAGE_LAYOUT_UNDEFINED || vk.cmd_blit_image == nullptr) {
            return;
        }
        bool linear_ok = false;
        if (!format_blittable(t.vk_fmt, linear_ok) || !ensure_frame_recording()) return;

        mark_pass_start(pass_key(PassKind::MipGen));
        ++draw_stats.mip_gens;

        const std::uint32_t layers = (t.kind == 1) ? 6U : 1U;
        const VkFilter filter = linear_ok ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;

        VkPipelineStageFlags src_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkAccessFlags src_access = VK_ACCESS_MEMORY_WRITE_BIT;
        if (t.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
            src_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                        shader_read_stages;
            src_access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        } else if (t.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
                   t.layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
            src_stage = VK_PIPELINE_STAGE_TRANSFER_BIT |
                        shader_read_stages;
            src_access = VK_ACCESS_TRANSFER_WRITE_BIT;
        }

        // Transition mip 0 to TRANSFER_SRC_OPTIMAL and mips 1..N-1 from UNDEFINED to
        // TRANSFER_DST_OPTIMAL (their previous contents are completely overwritten; UNDEFINED also
        // avoids a layout mismatch when a clearing render pass only transitioned mip 0).
        std::array<VkImageMemoryBarrier, 2> init_bars{};
        init_bars[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        init_bars[0].oldLayout = t.layout;
        init_bars[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        init_bars[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        init_bars[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        init_bars[0].image = t.img;
        init_bars[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, layers};
        init_bars[0].srcAccessMask = src_access;
        init_bars[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

        init_bars[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        init_bars[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        init_bars[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        init_bars[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        init_bars[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        init_bars[1].image = t.img;
        init_bars[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 1U, t.levels - 1U, 0U, layers};
        init_bars[1].srcAccessMask = 0U;
        init_bars[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

        vk.cmd_pipeline_barrier(frame_cmd, src_stage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr,
                                2U, init_bars.data());

        std::int32_t mip_w = static_cast<std::int32_t>(std::max<std::uint32_t>(1U, t.width));
        std::int32_t mip_h = static_cast<std::int32_t>(std::max<std::uint32_t>(1U, t.height));
        for (std::uint32_t m = 1U; m < t.levels; ++m) {
            const std::int32_t next_w = std::max<std::int32_t>(1, mip_w >> 1);
            const std::int32_t next_h = std::max<std::int32_t>(1, mip_h >> 1);

            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1U, 0U, layers};
            blit.srcOffsets[0] = {0, 0, 0};
            blit.srcOffsets[1] = {mip_w, mip_h, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0U, layers};
            blit.dstOffsets[0] = {0, 0, 0};
            blit.dstOffsets[1] = {next_w, next_h, 1};
            vk.cmd_blit_image(frame_cmd, t.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t.img,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &blit, filter);

            VkImageMemoryBarrier step{};
            step.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            step.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            step.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            step.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            step.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            step.image = t.img;
            step.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, m, 1U, 0U, layers};
            step.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            step.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U,
                                    nullptr, 0U, nullptr, 1U, &step);

            mip_w = next_w;
            mip_h = next_h;
        }

        image_barrier(t.img, VK_IMAGE_ASPECT_COLOR_BIT, t.levels, layers, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_TRANSFER_WRITE_BIT,
                      shader_read_stages,
                      VK_ACCESS_SHADER_READ_BIT);
        t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        t.mips_dirty = false;
        t.last_used_frame = frame_index;
        mark_pass_end();
    }

    // A render-target texture the game stops drawing into goes back to being sampled.
    void leave_target(std::uint64_t id) {
        if (id == 0U) return;
        const auto it = surfaces.find(id);
        if (it == surfaces.end() || it->second.parent_tex == 0U) return;
        const auto tex = textures.find(it->second.parent_tex);
        if (tex == textures.end() || tex->second.img == VK_NULL_HANDLE ||
            tex->second.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL || !ensure_frame_recording()) {
            return;
        }
        TextureObj& t = tex->second;
        // D3DUSAGE_AUTOGENMIPMAP (0x400): regenerate lower mip levels after rendering into mip 0.
        if ((t.usage & 0x400U) != 0U && it->second.level == 0U && t.mips_dirty && t.can_blit_mips && t.levels > 1U) {
            generate_mipmaps_locked(t);
            return;
        }
        image_barrier(t.img, VK_IMAGE_ASPECT_COLOR_BIT, t.levels, (t.kind == 1) ? 6U : 1U,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      shader_read_stages,
                      VK_ACCESS_SHADER_READ_BIT);
        t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    // The texture of render target `id` when it is a small picture that can be a tile, else null.
    TextureObj* tile_texture(std::uint64_t id, std::uint64_t* tex_id = nullptr) {
        if (id == 0U) return nullptr;
        const auto it = surfaces.find(id);
        if (it == surfaces.end() || it->second.parent_tex == 0U || it->second.depth) return nullptr;
        const auto tex = textures.find(it->second.parent_tex);
        if (tex == textures.end()) return nullptr;
        TextureObj& t = tex->second;
        if (!t.render_target || t.img == VK_NULL_HANDLE || t.kind != 0 || t.levels != 1U ||
            t.vk_fmt != VK_FORMAT_R8_UNORM || t.width != t.height || t.width > kMaxTileSize) {
            return nullptr;
        }
        if (tex_id != nullptr) *tex_id = tex->first;
        return &t;
    }

    [[nodiscard]] bool is_open_tile(std::uint64_t tex) const noexcept {
        return std::find(tiles.begin(), tiles.end(), tex) != tiles.end();
    }

    // Makes `active_rt`, which has a clear pending, the next tile, opening the tiles' pass for the
    // first one. False: draw it in a pass of its own.
    bool begin_tile(bool need_depth) {
        std::uint64_t id = 0U;
        TextureObj* t = tile_texture(active_rt, &id);
        if (t == nullptr || !pending_clear_color) return false;
        if (tile_frame != frame_index) {
            if (tiles_now >= kMinTilesPerFrame) busy_frame = tile_frame;
            tiles_now = 0U;
            tile_frame = frame_index;
        }
        ++tiles_now;
        if ((perf_mode & (2U | 2048U)) != 0U || need_depth || pending_clear_depth ||
            (active_ds != 0U && active_ds != wse::recomp::kNoDepthStencil) || vk.cmd_copy_image == nullptr ||
            busy_frame == 0U || frame_index - busy_frame > kRecentFrames) {
            return false;
        }
        if (render_pass_active) {
            if (tiles.size() >= kTilesPerSide * kTilesPerSide || t->width * kTilesPerSide != tile_sheet.width ||
                clear_color_val[0] != tile_clear || is_open_tile(id)) {
                return false;
            }
        } else {
            const std::uint32_t side = t->width * kTilesPerSide;
            if (tile_sheet.img == VK_NULL_HANDLE || tile_sheet.width != side) {
                if (tile_sheet.img != VK_NULL_HANDLE) retire_surface_gpu(tile_sheet, false);
                tile_sheet.width = tile_sheet.height = side;
                tile_sheet.vk_fmt = VK_FORMAT_R8_UNORM;
                if (!create_surface_image(tile_sheet) || !ensure_frame_recording()) return false;
            }
            const VkRenderPass rp = get_render_pass({tile_sheet.vk_fmt, VK_FORMAT_UNDEFINED, true, false, 1U});
            const Target sheet{tile_sheet.img, tile_sheet.view, tile_sheet.vk_fmt, side, side};
            const VkFramebuffer fb = rp != VK_NULL_HANDLE ? target_framebuffer(sheet, nullptr) : VK_NULL_HANDLE;
            if (fb == VK_NULL_HANDLE) return false;
            // After the copies out of it (the pass discards what it holds).
            image_barrier(tile_sheet.img, VK_IMAGE_ASPECT_COLOR_BIT, 1U, 1U, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
            tile_clear = clear_color_val[0];
            VkClearValue cv{};
            std::copy(clear_color_val.begin(), clear_color_val.end(), cv.color.float32);
            VkRenderPassBeginInfo rpbi{};
            rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            rpbi.renderPass = rp;
            rpbi.framebuffer = fb;
            rpbi.renderArea = {{0, 0}, {side, side}};
            rpbi.clearValueCount = 1U;
            rpbi.pClearValues = &cv;
            mark_pass_start(pass_key(PassKind::Target, side, side));
            vk.cmd_begin_render_pass(frame_cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
            ++draw_stats.render_passes;
            render_pass_active = true;
            rp_color_fmt = tile_sheet.vk_fmt;
            rp_saturate = false;
            rp_depth_fmt = VK_FORMAT_UNDEFINED;
            rp_samples = 1U;
        }
        const auto n = static_cast<std::uint32_t>(tiles.size());
        rp_width = rp_height = t->width;
        rp_x = static_cast<std::int32_t>(n % kTilesPerSide * t->width);
        rp_y = static_cast<std::int32_t>(n / kTilesPerSide * t->width);
        tiles.push_back(id);
        tiles_parked = false;
        pending_clear_color = false;
        bound_pipeline = VK_NULL_HANDLE;
        bound_sampler_set = VK_NULL_HANDLE;
        return true;
    }

    // The tiles' pass has ended: each tile to its texture, which is ready to be sampled then.
    void copy_tiles_out() {
        const std::vector<std::uint64_t> done = std::exchange(tiles, {});
        tiles_parked = false;
        rp_x = rp_y = 0;
        std::vector<VkImageMemoryBarrier> bars;
        const auto barrier = [&](VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst) {
            VkImageMemoryBarrier b{};
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.oldLayout = from;
            b.newLayout = to;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = img;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
            b.srcAccessMask = src;
            b.dstAccessMask = dst;
            bars.push_back(b);
        };
        barrier(tile_sheet.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        std::vector<std::pair<TextureObj*, std::uint32_t>> out;
        for (std::uint32_t i = 0; i < done.size(); ++i) {
            const auto it = textures.find(done[i]);
            if (it == textures.end() || it->second.img == VK_NULL_HANDLE) continue;
            out.emplace_back(&it->second, i);
            barrier(it->second.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0U,
                    VK_ACCESS_TRANSFER_WRITE_BIT);
        }
        vk.cmd_pipeline_barrier(frame_cmd,
                                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                                    shader_read_stages,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr,
                                static_cast<std::uint32_t>(bars.size()), bars.data());
        bars.clear();
        for (const auto& [t, i] : out) {
            VkImageCopy c{};
            c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
            c.srcOffset = {static_cast<std::int32_t>(i % kTilesPerSide * t->width),
                           static_cast<std::int32_t>(i / kTilesPerSide * t->width), 0};
            c.extent = {t->width, t->height, 1U};
            vk.cmd_copy_image(frame_cmd, tile_sheet.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->img,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &c);
            t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier(t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, t->layout, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        }
        if (!bars.empty()) {
            vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    shader_read_stages | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0U, 0U, nullptr,
                                    0U, nullptr, static_cast<std::uint32_t>(bars.size()), bars.data());
        }
        bound_pipeline = VK_NULL_HANDLE;
        bound_sampler_set = VK_NULL_HANDLE;
    }

    // Points the next render pass at the draw state's targets, closing the current one (and
    // running a pending clear on the old target first) when they change.
    void select_targets(const wse::recomp::D3d9DrawState& st) {
        if (st.render_target == active_rt && st.depth_stencil == active_ds) return;
        flush_pending_draw();
        if (!tiles.empty() && !tiles_parked && st.depth_stencil == active_ds && tile_texture(st.render_target) != nullptr) {
            tiles_parked = true;  // likely the next tile: its first clear or draw decides
            active_rt = st.render_target;
            return;
        }
        const bool hold = active_rt == 0U && !render_pass_active && (pending_clear_color || pending_clear_depth) &&
                          st.render_target != 0U;
        if (hold) {
            held_bb_clear = {pending_clear_color, pending_clear_depth, clear_color_val, clear_depth_val,
                             clear_stencil_val, active_ds};
            pending_clear_color = false;
            pending_clear_depth = false;
        }
        if ((!render_pass_active || tiles_parked) && (pending_clear_color || pending_clear_depth)) {
            (void)ensure_render_pass_active(pending_clear_depth);
        }
        end_render_pass_locked();
        leave_target(active_rt);
        if (st.depth_stencil != active_ds) leave_depth(active_ds);
        if (bb_clear_held() && !hold) {
            if (st.render_target == 0U && (!held_bb_clear.depth || st.depth_stencil == held_bb_clear.ds)) {
                // Back on the backbuffer: its first pass clears.
                pending_clear_color = held_bb_clear.color;
                pending_clear_depth = held_bb_clear.depth;
                clear_color_val = held_bb_clear.color_val;
                clear_depth_val = held_bb_clear.depth_val;
                clear_stencil_val = held_bb_clear.stencil_val;
                held_bb_clear = {};
            } else if (st.render_target == 0U) {
                land_held_clear();
            }
        }
        active_rt = st.render_target;
        active_ds = st.depth_stencil;
        bound_pipeline = VK_NULL_HANDLE;
        bound_sampler_set = VK_NULL_HANDLE;
    }

    // A shadow map (a level of a depth texture) drawn into goes to the layout it is sampled in.
    void leave_depth(std::uint64_t id) {
        if (id == 0U || id == wse::recomp::kNoDepthStencil) return;
        const auto it = surfaces.find(id);
        if (it == surfaces.end() || it->second.parent_tex == 0U) return;
        const auto tex = textures.find(it->second.parent_tex);
        if (tex == textures.end() || !tex->second.depth_tex || tex->second.img == VK_NULL_HANDLE ||
            tex->second.layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL || !ensure_frame_recording()) {
            return;
        }
        TextureObj& t = tex->second;
        image_barrier(t.img, VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil(t.vk_fmt) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0U), 1U, 1U,
                      VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                      shader_read_stages, VK_ACCESS_SHADER_READ_BIT);
        t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    bool bb_clear_held() const { return held_bb_clear.color || held_bb_clear.depth; }

    // Runs the held backbuffer clear as a pass of its own, for anything that uses the backbuffer
    // or that depth surface before the game draws to the backbuffer again. Ends the current pass;
    // the current target's own pending clear stays pending.
    void land_held_clear() {
        if (!bb_clear_held()) return;
        flush_pending_draw();
        end_render_pass_locked();
        const bool pc = pending_clear_color, pd = pending_clear_depth;
        const std::array<float, 4> cc = clear_color_val;
        const float cd = clear_depth_val;
        const std::uint32_t cs = clear_stencil_val;
        const std::uint64_t rt = active_rt, ds = active_ds;
        active_rt = 0U;
        active_ds = held_bb_clear.ds;
        pending_clear_color = held_bb_clear.color;
        pending_clear_depth = held_bb_clear.depth;
        clear_color_val = held_bb_clear.color_val;
        clear_depth_val = held_bb_clear.depth_val;
        clear_stencil_val = held_bb_clear.stencil_val;
        held_bb_clear = {};
        (void)ensure_render_pass_active();
        end_render_pass_locked();
        active_rt = rt;
        active_ds = ds;
        pending_clear_color = pc;
        pending_clear_depth = pd;
        clear_color_val = cc;
        clear_depth_val = cd;
        clear_stencil_val = cs;
        bound_pipeline = VK_NULL_HANDLE;
        bound_sampler_set = VK_NULL_HANDLE;
    }

    bool format_blendable(VkFormat f) {
        if (const auto it = blendable_formats.find(static_cast<std::uint32_t>(f)); it != blendable_formats.end()) {
            return it->second;
        }
        VkFormatProperties fp{};
        vk.get_phys_format_props(h.physical_device, f, &fp);
        const bool ok = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0U;
        blendable_formats.emplace(static_cast<std::uint32_t>(f), ok);
        return ok;
    }

    [[nodiscard]] VertexFetch vertex_fetch() const noexcept {
        return {report.bgra_vertex_format, report.ubyte4_vertex_format, report.short_vertex_format};
    }

    bool format_blittable(VkFormat f, bool& linear_ok) {
        const auto key = static_cast<std::uint32_t>(f);
        if (const auto it = blittable_formats.find(key); it != blittable_formats.end()) {
            linear_ok = (it->second & 2U) != 0U;
            return (it->second & 1U) != 0U;
        }
        std::uint8_t bits = 0U;
        if (vk.get_phys_format_props != nullptr && h.physical_device != VK_NULL_HANDLE) {
            VkFormatProperties fp{};
            vk.get_phys_format_props(h.physical_device, f, &fp);
            const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
            if ((fp.optimalTilingFeatures & need) == need) bits |= 1U;
            if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0U) bits |= 2U;
        }
        blittable_formats.emplace(key, bits);
        linear_ok = (bits & 2U) != 0U;
        return (bits & 1U) != 0U;
    }

    // StretchRect from a multisampled render target: resolves it into `dst`, a single-sample
    // surface (a texture level or a standalone target) of the same format. A resolve cannot scale,
    // so both rectangles must be the same size; WSE2 resolves whole surfaces and copies nothing
    // else with StretchRect.
    void stretch_rect_locked(std::uint64_t src, const wse::recomp::D3d9Rect* sr, std::uint64_t dst,
                             const wse::recomp::D3d9Rect* dr) {
        // `dst` 0 is the backbuffer (the game resolves there when no post effect follows).
        if (gpu_ready && dst == 0U) land_held_clear();
        const auto sit = surfaces.find(src);
        const auto dit = surfaces.find(dst);
        if (!gpu_ready || vk.cmd_resolve_image == nullptr || sit == surfaces.end() || (dst != 0U && dit == surfaces.end()) ||
            sit->second.samples <= 1U || src == dst) {
            return;
        }
        Target from{}, to{};
        if (!color_target(src, from) || !color_target(dst, to) || to.samples != 1U || from.fmt != to.fmt) return;
        const std::int32_t sx = sr != nullptr ? sr->left : 0, sy = sr != nullptr ? sr->top : 0;
        const std::int32_t dx = dr != nullptr ? dr->left : 0, dy = dr != nullptr ? dr->top : 0;
        const std::int64_t w = sr != nullptr ? std::int64_t{sr->right} - sr->left : std::int64_t{from.width};
        const std::int64_t hh = sr != nullptr ? std::int64_t{sr->bottom} - sr->top : std::int64_t{from.height};
        const std::int64_t dw = dr != nullptr ? std::int64_t{dr->right} - dr->left : std::int64_t{to.width};
        const std::int64_t dh = dr != nullptr ? std::int64_t{dr->bottom} - dr->top : std::int64_t{to.height};
        if (w != dw || hh != dh || w <= 0 || hh <= 0 || sx < 0 || sy < 0 || dx < 0 || dy < 0 || sx + w > from.width ||
            sy + hh > from.height || dx + w > to.width || dy + hh > to.height) {
            return;
        }
        // Draws and a pending clear of the current target land before the resolve reads it.
        flush_pending_draw();
        if ((!render_pass_active || tiles_parked) && (pending_clear_color || pending_clear_depth)) {
            (void)ensure_render_pass_active();
        }
        end_render_pass_locked();
        if (!ensure_frame_recording() || *from.layout == VK_IMAGE_LAYOUT_UNDEFINED) return;  // never drawn into

        mark_pass_start(pass_key(PassKind::Resolve, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(hh)));
        image_barrier(from.img, VK_IMAGE_ASPECT_COLOR_BIT, 1U, 1U, *from.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        image_barrier(to.img, VK_IMAGE_ASPECT_COLOR_BIT, to.levels, to.layers, *to.layout,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_TRANSFER_WRITE_BIT);
        const SurfaceObj* ds = dst != 0U ? &dit->second : nullptr;
        const bool is_texture = ds != nullptr && ds->parent_tex != 0U;
        VkImageResolve r{};
        r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
        r.srcOffset = {sx, sy, 0};
        r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, is_texture ? ds->level : 0U, is_texture ? ds->face : 0U, 1U};
        r.dstOffset = {dx, dy, 0};
        r.extent = {static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(hh), 1U};
        vk.cmd_resolve_image(frame_cmd, from.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.img,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &r);

        // The multisampled target is drawn into again; a texture is sampled next.
        image_barrier(from.img, VK_IMAGE_ASPECT_COLOR_BIT, 1U, 1U, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        *from.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        const VkImageLayout after =
            is_texture ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        image_barrier(to.img, VK_IMAGE_ASPECT_COLOR_BIT, to.levels, to.layers, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, after,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      shader_read_stages |
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        mark_pass_end();
        *to.layout = after;
        if (dst == 0U) frame_touched_rt = true;
        if (is_texture && ds->level == 0U) {
            if (const auto tit = textures.find(ds->parent_tex); tit != textures.end()) tit->second.mips_dirty = true;
        }
    }

    // Whether the quad `st.quad_vertices` writes every pixel of the target, whatever was in it: the
    // post effects draw one over each of their targets without a Clear, and the pass that opens for
    // it then clears instead of loading the old picture (on Mali a full-screen draw of its own).
    bool covers_target(const wse::recomp::D3d9DrawState& st, const CompiledShader& vs, const CompiledShader& ps,
                       const VertexDeclObj* decl) {
        if (!vs.passes_position || ps.kills || decl == nullptr) return false;
        // No alpha test, blending, depth test or scissor; solid, all four channels.
        if (st.rs[15] != 0U || st.rs[27] != 0U || st.rs[7] != 0U || st.rs[174] != 0U || st.rs[8] != 3U ||
            (st.rs[168] & 0xFU) != 0xFU) {
            return false;
        }
        Target t{};
        if (!color_target(active_rt, t) || t.samples != 1U) return false;
        const auto full = [](std::uint32_t at, std::uint32_t size, std::uint32_t target) {
            return at == 0U && (size == 0U || size == target);
        };
        if (!full(st.viewport.x, st.viewport.width, t.width) || !full(st.viewport.y, st.viewport.height, t.height)) return false;
        if (const auto sit = surfaces.find(active_rt); sit != surfaces.end() && sit->second.parent_tex != 0U) {
            for (const std::uint64_t tex : st.textures) {
                if (tex == sit->second.parent_tex) return false;
            }
        }
        const D3d9VertexElement* pos = nullptr;
        for (const D3d9VertexElement& e : decl->elems) {
            if (e.stream == 0U && e.usage == d3d9sh::kPosition && e.usage_index == 0U) pos = &e;
        }
        if (pos == nullptr || pos->type != 2U || std::uint32_t{pos->offset} + 12U > st.streams[0].stride) return false;  // FLOAT3
        std::array<std::array<float, 3>, 4> v{};
        for (std::size_t i = 0; i < v.size(); ++i) {
            std::memcpy(v[i].data(), st.quad_vertices + i * st.streams[0].stride + pos->offset, sizeof(v[i]));
            if (std::fabs(v[i][0]) != 1.0F || std::fabs(v[i][1]) != 1.0F || !(v[i][2] >= 0.0F && v[i][2] <= 1.0F)) return false;
        }
        // The strip's diagonals: vertices 0 and 3, 1 and 2.
        if (v[0][0] != -v[3][0] || v[0][1] != -v[3][1] || v[1][0] != -v[2][0] || v[1][1] != -v[2][1] ||
            (v[0][0] == v[1][0] && v[0][1] == v[1][1]) || (v[0][0] == v[2][0] && v[0][1] == v[2][1])) {
            return false;
        }
        const float turn = (v[1][0] - v[0][0]) * (v[2][1] - v[0][1]) - (v[1][1] - v[0][1]) * (v[2][0] - v[0][0]);
        return st.rs[22] == 1U || (st.rs[22] == 2U && turn > 0.0F) || (st.rs[22] == 3U && turn < 0.0F);
    }

    bool ensure_render_pass_active(bool need_depth = true) {
        if (!ensure_frame_recording()) return false;
        if (render_pass_active && !tiles_parked) return true;
        if (begin_tile(need_depth)) return true;
        end_render_pass_locked();  // tiles, and this target is not one

        Target ct{};
        if (!color_target(active_rt, ct)) {
            active_rt = 0U;  // a target that cannot be drawn into: draw to the backbuffer instead
            if (!color_target(0U, ct)) return false;
        }
        Target dt{};
        bool has_depth = depth_target(active_ds, dt);
        if (has_depth && (dt.width < ct.width || dt.height < ct.height)) has_depth = false;  // D3D9 needs depth >= target
        if (has_depth && dt.samples != ct.samples) has_depth = false;  // and the same multisample type
        // Offscreen targets sharing the default depth buffer (character shadows, PostFX bloom/tonemap)
        // draw with ZENABLE=0 and ZWRITEENABLE=0. Omitting the depth attachment leaves `depth_img`
        // untouched and avoids loading/storing megabytes of depth per pass.
        if (has_depth && active_rt != 0U && active_ds == 0U && !need_depth && !pending_clear_depth) {
            has_depth = false;
        }
        if (has_depth && held_bb_clear.depth && held_bb_clear.ds == active_ds) {
            if (!pending_clear_depth && ct.width == dt.width && ct.height == dt.height) {
                // Full-size target consuming the held full-screen depth clear: fold it directly.
                clear_depth_val = held_bb_clear.depth_val;
                clear_stencil_val = held_bb_clear.stencil_val;
                pending_clear_depth = true;
                held_bb_clear.depth = false;
            } else {
                land_held_clear();
                // Re-resolve targets after `land_held_clear()` closed its pass.
                if (!color_target(active_rt, ct)) {
                    active_rt = 0U;
                    if (!color_target(0U, ct)) return false;
                }
                has_depth = depth_target(active_ds, dt) && dt.width >= ct.width && dt.height >= ct.height &&
                            dt.samples == ct.samples;
            }
        }

        const bool do_clear_c = pending_clear_color || *ct.layout == VK_IMAGE_LAYOUT_UNDEFINED;
        const bool do_clear_d = has_depth && (pending_clear_depth || *dt.layout == VK_IMAGE_LAYOUT_UNDEFINED);
        // Transition every subresource of a sampled/transferred target into COLOR_ATTACHMENT_OPTIMAL
        // even when `do_clear_c` is true: the clearing render pass only touches the single attached
        // mip/layer (`initialLayout = UNDEFINED`), so without this barrier non-attached cube faces
        // and mip levels would remain in SHADER_READ_ONLY_OPTIMAL while `*ct.layout` becomes
        // COLOR_ATTACHMENT_OPTIMAL, and a same-frame re-render with Clear would miss the WAR sync.
        if (*ct.layout != VK_IMAGE_LAYOUT_UNDEFINED && *ct.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
            image_barrier(ct.img, VK_IMAGE_ASPECT_COLOR_BIT, ct.levels, ct.layers, *ct.layout,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          shader_read_stages |
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                          0U, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
            *ct.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        if (has_depth && *dt.layout != VK_IMAGE_LAYOUT_UNDEFINED &&
            *dt.layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) {  // a shadow map, sampled before
            image_barrier(dt.img, VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil(dt.fmt) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0U), 1U, 1U,
                          *dt.layout, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                          shader_read_stages, 0U,
                          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
            *dt.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        }
        const VkFormat depth_fmt = has_depth ? dt.fmt : VK_FORMAT_UNDEFINED;
        VkRenderPass rp = get_render_pass({ct.fmt, depth_fmt, do_clear_c, do_clear_d, static_cast<std::uint8_t>(ct.samples)});
        if (rp == VK_NULL_HANDLE) return false;
        VkFramebuffer fb = (active_rt == 0U && has_depth && active_ds == 0U)
                               ? bb_fb
                               : target_framebuffer(ct, has_depth ? &dt : nullptr);
        if (fb == VK_NULL_HANDLE) return false;

        std::array<VkClearValue, 2> cv{};
        cv[0].color.float32[0] = clear_color_val[0];
        cv[0].color.float32[1] = clear_color_val[1];
        cv[0].color.float32[2] = clear_color_val[2];
        cv[0].color.float32[3] = clear_color_val[3];
        cv[1].depthStencil = {clear_depth_val, clear_stencil_val};

        VkRenderPassBeginInfo rpbi{};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = rp;
        rpbi.framebuffer = fb;
        rpbi.renderArea = {{0, 0}, {ct.width, ct.height}};
        rpbi.clearValueCount = has_depth ? 2U : 1U;
        rpbi.pClearValues = cv.data();
        mark_pass_start(active_rt == 0U ? pass_key(PassKind::Screen)
                                        : pass_key(PassKind::Target, ct.width, ct.height));
        VkCommandBuffer pre = VK_NULL_HANDLE, main = VK_NULL_HANDLE;
        if ((perf_mode & 2U) != 0U && has_depth && vk.cmd_execute_commands != nullptr) {
            pre = begin_secondary(rp, fb);
            main = pre != VK_NULL_HANDLE ? begin_secondary(rp, fb) : VK_NULL_HANDLE;
            if (main == VK_NULL_HANDLE) {
                if (pre != VK_NULL_HANDLE) vk.end_cmd_buffer(pre);
                pre = VK_NULL_HANDLE;
            }
        }
        vk.cmd_begin_render_pass(frame_cmd, &rpbi,
                                 pre != VK_NULL_HANDLE ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS
                                                       : VK_SUBPASS_CONTENTS_INLINE);
        if (pre != VK_NULL_HANDLE) {
            pre_active = true;
            pre_primary = frame_cmd;
            pre_cmd = pre;
            frame_cmd = main;
            reset_bound_state();
            pre_b_pip = VK_NULL_HANDLE;
            pre_has_vp = pre_has_sci = pre_has_bias = pre_b_dummy = false;
            pre_b_ubo = {UINT32_MAX, UINT32_MAX};
            pre_b_vbs.fill(VK_NULL_HANDLE);
            pre_b_vb_offs.fill(0U);
            pre_b_ib = VK_NULL_HANDLE;
        }
        ++draw_stats.render_passes;
        render_pass_active = true;
        if (active_rt == 0U) {
            frame_touched_rt = true;
        } else if (const auto sit = surfaces.find(active_rt);
                   sit != surfaces.end() && sit->second.parent_tex != 0U && sit->second.level == 0U) {
            if (const auto tit = textures.find(sit->second.parent_tex); tit != textures.end()) {
                tit->second.mips_dirty = true;
            }
        }
        pending_clear_color = false;
        pending_clear_depth = false;
        *ct.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        if (has_depth) *dt.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        rp_color_fmt = ct.fmt;
        rp_saturate = ct.saturate;
        rp_depth_fmt = depth_fmt;
        rp_samples = ct.samples;
        rp_width = ct.width;
        rp_height = ct.height;
        rp_x = rp_y = 0;
        bound_pipeline = VK_NULL_HANDLE;
        bound_sampler_set = VK_NULL_HANDLE;
        return true;
    }

    // Copies `n` staged bytes at `soff` into `b.vk_buf` at `dst`, ordered after earlier draws
    // that read the old bytes (`fresh`: none can) and before later draws.
    bool record_static_copy(BufferObj& b, bool fresh, VkBuffer sbuf, VkDeviceSize soff, VkDeviceSize dst,
                            VkDeviceSize n) {
        const VkCommandBuffer cmd = begin_upload_locked(b.last_used_frame == frame_index);
        if (cmd == VK_NULL_HANDLE) return false;
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        if (!fresh) {  // queued draws may still read the old bytes; an earlier copy may write the same ones
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &mb, 0U, nullptr, 0U, nullptr);
        }
        VkBufferCopy cpy{soff, dst, n};
        vk.cmd_copy_buffer(cmd, sbuf, b.vk_buf, 1U, &cpy);
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
        vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0U, 1U, &mb,
                                0U, nullptr, 0U, nullptr);
        return true;
    }

    // A static buffer whose `shadow` was freed: stage the game's new bytes straight into `vk_buf`.
    void write_static_direct(BufferObj& b, std::size_t off, std::span<const std::uint8_t> bytes) {
        if (off >= b.vk_size) return;
        const std::size_t n = std::min<std::size_t>(bytes.size(), static_cast<std::size_t>(b.vk_size) - off);
        if (n == 0U) return;
        VkBuffer sbuf = VK_NULL_HANDLE;
        VkDeviceSize soff = 0;
        if (!stage_bytes(bytes.first(n), sbuf, soff)) return;
        (void)record_static_copy(b, false, sbuf, soff, off, n);
    }

    // Packs the position stream of `b` from `shadow` (every byte of the buffer) and records its upload.
    bool build_pos_stream(BufferObj& b, const PositionStreamLayout& lay, std::uint64_t decl_hash) {
        retire_pos_stream(b);
        ++b.pos_builds;
        const std::size_t verts = b.shadow.size() / lay.src_stride;
        if (verts == 0U) return false;
        std::vector<std::uint8_t> packed(verts * lay.stride, 0U);
        for (std::size_t v = 0; v < verts; ++v) {
            const std::uint8_t* src = b.shadow.data() + v * lay.src_stride;
            std::uint8_t* dst = packed.data() + v * lay.stride;
            for (std::uint32_t r = 0; r < lay.runs; ++r) std::memcpy(dst + lay.run[r].dst, src + lay.run[r].src, lay.run[r].len);
        }
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = packed.size();
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vk.create_buffer(h.device, &bi, nullptr, &b.pos_buf) != VK_SUCCESS) {
            b.pos_buf = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements reqs{};
        vk.get_buffer_mem_reqs(h.device, b.pos_buf, &reqs);
        VkBuffer sbuf = VK_NULL_HANDLE;
        VkDeviceSize soff = 0;
        if (!alloc.alloc(reqs, false, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, b.pos_mem, &last_error) ||
            vk.bind_buffer_memory(h.device, b.pos_buf, b.pos_mem.memory, b.pos_mem.offset) != VK_SUCCESS ||
            !stage_bytes(packed, sbuf, soff)) {
            retire_pos_stream(b);
            return false;
        }
        const VkCommandBuffer cmd = begin_upload_locked(b.last_used_frame == frame_index);
        if (cmd == VK_NULL_HANDLE) {
            retire_pos_stream(b);
            return false;
        }
        VkBufferCopy cpy{soff, 0U, packed.size()};
        vk.cmd_copy_buffer(cmd, sbuf, b.pos_buf, 1U, &cpy);
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
        vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0U, 1U, &mb,
                                0U, nullptr, 0U, nullptr);
        b.pos_size = packed.size();
        b.pos_decl = decl_hash;
        b.pos_src_stride = lay.src_stride;
        b.pos_lay = lay;
        return true;
    }

    // The game wrote `bytes` at `off` of a buffer with a position stream: the same bytes, packed,
    // go into `pos_buf`. A vertex the write covers whole is copied whole; one it covers in part
    // gets only the packed bytes inside the write, the rest of it keeps what it had.
    void write_pos_stream(BufferObj& b, std::size_t off, std::span<const std::uint8_t> bytes) {
        const std::size_t verts = static_cast<std::size_t>(b.pos_size) / std::max<std::uint32_t>(1U, b.pos_lay.stride);
        if (off + bytes.size() > verts * b.pos_lay.src_stride) {  // the buffer grew past the packed copy
            retire_pos_stream(b);
            return;
        }
        std::vector<std::uint8_t> packed;
        std::vector<PositionStreamCopy> copies;
        position_stream_write(b.pos_lay, verts, off, bytes, packed, copies);
        std::vector<VkBufferCopy> regions;
        regions.reserve(copies.size());
        for (const PositionStreamCopy& c : copies) regions.push_back({c.src, c.dst, c.size});
        if (regions.empty()) return;
        VkBuffer sbuf = VK_NULL_HANDLE;
        VkDeviceSize soff = 0;
        if (!stage_bytes(packed, sbuf, soff)) {
            retire_pos_stream(b);  // could not keep it in step: the draws use the original layout
            return;
        }
        const VkCommandBuffer cmd = begin_upload_locked(b.last_used_frame == frame_index);
        if (cmd == VK_NULL_HANDLE) {
            retire_pos_stream(b);
            return;
        }
        for (VkBufferCopy& c : regions) c.srcOffset += soff;
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;  // queued draws may read, an earlier copy write, these bytes
        mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &mb, 0U, nullptr, 0U, nullptr);
        vk.cmd_copy_buffer(cmd, sbuf, b.pos_buf, static_cast<std::uint32_t>(regions.size()), regions.data());
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
        vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0U, 1U, &mb,
                                0U, nullptr, 0U, nullptr);
    }

    void upload_static_buffer(BufferObj& b) {
        if (!gpu_ready || b.shadow_dropped || b.shadow.empty()) return;
        const bool fresh = (b.vk_buf == VK_NULL_HANDLE);
        if (b.vk_buf == VK_NULL_HANDLE) {
            VkBufferCreateInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bi.size = std::max<std::size_t>(b.shadow.size(), 16U);
            bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |  // SRC: `read_buffer`
                       (b.is_index ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (vk.create_buffer(h.device, &bi, nullptr, &b.vk_buf) != VK_SUCCESS) return;
            b.vk_size = bi.size;
            VkMemoryRequirements reqs{};
            vk.get_buffer_mem_reqs(h.device, b.vk_buf, &reqs);
            if (!alloc.alloc(reqs, false, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, b.vk_mem, &last_error) ||
                vk.bind_buffer_memory(h.device, b.vk_buf, b.vk_mem.memory, b.vk_mem.offset) != VK_SUCCESS) {
                vk.destroy_buffer(h.device, b.vk_buf, nullptr);
                b.vk_buf = VK_NULL_HANDLE;
                alloc.free(b.vk_mem);
                return;
            }
        }
        // Only the bytes changed since the last upload, recorded without waiting for the GPU.
        std::size_t lo = fresh ? 0U : std::min(b.dirty_lo, b.shadow.size());
        std::size_t hi = fresh ? b.shadow.size() : std::min(b.dirty_hi, b.shadow.size());
        if (hi <= lo) {
            b.dirty = false;
            return;
        }
        VkBuffer sbuf = VK_NULL_HANDLE;
        VkDeviceSize soff = 0;
        if (!stage_bytes(std::span<const std::uint8_t>(b.shadow.data() + lo, hi - lo), sbuf, soff)) return;
        if (!record_static_copy(b, fresh, sbuf, soff, lo, hi - lo)) return;
        b.dirty = false;
        b.dirty_lo = SIZE_MAX;
        b.dirty_hi = 0U;
        // `vk_buf` now holds every byte (the staged copy above is taken): free the CPU copy.
        if (config.free_static_buffer_copies) {
            std::vector<std::uint8_t>().swap(b.shadow);
            b.shadow_dropped = true;
        }
    }

    // `pos`: for stream 0 of a skinned layout, the position stream wanted (`decl_hash` names the
    // layout); `out_pos` gets its buffer, or VK_NULL_HANDLE when there is none to use.
    bool resolve_buffer_for_draw(std::uint64_t id, VkBuffer& out_buf, VkDeviceSize& out_off, bool& out_index32,
                                 BufHit* hint = nullptr, const PositionStreamLayout* pos = nullptr,
                                 std::uint64_t decl_hash = 0U, VkBuffer* out_pos = nullptr) {
        BufferObj* bp = nullptr;
        if (hint != nullptr && hint->gen == draw_cache_gen && hint->id == id && hint->buf != nullptr) {
            bp = hint->buf;
        } else {
            const auto it = buffers.find(id);
            if (it == buffers.end()) return false;
            bp = &it->second;
            if (hint != nullptr) *hint = {draw_cache_gen, id, bp};
        }
        BufferObj& b = *bp;
        out_index32 = b.is_index32;
        if (b.dynamic) {
            if (b.size == 0U) return false;
            if (b.cur < 0) {  // first draw, or a rename that could not get a copy
                const int ni = dyn_acquire(b);
                if (ni < 0) return false;
                b.cur = ni;
                if (!b.shadow.empty()) {
                    dyn_write(b, b.insts[static_cast<std::size_t>(ni)], 0U, b.shadow.size());
                }
            }
            BufferObj::DynInst& d = b.insts[static_cast<std::size_t>(b.cur)];
            d.last_used = frame_index;
            d.used_drain = drains;
            b.dirty = false;
            out_buf = d.buf;
            out_off = 0U;
            return true;
        }
        if (pos != nullptr && !b.is_index && (b.pos_decl != decl_hash || b.pos_src_stride != pos->src_stride) &&
            !b.shadow_dropped && b.shadow.size() >= b.size && b.pos_builds < 2U && gpu_ready) {
            (void)build_pos_stream(b, *pos, decl_hash);  // before the upload frees `shadow`
        }
        if (b.dirty || b.vk_buf == VK_NULL_HANDLE) upload_static_buffer(b);
        if (b.vk_buf == VK_NULL_HANDLE) return false;
        if (out_pos != nullptr) {
            *out_pos = (pos != nullptr && b.pos_buf != VK_NULL_HANDLE && b.pos_decl == decl_hash &&
                        b.pos_src_stride == pos->src_stride)
                           ? b.pos_buf
                           : VK_NULL_HANDLE;
        }
        b.last_used_frame = frame_index;
        out_buf = b.vk_buf;
        out_off = 0U;
        return true;
    }

    bool create_texture_image_gpu(TextureObj& t, VkFormat vk_fmt, std::uint32_t w, std::uint32_t ht,
                                  std::uint32_t levels, int kind) {
        destroy_texture_gpu(t);
        t.kind = kind;
        t.width = std::max<std::uint32_t>(1U, w);
        t.height = std::max<std::uint32_t>(1U, ht);
        t.levels = std::max<std::uint32_t>(1U, levels);
        t.vk_fmt = vk_fmt;
        t.is_bc = (vk_fmt == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || vk_fmt == VK_FORMAT_BC2_UNORM_BLOCK ||
                   vk_fmt == VK_FORMAT_BC3_UNORM_BLOCK);
        const bool is_compressed = t.is_bc || vk_fmt == VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK ||
                                   vk_fmt == VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
        bool linear_ok = false;
        const bool can_blit = !is_compressed && t.levels > 1U && (vk.cmd_blit_image != nullptr) &&
                              format_blittable(vk_fmt, linear_ok);
        const std::uint32_t layers = (kind == 1) ? 6U : 1U;
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.flags = (kind == 1) ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0U;
        ici.format = vk_fmt;
        ici.extent = {t.width, t.height, 1U};
        ici.mipLevels = t.levels;
        ici.arrayLayers = layers;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                    (can_blit ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0U);
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vk.create_image(h.device, &ici, nullptr, &t.img) != VK_SUCCESS) return false;
        VkMemoryRequirements reqs{};
        vk.get_image_mem_reqs(h.device, t.img, &reqs);
        if (!alloc.alloc(reqs, true, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0U, t.mem, &last_error) ||
            vk.bind_image_memory(h.device, t.img, t.mem.memory, t.mem.offset) != VK_SUCCESS) {
            destroy_texture_gpu(t);
            return false;
        }
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = t.img;
        ivci.viewType = (kind == 1) ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = vk_fmt;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, t.levels, 0U, layers};
        if (vk.create_image_view(h.device, &ivci, nullptr, &t.view) != VK_SUCCESS) {
            destroy_texture_gpu(t);
            return false;
        }
        t.view_uid = ++next_view_uid;
        ++draw_cache_gen;
        t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        t.can_blit_mips = can_blit;
        t.mips_dirty = false;
        return true;
    }

    VkPipeline get_pipeline(const PipelineKey& key, const CompiledShader& vs, const CompiledShader& ps,
                            const VertexDeclObj* decl) {
        if (const auto it = pipeline_cache_map.find(key); it != pipeline_cache_map.end()) return it->second;

        // wse_out_mask: the varying slots this pixel shader reads (the vertex shader leaves the others
        // out), then wse_packN: what goes in each.
        std::uint32_t slots = ps.info.varying_slots;
        std::array<std::uint32_t, 6U + d3d9sh::kMaxVaryingSlots> vs_spec_vals{
            key.bgra_swz_mask, key.u8_fix_mask, key.s16_fix_mask, key.s16_2_fix_mask, key.vs_bool_mask};
        std::copy_n(ps.info.varying_pack.begin(), slots, vs_spec_vals.begin() + 6);
        if (key.ps_fog != 0U) {
            const std::uint32_t fog_x = 4U * static_cast<std::uint32_t>(d3d9sh::link_location(d3d9sh::kFog, 0));
            vs_spec_vals[6U + slots++] = fog_x * 0x01010101U;
        }
        vs_spec_vals[5] = (1U << slots) - 1U;
        if (key.all_bones != 0U) vs_spec_vals[5] |= 0x80000000U;  // see `skip_unused_bones`
        std::array<VkSpecializationMapEntry, vs_spec_vals.size()> vs_spec_entries{};
        for (std::uint32_t i = 0; i < vs_spec_entries.size(); ++i) {
            vs_spec_entries[i] = {i, i * 4U, sizeof(std::uint32_t)};
        }
        const VkSpecializationInfo vs_spec_info{static_cast<std::uint32_t>(vs_spec_entries.size()), vs_spec_entries.data(),
                                                sizeof(vs_spec_vals), vs_spec_vals.data()};

        const std::array<std::uint32_t, 5> ps_spec_vals{static_cast<std::uint32_t>(key.alpha_func), key.ps_bool_mask,
                                                        key.ps_cmp_spec, key.ps_fog, key.ps_sat};
        const std::array<VkSpecializationMapEntry, 5> ps_spec_entries{{
            {0U, 0U, sizeof(std::int32_t)},
            {1U, 4U, sizeof(std::uint32_t)},
            {2U, 8U, sizeof(std::uint32_t)},
            {3U, 12U, sizeof(std::uint32_t)},
            {4U, 16U, sizeof(std::uint32_t)},
        }};
        const VkSpecializationInfo ps_spec_info{5U, ps_spec_entries.data(), sizeof(ps_spec_vals), ps_spec_vals.data()};

        std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs.mod;
        stages[0].pName = "main";
        stages[0].pSpecializationInfo = &vs_spec_info;
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = ps.mod;
        stages[1].pName = "main";
        stages[1].pSpecializationInfo = &ps_spec_info;

        std::vector<VkVertexInputAttributeDescription> attrs;
        std::array<bool, 16> used_bindings{};
        PositionStreamLayout pos_lay{};
        const bool pos_stream = ((key.stream_present_mask >> kPosStreamBinding) & 1U) != 0U && decl != nullptr &&
                                position_stream_layout(decl->elems, key.stream_strides[0], pos_lay);
        bool uses_dummy_binding = false;
        for (const d3d9sh::Semantic& in : vs.info.inputs) {
            const D3d9VertexElement* found = nullptr;
            if (decl != nullptr) {
                for (const D3d9VertexElement& el : decl->elems) {
                    if (el.usage == in.usage && el.usage_index == in.index) {
                        found = &el;
                        break;
                    }
                }
            }
            if (found != nullptr && found->stream < kDummyVertexBinding &&
                ((key.stream_present_mask >> found->stream) & 1U) != 0U) {
                VertexFix fix = VertexFix::none;
                VkVertexInputAttributeDescription a{};
                a.location = in.reg;
                a.binding = found->stream;
                a.format = map_decl_type(found->type, vertex_fetch(), fix);
                a.offset = found->offset;
                if (pos_stream && found->stream == 0U && PositionStreamLayout::packs(found->usage)) {
                    a.binding = kPosStreamBinding;
                    a.offset = pos_lay.packed_offset(found->offset);
                }
                attrs.push_back(a);
                used_bindings[a.binding] = true;
            } else {
                VkVertexInputAttributeDescription a{};
                a.location = in.reg;
                a.binding = kDummyVertexBinding;
                a.format = VK_FORMAT_R32G32B32A32_SFLOAT;
                a.offset = 0U;
                attrs.push_back(a);
                uses_dummy_binding = true;
            }
        }
        std::vector<VkVertexInputBindingDescription> bindings;
        for (std::uint32_t s = 0; s < kDummyVertexBinding; ++s) {
            if (!used_bindings[s]) continue;
            VkVertexInputBindingDescription b{};
            b.binding = s;
            b.stride = key.stream_strides[s];
            b.inputRate = ((key.instance_mask >> s) & 1U) != 0U ? VK_VERTEX_INPUT_RATE_INSTANCE
                                                                : VK_VERTEX_INPUT_RATE_VERTEX;
            bindings.push_back(b);
        }
        if (uses_dummy_binding) {
            bindings.push_back({kDummyVertexBinding, 0U, VK_VERTEX_INPUT_RATE_INSTANCE});
        }

        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vi.vertexBindingDescriptionCount = static_cast<std::uint32_t>(bindings.size());
        vi.pVertexBindingDescriptions = bindings.data();
        vi.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attrs.size());
        vi.pVertexAttributeDescriptions = attrs.data();

        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = map_topology(key.prim_type);

        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1U;
        vp.scissorCount = 1U;

        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = (key.fill_mode == 2U && h.fill_mode_non_solid)   ? VK_POLYGON_MODE_LINE
                         : (key.fill_mode == 1U && h.fill_mode_non_solid) ? VK_POLYGON_MODE_POINT
                                                                          : VK_POLYGON_MODE_FILL;
        if (key.cull_mode == 1U) {
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        } else if (key.cull_mode == 2U) {  // D3DCULL_CW
            rs.cullMode = VK_CULL_MODE_BACK_BIT;
            rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        } else {                           // D3DCULL_CCW
            rs.cullMode = VK_CULL_MODE_BACK_BIT;
            rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
        }
        rs.depthBiasEnable = key.depth_bias_enable ? VK_TRUE : VK_FALSE;
        rs.lineWidth = 1.0F;

        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = static_cast<VkSampleCountFlagBits>(key.samples);

        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds.depthTestEnable = key.depth_enable ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = (key.depth_enable && key.depth_write) ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = map_compare_op(key.depth_func);

        VkPipelineColorBlendAttachmentState cba{};
        cba.blendEnable = key.blend_enable ? VK_TRUE : VK_FALSE;
        cba.srcColorBlendFactor = map_blend_factor(key.src_blend);
        cba.dstColorBlendFactor = map_blend_factor(key.dst_blend);
        cba.colorBlendOp = map_blend_op(key.blend_op);
        if (key.sep_alpha) {
            cba.srcAlphaBlendFactor = map_blend_factor(key.src_alpha);
            cba.dstAlphaBlendFactor = map_blend_factor(key.dst_alpha);
            cba.alphaBlendOp = map_blend_op(key.op_alpha);
        } else {
            cba.srcAlphaBlendFactor = cba.srcColorBlendFactor;
            cba.dstAlphaBlendFactor = cba.dstColorBlendFactor;
            cba.alphaBlendOp = cba.colorBlendOp;
        }
        cba.colorWriteMask = static_cast<VkColorComponentFlags>(key.color_mask & 0xFU);
        if (key.depth_only != 0U) {
            cba.blendEnable = VK_FALSE;
            cba.colorWriteMask = 0U;
        }

        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1U;
        cb.pAttachments = &cba;

        static constexpr std::array<VkDynamicState, 4> kDyn{
            VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
            VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
        VkPipelineDynamicStateCreateInfo dyn{};
        dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dyn.dynamicStateCount = static_cast<std::uint32_t>(kDyn.size());
        dyn.pDynamicStates = kDyn.data();

        VkRenderPass compat_rp = get_render_pass({key.color_fmt, key.depth_fmt, false, false, key.samples});
        if (compat_rp == VK_NULL_HANDLE) return VK_NULL_HANDLE;

        VkGraphicsPipelineCreateInfo gp{};
        gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp.stageCount = key.depth_only != 0U ? 1U : 2U;
        gp.pStages = stages.data();
        gp.pVertexInputState = &vi;
        gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vp;
        gp.pRasterizationState = &rs;
        gp.pMultisampleState = &ms;
        gp.pDepthStencilState = &ds;
        gp.pColorBlendState = &cb;
        gp.pDynamicState = &dyn;
        gp.layout = pipeline_layout;
        gp.renderPass = compat_rp;
        gp.subpass = 0U;

        VkPipeline pip = VK_NULL_HANDLE;
        if (vk.create_graphics_pipelines(h.device, pipeline_cache, 1U, &gp, nullptr, &pip) != VK_SUCCESS ||
            pip == VK_NULL_HANDLE) {
            last_error = "vkCreateGraphicsPipelines failed";
            return VK_NULL_HANDLE;
        }
        pipeline_cache_map.emplace(key, pip);
        return pip;
    }

    // `shader_dump_dir`: the translated GLSL as <FNV-1a of the D3D9 bytecode>.vert / .frag (for the
    // Mali offline compiler), each shader once.
    void dump_shader(const CompiledShader& cs) const {
        std::uint64_t h = 14695981039346656037ULL;
        for (const std::uint8_t b : cs.bytecode) h = (h ^ b) * 1099511628211ULL;
        char name[32];
        std::snprintf(name, sizeof(name), "%016llx.%s", static_cast<unsigned long long>(h), cs.is_pixel ? "frag" : "vert");
        std::ofstream out(std::filesystem::path(config.shader_dump_dir) / name, std::ios::binary | std::ios::trunc);
        out << cs.info.glsl;
    }

    // Perf test: every sampling call on a shadow sampler (sN, N in `mask`) becomes 1.0 (lit).
    static void strip_shadow_reads(std::string& g, std::uint16_t mask) {
        for (std::uint32_t n = 0; n < 16U; ++n) {
            if (((mask >> n) & 1U) == 0U) continue;
            const std::string arg = "(s" + std::to_string(n) + ",";
            for (std::size_t p = g.find(arg); p != std::string::npos; p = g.find(arg, p)) {
                std::size_t s = p;
                while (s > 0U && (std::isalnum(static_cast<unsigned char>(g[s - 1U])) != 0 || g[s - 1U] == '_')) --s;
                if (s == p) {
                    ++p;
                    continue;
                }
                int depth = 0;
                std::size_t e = p;
                for (; e < g.size(); ++e) {
                    if (g[e] == '(') ++depth;
                    if (g[e] == ')' && --depth == 0) break;
                }
                if (e >= g.size()) break;
                g.replace(s, e + 1U - s, "1.0");
                p = s + 3U;
            }
        }
    }

    bool compile_shader_if_needed(CompiledShader& cs) {
        if (cs.attempted) return cs.valid;
        cs.attempted = true;
        if (cs.bytecode.empty()) return false;
        if (!d3d9sh::translate(cs.bytecode, cs.info, cs.shadow_samplers)) {
            last_error = "d3d9sh::translate failed: " + cs.info.error;
            return false;
        }
        if (cs.no_shadow) strip_shadow_reads(cs.info.glsl, cs.shadow_samplers);
        if (cs.is_pixel) (void)d3d9sh::skip_empty_character_shadow(cs.info.glsl);
        if (!cs.is_pixel) {
            (void)d3d9sh::skip_unused_bones(cs.info.glsl);
            for (const d3d9sh::Semantic& in : cs.info.inputs) {
                if (in.usage != d3d9sh::kPosition || in.index != 0U) continue;
                cs.passes_position = d3d9sh::copies_position(cs.info.glsl, in.reg);
            }
        }
        if (cs.is_pixel) {
            const std::string& g = cs.info.glsl;
            cs.kills = g.find("0.0) discard;") != std::string::npos ||
                       g.find("(0.0)))) discard;") != std::string::npos ||
                       g.find("gl_FragDepth") != std::string::npos;
            // True for WSE2's render_character_shadow* (constant (1,1,1,1) output) and equivalent
            // monochrome broadcast shaders, which are bit-identical in R8_UNORM + {R,R,R,R}.
            const bool mono_pat =
                g.find("    oC0.xyzw = ((vec4(1.0, 0.0, 0.0, 0.0)).xxxx).xyzw;\n") != std::string::npos ||
                g.find("    r0.xyzw = ((vec4(1.0, 0.0, 0.0, 0.0)).xxxx).xyzw;\n    oC0.xyzw = ((r0)).xyzw;\n") !=
                    std::string::npos;
            const std::size_t oc_first = g.find("    oC0.");
            const bool single_oc = oc_first != std::string::npos && g.find("    oC0.", oc_first + 1U) == std::string::npos;
            cs.monochrome_out = mono_pat && single_oc;
            const std::size_t pos = g.find("vPos");  // every pixel shader declares it
            cs.reads_position = pos != std::string::npos && g.find("vPos", pos + 1U) != std::string::npos;
            // Hoist after computing `cs.kills`: early alpha test is gated by `wse_alpha_func != 0`,
            // so opaque draws (`wse_alpha_func == 0`) must not be marked as killing fragments.
            (void)d3d9sh::hoist_alpha_test_before_shadow(cs.info.glsl);
        }
        if (!config.shader_dump_dir.empty()) dump_shader(cs);
        cs.sampler_mask = 0U;
        for (std::uint32_t i = 0; i < kMaxSamplers; ++i) {
            if (cs.info.samplers[i] != 0) cs.sampler_mask |= static_cast<std::uint16_t>(1U << i);
        }
        if (!cs.is_pixel && cs.sampler_mask != 0U &&
            (shader_read_stages & VK_PIPELINE_STAGE_VERTEX_SHADER_BIT) == 0U) {
            shader_read_stages |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
            vs_read_sync_pending = true;
        }
        if (!compiler) return false;
        std::vector<std::uint32_t> spv;
        std::string log;
        const auto stage = cs.is_pixel ? wse::asset::SpirvStage::Fragment : wse::asset::SpirvStage::Vertex;
        const std::string spv_path = spirv_cache_path(cs.info.glsl, cs.is_pixel);
        if (!read_spirv(spv_path, spv)) {
            if (!compiler->compile_vulkan_glsl_to_spirv(cs.info.glsl, stage, "main", spv, nullptr, &log) || spv.empty()) {
                last_error = "glslang failed: " + log;
                return false;
            }
            write_spirv(spv_path, spv);
        }
        if (gpu_ready) {
            VkShaderModuleCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            ci.codeSize = spv.size() * sizeof(std::uint32_t);
            ci.pCode = spv.data();
            if (vk.create_shader_module(h.device, &ci, nullptr, &cs.mod) == VK_SUCCESS && cs.mod != VK_NULL_HANDLE) {
                cs.valid = true;
            }
        } else {
            cs.valid = true;
        }
        // Release translated GLSL text and unneeded bytecode once compiled to save host RAM.
        // Only base pixel shaders (shadow_samplers == 0 && !no_shadow) keep bytecode for `shadow_variant`.
        std::string().swap(cs.info.glsl);
        if (!cs.is_pixel || cs.shadow_samplers != 0U || cs.no_shadow) {
            std::vector<std::uint8_t>().swap(cs.bytecode);
        }
        return cs.valid;
    }

    // glslang's output for one GLSL text, kept in `config.spirv_cache_dir` (empty path = off). The
    // name hashes the text and the stage; kSpirvCacheVersion changes when glslang or its options do.
    [[nodiscard]] std::string spirv_cache_path(const std::string& glsl, bool pixel) const {
        if (config.spirv_cache_dir.empty()) return {};
        constexpr std::uint64_t kSpirvCacheVersion = 1U;
        std::uint64_t h = 0xCBF29CE484222325ULL ^ kSpirvCacheVersion;
        for (const char c : glsl) {
            h ^= static_cast<std::uint8_t>(c);
            h *= 0x100000001B3ULL;
        }
        char name[40];
        std::snprintf(name, sizeof(name), "%016llx.%s.spv", static_cast<unsigned long long>(h), pixel ? "frag" : "vert");
        return config.spirv_cache_dir + "/" + name;
    }

    static bool read_spirv(const std::string& path, std::vector<std::uint32_t>& spv) {
        if (path.empty()) return false;
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in) return false;
        const auto size = static_cast<std::size_t>(in.tellg());
        if (size < 20U || size % 4U != 0U) return false;
        spv.resize(size / 4U);
        in.seekg(0);
        in.read(reinterpret_cast<char*>(spv.data()), static_cast<std::streamsize>(size));
        if (!in || spv[0] != 0x07230203U) {  // the SPIR-V magic number
            spv.clear();
            return false;
        }
        return true;
    }

    static void write_spirv(const std::string& path, const std::vector<std::uint32_t>& spv) {
        if (path.empty() || spv.empty()) return;
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
        const auto* p = reinterpret_cast<const std::uint8_t*>(spv.data());
        (void)write_file_atomic(path, std::vector<std::uint8_t>(p, p + spv.size() * sizeof(std::uint32_t)));
    }

    // Shadow-map samplers for this draw: the pixel shader's 2D samplers bound to a depth texture.
    std::uint16_t shadow_mask(const D3d9DrawState& st, const CompiledShader& ps) const {
        if (shadow_textures.empty()) return 0U;
        std::uint32_t m = 0U;
        for (std::uint32_t r = ps.sampler_mask; r != 0U; r &= r - 1U) {
            const auto i = static_cast<std::uint32_t>(std::countr_zero(r));
            if (ps.info.samplers[i] != 2 || st.textures[i] == 0U) continue;
            if (std::find(shadow_textures.begin(), shadow_textures.end(), st.textures[i]) != shadow_textures.end()) {
                m |= 1U << i;
            }
        }
        return static_cast<std::uint16_t>(m);
    }

    // The pixel shader `base` (hash `base_hash`) translated with `mask` samplers as shadow maps,
    // and its hash; `base` itself when that translation fails.
    std::pair<const CompiledShader*, std::uint64_t> shadow_variant(const CompiledShader& base, std::uint64_t base_hash,
                                                                   std::uint16_t mask, bool no_shadow) {
        const std::uint64_t vh =
            base_hash ^ (0xD1B54A32D192ED03ULL * mask) ^ (no_shadow ? 0x6A09E667F3BCC909ULL : 0ULL);
        auto it = shader_by_hash.find(vh);
        if (it == shader_by_hash.end()) {
            CompiledShader v{};
            v.bytecode = base.bytecode;
            v.is_pixel = true;
            v.shadow_samplers = mask;
            v.no_shadow = no_shadow;
            it = shader_by_hash.emplace(vh, std::move(v)).first;
        }
        if (!compile_shader_if_needed(it->second)) return {&base, base_hash};
        return {&it->second, vh};
    }

    bool prepare_draw(const D3d9DrawState& st, std::uint32_t prim_type,
                      std::uint32_t& out_instance_count,
                      VkPipeline* out_pip = nullptr, VkDescriptorSet* out_smp = nullptr,
                      VkDeviceSize* out_vs_off = nullptr, VkDeviceSize* out_ps_off = nullptr,
                      std::uint64_t* out_vb_hash = nullptr) {
        if (!gpu_ready) return false;
        select_targets(st);
        if ((perf_mode & 1024U) != 0U && tile_texture(active_rt) != nullptr) return false;
        if (last_shaders.gen != draw_cache_gen || last_shaders.vs_id != st.vs || last_shaders.ps_id != st.ps) {
            last_shaders.gen = 0U;
            const auto vs_hid = shader_id_to_hash.find(st.vs);
            const auto ps_hid = shader_id_to_hash.find(st.ps);
            if (vs_hid == shader_id_to_hash.end() || ps_hid == shader_id_to_hash.end()) return false;
            const auto vs_it = shader_by_hash.find(vs_hid->second);
            const auto ps_it = shader_by_hash.find(ps_hid->second);
            if (vs_it == shader_by_hash.end() || !compile_shader_if_needed(vs_it->second) ||
                ps_it == shader_by_hash.end() || !compile_shader_if_needed(ps_it->second)) {
                return false;
            }
            // `shader_by_hash` values stay where they are (it is only ever cleared at teardown).
            last_shaders = {draw_cache_gen, st.vs, st.ps, vs_hid->second, ps_hid->second, &vs_it->second, &ps_it->second};
        }
        const CompiledShader& vs = *last_shaders.vs;
        const std::uint16_t ps_shadow = shadow_mask(st, *last_shaders.ps);
        const auto [ps_ptr, ps_hash] = ps_shadow == 0U ? std::pair{last_shaders.ps, last_shaders.ps_hash}
                                                       : shadow_variant(*last_shaders.ps, last_shaders.ps_hash, ps_shadow,
                                                                                     (perf_mode & 1U) != 0U);
        const CompiledShader& ps = *ps_ptr;
        const VertexDeclObj* decl = nullptr;
        if (st.decl != 0U) {
            if (last_decl.gen == draw_cache_gen && last_decl.id == st.decl && last_decl.decl != nullptr) {
                decl = last_decl.decl;
            } else if (const auto dit = decls.find(st.decl); dit != decls.end()) {
                decl = &dit->second;
                last_decl = {draw_cache_gen, st.decl, decl};
            }
        }

        // Resolve active vertex buffers BEFORE opening the render pass (static uploads may submit).
        std::array<VkBuffer, 16> stream_bufs{};
        std::array<VkDeviceSize, 16> stream_offs{};
        std::uint16_t present_mask = 0;
        std::uint16_t inst_mask = 0;
        std::uint32_t pos_stream_stride = 0;
        out_instance_count = 1U;
        auto resolve_stream = [&](std::uint32_t s) {
            const D3d9StreamBinding& sb = st.streams[s];
            if (sb.buffer == 0U) return;
            VkBuffer vkb = VK_NULL_HANDLE;
            VkDeviceSize vko = 0;
            bool dummy_i32 = false;
            const PositionStreamLayout* pos = nullptr;
            if (s == 0U && decl != nullptr && sb.stride != 0U && (sb.freq & 0xC0000000U) == 0U &&
                st.streams[kPosStreamBinding].buffer == 0U && sb.offset % sb.stride == 0U) {
                pos = pos_layout_for(*decl, sb.stride);
            }
            VkBuffer pos_buf = VK_NULL_HANDLE;
            if (resolve_buffer_for_draw(sb.buffer, vkb, vko, dummy_i32, s == 0U ? &last_vb0_buf : nullptr, pos,
                                        decl != nullptr ? decl->hash : 0U, &pos_buf)) {
                stream_bufs[s] = vkb;
                stream_offs[s] = vko + sb.offset;
                present_mask |= static_cast<std::uint16_t>(1U << s);
                if (pos_buf != VK_NULL_HANDLE) {
                    stream_bufs[kPosStreamBinding] = pos_buf;
                    stream_offs[kPosStreamBinding] = static_cast<VkDeviceSize>(sb.offset / sb.stride) * pos->stride;
                    present_mask |= static_cast<std::uint16_t>(1U << kPosStreamBinding);
                    pos_stream_stride = pos->stride;
                }
            }
            if ((sb.freq & 0x40000000U) != 0U) {  // D3DSTREAMSOURCE_INDEXEDDATA
                out_instance_count = std::max<std::uint32_t>(1U, sb.freq & 0x3FFFFFFFU);
            } else if ((sb.freq & 0x80000000U) != 0U) {  // D3DSTREAMSOURCE_INSTANCEDATA
                inst_mask |= static_cast<std::uint16_t>(1U << s);
            }
        };
        if (st.pipeline_gen != 0U) {
            std::uint16_t sm = static_cast<std::uint16_t>(st.stream_mask & ((1U << kDummyVertexBinding) - 1U));
            while (sm != 0U) {
                const std::uint32_t s = static_cast<std::uint32_t>(std::countr_zero(sm));
                sm &= static_cast<std::uint16_t>(sm - 1U);
                resolve_stream(s);
            }
        } else {
            for (std::uint32_t s = 0; s < kDummyVertexBinding; ++s) resolve_stream(s);
        }

        if (vs_read_sync_pending) {
            // Earlier barriers left the vertex stage out: make every earlier write visible to it.
            end_render_pass_locked();
            if (ensure_frame_recording()) {
                VkMemoryBarrier mb{};
                mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
                mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vk.cmd_pipeline_barrier(frame_cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0U, 1U, &mb, 0U, nullptr, 0U, nullptr);
            }
            vs_read_sync_pending = false;
        }
        if (active_rt != 0U) {
            Target ct_chk{};
            if (color_target(active_rt, ct_chk) && ct_chk.fmt == VK_FORMAT_R8_UNORM && r8_draw_needs_rgba8(st, ps)) {
                promote_r8_target_to_rgba8(active_rt);
            }
        }
        const bool draw_uses_depth = st.rs[7] != 0U || st.rs[14] != 0U;
        if (!tiles.empty()) {
            // A tile whose shader reads its position, or a draw that samples one not copied out yet.
            bool out = ps.reads_position;
            for (std::uint32_t m = vs.sampler_mask | ps.sampler_mask; m != 0U; m &= m - 1U) {
                out = out || is_open_tile(st.textures[static_cast<std::size_t>(std::countr_zero(m))]);
            }
            if (out) {
                flush_pending_draw();
                if (tiles_parked) (void)ensure_render_pass_active(false);  // its pending clear
                end_render_pass_locked();
            }
        }
        if (render_pass_active && rp_depth_fmt == VK_FORMAT_UNDEFINED && draw_uses_depth) {
            Target ct{}, dt{};
            if (color_target(active_rt, ct) && depth_target(active_ds, dt) && dt.width >= ct.width &&
                dt.height >= ct.height && dt.samples == ct.samples) {
                flush_pending_draw();
                end_render_pass_locked();
            }
        }
        if (!render_pass_active && !pending_clear_color && st.quad_vertices != nullptr && (perf_mode & 256U) == 0U &&
            covers_target(st, vs, ps, decl)) {
            const std::array<float, 4> old = clear_color_val;
            clear_color_val = (perf_mode & 512U) != 0U ? std::array<float, 4>{1.0F, 0.0F, 1.0F, 1.0F} : std::array<float, 4>{};
            pending_clear_color = true;
            const bool open = ensure_render_pass_active(draw_uses_depth);
            clear_color_val = old;
            if (!open) return false;
        }
        if (!ensure_render_pass_active(draw_uses_depth)) return false;
        if (active_rt != 0U && rp_color_fmt == VK_FORMAT_R8_UNORM) mark_r8_target_drawn(active_rt, true);

        VkPipeline pip = VK_NULL_HANDLE;
        VkPipeline pre_draw_pip = VK_NULL_HANDLE;
        std::uint8_t eff_alpha_func = 0U;
        const std::uint16_t vs_bool_mask = bool_spec(vs.info, st.vs_const);
        const std::uint16_t ps_bool_mask = bool_spec(ps.info, st.ps_const);
        const std::uint16_t ps_cmp_spec = cmp_spec(ps.info, st.ps_const);
        if (st.pipeline_gen != 0U && last_pipeline.gen == draw_cache_gen &&
            last_pipeline.state_gen == st.pipeline_gen && last_pipeline.prim_type == prim_type &&
            last_pipeline.present_mask == present_mask && last_pipeline.inst_mask == inst_mask &&
            last_pipeline.color_fmt == rp_color_fmt && last_pipeline.saturate == rp_saturate &&
            last_pipeline.depth_fmt == rp_depth_fmt &&
            last_pipeline.samples == rp_samples && last_pipeline.ps_hash == ps_hash &&
            last_pipeline.vs_bool_mask == vs_bool_mask &&
            last_pipeline.ps_bool_mask == ps_bool_mask && last_pipeline.ps_cmp_spec == ps_cmp_spec &&
            last_pipeline.pre_active == pre_active) {
            pip = last_pipeline.pip;
            pre_draw_pip = last_pipeline.pre_pip;
            eff_alpha_func = last_pipeline.alpha_func;
        } else {
            // Vertex shader inputs fetched in a stand-in format (VertexFix) where the device lacks
            // the real one.
            std::uint32_t bgra_swz_mask = 0U, u8_fix_mask = 0U, s16_fix_mask = 0U, s16_2_fix_mask = 0U;
            const VertexFetch hw = vertex_fetch();
            if ((!hw.bgra || !hw.ubyte4 || !hw.shorts) && decl != nullptr) {
                for (const d3d9sh::Semantic& in : vs.info.inputs) {
                    for (const D3d9VertexElement& el : decl->elems) {
                        if (el.usage == in.usage && el.usage_index == in.index) {
                            if (el.stream < kDummyVertexBinding && ((present_mask >> el.stream) & 1U) != 0U &&
                                in.reg < 32U) {
                                VertexFix fix = VertexFix::none;
                                (void)map_decl_type(el.type, hw, fix);
                                const std::uint32_t bit = static_cast<std::uint32_t>(1U) << in.reg;
                                if (fix == VertexFix::bgra) bgra_swz_mask |= bit;
                                if (fix == VertexFix::u8) u8_fix_mask |= bit;
                                if (fix == VertexFix::s16_4) s16_fix_mask |= bit;
                                if (fix == VertexFix::s16_2) s16_2_fix_mask |= bit;
                            }
                            break;
                        }
                    }
                }
            }

            PipelineKey pkey{};
            pkey.vs_hash = last_shaders.vs_hash;
            pkey.ps_hash = ps_hash;
            pkey.decl_hash = decl != nullptr ? decl->hash : 0U;
            for (std::uint32_t s = 0; s < 16U; ++s) pkey.stream_strides[s] = st.streams[s].stride;
            if (((present_mask >> kPosStreamBinding) & 1U) != 0U) pkey.stream_strides[kPosStreamBinding] = pos_stream_stride;
            pkey.instance_mask = inst_mask;
            pkey.stream_present_mask = present_mask;
            pkey.color_fmt = rp_color_fmt;
            pkey.ps_sat = rp_saturate ? 1U : 0U;
            pkey.depth_fmt = rp_depth_fmt;
            pkey.samples = static_cast<std::uint8_t>(rp_samples);
            pkey.prim_type = static_cast<std::uint8_t>(prim_type);
            pkey.cull_mode = static_cast<std::uint8_t>(st.rs[22]);
            pkey.fill_mode = static_cast<std::uint8_t>(st.rs[8]);
            pkey.depth_enable = st.rs[7] != 0U ? 1U : 0U;
            pkey.depth_write = st.rs[14] != 0U ? 1U : 0U;
            pkey.depth_func = static_cast<std::uint8_t>(st.rs[23]);
            pkey.depth_bias_enable = (st.rs[175] != 0U || st.rs[195] != 0U) ? 1U : 0U;
            pkey.blend_enable = st.rs[27] != 0U ? 1U : 0U;
            pkey.src_blend = static_cast<std::uint8_t>(st.rs[19]);
            pkey.dst_blend = static_cast<std::uint8_t>(st.rs[20]);
            pkey.blend_op = static_cast<std::uint8_t>(st.rs[171]);
            pkey.sep_alpha = st.rs[206] != 0U ? 1U : 0U;
            pkey.src_alpha = static_cast<std::uint8_t>(st.rs[207]);
            pkey.dst_alpha = static_cast<std::uint8_t>(st.rs[208]);
            pkey.op_alpha = static_cast<std::uint8_t>(st.rs[209]);
            pkey.color_mask = static_cast<std::uint8_t>(st.rs[168] & 0xFU);
            eff_alpha_func =
                (st.rs[15] != 0U && st.rs[25] >= 1U && st.rs[25] <= 7U) ? static_cast<std::uint8_t>(st.rs[25]) : 0U;
            pkey.alpha_func = eff_alpha_func;
            if (config.draw_census) {
                const std::uint32_t bits = pkey.depth_enable | (pkey.depth_write << 1U) |
                                           (static_cast<std::uint32_t>(pkey.depth_func) << 2U) |
                                           (static_cast<std::uint32_t>(pkey.blend_enable) << 6U) |
                                           (static_cast<std::uint32_t>(pkey.alpha_func) << 7U) |
                                           (static_cast<std::uint32_t>(pkey.color_mask) << 10U) |
                                           (static_cast<std::uint32_t>(pkey.src_blend & 0x1FU) << 14U) |
                                           (static_cast<std::uint32_t>(pkey.dst_blend & 0x1FU) << 19U);
                census_row = &census[CensusKey{pkey.vs_hash, pkey.ps_hash, bits, rp_width}];
            }
            pkey.bgra_swz_mask = bgra_swz_mask;
            pkey.u8_fix_mask = u8_fix_mask;
            pkey.s16_fix_mask = s16_fix_mask;
            pkey.s16_2_fix_mask = s16_2_fix_mask;
            pkey.vs_bool_mask = vs_bool_mask;
            pkey.all_bones = (perf_mode & 8U) != 0U ? 1U : 0U;
            pkey.ps_bool_mask = ps_bool_mask;
            pkey.ps_cmp_spec = ps_cmp_spec;
            // D3D9 fog: D3DRS_FOGENABLE with a ps_1_x/2_x pixel shader and a vertex shader that writes
            // oFog. Table fog (D3DRS_FOGTABLEMODE != NONE) is not done: WSE2 sets only vertex fog.
            if (st.rs[28] != 0U && st.rs[35] == 0U && ps.info.pixel && ps.info.major < 3) {
                for (const d3d9sh::Semantic& o : vs.info.outputs) {
                    if (o.usage == d3d9sh::kFog) pkey.ps_fog = 1U;
                }
            }
            if (pkey.blend_enable != 0U && !format_blendable(rp_color_fmt)) pkey.blend_enable = 0U;  // e.g. R32F
            if (pkey.blend_enable != 0U && pkey.src_blend == 2U && pkey.dst_blend == 1U &&
                pkey.blend_op == 1U &&
                (pkey.sep_alpha == 0U || (pkey.src_alpha == 2U && pkey.dst_alpha == 1U && pkey.op_alpha == 1U))) {
                pkey.blend_enable = 0U;  // ONE, ZERO, ADD: identical output, preserves Mali FPK
            }
            if (pre_active && pkey.depth_enable != 0U && pkey.depth_write != 0U && pkey.depth_func == 4U &&
                pkey.blend_enable == 0U && pkey.alpha_func == 0U && pkey.fill_mode == 3U && !ps.kills &&
                vs.sampler_mask == 0U) {
                PipelineKey dk = pkey;
                dk.depth_only = 1U;
                dk.color_mask = 0U;
                pre_draw_pip = get_pipeline(dk, vs, ps, decl);
                if (pre_draw_pip != VK_NULL_HANDLE) pkey.depth_write = 0U;  // LESS_EQUAL against the pre-pass
            }

            if (last_pipeline.gen == draw_cache_gen && last_pipeline.key == pkey) {
                pip = last_pipeline.pip;
            } else {
                pip = get_pipeline(pkey, vs, ps, decl);
                if (pip == VK_NULL_HANDLE) return false;
                last_pipeline.gen = draw_cache_gen;
                last_pipeline.key = pkey;
                last_pipeline.pip = pip;
            }
            last_pipeline.state_gen = st.pipeline_gen;
            last_pipeline.prim_type = prim_type;
            last_pipeline.present_mask = present_mask;
            last_pipeline.inst_mask = inst_mask;
            last_pipeline.color_fmt = rp_color_fmt;
            last_pipeline.saturate = rp_saturate;
            last_pipeline.depth_fmt = rp_depth_fmt;
            last_pipeline.samples = rp_samples;
            last_pipeline.alpha_func = eff_alpha_func;
            last_pipeline.ps_hash = ps_hash;
            last_pipeline.vs_bool_mask = vs_bool_mask;
            last_pipeline.ps_bool_mask = ps_bool_mask;
            last_pipeline.ps_cmp_spec = ps_cmp_spec;
            last_pipeline.pre_pip = pre_draw_pip;
            last_pipeline.pre_active = pre_active;
        }
        pre_pip = pre_draw_pip;
        if (out_pip != nullptr) *out_pip = pip;
        if (pip != bound_pipeline) {
            flush_pending_draw();
            vk.cmd_bind_pipeline(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pip);
            bound_pipeline = pip;
            ++draw_stats.pipeline_binds;
        } else {
            ++draw_stats.state_binds_skipped;
        }

        // Dynamic viewport, scissor, depth bias, blend constants.
        const std::uint32_t vpw = st.viewport.width != 0U ? st.viewport.width : rp_width;
        const std::uint32_t vph = st.viewport.height != 0U ? st.viewport.height : rp_height;
        VkViewport vvp{};
        vvp.x = static_cast<float>(st.viewport.x) + static_cast<float>(rp_x);
        vvp.y = static_cast<float>(st.viewport.y) + static_cast<float>(rp_y);
        vvp.width = static_cast<float>(vpw);
        vvp.height = static_cast<float>(vph);
        vvp.minDepth = st.viewport.min_z;
        vvp.maxDepth = st.viewport.max_z;
        pre_vp = vvp;
        if (!has_bound_vp || std::memcmp(&bound_vp, &vvp, sizeof(vvp)) != 0) {
            flush_pending_draw();
            vk.cmd_set_viewport(frame_cmd, 0U, 1U, &vvp);
            bound_vp = vvp;
            has_bound_vp = true;
        } else {
            ++draw_stats.state_binds_skipped;
        }

        VkRect2D sci{};
        if (st.rs[174] != 0U) {  // D3DRS_SCISSORTESTENABLE
            const std::int32_t l = std::clamp<std::int32_t>(st.scissor.left, 0, static_cast<std::int32_t>(rp_width));
            const std::int32_t t = std::clamp<std::int32_t>(st.scissor.top, 0, static_cast<std::int32_t>(rp_height));
            const std::int32_t r = std::clamp<std::int32_t>(st.scissor.right, l, static_cast<std::int32_t>(rp_width));
            const std::int32_t b = std::clamp<std::int32_t>(st.scissor.bottom, t, static_cast<std::int32_t>(rp_height));
            sci = {{l, t}, {static_cast<std::uint32_t>(r - l), static_cast<std::uint32_t>(b - t)}};
        } else {
            sci = {{static_cast<std::int32_t>(st.viewport.x), static_cast<std::int32_t>(st.viewport.y)}, {vpw, vph}};
        }
        if (!tiles.empty()) {  // within its tile
            const auto w = static_cast<std::int32_t>(rp_width), hh = static_cast<std::int32_t>(rp_height);
            const std::int32_t l = std::min(sci.offset.x, w), t = std::min(sci.offset.y, hh);
            sci.extent = {std::min(sci.extent.width, static_cast<std::uint32_t>(w - l)),
                          std::min(sci.extent.height, static_cast<std::uint32_t>(hh - t))};
            sci.offset = {l + rp_x, t + rp_y};
        }
        pre_sci = sci;
        if (!has_bound_sci || std::memcmp(&bound_sci, &sci, sizeof(sci)) != 0) {
            flush_pending_draw();
            vk.cmd_set_scissor(frame_cmd, 0U, 1U, &sci);
            bound_sci = sci;
            has_bound_sci = true;
        } else {
            ++draw_stats.state_binds_skipped;
        }

        pre_use_bias = false;
        if (vk.cmd_set_depth_bias != nullptr) {
            float slope = 0.0F, bias = 0.0F;
            std::memcpy(&slope, &st.rs[175], 4);
            std::memcpy(&bias, &st.rs[195], 4);
            // D3DRS_DEPTHBIAS is in depth units (added to z in [0, 1]); Vulkan's constant factor
            // counts the depth format's smallest step r: 2^-24 for D24, 2^-16 for D16, and, as DXVK
            // takes it for float depth, 2^-23.
            bias *= (rp_depth_fmt == VK_FORMAT_D16_UNORM || rp_depth_fmt == VK_FORMAT_D16_UNORM_S8_UINT) ? 65536.0F
                    : (rp_depth_fmt == VK_FORMAT_D32_SFLOAT || rp_depth_fmt == VK_FORMAT_D32_SFLOAT_S8_UINT) ? 8388608.0F
                                                                                                           : 16777216.0F;
            pre_use_bias = true;
            pre_bias = bias;
            pre_slope = slope;
            if (!has_bound_bias || bound_bias != bias || bound_slope != slope) {
                flush_pending_draw();
                vk.cmd_set_depth_bias(frame_cmd, bias, 0.0F, slope);
                bound_bias = bias;
                bound_slope = slope;
                has_bound_bias = true;
            } else {
                ++draw_stats.state_binds_skipped;
            }
        }
        if (vk.cmd_set_blend_constants != nullptr) {
            const std::uint32_t bf = st.rs[193];
            const std::array<float, 4> c = {((bf >> 16) & 0xFFU) / 255.0F, ((bf >> 8) & 0xFFU) / 255.0F,
                                            (bf & 0xFFU) / 255.0F, ((bf >> 24) & 0xFFU) / 255.0F};
            if (!has_bound_blend || bound_blend != c) {
                flush_pending_draw();
                vk.cmd_set_blend_constants(frame_cmd, c.data());
                bound_blend = c;
                has_bound_blend = true;
            } else {
                ++draw_stats.state_binds_skipped;
            }
        }

        // Write VS + PS UBOs into the dynamic ring buffer (reusing unchanged stage slices).
        const std::uint32_t vs_c_regs = std::min<std::uint32_t>(256U, vs.info.max_c_reg);
        const std::uint32_t ps_c_regs = std::min<std::uint32_t>(256U, ps.info.max_c_reg);
        const float vs_pf[4] = {vpw > 0U ? (1.0F / static_cast<float>(vpw)) : 0.0F,
                                vph > 0U ? (1.0F / static_cast<float>(vph)) : 0.0F,
                                0.0F, 0.0F};
        // x, z, w: D3DRS_FOGCOLOR (0xAARRGGBB) for the fog after a ps_1_x/2_x pixel shader.
        const std::uint32_t fog_c = st.rs[34];
        const float ps_pf[4] = {static_cast<float>((fog_c >> 16) & 0xFFU) / 255.0F,
                                eff_alpha_func != 0U ? static_cast<float>(st.rs[24] & 0xFFU) : 0.0F,
                                static_cast<float>((fog_c >> 8) & 0xFFU) / 255.0F,
                                static_cast<float>(fog_c & 0xFFU) / 255.0F};
        bool vs_same = false;
        if (has_last_vs_ubo && vs_c_regs <= last_vs_valid_c &&
            (!vs.info.uses_int_c || last_vs_valid_i) && (!vs.info.uses_bool_c || last_vs_valid_b)) {
            if (st.vs_const_gen != 0U) {
                vs_same = (last_vs_const_gen == st.vs_const_gen) &&
                          (std::memcmp(last_vs_pf, vs_pf, sizeof(vs_pf)) == 0);
            } else if (last_vs_const_gen == 0U) {
                vs_same =
                    (vs_c_regs == 0U || std::memcmp(last_vs_ubo.c, st.vs_const.c.data(), vs_c_regs * 16U) == 0) &&
                    (!vs.info.uses_int_c || std::memcmp(last_vs_ubo.i, st.vs_const.i.data(), sizeof(last_vs_ubo.i)) == 0) &&
                    (!vs.info.uses_bool_c || std::memcmp(last_vs_ubo.b, st.vs_const.b.data(), sizeof(last_vs_ubo.b)) == 0) &&
                    std::memcmp(last_vs_ubo.posfix, vs_pf, sizeof(vs_pf)) == 0;
            }
        }
        bool ps_same = false;
        if (has_last_ps_ubo && ps_c_regs <= last_ps_valid_c &&
            (!ps.info.uses_int_c || last_ps_valid_i) && (!ps.info.uses_bool_c || last_ps_valid_b)) {
            if (st.ps_const_gen != 0U) {
                ps_same = (last_ps_const_gen == st.ps_const_gen) &&
                          (std::memcmp(last_ps_pf, ps_pf, sizeof(ps_pf)) == 0);
            } else if (last_ps_const_gen == 0U) {
                ps_same =
                    (ps_c_regs == 0U || std::memcmp(last_ps_ubo.c, st.ps_const.c.data(), ps_c_regs * 16U) == 0) &&
                    (!ps.info.uses_int_c || std::memcmp(last_ps_ubo.i, st.ps_const.i.data(), sizeof(last_ps_ubo.i)) == 0) &&
                    (!ps.info.uses_bool_c || std::memcmp(last_ps_ubo.b, st.ps_const.b.data(), sizeof(last_ps_ubo.b)) == 0) &&
                    std::memcmp(last_ps_ubo.posfix, ps_pf, sizeof(ps_pf)) == 0;
            }
        }
        const VkDeviceSize vs_step = ubo_slice_bytes(vs_c_regs, vs.info.uses_int_c, vs.info.uses_bool_c);
        const VkDeviceSize ps_step = ubo_slice_bytes(ps_c_regs, ps.info.uses_int_c, ps.info.uses_bool_c);
        if ((vs_same != ps_same) &&
            ubo_ring.cursor + std::max<VkDeviceSize>(vs_same ? ps_step : vs_step, sizeof(StageUboData)) > ubo_ring.cap) {
            // Growing ubo_ring allocates a new buffer and descriptor set; re-upload both stages.
            vs_same = false;
            ps_same = false;
        }

        VkDeviceSize vs_off = last_vs_off, ps_off = last_ps_off;
        if (!vs_same && !ps_same) {
            if (!alloc_ubo_pair(vs_step, ps_step, vs_off, ps_off)) return false;
        } else {
            if (!vs_same && !alloc_single_ubo(vs_step, vs_off)) return false;
            if (!ps_same && !alloc_single_ubo(ps_step, ps_off)) return false;
        }
        if (!vs_same) {
            auto* dst = static_cast<std::uint8_t*>(ubo_ring.mem.mapped) + vs_off;
            if (vs_c_regs > 0U) std::memcpy(dst + offsetof(StageUboData, c), st.vs_const.c.data(), vs_c_regs * 16U);
            draw_stats.ubo_bytes_vs += vs_c_regs * 16U;
            if (vs.info.uses_int_c) std::memcpy(dst + offsetof(StageUboData, i), st.vs_const.i.data(), sizeof(last_vs_ubo.i));
            if (vs.info.uses_bool_c) std::memcpy(dst + offsetof(StageUboData, b), st.vs_const.b.data(), sizeof(last_vs_ubo.b));
            std::memcpy(dst + offsetof(StageUboData, posfix), vs_pf, sizeof(vs_pf));
            if (st.vs_const_gen != 0U) {
                last_vs_const_gen = st.vs_const_gen;
                std::memcpy(last_vs_pf, vs_pf, sizeof(vs_pf));
            } else {
                last_vs_const_gen = 0U;
                if (vs_c_regs > 0U) std::memcpy(last_vs_ubo.c, st.vs_const.c.data(), vs_c_regs * 16U);
                if (vs.info.uses_int_c) std::memcpy(last_vs_ubo.i, st.vs_const.i.data(), sizeof(last_vs_ubo.i));
                if (vs.info.uses_bool_c) std::memcpy(last_vs_ubo.b, st.vs_const.b.data(), sizeof(last_vs_ubo.b));
                std::memcpy(last_vs_ubo.posfix, vs_pf, sizeof(vs_pf));
            }
            last_vs_off = vs_off;
            last_vs_valid_c = vs_c_regs;
            last_vs_valid_i = vs.info.uses_int_c;
            last_vs_valid_b = vs.info.uses_bool_c;
            has_last_vs_ubo = true;
            ++draw_stats.ubo_uploads_vs;
        } else {
            ++draw_stats.ubo_reused_vs;
        }
        if (!ps_same) {
            auto* dst = static_cast<std::uint8_t*>(ubo_ring.mem.mapped) + ps_off;
            if (ps_c_regs > 0U) std::memcpy(dst + offsetof(StageUboData, c), st.ps_const.c.data(), ps_c_regs * 16U);
            if (ps.info.uses_int_c) std::memcpy(dst + offsetof(StageUboData, i), st.ps_const.i.data(), sizeof(last_ps_ubo.i));
            if (ps.info.uses_bool_c) std::memcpy(dst + offsetof(StageUboData, b), st.ps_const.b.data(), sizeof(last_ps_ubo.b));
            std::memcpy(dst + offsetof(StageUboData, posfix), ps_pf, sizeof(ps_pf));
            if (st.ps_const_gen != 0U) {
                last_ps_const_gen = st.ps_const_gen;
                std::memcpy(last_ps_pf, ps_pf, sizeof(ps_pf));
            } else {
                last_ps_const_gen = 0U;
                if (ps_c_regs > 0U) std::memcpy(last_ps_ubo.c, st.ps_const.c.data(), ps_c_regs * 16U);
                if (ps.info.uses_int_c) std::memcpy(last_ps_ubo.i, st.ps_const.i.data(), sizeof(last_ps_ubo.i));
                if (ps.info.uses_bool_c) std::memcpy(last_ps_ubo.b, st.ps_const.b.data(), sizeof(last_ps_ubo.b));
                std::memcpy(last_ps_ubo.posfix, ps_pf, sizeof(ps_pf));
            }
            last_ps_off = ps_off;
            last_ps_valid_c = ps_c_regs;
            last_ps_valid_i = ps.info.uses_int_c;
            last_ps_valid_b = ps.info.uses_bool_c;
            has_last_ps_ubo = true;
            ++draw_stats.ubo_uploads_ps;
        } else {
            ++draw_stats.ubo_reused_ps;
        }
        if (out_vs_off != nullptr) *out_vs_off = vs_off;
        if (out_ps_off != nullptr) *out_ps_off = ps_off;

        const std::array<std::uint32_t, 2> dyn_offs{static_cast<std::uint32_t>(vs_off),
                                                    static_cast<std::uint32_t>(ps_off)};
        if (bound_ubo_offs != dyn_offs) {
            flush_pending_draw();
            vk.cmd_bind_desc_sets(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                  0U, 1U, &ubo_desc_set, 2U, dyn_offs.data());
            bound_ubo_offs = dyn_offs;
        } else {
            ++draw_stats.state_binds_skipped;
        }

        // Same frame (so the textures are already marked used in it), same shaders, textures
        // and sampler states: the same set.
        VkDescriptorSet smp_set = VK_NULL_HANDLE;
        const std::size_t nsmp = sampler_binding_count;
        const std::uint16_t active_smp_mask =
            static_cast<std::uint16_t>((vs.sampler_mask | ps.sampler_mask) & ((1U << nsmp) - 1U));
        if (active_smp_mask != 0U) {
            SamplerSetHit& ls = last_sampler_set;
            bool smp_hit = false;
            if (ls.gen == draw_cache_gen && ls.frame == frame_index && ls.vs == &vs && ls.ps == &ps) {
                if (st.sampler_gen != 0U) {
                    if (ls.sampler_gen == st.sampler_gen) {
                        smp_hit = true;
                        for (std::uint16_t am = active_smp_mask; am != 0U;) {
                            const std::uint32_t i = static_cast<std::uint32_t>(std::countr_zero(am));
                            am &= static_cast<std::uint16_t>(am - 1U);
                            if (ls.textures[i] != st.textures[i]) {
                                smp_hit = false;
                                break;
                            }
                        }
                    }
                } else if (ls.sampler_gen == 0U &&
                           std::memcmp(ls.textures.data(), st.textures.data(), nsmp * sizeof(std::uint64_t)) == 0 &&
                           std::memcmp(ls.samplers.data(), st.samplers.data(), nsmp * sizeof(D3d9SamplerState)) == 0) {
                    smp_hit = true;
                }
            }
            if (smp_hit) {
                smp_set = ls.set;
            } else {
                smp_set = get_sampler_set(st, vs.info, ps.info, active_smp_mask);
                if (smp_set != VK_NULL_HANDLE) {
                    ls.gen = draw_cache_gen;
                    ls.frame = frame_index;
                    ls.vs = &vs;
                    ls.ps = &ps;
                    ls.sampler_gen = st.sampler_gen;
                    if (st.sampler_gen != 0U) {
                        for (std::uint16_t am = active_smp_mask; am != 0U;) {
                            const std::uint32_t i = static_cast<std::uint32_t>(std::countr_zero(am));
                            am &= static_cast<std::uint16_t>(am - 1U);
                            ls.textures[i] = st.textures[i];
                        }
                    } else {
                        std::memcpy(ls.textures.data(), st.textures.data(), nsmp * sizeof(std::uint64_t));
                        std::memcpy(ls.samplers.data(), st.samplers.data(), nsmp * sizeof(D3d9SamplerState));
                    }
                    ls.set = smp_set;
                } else {
                    ls.gen = 0U;
                }
            }
        }
        if (out_smp != nullptr) *out_smp = smp_set;
        if (smp_set != VK_NULL_HANDLE && smp_set != bound_sampler_set) {
            flush_pending_draw();
            vk.cmd_bind_desc_sets(frame_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                                  1U, 1U, &smp_set, 0U, nullptr);
            bound_sampler_set = smp_set;
        } else {
            ++draw_stats.state_binds_skipped;
        }

        // Bind active vertex streams + dummy fallback stream 15 (only when changed).
        std::uint64_t vb_hash = 14695981039346656037ULL;
        for (std::uint16_t pm = present_mask; pm != 0U;) {
            const std::uint32_t s = static_cast<std::uint32_t>(std::countr_zero(pm));
            pm &= static_cast<std::uint16_t>(pm - 1U);
            hash_mix(vb_hash, static_cast<std::uint64_t>(s));
            hash_mix(vb_hash, reinterpret_cast<std::uintptr_t>(stream_bufs[s]));
            hash_mix(vb_hash, stream_offs[s]);
            if (bound_vbs[s] != stream_bufs[s] || bound_vb_offs[s] != stream_offs[s]) {
                flush_pending_draw();
                vk.cmd_bind_vertex_buffers(frame_cmd, s, 1U, &stream_bufs[s], &stream_offs[s]);
                bound_vbs[s] = stream_bufs[s];
                bound_vb_offs[s] = stream_offs[s];
                ++draw_stats.vb_binds;
            } else {
                ++draw_stats.state_binds_skipped;
            }
        }
        if (out_vb_hash != nullptr) *out_vb_hash = vb_hash;
        if (!bound_dummy_vb) {
            flush_pending_draw();
            const VkDeviceSize zero_off = 0U;
            vk.cmd_bind_vertex_buffers(frame_cmd, kDummyVertexBinding, 1U, &dummy_vb, &zero_off);
            bound_dummy_vb = true;
            ++draw_stats.vb_binds;
        }
        if (pre_pip != VK_NULL_HANDLE) record_pre_binds(dyn_offs, present_mask, stream_bufs, stream_offs);
        return true;
    }
};

VulkanD3d9Backend::VulkanD3d9Backend(std::shared_ptr<VulkanDriverLoader> loader, VulkanD3d9Config config)
    : impl_(std::make_unique<Impl>(std::move(loader), std::move(config))) {}

VulkanD3d9Backend::~VulkanD3d9Backend() = default;

bool VulkanD3d9Backend::init(std::uint32_t width, std::uint32_t height, std::uint32_t color_fmt,
                             std::uint32_t depth_fmt, std::string* error_out) {
    (void)color_fmt;
    (void)depth_fmt;
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    return impl_->init(width, height, error_out);
}

bool VulkanD3d9Backend::reset(std::uint32_t width, std::uint32_t height, std::uint32_t color_fmt,
                              std::uint32_t depth_fmt, std::string* error_out) {
    (void)color_fmt;
    (void)depth_fmt;
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    if (!impl_->initialized) return impl_->init(width, height, error_out);
    if (!impl_->gpu_ready) {
        impl_->bb_width = std::max<std::uint32_t>(1U, width);
        impl_->bb_height = std::max<std::uint32_t>(1U, height);
        return true;
    }
    impl_->flush_frame_if_recording();
    if (impl_->vk.device_wait_idle != nullptr) {
        impl_->note_vk_result_locked("vkDeviceWaitIdle(reset)", impl_->vk.device_wait_idle(impl_->h.device));
        if (!impl_->gpu_ready) {
            set_err(error_out, impl_->last_error);
            return false;
        }
    }
    if (!impl_->create_backbuffer(width, height, error_out)) return false;
#ifdef __ANDROID__
    if (impl_->active_window != nullptr) {
        if (impl_->android_path == Impl::AndroidPresentPath::ahb_surface_control) {
            if (!impl_->setup_ahb_surface_control_locked()) {
                impl_->android_path = Impl::AndroidPresentPath::native_window_cpu;
                impl_->report.presentation_path = "native_window_cpu_fallback(ANativeWindow_lock)";
            }
        } else if (impl_->android_path == Impl::AndroidPresentPath::native_window_cpu) {
            ++impl_->cpu_win_epoch;  // the next window write sets the new size
        }
    }
#endif
    return true;
}

const D3d9DriverReport& VulkanD3d9Backend::report() const noexcept { return impl_->report; }

void VulkanD3d9Backend::create_buffer(std::uint64_t id, bool is_index, std::uint32_t size,
                                      bool dynamic, std::uint32_t fmt) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    const auto old = impl_->buffers.find(id);
    if (old != impl_->buffers.end()) {
        if (impl_->gpu_ready && (old->second.vk_buf != VK_NULL_HANDLE || !old->second.insts.empty())) {
            impl_->flush_pending_draw();
            impl_->retire_buffer_gpu(old->second);
        }
        impl_->buffers.erase(old);
        ++impl_->draw_cache_gen;
    }
    Impl::BufferObj b{};
    b.is_index = is_index;
    b.is_index32 = (fmt == 102U);
    b.dynamic = dynamic;
    b.size = size;
    if (!dynamic) b.shadow.assign(size, 0U);
    b.dirty = true;
    impl_->buffers.emplace(id, std::move(b));
}

void* VulkanD3d9Backend::lock_buffer(std::uint64_t id, std::uint32_t offset, std::uint32_t size,
                                     std::uint32_t lock_flags) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    if (!impl_->gpu_ready) return nullptr;
    const auto it = impl_->buffers.find(id);
    if (it == impl_->buffers.end()) return nullptr;
    Impl::BufferObj& b = it->second;
    if (!b.dynamic || b.size == 0U || offset >= b.size) return nullptr;
    if (size != 0U && size > b.size - offset) return nullptr;

    // READONLY: expose the current GPU-visible copy directly without renaming or marking dirty.
    if ((lock_flags & kLockReadOnly) != 0U) {
        if (b.cur < 0) return nullptr;
        const Impl::BufferObj::DynInst& d = b.insts[static_cast<std::size_t>(b.cur)];
        return d.mem.mapped != nullptr ? (static_cast<std::uint8_t*>(d.mem.mapped) + offset) : nullptr;
    }

    impl_->flush_pending_draw();
    if (b.cur >= 0) {
        Impl::BufferObj::DynInst& d = b.insts[static_cast<std::size_t>(b.cur)];
        if ((lock_flags & kLockNoOverwrite) != 0U || !impl_->dyn_busy(d)) {
            if (d.mem.mapped == nullptr) return nullptr;
            b.shadow_stale = true;
            return static_cast<std::uint8_t*>(d.mem.mapped) + offset;
        }
    }
    const bool keep_rest = (lock_flags & kLockDiscard) == 0U;
    const int prev = b.cur;
    const int ni = impl_->dyn_acquire(b);
    if (ni < 0) return nullptr;
    Impl::BufferObj::DynInst& fresh = b.insts[static_cast<std::size_t>(ni)];
    if (fresh.mem.mapped == nullptr) return nullptr;
    if (keep_rest) {
        if (prev >= 0 && b.insts[static_cast<std::size_t>(prev)].mem.mapped != nullptr) {
            std::memcpy(fresh.mem.mapped, b.insts[static_cast<std::size_t>(prev)].mem.mapped, b.size);
            impl_->alloc.flush(fresh.mem, 0U, b.size);
        } else if (!b.shadow.empty()) {
            impl_->dyn_write(b, fresh, 0U, b.shadow.size());
        }
    }
    b.cur = ni;
    b.shadow_stale = true;
    return static_cast<std::uint8_t*>(fresh.mem.mapped) + offset;
}

void VulkanD3d9Backend::unlock_buffer(std::uint64_t id, std::uint32_t offset, std::uint32_t size,
                                      std::uint32_t lock_flags) {
    if ((lock_flags & kLockReadOnly) != 0U) return;
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    if (!impl_->gpu_ready) return;
    const auto it = impl_->buffers.find(id);
    if (it == impl_->buffers.end()) return;
    Impl::BufferObj& b = it->second;
    if (!b.dynamic || b.cur < 0 || b.size == 0U || offset >= b.size) return;
    const Impl::BufferObj::DynInst& d = b.insts[static_cast<std::size_t>(b.cur)];
    if (!d.mem.coherent) {
        const std::size_t n = (size == 0U) ? (b.size - offset) : std::min<std::size_t>(size, b.size - offset);
        if (n > 0U) impl_->alloc.flush(d.mem, offset, n);
    }
}

void VulkanD3d9Backend::update_buffer(std::uint64_t id, std::uint32_t offset,
                                      std::span<const std::uint8_t> bytes, std::uint32_t lock_flags) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    impl_->flush_pending_draw();
    const auto it = impl_->buffers.find(id);
    if (it == impl_->buffers.end() || bytes.empty()) return;
    Impl::BufferObj& b = it->second;
    if (b.pos_buf != VK_NULL_HANDLE) impl_->write_pos_stream(b, offset, bytes);  // keep it in step
    if (b.shadow_dropped) {  // static, and `vk_buf` already has the other bytes
        impl_->write_static_direct(b, offset, bytes);
        return;
    }
    const std::size_t end = static_cast<std::size_t>(offset) + bytes.size();
    auto write_shadow = [&] {
        if (b.shadow.size() < end) b.shadow.resize(end, 0U);
        std::memcpy(b.shadow.data() + offset, bytes.data(), bytes.size());
    };
    if (!b.dynamic) {
        write_shadow();
        b.dirty = true;
        b.dirty_lo = std::min<std::size_t>(b.dirty_lo, offset);
        b.dirty_hi = std::max(b.dirty_hi, end);
        return;
    }
    // Dynamic: the bytes go straight into a GPU-visible copy, as a D3D9 driver would. Through
    // `shadow` they were copied twice per Unlock: ~540 MB/s of memcpy in a battle, 28% of the
    // DirectX thread (simpleperf 2026-12-02; WSE2 locks whole 2-6 MB buffers with DISCARD).
    if (!impl_->gpu_ready) {
        write_shadow();  // the first draw copies the whole buffer
        return;
    }
    if (b.cur >= 0) {
        Impl::BufferObj::DynInst& d = b.insts[static_cast<std::size_t>(b.cur)];
        if ((lock_flags & kLockNoOverwrite) != 0U || !impl_->dyn_busy(d)) {
            // NOOVERWRITE: the game promises queued draws do not read these bytes.
            impl_->dyn_write_bytes(b, d, offset, bytes);
            return;
        }
    }
    const bool keep_rest = (lock_flags & kLockDiscard) == 0U;  // a discarded buffer's other bytes are undefined
    if (keep_rest || b.cur < 0) impl_->dyn_sync_shadow(b);
    const int ni = impl_->dyn_acquire(b);
    if (ni < 0) {
        impl_->dyn_sync_shadow(b);
        write_shadow();
        b.cur = -1;  // the next draw copies the whole buffer
        return;
    }
    b.cur = ni;
    Impl::BufferObj::DynInst& fresh = b.insts[static_cast<std::size_t>(ni)];
    if (keep_rest) {
        write_shadow();
        impl_->dyn_write(b, fresh, 0U, b.shadow.size());
    } else {
        impl_->dyn_write_bytes(b, fresh, offset, bytes);
    }
}

void VulkanD3d9Backend::destroy_buffer(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    impl_->flush_pending_draw();
    const auto it = impl_->buffers.find(id);
    if (it == impl_->buffers.end()) return;
    if (impl_->gpu_ready && (it->second.vk_buf != VK_NULL_HANDLE || !it->second.insts.empty())) {
        impl_->retire_buffer_gpu(it->second);
    }
    impl_->buffers.erase(it);
    ++impl_->draw_cache_gen;
}

void VulkanD3d9Backend::create_texture(std::uint64_t id, int kind, std::uint32_t width, std::uint32_t height,
                                       std::uint32_t depth, std::uint32_t levels, std::uint32_t fmt,
                                       std::uint32_t usage) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    const auto old = impl_->textures.find(id);
    if (old != impl_->textures.end()) {
        if (impl_->gpu_ready) impl_->retire_texture_image_locked(old->second);
        impl_->textures.erase(old);
        ++impl_->draw_cache_gen;
    }
    Impl::TextureObj t{};
    t.kind = kind;
    t.width = std::max<std::uint32_t>(1U, width);
    t.height = std::max<std::uint32_t>(1U, height);
    t.depth = std::max<std::uint32_t>(1U, depth);
    t.levels = std::max<std::uint32_t>(1U, levels);
    t.d3d_fmt = fmt;
    t.usage = usage;
    auto& stored = impl_->textures.emplace(id, std::move(t)).first->second;
    if ((usage & 1U) != 0U && impl_->gpu_ready) (void)impl_->make_target_texture(stored);  // D3DUSAGE_RENDERTARGET
    auto& shadows = impl_->shadow_textures;
    shadows.erase(std::remove(shadows.begin(), shadows.end(), id), shadows.end());
    if ((usage & 2U) != 0U && impl_->gpu_ready && impl_->make_depth_texture(stored) &&  // D3DUSAGE_DEPTHSTENCIL
        fmt != 0x5A544E49U) {
        shadows.push_back(id);
    }
}

void VulkanD3d9Backend::upload_texture_level(std::uint64_t id, std::uint32_t face, std::uint32_t level,
                                             std::span<const std::uint8_t> bytes, std::uint32_t row_pitch) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    const Impl::TexTimer timer{*impl_};
    impl_->tex_bytes += bytes.size();
    if (!impl_->gpu_ready) return;
    const auto it = impl_->textures.find(id);
    if (it == impl_->textures.end()) return;
    Impl::TextureObj& t = it->second;
    if (level >= t.levels || t.render_target) return;
    const std::uint32_t layers = (t.kind == 1) ? 6U : 1U;
    if (face >= layers) return;

    const bool use_bc = impl_->config.prefer_bc_compression && impl_->report.texture_compression_bc &&
                        is_dxt_d3dfmt(t.d3d_fmt);
    if (is_dxt_d3dfmt(t.d3d_fmt) && !use_bc) {
        ++impl_->level_rgba8_fallbacks;
    }
    const VkFormat vk_fmt = use_bc ? dxt_d3dfmt_to_vk(t.d3d_fmt) : VK_FORMAT_R8G8B8A8_UNORM;
    if (t.img == VK_NULL_HANDLE) {
        if (!impl_->create_texture_image_gpu(t, vk_fmt, t.width, t.height, t.levels, t.kind)) return;
    }

    const std::uint32_t lw = std::max<std::uint32_t>(1U, t.width >> level);
    const std::uint32_t lh = std::max<std::uint32_t>(1U, t.height >> level);
    std::vector<std::uint8_t> conv;
    std::span<const std::uint8_t> payload = bytes;
    if (!t.is_bc) {
        convert_d3d9_level_to_rgba8(t.d3d_fmt, lw, lh, bytes, row_pitch, conv);
        payload = conv;
    }
    VkBuffer sbuf = VK_NULL_HANDLE;
    VkDeviceSize soff = 0;
    if (payload.empty() || !impl_->stage_bytes(payload, sbuf, soff)) return;
    // Recorded with this frame (no wait): before its draws unless one already sampled the texture.
    const VkCommandBuffer cmd = impl_->begin_upload_locked(t.last_used_frame == impl_->frame_index);
    if (cmd == VK_NULL_HANDLE) return;

    VkImageMemoryBarrier bar{};
    bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    bar.oldLayout = t.layout;
    bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.image = t.img;
    bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, t.levels, 0U, layers};
    bar.srcAccessMask = 0U;  // write-after-read: an execution dependency is enough
    bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    impl_->vk.cmd_pipeline_barrier(cmd,
                                   (t.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                                       ? impl_->shader_read_stages
                                       : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U, &bar);

    VkBufferImageCopy cpy{};
    cpy.bufferOffset = soff;
    cpy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, face, 1U};
    cpy.imageExtent = {lw, lh, 1U};
    impl_->vk.cmd_copy_buffer_to_image(cmd, sbuf, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &cpy);

    bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    impl_->vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, impl_->shader_read_stages,
                                   0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
    t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (level == 0U && t.levels > 1U) t.mips_dirty = true;
}

void VulkanD3d9Backend::upload_texture_dds(std::uint64_t id, std::span<const std::uint8_t> dds_bytes) {
    // Parsing and the ETC2 work (a cache read, or a transcode and its cache write) run outside the
    // API lock, from settings read under it: an on-demand texture arrives on the game's loading
    // thread while a frame is drawn, and a transcode under the lock held up every draw call.
    const auto t_start = std::chrono::steady_clock::now();
    bool prefer_bc = false, bc_supported = false, prefer_etc2 = false, etc2_supported = false, simulate_etc2 = false;
    bool rgba8_bc3 = false;
    std::uint32_t max_texture_size = 0U;
    unsigned etc2_threads = 0U;
    std::string cache_dir;
    {
        const std::lock_guard<std::mutex> lock(impl_->api_mutex);
        impl_->tex_bytes += dds_bytes.size();
        if (!impl_->initialized || dds_bytes.empty()) return;
        if (impl_->textures.find(id) == impl_->textures.end()) return;
        prefer_bc = impl_->config.prefer_bc_compression;
        bc_supported = impl_->report.texture_compression_bc;
        prefer_etc2 = impl_->config.prefer_etc2;
        etc2_supported = impl_->report.texture_compression_etc2;
        simulate_etc2 = impl_->config.simulate_etc2;
        rgba8_bc3 = impl_->config.rgba8_bc3;
        max_texture_size = impl_->config.max_texture_size;
        etc2_threads = impl_->config.etc2_threads;
        cache_dir = impl_->config.texture_cache_dir;
    }

    wse::asset::DdsImageView view;
    const auto byte_span = std::span<const std::byte>(reinterpret_cast<const std::byte*>(dds_bytes.data()), dds_bytes.size());
    std::string dds_err;
    if (!wse::asset::parse_dds(byte_span, view, &dds_err) || view.mip_count == 0U || view.face_count == 0U) {
        const std::lock_guard<std::mutex> lock(impl_->api_mutex);
        impl_->last_error = "parse_dds failed: " + dds_err;
        return;
    }

    const int kind = (view.is_cubemap && view.face_count >= 6U) ? 1 : 0;
    const std::uint32_t layers = (kind == 1) ? 6U : 1U;
    const VkFormat bc_fmt = dds_bc_to_vk(view.format);
    const bool use_bc = prefer_bc && bc_supported && bc_fmt != VK_FORMAT_UNDEFINED;
    // Test switch: BC3 decoded to RGBA8 (4x the memory of ETC2), so capped at 512 pixels.
    const bool bc3_as_rgba8 = rgba8_bc3 && !use_bc && view.format == wse::asset::DdsFormat::BC3_UNORM;
    if (bc3_as_rgba8 && (max_texture_size == 0U || max_texture_size > 512U)) max_texture_size = 512U;

    // Optional P10.7 mip cap when decoding to RGBA8 or transcoding to ETC2.
    std::uint32_t first_mip = use_bc ? 0U : wse::asset::first_mip_for_cap(view.width, view.height, view.mip_count, max_texture_size);
    std::uint32_t out_w = std::max<std::uint32_t>(1U, view.width >> first_mip);
    std::uint32_t out_h = std::max<std::uint32_t>(1U, view.height >> first_mip);
    std::uint32_t out_levels = view.mip_count - first_mip;

    // BC3/DXT5nm normal maps pack (0, G, 0/255, A); ETC2's shared RGB luminance modifier leaks
    // into R and trips shaders that test NormalTextureSampler(0.5, 0.5).r > 0.005 (e.g. Viking
    // Conquest parallax_ground). Keep them in lossless RGBA8 and skip any stale ETC2 cache file.
    const bool dxt5nm_as_rgba8 = !use_bc && !bc3_as_rgba8 && wse::asset::bc3_is_dxt5nm(view, first_mip);
    const bool want_etc2 =
        !use_bc && !bc3_as_rgba8 && !dxt5nm_as_rgba8 && ((prefer_etc2 && etc2_supported) || simulate_etc2);
    wse::asset::etc2::Image etc_img;
    bool from_cache = false;
    std::uint64_t transcode_ns = 0U, cache_written = 0U;
    std::uint32_t cache_read_failures = 0U, cache_write_failures = 0U;
    if (want_etc2) {
        namespace fs = std::filesystem;
        fs::path cache_path;
        if (!cache_dir.empty()) {
            cache_path = fs::path(cache_dir) / wse::asset::cache_key(dds_bytes, first_mip);
            std::error_code ec;
            if (fs::is_regular_file(cache_path, ec)) {
                std::vector<std::uint8_t> cached_bytes;
                std::ifstream in(cache_path, std::ios::binary);
                bool read_ok = false;
                if (in) {
                    in.seekg(0, std::ios::end);
                    const std::streamoff sz = in.tellg();
                    if (sz > 0) {
                        in.seekg(0, std::ios::beg);
                        cached_bytes.resize(static_cast<std::size_t>(sz));
                        read_ok = static_cast<bool>(in.read(reinterpret_cast<char*>(cached_bytes.data()), sz));
                    }
                }
                std::string cache_err;
                if (read_ok && wse::asset::decode(cached_bytes, etc_img, &cache_err) && etc_img.faces >= layers &&
                    etc_img.levels == out_levels &&
                    etc_img.data.size() == static_cast<std::size_t>(etc_img.faces) * etc_img.levels) {
                    from_cache = true;
                    // LRU age: refresh the time of a file used again, at most once a day (a
                    // metadata write for every texture of every load would cost more than it tells).
                    std::error_code touch_ec;
                    const auto now = fs::file_time_type::clock::now();
                    const auto mt = fs::last_write_time(cache_path, touch_ec);
                    if (!touch_ec && now - mt > std::chrono::hours(24)) fs::last_write_time(cache_path, now, touch_ec);
                } else {
                    ++cache_read_failures;
                    etc_img = {};
                    fs::remove(cache_path, ec);
                }
            }
        }
        if (!from_cache) {
            unsigned threads = etc2_threads;
            if (threads == 0U) {
                const unsigned hc = std::thread::hardware_concurrency();
                threads = (hc > 0U) ? std::min(4U, hc) : 1U;
            }
            std::string etc_err;
            const auto t0 = std::chrono::steady_clock::now();
            const bool transcode_ok = wse::asset::etc2::transcode_dds(view, first_mip, etc_img, &etc_err, threads);
            transcode_ns = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
            if (!transcode_ok || etc_img.faces < layers || etc_img.levels != out_levels ||
                etc_img.data.size() != static_cast<std::size_t>(etc_img.faces) * etc_img.levels) {
                etc_img = {};
            } else if (!cache_path.empty()) {
                const std::vector<std::uint8_t> encoded = wse::asset::encode(etc_img);
                bool write_ok = false;
                if (!encoded.empty()) {
                    std::error_code ec;
                    fs::create_directories(cache_path.parent_path(), ec);
                    // Two threads can write the same file now that this runs outside the lock.
                    const fs::path tmp_path = fs::path(cache_path.string() + "." +
                                                       std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id())) +
                                                       ".tmp");
                    {
                        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
                        if (out) {
                            out.write(reinterpret_cast<const char*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
                            out.flush();
                            write_ok = static_cast<bool>(out);
                        }
                    }
                    if (write_ok) {
                        fs::rename(tmp_path, cache_path, ec);
                        if (ec) {
                            write_ok = false;
                            fs::remove(tmp_path, ec);
                        }
                    } else {
                        fs::remove(tmp_path, ec);
                    }
                }
                if (write_ok) cache_written = encoded.size();
                else ++cache_write_failures;
            }
        }
    }

    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    const Impl::TexTimer timer{*impl_, t_start};
    impl_->etc2_transcode_ns += transcode_ns;
    impl_->etc2_cache_read_failures += cache_read_failures;
    impl_->etc2_cache_write_failures += cache_write_failures;
    if (cache_written != 0U && impl_->config.max_texture_cache_bytes > 0U) {
        // Count what this run adds; walk the directory (under the API lock) only when the cap is
        // actually passed, not every few writes.
        impl_->etc2_cache_bytes += cache_written;
        if (impl_->etc2_cache_bytes > impl_->config.max_texture_cache_bytes) {
            impl_->etc2_cache_bytes =
                wse::asset::prune_texture_cache_lru(impl_->config.texture_cache_dir, impl_->config.max_texture_cache_bytes)
                    .remaining_bytes;
        }
    }
    if (!impl_->initialized) return;
    const auto it = impl_->textures.find(id);
    if (it == impl_->textures.end()) return;  // released while it was prepared

    Impl::TextureObj& t = it->second;
    if (impl_->gpu_ready) impl_->retire_texture_image_locked(t);  // a new image replaces one queued frames may sample

    std::vector<std::uint8_t> packed;
    std::vector<VkBufferImageCopy> copies;
    std::vector<std::uint8_t> rgba_tmp;
    bool used_etc2 = false;

    if (want_etc2) {
        if (!etc_img.data.empty()) {
            const VkFormat etc2_vk_fmt = impl_->config.simulate_etc2
                                             ? VK_FORMAT_R8G8B8A8_UNORM
                                             : ((etc_img.format == wse::asset::etc2::Format::rgba8)
                                                    ? VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK
                                                    : VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK);
            std::uint32_t etc_mip_start = 0U;
            bool img_ok = true;
            if (impl_->gpu_ready) {
                img_ok = impl_->create_texture_image_gpu(t, etc2_vk_fmt, out_w, out_h, out_levels, kind);
                while (!img_ok && impl_->config.simulate_etc2 && first_mip + 1U < view.mip_count) {
                    ++first_mip;
                    ++etc_mip_start;
                    out_w = std::max<std::uint32_t>(1U, view.width >> first_mip);
                    out_h = std::max<std::uint32_t>(1U, view.height >> first_mip);
                    out_levels = view.mip_count - first_mip;
                    img_ok = impl_->create_texture_image_gpu(t, etc2_vk_fmt, out_w, out_h, out_levels, kind);
                }
            }
            if (img_ok) {
                if (first_mip > 0U && impl_->last_error.find("vkAllocateMemory") != std::string::npos) {
                    impl_->last_error.clear();
                }
                copies.reserve(static_cast<std::size_t>(layers) * out_levels);
                bool pack_ok = true;
                for (std::uint32_t face = 0; face < layers && pack_ok; ++face) {
                    for (std::uint32_t m = 0; m < out_levels; ++m) {
                        const std::uint32_t src_etc_mip = etc_mip_start + m;
                        const std::size_t eidx =
                            static_cast<std::size_t>(face) * etc_img.levels + src_etc_mip;
                        const wse::asset::etc2::Level& lvl = etc_img.data[eidx];
                        const std::size_t aligned_off =
                            static_cast<std::size_t>(align_up(packed.size(), 16U));
                        packed.resize(aligned_off, 0U);
                        if (impl_->config.simulate_etc2) {
                            rgba_tmp.clear();
                            if (!wse::asset::etc2::decode_to_rgba8(etc_img, face, src_etc_mip, rgba_tmp)) {
                                pack_ok = false;
                                break;
                            }
                            packed.insert(packed.end(), rgba_tmp.begin(), rgba_tmp.end());
                        } else {
                            packed.insert(packed.end(), lvl.blocks.begin(), lvl.blocks.end());
                        }
                        VkBufferImageCopy cpy{};
                        cpy.bufferOffset = aligned_off;
                        cpy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, face, 1U};
                        cpy.imageExtent = {std::max<std::uint32_t>(1U, lvl.width),
                                           std::max<std::uint32_t>(1U, lvl.height), 1U};
                        copies.push_back(cpy);
                    }
                }
                if (pack_ok && !copies.empty()) {
                    used_etc2 = true;
                    ++impl_->etc2_textures;
                    if (from_cache) ++impl_->etc2_cached;
                } else {
                    packed.clear();
                    copies.clear();
                }
            }
            etc_img = {};
        }
    }

    if (!used_etc2) {
        if (!impl_->gpu_ready) {
            if (!use_bc) ++impl_->rgba8_fallbacks;
            return;
        }
        const VkFormat vk_fmt = use_bc ? bc_fmt : VK_FORMAT_R8G8B8A8_UNORM;
        bool img_ok = impl_->create_texture_image_gpu(t, vk_fmt, out_w, out_h, out_levels, kind);
        // On RGBA8 fallback, gracefully drop top mip(s) if device memory runs tight instead of dropping the texture.
        while (!img_ok && !use_bc && first_mip + 1U < view.mip_count) {
            ++first_mip;
            out_w = std::max<std::uint32_t>(1U, view.width >> first_mip);
            out_h = std::max<std::uint32_t>(1U, view.height >> first_mip);
            out_levels = view.mip_count - first_mip;
            img_ok = impl_->create_texture_image_gpu(t, vk_fmt, out_w, out_h, out_levels, kind);
        }
        if (!img_ok) return;
        if (first_mip > 0U && impl_->last_error.find("vkAllocateMemory") != std::string::npos) {
            impl_->last_error.clear();
        }
        if (!use_bc) ++impl_->rgba8_fallbacks;

        // Pack all faces and mip levels into one staging upload.
        copies.reserve(static_cast<std::size_t>(layers) * out_levels);
        for (std::uint32_t face = 0; face < layers; ++face) {
            for (std::uint32_t m = 0; m < out_levels; ++m) {
                const std::uint32_t src_mip = first_mip + m;
                const std::size_t sidx = static_cast<std::size_t>(face) * view.mip_count + src_mip;
                if (sidx >= view.slices.size()) continue;
                const wse::asset::DdsMipSlice& sl = view.slices[sidx];
                const std::size_t aligned_off = static_cast<std::size_t>(align_up(packed.size(), 16U));
                packed.resize(aligned_off, 0U);
                if (use_bc) {
                    const auto* src_p = reinterpret_cast<const std::uint8_t*>(sl.data.data());
                    packed.insert(packed.end(), src_p, src_p + sl.data.size());
                } else {
                    rgba_tmp.clear();
                    if (!wse::asset::decode_dds_mip_rgba8(view, src_mip, face, rgba_tmp, &dds_err)) continue;
                    packed.insert(packed.end(), rgba_tmp.begin(), rgba_tmp.end());
                }
                VkBufferImageCopy cpy{};
                cpy.bufferOffset = aligned_off;
                cpy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, face, 1U};
                cpy.imageExtent = {std::max<std::uint32_t>(1U, sl.width), std::max<std::uint32_t>(1U, sl.height), 1U};
                copies.push_back(cpy);
            }
        }
    }
    if (!impl_->gpu_ready) return;
    VkBuffer sbuf = VK_NULL_HANDLE;
    VkDeviceSize soff = 0;
    if (copies.empty() || !impl_->stage_bytes(packed, sbuf, soff)) return;
    for (VkBufferImageCopy& c : copies) c.bufferOffset += soff;
    // A new image: no draw of this frame can have sampled it, so it goes before the draws.
    const VkCommandBuffer cmd = impl_->begin_upload_locked(false);
    if (cmd == VK_NULL_HANDLE) return;

    VkImageMemoryBarrier bar{};
    bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    bar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.image = t.img;
    bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, out_levels, 0U, layers};
    bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    impl_->vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
    impl_->vk.cmd_copy_buffer_to_image(cmd, sbuf, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       static_cast<std::uint32_t>(copies.size()), copies.data());
    bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    impl_->vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, impl_->shader_read_stages,
                                   0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
    t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

void VulkanD3d9Backend::generate_mipmaps(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    if (!impl_->gpu_ready) return;
    const auto it = impl_->textures.find(id);
    if (it == impl_->textures.end()) return;
    Impl::TextureObj& t = it->second;
    if (t.img == VK_NULL_HANDLE || t.levels <= 1U || !t.can_blit_mips) return;
    bool active_is_this = false;
    if (impl_->active_rt != 0U) {
        if (const auto sit = impl_->surfaces.find(impl_->active_rt);
            sit != impl_->surfaces.end() && sit->second.parent_tex == id) {
            active_is_this = true;
        }
    }
    if (!t.mips_dirty && !active_is_this) return;
    // Flush queued draws and any pending clear on the active render target first (a clear alone
    // may have written mip 0 of `t`, which marks `t.mips_dirty`).
    impl_->flush_pending_draw();
    if ((!impl_->render_pass_active || impl_->tiles_parked) &&
        (impl_->pending_clear_color || impl_->pending_clear_depth)) {
        (void)impl_->ensure_render_pass_active();
    }
    impl_->end_render_pass_locked();
    if (!t.mips_dirty) return;
    impl_->generate_mipmaps_locked(t);
}

void VulkanD3d9Backend::destroy_texture(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    impl_->flush_pending_draw();
    const auto it = impl_->textures.find(id);
    if (it == impl_->textures.end()) return;
    // Waits for queued frames and clears the sampler sets that name its view.
    if (impl_->gpu_ready) impl_->retire_texture_image_locked(it->second);
    impl_->textures.erase(it);
    auto& shadows = impl_->shadow_textures;
    shadows.erase(std::remove(shadows.begin(), shadows.end(), id), shadows.end());
    ++impl_->draw_cache_gen;
}

// WSE2 renders its sky into cube faces and reads them back (GetRenderTargetData) to light the
// scene and fill its reflection cube; without the texels it logged "SKY CUBE probe ... too dark
// to read" and metal (helmets) reflected black.
bool VulkanD3d9Backend::read_buffer(std::uint64_t id, std::vector<std::uint8_t>& out) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    const auto it = impl_->buffers.find(id);
    if (it == impl_->buffers.end() || it->second.dynamic) return false;
    Impl::BufferObj& b = it->second;
    if (!b.shadow_dropped) {  // every byte is still here (not uploaded yet, or kept)
        out.assign(b.shadow.begin(), b.shadow.end());
        out.resize(b.size, 0U);
        return true;
    }
    if (!impl_->gpu_ready || b.vk_buf == VK_NULL_HANDLE || b.size == 0U) return false;
    const VkDeviceSize bytes = std::min<VkDeviceSize>(b.size, b.vk_size);
    if (!impl_->ensure_readback(bytes, &impl_->last_error)) return false;
    impl_->flush_pending_draw();
    const VkCommandBuffer cmd = impl_->begin_upload_locked(true);  // after the copies that filled it
    if (cmd == VK_NULL_HANDLE) return false;
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    impl_->vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &mb,
                                   0U, nullptr, 0U, nullptr);
    const VkBufferCopy cpy{0U, 0U, bytes};
    impl_->vk.cmd_copy_buffer(cmd, b.vk_buf, impl_->readback_buf, 1U, &cpy);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    impl_->vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0U, 1U, &mb, 0U,
                                   nullptr, 0U, nullptr);
    if (!impl_->submit_frame_locked(VK_NULL_HANDLE, 0U, VK_NULL_HANDLE, true)) return false;
    impl_->alloc.invalidate(impl_->readback_mem, 0U, bytes);
    const auto* src = static_cast<const std::uint8_t*>(impl_->readback_mem.mapped);
    if (src == nullptr) return false;
    out.assign(src, src + static_cast<std::size_t>(bytes));
    out.resize(b.size, 0U);
    // A big readback buffer is freed at once (the submit above waited): a refilled 12 MB vertex
    // pool kept 12 MB of host memory for the rest of the game.
    constexpr VkDeviceSize kKeepReadbackBytes = 4U << 20U;
    if (impl_->readback_cap > kKeepReadbackBytes) {
        impl_->vk.destroy_buffer(impl_->h.device, impl_->readback_buf, nullptr);
        impl_->readback_buf = VK_NULL_HANDLE;
        impl_->alloc.free(impl_->readback_mem);
        impl_->readback_cap = 0;
    }
    return true;
}

bool VulkanD3d9Backend::read_surface(std::uint64_t id, std::vector<std::uint8_t>& texels, std::uint32_t& width,
                                     std::uint32_t& height) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    if (!impl_->gpu_ready) return false;
    if (id == 0U) impl_->land_held_clear();
    const auto sit = impl_->surfaces.find(id);
    if (sit == impl_->surfaces.end() || sit->second.depth) return false;
    Impl::SurfaceObj& s = sit->second;
    if (s.samples > 1U) return false;  // a multisampled target is read through its resolve
    VkImage img = VK_NULL_HANDLE;
    VkImageLayout* layout = nullptr;
    VkFormat fmt = VK_FORMAT_UNDEFINED;
    std::uint32_t layer = 0U, level = 0U;
    if (s.img != VK_NULL_HANDLE) {
        img = s.img;
        layout = &s.layout;
        fmt = s.vk_fmt;
    } else {
        const auto tit = impl_->textures.find(s.parent_tex);
        if (tit == impl_->textures.end() || tit->second.img == VK_NULL_HANDLE) return false;
        img = tit->second.img;
        layout = &tit->second.layout;
        fmt = tit->second.vk_fmt;
        layer = s.face;
        level = s.level;
    }
    if (*layout == VK_IMAGE_LAYOUT_UNDEFINED) return false;  // never drawn into
    std::uint32_t texel = 0U;
    bool swap_rb = false;
    switch (fmt) {
        case VK_FORMAT_B8G8R8A8_UNORM: texel = 4U; break;
        case VK_FORMAT_R8G8B8A8_UNORM: texel = 4U; swap_rb = true; break;
        case VK_FORMAT_R16G16B16A16_SFLOAT: texel = 8U; break;
        default: return false;
    }
    const std::uint32_t w = std::max<std::uint32_t>(1U, s.width), hgt = std::max<std::uint32_t>(1U, s.height);
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(w) * hgt * texel;
    if (!impl_->ensure_readback(bytes, &impl_->last_error)) return false;
    impl_->flush_pending_draw();
    const VkCommandBuffer cmd = impl_->begin_upload_locked(true);  // outside the render pass, in order
    if (cmd == VK_NULL_HANDLE) return false;
    VkImageMemoryBarrier bar{};
    bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    bar.oldLayout = *layout;
    bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.image = img;
    bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1U, layer, 1U};
    bar.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    bar.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    impl_->vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U,
                                   nullptr, 0U, nullptr, 1U, &bar);
    VkBufferImageCopy cpy{};
    cpy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1U};
    cpy.imageExtent = {w, hgt, 1U};
    impl_->vk.cmd_copy_image_to_buffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, impl_->readback_buf, 1U, &cpy);
    bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    bar.newLayout = *layout;
    bar.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    bar.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    impl_->vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0U, 0U,
                                   nullptr, 0U, nullptr, 1U, &bar);
    VkMemoryBarrier hb{};
    hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    impl_->vk.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0U, 1U, &hb, 0U,
                                   nullptr, 0U, nullptr);
    if (!impl_->submit_frame_locked(VK_NULL_HANDLE, 0U, VK_NULL_HANDLE, true)) return false;
    impl_->alloc.invalidate(impl_->readback_mem, 0U, bytes);
    const auto* src = static_cast<const std::uint8_t*>(impl_->readback_mem.mapped);
    if (src == nullptr) return false;
    texels.assign(src, src + static_cast<std::size_t>(bytes));
    if (swap_rb) {
        for (std::size_t i = 0; i + 3U < texels.size(); i += 4U) std::swap(texels[i], texels[i + 2U]);
    }
    width = w;
    height = hgt;
    return true;
}

bool VulkanD3d9Backend::supports_multisample(std::uint32_t fmt, std::uint32_t samples) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    if (!impl_->gpu_ready || impl_->vk.cmd_resolve_image == nullptr ||
        (samples != 2U && samples != 4U && samples != 8U && samples != 16U)) {
        return false;
    }
    bool depth = false;
    const VkFormat vf = impl_->target_format(fmt, depth);
    const VkPhysicalDeviceLimits& lim = impl_->phys_props.limits;
    if (depth) return (lim.framebufferDepthSampleCounts & lim.framebufferStencilSampleCounts & samples) != 0U;
    if ((lim.framebufferColorSampleCounts & samples) == 0U) return false;
    VkFormatProperties fp{};
    impl_->vk.get_phys_format_props(impl_->h.physical_device, vf, &fp);
    return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0U;
}

void VulkanD3d9Backend::stretch_rect(std::uint64_t src, const D3d9Rect* src_rect, std::uint64_t dst,
                                     const D3d9Rect* dst_rect) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    impl_->stretch_rect_locked(src, src_rect, dst, dst_rect);
}

void VulkanD3d9Backend::create_surface(std::uint64_t id, std::uint32_t width, std::uint32_t height,
                                       std::uint32_t fmt, std::uint32_t usage,
                                       std::uint64_t parent_tex, std::uint32_t face, std::uint32_t level,
                                       std::uint32_t samples) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    if (const auto old = impl_->surfaces.find(id); old != impl_->surfaces.end()) {
        if (impl_->gpu_ready && (old->second.view != VK_NULL_HANDLE || old->second.img != VK_NULL_HANDLE)) {
            impl_->flush_pending_draw();
            impl_->retire_surface_gpu(old->second, impl_->active_rt == id || impl_->active_ds == id);
        }
        impl_->surfaces.erase(old);
    }
    Impl::SurfaceObj s{};
    s.parent_tex = parent_tex;
    s.face = face;
    s.level = level;
    s.width = std::max<std::uint32_t>(1U, width);
    s.height = std::max<std::uint32_t>(1U, height);
    s.d3d_fmt = fmt;
    s.usage = usage;
    s.samples = parent_tex == 0U && samples > 1U ? samples : 1U;
    bool depth_fmt = false;
    s.vk_fmt = impl_->target_format(fmt, depth_fmt);
    s.depth = depth_fmt || (usage & 2U) != 0U;
    if (s.depth && !depth_fmt) s.vk_fmt = impl_->default_depth_fmt;
    // Standalone render targets and depth-stencil surfaces get their own image; a texture level
    // uses its texture's (its attachment view is made on first use); offscreen plain surfaces none.
    if (parent_tex == 0U && (usage & 3U) != 0U && impl_->gpu_ready) (void)impl_->create_surface_image(s);
    impl_->surfaces.emplace(id, std::move(s));
}

void VulkanD3d9Backend::destroy_surface(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    impl_->flush_pending_draw();
    if (impl_->gpu_ready && impl_->bb_clear_held() && impl_->held_bb_clear.ds == id) impl_->land_held_clear();
    const auto it = impl_->surfaces.find(id);
    if (it == impl_->surfaces.end()) return;
    if (impl_->gpu_ready && (it->second.view != VK_NULL_HANDLE || it->second.img != VK_NULL_HANDLE)) {
        impl_->retire_surface_gpu(it->second, impl_->active_rt == id || impl_->active_ds == id);
    }
    if (impl_->active_rt == id) impl_->active_rt = 0U;
    if (impl_->active_ds == id) impl_->active_ds = 0U;
    impl_->surfaces.erase(it);
}

void VulkanD3d9Backend::create_vertex_decl(std::uint64_t id, std::span<const D3d9VertexElement> elems) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    Impl::VertexDeclObj d;
    d.elems.assign(elems.begin(), elems.end());
    std::uint64_t h = 14695981039346656037ULL;
    for (const D3d9VertexElement& e : d.elems) {
        const std::uint64_t packed = static_cast<std::uint64_t>(e.stream) |
                                     (static_cast<std::uint64_t>(e.offset) << 16) |
                                     (static_cast<std::uint64_t>(e.type) << 32) |
                                     (static_cast<std::uint64_t>(e.usage) << 40) |
                                     (static_cast<std::uint64_t>(e.usage_index) << 48);
        hash_mix(h, packed);
    }
    d.hash = h;
    impl_->decls[id] = std::move(d);
    ++impl_->draw_cache_gen;
}

void VulkanD3d9Backend::destroy_vertex_decl(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    impl_->decls.erase(id);
    ++impl_->draw_cache_gen;
}

void VulkanD3d9Backend::create_shader(std::uint64_t id, bool is_pixel, std::span<const std::uint8_t> bytecode) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    if (bytecode.empty()) return;
    const std::uint64_t sh_hash = fnv1a_bytes(bytecode) ^ (is_pixel ? 0x9E3779B97F4A7C15ULL : 0ULL);
    impl_->shader_id_to_hash[id] = sh_hash;
    ++impl_->draw_cache_gen;
    if (impl_->shader_by_hash.find(sh_hash) != impl_->shader_by_hash.end()) return;

    Impl::CompiledShader cs{};
    cs.bytecode.assign(bytecode.begin(), bytecode.end());
    cs.is_pixel = is_pixel;
    if (impl_->config.eager_shader_compile || !impl_->gpu_ready) {
        (void)impl_->compile_shader_if_needed(cs);
    }
    impl_->shader_by_hash.emplace(sh_hash, std::move(cs));
}

void VulkanD3d9Backend::destroy_shader(std::uint64_t id) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    impl_->shader_id_to_hash.erase(id);
    ++impl_->draw_cache_gen;
}

void VulkanD3d9Backend::clear(const D3d9DrawState& state, std::uint32_t flags, std::uint32_t argb,
                              float z, std::uint32_t stencil, std::span<const D3d9Rect> rects) {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    if (!impl_->gpu_ready || flags == 0U) return;
    impl_->flush_pending_draw();
    impl_->select_targets(state);
    // The size of what this clear hits (the active render target).
    Impl::Target ct{};
    if (!impl_->color_target(impl_->active_rt, ct)) (void)impl_->color_target(0U, ct);
    Impl::Target dt{};
    const bool has_depth = impl_->depth_target(impl_->active_ds, dt) && dt.width >= ct.width &&
                           dt.height >= ct.height && dt.samples == ct.samples;
    const std::uint32_t tw = ct.width, th = ct.height;
    const float r = static_cast<float>((argb >> 16) & 0xFFU) / 255.0F;
    const float g = static_cast<float>((argb >> 8) & 0xFFU) / 255.0F;
    const float b = static_cast<float>(argb & 0xFFU) / 255.0F;
    const float a = static_cast<float>((argb >> 24) & 0xFFU) / 255.0F;
    const bool clr_c = (flags & 1U) != 0U;
    if (clr_c && impl_->active_rt != 0U && ct.fmt == VK_FORMAT_R8_UNORM && (r != g || r != b || r != a)) {
        impl_->promote_r8_target_to_rgba8(impl_->active_rt);
        (void)impl_->color_target(impl_->active_rt, ct);
    }
    const bool clr_d = (flags & 2U) != 0U && has_depth;
    const bool clr_s = (flags & 4U) != 0U && has_depth && has_stencil_aspect(dt.fmt);

    const std::uint32_t vpw = state.viewport.width != 0U ? state.viewport.width : tw;
    const std::uint32_t vph = state.viewport.height != 0U ? state.viewport.height : th;
    const bool full_area = rects.empty() && state.rs[174] == 0U &&
                           state.viewport.x == 0U && state.viewport.y == 0U &&
                           vpw == tw && vph == th;

    if ((impl_->perf_mode & 1024U) != 0U && impl_->tile_texture(impl_->active_rt) != nullptr) return;
    if ((!impl_->render_pass_active || impl_->tiles_parked) && full_area &&
        (impl_->active_rt != 0U || !impl_->frame_touched_rt)) {
        if (clr_c) {
            impl_->clear_color_val = {r, g, b, a};
            impl_->pending_clear_color = true;
            if (impl_->active_rt != 0U && ct.fmt == VK_FORMAT_R8_UNORM) {
                impl_->mark_r8_target_drawn(impl_->active_rt, r != 0.0F);
            }
        }
        if (clr_d || clr_s) {
            const bool held_same_ds = impl_->held_bb_clear.depth && impl_->held_bb_clear.ds == impl_->active_ds;
            if (held_same_ds && tw == dt.width && th == dt.height) {
                // Full-depth clear supersedes the held backbuffer depth clear while keeping color held.
                impl_->held_bb_clear.depth = false;
                impl_->clear_depth_val = z;
                impl_->clear_stencil_val = stencil;
                impl_->pending_clear_depth = true;
            } else if (held_same_ds && z == impl_->held_bb_clear.depth_val &&
                       (!clr_s || stencil == impl_->held_bb_clear.stencil_val)) {
                // Sub-rect clear to the exact depth already pending across the full depth surface.
            } else {
                if (held_same_ds) impl_->land_held_clear();
                impl_->clear_depth_val = z;
                impl_->clear_stencil_val = stencil;
                impl_->pending_clear_depth = true;
            }
        }
        return;
    }

    if (impl_->render_pass_active && impl_->rp_depth_fmt == VK_FORMAT_UNDEFINED && (clr_d || clr_s)) {
        impl_->end_render_pass_locked();
    }
    if (!impl_->ensure_render_pass_active(clr_d || clr_s)) return;
    if (impl_->pre_active && (clr_d || clr_s)) {  // the pre-pass runs before the pass's draws: a new pass
        impl_->end_render_pass_locked();
        if (!impl_->ensure_render_pass_active()) return;
    }
    std::array<VkClearAttachment, 2> atts{};
    std::uint32_t att_cnt = 0;
    if (clr_c) {
        atts[att_cnt].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        atts[att_cnt].colorAttachment = 0U;
        atts[att_cnt].clearValue.color.float32[0] = r;
        atts[att_cnt].clearValue.color.float32[1] = g;
        atts[att_cnt].clearValue.color.float32[2] = b;
        atts[att_cnt].clearValue.color.float32[3] = a;
        ++att_cnt;
        if (impl_->active_rt != 0U && ct.fmt == VK_FORMAT_R8_UNORM) {
            impl_->mark_r8_target_drawn(impl_->active_rt, true);
        }
    }
    if (clr_d || clr_s) {
        atts[att_cnt].aspectMask = (clr_d ? VK_IMAGE_ASPECT_DEPTH_BIT : 0U) |
                                   (clr_s ? VK_IMAGE_ASPECT_STENCIL_BIT : 0U);
        atts[att_cnt].clearValue.depthStencil = {z, stencil};
        ++att_cnt;
    }
    if (att_cnt == 0U) return;

    std::vector<VkClearRect> vk_rects;
    if (rects.empty()) {
        VkClearRect cr{};
        cr.rect = {{static_cast<std::int32_t>(state.viewport.x), static_cast<std::int32_t>(state.viewport.y)},
                   {std::min(vpw, tw - std::min(state.viewport.x, tw)),
                    std::min(vph, th - std::min(state.viewport.y, th))}};
        cr.baseArrayLayer = 0U;
        cr.layerCount = 1U;
        if (cr.rect.extent.width > 0U && cr.rect.extent.height > 0U) vk_rects.push_back(cr);
    } else {
        for (const D3d9Rect& rc : rects) {
            const std::int32_t l = std::clamp<std::int32_t>(rc.left, 0, static_cast<std::int32_t>(tw));
            const std::int32_t t = std::clamp<std::int32_t>(rc.top, 0, static_cast<std::int32_t>(th));
            const std::int32_t ri = std::clamp<std::int32_t>(rc.right, l, static_cast<std::int32_t>(tw));
            const std::int32_t bt = std::clamp<std::int32_t>(rc.bottom, t, static_cast<std::int32_t>(th));
            if (ri > l && bt > t) {
                vk_rects.push_back({{{l, t}, {static_cast<std::uint32_t>(ri - l), static_cast<std::uint32_t>(bt - t)}}, 0U, 1U});
            }
        }
    }
    for (VkClearRect& cr : vk_rects) {
        cr.rect.offset.x += impl_->rp_x;
        cr.rect.offset.y += impl_->rp_y;
    }
    if (!vk_rects.empty()) {
        const auto nr = static_cast<std::uint32_t>(vk_rects.size());
        if (impl_->pre_active && (clr_d || clr_s)) {  // depth in the pre-pass (it runs first), colour in the main
            if (clr_c) impl_->vk.cmd_clear_attachments(impl_->frame_cmd, 1U, &atts[0], nr, vk_rects.data());
            impl_->vk.cmd_clear_attachments(impl_->pre_cmd, 1U, &atts[att_cnt - 1U], nr, vk_rects.data());
        } else {
            impl_->vk.cmd_clear_attachments(impl_->frame_cmd, att_cnt, atts.data(), nr, vk_rects.data());
        }
    }
}

void VulkanD3d9Backend::draw_indexed(const D3d9DrawState& state, std::uint32_t prim_type,
                                     std::int32_t base_vertex, std::uint32_t min_v, std::uint32_t num_v,
                                     std::uint32_t start_index, std::uint32_t prim_count) {
    (void)min_v;
    (void)num_v;
    const Impl::DrawTimer draw_timer{impl_->draw_ticks};
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    const std::uint32_t index_count = vertex_count_for_prims(prim_type, prim_count);
    if (!impl_->gpu_ready || index_count == 0U || state.indices == 0U) return;

    VkBuffer ib = VK_NULL_HANDLE;
    VkDeviceSize ib_off = 0;
    bool is_u32 = false;
    if (!impl_->resolve_buffer_for_draw(state.indices, ib, ib_off, is_u32, &impl_->last_ib_buf)) return;

    std::uint32_t inst_count = 1U;
    VkPipeline pip = VK_NULL_HANDLE;
    VkDescriptorSet smp = VK_NULL_HANDLE;
    VkDeviceSize vs_off = 0U, ps_off = 0U;
    std::uint64_t vb_hash = 0U;
    if (!impl_->prepare_draw(state, prim_type, inst_count, &pip, &smp, &vs_off, &ps_off, &vb_hash)) return;
    const VkIndexType ib_type = is_u32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    if (impl_->pre_pip != VK_NULL_HANDLE) {
        impl_->pre_draw_indexed(ib, ib_off, ib_type, index_count, inst_count, start_index, base_vertex);
    }
    const bool skinned = impl_->last_shaders.vs != nullptr && impl_->last_shaders.vs->info.uses_rel_c;

    auto& pd = impl_->pending_draw;
    if (prim_type == 4U && inst_count == 1U && !impl_->config.draw_census) {  // the census counts each draw
        if (pd.active && pd.pipeline == pip && pd.sampler_set == smp && pd.vs_off == vs_off &&
            pd.ps_off == ps_off && pd.ib == ib && pd.ib_off == ib_off && pd.ib_type == ib_type &&
            pd.vb_hash == vb_hash && pd.base_vertex == base_vertex &&
            static_cast<std::uint64_t>(start_index) == static_cast<std::uint64_t>(pd.first_index) + pd.index_count &&
            static_cast<std::uint64_t>(pd.index_count) + index_count <= UINT32_MAX) {
            pd.index_count += index_count;
            ++impl_->draw_stats.merged_draws;
            return;
        }
        impl_->flush_pending_draw();
        pd = Impl::PendingDraw{true, pip, smp, vs_off, ps_off, ib, ib_off, ib_type, vb_hash, base_vertex,
                               start_index, index_count, skinned};
        return;
    }

    impl_->flush_pending_draw();
    if (impl_->bound_ib != ib || impl_->bound_ib_off != ib_off || impl_->bound_ib_type != ib_type) {
        impl_->vk.cmd_bind_index_buffer(impl_->frame_cmd, ib, ib_off, ib_type);
        impl_->bound_ib = ib;
        impl_->bound_ib_off = ib_off;
        impl_->bound_ib_type = ib_type;
    } else {
        ++impl_->draw_stats.state_binds_skipped;
    }
    const std::uint64_t tris = triangle_count_for_prims(prim_type, prim_count, inst_count);
    impl_->census_begin();
    impl_->vk.cmd_draw_indexed(impl_->frame_cmd, index_count, inst_count, start_index, base_vertex, 0U);
    impl_->census_end(tris);
    ++impl_->draw_stats.draws;
    impl_->draw_stats.triangles += tris;
    if (skinned) {
        ++impl_->draw_stats.skinned_draws;
        impl_->draw_stats.skinned_triangles += tris;
    }
}

void VulkanD3d9Backend::draw_primitive(const D3d9DrawState& state, std::uint32_t prim_type,
                                       std::uint32_t start_vertex, std::uint32_t prim_count) {
    const Impl::DrawTimer draw_timer{impl_->draw_ticks};
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    const std::uint32_t vert_count = vertex_count_for_prims(prim_type, prim_count);
    if (!impl_->gpu_ready || vert_count == 0U) return;
    impl_->flush_pending_draw();
    std::uint32_t inst_count = 1U;
    if (!impl_->prepare_draw(state, prim_type, inst_count)) return;
    impl_->flush_pending_draw();
    if (impl_->pre_pip != VK_NULL_HANDLE) {
        impl_->vk.cmd_draw(impl_->pre_cmd, vert_count, inst_count, start_vertex, 0U);
        ++impl_->pre_draw_count;
    }
    const std::uint64_t tris = triangle_count_for_prims(prim_type, prim_count, inst_count);
    impl_->census_begin();
    impl_->vk.cmd_draw(impl_->frame_cmd, vert_count, inst_count, start_vertex, 0U);
    impl_->census_end(tris);
    ++impl_->draw_stats.draws;
    impl_->draw_stats.triangles += tris;
    if (impl_->last_shaders.vs != nullptr && impl_->last_shaders.vs->info.uses_rel_c) {
        ++impl_->draw_stats.skinned_draws;
        impl_->draw_stats.skinned_triangles += tris;
    }
}

bool VulkanD3d9Backend::present(std::vector<std::uint8_t>* out_rgba8,
                                std::uint32_t* out_width, std::uint32_t* out_height) {
    const auto present_enter = std::chrono::steady_clock::now();
    const double tcpu_enter = thread_cpu_ms_now();
    std::uint64_t cb_frame = 0;
    double cb_inst_fps = 0.0;
    double cb_avg_fps = 0.0;
    std::string cb_path;
    bool fire_cb = false;
    bool ok = true;
    double fence_ms = 0.0;  // waiting for the previous frame in advance_frame_slot()

    {
        const std::lock_guard<std::mutex> lock(impl_->api_mutex);
        if (out_width != nullptr) *out_width = impl_->bb_width;
        if (out_height != nullptr) *out_height = impl_->bb_height;
        if (!impl_->gpu_ready) {
            if (out_rgba8 != nullptr) {
                out_rgba8->assign(static_cast<std::size_t>(impl_->bb_width) * impl_->bb_height * 4U, 0U);
            }
            ok = impl_->initialized;
        } else {
#ifdef __ANDROID__
            const bool has_android_window =
                (impl_->active_window != nullptr && impl_->android_path != Impl::AndroidPresentPath::none);
#else
            const bool has_android_window = false;
#endif
            const bool need_present_img = (out_rgba8 != nullptr) || has_android_window;
            impl_->land_held_clear();  // a frame that cleared the backbuffer and never drew to it
            // Ensure a clear-only or first-frame present executes its render pass before readback/present.
            if (!impl_->frame_touched_rt &&
                (impl_->pending_clear_color || impl_->pending_clear_depth ||
                 (need_present_img && impl_->bb_layout == VK_IMAGE_LAYOUT_UNDEFINED) ||
                 out_rgba8 != nullptr)) {
                (void)impl_->ensure_render_pass_active();
            }

            bool handled_present = false;
#ifdef __ANDROID__
            if (has_android_window) {
                ok = impl_->present_to_android_locked(out_rgba8);
                handled_present = true;
            }
#endif
            if (!handled_present && impl_->frame_recording) {
                impl_->flush_pending_draw();
                impl_->end_render_pass_locked();
                VkImage src_img = impl_->bb_img;
                VkImageLayout src_layout = impl_->bb_layout;
                impl_->run_postfx_passes_locked(src_img, src_layout);
                const VkDeviceSize rb_bytes = static_cast<VkDeviceSize>(impl_->bb_width) * impl_->bb_height * 4U;
                const bool do_rb = (out_rgba8 != nullptr) && impl_->ensure_readback(rb_bytes, &impl_->last_error);
                if (do_rb) {
                    VkImageMemoryBarrier bar{};
                    bar.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    bar.oldLayout = src_layout;
                    bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                    bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    bar.image = src_img;
                    bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 1U, 0U, 1U};
                    bar.srcAccessMask = (src_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
                                            ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                            : 0U;
                    bar.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                    impl_->vk.cmd_pipeline_barrier(impl_->frame_cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, nullptr, 0U, nullptr, 1U, &bar);
                    VkBufferImageCopy cpy{};
                    cpy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0U, 0U, 1U};
                    cpy.imageExtent = {impl_->bb_width, impl_->bb_height, 1U};
                    impl_->vk.cmd_copy_image_to_buffer(impl_->frame_cmd, src_img,
                                                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, impl_->readback_buf, 1U, &cpy);
                    bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                    bar.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    bar.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                    bar.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                    impl_->vk.cmd_pipeline_barrier(impl_->frame_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0U, 0U, nullptr, 0U, nullptr,
                                                   1U, &bar);
                    if (src_img == impl_->bb_img) impl_->bb_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                }
                // No wait unless the caller wants the pixels: the next frame records meanwhile.
                if (!impl_->submit_frame_locked(VK_NULL_HANDLE, 0U, VK_NULL_HANDLE, do_rb)) {
                    ok = false;
                } else if (do_rb) {
                    impl_->alloc.invalidate(impl_->readback_mem, 0U, rb_bytes);
                    out_rgba8->resize(static_cast<std::size_t>(rb_bytes));
                    std::memcpy(out_rgba8->data(), impl_->readback_mem.mapped, static_cast<std::size_t>(rb_bytes));
                }
            }
            if (!handled_present && !impl_->frame_recording && impl_->up_recording) {
                (void)impl_->submit_frame_locked(VK_NULL_HANDLE, 0U, VK_NULL_HANDLE, false);
            }

            impl_->frame_touched_rt = false;
            impl_->pending_clear_color = false;
            impl_->pending_clear_depth = false;
            impl_->held_bb_clear = {};
            impl_->reset_bound_state();
            ++impl_->frame_index;
            // Take the next frame slot; waits only for the frame before this one.
            const auto fence_t0 = std::chrono::steady_clock::now();
            impl_->advance_frame_slot();
            fence_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - fence_t0).count();
#ifdef __ANDROID__
            impl_->show_finished_ahb_locked();
            impl_->show_finished_cpu_locked();
#endif
        }

        if (ok) {
            const auto now = std::chrono::steady_clock::now();
            double wall_ms = 0.0;
            if (impl_->has_last_present_tp) {
                wall_ms = std::chrono::duration<double, std::milli>(now - impl_->last_present_tp).count();
                impl_->reported_frame_ms = wall_ms;
            }
            if (impl_->has_last_present_end) {
                // CPU work, not the frame interval: a capped or vsynced frame waits inside
                // present(), and that wait must not count (ADPF tunes clocks from this number).
                impl_->reported_cpu_ms =
                    std::max(0.0, std::chrono::duration<double, std::milli>(present_enter - impl_->last_present_end_tp)
                                      .count());
                if (tcpu_enter >= 0.0 && impl_->last_present_end_tcpu_ms >= 0.0) {
                    impl_->reported_thread_cpu_ms = std::max(0.0, tcpu_enter - impl_->last_present_end_tcpu_ms);
                }
            }
            if (impl_->last_gpu_frame_ms >= 0.0) {
                impl_->reported_gpu_ms = impl_->last_gpu_frame_ms;
                impl_->last_gpu_frame_ms = -1.0;
            }
            impl_->last_present_tp = now;
            impl_->has_last_present_tp = true;
            ++impl_->presented_frames;
            ++impl_->fps_win_frames;
            const double cur_present_ms = std::chrono::duration<double, std::milli>(now - present_enter).count();
            impl_->last_frame_present_ms = cur_present_ms;
            impl_->last_frame_fence_ms = fence_ms;
            impl_->win_present_ms_sum += cur_present_ms;
            impl_->win_fence_ms_sum += fence_ms;
            if (!impl_->fps_started) {
                impl_->fps_started = true;
                impl_->fps_first_tp = now;
                impl_->fps_win_tp = now;
                impl_->last_inst_fps = 0.0;
            } else {
                const double win_s = std::chrono::duration<double>(now - impl_->fps_win_tp).count();
                if (win_s >= 0.5) {
                    const auto n = static_cast<double>(impl_->fps_win_frames);
                    impl_->last_inst_fps = n / win_s;
                    impl_->reported_present_ms = impl_->win_present_ms_sum / n;
                    impl_->reported_fence_ms = impl_->win_fence_ms_sum / n;
                    impl_->win_present_ms_sum = 0.0;
                    impl_->win_fence_ms_sum = 0.0;
                    impl_->roll_cpu_window_stats_locked(win_s);
                    impl_->reported_gpu_busy_ms = impl_->win_gpu_busy_n > 0U
                                                      ? impl_->win_gpu_busy_sum / static_cast<double>(impl_->win_gpu_busy_n)
                                                      : -1.0;
                    impl_->win_gpu_busy_sum = 0.0;
                    impl_->win_gpu_busy_n = 0U;
                    impl_->fps_win_tp = now;
                    impl_->fps_win_frames = 0U;
                }
            }
            const double total_s = std::chrono::duration<double>(now - impl_->fps_first_tp).count();
            cb_avg_fps = (total_s > 0.001) ? (static_cast<double>(impl_->presented_frames) / total_s) : 0.0;
            cb_inst_fps = (impl_->last_inst_fps > 0.0) ? impl_->last_inst_fps : cb_avg_fps;
            cb_frame = impl_->presented_frames;
            cb_path = impl_->report.presentation_path;
            fire_cb = static_cast<bool>(impl_->config.on_frame_presented);
        }
        impl_->last_present_end_tp = std::chrono::steady_clock::now();
        impl_->last_present_end_tcpu_ms = thread_cpu_ms_now();
        impl_->has_last_present_end = true;
    }

    if (fire_cb) {
        impl_->config.on_frame_presented(cb_frame, cb_inst_fps, cb_avg_fps, cb_path);
    }
    return ok;
}

void VulkanD3d9Backend::set_native_window(void* native_window) noexcept {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
#ifdef __ANDROID__
    auto* next_win = static_cast<ANativeWindow*>(native_window);
    if (next_win != nullptr) ANativeWindow_acquire(next_win);
    if (impl_->gpu_ready) {
        impl_->flush_frame_if_recording();
        impl_->teardown_android_presentation_locked();
    } else {
        impl_->stop_cpu_presenter_locked();  // the device was lost: its thread may still hold the window
    }
    if (impl_->active_window != nullptr) {
        ANativeWindow_release(impl_->active_window);
    }
    impl_->active_window = next_win;
    if (impl_->gpu_ready && impl_->active_window != nullptr) {
        impl_->setup_android_presentation_locked();
    }
#else
    (void)native_window;
#endif
}

void VulkanD3d9Backend::set_thermal_status(ThermalStatus status) noexcept {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    impl_->thermal_status = status;
}

void VulkanD3d9Backend::set_graphics_options(float sharpness, bool fxaa, float target_fps) noexcept {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    const float clamped_fps = (target_fps > 0.0F) ? std::clamp(target_fps, 15.0F, 240.0F) : 60.0F;
    impl_->config.sharpness = std::max(0.0F, sharpness);
    impl_->config.fxaa = fxaa;
    impl_->config.target_fps = clamped_fps;
    impl_->update_render_report();
}

VulkanD3d9Backend::FrameTimings VulkanD3d9Backend::last_frame_timings() const noexcept {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    FrameTimings ft{};
    ft.frame_ms = impl_->reported_frame_ms;
    ft.cpu_ms = impl_->reported_cpu_ms;
    ft.gpu_ms = impl_->reported_gpu_ms;
    ft.thermal = impl_->thermal_status;
    ft.present_ms = impl_->reported_present_ms;
    ft.fence_wait_ms = impl_->reported_fence_ms;
    ft.window_lock_ms = impl_->reported_win_lock_ms;
    ft.window_copy_ms = impl_->reported_win_copy_ms;
    ft.window_post_ms = impl_->reported_win_post_ms;
    ft.shown_fps = impl_->reported_shown_fps;
    ft.present_thread = impl_->reported_present_thread;
    ft.gpu_busy_ms = impl_->reported_gpu_busy_ms;
    ft.output_width = impl_->last_output_w;
    ft.output_height = impl_->last_output_h;
    ft.thread_cpu_ms = impl_->reported_thread_cpu_ms;
    ft.last_present_ms = impl_->last_frame_present_ms;
    ft.last_fence_wait_ms = impl_->last_frame_fence_ms;
    return ft;
}

VulkanD3d9Backend::DrawStats VulkanD3d9Backend::draw_stats() const noexcept {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    DrawStats ds = impl_->draw_stats;
    ds.draw_ns = vk_ticks_to_ns(impl_->draw_ticks.load(std::memory_order_relaxed));
    return ds;
}

std::string VulkanD3d9Backend::take_gpu_pass_summary() {
    std::vector<std::pair<std::uint32_t, Impl::PassGpuStats>> rows;
    std::uint32_t frames = 0U;
    std::uint32_t perf_mode = 0U;
    std::uint64_t pre_draws = 0U;
    double acquire_ms = 0.0, submit_ms = 0.0, present_ms = 0.0;
    std::uint32_t wsi_frames = 0U, wsi_images = 0U, frame_slots = 2U;
    {
        const std::lock_guard<std::mutex> lock(impl_->api_mutex);
        rows.assign(impl_->pass_gpu_sum.begin(), impl_->pass_gpu_sum.end());
        frames = impl_->pass_frames;
        impl_->pass_gpu_sum.clear();
        impl_->pass_frames = 0U;
        perf_mode = impl_->perf_mode;
        pre_draws = impl_->pre_draw_count;
        impl_->pre_draw_count = 0U;
        acquire_ms = std::exchange(impl_->wsi_acquire_ms, 0.0);
        submit_ms = std::exchange(impl_->wsi_submit_ms, 0.0);
        present_ms = std::exchange(impl_->wsi_present_ms, 0.0);
        wsi_frames = std::exchange(impl_->wsi_frames, 0U);
        wsi_images = impl_->wsi_images;
        if (impl_->three_frames()) frame_slots = 3U;
    }
    if (frames == 0U) return {};
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        return (a.second.work_ms + a.second.gap_ms) > (b.second.work_ms + b.second.gap_ms);
    });
    auto fixed = [](double v, int places) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.*f", places, v);
        return std::string(buf);
    };
    std::string line = "gpu passes: frames=" + std::to_string(frames);
    if (perf_mode != 0U) {
        line += " mode=" + std::to_string(perf_mode) + " pre_draws_pf=" +
                fixed(static_cast<double>(pre_draws) / static_cast<double>(frames), 1);
    }
    if (wsi_frames != 0U) {
        const double n = static_cast<double>(wsi_frames);
        line += " images=" + std::to_string(wsi_images) + " slots=" + std::to_string(frame_slots) +
                " acquire=" + fixed(acquire_ms / n, 1) + "ms submit=" + fixed(submit_ms / n, 1) +
                "ms queue_present=" + fixed(present_ms / n, 1) + "ms";
    }
    for (std::size_t i = 0; i < rows.size() && i < 12U; ++i) {
        const std::uint32_t key = rows[i].first;
        const auto kind = static_cast<PassKind>(key >> 28U);
        const std::string name = pass_name(key);
        const double work_pf = rows[i].second.work_ms / static_cast<double>(frames);
        const double gap_pf = rows[i].second.gap_ms / static_cast<double>(frames);
        const double passes = static_cast<double>(rows[i].second.count) / static_cast<double>(frames);
        if (kind == PassKind::Start) {
            line += " " + name + " " + fixed(work_pf, 2) + "ms x" + fixed(passes, 1);
        } else {
            line += " " + name + " " + fixed(work_pf, 2) + "+" + fixed(gap_pf, 2) + "ms x" + fixed(passes, 1);
        }
    }
    return line;
}

std::string VulkanD3d9Backend::take_draw_census() {
    std::vector<std::pair<Impl::CensusKey, Impl::CensusRow>> rows;
    std::uint32_t frames = 0U;
    {
        const std::lock_guard<std::mutex> lock(impl_->api_mutex);
        frames = impl_->census_frames;
        if (frames == 0U) return {};
        for (auto& [k, r] : impl_->census) {
            if (r.draws != 0U) rows.emplace_back(k, r);
            r = Impl::CensusRow{};
        }
        impl_->census_frames = 0U;
    }
    std::uint64_t total = 0U;
    for (const auto& kr : rows) total += kr.second.samples;
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.samples > b.second.samples; });
    const double f = static_cast<double>(frames);
    char buf[256];
    std::snprintf(buf, sizeof(buf), "draw census: frames=%u kinds=%zu px_pf=%.0f precise=%d\n", frames, rows.size(),
                  static_cast<double>(total) / f, impl_->census_precise ? 1 : 0);
    std::string out = buf;
    for (std::size_t i = 0; i < rows.size() && i < 40U; ++i) {
        const auto& [k, r] = rows[i];
        const std::uint32_t bits = std::get<2>(k);
        std::snprintf(buf, sizeof(buf),
                      "census: px_pf=%.0f draws_pf=%.1f tris_pf=%.0f rt=%u z=%u zw=%u zf=%u blend=%u atest=%u mask=%x sb=%u db=%u vs=%016llx ps=%016llx\n",
                      static_cast<double>(r.samples) / f, static_cast<double>(r.draws) / f,
                      static_cast<double>(r.tris) / f, std::get<3>(k), bits & 1U, (bits >> 1U) & 1U, (bits >> 2U) & 0xFU,
                      (bits >> 6U) & 1U, (bits >> 7U) & 7U, (bits >> 10U) & 0xFU, (bits >> 14U) & 0x1FU,
                      (bits >> 19U) & 0x1FU,
                      static_cast<unsigned long long>(std::get<0>(k)), static_cast<unsigned long long>(std::get<1>(k)));
        out += buf;
    }
    return out;
}

std::string VulkanD3d9Backend::take_gpu_frame_passes() {
    std::vector<Impl::FramePass> passes;
    double start_ms = 0.0;
    {
        const std::lock_guard<std::mutex> lock(impl_->api_mutex);
        passes.swap(impl_->last_frame_passes);
        start_ms = impl_->last_frame_start_ms;
    }
    if (passes.empty()) return {};
    char buf[96];
    std::snprintf(buf, sizeof(buf), "gpu frame: start %.2f", start_ms);
    std::string line = buf;
    for (const auto& p : passes) {
        std::snprintf(buf, sizeof(buf), " | %s %.2f+%.2f d%u", pass_name(p.key).c_str(), p.work_ms, p.gap_ms, p.draws);
        line += buf;
    }
    return line;
}

VulkanD3d9Backend::MemoryStats VulkanD3d9Backend::memory_stats() const noexcept {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    MemoryStats ms{};
    const auto u = impl_->alloc.usage();
    ms.vk_reserved = u.reserved;
    ms.vk_in_use = u.in_use;
    ms.vk_images = u.images;
    ms.vk_host_visible = u.host_visible;
    for (const auto& [id, b] : impl_->buffers) {
        (void)id;
        ms.buffer_shadow += b.shadow.capacity();
        ms.pos_streams += b.pos_size;
        if (b.pos_buf != VK_NULL_HANDLE) ++ms.pos_stream_buffers;
    }
    // The current slot's ring lives in `stage_ring`; the others are parked in `slots`.
    for (std::size_t i = 0; i < kFramesInFlight; ++i) {
        ms.staging += (i == impl_->cur_slot) ? impl_->stage_ring.cap : impl_->slots[i].stage.cap;
    }
    ms.textures_live = impl_->textures.size();
    ms.sampler_pools = impl_->sampler_desc_pools.size();
    return ms;
}

void VulkanD3d9Backend::flush_pipeline_cache() noexcept {
    // The file is written outside the lock: the render thread keeps drawing meanwhile.
    std::vector<std::uint8_t> data;
    std::string path;
    {
        const std::lock_guard<std::mutex> lock(impl_->api_mutex);
        if (!impl_->gpu_ready) return;
        data = impl_->pipeline_cache_data();
        path = impl_->config.pipeline_cache_path;
    }
    if (!path.empty()) (void)write_file_atomic(path, data);
}

std::string VulkanD3d9Backend::active_presentation_path() const {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    return impl_->report.presentation_path;
}

VulkanD3d9Backend::TextureTimings VulkanD3d9Backend::texture_timings() const {
    const std::lock_guard<std::mutex> lock(impl_->api_mutex);
    return {
        static_cast<double>(impl_->tex_ns) / 1e9,
        impl_->tex_count,
        impl_->tex_bytes,
        impl_->etc2_textures,
        impl_->etc2_cached,
        static_cast<double>(impl_->etc2_transcode_ns) / 1e6,
        impl_->etc2_cache_read_failures,
        impl_->etc2_cache_write_failures,
        impl_->rgba8_fallbacks,
        impl_->level_rgba8_fallbacks,
    };
}

std::size_t VulkanD3d9Backend::compiled_shader_count() const noexcept {
    std::size_t n = 0;
    for (const auto& [k, s] : impl_->shader_by_hash) {
        (void)k;
        if (s.valid) ++n;
    }
    return n;
}
std::size_t VulkanD3d9Backend::failed_shader_count() const noexcept {
    std::size_t n = 0;
    for (const auto& [k, s] : impl_->shader_by_hash) {
        (void)k;
        if (s.attempted && !s.valid) ++n;
    }
    return n;
}
std::size_t VulkanD3d9Backend::cached_pipeline_count() const noexcept { return impl_->pipeline_cache_map.size(); }
std::size_t VulkanD3d9Backend::cached_sampler_count() const noexcept { return impl_->sampler_cache.size(); }
std::size_t VulkanD3d9Backend::cached_descriptor_set_count() const noexcept { return impl_->sampler_set_cache.size(); }
const std::string& VulkanD3d9Backend::last_error() const noexcept { return impl_->last_error; }

}  // namespace wse::platform
