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

// The character shadow's shape (5 reads of its texture) times the vertex alpha, into r0.y.
inline constexpr std::string_view kShadowShape =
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

// The sun amount (r0.x, from the shadow map) plus 0.05, then times the shape: the shadow's alpha.
inline constexpr std::string_view kSunBias =
    "    r0.x = ((r0).xxxx + (vec4(0.0625, 0.0500000007, -0.0234375, 0.0234375)).yyyy).x;\n";
inline constexpr std::string_view kTimesShape = "    r0.x = ((r0).xxxx * (r0).yyyy).x;\n";
inline constexpr std::string_view kSunStart = "    if (((wse_bool_mask & 1u) != 0u)) {\n";

}  // namespace patch_detail

// Warband's `character_shadow` (soft shadow-map variant, WSE2's mb_wse2_3_0.fxo): its alpha is
// (sun + 0.05) * shape, and the sun amount takes up to 10 shadow-map reads. Where the shape is 0 the
// alpha is 0 whatever the sun, so the sun reads are skipped there: the shape is computed first
// (registers renamed q0..q3, copied back where it used to run, so every register ends as before) and
// the sun reads run unless the whole 2x2 pixel quad has shape 0 (derivatives stay defined for the
// quads that read). Output is bit-identical. True when the text matched and was patched.
inline bool skip_empty_character_shadow(std::string& g) {
    using namespace patch_detail;
    const std::size_t shape = g.find(kShadowShape);
    if (shape == std::string::npos || g.find(kShadowShape, shape + 1U) != std::string::npos) return false;
    const std::size_t bias = shape - kSunBias.size();
    if (shape < kSunBias.size() || g.compare(bias, kSunBias.size(), kSunBias) != 0) return false;
    if (g.compare(shape + kShadowShape.size(), kTimesShape.size(), kTimesShape) != 0) return false;
    const std::size_t sun = g.find(kSunStart);
    if (sun == std::string::npos || sun > bias || g.find(kSunStart, sun + 1U) != std::string::npos) return false;
    if (g.compare(bias - 6U, 6U, "    }\n") != 0) return false;  // the sun block ends right before the bias

    std::string moved(kShadowShape);
    for (std::size_t i = 1U; i + 1U < moved.size(); ++i) {  // r0..r3 -> q0..q3
        const bool reg = moved[i] == 'r' && moved[i + 1U] >= '0' && moved[i + 1U] <= '3';
        if (reg && (moved[i - 1U] == '(' || moved[i - 1U] == ' ')) moved[i] = 'q';
    }
    const std::string sun_block = g.substr(sun, bias - sun);
    std::string out;
    out.reserve(g.size() + 1024U);
    out.append(g, 0, sun);
    out += "    vec4 q0 = vec4(0.0);\n    vec4 q1 = vec4(0.0);\n    vec4 q2 = vec4(0.0);\n    vec4 q3 = vec4(0.0);\n";
    out += moved;
    out += "    float wse_e = abs(q0.y);\n";
    out += "    float wse_w = wse_e + abs(dFdxFine(wse_e)) + abs(dFdyFine(wse_e));\n";
    out += "    if (wse_w + abs(dFdxFine(wse_w)) + abs(dFdyFine(wse_w)) != 0.0) {\n";
    out += sun_block;
    out += "    } else {\n        r0.x = 0.0;\n    }\n";
    out += kSunBias;
    out += "    r0.yzw = q0.yzw;\n    r1 = q1;\n    r2 = q2;\n    r3 = q3;\n";
    out.append(g, shape + kShadowShape.size(), std::string::npos);
    g = std::move(out);
    return true;
}

}  // namespace wse::recomp::d3d9sh
