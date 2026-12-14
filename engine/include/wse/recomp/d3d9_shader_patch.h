// Same-picture shortcuts for known translated pixel shaders (GLSL text from d3d9_shader.h).
//
// Each patch matches its shader's translated text exactly and leaves any other text unchanged, so a
// different shader or a changed translator simply runs unpatched. The SPIR-V cache is keyed by the
// text, so a patched shader gets its own entry.
#pragma once

#include <string>
#include <string_view>

namespace wse::recomp::d3d9sh {

namespace patch_detail {

// 5-tap character shadow shape (SHDWNVIDIA soft shadow variant) -> r0.y.
inline constexpr std::string_view kShadowShapeNvidia =
    "    r1.xyzw = (texture(s12, (v1).xy)).xyzw;\n"
    "    r0.y = (clamp((-(vec4(-1.0, 0.0, 2.0, 4.0)).xxxx) + (-(v1).yyyy), 0.0, 1.0)).y;\n"
    "    r0.y = ((r0).yyyy * (r0).yyyy).y;\n"
    "    r2.xyzw = ((r0).yyyy * (vec4(0.0625, 0.0500000007, -0.0234375, 0.0234375)).zwww + (v1).xyxy).xyzw;\n"
    "    r3.xyzw = (texture(s12, (r2).xy)).xyzw;\n"
    "    r0.z = ((r1).xxxx + (r3).wwww).z;\n"
    "    r1.xyzw = (texture(s12, (r2).zwzw.xy)).xyzw;\n"
    "    r0.z = ((r0).zzzz + (r1).wwww).z;\n"
    "    r1.xy = ((r0).yyyy * (vec4(0.0, 0.046875, 0.0703125, 0.200000003)) + (v1)).xy;\n"
    "    r1.xyzw = (texture(s12, (r1).xy)).xyzw;\n"
    "    r0.z = ((r0).zzzz + (r1).wwww).z;\n"
    "    r0.yw = ((r0).yyyy * (vec4(0.0, 0.046875, 0.0703125, 0.200000003)).xxzz + (v1).xxzy).yw;\n"
    "    r1.xyzw = (texture(s12, (r0).ywzw.xy)).xyzw;\n"
    "    r0.y = ((r0).zzzz + (r1).wwww).y;\n"
    "    r0.y = ((r0).yyyy * (v2).wwww).y;\n";

// 5-tap character shadow shape (SHDW software PCF variant) -> r0.y.
inline constexpr std::string_view kShadowShapeShdw =
    "    r1.xyzw = (texture(s12, (v1).xy)).xyzw;\n"
    "    r0.y = (clamp((vec4(-1.0, 0.0, 1.0, 2.0)).zzzz + (-(v1).yyyy), 0.0, 1.0)).y;\n"
    "    r0.y = ((r0).yyyy * (r0).yyyy).y;\n"
    "    r2.xyzw = ((r0).yyyy * (vec4(0.0500000007, -0.0234375, 0.0234375, 0.200000003)).yzzz + (v1).xyxy).xyzw;\n"
    "    r3.xyzw = (texture(s12, (r2).xy)).xyzw;\n"
    "    r0.z = ((r1).xxxx + (r3).wwww).z;\n"
    "    r1.xyzw = (texture(s12, (r2).zwzw.xy)).xyzw;\n"
    "    r0.z = ((r0).zzzz + (r1).wwww).z;\n"
    "    r1.xy = ((r0).yyyy * (vec4(0.0, 0.046875, 0.0703125, 0.0)) + (v1)).xy;\n"
    "    r1.xyzw = (texture(s12, (r1).xy)).xyzw;\n"
    "    r0.z = ((r0).zzzz + (r1).wwww).z;\n"
    "    r0.yw = ((r0).yyyy * (vec4(0.0, 0.046875, 0.0703125, 0.0)).xxzz + (v1).xxzy).yw;\n"
    "    r1.xyzw = (texture(s12, (r0).ywzw.xy)).xyzw;\n"
    "    r0.y = ((r0).zzzz + (r1).wwww).y;\n"
    "    r0.y = ((r0).yyyy * (v2).wwww).y;\n";

// 1-tap character shadow shape (character_shadow_new_* variants) -> r0.y.
inline constexpr std::string_view kShadowShapeNew =
    "    r1.xyzw = (texture(s12, (v1).xy)).xyzw;\n"
    "    r0.y = ((r1).xxxx * (v2).wwww).y;\n";

// Sun amount plus 0.05, then multiplied by the shape (r0.y).
inline constexpr std::string_view kSunBiasNvidia =
    "    r0.x = ((r0).xxxx + (vec4(0.0625, 0.0500000007, -0.0234375, 0.0234375)).yyyy).x;\n";
inline constexpr std::string_view kSunBiasNewNvidia =
    "    r0.x = ((r0).xxxx + (vec4(0.0625, 0.0500000007, 0.0, 0.0)).yyyy).x;\n";
inline constexpr std::string_view kSunBiasShdw =
    "    r0.x = ((r1).xxxx + (vec4(0.0500000007, -0.0234375, 0.0234375, 0.200000003)).xxxx).x;\n";
inline constexpr std::string_view kSunBiasNewShdw =
    "    r0.x = ((r1).xxxx + (vec4(0.0500000007, 0.0, 0.0, 0.0)).xxxx).x;\n";

inline constexpr std::string_view kTimesShape = "    r0.x = ((r0).xxxx * (r0).yyyy).x;\n";
inline constexpr std::string_view kTimesShapeNew = "    oC0.w = (clamp((r0).xxxx * (r0).yyyy, 0.0, 1.0)).w;\n";
inline constexpr std::string_view kSunStart = "    if (((wse_bool_mask & 1u) != 0u)) {\n";

struct ShadowVariant {
    std::string_view shape;
    std::string_view sun_bias;
    std::string_view times_shape;
    std::string_view sun_zero_stmt;
    bool copy_q2_q3;
};

inline constexpr ShadowVariant kShadowVariants[] = {
    {kShadowShapeNvidia, kSunBiasNvidia, kTimesShape, "        r0.x = 0.0;\n", true},
    {kShadowShapeNew, kSunBiasNewNvidia, kTimesShapeNew, "        r0.x = 0.0;\n", false},
    {kShadowShapeShdw, kSunBiasShdw, kTimesShape, "        r1.x = 0.0;\n", true},
    {kShadowShapeNew, kSunBiasNewShdw, kTimesShapeNew, "        r1.x = 0.0;\n", false},
};

}  // namespace patch_detail

// Warband's `character_shadow*` (SHDWNVIDIA / SHDW / new_SHDWNVIDIA / new_SHDW in WSE2's
// mb_wse2_3_0.fxo): alpha is (sun + 0.05) * shape, where sun takes 9..20 shadow-map reads and
// shape is (s12 taps) * v2.w. Where the whole 2x2 quad has v2.w == 0 we skip the shape reads too,
// and where the whole 2x2 quad has shape == 0 we skip the sun shadow-map reads (derivatives stay
// defined for active quads). Registers used by the hoisted shape are renamed q0..q3 and copied
// back after sun bias so every live register matches the unpatched shader. Output is bit-identical.
// Returns true when the text matched one of the known variants and was patched.
inline bool skip_empty_character_shadow(std::string& g) {
    using namespace patch_detail;
    for (const ShadowVariant& v : kShadowVariants) {
        const std::size_t shape = g.find(v.shape);
        if (shape == std::string::npos || g.find(v.shape, shape + 1U) != std::string::npos) continue;
        if (shape < v.sun_bias.size()) continue;
        const std::size_t bias = shape - v.sun_bias.size();
        if (g.compare(bias, v.sun_bias.size(), v.sun_bias) != 0) continue;
        if (g.compare(shape + v.shape.size(), v.times_shape.size(), v.times_shape) != 0) continue;
        const std::size_t sun = g.find(kSunStart);
        if (sun == std::string::npos || sun > bias || g.find(kSunStart, sun + 1U) != std::string::npos) continue;
        if (bias < 6U || g.compare(bias - 6U, 6U, "    }\n") != 0) continue;

        std::string moved(v.shape);
        for (std::size_t i = 1U; i + 1U < moved.size(); ++i) {  // r0..r3 -> q0..q3
            const bool reg = moved[i] == 'r' && moved[i + 1U] >= '0' && moved[i + 1U] <= '3';
            if (reg && (moved[i - 1U] == '(' || moved[i - 1U] == ' ')) moved[i] = 'q';
        }
        const std::string sun_block = g.substr(sun, bias - sun);
        std::string out;
        out.reserve(g.size() + 1280U);
        out.append(g, 0, sun);
        out += "    vec4 q0 = vec4(0.0);\n    vec4 q1 = vec4(0.0);\n";
        if (v.copy_q2_q3) {
            out += "    vec4 q2 = vec4(0.0);\n    vec4 q3 = vec4(0.0);\n";
        }
        out += "    float wse_v = abs(v2.w);\n";
        out += "    float wse_vw = wse_v + abs(dFdxFine(wse_v)) + abs(dFdyFine(wse_v));\n";
        out += "    if (wse_vw + abs(dFdxFine(wse_vw)) + abs(dFdyFine(wse_vw)) != 0.0) {\n";
        out += moved;
        out += "    }\n";
        out += "    float wse_e = abs(q0.y);\n";
        out += "    float wse_w = wse_e + abs(dFdxFine(wse_e)) + abs(dFdyFine(wse_e));\n";
        out += "    if (wse_w + abs(dFdxFine(wse_w)) + abs(dFdyFine(wse_w)) != 0.0) {\n";
        out += sun_block;
        out += "    } else {\n";
        out += v.sun_zero_stmt;
        out += "    }\n";
        out += v.sun_bias;
        out += "    r0.yzw = q0.yzw;\n    r1 = q1;\n";
        if (v.copy_q2_q3) {
            out += "    r2 = q2;\n    r3 = q3;\n";
        }
        out.append(g, shape + v.shape.size(), std::string::npos);
        g = std::move(out);
        return true;
    }
    return false;
}

}  // namespace wse::recomp::d3d9sh
