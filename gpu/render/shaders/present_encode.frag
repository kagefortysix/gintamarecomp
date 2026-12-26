// SPDX-FileCopyrightText: Copyright 2026 bbport contributors
// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the last pass before the swapchain. SDR: linear color encoded with the sRGB curve,
// its exponent shifted by the user's gamma (1: the standard curve); sRGB-encoded sources read
// through a UNORM view are decoded first. HDR: passed through. sharpen > 0 (no upscaler): RCAS
// (FSR 1's robust contrast-adaptive sharpening) over the source's texel and its 4 neighbours.
#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;

layout(binding = 0) uniform sampler2D source;

layout(push_constant) uniform Settings {
    float gamma;
    bool hdr;
    bool srgb_input;
    float sharpen;
    bool fsr1_easu;
} settings;

// The sRGB curve's constants: linear below the knee, a power above it.
const float Knee = 0.0031308;
const float Scale = 1.055;
const float Offset = 0.055;
const float Slope = 12.92;

vec3 Encode(vec3 linear) {
    const float exponent = 1.0 / (3.4 - settings.gamma);
    const vec3 curve = Scale * pow(linear, vec3(exponent)) - Offset;
    return mix(curve, Slope * linear / settings.gamma, lessThan(linear, vec3(Knee)));
}

// The inverse of Encode at gamma 1.
vec3 Decode(vec3 encoded) {
    const vec3 curve = pow(max(encoded + Offset, 0.0) / Scale, vec3(2.4));
    return mix(curve, encoded / Slope, lessThan(encoded, vec3(Slope * Knee)));
}

vec3 Linear(vec3 rgb) {
    return settings.srgb_input ? Decode(rgb) : rgb;
}

float Luma(vec3 c) {
    return 0.5 * c.g + 0.25 * (c.r + c.b);
}

// AMD FidelityFX FSR 1.0 EASU (Edge-Adaptive Spatial Upsampling):
// 12-tap directional elliptical Lanczos-2 reconstruction with 4-texel anti-ringing clamp.
void EasuDir(inout vec2 dir, inout float len, vec2 pp, bool biS, bool biT, bool biU, bool biV,
             float lA, float lB, float lC, float lD, float lE) {
    float w = 0.0;
    if (biS) w = (1.0 - pp.x) * (1.0 - pp.y);
    if (biT) w = pp.x * (1.0 - pp.y);
    if (biU) w = (1.0 - pp.x) * pp.y;
    if (biV) w = pp.x * pp.y;
    float dc = lD - lC;
    float cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    lenX = lenX > 1e-5 ? 1.0 / lenX : 0.0;
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;

    float ec = lE - lC;
    float ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    lenY = lenY > 1e-5 ? 1.0 / lenY : 0.0;
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
}

void EasuTap(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len, float lob, float clp, vec3 c) {
    vec2 v;
    v.x = (off.x * dir.x) + (off.y * dir.y);
    v.y = (off.x * -dir.y) + (off.y * dir.x);
    v *= len;
    float d2 = min(dot(v, v), clp);
    float wB = 0.4 * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = 1.5625 * wB - 0.5625;
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

vec3 SampleEasu() {
    vec2 srcSize = vec2(textureSize(source, 0));
    vec2 invSize = 1.0 / srcSize;
    vec2 pp = uv * srcSize - 0.5;
    vec2 fp = floor(pp);
    pp -= fp;

    // 12-tap cross-plus-corners neighborhood around (fp, fp+1):
    //       b c
    //     e f g h
    //     i j k l
    //       n o
    vec2 base = (fp + 0.5) * invSize;
    vec3 b = Linear(texture(source, base + vec2( 0.0, -1.0) * invSize).rgb);
    vec3 c = Linear(texture(source, base + vec2( 1.0, -1.0) * invSize).rgb);
    vec3 e = Linear(texture(source, base + vec2(-1.0,  0.0) * invSize).rgb);
    vec3 f = Linear(texture(source, base + vec2( 0.0,  0.0) * invSize).rgb);
    vec3 g = Linear(texture(source, base + vec2( 1.0,  0.0) * invSize).rgb);
    vec3 h = Linear(texture(source, base + vec2( 2.0,  0.0) * invSize).rgb);
    vec3 i = Linear(texture(source, base + vec2(-1.0,  1.0) * invSize).rgb);
    vec3 j = Linear(texture(source, base + vec2( 0.0,  1.0) * invSize).rgb);
    vec3 k = Linear(texture(source, base + vec2( 1.0,  1.0) * invSize).rgb);
    vec3 l = Linear(texture(source, base + vec2( 2.0,  1.0) * invSize).rgb);
    vec3 n = Linear(texture(source, base + vec2( 0.0,  2.0) * invSize).rgb);
    vec3 o = Linear(texture(source, base + vec2( 1.0,  2.0) * invSize).rgb);

    vec2 dir = vec2(0.0);
    float len = 0.0;
    EasuDir(dir, len, pp, true,  false, false, false, Luma(b), Luma(e), Luma(f), Luma(g), Luma(j));
    EasuDir(dir, len, pp, false, true,  false, false, Luma(c), Luma(f), Luma(g), Luma(h), Luma(k));
    EasuDir(dir, len, pp, false, false, true,  false, Luma(f), Luma(i), Luma(j), Luma(k), Luma(n));
    EasuDir(dir, len, pp, false, false, false, true,  Luma(g), Luma(j), Luma(k), Luma(l), Luma(o));

    float dirR = dot(dir, dir);
    bool zro = dirR < (1.0 / 32768.0);
    dir = zro ? vec2(1.0, 0.0) : dir * inversesqrt(dirR);
    len = len * 0.5;
    len *= len;

    float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 min4 = min(min(f, g), min(j, k));
    vec3 max4 = max(max(f, g), max(j, k));

    vec3 aC = vec3(0.0);
    float aW = 0.0;
    EasuTap(aC, aW, vec2( 0.0, -1.0) - pp, dir, len2, lob, clp, b);
    EasuTap(aC, aW, vec2( 1.0, -1.0) - pp, dir, len2, lob, clp, c);
    EasuTap(aC, aW, vec2(-1.0,  0.0) - pp, dir, len2, lob, clp, e);
    EasuTap(aC, aW, vec2( 0.0,  0.0) - pp, dir, len2, lob, clp, f);
    EasuTap(aC, aW, vec2( 1.0,  0.0) - pp, dir, len2, lob, clp, g);
    EasuTap(aC, aW, vec2( 2.0,  0.0) - pp, dir, len2, lob, clp, h);
    EasuTap(aC, aW, vec2(-1.0,  1.0) - pp, dir, len2, lob, clp, i);
    EasuTap(aC, aW, vec2( 0.0,  1.0) - pp, dir, len2, lob, clp, j);
    EasuTap(aC, aW, vec2( 1.0,  1.0) - pp, dir, len2, lob, clp, k);
    EasuTap(aC, aW, vec2( 2.0,  1.0) - pp, dir, len2, lob, clp, l);
    EasuTap(aC, aW, vec2( 0.0,  2.0) - pp, dir, len2, lob, clp, n);
    EasuTap(aC, aW, vec2( 1.0,  2.0) - pp, dir, len2, lob, clp, o);

    return clamp(aC / max(aW, 1e-5), min4, max4);
}

// RCAS: the most negative lobe that keeps the result within the neighbours' range (no ringing),
// at most 3/16, scaled by the strength (1: AMD's strongest).
vec3 Rcas(vec3 e) {
    const vec2 texel_size = 1.0 / vec2(textureSize(source, 0));
    const vec3 b = clamp(Linear(texture(source, uv + vec2(0.0, -texel_size.y)).rgb), 0.0, 1.0);
    const vec3 d = clamp(Linear(texture(source, uv + vec2(-texel_size.x, 0.0)).rgb), 0.0, 1.0);
    const vec3 f = clamp(Linear(texture(source, uv + vec2(texel_size.x, 0.0)).rgb), 0.0, 1.0);
    const vec3 h = clamp(Linear(texture(source, uv + vec2(0.0, texel_size.y)).rgb), 0.0, 1.0);
    const vec3 mn4 = min(min(b, d), min(f, h));
    const vec3 mx4 = max(max(b, d), max(f, h));
    const vec3 hit_min = mn4 / max(4.0 * mx4, 1e-4);
    const vec3 hit_max = (1.0 - mx4) / min(4.0 * mn4 - 4.0, -1e-4);
    const vec3 lobe_rgb = max(-hit_min, hit_max);
    const float lobe = max(-0.1875, min(max(lobe_rgb.r, max(lobe_rgb.g, lobe_rgb.b)), 0.0)) *
                       min(settings.sharpen, 1.0);
    return (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
}

void main() {
    vec4 texel = texture(source, uv);
    if (settings.hdr) {
        color = texel;
        return;
    }
    texel.rgb = settings.fsr1_easu ? SampleEasu() : Linear(texel.rgb);
    if (settings.sharpen > 0.0) {
        texel.rgb = Rcas(clamp(texel.rgb, 0.0, 1.0));
    }
    color = vec4(Encode(texel.rgb), texel.a);
}
