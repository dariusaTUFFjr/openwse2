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

}  // namespace wse::recomp::d3d9sh
