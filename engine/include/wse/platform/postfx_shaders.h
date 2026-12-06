// Platform seam: R5b Vulkan fullscreen post-processing shaders and push-constant
// helpers (`docs/RECOMP_PLAN.md` "R5 — Graphics").
//
// Port infrastructure, not a reconstruction: mirrors no retail v1.1.5.6 layout
// and carries no PE/PDB citations. Standard library only; `<vulkan/vulkan.h>`
// stays out of portable engine headers.
//
// Shaders use GLSL 450 (Vulkan 1.0 / SPIR-V 1.0 compatible, fp32, no
// extensions). All fragment shaders share `kPostVertex` (`location = 0` `vec2 uv`)
// and bind the input colour image at `set = 0, binding = 0` (`sampler2D src`).

#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace wse::platform {

// Fullscreen triangle vertex shader generated from `gl_VertexIndex` (draw 3
// vertices with no vertex buffer). Covers NDC [-1, 1]^2 and outputs
// top-left-origin `uv` in [0, 1]^2 across the viewport. `rot` (vertex push
// constant at offset 16, after the fragment shaders' 16 bytes) turns the picture
// for a pre-rotated swapchain: 1, 2, 3 = the surface's ROTATE_90/180/270.
inline constexpr std::string_view kPostVertex = R"glsl(#version 450

layout(push_constant) uniform PV { layout(offset = 16) uint rot; } pv;
layout(location = 0) out vec2 uv;

void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    uv = p;
    vec2 q = p * 2.0 - 1.0;
    if (pv.rot == 1u) q = vec2(-q.y, q.x);
    else if (pv.rot == 2u) q = -q;
    else if (pv.rot == 3u) q = vec2(q.y, -q.x);
    gl_Position = vec4(q, 0.0, 1.0);
}
)glsl";

// Byte offset of `kPostVertex`'s `rot` push constant.
inline constexpr unsigned kPostVertexRotOffset = 16U;

// 1:1 passthrough copy shader for rendering the backbuffer (and optional touch
// overlay) straight into the swapchain when no post-FX passes are active.
inline constexpr std::string_view kPostCopy = R"glsl(#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 fragColor;

layout(set = 0, binding = 0) uniform sampler2D src;

void main() {
    ivec2 sz = textureSize(src, 0);
    ivec2 mx = max(sz - ivec2(1), ivec2(0));
    fragColor = texelFetch(src, clamp(ivec2(uv * vec2(sz)), ivec2(0), mx), 0);
}
)glsl";

// Ported from AMD FidelityFX Super Resolution 1.0 RCAS (`ffx-fsr/ffx_fsr1.h` +
// `ffx-fsr/ffx_a.h`, GPUOpen-Effects/FidelityFX-FSR commit
// `a21ffb8f6c13233ba336352bdff293894c706575`) to plain fp32 GLSL 450.
// Push constant `con.x` is `exp2(-sharpness_stops)` from `rcas_constants()`.
//
// Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files(the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and / or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions :
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
inline constexpr std::string_view kFsrRcas = R"glsl(#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 fragColor;

// Colour maths in 16-bit (`mediump`), as AMD's FsrRcasH: Mali runs fp16 at twice the fp32 rate.
// Pixel positions stay 32-bit. The fp32 bit trick for 1/x is gone (an exact divide), and the 0/0
// guards are 2^-14, the smallest normal fp16 (1e-6 would flush to zero).
layout(set = 0, binding = 0) uniform mediump sampler2D src;

layout(push_constant) uniform Push {
    vec4 con;
} pc;

void main() {
    const mediump float rcasLimit = 0.25 - (1.0 / 16.0);
    const mediump float kTiny = 1.0 / 16384.0;
    ivec2 sz = textureSize(src, 0);
    ivec2 mx = max(sz - ivec2(1), ivec2(0));
    ivec2 sp = ivec2(uv * vec2(sz));

    mediump vec3 b = texelFetch(src, clamp(sp + ivec2(0, -1), ivec2(0), mx), 0).rgb;
    mediump vec3 d = texelFetch(src, clamp(sp + ivec2(-1, 0), ivec2(0), mx), 0).rgb;
    mediump vec4 ee = texelFetch(src, clamp(sp, ivec2(0), mx), 0);
    mediump vec3 e = ee.rgb;
    mediump vec3 f = texelFetch(src, clamp(sp + ivec2(1, 0), ivec2(0), mx), 0).rgb;
    mediump vec3 h = texelFetch(src, clamp(sp + ivec2(0, 1), ivec2(0), mx), 0).rgb;

    mediump vec3 mn4 = min(min(b, d), min(f, h));
    mediump vec3 mx4 = max(max(b, d), max(f, h));

    // Guard 0/0 on flat black (mx4 == 0) or flat white (mn4 == 1) regions.
    mediump vec3 hitMin = min(mn4, e) / max(4.0 * mx4, vec3(kTiny));
    mediump vec3 hitMax = (1.0 - max(mx4, e)) / min(4.0 * mn4 - 4.0, vec3(-kTiny));
    mediump vec3 lobeRGB = max(-hitMin, hitMax);
    mediump float lobeMax = max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b));
    mediump float sharp = pc.con.x;
    mediump float lobe = max(-rcasLimit, min(lobeMax, 0.0)) * sharp;

    mediump float rcpL = 1.0 / (4.0 * lobe + 1.0);
    mediump vec3 pix = (lobe * b + lobe * d + lobe * h + lobe * f + e) * rcpL;
    fragColor = vec4(pix, ee.a);
}
)glsl";

// Ported from AMD FidelityFX CAS (`ffx-cas/ffx_cas.h` + `ffx-fsr/ffx_a.h`,
// GPUOpen-Effects/FidelityFX-CAS commit
// `9fabcc9a2c45f958aff55ddfda337e74ef894b7f`) sharpen-only path (`noScaling = true`)
// to plain fp32 GLSL 450. Push constant `sharpness` is in [0, 1].
//
// Copyright (c) 2017-2019 Advanced Micro Devices, Inc. All rights reserved.
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
// of the Software, and to permit persons to whom the Software is furnished to do
// so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
inline constexpr std::string_view kCas = R"glsl(#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 fragColor;

layout(set = 0, binding = 0) uniform sampler2D src;

layout(push_constant) uniform Push {
    float sharpness;
} pc;

float casAprxLoSqrt(float a) {
    return uintBitsToFloat((floatBitsToUint(a) >> 1u) + 0x1fbc4639u);
}

float casAprxLoRcp(float a) {
    return uintBitsToFloat(0x7ef07ebbu - floatBitsToUint(a));
}

float casAprxMedRcp(float a) {
    float b = uintBitsToFloat(0x7ef19fffu - floatBitsToUint(a));
    return b * (-b * a + 2.0);
}

void main() {
    ivec2 sz = textureSize(src, 0);
    ivec2 mxCoord = max(sz - ivec2(1), ivec2(0));
    ivec2 sp = ivec2(uv * vec2(sz));

    vec3 b = texelFetch(src, clamp(sp + ivec2(0, -1), ivec2(0), mxCoord), 0).rgb;
    vec3 d = texelFetch(src, clamp(sp + ivec2(-1, 0), ivec2(0), mxCoord), 0).rgb;
    vec4 ee = texelFetch(src, clamp(sp, ivec2(0), mxCoord), 0);
    vec3 e = ee.rgb;
    vec3 f = texelFetch(src, clamp(sp + ivec2(1, 0), ivec2(0), mxCoord), 0).rgb;
    vec3 h = texelFetch(src, clamp(sp + ivec2(0, 1), ivec2(0), mxCoord), 0).rgb;

    float mnG = min(min(min(d.g, e.g), f.g), min(b.g, h.g));
    float mxG = max(max(max(d.g, e.g), f.g), max(b.g, h.g));

    float rcpMG = casAprxLoRcp(mxG);
    float ampG = clamp(min(mnG, 1.0 - mxG) * rcpMG, 0.0, 1.0);
    ampG = casAprxLoSqrt(ampG);

    float peak = -1.0 / mix(8.0, 5.0, clamp(pc.sharpness, 0.0, 1.0));
    float wG = ampG * peak;
    float rcpWeight = casAprxMedRcp(1.0 + 4.0 * wG);

    vec3 pix = clamp((b * wG + d * wG + f * wG + h * wG + e) * rcpWeight, 0.0, 1.0);
    fragColor = vec4(pix, ee.a);
}
)glsl";

// Original lightweight luma-edge FXAA shader written for wse2-android.
// Computes Rec.601 luma, runs a local contrast check against
// `max(edge_threshold_min, luma_max * edge_threshold)`, determines horizontal vs
// vertical edge orientation from the 3x3 neighborhood, performs a 4-tap edge
// endpoint search, and blends along the perpendicular axis with subpixel
// fallback.
inline constexpr std::string_view kFxaa = R"glsl(#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 fragColor;

layout(set = 0, binding = 0) uniform sampler2D src;

layout(push_constant) uniform Push {
    float edge_threshold;
    float edge_threshold_min;
} pc;

float fxaaLuma(vec3 rgb) {
    return dot(rgb, vec3(0.299, 0.587, 0.114));
}

void main() {
    vec2 invSize = 1.0 / vec2(max(textureSize(src, 0), ivec2(1)));
    vec4 centerSample = texture(src, uv);
    float lM = fxaaLuma(centerSample.rgb);
    float lN = fxaaLuma(texture(src, uv + vec2(0.0, -invSize.y)).rgb);
    float lS = fxaaLuma(texture(src, uv + vec2(0.0, invSize.y)).rgb);
    float lW = fxaaLuma(texture(src, uv + vec2(-invSize.x, 0.0)).rgb);
    float lE = fxaaLuma(texture(src, uv + vec2(invSize.x, 0.0)).rgb);

    float lMin = min(lM, min(min(lN, lS), min(lW, lE)));
    float lMax = max(lM, max(max(lN, lS), max(lW, lE)));
    float lRange = lMax - lMin;

    if (lRange < max(pc.edge_threshold_min, lMax * pc.edge_threshold)) {
        fragColor = centerSample;
        return;
    }

    float lNW = fxaaLuma(texture(src, uv + vec2(-invSize.x, -invSize.y)).rgb);
    float lNE = fxaaLuma(texture(src, uv + vec2(invSize.x, -invSize.y)).rgb);
    float lSW = fxaaLuma(texture(src, uv + vec2(-invSize.x, invSize.y)).rgb);
    float lSE = fxaaLuma(texture(src, uv + vec2(invSize.x, invSize.y)).rgb);

    float lAvg = (2.0 * (lN + lS + lW + lE) + (lNW + lNE + lSW + lSE)) * (1.0 / 12.0);
    float subpix = clamp(abs(lAvg - lM) / lRange, 0.0, 1.0);
    subpix = smoothstep(0.0, 1.0, subpix);
    subpix = subpix * subpix * 0.75;

    float edgeH = abs(lNW + lSW - 2.0 * lW) + 2.0 * abs(lN + lS - 2.0 * lM) +
                  abs(lNE + lSE - 2.0 * lE);
    float edgeV = abs(lNW + lNE - 2.0 * lN) + 2.0 * abs(lW + lE - 2.0 * lM) +
                  abs(lSW + lSE - 2.0 * lS);
    bool isHoriz = (edgeH >= edgeV);

    float lNeg = isHoriz ? lN : lW;
    float lPos = isHoriz ? lS : lE;
    float gradNeg = abs(lNeg - lM);
    float gradPos = abs(lPos - lM);
    bool negSteepest = (gradNeg >= gradPos);

    vec2 perpDir = isHoriz ? vec2(0.0, invSize.y) : vec2(invSize.x, 0.0);
    vec2 tangentStep = isHoriz ? vec2(invSize.x, 0.0) : vec2(0.0, invSize.y);
    float signedSign = negSteepest ? -1.0 : 1.0;
    float lEdge = 0.5 * (lM + (negSteepest ? lNeg : lPos));
    float gradLimit = 0.25 * max(gradNeg, gradPos);

    vec2 edgeBase = uv + perpDir * (0.5 * signedSign);
    vec2 uv1 = edgeBase - tangentStep;
    vec2 uv2 = edgeBase + tangentStep;
    float d1 = 1.0;
    float d2 = 1.0;
    float delta1 = fxaaLuma(texture(src, uv1).rgb) - lEdge;
    float delta2 = fxaaLuma(texture(src, uv2).rgb) - lEdge;
    bool done1 = abs(delta1) >= gradLimit;
    bool done2 = abs(delta2) >= gradLimit;

    const float strides[3] = float[3](1.5, 2.0, 4.0);
    for (int i = 0; i < 3; ++i) {
        if (done1 && done2) {
            break;
        }
        if (!done1) {
            uv1 -= tangentStep * strides[i];
            d1 += strides[i];
            delta1 = fxaaLuma(texture(src, uv1).rgb) - lEdge;
            done1 = abs(delta1) >= gradLimit;
        }
        if (!done2) {
            uv2 += tangentStep * strides[i];
            d2 += strides[i];
            delta2 = fxaaLuma(texture(src, uv2).rgb) - lEdge;
            done2 = abs(delta2) >= gradLimit;
        }
    }

    float dMin = min(d1, d2);
    float closestDelta = (d1 <= d2) ? delta1 : delta2;
    bool sameSide = ((lM - lEdge) < 0.0) == (closestDelta < 0.0);
    float edgeBlend = sameSide ? 0.0 : max(0.0, 0.5 - dMin / (d1 + d2));

    float blend = max(edgeBlend, subpix);
    vec2 sampleUv = uv + perpDir * (blend * signedSign);
    fragColor = vec4(texture(src, sampleUv).rgb, centerSample.a);
}
)glsl";

namespace postfx_detail {

// Converts IEEE-754 binary32 to binary16 (round-to-nearest-even, clamping
// overflow/Inf/NaN to +-65504 matching AMD `AU1_AH1_AF1` safety behavior).
[[nodiscard]] inline std::uint16_t f32_to_f16(float value) noexcept {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    const std::uint16_t sign = static_cast<std::uint16_t>((bits >> 16U) & 0x8000U);
    const std::uint32_t exp = (bits >> 23U) & 0xFFU;
    const std::uint32_t mant = bits & 0x7FFFFFU;

    if (exp == 0xFFU || exp > 142U) {
        return static_cast<std::uint16_t>(sign | 0x7BFFU);
    }
    if (exp < 103U) {
        return sign;
    }
    if (exp < 113U) {
        const std::uint32_t full_mant = mant | 0x800000U;
        const std::uint32_t shift = 126U - exp;
        std::uint32_t sub = full_mant >> shift;
        const std::uint32_t rem_mask = (1U << shift) - 1U;
        const std::uint32_t half_way = 1U << (shift - 1U);
        const std::uint32_t rem = full_mant & rem_mask;
        if (rem > half_way || (rem == half_way && (sub & 1U) != 0U)) {
            ++sub;
        }
        return static_cast<std::uint16_t>(sign | sub);
    }
    const std::uint32_t half_exp = exp - 112U;
    std::uint32_t half_mant = mant >> 13U;
    const std::uint32_t round_bits = mant & 0x1FFFU;
    if (round_bits > 0x1000U || (round_bits == 0x1000U && (half_mant & 1U) != 0U)) {
        ++half_mant;
        if (half_mant == 0x400U) {
            half_mant = 0U;
            if (half_exp + 1U >= 31U) {
                return static_cast<std::uint16_t>(sign | 0x7BFFU);
            }
            return static_cast<std::uint16_t>(sign | ((half_exp + 1U) << 10U));
        }
    }
    return static_cast<std::uint16_t>(sign | (half_exp << 10U) | half_mant);
}

}  // namespace postfx_detail

struct RcasConstants {
    float con[4]{};
};

// Computes FSR 1.0 RCAS push constants matching AMD's `FsrRcasCon`:
// `con[0]` = `exp2(-sharpness_stops)`, `con[1]` = bit-cast packed fp16 pair
// `{sharpness, sharpness}`, `con[2] = con[3] = 0.0f`.
[[nodiscard]] inline RcasConstants rcas_constants(float sharpness_stops) noexcept {
    const float stops = std::max(0.0F, sharpness_stops);
    const float linear_sharp = std::exp2(-stops);
    const std::uint16_t half_sharp = postfx_detail::f32_to_f16(linear_sharp);
    const std::uint32_t packed_half2 =
        static_cast<std::uint32_t>(half_sharp) | (static_cast<std::uint32_t>(half_sharp) << 16U);

    RcasConstants out{};
    out.con[0] = linear_sharp;
    out.con[1] = std::bit_cast<float>(packed_half2);
    out.con[2] = 0.0F;
    out.con[3] = 0.0F;
    return out;
}

}  // namespace wse::platform
