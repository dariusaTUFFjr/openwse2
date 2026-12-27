// Same-picture shortcuts for known translated shaders (GLSL text from d3d9_shader.h).
//
// Each patch matches its shader's translated text exactly and leaves any other text unchanged, so a
// different shader or a changed translator simply runs unpatched. The SPIR-V cache is keyed by the
// text, so a patched shader gets its own entry.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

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

namespace alpha_detail {

// True when `slice` contains any line assigning to register `reg` with component `ch` in its write mask.
inline bool writes_reg_comp(std::string_view slice, std::string_view reg, char ch) {
    std::size_t pos = 0;
    while (pos < slice.size()) {
        std::size_t end = slice.find('\n', pos);
        if (end == std::string_view::npos) end = slice.size();
        std::string_view line = slice.substr(pos, end - pos);
        std::size_t i = 0;
        while (i < line.size() && line[i] == ' ') ++i;
        if (line.size() - i > reg.size() + 2U && line.compare(i, reg.size(), reg) == 0 && line[i + reg.size()] == '.') {
            std::size_t m = i + reg.size() + 1U;
            bool has_ch = false;
            while (m < line.size() && (line[m] == 'x' || line[m] == 'y' || line[m] == 'z' || line[m] == 'w')) {
                if (line[m] == ch) has_ch = true;
                ++m;
            }
            if (has_ch && m + 2U <= line.size() && line[m] == ' ' && line[m + 1U] == '=') return true;
        }
        pos = end + 1U;
    }
    return false;
}

// Finds the sole line writing `oC0.<mask containing w> = ...;`. Empty if 0 or >1 such lines exist.
inline std::size_t find_unique_oc0_w_write(std::string_view g, std::string_view& out_line) {
    std::size_t found_pos = std::string_view::npos;
    std::size_t pos = 0;
    while (pos < g.size()) {
        std::size_t end = g.find('\n', pos);
        if (end == std::string_view::npos) end = g.size();
        std::string_view line = g.substr(pos, end - pos);
        std::size_t i = 0;
        while (i < line.size() && line[i] == ' ') ++i;
        if (line.size() - i > 6U && line.compare(i, 4U, "oC0.") == 0) {
            std::size_t m = i + 4U;
            bool has_w = false;
            while (m < line.size() && (line[m] == 'x' || line[m] == 'y' || line[m] == 'z' || line[m] == 'w')) {
                if (line[m] == 'w') has_w = true;
                ++m;
            }
            if (has_w && m + 2U <= line.size() && line[m] == ' ' && line[m + 1U] == '=') {
                if (found_pos != std::string_view::npos) return std::string_view::npos;  // >1 write to oC0.w
                found_pos = pos;
                out_line = line;
            }
        }
        pos = end + 1U;
    }
    return found_pos;
}

// Finds `needle` only when anchored at the start of a line (so `"    ..."` cannot match the
// trailing 4 spaces of an 8-space indented statement inside an `if`/`else` branch).
inline std::size_t find_line_anchored(std::string_view gv, std::string_view needle, std::size_t from = 0) {
    std::size_t pos = from;
    while (pos < gv.size()) {
        pos = gv.find(needle, pos);
        if (pos == std::string_view::npos) return std::string_view::npos;
        if (pos == 0 || gv[pos - 1U] == '\n') return pos;
        ++pos;
    }
    return std::string_view::npos;
}

inline std::string early_quad_alpha_block(const std::string& pre_stmt, const std::string& alpha_expr) {
    return "    if (wse_alpha_func != 0) {\n" + pre_stmt +
           "        float wse_ea = " + alpha_expr + ";\n"
           "        float wse_a8 = floor(clamp(wse_ea, 0.0, 1.0) * 255.0 + 0.5);\n"
           "        float wse_ar = u.posfix.y;\n"
           "        bool wse_ok = true;\n"
           "        if (wse_alpha_func == 1) wse_ok = false;\n"
           "        else if (wse_alpha_func == 2) wse_ok = wse_a8 < wse_ar;\n"
           "        else if (wse_alpha_func == 3) wse_ok = wse_a8 == wse_ar;\n"
           "        else if (wse_alpha_func == 4) wse_ok = wse_a8 <= wse_ar;\n"
           "        else if (wse_alpha_func == 5) wse_ok = wse_a8 > wse_ar;\n"
           "        else if (wse_alpha_func == 6) wse_ok = wse_a8 != wse_ar;\n"
           "        else if (wse_alpha_func == 7) wse_ok = wse_a8 >= wse_ar;\n"
           "        float wse_k = wse_ok ? 1.0 : 0.0;\n"
           "        float wse_q = wse_k + abs(dFdxFine(wse_k)) + abs(dFdyFine(wse_k));\n"
           "        if (!(wse_q + abs(dFdxFine(wse_q)) + abs(dFdyFine(wse_q)) > 0.0)) discard;\n"
           "    }\n";
}

}  // namespace alpha_detail

// Shadow-mapped pixel shaders (sampler2DShadow s7) that only apply D3D9 alpha-test in the epilogue
// otherwise execute bump reads and 9-tap shadow-map PCF reads even on fully transparent quads of
// alpha-tested flora/props (72.5% Late-ZS kill rate measured on Mali-G68).
//
// When the final `oC0.w` is provably computed from diffuse `s9` + vertex inputs/constants with zero
// intervening overwrites, hoist an exact 8-bit D3D9 alpha test under `if (wse_alpha_func != 0)`
// using a 2x2 quad-uniform check (`dFdxFine`/`dFdyFine`):
// - Opaque draws (`wse_alpha_func == 0`): specialization constant folds the block away completely
//   (Early-ZS and FPK stay 100% intact).
// - Alpha-tested draws: fully failing 2x2 quads discard before bump/shadow reads; partially passing
//   quads stay intact so mip derivatives are bit-identical and the epilogue discards failing lanes.
// - Reuses the hoisted `s9` sample so passing pixels never sample `s9` twice.
inline bool hoist_alpha_test_before_shadow(std::string& g) {
    using namespace alpha_detail;
    if (g.find("wse_ea") != std::string::npos) return false;
    if (g.find("sampler2DShadow s7;") == std::string::npos) return false;
    if (g.find("sampler2D s9;") == std::string::npos) return false;
    if (g.find("if (wse_alpha_func != 0)") == std::string::npos) return false;

    const std::string_view gv(g);
    const std::size_t shadow_if = find_line_anchored(gv, "    if (((wse_bool_mask & 1u) != 0u)) {\n");
    const std::size_t body_start = find_line_anchored(gv, "    int aL0 = 0;\n");
    if (shadow_if == std::string_view::npos || body_start == std::string_view::npos || shadow_if < body_start) {
        return false;
    }
    const std::size_t insert_top = body_start + std::string_view("    int aL0 = 0;\n").size();

    std::string_view oc_line;
    const std::size_t oc_pos = find_unique_oc0_w_write(gv, oc_line);
    if (oc_pos == std::string_view::npos || oc_pos <= shadow_if) return false;

    // Family A: `rN.xyzw = (texture(s9, (v3).xy)).xyzw;` ... `oC0.w = ((rN).wwww * (v1).wwww).w;`
    // (covers WSE2 16-18 tex PBR/bump/blood shaders).
    for (int r = 0; r <= 7; ++r) {
        const std::string rn = "r" + std::to_string(r);
        const std::string want_oc = "    oC0.w = ((" + rn + ").wwww * (v1).wwww).w;";
        if (oc_line != want_oc) continue;
        const std::string s9_stmt = "    " + rn + ".xyzw = (texture(s9, (v3).xy)).xyzw;\n";
        const std::size_t s9_pos = find_line_anchored(gv, s9_stmt);
        if (s9_pos == std::string_view::npos || s9_pos <= shadow_if || s9_pos >= oc_pos) return false;
        if (find_line_anchored(gv, s9_stmt, s9_pos + 1U) != std::string_view::npos) return false;
        if (writes_reg_comp(gv.substr(s9_pos + s9_stmt.size(), oc_pos - (s9_pos + s9_stmt.size())), rn, 'w')) {
            return false;
        }
        const std::string hoisted =
            "    vec4 wse_s9 = vec4(0.0);\n" +
            early_quad_alpha_block("        wse_s9 = texture(s9, (v3).xy);\n", "((wse_s9).w * (v1).w)");
        const std::string reuse_stmt =
            "    " + rn + ".xyzw = (wse_alpha_func != 0 ? wse_s9 : texture(s9, (v3).xy)).xyzw;\n";
        std::string out;
        out.reserve(g.size() + hoisted.size() + 64U);
        out.append(g, 0, insert_top);
        out += hoisted;
        out.append(g, insert_top, s9_pos - insert_top);
        out += reuse_stmt;
        out.append(g, s9_pos + s9_stmt.size(), std::string::npos);
        g = std::move(out);
        return true;
    }

    // Family B: `r2.xyzw = (texture(s9, (v1).xy)).xyzw;` -> `r0.x = ((r2).wwww).x;` ->
    // `r1.w = ((r0).xxxx * (u.c[11]).xxxx).w;` -> `r1.xyzw = ((r1) * (v0)).xyzw;` -> `oC0.w = ((r1).wwww).w;`
    if (oc_line == "    oC0.w = ((r1).wwww).w;") {
        constexpr std::string_view kS9 = "    r2.xyzw = (texture(s9, (v1).xy)).xyzw;\n";
        constexpr std::string_view kC1 = "    r0.x = ((r2).wwww).x;\n";
        constexpr std::string_view kC2 =
            "    r1.w = ((r0).xxxx * (u.c[11]).xxxx).w;\n    r1.xyzw = ((r1) * (v0)).xyzw;\n";
        const std::size_t p0 = find_line_anchored(gv, kS9);
        const std::size_t p1 = p0 == std::string_view::npos ? std::string_view::npos : find_line_anchored(gv, kC1, p0 + kS9.size());
        const std::size_t p2 = p1 == std::string_view::npos ? std::string_view::npos : find_line_anchored(gv, kC2, p1 + kC1.size());
        if (p0 != std::string_view::npos && p0 > shadow_if && p2 != std::string_view::npos && p2 < oc_pos &&
            find_line_anchored(gv, kS9, p0 + 1U) == std::string_view::npos &&
            !writes_reg_comp(gv.substr(p0 + kS9.size(), p1 - (p0 + kS9.size())), "r2", 'w') &&
            !writes_reg_comp(gv.substr(p1 + kC1.size(), p2 - (p1 + kC1.size())), "r0", 'x') &&
            !writes_reg_comp(gv.substr(p2 + kC2.size(), oc_pos - (p2 + kC2.size())), "r1", 'w')) {
            const std::string hoisted =
                "    vec4 wse_s9 = vec4(0.0);\n" +
                early_quad_alpha_block("        wse_s9 = texture(s9, (v1).xy);\n",
                                       "(((wse_s9).w * (u.c[11]).x) * (v0).w)");
            constexpr std::string_view kReuse =
                "    r2.xyzw = (wse_alpha_func != 0 ? wse_s9 : texture(s9, (v1).xy)).xyzw;\n";
            std::string out;
            out.reserve(g.size() + hoisted.size() + 64U);
            out.append(g, 0, insert_top);
            out += hoisted;
            out.append(g, insert_top, p0 - insert_top);
            out.append(kReuse);
            out.append(g, p0 + kS9.size(), std::string::npos);
            g = std::move(out);
            return true;
        }
    }

    // Family C: `r0.xyzw = (texture(s9, (v1).xy)).xyzw;` -> `r0.xyzw = ((r0) * (u.c[8])).xyzw;` (before s7) ->
    // `r2.w = ((r0).wwww).w; r1.w = ((v0).wwww).w; r0.xyzw = ((r1) * (r2)).xyzw;` -> `oC0.w = ((r0).wwww).w;`
    if (oc_line == "    oC0.w = ((r0).wwww).w;") {
        constexpr std::string_view kC0 = "    r0.xyzw = ((r0) * (u.c[8])).xyzw;\n";
        constexpr std::string_view kC1 =
            "    r2.w = ((r0).wwww).w;\n    r1.w = ((v0).wwww).w;\n    r0.xyzw = ((r1) * (r2)).xyzw;\n";
        const std::size_t p0 = find_line_anchored(gv, kC0);
        const std::size_t p1 = find_line_anchored(gv, kC1);
        if (p0 != std::string_view::npos && p0 < shadow_if && p1 != std::string_view::npos && p1 > shadow_if &&
            p1 < oc_pos &&
            !writes_reg_comp(gv.substr(p0 + kC0.size(), p1 - (p0 + kC0.size())), "r0", 'w') &&
            !writes_reg_comp(gv.substr(p1 + kC1.size(), oc_pos - (p1 + kC1.size())), "r0", 'w')) {
            const std::string hoisted = early_quad_alpha_block("", "((v0).w * (r0).w)");
            std::string out;
            out.reserve(g.size() + hoisted.size());
            out.append(g, 0, shadow_if);
            out += hoisted;
            out.append(g, shadow_if, std::string::npos);
            g = std::move(out);
            return true;
        }
    }

    return false;
}

namespace bone_detail {

// `rN.xyz = ` or `rN.xyzw = ` at the top level of main(): the register's name, or empty.
inline std::string_view assigned_reg(std::string_view line, std::string_view& comps) {
    if (line.size() < 12U || line.substr(0, 5) != "    r" || line[5] < '0' || line[5] > '9') return {};
    std::size_t e = 6U;
    while (e < line.size() && line[e] >= '0' && line[e] <= '9') ++e;
    if (e >= line.size() || line[e] != '.') return {};
    const std::size_t eq = line.find(" = ", e);
    if (eq == std::string_view::npos) return {};
    comps = line.substr(e + 1U, eq - e - 1U);
    return line.substr(4, e - 4U);
}

// The a0 component of the line's bone matrix read (`u.c[clamp(a0.y + 1, 0, 255)]`), or 0.
inline char bone_index(std::string_view line) {
    constexpr std::string_view kRead = "u.c[clamp(a0.";
    const std::size_t p = line.find(kRead);
    return p == std::string_view::npos || p + kRead.size() >= line.size() ? '\0' : line[p + kRead.size()];
}

// Whether the line reads a bone matrix's row 1 (`u.c[clamp(a0.y + 1, 0, 255)]`), which starts a bone.
// The upper bound is the shader's own last register once `bound_relative_constants` has run.
inline bool reads_row_1(std::string_view line) {
    constexpr std::string_view kRow = " + 1, 0, ";
    const std::size_t p = line.find(kRow);
    if (p == std::string_view::npos) return false;
    const std::size_t e = line.find_first_not_of("0123456789", p + kRow.size());
    return e != std::string_view::npos && e > p + kRow.size() && line.substr(e, 2U) == ")]";
}

// Whether no line after `at` (at the top level) reads `reg`'s components `live` before they are
// written again. A write in an `if` or a loop counts up to that block's end only: it may not run.
inline bool unused_after(const std::vector<std::string_view>& lines, std::size_t at, std::string_view reg,
                         std::string live) {
    constexpr std::string_view kComps = "xyzw";
    const std::string use = "(" + std::string(reg) + ")";
    std::vector<std::string> outer;  // `live` at the start of each open block
    for (std::size_t i = at + 1U; i < lines.size() && (!live.empty() || !outer.empty()); ++i) {
        const std::string_view l = lines[i];
        const std::size_t text = std::min(l.find_first_not_of(' '), l.size());
        if (l.substr(text).starts_with('}')) {
            if (outer.empty()) return true;  // the end of main()
            live = outer.back();
            outer.pop_back();
        }
        // A read takes the components the line writes (through its swizzle), except in a dot product
        // or a texture read, or in a line that is not a plain `dst.comps = (...).comps;`: all four.
        std::string_view whole = kComps;
        const std::size_t eq = l.find(" = ");
        const std::size_t dot = eq == std::string_view::npos ? eq : l.rfind('.', eq);
        if (dot != std::string_view::npos && l.find("dot(") == std::string_view::npos &&
            l.find("texture") == std::string_view::npos) {
            const std::string_view c = l.substr(dot + 1U, eq - dot - 1U);
            const std::string tail = ")." + std::string(c) + ";";
            if (!c.empty() && c.find_first_not_of(kComps) == std::string_view::npos && l.ends_with(tail)) whole = c;
        }
        for (std::size_t p = l.find(use); p != std::string_view::npos; p = l.find(use, p + 1U)) {
            const std::size_t c = p + use.size();
            std::string read(whole);
            if (c < l.size() && l[c] == '.') {
                const std::size_t e = std::min(l.find_first_not_of(kComps, c + 1U), l.size());
                const std::string_view swz = l.substr(c + 1U, e - c - 1U);
                read = swz;
                if (swz.size() == 4U && e < l.size() && l[e] != '.') {  // only what reaches the written components
                    read.clear();
                    for (const char w : whole) read += swz[kComps.find(w)];
                }
            }
            if (live.find_first_of(read) != std::string::npos) return false;
        }
        std::string_view comps;
        if (text >= 4U && assigned_reg(l.substr(text - 4U), comps) == reg) {
            std::erase_if(live, [&](char c) { return comps.find(c) != std::string_view::npos; });
        }
        if (l.ends_with('{')) outer.push_back(live);
    }
    return true;
}

}  // namespace bone_detail

// WSE2's skinned vertex shaders read four bone matrices per vertex and weight the results, also for
// the bones with weight 0. Reading them is most of what these shaders cost on Mali (21 of the
// position stage's 21 load/store cycles, Mali Offline Compiler), and in World of Vasnar's armours
// and horses a vertex has 1.7-1.9 bones on average.
//
// The translated text has, per bone and attribute, three or four lines that build `rN` from the
// matrix `u.c[a0.k + 0..3]`, then one line that multiplies it by the weight (`vinW.k`) and may add
// another register. All of a bone's lines move into one `if (weight != 0)` before its first use
// and the multiply lines stay as they are, so a bone in use is computed as before and an unused one
// adds 0 * 0 in place of 0 * M. The first weight (.x) is always computed.
//
// `wse_out_mask` bit 31 (no output has it) turns the test off, for comparing.
inline bool skip_unused_bones(std::string& g) {
    using namespace bone_detail;
    if (g.find("wse_bone") != std::string::npos || g.find("wse_out_mask") == std::string::npos) return false;
    std::vector<std::string_view> lines;
    for (std::size_t p = 0; p < g.size();) {
        const std::size_t e = std::min(g.find('\n', p), g.size());
        lines.push_back(std::string_view(g).substr(p, e - p));
        p = e + 1U;
    }

    struct Block {
        std::size_t first = 0, last = 0;  // `last`: the multiply line
        std::string reg, comps, weight;
        char bone = 0;
        std::uint32_t a0_gen = 0;  // how often a0.<bone> was written before the block
    };
    std::vector<Block> blocks;
    std::array<std::uint32_t, 4> a0_gen{};
    constexpr std::string_view kComps = "xyzw";
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::size_t a0 = lines[i].find("a0.");
        if (a0 != std::string_view::npos && lines[i].find_first_not_of(' ') == a0) {
            for (std::size_t c = a0 + 3U; c < lines[i].size() && kComps.find(lines[i][c]) != std::string_view::npos; ++c) {
                ++a0_gen[kComps.find(lines[i][c])];
            }
            continue;
        }
        std::string_view comps;
        const std::string_view reg = assigned_reg(lines[i], comps);
        const char bone = bone_index(lines[i]);
        const std::size_t bone_slot = kComps.find(bone);
        // The first line multiplies row 1 and reads no register: the block starts `rN` anew.
        if (reg.empty() || (comps != "xyz" && comps != "xyzw") || bone_slot == std::string_view::npos ||
            !reads_row_1(lines[i]) || lines[i].find("(r") != std::string_view::npos) {
            continue;
        }
        std::size_t j = i + 1U;
        for (std::string_view c2; j < lines.size() && bone_index(lines[j]) == bone &&
                                  assigned_reg(lines[j], c2) == reg && c2 == comps;) {
            ++j;
        }
        if (j - i != comps.size() || j >= lines.size()) continue;
        // Only `rN` itself, inputs and constants: the block may then run earlier.
        const std::string self = "(" + std::string(reg) + ")";
        bool own = true;
        for (std::size_t n = i; n < j; ++n) {
            for (std::size_t p = lines[n].find("(r"); p != std::string_view::npos; p = lines[n].find("(r", p + 1U)) {
                own = own && lines[n].substr(p, self.size()) == self;
            }
        }
        if (!own) continue;
        // `rD.xyz = ((rN) * (vinW).yyyy).xyz;` or `rD.xyz = ((rN) * (vinW).yyyy + (rA)).xyz;`
        std::string_view dst_comps;
        const std::string_view dst = assigned_reg(lines[j], dst_comps);
        const std::string head = " = ((" + std::string(reg) + ") * (vin";
        const std::size_t h = lines[j].find(head);
        if (dst.empty() || dst_comps != comps || h == std::string_view::npos) continue;
        const std::size_t vin = h + head.size() - 3U;
        const std::size_t close = lines[j].find(").", vin);
        if (close == std::string_view::npos || close + 6U > lines[j].size()) continue;
        const char w = lines[j][close + 2U];
        if ((w != 'y' && w != 'z' && w != 'w') || lines[j].substr(close + 2U, 4) != std::string(4, w)) continue;
        // What is left of an unused bone must not matter: `rN` is this line's result or not read again.
        if (lines[j].find(self, close) != std::string_view::npos ||
            (dst != reg && !unused_after(lines, j, reg, std::string(comps)))) {
            return false;
        }
        blocks.push_back({i, j, std::string(reg), std::string(comps),
                          std::string(lines[j].substr(vin, close - vin)) + "." + w, bone, a0_gen[bone_slot]});
        i = j;
    }
    if (blocks.empty()) return false;

    std::string out;
    out.reserve(g.size() + 1024U);
    std::vector<bool> placed(blocks.size(), false);
    std::size_t line = 0;
    for (std::size_t b = 0; b < blocks.size(); ++b) {
        for (; line < blocks[b].first; ++line) out.append(lines[line]).append("\n");
        if (!placed[b]) {
            std::string decl, body;
            for (std::size_t k = b; k < blocks.size(); ++k) {
                const Block& bk = blocks[k];
                if (bk.bone != blocks[b].bone || bk.a0_gen != blocks[b].a0_gen || bk.weight != blocks[b].weight) continue;
                placed[k] = true;
                const std::string name = "wse_bone" + std::to_string(k);
                decl += "    vec4 " + name + " = vec4(0.0);\n";
                for (std::size_t n = bk.first; n < bk.last; ++n) {
                    std::string l(lines[n]);
                    l.replace(4U, bk.reg.size(), name);
                    const std::string use = "(" + bk.reg + ")";
                    for (std::size_t p = l.find(use); p != std::string::npos; p = l.find(use, p + name.size())) {
                        l.replace(p + 1U, bk.reg.size(), name);
                    }
                    body += "    " + l + "\n";
                }
            }
            out += decl + "    if ((wse_out_mask & 0x80000000u) != 0u || " + blocks[b].weight + " != 0.0) {\n" + body +
                   "    }\n";
        }
        out += "    " + blocks[b].reg + "." + blocks[b].comps + " = wse_bone" + std::to_string(b) + "." +
               blocks[b].comps + ";\n";
        line = blocks[b].last;
    }
    for (; line < lines.size(); ++line) out.append(lines[line]).append("\n");
    g = std::move(out);
    return true;
}

// Whether a vertex shader's output position is just its input v<reg>: one line writes the position
// register (oPos, or the o# that gl_Position is taken from), at the top level.
inline bool copies_position(std::string_view g, std::uint32_t reg) {
    constexpr std::string_view kFrom = "\n    gl_Position = ";
    const std::size_t p = g.find(kFrom);
    if (p == std::string_view::npos || g.find(kFrom, p + 1U) != std::string_view::npos) return false;
    const std::size_t from = p + kFrom.size();
    const std::string out(g.substr(from, g.find(';', from) - from));
    const std::string copy = "\n    " + out + ".xyzw = ((vin" + std::to_string(reg) + ")).xyzw;\n";
    const std::string any = " " + out + ".";
    const std::size_t at = g.find(copy);
    return at != std::string_view::npos && g.find(any) == at + 4U && g.find(any, at + 5U) == std::string_view::npos;
}

}  // namespace wse::recomp::d3d9sh
