#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"

/*
const int colortex0Format = RGBA16F;
const int colortex1Format = RGBA8;
const int colortex2Format = RGBA8;
const int colortex3Format = RGBA16F;
const int colortex4Format = RG16F;
const int colortex5Format = RGBA16F;
*/

// Native-resolution DLSS-RR denoised linear HDR output (CONTRACT.md §2.2)
uniform sampler2D colortex5;
uniform float viewWidth;
uniform float viewHeight;

in vec2 vTexCoord;

layout(location = 0) out vec4 outColor;

float luminance(vec3 c) {
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

vec3 sampleBloomKaris(vec2 uv, vec2 texel) {
    const vec2 offsets[12] = vec2[12](
        vec2(-1.25, -1.25), vec2( 1.25, -1.25),
        vec2(-1.25,  1.25), vec2( 1.25,  1.25),
        vec2(-2.75,  0.00), vec2( 2.75,  0.00),
        vec2( 0.00, -2.75), vec2( 0.00,  2.75),
        vec2(-4.50, -2.25), vec2( 4.50, -2.25),
        vec2(-4.50,  2.25), vec2( 4.50,  2.25)
    );

    vec3 accum      = vec3(0.0);
    float weightSum = 0.0;
    const float threshold = 0.95;

    for (int i = 0; i < 12; ++i) {
        vec3 s      = max(texture(colortex5, clamp(uv + offsets[i] * texel, vec2(0.001), vec2(0.999))).rgb, vec3(0.0));
        float lum   = luminance(s);
        float soft  = max(lum - threshold, 0.0) / max(lum, 1e-4);
        vec3 bright = s * soft;
        float karis = 1.0 / (1.0 + luminance(bright));
        accum      += bright * karis;
        weightSum  += karis;
    }

    return accum / max(weightSum, 1e-4);
}

// Deterministic 9-tap sparse log-average luminance probe -> smooth auto-exposure
float computeAutoExposure() {
    const float coords[3] = float[3](0.2, 0.5, 0.8);
    float logSum = 0.0;
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 3; ++x) {
            vec3 c   = max(texture(colortex5, vec2(coords[x], coords[y])).rgb, vec3(0.0));
            float l  = clamp(luminance(c), 0.015, 6.0);
            logSum  += log2(l);
        }
    }
    float avgLum   = exp2(logSum * (1.0 / 9.0));
    float exposure = 0.16 / max(avgLum, 0.05);
    return clamp(exposure, 0.78, 1.32);
}

// AgX Filmic Tone Mapping (preserves warm blocklight saturation without yellow hue-shift)
vec3 agxDefaultContrastApprox(vec3 x) {
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           - 6.868    * x2 * x
           + 0.4298   * x2
           + 0.1191   * x
           - 0.00232;
}

vec3 toneMapAgX(vec3 color) {
    const mat3 agxInset = mat3(
        0.842479062253094, 0.0423282422610123, 0.0423756549057051,
        0.0784335999999992, 0.878468636469772, 0.0784336,
        0.0792237451477643, 0.0791661274605434, 0.879142973793104
    );
    const mat3 agxOutset = mat3(
         1.19687900512017,  -0.0528968517574562, -0.0529716355144438,
        -0.0980208811401368, 1.15190312990417,   -0.0980434501171241,
        -0.0990297440797205, -0.0989611768448433, 1.15107367264116
    );

    const float minEv = -12.47393;
    const float maxEv =   4.026069;

    vec3 val = agxInset * max(color, vec3(1e-6));
    val      = clamp(log2(val), minEv, maxEv);
    val      = (val - minEv) / (maxEv - minEv);
    val      = agxDefaultContrastApprox(val);
    val      = agxOutset * val;
    return clamp(val, 0.0, 1.0);
}

float interleavedGradientNoise(vec2 pixelCoord) {
    return fract(52.9829189 * fract(dot(pixelCoord, vec2(0.06711056, 0.00583715))));
}

void main() {
    vec2 texel = 1.0 / max(vec2(viewWidth, viewHeight), vec2(1.0));
    vec3 hdr   = max(texture(colortex5, vTexCoord).rgb, vec3(0.0));

    // Rethinking Voxels-inspired bloom & warm-key / cool-shadow color grading
    vec3 bloom = sampleBloomKaris(vTexCoord, texel);
    hdr       += bloom * 0.075;

    float exposure = computeAutoExposure();
    hdr *= exposure;

    // Subtle filmic saturation preserving ../Revox blocklight hues
    float lum = luminance(hdr);
    hdr       = mix(vec3(lum), hdr, 1.04);

    // toneMapAgX outputs display-encoded sRGB (~2.2); calibrate AgX Punchy without hue-shifting
    vec3 srgb  = toneMapAgX(hdr);
    srgb       = pow(max(srgb, vec3(0.0)), vec3(1.04));
    float sLum = luminance(srgb);
    srgb       = clamp(mix(vec3(sLum), srgb, 1.08), 0.0, 1.0);

    // 8-bit dither to eliminate banding in dark caves & twilight sky
    float dither = (interleavedGradientNoise(gl_FragCoord.xy) - 0.5) / 255.0;
    outColor     = vec4(clamp(srgb + dither, 0.0, 1.0), 1.0);
}
