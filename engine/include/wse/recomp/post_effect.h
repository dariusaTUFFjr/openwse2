// The game's post effects (postFX.fx: HDR, depth of field, FXAA, SMAA, sharpening), compiled on a
// PC (2026-12-05).
//
// rglRenderer::initPostFxShaders and rglGraphicsContext::checkLoadingPostEffects load PostFx.fx
// with D3DXCreateEffectFromFileA: HLSL source, which only Windows' D3DX compiles. Its defines are
// the settings (PS_3, FXAA, POSTPROCESS, SMAA, WSE2) and the scene's post effect values
// (postfxTonemapOp, postfxParams1..3 from postfx.txt), and the game loads it again whenever those
// values change. `tools/compile_post_effects.ps1` compiles each setting once on the PC, with the
// values read from four float4 parameters (`wse_postfx_*`) instead, into `<key>.fxo`. Here the
// key is worked out the same way, and the parameters get the values the game asked for.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "wse/recomp/fx_effect.h"

namespace wse::recomp::post_effect {

using ReadFn = std::function<bool(const std::string& path, std::vector<std::uint8_t>& bytes)>;
using Defines = std::vector<std::pair<std::string, std::string>>;

inline constexpr std::uint64_t kFnvBasis = 14695981039346656037ULL;

[[nodiscard]] inline std::uint64_t fnv1a(std::uint64_t h, const std::uint8_t* p, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

// The names of `#include "name"` in `src`, in order (comments included: the PC tool does the same).
[[nodiscard]] inline std::vector<std::string> includes(const std::vector<std::uint8_t>& src) {
    std::vector<std::string> out;
    const std::string text(src.begin(), src.end());
    static constexpr std::string_view kTag = "#include";
    for (std::size_t at = text.find(kTag); at != std::string::npos; at = text.find(kTag, at + 1)) {
        std::size_t i = at + kTag.size();
        while (i < text.size() && std::strchr(" \t\r\n\f\v", text[i]) != nullptr && text[i] != '\0') ++i;
        if (i >= text.size() || text[i] != '"') continue;
        const std::size_t end = text.find('"', i + 1);
        if (end == std::string::npos || end == i + 1) continue;
        out.push_back(text.substr(i + 1, end - i - 1));
    }
    return out;
}

// Whether a define is one of the scene's values, which the compiled file takes as parameters.
[[nodiscard]] inline bool is_scene_value(const std::string& name) {
    return name == "postfxTonemapOp" || name == "postfxParams1" || name == "postfxParams2" || name == "postfxParams3";
}

namespace detail {
inline void add_source(const ReadFn& read, const std::string& dir, const std::string& name,
                       std::set<std::string>& seen, std::uint64_t& h) {
    std::string low = name;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (seen.count(low) != 0U) return;
    std::vector<std::uint8_t> bytes;
    if (!read(dir + name, bytes)) return;
    seen.insert(std::move(low));
    h = fnv1a(h, bytes.data(), bytes.size());
    for (const std::string& inc : includes(bytes)) add_source(read, dir, inc, seen, h);
}
}  // namespace detail

// The compiled file's name for `path` with `defines` (16 hex digits), or "" when `path` cannot be
// read: FNV-1a over the source and each file it includes (depth first, each once, in the source's
// folder), then each define but the scene's values as NAME=VALUE and a newline, those lines sorted.
[[nodiscard]] inline std::string key(const ReadFn& read, const std::string& path, const Defines& defines) {
    const std::size_t slash = path.find_last_of("\\/");
    const std::string dir = slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
    const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    std::set<std::string> seen;
    std::uint64_t h = kFnvBasis;
    detail::add_source(read, dir, name, seen, h);
    if (seen.empty()) return {};
    std::vector<std::string> lines;
    for (const auto& [n, v] : defines) {
        if (!is_scene_value(n)) lines.push_back(n + "=" + v + "\n");
    }
    std::sort(lines.begin(), lines.end());  // byte order, as the PC tool (ordinal)
    for (const std::string& l : lines) h = fnv1a(h, reinterpret_cast<const std::uint8_t*>(l.data()), l.size());
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
    return hex;
}

// The numbers in a define's text after `after` ("(int)" or "float4("; the whole text when absent):
// "((int)1)" -> 1, "(float4( 16.00000f, 1.00000f, 1.00000f, 1.00000f))" -> 16, 1, 1, 1.
[[nodiscard]] inline std::vector<float> numbers(const std::string& text, const char* after) {
    std::vector<float> out;
    const std::size_t at = text.find(after);
    const char* p = text.c_str() + (at == std::string::npos ? 0U : at + std::strlen(after));
    while (*p != '\0' && out.size() < 4U) {
        if (std::strchr("0123456789.+-", *p) == nullptr ||
            (p > text.c_str() && std::isalpha(static_cast<unsigned char>(p[-1])) != 0)) {
            ++p;
            continue;
        }
        char* end = nullptr;
        const float v = std::strtof(p, &end);
        if (end == p) {
            ++p;
            continue;
        }
        out.push_back(v);
        p = end;
    }
    return out;
}

// Sets the compiled effect's `wse_postfx_*` parameters (their default values, before the effect
// is bound) to the scene's values the game passed as defines.
inline void apply_scene_values(fx::Effect& e, const Defines& defines) {
    auto set = [&e](const char* param, const std::vector<float>& v) {
        for (fx::Parameter& p : e.parameters) {
            if (p.type.name != param || p.value.size() < 16U) continue;
            float f[4] = {0.0F, 0.0F, 0.0F, 0.0F};
            for (std::size_t i = 0; i < v.size() && i < 4U; ++i) f[i] = v[i];
            std::memcpy(p.value.data(), f, sizeof(f));
        }
    };
    for (const auto& [n, v] : defines) {
        if (n == "postfxTonemapOp") set("wse_postfx_op", numbers(v, "(int)"));
        else if (n == "postfxParams1") set("wse_postfx_p1", numbers(v, "float4("));
        else if (n == "postfxParams2") set("wse_postfx_p2", numbers(v, "float4("));
        else if (n == "postfxParams3") set("wse_postfx_p3", numbers(v, "float4("));
    }
}

}  // namespace wse::recomp::post_effect
