// The recording D3D9 device, its D3DX texture and effect functions, and DirectInput 8 (Phase 5 R4,
// `docs/RECOMP_PLAN.md` "R4 design": "R4 stops at a recording stub D3D9 device: Direct3DCreate9 and
// D3DX return COM objects whose methods succeed and are logged, so startup reaches the main loop and
// frames tick headless. R5 replaces the stub with the Vulkan-backed device"):
//
//   d3d9      Direct3DCreate9
//   d3dx9_43  D3DXCreateTexture D3DXCreateTextureFromFileExA D3DXCreateTextureFromFileInMemoryEx
//             D3DXCreateCubeTextureFromFileExA D3DXFilterTexture D3DXSaveSurfaceToFileA
//             D3DXCreateEffectFromFileA
//   DINPUT8   DirectInput8Create
//
// Objects are guest memory whose first word is a vtable of callable addresses
// (`Runtime::add_callable`); the method order comes from `com_vtables.h` (generated from the
// mingw-w64 headers). Each method is one of:
//   implemented  adapter and mode queries, caps, device and resource creation (textures, surfaces,
//                buffers with real memory to lock), state the device stores and returns, D3DX
//                texture/effect creation (sizes from DDS headers when the file can be read),
//                DirectInput devices with empty state
//   recorded     a method that only changes state, draws or presents (`Set*`, `Begin*`, `End*`,
//                `Draw*`, `Clear`, `Present`, ...): succeeds and is counted
//   missing      anything else: faults with its name ("IDirect3DDevice9::GetLight"), the next
//                thing to implement, as a missing import does
// Nothing is drawn. Header-only.

#pragma once

#include <algorithm>
#include <bit>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <atomic>
#include <mutex>
#include <thread>
#include <set>
#include <tuple>
#include <string>
#include <vector>

#include "wse/asset/dds.h"
#include "wse/recomp/com_vtables.h"
#include "wse/recomp/cpu_state.h"
#include "wse/recomp/d3d9_backend.h"
#include "wse/recomp/d3d9_capture.h"
#include "wse/recomp/fx_effect.h"
#include "wse/recomp/post_effect.h"
#include "wse/recomp/input_hub.h"
#include "wse/recomp/screen.h"
#include "wse/recomp/runtime.h"
#include "wse/recomp/shim_crt.h"

namespace wse::recomp::shim {

// Raw clock ticks for the per-call D3D9 timing ("d3d top:", d3d_ms). On ARM64 this reads the
// virtual counter directly without float multiplies on every call; ticks are converted to
// nanoseconds only when `shim_ns()` / `method_totals()` are queried.
inline std::uint64_t shim_clock_ticks() noexcept {
#if defined(__aarch64__)
    std::uint64_t t = 0;
    asm volatile("mrs %0, cntvct_el0" : "=r"(t));
    return t;
#else
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

inline std::uint64_t shim_ticks_to_ns(std::uint64_t ticks) noexcept {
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

inline std::uint64_t shim_clock_ns() noexcept { return shim_ticks_to_ns(shim_clock_ticks()); }

inline constexpr std::uint32_t kD3dOk = 0, kD3dErrInvalidCall = 0x8876086CU, kD3dErrNotAvailable = 0x8876086AU,
                               kENoInterface = 0x80004002U, kD3dxErrInvalidData = 0x88760B59U;
inline constexpr std::uint32_t kD3dFmtA8R8G8B8 = 21, kD3dFmtX8R8G8B8 = 22, kD3dFmtD24S8 = 75;
inline constexpr std::uint32_t kD3dxDefault = 0xFFFFFFFFU;

namespace d3d9_detail {
// A resource's shape: textures (levels of `width` x `height`, `depth` for volumes), surfaces,
// buffers (`size` bytes).
struct Desc {
    std::uint32_t width = 0, height = 0, depth = 1, levels = 1, format = 0, usage = 0, pool = 0, size = 0, fvf = 0;
    std::uint32_t ms = 0;  // D3DMULTISAMPLE_TYPE of a render target or depth-stencil surface (0: none)
};
}  // namespace d3d9_detail

// The desktop display mode the game sees: `screen_size()` (wse/recomp/screen.h) when created.
struct D3d9Config {
    int width = screen_size().width;
    int height = screen_size().height;
    int refresh = 60;
    std::uint64_t texture_memory = 1ULL << 30;
};

class D3d9 {
public:
    enum class Kind { d3d, device, swapchain, surface, texture, cube, volume, vbuffer, ibuffer, decl, vshader, pshader,
                      stateblock, query, effect, effect_pool, buffer, dinput, didevice };

    D3d9(Runtime& rt, D3d9Config cfg = {}) : rt_(rt), cfg_(cfg) {
        if (created_hook()) created_hook()(*this);
    }
    // Called with every device the moment it is built: a tool sets it before a run (`r4_run
    // --capture` sets `on_call`), so the startup code itself needs no change.
    // CPU copies the shim holds for the game's locks (`Obj::memory`): vertex/index buffers,
    // textures/surfaces, other (ID3DXBuffer, ...), for the report's `mem:` line.
    struct MemoryBytes {
        std::uint64_t buffers = 0, textures = 0, other = 0;
    };
    [[nodiscard]] MemoryBytes cpu_memory_bytes() const {
        MemoryBytes mb;
        const std::lock_guard<std::mutex> lock(m_);
        for (const auto& [addr, o] : objs_) {
            (void)addr;
            std::uint64_t n = 0;
            for (const std::vector<std::uint8_t>& v : o->memory) n += v.capacity();
            n += o->lock_range.capacity();
            if (o->kind == Kind::vbuffer || o->kind == Kind::ibuffer) mb.buffers += n;
            else if (o->kind == Kind::texture || o->kind == Kind::cube || o->kind == Kind::volume || o->kind == Kind::surface) mb.textures += n;
            else mb.other += n;
        }
        return mb;
    }

    // COM method calls dispatched so far (all interfaces), for the per-frame count in reports.
    [[nodiscard]] std::uint64_t com_calls() const noexcept { return com_calls_.load(std::memory_order_relaxed); }
    // Wall time spent inside the D3D9 / D3DX / DINPUT8 shims so far (the backend's draw calls
    // included), for the report's per-frame split of the game thread's time.
    [[nodiscard]] std::uint64_t shim_ns() const noexcept {
        return shim_ticks_to_ns(shim_ticks_.load(std::memory_order_relaxed));
    }
    // Totals per method (`Iface::Method` or `d3dx9_43.dll!Function`) so far: time inside it and
    // calls, for the report's "d3d top:" line.
    struct MethodTotal {
        std::string name;
        std::uint64_t ns = 0, calls = 0;
    };
    // Buffer Unlocks so far: bytes passed to the backend via `update_buffer`, and how many locked
    // the whole buffer (size 0), with D3DLOCK_DISCARD, with D3DLOCK_NOOVERWRITE, or via zero-copy
    // direct-mapped `lock_buffer` (the report's "vb unlock:" line).
    struct UnlockTotals {
        std::uint64_t bytes = 0, whole = 0, discard = 0, nooverwrite = 0, direct = 0;
    };
    [[nodiscard]] UnlockTotals unlock_totals() const noexcept {
        return {unlock_bytes_.load(std::memory_order_relaxed), unlock_whole_.load(std::memory_order_relaxed),
                unlock_discard_.load(std::memory_order_relaxed), unlock_nooverwrite_.load(std::memory_order_relaxed),
                unlock_direct_.load(std::memory_order_relaxed)};
    }
    [[nodiscard]] std::vector<MethodTotal> method_totals() const {
        std::vector<MethodTotal> out;
        const std::lock_guard<std::mutex> lock(stats_m_);
        out.reserve(stats_.size());
        for (const MethodStat& st : stats_) {
            out.push_back({st.name, shim_ticks_to_ns(st.ticks.load(std::memory_order_relaxed)),
                           st.calls.load(std::memory_order_relaxed)});
        }
        return out;
    }

    static std::function<void(D3d9&)>& created_hook() {
        static std::function<void(D3d9&)> hook;
        return hook;
    }
    // Every COM method and D3DX/d3d9/DINPUT8 function this device answers, after it ran, with the
    // data its pointers reach (`d3d9_capture.h`; R5a step 3). Unset: nothing is gathered.
    std::function<void(const d3dcap::Call&)> on_call;
    D3d9(const D3d9&) = delete;
    D3d9& operator=(const D3d9&) = delete;

    // Reads a file the game names (D3DX texture headers); unset: sizes default to 256 x 256.
    std::function<bool(const std::string& path, std::vector<std::uint8_t>& bytes)> read_file;
    // A compiled effect (`.fxo`) the game named could not be read, is empty or is damaged. For the
    // first two the game is told it loaded (the R4 behaviour) and draws nothing with it: a black
    // picture (issue 26).
    std::function<void(const std::string& path)> on_effect_unreadable;
    // Names another file to read for a texture the game asks for; unset or empty: that one.
    std::function<std::string(const std::string& path)> replace_texture_file;
    // Reads `<key>.fxo`, a post effect the PC compiled (`post_effect.h`); unset: none.
    std::function<bool(const std::string& name, std::vector<std::uint8_t>& bytes)> read_compiled_effect;
    // The first time each recorded method is called (bring-up log).
    std::function<void(const std::string& method)> on_first_call;
    // Diagnostics (unset: off, nothing recorded): one line the first time each effect technique
    // begins a pass on each render target with each set of bound textures, naming them by file
    // ("fx pass: diffuse_map_bump rt=screen s3=ground_earth_bump.dds s9=map_steppe.dds"), up to
    // kFxNotes lines. It tells which texture a material really draws with, and what a pass draws.
    std::function<void(const std::string& line)> on_fx_note;
    static constexpr std::size_t kFxNotes = 2000U;
    // The file name `on_fx_note` knows texture `id` by ("" when none), for tests.
    std::string fx_texture_name(std::uint64_t id) {
        const std::lock_guard<std::mutex> lock(fx_note_m_);
        const auto it = tex_names_.find(id);
        return it == tex_names_.end() ? std::string() : it->second;
    }
    // After each Present (device or swap chain), with the frame count so far: the R4 startup
    // runner stops after a set number of frames.
    std::function<void(std::uint64_t frames)> on_present;
    // Optional R7 tooling hooks (not overwritten by `r4_startup.cpp`; zero overhead when unset).
    std::function<bool(std::uint64_t frame)> should_readback;
    std::function<void(std::uint64_t frame, std::span<const std::uint8_t> rgba,
                       std::uint32_t width, std::uint32_t height)>
        on_present_rgba;
    std::function<void(std::uint64_t frames)> on_after_present;
    // Optional rendering backend (Phase 5 R5a step 4, e.g. `VulkanD3d9Backend`). When set,
    // live D3D9/D3DX calls drive it directly; when null, the device stays headless (R4).
    D3d9Backend* backend = nullptr;
    // Optional R6 input hub: feeds DirectInput 8 keyboard/mouse state & events, receives
    // `ShowCursor` visibility transitions, and advances the touch tap state machine on Present.
    RecompInputHub* input_hub = nullptr;

    [[nodiscard]] std::uint64_t frames() const noexcept { return frames_; }
    // Locks of static buffers whose copy had been dropped (each read back from the GPU), and
    // those the backend could not read back (filled with zeros).
    [[nodiscard]] std::uint64_t buffer_refills() const noexcept { return buffer_refills_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t buffer_refill_failures() const noexcept {
        return buffer_refill_failures_.load(std::memory_order_relaxed);
    }
    // The current value of a parsed effect's parameter (the R5 device uploads these; tests read
    // them). Empty for an unknown effect or parameter, or an opaque effect.
    [[nodiscard]] std::vector<std::uint8_t> effect_value(std::uint64_t effect, const std::string& name) {
        const std::lock_guard<std::mutex> lock(m_);
        const auto it = objs_.find(effect);
        if (it == objs_.end() || !it->second->fx) return {};
        const EffectState& st = *it->second->fx;
        const auto& vals = st.inst ? st.inst->values : st.values;
        for (std::size_t i = 0; i < st.effect.parameters.size(); ++i) {
            if (st.effect.parameters[i].type.name == name) return vals[i];
        }
        return {};
    }
    [[nodiscard]] std::size_t objects() const {
        const std::lock_guard<std::mutex> lock(m_);
        return objs_.size();
    }
    // Released objects are freed at Present, or as soon as this many wait on the presenting thread.
    static constexpr std::size_t kSweepReleasedAt = 256U;
    // Objects whose memory and backend resources were freed after their last Release.
    [[nodiscard]] std::uint64_t freed() const {
        const std::lock_guard<std::mutex> lock(m_);
        return freed_;
    }

    std::size_t install() {
        build_vtables();
        std::size_t n = 0;
        using crt_detail::put;
        n += rt_.set_import("d3d9.dll", "Direct3DCreate9", [this](CpuState& s) {
            const TimeInto timed{nullptr, &shim_ticks_};
            captured("d3d9.dll", "Direct3DCreate9", s, nullptr, 0, false, [&] { win64_return(s, create(Kind::d3d)); });
        });
        // DirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter)
        n += rt_.set_import("DINPUT8.dll", "DirectInput8Create", [this](CpuState& s) {
            const TimeInto timed{nullptr, &shim_ticks_};
            captured("DINPUT8.dll", "DirectInput8Create", s, nullptr, 0, false, [&] { direct_input_create(s); });
        });
        return install_d3dx(n);
    }

private:
    void direct_input_create(CpuState& s) {
        using crt_detail::put;
        {
            const std::uint64_t riid = win64_arg(s, 2);
            const std::uint64_t out = win64_arg(s, 3);
            if (out == 0) return win64_return(s, kD3dErrInvalidCall);
            const bool a = riid != 0 && iid_is(riid, com::kIDirectInput8A);
            const bool w = riid != 0 && iid_is(riid, com::kIDirectInput8W);
            if (!a && !w) {
                put<std::uint64_t>(out, 0);
                return win64_return(s, kENoInterface);
            }
            const std::uint64_t obj = create(Kind::dinput, w ? 1 : 0);
            put<std::uint64_t>(out, obj);
            win64_return(s, 0);
        }
    }
    std::string texture_file(std::uint64_t name) const {
        std::string file = crt_detail::guest_string(name);
        std::string other = replace_texture_file ? replace_texture_file(file) : std::string();
        return other.empty() ? file : other;
    }
    std::size_t install_d3dx(std::size_t n) {
        using crt_detail::put;
        auto dx = [&](const char* name, Runtime::ImportShim shim) {
            MethodStat* stat = stat_for(std::string("d3dx9_43.dll!") + name);
            n += rt_.set_import("d3dx9_43.dll", name, [this, nm = std::string(name), shim, stat](CpuState& s) {
                const TimeInto timed{stat, &shim_ticks_};
                captured("d3dx9_43.dll", nm, s, nullptr, 0, false, [&] { shim(s); });
            });
        };
        // D3DXCreateTexture(device, w, h, mips, usage, fmt, pool, ppTex)
        dx("D3DXCreateTexture", [this](CpuState& s) {
            const std::uint64_t out = win64_arg(s, 7);
            const auto fmt = static_cast<std::uint32_t>(win64_arg(s, 5));
            Desc d = texture_desc(size_or(win64_arg(s, 1), 256), size_or(win64_arg(s, 2), 256), 1,
                                  static_cast<std::uint32_t>(win64_arg(s, 3)), fmt == 0 || fmt == kD3dxDefault ? kD3dFmtA8R8G8B8 : fmt,
                                  static_cast<std::uint32_t>(win64_arg(s, 4)), static_cast<std::uint32_t>(win64_arg(s, 6)));
            const std::uint32_t hr = out_object(out, Kind::texture, d, win64_arg(s, 0));
            if (hr == kD3dOk && backend != nullptr) {
                backend->create_texture(crt_detail::get<std::uint64_t>(out), 0, d.width, d.height, 1, d.levels, d.format, d.usage);
            }
            win64_return(s, hr);
        });
        // D3DXCreateTextureFromFileExA(dev, file, w, h, mips, usage, fmt, pool, filter, mipfilter, key, info, pal, ppTex)
        dx("D3DXCreateTextureFromFileExA", [this](CpuState& s) {
            std::vector<std::uint8_t> bytes;
            const std::string file = texture_file(win64_arg(s, 1));
            const bool have = read_file && read_file(file, bytes);
            if (read_file && !have) return win64_return(s, kD3dxErrInvalidData);
            const std::uint64_t out_ptr = win64_arg(s, 13);  // a stack argument: read before the return
            texture_from_image(s, bytes, 2, 11, 13, Kind::texture);
            note_texture_name(out_ptr, file);
        });
        // D3DXCreateTextureFromFileInMemoryEx(dev, data, size, w, h, mips, usage, fmt, pool, filter, mipfilter, key, info, pal, ppTex)
        dx("D3DXCreateTextureFromFileInMemoryEx", [this](CpuState& s) {
            const std::uint64_t data = win64_arg(s, 1);
            const auto size = static_cast<std::size_t>(win64_arg(s, 2));
            std::vector<std::uint8_t> bytes;
            if (data != 0) {
                bytes.assign(reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(data)),
                             reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(data)) + size);
            }
            texture_from_image(s, bytes, 3, 12, 14, Kind::texture);
        });
        // D3DXCreateCubeTextureFromFileExA(dev, file, size, mips, usage, fmt, pool, filter, mipfilter, key, info, pal, ppCube)
        dx("D3DXCreateCubeTextureFromFileExA", [this](CpuState& s) {
            std::vector<std::uint8_t> bytes;
            const std::string file = texture_file(win64_arg(s, 1));
            if (read_file && !read_file(file, bytes)) return win64_return(s, kD3dxErrInvalidData);
            if (dds_dx10(bytes)) return win64_return(s, kD3dxErrInvalidData);
            Image img = parse_image(bytes);
            std::uint32_t skip = dds_skip_levels(win64_arg(s, 8));
            std::vector<std::uint8_t> trimmed;
            if (skip != 0) trimmed = skip_dds_levels(bytes, skip);
            const auto edge = size_or(win64_arg(s, 2), std::max<std::uint32_t>(1, img.width >> skip));
            const auto fmt = static_cast<std::uint32_t>(win64_arg(s, 5));
            Desc d = texture_desc(edge, edge, 1, mip_levels(static_cast<std::uint32_t>(win64_arg(s, 3)), img, skip),
                                  fmt == 0 || fmt == kD3dxDefault ? img.format : fmt, static_cast<std::uint32_t>(win64_arg(s, 4)),
                                  static_cast<std::uint32_t>(win64_arg(s, 6)));
            put_image_info(win64_arg(s, 10), img);
            const std::uint64_t out = win64_arg(s, 12);
            const std::uint32_t hr = out_object(out, Kind::cube, d, win64_arg(s, 0));
            if (hr == kD3dOk && backend != nullptr) {
                const std::uint64_t id = crt_detail::get<std::uint64_t>(out);
                backend->create_texture(id, 1, d.width, d.height, 1, d.levels, d.format, d.usage);
                const std::vector<std::uint8_t>& data = skip != 0 ? trimmed : bytes;
                if (!data.empty()) backend->upload_texture_dds(id, data);
            }
            win64_return(s, hr);
        });
        dx("D3DXFilterTexture", [this](CpuState& s) {
            const std::uint64_t tex = win64_arg(s, 0);
            if (backend != nullptr && tex != 0U) {
                if (Obj* o = obj(tex); o != nullptr &&
                    (o->kind == Kind::texture || o->kind == Kind::cube) && o->desc.levels > 1U) {
                    backend->generate_mipmaps(tex);
                }
            }
            win64_return(s, 0);
        });
        dx("D3DXSaveSurfaceToFileA", [](CpuState& s) { win64_return(s, 0); });  // nothing is written
        // D3DXCreateEffectFromFileA(dev, file, defines, include, flags, pool, ppEffect, ppErrors)
        // A compiled fx_2_0 file is parsed (R5a step 1). HLSL source (PostFx.fx) is the file the
        // PC compiled for these defines (`post_effect.h`), with the scene's values set; without
        // one it fails, as D3DX does when it cannot compile, and the game turns its post effects
        // off. A file that cannot be read keeps the R4 opaque effect.
        dx("D3DXCreateEffectFromFileA", [this](CpuState& s) {
            if (win64_arg(s, 7) != 0) put<std::uint64_t>(win64_arg(s, 7), 0);
            if (win64_arg(s, 6) == 0) return win64_return(s, kD3dErrInvalidCall);
            put<std::uint64_t>(win64_arg(s, 6), 0);
            std::shared_ptr<EffectState> st;
            std::vector<std::uint8_t> bytes;
            const std::string file = win64_arg(s, 1) != 0 ? crt_detail::guest_string(win64_arg(s, 1)) : std::string();
            const auto unreadable = [&] {
                std::string end = file.size() >= 4U ? file.substr(file.size() - 4U) : std::string();
                for (char& c : end) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
                if (on_effect_unreadable && end == ".fxo") on_effect_unreadable(file);
            };
            if (read_file && read_file(file, bytes) && bytes.size() >= 4) {
                std::uint32_t tag = 0;
                std::memcpy(&tag, bytes.data(), 4);
                post_effect::Defines defines;
                if (tag != fx::kFx20Tag) {
                    for (std::uint64_t m = win64_arg(s, 2); m != 0U; m += 16U) {
                        const std::uint64_t name = crt_detail::get<std::uint64_t>(m);
                        if (name == 0U) break;
                        const std::uint64_t def = crt_detail::get<std::uint64_t>(m + 8U);
                        defines.emplace_back(crt_detail::guest_string(name),
                                             def != 0U ? crt_detail::guest_string(def) : std::string());
                    }
                    const std::string key = post_effect::key(read_file, file, defines);
                    std::vector<std::uint8_t> compiled;
                    if (key.empty() || !read_compiled_effect || !read_compiled_effect(key + ".fxo", compiled) ||
                        compiled.size() < 4U) {
                        unreadable();
                        return win64_return(s, kD3dxErrInvalidData);
                    }
                    bytes = std::move(compiled);
                    std::memcpy(&tag, bytes.data(), 4);
                    if (tag != fx::kFx20Tag) return win64_return(s, kD3dxErrInvalidData);
                }
                if (tag == fx::kFx20Tag) {
                    st = std::make_shared<EffectState>();
                    if (!fx::parse(bytes, st->effect)) {
                        unreadable();
                        return win64_return(s, kD3dxErrInvalidData);
                    }
                    post_effect::apply_scene_values(st->effect, defines);
                    index_effect(*st);
                    if (backend != nullptr) {
                        st->inst = std::make_unique<D3d9EffectInstance>();
                        st->inst->init(st->effect, *backend, next_effect_shader_);
                    }
                }
            }
            if (read_file && bytes.size() < 4U) unreadable();
            const std::uint64_t obj_addr = create(Kind::effect, 0, {}, win64_arg(s, 0));
            if (st) {
                const std::lock_guard<std::mutex> lock(m_);
                objs_[obj_addr]->fx = std::move(st);
            }
            put<std::uint64_t>(win64_arg(s, 6), obj_addr);
            win64_return(s, 0);
        });
        return n;
    }

private:
    using Desc = d3d9_detail::Desc;
    // An effect read from a compiled fx_2_0 file (R5a step 1, `fx_effect.h`): its parameters'
    // current values, and the handles this device gave out for parameters, techniques and passes.
    // Effects that are not compiled fx_2_0 (HLSL source such as PostFx.fx, or no file reader) keep
    // the R4 behaviour: opaque handles that accept everything.
    struct EffectState {
        struct Ref {
            int kind = 0;  // 0 parameter, 1 technique, 2 pass
            std::uint32_t a = 0, b = 0;  // parameter or technique index; pass index
        };
        fx::Effect effect;
        std::vector<std::vector<std::uint8_t>> values;  // per parameter, starting from the default
        std::vector<std::uint64_t> textures;            // per parameter: the texture set (SetTexture)
        std::vector<std::uint64_t> params, techniques;
        std::vector<std::vector<std::uint64_t>> passes;
        std::map<std::uint64_t, Ref> refs;
        // The same handles as `refs`, found by position: an effect's handles are consecutive steps
        // of 16 from `ref_base` (`index_effect`), and Set* resolves one on every call.
        std::uint64_t ref_base = 0;
        std::vector<Ref> ref_list;
        // Handles of array elements (`name[i]`, GetParameterElement), made on first request:
        // key parameter << 32 | element.
        std::map<std::uint64_t, std::uint64_t> element_handles;
        std::uint32_t current = 0;  // the technique SetTechnique chose
        std::unique_ptr<D3d9EffectInstance> inst;  // live backend binder (when `backend != nullptr`)
    };
    struct DeviceState;
    struct Obj {
        Kind kind = Kind::d3d;
        int variant = 0;  // DirectInput: 0 = A, 1 = W
        int di_kind = 0;  // DirectInputDevice: 0 = unknown, 1 = keyboard, 2 = mouse
        std::uint32_t refs = 1;
        Desc desc;
        std::vector<std::size_t> sizes;                  // per level (x6 faces for a cube) or the buffer
        std::vector<std::vector<std::uint8_t>> memory;   // allocated on first lock (`bytes`)
        bool child = false;                              // a texture level's surface: memory is the parent's
        std::map<std::uint64_t, std::uint64_t> children;  // level/face -> surface object
        std::uint64_t parent = 0;   // a surface's texture, an object's device
        std::uint64_t memory_index = 0;  // a surface: which entry of its parent's memory
        std::uint32_t lock_offset = 0, lock_size = 0, lock_flags = 0;  // active VB/IB Lock range
        bool locked = false;       // true between a successful Lock and its matching Unlock
        bool lock_direct = false;  // true when Lock handed out a backend-mapped GPU pointer directly
        std::uint32_t lock_depth = 0;  // outstanding VB/IB Lock calls (Unlock finishes at 0)
        bool cpu_stale = false;        // direct-mapped writes went to the GPU copy, not `memory`
        bool cpu_dropped = false;      // a static buffer's `memory` was freed (`drop_cold_buffer_copies`)
        std::uint64_t unlock_frame = 0;  // a static buffer: the frame of its last Unlock
        std::vector<std::uint8_t> lock_range;  // only the locked bytes (`locks_range_only`), until Unlock
        DeviceState* dev_state = nullptr;  // direct pointer to owning DeviceState (avoids map lookup on hot COM calls)
        std::shared_ptr<EffectState> fx;  // an effect read from a compiled fx_2_0 file
    };
    struct Image {
        std::uint32_t width = 256, height = 256, depth = 1, levels = 1, format = kD3dFmtA8R8G8B8, type = 3, file_format = 1;
    };
    enum class SbOpKind { rs, sampler, texture, decl, vs, ps, indices, stream, stream_freq };
    struct SbOp {
        SbOpKind kind = SbOpKind::rs;
        std::uint32_t a = 0, b = 0, c = 0;
        std::uint64_t obj = 0;
    };
    // What the Get* methods return: the last value set for a key, or zero. Keys below `N` (all the
    // ones a game normally uses) sit in an array, so a Set* call costs a store, not a map insert;
    // any other key goes to the map.
    template <class V, std::size_t N>
    struct FlatKeyed {
        std::array<V, N> flat{};
        std::map<std::uint32_t, V> rest;
        V& operator[](std::uint32_t k) { return k < N ? flat[k] : rest[k]; }
        template <class F>
        void each(F&& f) const {
            for (const V& v : flat) f(v);
            for (const auto& [k, v] : rest) {
                (void)k;
                f(v);
            }
        }
    };
    struct DeviceState {
        FlatKeyed<std::uint32_t, 256> render;
        FlatKeyed<std::uint32_t, 16U * 64U> sampler;  // key: sampler * 64 + type
        std::map<std::uint32_t, std::uint32_t> stage;
        std::map<std::uint32_t, std::array<float, 16>> transforms;
        FlatKeyed<std::uint64_t, 16> textures;
        std::uint64_t decl = 0, vs = 0, ps = 0, indices = 0, fvf = 0;
        FlatKeyed<std::array<std::uint64_t, 3>, 16> streams;  // buffer, offset, stride
        std::array<std::uint32_t, 6> viewport{};  // X Y Width Height and MinZ MaxZ as bits
        std::array<std::int32_t, 4> scissor{};
        std::uint64_t backbuffer = 0, depth = 0, swapchain = 0, d3d = 0, focus = 0;
        std::uint32_t behavior = 0;
        std::vector<std::uint8_t> present;  // D3DPRESENT_PARAMETERS
        D3d9DrawState draw;
        bool recording_sb = false;
        std::vector<SbOp> open_sb;
        std::map<std::uint64_t, std::vector<SbOp>> state_blocks;
    };
    using Method = std::function<void(CpuState&, Obj&, std::uint64_t self)>;

    static constexpr std::uint32_t kD3dPool = 0;

    // --- capture (R5a step 3, `d3d9_capture.h`) -----------------------------------------------
    // Explicit per-method rules (real D3D9 and D3DX signatures; argument indexes count after
    // `this` for COM methods, from the first argument for D3DX functions). A rule never reads
    // through an argument it does not know to be a pointer.
    struct CaptureState {
        std::map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t>> locks;  // buffer -> offset, size
        std::map<std::uint64_t, std::vector<std::uint8_t>> shadow;  // buffer -> contents at its last unlock
    };
    static int out_arg(const std::string& iface, const std::string& m) {
        static const std::map<std::string, int> com_outs = {
            {"IDirect3D9::CreateDevice", 5}, {"IDirect3DDevice9::CreateTexture", 6}, {"IDirect3DDevice9::CreateVolumeTexture", 7},
            {"IDirect3DDevice9::CreateCubeTexture", 5}, {"IDirect3DDevice9::CreateVertexBuffer", 4}, {"IDirect3DDevice9::CreateIndexBuffer", 4},
            {"IDirect3DDevice9::CreateRenderTarget", 6}, {"IDirect3DDevice9::CreateDepthStencilSurface", 6},
            {"IDirect3DDevice9::CreateOffscreenPlainSurface", 4}, {"IDirect3DDevice9::CreateStateBlock", 1},
            {"IDirect3DDevice9::EndStateBlock", 0}, {"IDirect3DDevice9::CreateVertexDeclaration", 1},
            {"IDirect3DDevice9::CreateVertexShader", 1}, {"IDirect3DDevice9::CreatePixelShader", 1}, {"IDirect3DDevice9::CreateQuery", 1},
            {"IDirect3DDevice9::GetBackBuffer", 3}, {"IDirect3DDevice9::GetRenderTarget", 1}, {"IDirect3DDevice9::GetDepthStencilSurface", 0},
            {"IDirect3DDevice9::GetSwapChain", 1}, {"IDirect3DDevice9::CreateAdditionalSwapChain", 1},
            {"IDirect3DSwapChain9::GetBackBuffer", 2}, {"IDirect3DTexture9::GetSurfaceLevel", 1}, {"IDirect3DCubeTexture9::GetCubeMapSurface", 2},
            {"d3dx9_43.dll::D3DXCreateTexture", 7}, {"d3dx9_43.dll::D3DXCreateTextureFromFileExA", 13},
            {"d3dx9_43.dll::D3DXCreateTextureFromFileInMemoryEx", 14}, {"d3dx9_43.dll::D3DXCreateCubeTextureFromFileExA", 12},
            {"d3dx9_43.dll::D3DXCreateEffectFromFileA", 6}, {"d3d9.dll::Direct3DCreate9", -2}, {"DINPUT8.dll::DirectInput8Create", 3},
            {"IDirectInput8A::CreateDevice", 1}, {"IDirectInput8W::CreateDevice", 1},
        };
        const auto it = com_outs.find(iface + "::" + m);
        return it == com_outs.end() ? -1 : it->second;
    }
    static std::vector<std::uint8_t> guest_bytes(std::uint64_t p, std::size_t n) {
        if (p == 0 || n == 0 || n > (64U << 20)) return {};
        const auto* b = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(p));
        return std::vector<std::uint8_t>(b, b + n);
    }
    static std::vector<std::uint8_t> guest_cstr(std::uint64_t p) {
        if (p == 0) return {};
        const std::string s = crt_detail::guest_string(p);
        return std::vector<std::uint8_t>(s.begin(), s.end());
    }
    void capture_data(d3dcap::Call& c, Obj* o) {
        using d3dcap::Data;
        const std::string& m = c.method;
        const std::uint64_t* a = c.args;
        auto arg = [&](int i, std::vector<std::uint8_t> b) {
            if (!b.empty()) c.data.push_back(Data{d3dcap::kTagArg + static_cast<std::uint32_t>(i), std::move(b)});
        };
        if (const int k = out_arg(c.iface, m); k >= 0 && a[k] != 0) {
            c.data.push_back(Data{d3dcap::kTagOut + static_cast<std::uint32_t>(k), guest_bytes(a[k], 8)});
        } else if (k == -2) {
            c.data.push_back(Data{d3dcap::kTagOut, guest_bytes(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&c.ret)), 8)});
        }
        if (c.iface == "IDirect3DDevice9") {
            if (m == "SetViewport") arg(0, guest_bytes(a[0], 24));
            else if (m == "SetScissorRect") arg(0, guest_bytes(a[0], 16));
            else if (m == "Clear") arg(1, guest_bytes(a[1], 16U * static_cast<std::uint32_t>(a[0])));
            else if (m == "StretchRect") {
                arg(1, guest_bytes(a[1], 16));
                arg(3, guest_bytes(a[3], 16));
            }
            else if (m == "SetTransform" || m == "MultiplyTransform") arg(1, guest_bytes(a[1], 64));
            else if (m == "SetClipPlane") arg(1, guest_bytes(a[1], 16));
            else if (m == "SetMaterial") arg(0, guest_bytes(a[0], 68));
            else if (m == "SetLight") arg(1, guest_bytes(a[1], 104));
            else if (m == "SetVertexShaderConstantF" || m == "SetPixelShaderConstantF" || m == "SetVertexShaderConstantI" ||
                     m == "SetPixelShaderConstantI") {
                arg(1, guest_bytes(a[1], 16U * static_cast<std::uint32_t>(a[2])));
            } else if (m == "SetVertexShaderConstantB" || m == "SetPixelShaderConstantB") {
                arg(1, guest_bytes(a[1], 4U * static_cast<std::uint32_t>(a[2])));
            } else if (m == "CreateVertexDeclaration" && a[0] != 0) {
                std::size_t n = 0;  // D3DVERTEXELEMENT9 (8 bytes) up to and with D3DDECL_END (Stream 0xFF)
                while (n < 64 && crt_detail::get<std::uint16_t>(a[0] + 8 * n) != 0xFF) ++n;
                arg(0, guest_bytes(a[0], 8 * (n + 1)));
            } else if ((m == "CreateVertexShader" || m == "CreatePixelShader") && a[0] != 0) {
                std::size_t n = 1;  // tokens up to and with the end token
                while (n < (1U << 16) && (crt_detail::get<std::uint32_t>(a[0] + 4 * (n - 1)) != 0x0000FFFFU)) ++n;
                arg(0, guest_bytes(a[0], 4 * n));
            } else if (m == "CreateDevice" || m == "Reset") {
                arg(m == "Reset" ? 0 : 4, guest_bytes(a[m == "Reset" ? 0 : 4], 64));  // D3DPRESENT_PARAMETERS
            }
        } else if (c.iface == "IDirect3D9" && m == "CreateDevice") {
            arg(4, guest_bytes(a[4], 64));
        } else if (c.iface == "ID3DXEffect" && o != nullptr) {
            // A handle that is not one this device gave out is a pointer to a name (D3DX allows it).
            const std::uint64_t h = a[0];
            const bool given = (h >= 0x7E000000ULL && h <= next_handle_) || (o->fx && o->fx->refs.count(h) != 0);
            // Methods whose first argument is a parameter, technique or pass handle.
            static const std::set<std::string> handle_first = {
                "SetValue", "SetBool", "SetBoolArray", "SetInt", "SetIntArray", "SetFloat", "SetFloatArray", "SetVector",
                "SetVectorArray", "SetMatrix", "SetMatrixArray", "SetMatrixTranspose", "SetMatrixTransposeArray",
                "SetMatrixPointerArray", "SetMatrixTransposePointerArray", "SetString", "SetTexture", "GetValue", "GetBool",
                "GetBoolArray", "GetInt", "GetIntArray", "GetFloat", "GetFloatArray", "GetVector", "GetVectorArray", "GetMatrix",
                "GetMatrixArray", "GetMatrixTranspose", "GetString", "GetTexture", "GetParameterDesc", "GetTechniqueDesc",
                "GetPassDesc", "SetTechnique", "GetPass", "GetPassByName", "ValidateTechnique", "FindNextValidTechnique",
                "IsParameterUsed", "GetAnnotation", "GetAnnotationByName", "GetParameterElement", "GetParameterByName",
                "GetParameterBySemantic", "GetParameter"};
            if (handle_first.count(m) != 0 && h >= 0x10000 && !given) {
                c.data.push_back(Data{d3dcap::kTagName, guest_cstr(h)});
            }
            if (m == "GetParameterByName" || m == "GetParameterBySemantic" || m == "GetPassByName") arg(1, guest_cstr(a[1]));
            else if (m == "GetTechniqueByName") arg(0, guest_cstr(a[0]));
            else if (m == "SetMatrix" || m == "SetMatrixTranspose") arg(1, guest_bytes(a[1], 64));
            else if (m == "SetVector") arg(1, guest_bytes(a[1], 16));
            else if (m == "SetValue") arg(1, guest_bytes(a[1], static_cast<std::uint32_t>(a[2])));
            else if (m == "SetFloatArray" || m == "SetIntArray" || m == "SetBoolArray") arg(1, guest_bytes(a[1], 4U * static_cast<std::uint32_t>(a[2])));
            else if (m == "SetVectorArray") arg(1, guest_bytes(a[1], 16U * static_cast<std::uint32_t>(a[2])));
            else if (m == "SetMatrixArray" || m == "SetMatrixTransposeArray") arg(1, guest_bytes(a[1], 64U * static_cast<std::uint32_t>(a[2])));
            else if (m == "Begin") arg(0, guest_bytes(a[0], 4));
        } else if (c.iface == "d3dx9_43.dll") {
            if (m == "D3DXCreateTextureFromFileExA" || m == "D3DXCreateCubeTextureFromFileExA" || m == "D3DXCreateEffectFromFileA") {
                arg(1, guest_cstr(a[1]));
            } else if (m == "D3DXCreateTextureFromFileInMemoryEx") {
                arg(1, guest_bytes(a[1], static_cast<std::uint32_t>(a[2])));
            }
        } else if ((c.iface == "IDirect3DVertexBuffer9" || c.iface == "IDirect3DIndexBuffer9") && o != nullptr) {
            if (m == "Lock") {
                capture_.locks[c.self] = {static_cast<std::uint32_t>(a[0]), static_cast<std::uint32_t>(a[1])};
            } else if (m == "Unlock") {
                // Only what changed since this buffer's last unlock: the game locks a 2.5 MB dynamic
                // buffer whole every frame and rewrites a small part of it (2026-11-22).
                std::vector<std::uint8_t>* mem = bytes(*o, 0);
                if (mem != nullptr) {
                    std::vector<std::uint8_t>& old = capture_.shadow[c.self];
                    if (old.size() != mem->size()) old.assign(mem->size(), 0);
                    std::size_t first = 0;
                    while (first < mem->size() && (*mem)[first] == old[first]) ++first;
                    std::size_t last = mem->size();
                    while (last > first && (*mem)[last - 1] == old[last - 1]) --last;
                    const auto off = static_cast<std::uint32_t>(first);
                    const auto n = static_cast<std::uint32_t>(last - first);
                    std::vector<std::uint8_t> b(8);
                    std::memcpy(b.data(), &off, 4);
                    std::memcpy(b.data() + 4, &n, 4);
                    b.insert(b.end(), mem->begin() + static_cast<std::ptrdiff_t>(first), mem->begin() + static_cast<std::ptrdiff_t>(last));
                    std::copy(mem->begin() + static_cast<std::ptrdiff_t>(first), mem->begin() + static_cast<std::ptrdiff_t>(last),
                              old.begin() + static_cast<std::ptrdiff_t>(first));
                    c.data.push_back(Data{d3dcap::kTagLocked, std::move(b)});
                }
            }
        } else if (m == "UnlockRect" && o != nullptr) {
            std::vector<std::uint8_t>* mem = nullptr;
            std::uint32_t index = 0;
            if (c.iface == "IDirect3DTexture9") {
                index = static_cast<std::uint32_t>(a[0]);
                mem = bytes(*o, index);
            } else if (c.iface == "IDirect3DCubeTexture9") {
                index = static_cast<std::uint32_t>(a[0]) * o->desc.levels + static_cast<std::uint32_t>(a[1]);
                mem = bytes(*o, index);
            } else if (c.iface == "IDirect3DSurface9") {
                mem = surface_memory(*o);
            }
            if (mem != nullptr) {
                std::vector<std::uint8_t> b(4);
                std::memcpy(b.data(), &index, 4);
                b.insert(b.end(), mem->begin(), mem->end());
                c.data.push_back(Data{d3dcap::kTagLocked, std::move(b)});
            }
        }
    }
    // Runs `m` and, when capturing, reports the call with its data.
    // `run` is taken as is (not a std::function: wrapping the per-call lambda allocated on every
    // D3D9 call, since its captures do not fit the small-object buffer).
    template <typename Run>
    void captured(const std::string& iface, const std::string& method, CpuState& s, Obj* o, std::uint64_t self, bool com_method,
                  Run&& run) {
        if (!on_call) {
            run();
            return;
        }
        d3dcap::Call c;
        c.iface = iface;
        c.method = method;
        c.self = self;
        for (int i = 0; i < 16; ++i) c.args[i] = win64_arg(s, com_method ? i + 1 : i);
        for (int i = 0; i < 3; ++i) std::memcpy(&c.xmm[i], s.xmm[i + 1], 4);
        run();
        c.ret = s.gpr[0];
        capture_data(c, o);
        on_call(c);
    }

    // --- helpers ---------------------------------------------------------------------------
    // Gives a parsed effect its handles (unique across effects) and starting values.
    void index_effect(EffectState& st) {
        const std::lock_guard<std::mutex> lock(m_);
        const fx::Effect& e = st.effect;
        st.ref_base = next_handle_ + 0x10;
        auto next = [&](int kind, std::uint32_t a, std::uint32_t b) {
            next_handle_ += 0x10;
            st.refs[next_handle_] = EffectState::Ref{kind, a, b};
            st.ref_list.push_back(EffectState::Ref{kind, a, b});
            return next_handle_;
        };
        for (std::uint32_t i = 0; i < e.parameters.size(); ++i) {
            st.params.push_back(next(0, i, 0));
            st.values.push_back(e.parameters[i].value);
            st.textures.push_back(0);
        }
        for (std::uint32_t t = 0; t < e.techniques.size(); ++t) {
            st.techniques.push_back(next(1, t, 0));
            st.passes.emplace_back();
            for (std::uint32_t p = 0; p < e.techniques[t].passes.size(); ++p) st.passes.back().push_back(next(2, t, p));
        }
    }
    // A D3DXHANDLE of `kind`: one this effect gave out, else (as D3DX allows) a pointer to a name.
    // Returns the index (parameter or technique), or -1.
    static long resolve(const EffectState& st, std::uint64_t h, int kind) {
        if (h == 0) return -1;
        if (h >= st.ref_base && ((h - st.ref_base) & 0xFU) == 0U) {
            const std::uint64_t k = (h - st.ref_base) >> 4U;
            if (k < st.ref_list.size()) return st.ref_list[k].kind == kind ? static_cast<long>(st.ref_list[k].a) : -1;
        }
        const auto it = st.refs.find(h);
        if (it != st.refs.end()) return it->second.kind == kind ? static_cast<long>(it->second.a) : -1;
        if (h < 0x10000) return -1;  // neither a handle nor a plausible pointer
        const std::string name = crt_detail::guest_string(h);
        if (kind == 0) {
            for (std::size_t i = 0; i < st.effect.parameters.size(); ++i) {
                if (st.effect.parameters[i].type.name == name) return static_cast<long>(i);
            }
        } else if (kind == 1) {
            for (std::size_t i = 0; i < st.effect.techniques.size(); ++i) {
                if (st.effect.techniques[i].name == name) return static_cast<long>(i);
            }
        }
        return -1;
    }
    // Copies `n` bytes into a parameter's value, as far as the value reaches.
    // `el`: 0 for the whole parameter, k + 1 for its element k (`resolve_param`); the bytes go
    // from that element on.
    static void set_value(EffectState& st, long i, std::uint32_t el, const void* src, std::size_t n) {
        if (i < 0 || src == nullptr) return;
        const std::size_t offset = element_offset(st, i, el);
        if (st.inst) {
            st.inst->set_param_bytes(static_cast<int>(i), src, n, offset);
            return;
        }
        std::vector<std::uint8_t>& v = st.values[static_cast<std::size_t>(i)];
        if (offset >= v.size() && !v.empty()) return;
        const std::size_t count = v.empty() ? 0 : std::min(n, v.size() - offset);
        if (count != 0) std::memcpy(v.data() + offset, src, count);  // samplers have no plain value
    }
    static std::size_t element_offset(const EffectState& st, long i, std::uint32_t el) {
        if (el == 0) return 0;
        const auto& vals = st.inst ? st.inst->values : st.values;
        const std::size_t whole = vals[static_cast<std::size_t>(i)].size();
        const std::uint32_t n = st.effect.parameters[static_cast<std::size_t>(i)].type.count();
        return n == 0 ? whole : (whole / n) * (el - 1U);
    }
    // A parameter handle, or a name (D3DX accepts one in place of a handle), with its element:
    // `el` 0 for the whole parameter, k + 1 for "name[k]" or an element handle. -1 when none.
    // WSE2 sets the bones of a mesh that uses few of them one at a time through
    // "matWorldArray[%d]" handles; without them those bones kept the previous draw's matrices.
    static long resolve_param(const EffectState& st, std::uint64_t h, std::uint32_t& el) {
        el = 0;
        if (h == 0) return -1;
        if (h >= st.ref_base && ((h - st.ref_base) & 0xFU) == 0U) {
            const std::uint64_t k = (h - st.ref_base) >> 4U;
            if (k < st.ref_list.size()) return st.ref_list[k].kind == 0 ? static_cast<long>(st.ref_list[k].a) : -1;
        }
        if (const auto it = st.refs.find(h); it != st.refs.end()) {
            if (it->second.kind != 0) return -1;
            el = it->second.b;
            return static_cast<long>(it->second.a);
        }
        if (h < 0x10000) return -1;
        return find_by_name(st, crt_detail::guest_string(h), el);
    }
    static long find_by_name(const EffectState& st, const std::string& full, std::uint32_t& el) {
        el = 0;
        std::string name = full;
        long index = -1;
        if (const std::size_t open = full.find('['); open != std::string::npos && full.back() == ']') {
            name = full.substr(0, open);
            char* end = nullptr;
            const unsigned long k = std::strtoul(full.c_str() + open + 1, &end, 10);
            if (end == nullptr || *end != ']') return -1;
            index = static_cast<long>(k);
        }
        for (std::size_t i = 0; i < st.effect.parameters.size(); ++i) {
            const fx::TypeDef& td = st.effect.parameters[i].type;
            if (td.name != name) continue;
            if (index < 0) return static_cast<long>(i);
            if (td.elements == 0 || static_cast<std::uint32_t>(index) >= td.elements) return -1;
            el = static_cast<std::uint32_t>(index) + 1U;
            return static_cast<long>(i);
        }
        return -1;
    }
    // The handle of element `k` of parameter `i` (made once, then the same one).
    std::uint64_t element_handle(EffectState& st, long i, std::uint32_t k) {
        const std::uint64_t key = (static_cast<std::uint64_t>(i) << 32U) | k;
        const std::lock_guard<std::mutex> lock(m_);
        if (const auto it = st.element_handles.find(key); it != st.element_handles.end()) return it->second;
        next_handle_ += 0x10;
        st.refs[next_handle_] = EffectState::Ref{0, static_cast<std::uint32_t>(i), k + 1U};
        st.element_handles[key] = next_handle_;
        return next_handle_;
    }
    static std::uint32_t size_or(std::uint64_t v, std::uint32_t fallback) {
        const auto x = static_cast<std::uint32_t>(v);
        return x == 0 || x == kD3dxDefault || x == 0xFFFFFFFEU ? fallback : x;  // D3DX_DEFAULT, D3DX_DEFAULT_NONPOW2
    }
    static bool iid_is(std::uint64_t riid, const com::Interface& i) {
        return std::memcmp(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(riid)), i.iid, 16) == 0;
    }
    static bool is_dxt(std::uint32_t f) { return f >= 0x31545844U && f <= 0x35545844U && (f & 0xFFFFFF) == 0x545844; }
    static std::uint32_t bytes_per_pixel(std::uint32_t f) {
        switch (f) {
        case 28: case 50: case 41: return 1;                               // A8 L8 P8
        case 23: case 24: case 25: case 26: case 51: case 80: case 111: return 2;  // 565 555 1555 4444 A8L8 D16 R16F
        case 36: case 113: case 115: return 8;                              // A16B16G16R16 A16B16G16R16F G32R32F
        case 116: return 16;                                               // A32B32G32R32F
        default: return 4;
        }
    }
    static std::uint32_t pitch_of(std::uint32_t f, std::uint32_t w) {
        if (is_dxt(f)) return std::max<std::uint32_t>(1, (w + 3) / 4) * (f == 0x31545844U ? 8 : 16);
        return std::max<std::uint32_t>(1, w) * bytes_per_pixel(f);
    }
    static std::uint32_t rows_of(std::uint32_t f, std::uint32_t h) { return is_dxt(f) ? std::max<std::uint32_t>(1, (h + 3) / 4) : std::max<std::uint32_t>(1, h); }
    static std::uint32_t level_dim(std::uint32_t v, std::uint32_t level) { return std::max<std::uint32_t>(1, v >> level); }
    static Desc texture_desc(std::uint32_t w, std::uint32_t h, std::uint32_t depth, std::uint32_t levels, std::uint32_t fmt,
                             std::uint32_t usage, std::uint32_t pool) {
        Desc d;
        d.width = std::max<std::uint32_t>(1, w);
        d.height = std::max<std::uint32_t>(1, h);
        d.depth = std::max<std::uint32_t>(1, depth);
        std::uint32_t full = 1;
        for (std::uint32_t m = std::max(std::max(d.width, d.height), d.depth); m > 1; m >>= 1) ++full;
        d.levels = levels == 0 || levels == kD3dxDefault || levels > full ? full : levels;
        d.format = fmt;
        d.usage = usage;
        d.pool = pool;
        return d;
    }

    // Reports a method's first call (`on_first_call`). It runs on every call of hot methods
    // (DrawIndexedPrimitive, the shader constants, effect passes, buffer Unlock), where it built a
    // std::string, took the lock and searched `seen_` each time. Now a name already reported is
    // found by its address in `seen_fast_` without a lock or an allocation (string literals and
    // the per-method names the tables hold do not move); a miss takes the old path, which still
    // decides by content, so the address table is only a cache.
    void first_call(const char* name) {
        const auto key = reinterpret_cast<std::uintptr_t>(name);
        std::size_t h = (key >> 4) & (kSeenFastSlots - 1U);
        for (std::size_t i = 0; i < kSeenFastSlots; ++i, h = (h + 1U) & (kSeenFastSlots - 1U)) {
            const std::uintptr_t v = seen_fast_[h].load(std::memory_order_acquire);
            if (v == key) return;
            if (v == 0U) break;
        }
        bool first = false;
        {
            const std::lock_guard<std::mutex> lock(m_);
            first = seen_.insert(name).second;
        }
        // Remember the address (first free slot; never removed, so probing stays valid).
        h = (key >> 4) & (kSeenFastSlots - 1U);
        for (std::size_t i = 0; i < kSeenFastSlots; ++i, h = (h + 1U) & (kSeenFastSlots - 1U)) {
            std::uintptr_t expected = 0U;
            if (seen_fast_[h].compare_exchange_strong(expected, key, std::memory_order_acq_rel) || expected == key) break;
        }
        if (first && on_first_call) on_first_call(name);
    }
    void first_call(const std::string& name) { first_call(name.c_str()); }

    // `on_fx_note` support: texture file names by object, and the (effect, technique, target,
    // bound textures) sets already reported.
    void note_texture_name(std::uint64_t out_ptr, const std::string& file) {
        if (!on_fx_note || out_ptr == 0) return;
        const std::uint64_t id = crt_detail::get<std::uint64_t>(out_ptr);
        if (id == 0 || obj(id) == nullptr) return;
        std::string name = file;
        if (const auto cut = name.find_last_of("\\/"); cut != std::string::npos) name.erase(0, cut + 1);
        const std::lock_guard<std::mutex> lock(fx_note_m_);
        if (fx_noted_.size() >= kFxNotes) return;
        tex_names_[id] = std::move(name);
    }
    void note_fx_pass(const EffectState& fx, const D3d9DrawState& draw) {
        std::string line;
        {
            const std::lock_guard<std::mutex> lock(fx_note_m_);
            if (fx_noted_.size() >= kFxNotes) return;
            std::uint64_t bound = 1469598103934665603ULL;  // FNV-1a over the bound texture objects
            for (const std::uint64_t t : draw.textures) bound = (bound ^ t) * 1099511628211ULL;
            if (!fx_noted_.emplace(&fx, fx.current, draw.render_target, bound).second) return;
            auto size_of = [this](std::uint64_t id) {
                const Obj* so = obj(id);
                return so == nullptr ? std::string("?") : std::to_string(so->desc.width) + "x" + std::to_string(so->desc.height);
            };
            line = "fx pass: ";
            line += fx.current < fx.effect.techniques.size() ? fx.effect.techniques[fx.current].name : std::string("?");
            line += " rt=" + (draw.render_target == 0 ? std::string("screen") : size_of(draw.render_target));
            for (std::size_t i = 0; i < draw.textures.size(); ++i) {
                const std::uint64_t t = draw.textures[i];
                if (t == 0) continue;
                const auto it = tex_names_.find(t);
                line += " s" + std::to_string(i) + "=" + (it != tex_names_.end() ? it->second : "(" + size_of(t) + ")");
            }
            line += "\n";
            if (fx_noted_.size() >= kFxNotes) tex_names_.clear();
        }
        on_fx_note(line);
    }

    // A guest object: 64 bytes whose first word is the vtable of `kind`.
    std::uint64_t create(Kind kind, int variant = 0, Desc desc = {}, std::uint64_t parent = 0, bool child = false) {
        auto mem = std::make_unique<std::uint8_t[]>(64);
        std::memset(mem.get(), 0, 64);
        const auto addr = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mem.get()));
        const std::uint64_t vt = vtable_of(kind, variant);
        std::memcpy(mem.get(), &vt, 8);
        auto o = std::make_unique<Obj>();
        o->kind = kind;
        o->variant = variant;
        o->desc = desc;
        o->parent = parent;
        o->child = child;
        if (kind == Kind::texture || kind == Kind::cube || kind == Kind::volume) {
            const std::uint32_t faces = kind == Kind::cube ? 6 : 1;
            for (std::uint32_t f = 0; f < faces; ++f) {
                for (std::uint32_t l = 0; l < desc.levels; ++l) {
                    const std::uint32_t w = level_dim(desc.width, l), h = level_dim(desc.height, l), dd = level_dim(desc.depth, l);
                    o->sizes.push_back(static_cast<std::size_t>(pitch_of(desc.format, w)) * rows_of(desc.format, h) * dd);
                }
            }
        } else if (kind == Kind::surface && !child) {
            o->sizes.push_back(static_cast<std::size_t>(pitch_of(desc.format, desc.width)) * rows_of(desc.format, desc.height));
        } else if (kind == Kind::vbuffer || kind == Kind::ibuffer) {
            o->sizes.push_back(desc.size);
        }
        o->memory.resize(o->sizes.size());
        if (kind == Kind::device) {
            auto ds = std::make_unique<DeviceState>();
            o->dev_state = ds.get();
            devices_[addr] = std::move(ds);
        } else if (parent != 0) {
            if (Obj* po = obj(parent); po != nullptr) o->dev_state = po->dev_state;
        }
        const std::lock_guard<std::mutex> lock(m_);
        blocks_.push_back(std::move(mem));
        index_.insert(addr, o.get());
        objs_[addr] = std::move(o);
        return addr;
    }
    // Every COM call looks its object up; this read takes no lock (`ObjIndex`).
    Obj* obj(std::uint64_t addr) const noexcept { return index_.find(addr); }
    std::uint32_t out_object(std::uint64_t out, Kind kind, const Desc& d, std::uint64_t parent = 0) {
        if (out == 0) return kD3dErrInvalidCall;
        crt_detail::put<std::uint64_t>(out, create(kind, 0, d, parent));
        return kD3dOk;
    }
    void add_ref(std::uint64_t addr) {
        if (Obj* o = obj(addr)) ++o->refs;
    }
    // Hands `addr` out through `out` with a reference, as Get* methods do.
    static void put_ref(D3d9& self, std::uint64_t out, std::uint64_t addr) {
        if (out == 0) return;
        if (addr != 0) self.add_ref(addr);
        crt_detail::put<std::uint64_t>(out, addr);
    }
    // A surface of `parent` for memory entry `index` (made once).
    std::uint64_t child_surface(std::uint64_t parent, std::uint64_t index) {
        Obj* p = obj(parent);
        if (p == nullptr || index >= p->sizes.size()) return 0;
        {
            const std::lock_guard<std::mutex> lock(m_);
            const auto it = p->children.find(index);
            if (it != p->children.end()) return it->second;
        }
        const std::uint32_t level = static_cast<std::uint32_t>(index % p->desc.levels);
        Desc d = p->desc;
        d.width = level_dim(p->desc.width, level);
        d.height = level_dim(p->desc.height, level);
        d.levels = 1;
        const std::uint64_t s = create(Kind::surface, 0, d, parent, true);
        Obj* so = obj(s);
        so->memory_index = index;
        if (backend != nullptr) {
            const std::uint32_t face = static_cast<std::uint32_t>(index / std::max<std::uint32_t>(1U, p->desc.levels));
            backend->create_surface(s, d.width, d.height, p->desc.format, p->desc.usage, parent, face, level);
        }
        const std::lock_guard<std::mutex> lock(m_);
        p->children[index] = s;
        return s;
    }
    // Static vertex/index buffers the game has not locked for `kColdBufferFrames`: the shim's copy
    // of their bytes is freed (the backend has them; a later Lock reads them back). They were
    // 160-225 MB of a battle, written once at load and then only swapped out (2026-12-09).
    static constexpr std::uint64_t kColdBufferFrames = 300U;
    void drop_cold_buffer_copies() {
        if (backend == nullptr || on_call || !backend->can_read_buffers()) return;
        const std::lock_guard<std::mutex> lock(m_);
        for (auto& [addr, op] : objs_) {
            (void)addr;
            Obj& o = *op;
            if ((o.kind != Kind::vbuffer && o.kind != Kind::ibuffer) || (o.desc.usage & 0x200U) != 0U ||
                o.locked || o.cpu_dropped || o.memory.empty() || o.memory[0].capacity() == 0U ||
                frames_ - o.unlock_frame < kColdBufferFrames) {
                continue;
            }
            std::vector<std::uint8_t>().swap(o.memory[0]);
            o.cpu_dropped = true;
        }
    }
    // A write Lock of part of a static write-only vertex buffer gets just those bytes: with a copy
    // of the whole buffer, the 12 MB mesh pools WSE2 keeps adding to held 144-164 MB through a
    // battle. Its only such writer (rglVertexBuffer::write, 1.1.5.6 to 1.1.5.9) fills the whole
    // range with one memmove and never reads it. (Its index and instancing buffers are
    // dynamic: mapped directly, no copy either.)
    [[nodiscard]] bool locks_range_only(const Obj& o, std::uint32_t off, std::uint32_t size, std::uint32_t flags) const {
        return backend != nullptr && !on_call && backend->can_read_buffers() && o.kind == Kind::vbuffer &&
               (o.desc.usage & 0x208U) == 0x8U && (flags & 0x10U) == 0U && size != 0U && off < o.desc.size &&
               size <= o.desc.size - off && !o.memory.empty() && o.memory[0].empty();
    }
    // A Lock of a buffer whose copy was dropped: its bytes back from the backend (zeros if it
    // cannot, counted, so the report shows it).
    void refill_buffer_copy(Obj& o, std::uint64_t self, std::vector<std::uint8_t>& mem) {
        o.cpu_dropped = false;
        buffer_refills_.fetch_add(1U, std::memory_order_relaxed);
        std::vector<std::uint8_t> got;
        if (backend != nullptr && backend->read_buffer(self, got)) {
            std::memcpy(mem.data(), got.data(), std::min(mem.size(), got.size()));
        } else {
            buffer_refill_failures_.fetch_add(1U, std::memory_order_relaxed);
        }
    }

    // Memory entry `i` of `o`, allocated on first use (a texture's levels cost memory only once locked).
    std::vector<std::uint8_t>* bytes(Obj& o, std::size_t i) {
        const std::lock_guard<std::mutex> lock(m_);
        if (i >= o.sizes.size()) return nullptr;
        if (o.memory[i].size() != o.sizes[i]) o.memory[i].assign(o.sizes[i], 0);
        return &o.memory[i];
    }
    std::vector<std::uint8_t>* surface_memory(Obj& o) {
        if (o.child) {
            Obj* p = obj(o.parent);
            return p != nullptr ? bytes(*p, o.memory_index) : nullptr;
        }
        return bytes(o, 0);
    }
    // Applies a state mutation to both the legacy query mirrors and `DeviceState::draw`.
    static void apply_sb_op(DeviceState& st, const SbOp& op) {
        switch (op.kind) {
        case SbOpKind::rs:
            st.render[op.a] = op.b;
            if (op.a < st.draw.rs.size() && st.draw.rs[op.a] != op.b) {
                st.draw.rs[op.a] = op.b;
                if (op.a != 24U && op.a != 174U && op.a != 193U && st.draw.pipeline_gen != 0U) {
                    ++st.draw.pipeline_gen;
                }
            }
            break;
        case SbOpKind::sampler:
            st.sampler[op.a * 64U + op.b] = op.c;
            if (op.a < st.draw.samplers.size() && st.draw.samplers[op.a].set(op.b, op.c)) {
                if (st.draw.sampler_gen != 0U) ++st.draw.sampler_gen;
            }
            break;
        case SbOpKind::texture:
            st.textures[op.a] = op.obj;
            if (op.a < st.draw.textures.size()) st.draw.textures[op.a] = op.obj;
            break;
        case SbOpKind::decl:
            st.decl = op.obj;
            if (st.draw.decl != op.obj) {
                st.draw.decl = op.obj;
                if (st.draw.pipeline_gen != 0U) ++st.draw.pipeline_gen;
            }
            break;
        case SbOpKind::vs:
            st.vs = op.obj;
            if (st.draw.vs != op.obj) {
                st.draw.vs = op.obj;
                if (st.draw.pipeline_gen != 0U) ++st.draw.pipeline_gen;
            }
            break;
        case SbOpKind::ps:
            st.ps = op.obj;
            if (st.draw.ps != op.obj) {
                st.draw.ps = op.obj;
                if (st.draw.pipeline_gen != 0U) ++st.draw.pipeline_gen;
            }
            break;
        case SbOpKind::indices:
            st.indices = op.obj;
            st.draw.indices = op.obj;
            break;
        case SbOpKind::stream:
            st.streams[op.a] = {op.obj, op.b, op.c};
            if (op.a < st.draw.streams.size()) {
                D3d9StreamBinding& sb = st.draw.streams[op.a];
                const bool present_changed = (sb.buffer != 0U) != (op.obj != 0U);
                const bool stride_changed = sb.stride != op.c;
                sb.buffer = op.obj;
                sb.offset = op.b;
                sb.stride = op.c;
                if (op.obj != 0U) st.draw.stream_mask |= static_cast<std::uint16_t>(1U << op.a);
                else st.draw.stream_mask &= static_cast<std::uint16_t>(~(1U << op.a));
                if ((present_changed || stride_changed) && st.draw.pipeline_gen != 0U) {
                    ++st.draw.pipeline_gen;
                }
            }
            break;
        case SbOpKind::stream_freq:
            if (op.a < st.draw.streams.size() && st.draw.streams[op.a].freq != op.b) {
                st.draw.streams[op.a].freq = op.b;
                if (st.draw.pipeline_gen != 0U) ++st.draw.pipeline_gen;
            }
            break;
        }
    }
    // Vertices (or indices) a primitive count of `type` takes: list, strip and fan.
    static std::uint64_t prim_vertices(std::uint32_t type, std::uint32_t count) {
        const std::uint64_t n = count;
        switch (type) {
        case 1: return n;                               // D3DPT_POINTLIST
        case 2: return n * 2ULL;                        // D3DPT_LINELIST
        case 3: return n == 0U ? 0ULL : n + 1ULL;       // D3DPT_LINESTRIP
        case 4: return n * 3ULL;                        // D3DPT_TRIANGLELIST
        case 5: case 6: return n == 0U ? 0ULL : n + 2ULL;  // TRIANGLESTRIP, TRIANGLEFAN
        default: return 0ULL;
        }
    }
    static constexpr std::uint64_t kMaxUpBytes = 16U << 20U;  // more than any real call
    // Copies `n` bytes of the game's at `src` into the DrawPrimitiveUP vertex (or index) buffer,
    // made larger when needed; DISCARD, as draws queued earlier still read the last call's.
    void up_upload(bool index, std::uint64_t src, std::uint32_t n, std::uint32_t idx_fmt) {
        std::uint32_t& size = index ? up_index_size_ : up_vertex_size_;
        const std::uint64_t id = index ? kUpIndices : kUpVertices;
        if (size < n || (index && up_index_fmt_ != idx_fmt)) {
            if (size != 0U) backend->destroy_buffer(id);
            size = std::max<std::uint32_t>(std::bit_ceil(n), 64U * 1024U);
            backend->create_buffer(id, index, size, true, index ? idx_fmt : 0U);
            if (index) up_index_fmt_ = idx_fmt;
        }
        backend->update_buffer(
            id, 0U, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(src)), n),
            0x2000U);  // D3DLOCK_DISCARD
    }
    // After a ...UP draw stream 0 (and the indices) are unset, as D3D9 does.
    static void up_unbind(DeviceState& st, bool indices) {
        apply_sb_op(st, SbOp{SbOpKind::stream, 0U, 0U, 0U, 0U});
        if (indices) apply_sb_op(st, SbOp{SbOpKind::indices, 0U, 0U, 0U, 0U});
    }
    static void record_or_apply_sb(DeviceState& st, const SbOp& op) {
        if (st.recording_sb) {
            st.open_sb.push_back(op);
        } else {
            apply_sb_op(st, op);
        }
    }

    // The back buffer, the automatic depth surface and the swap chain, from D3DPRESENT_PARAMETERS
    // (BackBufferWidth Height Format Count ... EnableAutoDepthStencil@44 AutoDepthStencilFormat@48).
    void reset_buffers(std::uint64_t device, DeviceState& st, bool is_reset = false) {
        auto u32 = [&](std::size_t off) {
            std::uint32_t v = 0;
            if (off + 4 <= st.present.size()) std::memcpy(&v, st.present.data() + off, 4);
            return v;
        };
        Desc d;
        d.width = u32(0) != 0 ? u32(0) : static_cast<std::uint32_t>(cfg_.width);
        d.height = u32(4) != 0 ? u32(4) : static_cast<std::uint32_t>(cfg_.height);
        d.format = u32(8) != 0 ? u32(8) : kD3dFmtX8R8G8B8;
        d.usage = 1;  // D3DUSAGE_RENDERTARGET
        st.backbuffer = create(Kind::surface, 0, d, device);
        const std::uint32_t depth_fmt = u32(44) != 0 ? u32(48) : kD3dFmtD24S8;
        if (u32(44) != 0) {
            Desc z = d;
            z.format = depth_fmt;
            z.usage = 2;  // D3DUSAGE_DEPTHSTENCIL
            st.depth = create(Kind::surface, 0, z, device);
        }
        if (st.swapchain == 0) st.swapchain = create(Kind::swapchain, 0, {}, device);
        const float zr[2] = {0.0F, 1.0F};
        st.viewport = {0, 0, d.width, d.height, 0, 0};
        std::memcpy(&st.viewport[4], zr, 8);
        st.scissor = {0, 0, static_cast<std::int32_t>(d.width), static_cast<std::int32_t>(d.height)};
        const std::uint64_t next_vs_gen = st.draw.vs_const_gen + 1U;
        const std::uint64_t next_ps_gen = st.draw.ps_const_gen + 1U;
        const std::uint64_t next_smp_gen = st.draw.sampler_gen + 1U;
        const std::uint64_t next_pip_gen = st.draw.pipeline_gen + 1U;
        st.draw.reset_defaults();
        st.draw.vs_const_gen = next_vs_gen;
        st.draw.ps_const_gen = next_ps_gen;
        st.draw.sampler_gen = next_smp_gen;
        st.draw.pipeline_gen = next_pip_gen;
        st.draw.stream_mask = 0U;
        st.draw.viewport = {0, 0, d.width, d.height, 0.0F, 1.0F};
        st.draw.scissor = {0, 0, static_cast<std::int32_t>(d.width), static_cast<std::int32_t>(d.height)};
        if (input_hub != nullptr) {
            input_hub->set_screen_size(static_cast<int>(d.width), static_cast<int>(d.height));
        }
        if (backend != nullptr) {
            if (is_reset) {
                (void)backend->reset(d.width, d.height, d.format, depth_fmt);
            } else {
                (void)backend->init(d.width, d.height, d.format, depth_fmt);
            }
        }
    }
    // CreateRenderTarget / CreateDepthStencilSurface (w, h, fmt, ms, msq, flag, pp, sh) and
    // CreateOffscreenPlainSurface (w, h, fmt, pool, pp, sh); `which`: 0 offscreen, 1 target, 2 depth.
    std::uint32_t plain_surface(CpuState& s, std::uint64_t device, int out, int which) {
        Desc d;
        d.width = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(win64_arg(s, 1)));
        d.height = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(win64_arg(s, 2)));
        d.format = static_cast<std::uint32_t>(win64_arg(s, 3));
        d.usage = which == 1 ? 1U : which == 2 ? 2U : 0U;
        d.pool = which == 0 ? static_cast<std::uint32_t>(win64_arg(s, 4)) : 0U;
        if (which != 0) d.ms = static_cast<std::uint32_t>(win64_arg(s, 4));
        const std::uint64_t out_ptr = win64_arg(s, out);
        // A multisample type the device does not offer (CheckDeviceMultiSampleType said so).
        if (d.ms == 1U || (d.ms > 1U && (backend == nullptr || !backend->supports_multisample(d.format, d.ms)))) {
            if (out_ptr != 0) crt_detail::put<std::uint64_t>(out_ptr, 0);
            return kD3dErrInvalidCall;
        }
        const std::uint32_t hr = out_object(out_ptr, Kind::surface, d, device);
        if (hr == kD3dOk && backend != nullptr && which != 0) {
            backend->create_surface(crt_detail::get<std::uint64_t>(out_ptr), d.width, d.height, d.format, d.usage, 0, 0, 0,
                                    d.ms > 1U ? d.ms : 1U);
        }
        return hr;
    }
    // D3DSURFACE_DESC: Format Type Usage Pool MultiSampleType MultiSampleQuality Width Height.
    static void put_surface_desc(std::uint64_t p, const Desc& d, std::uint32_t type) {
        if (p == 0) return;
        const std::uint32_t v[8] = {d.format, type, d.usage, d.pool, d.ms, 0, d.width, d.height};
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p)), v, sizeof(v));
    }
    // D3DLOCKED_RECT { INT Pitch; void* pBits } at a rectangle's top-left.
    static std::uint32_t lock_rect(std::uint64_t locked, std::vector<std::uint8_t>* mem, std::uint32_t fmt, std::uint32_t w,
                                   std::uint64_t rect) {
        if (locked == 0 || mem == nullptr) return kD3dErrInvalidCall;
        const std::uint32_t pitch = pitch_of(fmt, w);
        std::size_t off = 0;
        if (rect != 0) {
            const auto l = static_cast<std::uint32_t>(crt_detail::get<std::int32_t>(rect));
            const auto t = static_cast<std::uint32_t>(crt_detail::get<std::int32_t>(rect + 4));
            off = is_dxt(fmt) ? static_cast<std::size_t>(t / 4) * pitch + (l / 4) * (fmt == 0x31545844U ? 8 : 16)
                              : static_cast<std::size_t>(t) * pitch + static_cast<std::size_t>(l) * bytes_per_pixel(fmt);
            if (off >= mem->size()) off = 0;
        }
        crt_detail::put<std::int32_t>(locked, static_cast<std::int32_t>(pitch));
        crt_detail::put<std::uint64_t>(locked + 8, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mem->data() + off)));
        return kD3dOk;
    }

    // A DDS file with the DX10 header extension (fourcc "DX10"): D3DX9 reads none of them, whatever
    // the DXGI format, and fails with D3DXERR_INVALIDDATA (d3dx9_43 on Windows 10, 2026-12-08:
    // a BC7 one and a BC1 one). World of Vasnar's sky exposure maps (skybox_*_exp.dds) are BC7
    // in such files; the game gets no texture there on Windows.
    static bool dds_dx10(const std::vector<std::uint8_t>& b) {
        return b.size() >= 128 && std::memcmp(b.data(), "DDS ", 4) == 0 && std::memcmp(b.data() + 84, "DX10", 4) == 0;
    }
    // The header of a DDS file (size, format, levels); other formats default to 256 x 256 ARGB.
    static Image parse_image(const std::vector<std::uint8_t>& b) {
        Image img;
        if (b.size() >= 128 && std::memcmp(b.data(), "DDS ", 4) == 0) {
            auto u32 = [&](std::size_t off) {
                std::uint32_t v = 0;
                std::memcpy(&v, b.data() + off, 4);
                return v;
            };
            img.height = std::max<std::uint32_t>(1, u32(12));
            img.width = std::max<std::uint32_t>(1, u32(16));
            img.depth = (u32(8) & 0x800000U) != 0 ? std::max<std::uint32_t>(1, u32(24)) : 1;  // DDSD_DEPTH
            img.levels = std::max<std::uint32_t>(1, u32(28));
            const std::uint32_t pf_flags = u32(80);
            if ((pf_flags & 4) != 0) {  // DDPF_FOURCC
                img.format = u32(84);
            } else {
                const std::uint32_t bits = u32(88);
                img.format = bits == 32 ? ((pf_flags & 1) != 0 ? kD3dFmtA8R8G8B8 : kD3dFmtX8R8G8B8)
                             : bits == 16 ? 23 : bits == 8 ? 50 : kD3dFmtA8R8G8B8;
            }
            img.file_format = 4;  // D3DXIFF_DDS
            if ((u32(112) & 0x200U) != 0) img.type = 5;  // DDSCAPS2_CUBEMAP -> D3DRTYPE_CUBETEXTURE
            if (img.depth > 1) img.type = 4;
        }
        return img;
    }
    // D3DXIMAGE_INFO: Width Height Depth MipLevels Format ResourceType ImageFileFormat.
    static void put_image_info(std::uint64_t p, const Image& img) {
        if (p == 0) return;
        const std::uint32_t v[7] = {img.width, img.height, img.depth, img.levels, img.format, img.type, img.file_format};
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p)), v, sizeof(v));
    }
    // D3DX_SKIP_DDS_MIP_LEVELS(n, filter) in a MipFilter argument (bits 26-30): leave out the top
    // `n` levels of a DDS file. WSE2 asks for 7 for the small stand-in of an on-demand texture
    // and for 3 - texture quality otherwise (`rglTexture::initDeviceObjects`, 0x140318562-
    // 0x1403185dc). D3DX_DEFAULT is a plain filter, not 31 levels.
    static std::uint32_t dds_skip_levels(std::uint64_t mip_filter) {
        const auto f = static_cast<std::uint32_t>(mip_filter);
        return f == kD3dxDefault ? 0U : (f >> 26) & 0x1FU;
    }
    // The MipLevels argument: D3DX_DEFAULT (0) a full chain, D3DX_FROM_FILE (-3) as many as the
    // file has after the skipped ones. -2 (D3DX_DEFAULT_NONPOW2) was read as the file's count
    // before and still is.
    static std::uint32_t mip_levels(std::uint32_t mips, const Image& img, std::uint32_t skip) {
        if (mips == kD3dxDefault) return 0;
        if (mips == 0xFFFFFFFDU || mips == 0xFFFFFFFEU) return img.levels > skip ? img.levels - skip : 1;
        return mips;
    }
    // A DDS file without its top `skip` levels (every face): what D3DX loads for a skipping
    // MipFilter. At least one level stays, and a block-compressed file keeps a top level of at
    // least 4x4 where it had one. `skip` comes back as the levels left out (0: `b` as it is, for
    // a file that is not a plain 2D or cube DDS).
    static std::vector<std::uint8_t> skip_dds_levels(const std::vector<std::uint8_t>& b, std::uint32_t& skip) {
        wse::asset::DdsImageView v;
        const auto bytes = std::span<const std::byte>(reinterpret_cast<const std::byte*>(b.data()), b.size());
        if (!wse::asset::parse_dds(bytes, v) || v.mip_count < 2 || (v.is_cubemap && v.face_count != 6) ||
            v.slices.size() != static_cast<std::size_t>(v.face_count) * v.mip_count || (u32_at(b, 8) & 0x800000U) != 0) {
            skip = 0;  // DDSD_DEPTH: a volume
            return {};
        }
        using F = wse::asset::DdsFormat;
        const bool blocks = v.format == F::BC1_UNORM || v.format == F::BC2_UNORM || v.format == F::BC3_UNORM ||
                            v.format == F::BC4_UNORM || v.format == F::BC5_UNORM;
        skip = std::min(skip, v.mip_count - 1U);
        while (blocks && skip > 0 && ((v.width >> skip) < 4U || (v.height >> skip) < 4U) && v.width >= 4U && v.height >= 4U) --skip;
        if (skip == 0) return {};
        const std::size_t header = v.has_dx10_header ? 148U : 128U;
        std::vector<std::uint8_t> out(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(header));
        const wse::asset::DdsMipSlice& top = v.slices[skip];
        auto put32 = [&](std::size_t off, std::uint32_t x) { std::memcpy(out.data() + off, &x, 4); };
        put32(12, std::max<std::uint32_t>(1, v.height >> skip));
        put32(16, std::max<std::uint32_t>(1, v.width >> skip));
        put32(28, v.mip_count - skip);
        const std::uint32_t flags = u32_at(b, 8);
        if ((flags & 0x80000U) != 0) put32(20, static_cast<std::uint32_t>(top.data.size()));  // DDSD_LINEARSIZE
        else if ((flags & 0x8U) != 0) put32(20, top.row_pitch);                               // DDSD_PITCH
        for (std::uint32_t f = 0; f < v.face_count; ++f) {
            for (std::uint32_t m = skip; m < v.mip_count; ++m) {
                const auto& sl = v.slices[static_cast<std::size_t>(f) * v.mip_count + m];
                const auto* p = reinterpret_cast<const std::uint8_t*>(sl.data.data());
                out.insert(out.end(), p, p + sl.data.size());
            }
        }
        return out;
    }
    static std::uint32_t u32_at(const std::vector<std::uint8_t>& b, std::size_t off) {
        std::uint32_t x = 0;
        if (off + 4 <= b.size()) std::memcpy(&x, b.data() + off, 4);
        return x;
    }
    // Shared by the two FromFile(InMemory)Ex texture functions: `first` is the index of the width
    // argument, `info` of pSrcInfo, `out` of ppTexture. pSrcInfo describes the file as it is.
    void texture_from_image(CpuState& s, const std::vector<std::uint8_t>& bytes, int first, int info, int out, Kind kind) {
        if (dds_dx10(bytes)) return win64_return(s, kD3dxErrInvalidData);
        const Image img = parse_image(bytes);
        const auto mips = static_cast<std::uint32_t>(win64_arg(s, first + 2));
        const auto fmt = static_cast<std::uint32_t>(win64_arg(s, first + 4));
        std::uint32_t skip = dds_skip_levels(win64_arg(s, first + 7));
        std::vector<std::uint8_t> trimmed;
        if (skip != 0) trimmed = skip_dds_levels(bytes, skip);
        Desc d = texture_desc(size_or(win64_arg(s, first), std::max<std::uint32_t>(1, img.width >> skip)),
                              size_or(win64_arg(s, first + 1), std::max<std::uint32_t>(1, img.height >> skip)), 1,
                              mip_levels(mips, img, skip),
                              fmt == 0 || fmt == kD3dxDefault ? img.format : fmt, static_cast<std::uint32_t>(win64_arg(s, first + 3)),
                              static_cast<std::uint32_t>(win64_arg(s, first + 5)));
        put_image_info(win64_arg(s, info), img);
        const std::uint64_t out_ptr = win64_arg(s, out);
        const std::uint32_t hr = out_object(out_ptr, kind, d, win64_arg(s, 0));
        if (hr == kD3dOk && backend != nullptr) {
            const std::uint64_t id = crt_detail::get<std::uint64_t>(out_ptr);
            backend->create_texture(id, kind == Kind::cube ? 1 : 0, d.width, d.height, 1, d.levels, d.format, d.usage);
            const std::vector<std::uint8_t>& data = skip != 0 ? trimmed : bytes;
            if (!data.empty()) backend->upload_texture_dds(id, data);
        }
        win64_return(s, hr);
    }

    // --- vtables ----------------------------------------------------------------------------
    struct Table {
        const com::Interface* iface = nullptr;
        std::unique_ptr<std::uint64_t[]> slots;  // the vtable the guest reads
        std::unique_ptr<std::uint8_t[]> thunks;  // one byte per method: its callable address
    };
    std::uint64_t vtable_of(Kind k, int variant) const {
        const auto it = tables_.find(static_cast<int>(k) * 2 + variant);
        return it == tables_.end() ? 0 : static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(it->second.slots.get()));
    }
    static bool recorded(const std::string& m) {
        static const char* const kPrefixes[] = {"Set", "Begin", "End", "Clear", "Present", "Draw", "Evict", "Light", "Multiply",
                                                "Process", "Update", "Stretch", "Color", "Commit", "On", "Acquire", "Unacquire",
                                                "Poll", "Delete", "Apply", "Capture", "Issue", "Register", "PreLoad", "Generate",
                                                "Unlock", "Free", "Show", "Add", "Send", "Run", "Initialize", "Escape"};
        for (const char* p : kPrefixes) {
            if (m.rfind(p, 0) == 0) return true;
        }
        return false;
    }
    void make_table(Kind k, int variant, const com::Interface& iface, std::map<std::string, Method> impl) {
        Table t;
        t.iface = &iface;
        t.slots = std::make_unique<std::uint64_t[]>(iface.count);
        t.thunks = std::make_unique<std::uint8_t[]>(iface.count);
        for (std::size_t i = 0; i < iface.count; ++i) {
            const std::uint64_t va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(t.thunks.get() + i));
            t.slots[i] = va;
            const std::string name = iface.methods[i];
            const std::string full = std::string(iface.name) + "::" + name;
            Method m;
            if (const auto it = impl.find(name); it != impl.end()) {
                m = it->second;
            } else if (name == "QueryInterface") {
                m = [this, &iface](CpuState& s, Obj&, std::uint64_t self) {
                    const std::uint64_t riid = win64_arg(s, 1), out = win64_arg(s, 2);
                    static constexpr unsigned char kUnknown[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
                    const bool ok = riid != 0 && (iid_is(riid, iface) ||
                                                  std::memcmp(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(riid)), kUnknown, 16) == 0);
                    if (out != 0) crt_detail::put<std::uint64_t>(out, ok ? self : 0);
                    if (ok) add_ref(self);
                    win64_return(s, ok ? 0 : kENoInterface);
                };
            } else if (name == "AddRef") {
                m = [](CpuState& s, Obj& o, std::uint64_t) { win64_return(s, ++o.refs); };
            } else if (name == "Release") {
                m = [this](CpuState& s, Obj& o, std::uint64_t self) {
                    const std::uint32_t left = o.refs > 0 ? --o.refs : 0;
                    bool sweep_now = false;
                    if (left == 0 && freeable(o)) {
                        const std::lock_guard<std::mutex> lock(m_);
                        if (released_.insert(self).second) ++released_since_sweep_;
                        sweep_now = released_since_sweep_ >= kSweepReleasedAt &&
                                    present_thread_ == std::this_thread::get_id();
                    }
                    // A reload with no Present between (WSE2 reloads every texture when a graphics
                    // setting changes) would otherwise keep the old set alive next to the new one.
                    if (sweep_now) sweep_released();
                    win64_return(s, left);
                };
            } else if (recorded(name)) {
                m = [this, full](CpuState& s, Obj&, std::uint64_t) {
                    first_call(full);
                    win64_return(s, 0);
                };
            } else {
                m = [full](CpuState& s, Obj&, std::uint64_t) {
                    s.hooks->unsupported(&s, crt_detail::get<std::uint64_t>(s.gpr[4]),
                                         (full + " (not in the recording device yet)").c_str());
                };
            }
            MethodStat* stat = stat_for(full);
            rt_.add_callable(va, [this, m, iname = std::string(iface.name), name, stat](CpuState& s) {
                const TimeInto timed{stat, &shim_ticks_};
                TimeInto::bump(com_calls_, 1U);
                const std::uint64_t self = s.gpr[1];
                Obj* o = obj(self);
                if (o == nullptr) {
                    s.hooks->unsupported(&s, crt_detail::get<std::uint64_t>(s.gpr[4]), "COM call on an unknown object");
                    return;
                }
                captured(iname, name, s, o, self, true, [&] { m(s, *o, self); });
            });
        }
        tables_[static_cast<int>(k) * 2 + variant] = std::move(t);
    }

    // --- freeing released objects ---------------------------------------------------------------
    // A texture, buffer or stand-alone surface whose count reaches zero is freed at the next
    // Present (its CPU copy and its backend resource), as D3D9 frees it. Until then, and while the
    // device still has it bound (a texture stage, stream, index buffer, render target, state block
    // or effect texture: D3D9 keeps those alive internally) or the game still holds one of its level
    // surfaces, it stays. The 64-byte guest object itself is kept, so a stray call on a freed
    // pointer still reaches a known object instead of crashing. Device, effect, shader and
    // declaration objects are small and stay as before.
    static bool freeable(const Obj& o) {
        switch (o.kind) {
            case Kind::texture: case Kind::cube: case Kind::volume: case Kind::vbuffer: case Kind::ibuffer: return true;
            case Kind::surface: return !o.child;
            default: return false;
        }
    }
    std::set<std::uint64_t> bound_objects() {
        std::set<std::uint64_t> b;
        auto ops = [&b](const std::vector<SbOp>& v) {
            for (const SbOp& op : v) if (op.obj != 0) b.insert(op.obj);
        };
        for (const auto& [addr, st] : devices_) {
            (void)addr;
            st->textures.each([&b](std::uint64_t t) { b.insert(t); });
            st->streams.each([&b](const std::array<std::uint64_t, 3>& v) { b.insert(v[0]); });
            b.insert(st->indices);
            b.insert(st->backbuffer);
            b.insert(st->depth);
            for (std::uint64_t t : st->draw.textures) b.insert(t);
            b.insert(st->draw.indices);
            b.insert(st->draw.render_target);
            b.insert(st->draw.depth_stencil);
            ops(st->open_sb);
            // Drop released state blocks (refs == 0) so they do not permanently pin textures/buffers.
            for (auto it = st->state_blocks.begin(); it != st->state_blocks.end();) {
                const Obj* sbo = obj(it->first);
                if (sbo == nullptr || sbo->refs == 0) {
                    it = st->state_blocks.erase(it);
                } else {
                    ops(it->second);
                    ++it;
                }
            }
        }
        const std::lock_guard<std::mutex> lock(m_);
        for (const auto& [addr, o] : objs_) {
            (void)addr;
            if (o->fx && o->refs > 0) for (std::uint64_t t : o->fx->textures) b.insert(t);
        }
        b.erase(0);
        return b;
    }
    void sweep_released() {
        std::vector<std::uint64_t> cands;
        {
            const std::lock_guard<std::mutex> lock(m_);
            released_since_sweep_ = 0;
            cands.assign(released_.begin(), released_.end());
        }
        if (cands.empty()) return;
        const std::set<std::uint64_t> bound = bound_objects();
        for (const std::uint64_t addr : cands) {
            Obj* o = obj(addr);
            const bool revived = o == nullptr || o->refs > 0;  // AddRef'd again since
            if (!revived) {
                bool busy = bound.count(addr) != 0;
                for (const auto& [i, c] : o->children) {
                    (void)i;
                    const Obj* co = obj(c);
                    if (bound.count(c) != 0 || (co != nullptr && co->refs > 1)) busy = true;  // 1: the parent's own
                }
                if (busy) continue;
            }
            {
                const std::lock_guard<std::mutex> lock(m_);
                released_.erase(addr);
            }
            if (!revived) free_object(addr, *o);
        }
    }
    void free_object(std::uint64_t addr, Obj& o) {
        if (backend != nullptr) {
            for (const auto& [i, c] : o.children) { (void)i; backend->destroy_surface(c); }
            if (o.kind == Kind::vbuffer || o.kind == Kind::ibuffer) backend->destroy_buffer(addr);
            else if (o.kind == Kind::surface) backend->destroy_surface(addr);
            else backend->destroy_texture(addr);
        }
        {
            const std::lock_guard<std::mutex> lock(m_);
            for (auto& m : o.memory) std::vector<std::uint8_t>().swap(m);
            capture_.shadow.erase(addr);
            capture_.locks.erase(addr);
            ++freed_;
        }
        if (on_fx_note) {
            const std::lock_guard<std::mutex> lock(fx_note_m_);
            tex_names_.erase(addr);
        }
    }

    DeviceState* dev(std::uint64_t addr) {
        const auto it = devices_.find(addr);
        return it == devices_.end() ? nullptr : it->second.get();
    }
    // The device an object belongs to (resources keep it as their parent's parent).
    std::uint64_t device_of(Obj& o) {
        if (o.kind == Kind::device) return 0;
        Obj* p = o.parent != 0 ? obj(o.parent) : nullptr;
        if (p != nullptr && p->kind != Kind::device) return p->parent;
        return o.parent;
    }

    void build_vtables();

    void handle_present() {
        if ((frames_ & 63U) == 0U) drop_cold_buffer_copies();
        ++frames_;
        {
            const std::lock_guard<std::mutex> lock(m_);
            present_thread_ = std::this_thread::get_id();
        }
        if (backend != nullptr) {
            if (on_present_rgba && (!should_readback || should_readback(frames_))) {
                std::uint32_t w = 0, h = 0;
                if (backend->present(&present_rb_rgba_, &w, &h) && !present_rb_rgba_.empty()) {
                    on_present_rgba(frames_, present_rb_rgba_, w, h);
                }
            } else {
                (void)backend->present();
            }
        }
        sweep_released();
        if (on_after_present) on_after_present(frames_);
        if (input_hub != nullptr) input_hub->tick_frame();
        if (on_present) on_present(frames_);
    }

    Runtime& rt_;
    D3d9Config cfg_;
    mutable std::mutex m_;
    std::mutex fx_note_m_;  // `tex_names_`, `fx_noted_` (diagnostics only)
    std::map<std::uint64_t, std::string> tex_names_;
    std::set<std::tuple<const void*, std::uint32_t, std::uint64_t, std::uint64_t>> fx_noted_;
    std::atomic<std::uint64_t> com_calls_{0};
    std::atomic<std::uint64_t> shim_ticks_{0};
    std::atomic<std::uint64_t> unlock_bytes_{0}, unlock_whole_{0}, unlock_discard_{0}, unlock_nooverwrite_{0}, unlock_direct_{0};
    struct MethodStat {
        std::string name;
        std::atomic<std::uint64_t> ticks{0}, calls{0};
        explicit MethodStat(std::string n) : name(std::move(n)) {}
    };
    mutable std::mutex stats_m_;
    std::deque<MethodStat> stats_;  // stable addresses: each method's lambda keeps a pointer
    MethodStat* stat_for(std::string name) {
        const std::lock_guard<std::mutex> lock(stats_m_);
        return &stats_.emplace_back(std::move(name));
    }
    struct TimeInto {
        MethodStat* st;
        std::atomic<std::uint64_t>* total;
        std::uint64_t t0 = shim_clock_ticks();
        // Statistics only: a load and a store, not an atomic add (an atomic read-modify-write per
        // D3D9 call was ~3% of the render thread). Calls from two threads at once may lose a count.
        static void bump(std::atomic<std::uint64_t>& a, std::uint64_t v) noexcept {
            a.store(a.load(std::memory_order_relaxed) + v, std::memory_order_relaxed);
        }
        ~TimeInto() {
            const std::uint64_t dt = shim_clock_ticks() - t0;
            if (st != nullptr) {
                bump(st->ticks, dt);
                bump(st->calls, 1U);
            }
            if (total != nullptr) bump(*total, dt);
        }
    };
    std::map<int, Table> tables_;
    std::map<std::uint64_t, std::unique_ptr<Obj>> objs_;
    // `objs_` by address for `obj()`, read without `m_`: an open-addressed table that only grows.
    // Objects are never erased from `objs_` (a released one only frees its memory) and their
    // blocks are never reused, so an entry, once published, stays right. Writers hold `m_`; a
    // grown table replaces the old one, which is kept (readers may still be in it) until the
    // shim goes.
    class ObjIndex {
    public:
        ObjIndex() { grow(1024U); }
        void insert(std::uint64_t key, Obj* value) {
            if ((count_ + 1U) * 2U > cur_.load(std::memory_order_relaxed)->mask + 1U) {
                grow((cur_.load(std::memory_order_relaxed)->mask + 1U) * 2U);
            }
            if (put(*cur_.load(std::memory_order_relaxed), key, value)) ++count_;
        }
        [[nodiscard]] Obj* find(std::uint64_t key) const noexcept {
            const Table& t = *cur_.load(std::memory_order_acquire);
            for (std::size_t i = slot(t, key);; i = (i + 1U) & t.mask) {
                const std::uint64_t k = t.keys[i].load(std::memory_order_acquire);
                if (k == key) return t.vals[i].load(std::memory_order_acquire);
                if (k == 0U) return nullptr;
            }
        }

    private:
        struct Table {
            std::size_t mask = 0;
            std::unique_ptr<std::atomic<std::uint64_t>[]> keys;
            std::unique_ptr<std::atomic<Obj*>[]> vals;
        };
        static std::size_t slot(const Table& t, std::uint64_t key) noexcept {
            return static_cast<std::size_t>(((key >> 4U) * 0x9E3779B97F4A7C15ULL) >> 20U) & t.mask;
        }
        // Returns true for a new key. The value is stored before the key is published.
        static bool put(Table& t, std::uint64_t key, Obj* value) noexcept {
            for (std::size_t i = slot(t, key);; i = (i + 1U) & t.mask) {
                const std::uint64_t k = t.keys[i].load(std::memory_order_relaxed);
                if (k == key) {
                    t.vals[i].store(value, std::memory_order_release);
                    return false;
                }
                if (k == 0U) {
                    t.vals[i].store(value, std::memory_order_release);
                    t.keys[i].store(key, std::memory_order_release);
                    return true;
                }
            }
        }
        void grow(std::size_t cap) {
            auto t = std::make_unique<Table>();
            t->mask = cap - 1U;
            t->keys = std::make_unique<std::atomic<std::uint64_t>[]>(cap);
            t->vals = std::make_unique<std::atomic<Obj*>[]>(cap);
            for (std::size_t i = 0; i < cap; ++i) {
                t->keys[i].store(0U, std::memory_order_relaxed);
                t->vals[i].store(nullptr, std::memory_order_relaxed);
            }
            if (const Table* old = cur_.load(std::memory_order_relaxed)) {
                for (std::size_t i = 0; i <= old->mask; ++i) {
                    const std::uint64_t k = old->keys[i].load(std::memory_order_relaxed);
                    if (k != 0U) (void)put(*t, k, old->vals[i].load(std::memory_order_relaxed));
                }
            }
            cur_.store(t.get(), std::memory_order_release);
            tables_.push_back(std::move(t));
        }
        std::atomic<Table*> cur_{nullptr};
        std::vector<std::unique_ptr<Table>> tables_;
        std::size_t count_ = 0;
    };
    ObjIndex index_;
    std::set<std::uint64_t> released_;  // count reached zero; freed at the next Present when unused
    std::size_t released_since_sweep_ = 0;  // new releases since last sweep (avoids rescanning pinned objects)
    // The thread that presents (it owns the device state `sweep_released` reads); guarded by `m_`.
    std::thread::id present_thread_{};
    std::uint64_t freed_ = 0;
    CaptureState capture_;
    std::map<std::uint64_t, std::unique_ptr<DeviceState>> devices_;
    std::vector<std::unique_ptr<std::uint8_t[]>> blocks_;
    std::set<std::string> seen_;
    // `first_call`'s lock-free cache: addresses of names already reported (0: free slot).
    static constexpr std::size_t kSeenFastSlots = 512;
    std::array<std::atomic<std::uintptr_t>, kSeenFastSlots> seen_fast_{};
    std::uint64_t frames_ = 0;
    std::atomic<std::uint64_t> buffer_refills_{0}, buffer_refill_failures_{0};
    std::uint64_t next_handle_ = 0x7E000000;
    std::uint64_t next_effect_shader_ = 0xE000000000000000ULL;
    // DrawPrimitiveUP / DrawIndexedPrimitiveUP: the backend buffers their vertices and indices are
    // copied into (ids no guest object has), and their sizes so far (0: not made yet).
    static constexpr std::uint64_t kUpVertices = 0xE100000000000001ULL, kUpIndices = 0xE100000000000002ULL;
    std::uint32_t up_vertex_size_ = 0, up_index_size_ = 0, up_index_fmt_ = 0;
    // Effect parameter handles: the name each was looked up by (stable storage: the guest reads
    // D3DXPARAMETER_DESC::Name through a pointer into it).
    std::map<std::uint64_t, std::string> handle_names_;
    std::vector<std::uint8_t> present_rb_rgba_;
};

// The implemented methods, interface by interface.
inline void D3d9::build_vtables() {
    using crt_detail::get;
    using crt_detail::put;
    auto ret = [](CpuState& s, std::uint64_t v) { win64_return(s, v); };
    auto get_device = [this](CpuState& s, Obj& o, std::uint64_t) {
        put_ref(*this, win64_arg(s, 1), device_of(o));
        win64_return(s, 0);
    };
    auto mode = [this](std::uint64_t p, int w, int h) {
        if (p == 0) return;
        const std::uint32_t v[4] = {static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), static_cast<std::uint32_t>(cfg_.refresh), kD3dFmtX8R8G8B8};
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p)), v, sizeof(v));
    };
    // Display modes: standard 4:3, 3:2, 16:10, and 16:9 modes up to the screen's size, then the
    // screen itself (a 20:9 phone offers 2412 x 1080 last, a 4:3 tablet 1440 x 1080, etc.).
    static constexpr int kStdModes[][2] = {
        {640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 800}, {1280, 1024},
        {1366, 768}, {1440, 900}, {1440, 1080}, {1600, 900}, {1620, 1080}, {1680, 1050}, {1920, 1080},
    };
    std::vector<std::array<int, 2>> modes_list;
    for (const auto& m : kStdModes) {
        if (m[0] <= cfg_.width && m[1] <= cfg_.height && !(m[0] == cfg_.width && m[1] == cfg_.height)) modes_list.push_back({m[0], m[1]});
    }
    modes_list.push_back({cfg_.width, cfg_.height});
    const auto kModeCount = static_cast<std::uint32_t>(modes_list.size());
    // D3DCAPS9 (304 bytes) exactly as a shader-model-3.0 D3D9 HAL device reports it
    // (GetDeviceCaps(0, D3DDEVTYPE_HAL) on Windows 10.0.19045). The engine's device check
    // (VertexShaderVersion and PixelShaderVersion >= 2.0, MaxStreams >= 16,
    // DevCaps2 & D3DDEVCAPS2_STREAMOFFSET, else rglError "HLSL support is required") passes.
    // Notable fields: DevCaps2 0x51 (STREAMOFFSET | CAN_STRETCHRECT_FROM_TEXTURES |
    // VERTEXELEMENTSCANSHARESTREAMOFFSET), NumberOfAdaptersInGroup 1, 8192 textures, 16 streams.
    static constexpr std::uint32_t kCaps[76] = {
        0x00000001, 0x00000000, 0x00020000, 0xe0020000, 0x00000320, 0x8000000f, 0x00000001, 0x0019ae50,
        0x002fccf2, 0x0f736191, 0x000000ff, 0x00003fff, 0x000027ff, 0x000000ff, 0x00084208, 0x0021ec45,
        0x07030700, 0x07030700, 0x07030700, 0x0000003f, 0x0000003f, 0x0000001f, 0x00002000, 0x00002000,
        0x00000800, 0x00002000, 0x00002000, 0x00000010, 0x501502f9, 0xc7000000, 0xc7000000, 0x47000000,
        0x47000000, 0x00000000, 0x000001ff, 0x00180008, 0x03ffffff, 0x00000008, 0x00000008, 0x0000017b,
        0x00000008, 0x00000006, 0x00000004, 0x00000000, 0x43800000, 0x007fffff, 0x00ffffff, 0x00000010,
        0x000000ff, 0xfffe0300, 0x00000100, 0xffff0300, 0x7f7fffff, 0x00000051, 0x00000000, 0x00000000,
        0x00000000, 0x00000000, 0x00000001, 0x0000037f, 0x00000004, 0x03000300, 0x00000001, 0x00000018,
        0x00000020, 0x00000004, 0x0000001f, 0x00000018, 0x00000020, 0x00000004, 0x00000200, 0x03030300,
        0xffffffff, 0xffffffff, 0x00008000, 0x00008000};
    auto caps = [](std::uint64_t p) {
        if (p == 0) return;
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p)), kCaps, sizeof(kCaps));
    };

    // IDirect3D9
    make_table(Kind::d3d, 0, com::kIDirect3D9, {
        {"GetAdapterCount", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 1); }},
        // GetAdapterIdentifier(adapter, flags, D3DADAPTER_IDENTIFIER9*)
        {"GetAdapterIdentifier", [ret](CpuState& s, Obj&, std::uint64_t) {
             const std::uint64_t p = win64_arg(s, 3);
             if (win64_arg(s, 1) != 0 || p == 0) return ret(s, kD3dErrInvalidCall);
             auto* c = reinterpret_cast<char*>(static_cast<std::uintptr_t>(p));
             std::memset(c, 0, 1104);
             std::strcpy(c, "wse2rec.dll");
             std::strcpy(c + 512, "WSE2 Android recording device");
             std::strcpy(c + 1024, "\\\\.\\DISPLAY1");
             const std::uint32_t vendor = 0x13B5;  // Arm
             std::memcpy(c + 1064, &vendor, 4);
             ret(s, 0);
         }},
        {"GetAdapterModeCount", [ret, kModeCount](CpuState& s, Obj&, std::uint64_t) {
             ret(s, static_cast<std::uint32_t>(win64_arg(s, 2)) == kD3dFmtX8R8G8B8 ? kModeCount : 0);
         }},
        // EnumAdapterModes(adapter, format, mode, D3DDISPLAYMODE*)
        {"EnumAdapterModes", [ret, mode, modes_list, kModeCount](CpuState& s, Obj&, std::uint64_t) {
             const auto i = static_cast<std::uint32_t>(win64_arg(s, 3));
             if (static_cast<std::uint32_t>(win64_arg(s, 2)) != kD3dFmtX8R8G8B8 || i >= kModeCount) return ret(s, kD3dErrInvalidCall);
             mode(win64_arg(s, 4), modes_list[i][0], modes_list[i][1]);
             ret(s, 0);
         }},
        {"GetAdapterDisplayMode", [this, ret, mode](CpuState& s, Obj&, std::uint64_t) {
             mode(win64_arg(s, 2), cfg_.width, cfg_.height);
             ret(s, 0);
         }},
        {"CheckDeviceType", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
        {"CheckDeviceFormat", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
        // CheckDeviceMultiSampleType(adapter, type, fmt, windowed, msType, pQualityLevels)
        // MSAA: the sample counts the backend can draw into and resolve, one quality level each.
        {"CheckDeviceMultiSampleType", [this, ret](CpuState& s, Obj&, std::uint64_t) {
             const auto fmt = static_cast<std::uint32_t>(win64_arg(s, 3));
             const auto ms = static_cast<std::uint32_t>(win64_arg(s, 5));
             const bool ok = ms == 0U || (ms > 1U && backend != nullptr && backend->supports_multisample(fmt, ms));
             if (win64_arg(s, 6) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 6), ok ? 1U : 0U);
             ret(s, ok ? 0 : kD3dErrNotAvailable);
         }},
        {"CheckDepthStencilMatch", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
        {"CheckDeviceFormatConversion", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
        {"GetDeviceCaps", [ret, caps](CpuState& s, Obj&, std::uint64_t) {
             caps(win64_arg(s, 3));
             ret(s, 0);
         }},
        {"GetAdapterMonitor", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0x10001); }},
        // CreateDevice(adapter, type, hFocusWindow, behavior, D3DPRESENT_PARAMETERS*, ppDevice)
        {"CreateDevice", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             const std::uint64_t pp = win64_arg(s, 5), out = win64_arg(s, 6);
             if (pp == 0 || out == 0) return ret(s, kD3dErrInvalidCall);
             const std::uint64_t d = create(Kind::device);
             DeviceState* st = dev(d);
             st->d3d = self;
             add_ref(self);
             st->focus = win64_arg(s, 3);
             st->behavior = static_cast<std::uint32_t>(win64_arg(s, 4));
             st->present.assign(reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(pp)),
                                reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(pp)) + 64);
             reset_buffers(d, *st);
             {
                 const std::lock_guard<std::mutex> lock(m_);
                 if (present_thread_ == std::thread::id{}) present_thread_ = std::this_thread::get_id();
             }
             put<std::uint64_t>(out, d);
             ret(s, 0);
         }},
    });

    // IDirect3DDevice9
    make_table(Kind::device, 0, com::kIDirect3DDevice9, {
        {"TestCooperativeLevel", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
        {"GetAvailableTextureMem", [this, ret](CpuState& s, Obj&, std::uint64_t) {
             ret(s, static_cast<std::uint32_t>(std::min<std::uint64_t>(cfg_.texture_memory, 0xFFF00000ULL)));
         }},
        {"GetDirect3D", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             put_ref(*this, win64_arg(s, 1), dev(self)->d3d);
             ret(s, 0);
         }},
        {"GetDeviceCaps", [ret, caps](CpuState& s, Obj&, std::uint64_t) {
             caps(win64_arg(s, 1));
             ret(s, 0);
         }},
        {"GetDisplayMode", [this, ret, mode](CpuState& s, Obj&, std::uint64_t) {
             mode(win64_arg(s, 2), cfg_.width, cfg_.height);
             ret(s, 0);
         }},
        // D3DDEVICE_CREATION_PARAMETERS: AdapterOrdinal DeviceType hFocusWindow BehaviorFlags
        {"GetCreationParameters", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             const std::uint64_t p = win64_arg(s, 1);
             if (p == 0) return ret(s, kD3dErrInvalidCall);
             put<std::uint32_t>(p, 0);
             put<std::uint32_t>(p + 4, 1);
             put<std::uint64_t>(p + 8, dev(self)->focus);
             put<std::uint32_t>(p + 16, dev(self)->behavior);
             ret(s, 0);
         }},
        {"Reset", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             const std::uint64_t pp = win64_arg(s, 1);
             if (pp == 0) return ret(s, kD3dErrInvalidCall);
             DeviceState* st = dev(self);
             bool own_thread = false;
             {
                 const std::lock_guard<std::mutex> lock(m_);
                 own_thread = present_thread_ == std::this_thread::get_id();
             }
             if (own_thread) sweep_released();  // the game released its old resources before Reset
             st->present.assign(reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(pp)),
                                reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(pp)) + 64);
             reset_buffers(self, *st, true);
             ret(s, 0);
         }},
        {"Present", [this, ret](CpuState& s, Obj&, std::uint64_t) {
             handle_present();
             ret(s, 0);
         }},
        {"ShowCursor", [this, ret](CpuState& s, Obj&, std::uint64_t) {
             const bool show = (win64_arg(s, 1) != 0);
             const bool prev = (input_hub != nullptr) ? input_hub->cursor_visible() : true;
             if (input_hub != nullptr) input_hub->on_show_cursor(show);
             ret(s, prev ? 1U : 0U);
         }},
        // GetBackBuffer(iSwapChain, iBackBuffer, Type, ppBackBuffer)
        {"GetBackBuffer", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             put_ref(*this, win64_arg(s, 4), dev(self)->backbuffer);
             ret(s, 0);
         }},
        {"GetSwapChain", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             put_ref(*this, win64_arg(s, 2), dev(self)->swapchain);
             ret(s, 0);
         }},
        {"GetNumberOfSwapChains", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 1); }},
        // GetRasterStatus(iSwapChain, D3DRASTER_STATUS{BOOL InVBlank; UINT ScanLine})
        {"GetRasterStatus", [ret](CpuState& s, Obj&, std::uint64_t) {
             if (win64_arg(s, 2) != 0) crt_detail::put<std::uint64_t>(win64_arg(s, 2), 0);
             ret(s, 0);
         }},
        {"GetGammaRamp", [ret](CpuState& s, Obj&, std::uint64_t) {
             if (win64_arg(s, 2) != 0) std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(win64_arg(s, 2))), 0, 3 * 256 * 2);
             ret(s, 0);
         }},
        // CreateTexture(w, h, levels, usage, fmt, pool, ppTexture, pSharedHandle)
        {"CreateTexture", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             const Desc d = texture_desc(static_cast<std::uint32_t>(win64_arg(s, 1)), static_cast<std::uint32_t>(win64_arg(s, 2)), 1,
                                         static_cast<std::uint32_t>(win64_arg(s, 3)), static_cast<std::uint32_t>(win64_arg(s, 5)),
                                         static_cast<std::uint32_t>(win64_arg(s, 4)), static_cast<std::uint32_t>(win64_arg(s, 6)));
             const std::uint64_t out = win64_arg(s, 7);
             const std::uint32_t hr = out_object(out, Kind::texture, d, self);
             if (hr == kD3dOk && backend != nullptr) {
                 backend->create_texture(crt_detail::get<std::uint64_t>(out), 0, d.width, d.height, 1, d.levels, d.format, d.usage);
             }
             ret(s, hr);
         }},
        // CreateVolumeTexture(w, h, depth, levels, usage, fmt, pool, pp, sh)
        {"CreateVolumeTexture", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             const Desc d = texture_desc(static_cast<std::uint32_t>(win64_arg(s, 1)), static_cast<std::uint32_t>(win64_arg(s, 2)),
                                         static_cast<std::uint32_t>(win64_arg(s, 3)), static_cast<std::uint32_t>(win64_arg(s, 4)),
                                         static_cast<std::uint32_t>(win64_arg(s, 6)), static_cast<std::uint32_t>(win64_arg(s, 5)),
                                         static_cast<std::uint32_t>(win64_arg(s, 7)));
             const std::uint64_t out = win64_arg(s, 8);
             const std::uint32_t hr = out_object(out, Kind::volume, d, self);
             if (hr == kD3dOk && backend != nullptr) {
                 backend->create_texture(crt_detail::get<std::uint64_t>(out), 2, d.width, d.height, d.depth, d.levels, d.format, d.usage);
             }
             ret(s, hr);
         }},
        // CreateCubeTexture(edge, levels, usage, fmt, pool, pp, sh)
        {"CreateCubeTexture", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             const auto e = static_cast<std::uint32_t>(win64_arg(s, 1));
             const Desc d = texture_desc(e, e, 1, static_cast<std::uint32_t>(win64_arg(s, 2)), static_cast<std::uint32_t>(win64_arg(s, 4)),
                                         static_cast<std::uint32_t>(win64_arg(s, 3)), static_cast<std::uint32_t>(win64_arg(s, 5)));
             const std::uint64_t out = win64_arg(s, 6);
             const std::uint32_t hr = out_object(out, Kind::cube, d, self);
             if (hr == kD3dOk && backend != nullptr) {
                 backend->create_texture(crt_detail::get<std::uint64_t>(out), 1, d.width, d.height, 1, d.levels, d.format, d.usage);
             }
             ret(s, hr);
         }},
        // CreateVertexBuffer(length, usage, fvf, pool, pp, sh)
        {"CreateVertexBuffer", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             Desc d;
             d.size = static_cast<std::uint32_t>(win64_arg(s, 1));
             d.usage = static_cast<std::uint32_t>(win64_arg(s, 2));
             d.fvf = static_cast<std::uint32_t>(win64_arg(s, 3));
             d.pool = static_cast<std::uint32_t>(win64_arg(s, 4));
             d.format = 100;  // D3DFMT_VERTEXDATA
             const std::uint64_t out = win64_arg(s, 5);
             const std::uint32_t hr = out_object(out, Kind::vbuffer, d, self);
             if (hr == kD3dOk && backend != nullptr) {
                 backend->create_buffer(crt_detail::get<std::uint64_t>(out), false, d.size, (d.usage & 0x200U) != 0U, d.format);
             }
             ret(s, hr);
         }},
        // CreateIndexBuffer(length, usage, fmt, pool, pp, sh)
        {"CreateIndexBuffer", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             Desc d;
             d.size = static_cast<std::uint32_t>(win64_arg(s, 1));
             d.usage = static_cast<std::uint32_t>(win64_arg(s, 2));
             d.format = static_cast<std::uint32_t>(win64_arg(s, 3));
             d.pool = static_cast<std::uint32_t>(win64_arg(s, 4));
             const std::uint64_t out = win64_arg(s, 5);
             const std::uint32_t hr = out_object(out, Kind::ibuffer, d, self);
             if (hr == kD3dOk && backend != nullptr) {
                 backend->create_buffer(crt_detail::get<std::uint64_t>(out), true, d.size, (d.usage & 0x200U) != 0U, d.format);
             }
             ret(s, hr);
         }},
        // CreateRenderTarget(w, h, fmt, ms, msq, lockable, pp, sh) / CreateDepthStencilSurface(w, h, fmt, ms, msq, discard, pp, sh)
        {"CreateRenderTarget", [this, ret](CpuState& s, Obj&, std::uint64_t self) { ret(s, plain_surface(s, self, 7, 1)); }},
        {"CreateDepthStencilSurface", [this, ret](CpuState& s, Obj&, std::uint64_t self) { ret(s, plain_surface(s, self, 7, 2)); }},
        // CreateOffscreenPlainSurface(w, h, fmt, pool, pp, sh)
        {"CreateOffscreenPlainSurface", [this, ret](CpuState& s, Obj&, std::uint64_t self) { ret(s, plain_surface(s, self, 5, 0)); }},
        // GetRenderTargetData(render target, system-memory surface): the target's texels, row by
        // row into the destination's pitch (WSE2's sky cube probes read their faces back).
        {"GetRenderTargetData", [this, ret](CpuState& s, Obj&, std::uint64_t) {
             Obj* dst = obj(win64_arg(s, 2));
             if (dst == nullptr) return ret(s, kD3dErrInvalidCall);
             std::vector<std::uint8_t> px;
             std::uint32_t w = 0, h = 0;
             if (backend != nullptr && backend->read_surface(win64_arg(s, 1), px, w, h) && w != 0U && h != 0U) {
                 if (std::vector<std::uint8_t>* mem = surface_memory(*dst); mem != nullptr && !mem->empty()) {
                     const std::size_t src_pitch = px.size() / h;
                     const std::size_t dst_pitch = pitch_of(dst->desc.format, dst->desc.width);
                     const std::size_t rows = std::min<std::size_t>(h, dst_pitch == 0 ? 0 : mem->size() / dst_pitch);
                     const std::size_t row = std::min(src_pitch, dst_pitch);
                     for (std::size_t y = 0; y < rows; ++y) {
                         std::memcpy(mem->data() + y * dst_pitch, px.data() + y * src_pitch, row);
                     }
                 }
             }
             ret(s, 0);
         }},
        {"GetFrontBufferData", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
        // StretchRect(src, pSrcRect, dst, pDstRect, filter): WSE2 resolves its multisampled scene with it.
        {"StretchRect", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             std::uint64_t src = win64_arg(s, 1), dst = win64_arg(s, 3);
             if (obj(src) == nullptr || obj(dst) == nullptr) return ret(s, kD3dErrInvalidCall);
             // The backend's backbuffer is target 0 (as SetRenderTarget gives it).
             const std::uint64_t bb = o.dev_state->backbuffer;
             if (src == bb) src = 0;
             if (dst == bb) dst = 0;
             if (backend != nullptr) {
                 D3d9Rect sr{}, dr{};
                 const std::uint64_t ps = win64_arg(s, 2), pd = win64_arg(s, 4);
                 if (ps != 0) std::memcpy(&sr, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(ps)), 16U);
                 if (pd != 0) std::memcpy(&dr, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pd)), 16U);
                 backend->stretch_rect(src, ps != 0 ? &sr : nullptr, dst, pd != 0 ? &dr : nullptr);
             }
             ret(s, 0);
         }},
        // GetRenderTarget / GetDepthStencilSurface: the surfaces currently set (games save and restore them).
        {"GetRenderTarget", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             DeviceState* st = dev(self);
             const std::uint64_t rt = st->draw.render_target != 0 ? st->draw.render_target : st->backbuffer;
             put_ref(*this, win64_arg(s, 2), win64_arg(s, 1) == 0 ? rt : 0);
             ret(s, win64_arg(s, 1) == 0 ? 0 : kD3dErrNotAvailable);
         }},
        {"GetDepthStencilSurface", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             DeviceState* st = dev(self);
             const std::uint64_t ds = st->draw.depth_stencil == kNoDepthStencil ? 0
                                      : st->draw.depth_stencil != 0      ? st->draw.depth_stencil
                                                                         : st->depth;
             put_ref(*this, win64_arg(s, 1), ds);
             ret(s, ds != 0 ? 0 : kD3dErrNotAvailable);
         }},
        {"SetRenderTarget", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::SetRenderTarget"); }
             DeviceState* st = o.dev_state;
             if (win64_arg(s, 1) == 0) {
                 const std::uint64_t surf = win64_arg(s, 2);
                 if (surf == 0) return ret(s, kD3dErrInvalidCall);  // render target 0 cannot be NULL
                 st->draw.render_target = (surf == st->backbuffer) ? 0 : surf;
                 // D3D9 resets the viewport (and the scissor rectangle) to the new target's size.
                 if (Obj* so = obj(surf); so != nullptr) {
                     st->viewport = {0, 0, so->desc.width, so->desc.height, 0, 0};
                     const float one = 1.0F;
                     std::memcpy(&st->viewport[5], &one, 4);
                     st->scissor = {0, 0, static_cast<std::int32_t>(so->desc.width), static_cast<std::int32_t>(so->desc.height)};
                     st->draw.viewport = {0, 0, so->desc.width, so->desc.height, 0.0F, 1.0F};
                     st->draw.scissor = {0, 0, static_cast<std::int32_t>(so->desc.width), static_cast<std::int32_t>(so->desc.height)};
                 }
             }
             ret(s, 0);
         }},
        {"SetDepthStencilSurface", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::SetDepthStencilSurface"); }
             DeviceState* st = o.dev_state;
             const std::uint64_t surf = win64_arg(s, 1);
             st->draw.depth_stencil = surf == 0 ? kNoDepthStencil : (surf == st->depth) ? 0 : surf;
             ret(s, 0);
         }},
        {"SetRenderState", [ret](CpuState& s, Obj& o, std::uint64_t) {
             record_or_apply_sb(*o.dev_state, SbOp{SbOpKind::rs, static_cast<std::uint32_t>(win64_arg(s, 1)),
                                                   static_cast<std::uint32_t>(win64_arg(s, 2)), 0, 0});
             ret(s, 0);
         }},
        {"GetRenderState", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 2) == 0) return ret(s, kD3dErrInvalidCall);
             crt_detail::put<std::uint32_t>(win64_arg(s, 2), o.dev_state->render[static_cast<std::uint32_t>(win64_arg(s, 1))]);
             ret(s, 0);
         }},
        {"SetSamplerState", [ret](CpuState& s, Obj& o, std::uint64_t) {
             record_or_apply_sb(*o.dev_state, SbOp{SbOpKind::sampler, static_cast<std::uint32_t>(win64_arg(s, 1)),
                                                   static_cast<std::uint32_t>(win64_arg(s, 2)),
                                                   static_cast<std::uint32_t>(win64_arg(s, 3)), 0});
             ret(s, 0);
         }},
        {"GetSamplerState", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 3) == 0) return ret(s, kD3dErrInvalidCall);
             crt_detail::put<std::uint32_t>(win64_arg(s, 3), o.dev_state->sampler[static_cast<std::uint32_t>(win64_arg(s, 1)) * 64 +
                                                                                 static_cast<std::uint32_t>(win64_arg(s, 2))]);
             ret(s, 0);
         }},
        {"SetTextureStageState", [ret](CpuState& s, Obj& o, std::uint64_t) {
             o.dev_state->stage[static_cast<std::uint32_t>(win64_arg(s, 1)) * 64 + static_cast<std::uint32_t>(win64_arg(s, 2))] =
                 static_cast<std::uint32_t>(win64_arg(s, 3));
             ret(s, 0);
         }},
        {"GetTextureStageState", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 3) == 0) return ret(s, kD3dErrInvalidCall);
             crt_detail::put<std::uint32_t>(win64_arg(s, 3), o.dev_state->stage[static_cast<std::uint32_t>(win64_arg(s, 1)) * 64 +
                                                                               static_cast<std::uint32_t>(win64_arg(s, 2))]);
             ret(s, 0);
         }},
        {"SetTransform", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 2) == 0) return ret(s, kD3dErrInvalidCall);
             std::array<float, 16> m{};
             std::memcpy(m.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(win64_arg(s, 2))), 64);
             o.dev_state->transforms[static_cast<std::uint32_t>(win64_arg(s, 1))] = m;
             ret(s, 0);
         }},
        {"GetTransform", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 2) == 0) return ret(s, kD3dErrInvalidCall);
             auto& t = o.dev_state->transforms;
             const auto it = t.find(static_cast<std::uint32_t>(win64_arg(s, 1)));
             std::array<float, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
             if (it != t.end()) m = it->second;
             std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(win64_arg(s, 2))), m.data(), 64);
             ret(s, 0);
         }},
        // D3DVIEWPORT9: X Y Width Height MinZ MaxZ
        {"SetViewport", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 1) == 0) return ret(s, kD3dErrInvalidCall);
             DeviceState* st = o.dev_state;
             std::memcpy(st->viewport.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(win64_arg(s, 1))), 24);
             st->draw.viewport.x = st->viewport[0];
             st->draw.viewport.y = st->viewport[1];
             st->draw.viewport.width = st->viewport[2];
             st->draw.viewport.height = st->viewport[3];
             std::memcpy(&st->draw.viewport.min_z, &st->viewport[4], 4);
             std::memcpy(&st->draw.viewport.max_z, &st->viewport[5], 4);
             ret(s, 0);
         }},
        {"GetViewport", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 1) == 0) return ret(s, kD3dErrInvalidCall);
             std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(win64_arg(s, 1))), o.dev_state->viewport.data(), 24);
             ret(s, 0);
         }},
        {"SetScissorRect", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 1) != 0) {
                 DeviceState* st = o.dev_state;
                 std::memcpy(st->scissor.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(win64_arg(s, 1))), 16);
                 st->draw.scissor = {st->scissor[0], st->scissor[1], st->scissor[2], st->scissor[3]};
             }
             ret(s, 0);
         }},
        {"GetScissorRect", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 1) == 0) return ret(s, kD3dErrInvalidCall);
             std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(win64_arg(s, 1))), o.dev_state->scissor.data(), 16);
             ret(s, 0);
         }},
        {"SetTexture", [ret](CpuState& s, Obj& o, std::uint64_t) {
             record_or_apply_sb(*o.dev_state, SbOp{SbOpKind::texture, static_cast<std::uint32_t>(win64_arg(s, 1)), 0, 0, win64_arg(s, 2)});
             ret(s, 0);
         }},
        {"GetTexture", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             put_ref(*this, win64_arg(s, 2), o.dev_state->textures[static_cast<std::uint32_t>(win64_arg(s, 1))]);
             ret(s, 0);
         }},
        {"SetVertexDeclaration", [ret](CpuState& s, Obj& o, std::uint64_t) {
             record_or_apply_sb(*o.dev_state, SbOp{SbOpKind::decl, 0, 0, 0, win64_arg(s, 1)});
             ret(s, 0);
         }},
        {"GetVertexDeclaration", [this, ret](CpuState& s, Obj& o, std::uint64_t) { put_ref(*this, win64_arg(s, 1), o.dev_state->decl); ret(s, 0); }},
        {"SetFVF", [ret](CpuState& s, Obj& o, std::uint64_t) { o.dev_state->fvf = win64_arg(s, 1); ret(s, 0); }},
        {"GetFVF", [ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 1) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 1), static_cast<std::uint32_t>(o.dev_state->fvf));
             ret(s, 0);
         }},
        {"SetVertexShader", [ret](CpuState& s, Obj& o, std::uint64_t) {
             record_or_apply_sb(*o.dev_state, SbOp{SbOpKind::vs, 0, 0, 0, win64_arg(s, 1)});
             ret(s, 0);
         }},
        {"GetVertexShader", [this, ret](CpuState& s, Obj& o, std::uint64_t) { put_ref(*this, win64_arg(s, 1), o.dev_state->vs); ret(s, 0); }},
        {"SetPixelShader", [ret](CpuState& s, Obj& o, std::uint64_t) {
             record_or_apply_sb(*o.dev_state, SbOp{SbOpKind::ps, 0, 0, 0, win64_arg(s, 1)});
             ret(s, 0);
         }},
        {"GetPixelShader", [this, ret](CpuState& s, Obj& o, std::uint64_t) { put_ref(*this, win64_arg(s, 1), o.dev_state->ps); ret(s, 0); }},
        {"SetIndices", [ret](CpuState& s, Obj& o, std::uint64_t) {
             record_or_apply_sb(*o.dev_state, SbOp{SbOpKind::indices, 0, 0, 0, win64_arg(s, 1)});
             ret(s, 0);
         }},
        {"GetIndices", [this, ret](CpuState& s, Obj& o, std::uint64_t) { put_ref(*this, win64_arg(s, 1), o.dev_state->indices); ret(s, 0); }},
        // SetStreamSource(stream, vb, offset, stride) / GetStreamSource(stream, ppVB, pOffset, pStride)
        {"SetStreamSource", [ret](CpuState& s, Obj& o, std::uint64_t) {
             record_or_apply_sb(*o.dev_state, SbOp{SbOpKind::stream, static_cast<std::uint32_t>(win64_arg(s, 1)),
                                                   static_cast<std::uint32_t>(win64_arg(s, 3)),
                                                   static_cast<std::uint32_t>(win64_arg(s, 4)), win64_arg(s, 2)});
             ret(s, 0);
         }},
        {"SetStreamSourceFreq", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::SetStreamSourceFreq"); }
             record_or_apply_sb(*o.dev_state, SbOp{SbOpKind::stream_freq, static_cast<std::uint32_t>(win64_arg(s, 1)),
                                                   static_cast<std::uint32_t>(win64_arg(s, 2)), 0, 0});
             ret(s, 0);
         }},
        {"GetStreamSource", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             const auto st = o.dev_state->streams[static_cast<std::uint32_t>(win64_arg(s, 1))];
             put_ref(*this, win64_arg(s, 2), st[0]);
             if (win64_arg(s, 3) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 3), static_cast<std::uint32_t>(st[1]));
             if (win64_arg(s, 4) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 4), static_cast<std::uint32_t>(st[2]));
             ret(s, 0);
         }},
        {"SetVertexShaderConstantF", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::SetVertexShaderConstantF"); }
             const std::uint64_t p = win64_arg(s, 2);
             const auto reg = static_cast<std::size_t>(win64_arg(s, 1)) * 4U;
             const auto cnt = static_cast<std::size_t>(win64_arg(s, 3)) * 4U;
             D3d9DrawState& draw = o.dev_state->draw;
             auto& dst = draw.vs_const.c;
             if (p != 0 && reg < dst.size()) {
                 std::memcpy(dst.data() + reg, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p)),
                             std::min(cnt, dst.size() - reg) * 4U);
                 if (draw.vs_const_gen != 0U) ++draw.vs_const_gen;
             }
             ret(s, 0);
         }},
        {"SetPixelShaderConstantF", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::SetPixelShaderConstantF"); }
             const std::uint64_t p = win64_arg(s, 2);
             const auto reg = static_cast<std::size_t>(win64_arg(s, 1)) * 4U;
             const auto cnt = static_cast<std::size_t>(win64_arg(s, 3)) * 4U;
             D3d9DrawState& draw = o.dev_state->draw;
             auto& dst = draw.ps_const.c;
             if (p != 0 && reg < dst.size()) {
                 std::memcpy(dst.data() + reg, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p)),
                             std::min(cnt, dst.size() - reg) * 4U);
                 if (draw.ps_const_gen != 0U) ++draw.ps_const_gen;
             }
             ret(s, 0);
         }},
        {"SetVertexShaderConstantI", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::SetVertexShaderConstantI"); }
             const std::uint64_t p = win64_arg(s, 2);
             const auto reg = static_cast<std::size_t>(win64_arg(s, 1)) * 4U;
             const auto cnt = static_cast<std::size_t>(win64_arg(s, 3)) * 4U;
             D3d9DrawState& draw = o.dev_state->draw;
             auto& dst = draw.vs_const.i;
             if (p != 0 && reg < dst.size()) {
                 std::memcpy(dst.data() + reg, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p)),
                             std::min(cnt, dst.size() - reg) * 4U);
                 if (draw.vs_const_gen != 0U) ++draw.vs_const_gen;
             }
             ret(s, 0);
         }},
        {"SetPixelShaderConstantI", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::SetPixelShaderConstantI"); }
             const std::uint64_t p = win64_arg(s, 2);
             const auto reg = static_cast<std::size_t>(win64_arg(s, 1)) * 4U;
             const auto cnt = static_cast<std::size_t>(win64_arg(s, 3)) * 4U;
             D3d9DrawState& draw = o.dev_state->draw;
             auto& dst = draw.ps_const.i;
             if (p != 0 && reg < dst.size()) {
                 std::memcpy(dst.data() + reg, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p)),
                             std::min(cnt, dst.size() - reg) * 4U);
                 if (draw.ps_const_gen != 0U) ++draw.ps_const_gen;
             }
             ret(s, 0);
         }},
        {"SetVertexShaderConstantB", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::SetVertexShaderConstantB"); }
             const std::uint64_t p = win64_arg(s, 2);
             const auto reg = static_cast<std::size_t>(win64_arg(s, 1));
             const auto cnt = static_cast<std::size_t>(win64_arg(s, 3));
             D3d9DrawState& draw = o.dev_state->draw;
             auto& dst = draw.vs_const.b;
             if (p != 0) {
                 for (std::size_t k = 0; k < cnt && reg + k < 16U; ++k) {
                     dst[(reg + k) * 4U] = crt_detail::get<std::uint32_t>(p + k * 4U) != 0U ? 1 : 0;
                 }
                 if (draw.vs_const_gen != 0U) ++draw.vs_const_gen;
             }
             ret(s, 0);
         }},
        {"SetPixelShaderConstantB", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::SetPixelShaderConstantB"); }
             const std::uint64_t p = win64_arg(s, 2);
             const auto reg = static_cast<std::size_t>(win64_arg(s, 1));
             const auto cnt = static_cast<std::size_t>(win64_arg(s, 3));
             D3d9DrawState& draw = o.dev_state->draw;
             auto& dst = draw.ps_const.b;
             if (p != 0) {
                 for (std::size_t k = 0; k < cnt && reg + k < 16U; ++k) {
                     dst[(reg + k) * 4U] = crt_detail::get<std::uint32_t>(p + k * 4U) != 0U ? 1 : 0;
                 }
                 if (draw.ps_const_gen != 0U) ++draw.ps_const_gen;
             }
             ret(s, 0);
         }},
        {"CreateVertexDeclaration", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             const std::uint64_t p = win64_arg(s, 1), out = win64_arg(s, 2);
             const std::uint32_t hr = out_object(out, Kind::decl, {}, self);
             if (hr == kD3dOk && backend != nullptr && p != 0) {
                 std::vector<D3d9VertexElement> elems;
                 for (std::size_t n = 0; n < 64; ++n) {
                     D3d9VertexElement el{};
                     std::memcpy(&el, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(p + 8 * n)), 8);
                     if (el.stream == 0xFF) break;
                     elems.push_back(el);
                 }
                 backend->create_vertex_decl(crt_detail::get<std::uint64_t>(out), elems);
             }
             ret(s, hr);
         }},
        {"CreateVertexShader", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             const std::uint64_t p = win64_arg(s, 1), out = win64_arg(s, 2);
             const std::uint32_t hr = out_object(out, Kind::vshader, {}, self);
             if (hr == kD3dOk && backend != nullptr && p != 0) {
                 std::size_t n = 1;
                 while (n < (1U << 16) && crt_detail::get<std::uint32_t>(p + 4 * (n - 1)) != 0x0000FFFFU) ++n;
                 const auto* b = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(p));
                 backend->create_shader(crt_detail::get<std::uint64_t>(out), false, std::span<const std::uint8_t>(b, n * 4));
             }
             ret(s, hr);
         }},
        {"CreatePixelShader", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             const std::uint64_t p = win64_arg(s, 1), out = win64_arg(s, 2);
             const std::uint32_t hr = out_object(out, Kind::pshader, {}, self);
             if (hr == kD3dOk && backend != nullptr && p != 0) {
                 std::size_t n = 1;
                 while (n < (1U << 16) && crt_detail::get<std::uint32_t>(p + 4 * (n - 1)) != 0x0000FFFFU) ++n;
                 const auto* b = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(p));
                 backend->create_shader(crt_detail::get<std::uint64_t>(out), true, std::span<const std::uint8_t>(b, n * 4));
             }
             ret(s, hr);
         }},
        {"CreateStateBlock", [this, ret](CpuState& s, Obj&, std::uint64_t self) { ret(s, out_object(win64_arg(s, 2), Kind::stateblock, {}, self)); }},
        {"BeginStateBlock", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             first_call("IDirect3DDevice9::BeginStateBlock");
             DeviceState* st = dev(self);
             st->recording_sb = true;
             st->open_sb.clear();
             ret(s, 0);
         }},
        {"EndStateBlock", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             DeviceState* st = dev(self);
             st->recording_sb = false;
             const std::uint64_t out = win64_arg(s, 1);
             const std::uint32_t hr = out_object(out, Kind::stateblock, {}, self);
             if (hr == kD3dOk) st->state_blocks[crt_detail::get<std::uint64_t>(out)] = std::move(st->open_sb);
             st->open_sb.clear();
             ret(s, hr);
         }},
        {"Clear", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::Clear"); }
             if (backend != nullptr) {
                 const auto cnt = static_cast<std::uint32_t>(win64_arg(s, 1));
                 const std::uint64_t prects = win64_arg(s, 2);
                 const auto flags = static_cast<std::uint32_t>(win64_arg(s, 3));
                 const auto argb = static_cast<std::uint32_t>(win64_arg(s, 4));
                 float z = 1.0F;
                 const auto zbits = static_cast<std::uint32_t>(win64_arg(s, 5));
                 std::memcpy(&z, &zbits, 4);
                 const auto stencil = static_cast<std::uint32_t>(win64_arg(s, 6));
                 std::vector<D3d9Rect> rects;
                 if (cnt > 0 && prects != 0) {
                     // Safety deviation: the count comes from the game; more than 4096 rectangles in one
                     // Clear is not a real use, so the rest are ignored rather than allocated.
                     const std::uint32_t n = std::min<std::uint32_t>(cnt, 4096U);
                     rects.resize(n);
                     std::memcpy(rects.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(prects)), n * 16U);
                 }
                 backend->clear(o.dev_state->draw, flags, argb, z, stencil, rects);
             }
             ret(s, 0);
         }},
        {"DrawIndexedPrimitive", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::DrawIndexedPrimitive"); }
             if (backend != nullptr) {
                 backend->draw_indexed(o.dev_state->draw, static_cast<std::uint32_t>(win64_arg(s, 1)),
                                       static_cast<std::int32_t>(win64_arg(s, 2)),
                                       static_cast<std::uint32_t>(win64_arg(s, 3)),
                                       static_cast<std::uint32_t>(win64_arg(s, 4)),
                                       static_cast<std::uint32_t>(win64_arg(s, 5)),
                                       static_cast<std::uint32_t>(win64_arg(s, 6)));
             }
             ret(s, 0);
         }},
        // DrawPrimitiveUP(type, count, pVertexData, stride): vertices from the game's memory (WSE2
        // draws its post effect quads this way: HDR, bloom, depth of field, FXAA, SMAA).
        {"DrawPrimitiveUP", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             const auto type = static_cast<std::uint32_t>(win64_arg(s, 1));
             const auto count = static_cast<std::uint32_t>(win64_arg(s, 2));
             const auto stride = static_cast<std::uint32_t>(win64_arg(s, 4));
             const std::uint64_t data = win64_arg(s, 3);
             const std::uint64_t verts = prim_vertices(type, count);
             const std::uint64_t vbytes = verts <= kMaxUpBytes ? verts * stride : kMaxUpBytes + 1ULL;
             if (data == 0U || vbytes == 0U || vbytes > kMaxUpBytes) return ret(s, kD3dErrInvalidCall);
             if (backend != nullptr) {
                 up_upload(false, data, static_cast<std::uint32_t>(vbytes), 0U);
                 DeviceState& st = *o.dev_state;
                 apply_sb_op(st, SbOp{SbOpKind::stream, 0U, 0U, stride, kUpVertices});
                 if (type == 5U && count == 2U) {
                     st.draw.quad_vertices = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(data));
                 }
                 backend->draw_primitive(st.draw, type, 0U, count);
                 st.draw.quad_vertices = nullptr;
             }
             up_unbind(*o.dev_state, false);
             ret(s, 0);
         }},
        // DrawIndexedPrimitiveUP(type, minIndex, numVertices, count, pIndexData, indexFormat,
        // pVertexData, stride).
        {"DrawIndexedPrimitiveUP", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             const auto type = static_cast<std::uint32_t>(win64_arg(s, 1));
             const auto min_v = static_cast<std::uint32_t>(win64_arg(s, 2));
             const auto num_v = static_cast<std::uint32_t>(win64_arg(s, 3));
             const auto count = static_cast<std::uint32_t>(win64_arg(s, 4));
             const std::uint64_t idx = win64_arg(s, 5);
             const auto idx_fmt = static_cast<std::uint32_t>(win64_arg(s, 6));
             const std::uint64_t data = win64_arg(s, 7);
             const auto stride = static_cast<std::uint32_t>(win64_arg(s, 8));
             const std::uint64_t nverts = std::uint64_t{min_v} + num_v;
             const std::uint64_t vbytes = nverts <= kMaxUpBytes ? nverts * stride : kMaxUpBytes + 1ULL;
             const std::uint64_t nidx = prim_vertices(type, count);
             const std::uint64_t ibytes = nidx <= kMaxUpBytes ? nidx * (idx_fmt == 102U ? 4ULL : 2ULL) : kMaxUpBytes + 1ULL;
             if (data == 0U || idx == 0U || num_v == 0U || vbytes == 0U || ibytes == 0U || vbytes > kMaxUpBytes ||
                 ibytes > kMaxUpBytes || (idx_fmt != 101U && idx_fmt != 102U)) {
                 return ret(s, kD3dErrInvalidCall);
             }
             if (backend != nullptr) {
                 up_upload(false, data, static_cast<std::uint32_t>(vbytes), 0U);
                 up_upload(true, idx, static_cast<std::uint32_t>(ibytes), idx_fmt);
                 DeviceState& st = *o.dev_state;
                 apply_sb_op(st, SbOp{SbOpKind::stream, 0U, 0U, stride, kUpVertices});
                 apply_sb_op(st, SbOp{SbOpKind::indices, 0U, 0U, 0U, kUpIndices});
                 backend->draw_indexed(st.draw, type, 0, min_v, num_v, 0U, count);
             }
             up_unbind(*o.dev_state, true);
             ret(s, 0);
         }},
        {"DrawPrimitive", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("IDirect3DDevice9::DrawPrimitive"); }
             if (backend != nullptr) {
                 backend->draw_primitive(o.dev_state->draw, static_cast<std::uint32_t>(win64_arg(s, 1)),
                                         static_cast<std::uint32_t>(win64_arg(s, 2)),
                                         static_cast<std::uint32_t>(win64_arg(s, 3)));
             }
             ret(s, 0);
         }},
        // CreateQuery(type, ppQuery): a NULL ppQuery asks whether the type is supported.
        {"CreateQuery", [this, ret](CpuState& s, Obj&, std::uint64_t self) {
             if (win64_arg(s, 2) == 0) return ret(s, 0);
             Desc d;
             d.format = static_cast<std::uint32_t>(win64_arg(s, 1));
             ret(s, out_object(win64_arg(s, 2), Kind::query, d, self));
         }},
        {"ValidateDevice", [ret](CpuState& s, Obj&, std::uint64_t) {
             if (win64_arg(s, 1) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 1), 1);
             ret(s, 0);
         }},
        {"GetSoftwareVertexProcessing", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
    });

    // IDirect3DSwapChain9
    make_table(Kind::swapchain, 0, com::kIDirect3DSwapChain9, {
        {"Present", [this, ret](CpuState& s, Obj&, std::uint64_t) {
             handle_present();
             ret(s, 0);
         }},
        {"GetBackBuffer", [this, ret](CpuState& s, Obj& o, std::uint64_t) { put_ref(*this, win64_arg(s, 3), dev(o.parent)->backbuffer); ret(s, 0); }},
        {"GetDisplayMode", [this, ret, mode](CpuState& s, Obj&, std::uint64_t) { mode(win64_arg(s, 1), cfg_.width, cfg_.height); ret(s, 0); }},
        {"GetPresentParameters", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             if (win64_arg(s, 1) == 0) return ret(s, kD3dErrInvalidCall);
             const auto& p = dev(o.parent)->present;
             std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(win64_arg(s, 1))), p.data(), p.size());
             ret(s, 0);
         }},
        {"GetDevice", get_device},
    });

    // Surfaces and textures
    make_table(Kind::surface, 0, com::kIDirect3DSurface9, {
        {"GetDevice", get_device},
        {"GetType", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 1); }},  // D3DRTYPE_SURFACE
        {"GetDesc", [ret](CpuState& s, Obj& o, std::uint64_t) { put_surface_desc(win64_arg(s, 1), o.desc, 1); ret(s, 0); }},
        // LockRect(D3DLOCKED_RECT*, RECT*, flags)
        {"LockRect", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             ret(s, lock_rect(win64_arg(s, 1), surface_memory(o), o.desc.format, o.desc.width, win64_arg(s, 2)));
         }},
        {"UnlockRect", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             first_call("IDirect3DSurface9::UnlockRect");
             if (backend != nullptr && o.child && o.parent != 0) {
                 Obj* p = obj(o.parent);
                 std::vector<std::uint8_t>* mem = surface_memory(o);
                 if (p != nullptr && mem != nullptr) {
                     const std::uint32_t lvls = std::max<std::uint32_t>(1U, p->desc.levels);
                     const std::uint32_t face = p->kind == Kind::cube ? static_cast<std::uint32_t>(o.memory_index / lvls) : 0U;
                     const std::uint32_t level = p->kind == Kind::cube ? static_cast<std::uint32_t>(o.memory_index % lvls)
                                                                       : static_cast<std::uint32_t>(o.memory_index);
                     backend->upload_texture_level(o.parent, face, level, *mem,
                                                   pitch_of(p->desc.format, level_dim(p->desc.width, level)));
                 }
             }
             ret(s, 0);
         }},
        {"GetContainer", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             if (o.parent == 0 || obj(o.parent)->kind == Kind::device) return ret(s, kENoInterface);
             put_ref(*this, win64_arg(s, 2), o.parent);
             ret(s, 0);
         }},
    });
    auto tex_common = [&](Kind k) {
        std::map<std::string, Method> m = {
            {"GetDevice", get_device},
            {"GetType", [ret, k](CpuState& s, Obj&, std::uint64_t) { ret(s, k == Kind::cube ? 5 : k == Kind::volume ? 4 : 3); }},
            {"GetLevelCount", [ret](CpuState& s, Obj& o, std::uint64_t) { ret(s, o.desc.levels); }},
            {"GetLOD", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
            {"GetAutoGenFilterType", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 2); }},  // D3DTEXF_LINEAR
            {"GenerateMipSubLevels", [this, ret, k](CpuState& s, Obj& o, std::uint64_t self) {
                 first_call(k == Kind::cube ? "IDirect3DCubeTexture9::GenerateMipSubLevels"
                            : k == Kind::volume ? "IDirect3DVolumeTexture9::GenerateMipSubLevels"
                                                : "IDirect3DTexture9::GenerateMipSubLevels");
                 if (backend != nullptr && (k == Kind::texture || k == Kind::cube) && o.desc.levels > 1U) {
                     backend->generate_mipmaps(self);
                 }
                 ret(s, 0);
             }},
            {"GetPriority", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
        };
        return m;
    };
    {
        auto m = tex_common(Kind::texture);
        m["GetLevelDesc"] = [ret](CpuState& s, Obj& o, std::uint64_t) {
            const auto l = static_cast<std::uint32_t>(win64_arg(s, 1));
            if (l >= o.desc.levels) return ret(s, kD3dErrInvalidCall);
            Desc d = o.desc;
            d.width = level_dim(o.desc.width, l);
            d.height = level_dim(o.desc.height, l);
            put_surface_desc(win64_arg(s, 2), d, 1);
            ret(s, 0);
        };
        m["GetSurfaceLevel"] = [this, ret](CpuState& s, Obj& o, std::uint64_t self) {
            const auto l = static_cast<std::uint32_t>(win64_arg(s, 1));
            if (l >= o.desc.levels || win64_arg(s, 2) == 0) return ret(s, kD3dErrInvalidCall);
            put_ref(*this, win64_arg(s, 2), child_surface(self, l));
            ret(s, 0);
        };
        // LockRect(level, D3DLOCKED_RECT*, RECT*, flags)
        m["LockRect"] = [this, ret](CpuState& s, Obj& o, std::uint64_t) {
            const auto l = static_cast<std::uint32_t>(win64_arg(s, 1));
            if (l >= o.desc.levels) return ret(s, kD3dErrInvalidCall);
            ret(s, lock_rect(win64_arg(s, 2), bytes(o, l), o.desc.format, level_dim(o.desc.width, l), win64_arg(s, 3)));
        };
        m["UnlockRect"] = [this, ret](CpuState& s, Obj& o, std::uint64_t self) {
            first_call("IDirect3DTexture9::UnlockRect");
            if (backend != nullptr) {
                const auto l = static_cast<std::uint32_t>(win64_arg(s, 1));
                std::vector<std::uint8_t>* mem = bytes(o, l);
                if (l < o.desc.levels && mem != nullptr) {
                    backend->upload_texture_level(self, 0U, l, *mem, pitch_of(o.desc.format, level_dim(o.desc.width, l)));
                }
            }
            ret(s, 0);
        };
        make_table(Kind::texture, 0, com::kIDirect3DTexture9, m);
    }
    {
        auto m = tex_common(Kind::cube);
        m["GetLevelDesc"] = [ret](CpuState& s, Obj& o, std::uint64_t) {
            const auto l = static_cast<std::uint32_t>(win64_arg(s, 1));
            if (l >= o.desc.levels) return ret(s, kD3dErrInvalidCall);
            Desc d = o.desc;
            d.width = d.height = level_dim(o.desc.width, l);
            put_surface_desc(win64_arg(s, 2), d, 1);
            ret(s, 0);
        };
        // GetCubeMapSurface(face, level, pp) / LockRect(face, level, locked, rect, flags)
        m["GetCubeMapSurface"] = [this, ret](CpuState& s, Obj& o, std::uint64_t self) {
            const auto f = static_cast<std::uint32_t>(win64_arg(s, 1)), l = static_cast<std::uint32_t>(win64_arg(s, 2));
            if (f >= 6 || l >= o.desc.levels || win64_arg(s, 3) == 0) return ret(s, kD3dErrInvalidCall);
            put_ref(*this, win64_arg(s, 3), child_surface(self, f * o.desc.levels + l));
            ret(s, 0);
        };
        m["LockRect"] = [this, ret](CpuState& s, Obj& o, std::uint64_t) {
            const auto f = static_cast<std::uint32_t>(win64_arg(s, 1)), l = static_cast<std::uint32_t>(win64_arg(s, 2));
            if (f >= 6 || l >= o.desc.levels) return ret(s, kD3dErrInvalidCall);
            ret(s, lock_rect(win64_arg(s, 3), bytes(o, f * o.desc.levels + l), o.desc.format, level_dim(o.desc.width, l), win64_arg(s, 4)));
        };
        m["UnlockRect"] = [this, ret](CpuState& s, Obj& o, std::uint64_t self) {
            first_call("IDirect3DCubeTexture9::UnlockRect");
            if (backend != nullptr) {
                const auto f = static_cast<std::uint32_t>(win64_arg(s, 1)), l = static_cast<std::uint32_t>(win64_arg(s, 2));
                if (f < 6U && l < o.desc.levels) {
                    if (std::vector<std::uint8_t>* mem = bytes(o, f * o.desc.levels + l); mem != nullptr) {
                        backend->upload_texture_level(self, f, l, *mem, pitch_of(o.desc.format, level_dim(o.desc.width, l)));
                    }
                }
            }
            ret(s, 0);
        };
        make_table(Kind::cube, 0, com::kIDirect3DCubeTexture9, m);
    }
    {
        auto m = tex_common(Kind::volume);
        // D3DVOLUME_DESC: Format Type Usage Pool Width Height Depth
        m["GetLevelDesc"] = [ret](CpuState& s, Obj& o, std::uint64_t) {
            const auto l = static_cast<std::uint32_t>(win64_arg(s, 1));
            if (l >= o.desc.levels || win64_arg(s, 2) == 0) return ret(s, kD3dErrInvalidCall);
            const std::uint32_t v[7] = {o.desc.format, 2, o.desc.usage, o.desc.pool, level_dim(o.desc.width, l),
                                        level_dim(o.desc.height, l), level_dim(o.desc.depth, l)};
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(win64_arg(s, 2))), v, sizeof(v));
            ret(s, 0);
        };
        // LockBox(level, D3DLOCKED_BOX{RowPitch, SlicePitch, pBits}, box, flags)
        m["LockBox"] = [this, ret](CpuState& s, Obj& o, std::uint64_t) {
            const auto l = static_cast<std::uint32_t>(win64_arg(s, 1));
            const std::uint64_t p = win64_arg(s, 2);
            if (l >= o.desc.levels || p == 0) return ret(s, kD3dErrInvalidCall);
            const std::uint32_t row = pitch_of(o.desc.format, level_dim(o.desc.width, l));
            crt_detail::put<std::int32_t>(p, static_cast<std::int32_t>(row));
            crt_detail::put<std::int32_t>(p + 4, static_cast<std::int32_t>(row * rows_of(o.desc.format, level_dim(o.desc.height, l))));
            crt_detail::put<std::uint64_t>(p + 8, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(bytes(o, l)->data())));
            ret(s, 0);
        };
        make_table(Kind::volume, 0, com::kIDirect3DVolumeTexture9, m);
    }

    // Ends a VB/IB lock: flushes the direct map, or sends the locked range of the CPU copy.
    auto finish_buffer_lock = [this](Obj& o, std::uint64_t self) {
        o.locked = false;
        o.lock_depth = 0;
        const bool readonly = (o.lock_flags & 0x10U) != 0U;  // D3DLOCK_READONLY
        if (o.lock_direct) {
            o.lock_direct = false;
            if (backend != nullptr) {
                backend->unlock_buffer(self, o.lock_offset, o.lock_size, o.lock_flags);
            }
            if (!readonly) {
                o.cpu_stale = true;
                unlock_direct_.fetch_add(1U, std::memory_order_relaxed);
                if (o.lock_size == 0U) unlock_whole_.fetch_add(1U, std::memory_order_relaxed);
                if ((o.lock_flags & 0x2000U) != 0U) unlock_discard_.fetch_add(1U, std::memory_order_relaxed);
                if ((o.lock_flags & 0x1000U) != 0U) unlock_nooverwrite_.fetch_add(1U, std::memory_order_relaxed);
            }
        } else if (!o.lock_range.empty()) {
            if (backend != nullptr) backend->update_buffer(self, o.lock_offset, o.lock_range, o.lock_flags);
            unlock_bytes_.fetch_add(o.lock_range.size(), std::memory_order_relaxed);
            const std::lock_guard<std::mutex> lock(m_);  // `cpu_memory_bytes` reads its size
            std::vector<std::uint8_t>().swap(o.lock_range);
        } else if (backend != nullptr && !readonly) {
            o.unlock_frame = frames_;
            if (std::vector<std::uint8_t>* mem = bytes(o, 0); mem != nullptr && !mem->empty()) {
                // The locked range only (a DISCARD no longer sends the whole buffer:
                // the game rewrites a small part of a 2.5 MB buffer per lock).
                const std::size_t off = std::min<std::size_t>(o.lock_offset, mem->size());
                const std::size_t cnt = (o.lock_size == 0U) ? (mem->size() - off)
                                                            : std::min<std::size_t>(o.lock_size, mem->size() - off);
                if (cnt != 0U) {
                    backend->update_buffer(self, static_cast<std::uint32_t>(off),
                                           std::span<const std::uint8_t>(mem->data() + off, cnt), o.lock_flags);
                }
                unlock_bytes_.fetch_add(cnt, std::memory_order_relaxed);
                if (o.lock_size == 0U) unlock_whole_.fetch_add(1U, std::memory_order_relaxed);
                if ((o.lock_flags & 0x2000U) != 0U) unlock_discard_.fetch_add(1U, std::memory_order_relaxed);
                if ((o.lock_flags & 0x1000U) != 0U) unlock_nooverwrite_.fetch_add(1U, std::memory_order_relaxed);
            }
        }
    };

    // Buffers: Lock(offset, size, void**, flags), Unlock, GetDesc
    auto buffer = [&](Kind k, const com::Interface& iface) {
        const std::string unlock_full = std::string(iface.name) + "::Unlock";
        make_table(k, 0, iface, {
            {"GetDevice", get_device},
            {"GetType", [ret, k](CpuState& s, Obj&, std::uint64_t) { ret(s, k == Kind::vbuffer ? 6 : 7); }},
            {"Lock", [this, ret, finish_buffer_lock](CpuState& s, Obj& o, std::uint64_t self) {
                 const auto off = static_cast<std::uint32_t>(win64_arg(s, 1));
                 const auto sz = static_cast<std::uint32_t>(win64_arg(s, 2));
                 const auto fl = static_cast<std::uint32_t>(win64_arg(s, 4));
                 if (win64_arg(s, 3) == 0) return ret(s, kD3dErrInvalidCall);
                 // Nested Lock (D3D9 allows it): a CPU-path lock widens to cover both ranges and is
                 // sent once on the last Unlock; a direct map is finished first, then locked anew.
                 std::uint32_t outer_depth = 0U;
                 if (o.locked) {
                     // Never seen in WSE2; the first Lock's pointer must stay valid.
                     if (!o.lock_range.empty()) return ret(s, kD3dErrInvalidCall);
                     if (!o.lock_direct) {
                         std::vector<std::uint8_t>* cur = bytes(o, 0);
                         if (cur == nullptr || (off >= cur->size() && !cur->empty())) return ret(s, kD3dErrInvalidCall);
                         const std::size_t total = cur->size();
                         const std::size_t end1 = (o.lock_size == 0U) ? total : std::min<std::size_t>(total, std::size_t{o.lock_offset} + o.lock_size);
                         const std::size_t end2 = (sz == 0U) ? total : std::min<std::size_t>(total, std::size_t{off} + sz);
                         const std::uint32_t lo = std::min(o.lock_offset, off);
                         o.lock_offset = lo;
                         o.lock_size = static_cast<std::uint32_t>(std::max(end1, end2) - lo);
                         if ((fl & 0x10U) == 0U) o.lock_flags &= ~0x10U;  // any write lock makes it a write
                         ++o.lock_depth;
                         crt_detail::put<std::uint64_t>(win64_arg(s, 3), static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(cur->data() + off)));
                         return ret(s, 0);
                     }
                     if (o.desc.size > 0U && off >= o.desc.size) return ret(s, kD3dErrInvalidCall);
                     outer_depth = o.lock_depth;
                     finish_buffer_lock(o, self);
                 }
                 // Direct-map dynamic locks straight into the backend's GPU-visible buffer so
                 // whole-buffer DISCARD locks (size=0 on 2-6 MB VBs) write only the active vertices
                 // once instead of copying the whole buffer on Unlock (and READONLY locks read the
                 // live GPU-visible bytes). Skip when `on_call` capture needs the shim's CPU buffer.
                 if (backend != nullptr && !on_call && (o.desc.usage & 0x200U) != 0U &&
                     o.desc.size > 0U && off < o.desc.size) {
                     const std::uint32_t clamped_sz = (sz == 0U) ? 0U : std::min<std::uint32_t>(sz, o.desc.size - off);
                     if (void* mapped = backend->lock_buffer(self, off, clamped_sz, fl); mapped != nullptr) {
                         o.lock_offset = off;
                         o.lock_size = clamped_sz;
                         o.lock_flags = fl;
                         o.locked = true;
                         o.lock_direct = true;
                         o.lock_depth = outer_depth + 1U;
                         crt_detail::put<std::uint64_t>(win64_arg(s, 3),
                                                        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mapped)));
                         return ret(s, 0);
                     }
                 }
                 if (locks_range_only(o, off, sz, fl)) {
                     {
                         const std::lock_guard<std::mutex> lock(m_);
                         o.lock_range.assign(sz, 0U);
                         o.cpu_dropped = true;  // a later Lock that needs all the bytes reads them back
                     }
                     o.lock_offset = off;
                     o.lock_size = sz;
                     o.lock_flags = fl;
                     o.locked = true;
                     o.lock_direct = false;
                     o.lock_depth = outer_depth + 1U;
                     crt_detail::put<std::uint64_t>(win64_arg(s, 3),
                                                    static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(o.lock_range.data())));
                     return ret(s, 0);
                 }
                 {
                     // Marked used under the lock first: `drop_cold_buffer_copies` (presenting
                     // thread) cannot free the copy between here and the pointer handed out.
                     const std::lock_guard<std::mutex> lock(m_);
                     o.unlock_frame = frames_;
                 }
                 std::vector<std::uint8_t>* mem = bytes(o, 0);
                 if (mem == nullptr || (off >= mem->size() && !mem->empty())) return ret(s, kD3dErrInvalidCall);
                 if (o.cpu_dropped) refill_buffer_copy(o, self, *mem);
                 o.unlock_frame = frames_;
                 // Earlier direct-mapped writes live only in the GPU copy: refresh ours from it.
                 if (o.cpu_stale && backend != nullptr && !mem->empty()) {
                     if (const void* gpu = backend->lock_buffer(self, 0U, 0U, 0x10U); gpu != nullptr) {
                         std::memcpy(mem->data(), gpu, mem->size());
                         backend->unlock_buffer(self, 0U, 0U, 0x10U);
                         o.cpu_stale = false;
                     }
                 }
                 o.lock_offset = off;
                 o.lock_size = sz;
                 o.lock_flags = fl;
                 o.locked = true;
                 o.lock_direct = false;
                 o.lock_depth = outer_depth + 1U;
                 crt_detail::put<std::uint64_t>(win64_arg(s, 3), static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mem->data() + off)));
                 ret(s, 0);
             }},
            {"Unlock", [ret, unlock_full, finish_buffer_lock, this](CpuState& s, Obj& o, std::uint64_t self) {
                 first_call(unlock_full);
                 if (!o.locked) return ret(s, 0);
                 if (o.lock_depth > 1U) {
                     --o.lock_depth;
                     return ret(s, 0);
                 }
                 finish_buffer_lock(o, self);
                 ret(s, 0);
             }},
            {"GetDesc", [ret, k](CpuState& s, Obj& o, std::uint64_t) {
                 const std::uint64_t p = win64_arg(s, 1);
                 if (p == 0) return ret(s, kD3dErrInvalidCall);
                 const std::uint32_t v[6] = {o.desc.format, k == Kind::vbuffer ? 6U : 7U, o.desc.usage, o.desc.pool, o.desc.size, o.desc.fvf};
                 std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p)), v, k == Kind::vbuffer ? 24 : 20);
                 ret(s, 0);
             }},
        });
    };
    buffer(Kind::vbuffer, com::kIDirect3DVertexBuffer9);
    buffer(Kind::ibuffer, com::kIDirect3DIndexBuffer9);
    make_table(Kind::decl, 0, com::kIDirect3DVertexDeclaration9, {{"GetDevice", get_device}});
    make_table(Kind::vshader, 0, com::kIDirect3DVertexShader9, {{"GetDevice", get_device}});
    make_table(Kind::pshader, 0, com::kIDirect3DPixelShader9, {{"GetDevice", get_device}});
    make_table(Kind::stateblock, 0, com::kIDirect3DStateBlock9, {
        {"GetDevice", get_device},
        {"Apply", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t self) mutable {
             if (!seen) { seen = true; first_call("IDirect3DStateBlock9::Apply"); }
             if (DeviceState* st = o.dev_state; st != nullptr) {
                 if (const auto it = st->state_blocks.find(self); it != st->state_blocks.end()) {
                     for (const SbOp& op : it->second) apply_sb_op(*st, op);
                 }
             }
             ret(s, 0);
         }},
    });
    make_table(Kind::query, 0, com::kIDirect3DQuery9, {
        {"GetDevice", get_device},
        {"GetType", [ret](CpuState& s, Obj& o, std::uint64_t) { ret(s, o.desc.format); }},
        {"GetDataSize", [ret](CpuState& s, Obj& o, std::uint64_t) { ret(s, o.desc.format == 8 ? 4 : 8); }},  // EVENT: BOOL
        // GetData(pData, size, flags): finished at once; an event query reads TRUE, others zeros.
        {"GetData", [ret](CpuState& s, Obj& o, std::uint64_t) {
             const std::uint64_t p = win64_arg(s, 1);
             const auto n = static_cast<std::uint32_t>(win64_arg(s, 2));
             if (p != 0 && n != 0) {
                 std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p)), 0, n);
                 if (o.desc.format == 8 && n >= 4) crt_detail::put<std::uint32_t>(p, 1);
             }
             ret(s, 0);
         }},
    });

    // ID3DXEffect. A parsed fx_2_0 effect (`o.fx`) answers from the file: handles name real
    // parameters, techniques and passes (a name pointer works as a handle, as in D3DX), an unknown
    // name is NULL, GetParameterDesc gives the real class, type, size and array length, Begin
    // reports the technique's passes, and the setters store values the R5 device will upload.
    // An opaque effect (no file reader, or not compiled fx_2_0) keeps the R4 behaviour: every
    // lookup gives a fresh handle and setting succeeds.
    auto handle = [this, ret](CpuState& s, Obj&, std::uint64_t) {
        const std::lock_guard<std::mutex> lock(m_);
        next_handle_ += 0x10;
        ret(s, next_handle_);
    };
    // R4: GetParameterByName / BySemantic(hParent, name): a new handle that remembers the name.
    auto named_handle = [this, ret](CpuState& s, Obj&, std::uint64_t) {
        const std::uint64_t name = win64_arg(s, 2);
        const std::lock_guard<std::mutex> lock(m_);
        next_handle_ += 0x10;
        handle_names_[next_handle_] = name != 0 ? crt_detail::guest_string(name) : std::string();
        ret(s, next_handle_);
    };
    // A method that answers from the parsed effect when there is one, else from `opaque`.
    auto either = [](Method opaque, std::function<void(CpuState&, EffectState&)> parsed) -> Method {
        return [opaque = std::move(opaque), parsed = std::move(parsed)](CpuState& s, Obj& o, std::uint64_t self) {
            if (o.fx) {
                parsed(s, *o.fx);
            } else {
                opaque(s, o, self);
            }
        };
    };
    auto ok = [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); };
    // Setters: (handle, pointer, count of the unit) and plain values.
    auto set_ptr = [either, ok, ret](std::size_t unit) {
        return either(ok, [ret, unit](CpuState& s, EffectState& st) {
            std::uint32_t el = 0;
            const long i = resolve_param(st, win64_arg(s, 1), el);
            if (i < 0) return ret(s, kD3dErrInvalidCall);
            set_value(st, i, el, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(win64_arg(s, 2))), unit);
            ret(s, 0);
        });
    };
    auto set_array = [either, ok, ret](std::size_t unit) {
        return either(ok, [ret, unit](CpuState& s, EffectState& st) {
            std::uint32_t el = 0;
            const long i = resolve_param(st, win64_arg(s, 1), el);
            if (i < 0) return ret(s, kD3dErrInvalidCall);
            set_value(st, i, el, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(win64_arg(s, 2))),
                      unit * static_cast<std::uint32_t>(win64_arg(s, 3)));
            ret(s, 0);
        });
    };
    // Convert one 32-bit scalar word between D3DX9 BOOL, INT, and FLOAT parameter types.
    // Native D3DX9 coerces SetInt/SetBool/SetFloat (and their *Array variants) to the parameter's
    // declared type instead of storing raw bits (e.g. SetInt on a float parameter converts 2 -> 2.0f).
    auto convert_scalar_word = [](std::uint32_t raw, fx::ParamType src_ty, std::uint32_t dst_ty) noexcept -> std::uint32_t {
        if (dst_ty == src_ty || (dst_ty != fx::kBool && dst_ty != fx::kInt && dst_ty != fx::kFloat)) return raw;
        float fv = 0.0F;
        if (src_ty == fx::kFloat) {
            std::memcpy(&fv, &raw, 4);
        } else if (src_ty == fx::kInt) {
            fv = static_cast<float>(static_cast<std::int32_t>(raw));
        } else {
            fv = (raw != 0U) ? 1.0F : 0.0F;
        }
        if (dst_ty == fx::kFloat) {
            std::uint32_t out = 0U;
            std::memcpy(&out, &fv, 4);
            return out;
        }
        if (dst_ty == fx::kBool) {
            return (fv != 0.0F && !std::isnan(fv)) ? 1U : 0U;
        }
        // dst_ty == fx::kInt
        if (src_ty == fx::kBool) return (raw != 0U) ? 1U : 0U;
        if (std::isnan(fv)) return 0U;
        if (fv >= 2147483648.0F) return static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());
        if (fv <= -2147483648.0F) return static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::min());
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(fv));
    };
    auto set_typed_scalar = [either, ok, ret, convert_scalar_word](fx::ParamType src_ty) {
        return either(ok, [ret, src_ty, convert_scalar_word](CpuState& s, EffectState& st) {
            std::uint32_t el = 0;
            const long i = resolve_param(st, win64_arg(s, 1), el);
            if (i < 0) return ret(s, kD3dErrInvalidCall);
            std::uint32_t raw = 0U;
            if (src_ty == fx::kFloat) {
                std::memcpy(&raw, s.xmm[2], 4);
            } else {
                raw = static_cast<std::uint32_t>(win64_arg(s, 2));
            }
            const std::uint32_t dst_ty = st.effect.parameters[static_cast<std::size_t>(i)].type.type;
            const std::uint32_t converted = convert_scalar_word(raw, src_ty, dst_ty);
            set_value(st, i, el, &converted, 4);
            ret(s, 0);
        });
    };
    auto set_typed_array = [either, ok, ret, convert_scalar_word](fx::ParamType src_ty) {
        return either(ok, [ret, src_ty, convert_scalar_word](CpuState& s, EffectState& st) {
            std::uint32_t el = 0;
            const long i = resolve_param(st, win64_arg(s, 1), el);
            const std::uint64_t ptr = win64_arg(s, 2);
            const auto cnt = static_cast<std::uint32_t>(win64_arg(s, 3));
            if (i < 0) return ret(s, kD3dErrInvalidCall);
            if (ptr == 0 || cnt == 0U) return ret(s, 0);
            const std::uint32_t dst_ty = st.effect.parameters[static_cast<std::size_t>(i)].type.type;
            const auto* src = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(ptr));
            if (dst_ty == src_ty || (dst_ty != fx::kBool && dst_ty != fx::kInt && dst_ty != fx::kFloat)) {
                set_value(st, i, el, src, static_cast<std::size_t>(cnt) * 4U);
            } else {
                const auto& vals = st.inst ? st.inst->values : st.values;
                const std::size_t off = element_offset(st, i, el);
                const std::size_t avail = off < vals[static_cast<std::size_t>(i)].size()
                                              ? (vals[static_cast<std::size_t>(i)].size() - off) / 4U
                                              : 0U;
                const std::size_t n = std::min<std::size_t>(cnt, avail);
                std::vector<std::uint32_t> tmp(n);
                for (std::size_t k = 0; k < n; ++k) {
                    std::uint32_t raw = 0U;
                    std::memcpy(&raw, src + k * 4U, 4U);
                    tmp[k] = convert_scalar_word(raw, src_ty, dst_ty);
                }
                if (!tmp.empty()) set_value(st, i, el, tmp.data(), tmp.size() * 4U);
            }
            ret(s, 0);
        });
    };
    make_table(Kind::effect, 0, com::kID3DXEffect, {
        {"GetDevice", get_device},
        // GetParameterByName / BySemantic(hParent, name): top-level parameters (no struct members
        // in the game's effects); NULL when there is none, as in D3DX.
        {"GetParameterByName", either(named_handle, [this, ret](CpuState& s, EffectState& st) {
             const std::uint64_t name = win64_arg(s, 2);
             if (win64_arg(s, 1) != 0 || name == 0) return ret(s, 0);
             std::uint32_t el = 0;
             const long i = find_by_name(st, crt_detail::guest_string(name), el);
             if (i < 0) return ret(s, 0);
             ret(s, el == 0 ? st.params[static_cast<std::size_t>(i)] : element_handle(st, i, el - 1U));
         })},
        // GetParameterElement(hParameter, index): the handle of one element of an array.
        {"GetParameterElement", either(handle, [this, ret](CpuState& s, EffectState& st) {
             std::uint32_t el = 0;
             const long i = resolve_param(st, win64_arg(s, 1), el);
             const auto k = static_cast<std::uint32_t>(win64_arg(s, 2));
             if (i < 0 || el != 0 || k >= st.effect.parameters[static_cast<std::size_t>(i)].type.elements) return ret(s, 0);
             ret(s, element_handle(st, i, k));
         })},
        {"GetParameterBySemantic", either(named_handle, [ret](CpuState& s, EffectState& st) {
             const std::uint64_t sem = win64_arg(s, 2);
             if (win64_arg(s, 1) != 0 || sem == 0) return ret(s, 0);
             const std::string want = crt_detail::guest_string(sem);
             for (std::size_t i = 0; i < st.effect.parameters.size(); ++i) {
                 const std::string& have = st.effect.parameters[i].type.semantic;
                 if (have.size() == want.size() && std::equal(have.begin(), have.end(), want.begin(),
                                                              [](char a, char b) { return (a | 0x20) == (b | 0x20); })) {
                     return ret(s, st.params[i]);
                 }
             }
             ret(s, 0);
         })},
        // GetParameterDesc(handle, D3DXPARAMETER_DESC*): Name 0, Semantic 8, Class 16, Type 20,
        // Rows 24, Columns 28, Elements 32, Annotations 36, StructMembers 40, Flags 44, Bytes 48.
        // R4 (opaque): zero apart from Name; a handle never given out is D3DERR_INVALIDCALL.
        {"GetParameterDesc", either([this, ret](CpuState& s, Obj&, std::uint64_t) {
             const std::uint64_t h = win64_arg(s, 1), desc = win64_arg(s, 2);
             const std::lock_guard<std::mutex> lock(m_);
             const auto it = handle_names_.find(h);
             if (desc == 0 || it == handle_names_.end()) return ret(s, kD3dErrInvalidCall);
             std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(desc)), 0, 56);
             crt_detail::put<std::uint64_t>(desc, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(it->second.c_str())));
             ret(s, 0);
         }, [ret](CpuState& s, EffectState& st) {
             const std::uint64_t desc = win64_arg(s, 2);
             std::uint32_t el = 0;
            const long i = resolve_param(st, win64_arg(s, 1), el);
             if (desc == 0 || i < 0) return ret(s, kD3dErrInvalidCall);
             const fx::Parameter& p = st.effect.parameters[static_cast<std::size_t>(i)];
             auto ptr = [](const std::string& str) {
                 return str.empty() ? 0 : static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(str.c_str()));
             };
             std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(desc)), 0, 56);
             crt_detail::put<std::uint64_t>(desc, ptr(p.type.name));
             crt_detail::put<std::uint64_t>(desc + 8, ptr(p.type.semantic));
             const auto& vals = st.inst ? st.inst->values : st.values;
             const std::uint32_t words[] = {static_cast<std::uint32_t>(p.type.cls), p.type.type, p.type.rows, p.type.columns,
                                            p.type.elements, p.annotations, static_cast<std::uint32_t>(p.type.members.size()),
                                            p.flags, static_cast<std::uint32_t>(vals[static_cast<std::size_t>(i)].size())};
             for (std::size_t k = 0; k < 9; ++k) crt_detail::put<std::uint32_t>(desc + 16 + 4 * k, words[k]);
             ret(s, 0);
         })},
        // GetParameter(hParent, index)
        {"GetParameter", either(handle, [ret](CpuState& s, EffectState& st) {
             const auto i = static_cast<std::uint32_t>(win64_arg(s, 2));
             ret(s, win64_arg(s, 1) == 0 && i < st.params.size() ? st.params[i] : 0);
         })},
        {"GetTechniqueByName", either(handle, [ret](CpuState& s, EffectState& st) {
             const long t = resolve(st, win64_arg(s, 1), 1);
             ret(s, t < 0 ? 0 : st.techniques[static_cast<std::size_t>(t)]);
         })},
        {"GetTechnique", either(handle, [ret](CpuState& s, EffectState& st) {
             const auto t = static_cast<std::uint32_t>(win64_arg(s, 1));
             ret(s, t < st.techniques.size() ? st.techniques[t] : 0);
         })},
        // GetPass(hTechnique, index) / GetPassByName(hTechnique, name)
        {"GetPass", either(handle, [ret](CpuState& s, EffectState& st) {
             const long t = resolve(st, win64_arg(s, 1), 1);
             const auto p = static_cast<std::uint32_t>(win64_arg(s, 2));
             ret(s, t >= 0 && p < st.passes[static_cast<std::size_t>(t)].size() ? st.passes[static_cast<std::size_t>(t)][p] : 0);
         })},
        {"GetPassByName", either(handle, [ret](CpuState& s, EffectState& st) {
             const long t = resolve(st, win64_arg(s, 1), 1);
             if (t < 0 || win64_arg(s, 2) == 0) return ret(s, 0);
             const std::string name = crt_detail::guest_string(win64_arg(s, 2));
             const fx::Technique& tech = st.effect.techniques[static_cast<std::size_t>(t)];
             for (std::size_t p = 0; p < tech.passes.size(); ++p) {
                 if (tech.passes[p].name == name) return ret(s, st.passes[static_cast<std::size_t>(t)][p]);
             }
             ret(s, 0);
         })},
        {"GetCurrentTechnique", either(handle, [ret](CpuState& s, EffectState& st) {
             ret(s, st.current < st.techniques.size() ? st.techniques[st.current] : 0);
         })},
        {"SetTechnique", either(ok, [ret](CpuState& s, EffectState& st) {
             const long t = resolve(st, win64_arg(s, 1), 1);
             if (t < 0) return ret(s, kD3dErrInvalidCall);
             st.current = static_cast<std::uint32_t>(t);
             if (st.inst) st.inst->current_tech = st.current;
             ret(s, 0);
         })},
        {"GetPool", [this, ret](CpuState& s, Obj&, std::uint64_t) {
             if (win64_arg(s, 1) != 0) crt_detail::put<std::uint64_t>(win64_arg(s, 1), create(Kind::effect_pool));
             ret(s, 0);
         }},
        {"ValidateTechnique", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
        // FindNextValidTechnique(hTechnique, pNext): every technique is valid; the next after the
        // given one (the first for NULL), NULL after the last.
        {"FindNextValidTechnique", either([ret](CpuState& s, Obj&, std::uint64_t) {
             if (win64_arg(s, 2) != 0) crt_detail::put<std::uint64_t>(win64_arg(s, 2), win64_arg(s, 1) != 0 ? 0 : 0x7E000010ULL);
             ret(s, 0);
         }, [ret](CpuState& s, EffectState& st) {
             const long t = win64_arg(s, 1) == 0 ? -1 : resolve(st, win64_arg(s, 1), 1);
             const auto next = static_cast<std::size_t>(t + 1);
             if (win64_arg(s, 2) != 0) crt_detail::put<std::uint64_t>(win64_arg(s, 2), next < st.techniques.size() ? st.techniques[next] : 0);
             ret(s, 0);
         })},
        // Begin(UINT* pPasses, flags): R4 one pass; parsed: the current technique's passes.
        {"Begin", either([ret](CpuState& s, Obj&, std::uint64_t) {
             if (win64_arg(s, 1) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 1), 1);
             ret(s, 0);
         }, [ret](CpuState& s, EffectState& st) {
             if (st.inst) st.inst->in_pass = false;
             const std::size_t n = st.current < st.effect.techniques.size() ? st.effect.techniques[st.current].passes.size() : 0;
             if (win64_arg(s, 1) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 1), static_cast<std::uint32_t>(n));
             ret(s, 0);
         })},
        {"BeginPass", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("ID3DXEffect::BeginPass"); }
             if (o.fx && o.fx->inst) {
                 o.fx->inst->current_pass = static_cast<std::uint32_t>(win64_arg(s, 1));
                 o.fx->inst->in_pass = true;
                 if (DeviceState* ds = o.dev_state; ds != nullptr) {
                     o.fx->inst->commit(ds->draw);
                     if (on_fx_note) note_fx_pass(*o.fx, ds->draw);
                 }
             }
             ret(s, 0);
         }},
        {"CommitChanges", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("ID3DXEffect::CommitChanges"); }
             if (o.fx && o.fx->inst) {
                 if (DeviceState* ds = o.dev_state; ds != nullptr) o.fx->inst->commit_changes(ds->draw);
             }
             ret(s, 0);
         }},
        {"EndPass", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("ID3DXEffect::EndPass"); }
             if (o.fx && o.fx->inst) o.fx->inst->in_pass = false;
             ret(s, 0);
         }},
        {"End", [this, ret, seen = false](CpuState& s, Obj& o, std::uint64_t) mutable {
             if (!seen) { seen = true; first_call("ID3DXEffect::End"); }
             if (o.fx && o.fx->inst) o.fx->inst->in_pass = false;
             ret(s, 0);
         }},
        {"IsParameterUsed", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 1); }},
        // Setters (handle first): values the R5 device will upload. SetMatrixTranspose stores the
        // transposed matrix, as D3DX does.
        {"SetValue", either(ok, [ret](CpuState& s, EffectState& st) {
             std::uint32_t el = 0;
            const long i = resolve_param(st, win64_arg(s, 1), el);
             if (i < 0) return ret(s, kD3dErrInvalidCall);
             set_value(st, i, el, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(win64_arg(s, 2))),
                       static_cast<std::uint32_t>(win64_arg(s, 3)));
             ret(s, 0);
         })},
        {"SetBool", set_typed_scalar(fx::kBool)},
        {"SetBoolArray", set_typed_array(fx::kBool)},
        {"SetInt", set_typed_scalar(fx::kInt)},
        {"SetIntArray", set_typed_array(fx::kInt)},
        // SetFloat(handle, float): the float is the third argument, in xmm2.
        {"SetFloat", set_typed_scalar(fx::kFloat)},
        {"SetVector", set_ptr(16)},
        {"SetMatrix", set_ptr(64)},
        {"SetFloatArray", set_typed_array(fx::kFloat)},
        {"SetVectorArray", set_array(16)},
        {"SetMatrixArray", set_array(64)},
        {"SetMatrixTranspose", either(ok, [ret](CpuState& s, EffectState& st) {
             std::uint32_t el = 0;
             const long i = resolve_param(st, win64_arg(s, 1), el);
             const std::uint64_t m = win64_arg(s, 2);
             if (i < 0 || m == 0) return ret(s, kD3dErrInvalidCall);
             const auto* src = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(m));
             if (st.inst) {
                 st.inst->set_matrix_transpose(static_cast<int>(i), src, 1U, element_offset(st, i, el));
             } else {
                 float s0[16], t[16];
                 std::memcpy(s0, src, 64U);
                 for (int r = 0; r < 4; ++r) {
                     for (int c = 0; c < 4; ++c) t[r * 4 + c] = s0[c * 4 + r];
                 }
                 set_value(st, i, el, t, sizeof(t));
             }
             ret(s, 0);
         })},
        {"SetMatrixTransposeArray", either(ok, [ret](CpuState& s, EffectState& st) {
             std::uint32_t el = 0;
             const long i = resolve_param(st, win64_arg(s, 1), el);
             const std::uint64_t m = win64_arg(s, 2);
             const auto cnt = static_cast<std::uint32_t>(win64_arg(s, 3));
             if (i < 0 || m == 0) return ret(s, kD3dErrInvalidCall);
             const auto* src = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(m));
             if (st.inst) {
                 st.inst->set_matrix_transpose(static_cast<int>(i), src, cnt, element_offset(st, i, el));
             } else {
                 thread_local std::vector<float> tr;
                 tr.resize(static_cast<std::size_t>(cnt) * 16U);
                 const auto* sf = static_cast<const float*>(src);
                 for (std::uint32_t k = 0; k < cnt; ++k) {
                     for (int r = 0; r < 4; ++r) {
                         for (int c = 0; c < 4; ++c) {
                             tr[static_cast<std::size_t>(k) * 16U + r * 4 + c] =
                                 sf[static_cast<std::size_t>(k) * 16U + c * 4 + r];
                         }
                     }
                 }
                 set_value(st, i, el, tr.data(), tr.size() * 4U);
             }
             ret(s, 0);
         })},
        // SetTexture(handle, texture): remembered per parameter for the R5 device's samplers.
        {"SetTexture", either(ok, [ret](CpuState& s, EffectState& st) {
             std::uint32_t el = 0;
             const long i = resolve_param(st, win64_arg(s, 1), el);
             if (i < 0) return ret(s, kD3dErrInvalidCall);
             const std::uint64_t tex = win64_arg(s, 2);
             st.textures[static_cast<std::size_t>(i)] = tex;
             if (st.inst) st.inst->set_texture(static_cast<int>(i), tex);
             ret(s, 0);
         })},
    });
    make_table(Kind::effect_pool, 0, com::kID3DXEffectPool, {});
    make_table(Kind::buffer, 0, com::kID3DXBuffer, {
        {"GetBufferPointer", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
             std::vector<std::uint8_t>* mem = bytes(o, 0);
             ret(s, mem == nullptr ? 0 : static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mem->data())));
         }},
        {"GetBufferSize", [ret](CpuState& s, Obj& o, std::uint64_t) { ret(s, o.sizes.empty() ? 0 : o.sizes[0]); }},
    });

    // DirectInput 8 (A and W): live keyboard & mouse devices when `input_hub` is attached.
    for (int v = 0; v < 2; ++v) {
        make_table(Kind::dinput, v, v == 0 ? com::kIDirectInput8A : com::kIDirectInput8W, {
            // CreateDevice(rguid, ppDevice, pUnkOuter)
            {"CreateDevice", [this, ret, v](CpuState& s, Obj&, std::uint64_t self) {
                 if (win64_arg(s, 2) == 0) return ret(s, kD3dErrInvalidCall);
                 const std::uint64_t dev_addr = create(Kind::didevice, v, {}, self);
                 const std::uint64_t rguid = win64_arg(s, 1);
                 if (rguid != 0) {
                     const auto d1 = crt_detail::get<std::uint32_t>(rguid);
                     const std::lock_guard<std::mutex> lock(m_);
                     const auto it = objs_.find(dev_addr);
                     if (it != objs_.end()) {
                         if (d1 == 0x6F1D2B61U) it->second->di_kind = 1;       // GUID_SysKeyboard
                         else if (d1 == 0x6F1D2B60U) it->second->di_kind = 2;  // GUID_SysMouse
                     }
                 }
                 crt_detail::put<std::uint64_t>(win64_arg(s, 2), dev_addr);
                 ret(s, 0);
             }},
            {"EnumDevices", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},  // nothing beyond the system keyboard and mouse
            {"GetDeviceStatus", [ret](CpuState& s, Obj&, std::uint64_t) { ret(s, 0); }},
        });
        make_table(Kind::didevice, v, v == 0 ? com::kIDirectInputDevice8A : com::kIDirectInputDevice8W, {
            // GetDeviceState(cbData, lpvData)
            {"GetDeviceState", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
                 const auto cb = static_cast<std::uint32_t>(win64_arg(s, 1));
                 const std::uint64_t dst = win64_arg(s, 2);
                 if (dst != 0 && cb > 0U) {
                     auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst));
                     if (input_hub != nullptr && (o.di_kind == 1 || cb == 256U)) {
                         input_hub->fill_dinput_keyboard_state(static_cast<std::uint8_t*>(ptr), cb);
                     } else if (input_hub != nullptr && (o.di_kind == 2 || cb == 16U || cb == 20U)) {
                         input_hub->fill_dinput_mouse_state(ptr, cb);
                     } else {
                         std::memset(ptr, 0, cb);
                     }
                 }
                 ret(s, 0);
             }},
            // GetDeviceData(cbObjectData, rgdod, pdwInOut, dwFlags)
            {"GetDeviceData", [this, ret](CpuState& s, Obj& o, std::uint64_t) {
                 const auto stride = static_cast<std::uint32_t>(win64_arg(s, 1));
                 const std::uint64_t rgdod = win64_arg(s, 2);
                 const std::uint64_t pdw_in_out = win64_arg(s, 3);
                 const auto flags = static_cast<std::uint32_t>(win64_arg(s, 4));
                 if (rgdod != 0 && stride != 24U && stride != 16U) {
                     if (pdw_in_out != 0) crt_detail::put<std::uint32_t>(pdw_in_out, 0U);
                     ret(s, 0x80070057U);  // E_INVALIDARG / DIERR_INVALIDPARAM
                     return;
                 }
                 if (pdw_in_out != 0) {
                     if (input_hub != nullptr) {
                         const auto max_n = crt_detail::get<std::uint32_t>(pdw_in_out);
                         const bool peek = (flags & 1U) != 0U;  // DIGDD_PEEK
                         void* out_ptr = (rgdod != 0) ? reinterpret_cast<void*>(static_cast<std::uintptr_t>(rgdod)) : nullptr;
                         const std::uint32_t got = input_hub->read_dinput_events(o.di_kind == 2, stride, out_ptr, max_n, peek);
                         crt_detail::put<std::uint32_t>(pdw_in_out, got);
                     } else {
                         crt_detail::put<std::uint32_t>(pdw_in_out, 0U);
                     }
                 }
                 ret(s, 0);
             }},
            // GetCapabilities(DIDEVCAPS*): attached.
            {"GetCapabilities", [ret](CpuState& s, Obj&, std::uint64_t) {
                 const std::uint64_t p = win64_arg(s, 1);
                 if (p == 0) return ret(s, kD3dErrInvalidCall);
                 crt_detail::put<std::uint32_t>(p + 4, 1);  // dwFlags: DIDC_ATTACHED
                 ret(s, 0);
             }},
        });
    }
}

}  // namespace wse::recomp::shim
