#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"

// Toggle top-right build verification badge (1 = show, 0 = hide)
#define SHOW_VERSION_OVERLAY 1
// Option A: Post-DLSS-RR demodulated world-space 16x16 texel snap (1 = enabled, 0 = raw DLSS-RR)
#define ENABLE_POST_DLSS_TEXEL_SNAP 1
#define CRUSH_BITS 5

/*
const int colortex0Format = RGBA16F;
const int colortex1Format = RGBA8;
const int colortex2Format = RGBA8;
const int colortex3Format = RGBA16F;
const int colortex4Format = RG16F;
const int colortex5Format = RGBA16F;
const int colortex6Format = RGBA8;
const int colortex7Format = RGBA8;
*/

// Native-resolution DLSS-RR denoised linear HDR output + G-buffer guides (CONTRACT.md §2.2)
uniform sampler2D colortex0;
uniform sampler2D colortex1;
uniform sampler2D colortex2;
uniform sampler2D colortex3;
uniform sampler2D colortex4;
uniform sampler2D colortex5;
uniform sampler2D colortex6;
uniform sampler2D colortex7;
uniform sampler2D depthtex0;

uniform mat4  gbufferModelView;
uniform mat4  gbufferModelViewInverse;
uniform mat4  gbufferProjection;
uniform mat4  gbufferProjectionInverse;
uniform vec3  cameraPosition;
uniform float near;
uniform float far;
uniform float viewWidth;
uniform float viewHeight;
uniform int   isEyeInWater;
uniform float frameTimeCounter;

in vec2 vTexCoord;

layout(location = 0) out vec4 outColor;

float luminance(vec3 c) {
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

#if ENABLE_POST_DLSS_TEXEL_SNAP
float nonZeroSign(float x) {
    return (x >= 0.0) ? 1.0 : -1.0;
}

void getDepthNdcRange(out float nearNdcZ, out float farNdcZ) {
    if (near > 1e-4 && far > near) {
        vec4 cNear = gbufferProjection * vec4(0.0, 0.0, -near, 1.0);
        vec4 cFar  = gbufferProjection * vec4(0.0, 0.0, -far,  1.0);
        nearNdcZ   = cNear.z / max(abs(cNear.w), 1e-6) * nonZeroSign(cNear.w);
        farNdcZ    = cFar.z  / max(abs(cFar.w),  1e-6) * nonZeroSign(cFar.w);
    } else if (abs(gbufferProjection[3][2]) < 0.075) {
        nearNdcZ = 0.0;
        farNdcZ  = 1.0;
    } else {
        nearNdcZ = -1.0;
        farNdcZ  =  1.0;
    }
}

vec3 reconstructFeetPos(vec2 uv, float depth, float nearNdcZ, float farNdcZ) {
    float ndcZ   = mix(nearNdcZ, farNdcZ, depth);
    vec4  clip   = vec4(uv * 2.0 - 1.0, ndcZ, 1.0);
    vec4  viewH  = gbufferProjectionInverse * clip;
    vec3  viewP  = viewH.xyz / max(abs(viewH.w), 1e-6) * nonZeroSign(viewH.w);
    return (gbufferModelViewInverse * vec4(viewP, 1.0)).xyz;
}

// Re-quantizes DLSS-RR denoised irradiance onto Minecraft's 16x16 world-space block texel grid
// while preserving crisp native albedo, reflections, entities, hand, foliage, water, and emissives.
vec3 applyPostDlssTexelSnap(vec2 uv, vec3 hdrHere) {
    ivec2 gbufSize = textureSize(colortex1, 0);
    if (gbufSize.x <= 1 || gbufSize.y <= 1) {
        return hdrHere;
    }

    ivec2 herePx = clamp(ivec2(floor(uv * vec2(gbufSize))), ivec2(0), gbufSize - 1);
    vec4  col1   = texelFetch(colortex1, herePx, 0);
    vec4  col2   = texelFetch(colortex2, herePx, 0);
    vec4  col3   = texelFetch(colortex3, herePx, 0);
    float depth  = texelFetch(depthtex0, herePx, 0).r;

    float nearNdcZ, farNdcZ;
    getDepthNdcRange(nearNdcZ, farNdcZ);
    bool isFarSky = (nearNdcZ > farNdcZ) ? (depth <= 1e-6) : (depth >= 1.0 - 1e-6);

    uint packedFlags  = uint(round(col1.a * 255.0));
    uint emissiveTier = packedFlags & MAT_EMISSIVE_TIER_MASK;
    uint matFlags     = packedFlags & ~MAT_EMISSIVE_TIER_MASK;

    // Skip sky, hand, foliage, water, emissives, and dynamic entities (col3.a > 0.5)
    const uint kSkipFlags = MAT_FLAG_SKY_UNLIT | MAT_FLAG_FIRST_PERSON_HAND |
                            MAT_FLAG_FOLIAGE_CUTOUT | MAT_FLAG_WATER_TRANSMISSIVE;
    if (isFarSky || emissiveTier > 0u || (matFlags & kSkipFlags) != 0u || col3.a > 0.5 || (texelFetch(colortex7, herePx, 0).a > 0.1 && texelFetch(colortex6, herePx, 0).a > 0.0)) {
        return hdrHere;
    }

    float nLenSq = dot(col3.rgb, col3.rgb);
    if (nLenSq < 1e-5) {
        return hdrHere;
    }
    vec3 N = col3.rgb * inversesqrt(nLenSq);

    // Only snap axis-aligned block faces (keeps angled/curved geometry smooth)
    vec3 absN = abs(N);
    if (max(absN.x, max(absN.y, absN.z)) <= 0.95) {
        return hdrHere;
    }

    // Fade out on smooth/metallic reflectors so mirror reflections stay unpixelated
    float f0Max       = max(col2.r, max(col2.g, col2.b));
    float matteWeight = smoothstep(0.28, 0.55, col2.a) * (1.0 - smoothstep(0.12, 0.35, f0Max));
    if (matteWeight <= 0.01) {
        return hdrHere;
    }

    vec3  feetPos  = reconstructFeetPos(uv, depth, nearNdcZ, farNdcZ);
    float viewDist = length(feetPos);
    float distFade = 1.0 - smoothstep(48.0, 80.0, viewDist);
    if (distFade <= 0.01 || viewDist <= 1e-4) {
        return hdrHere;
    }

    vec3  V         = -feetPos / viewDist;
    float grazeFade = smoothstep(0.05, 0.14, abs(dot(N, V)));
    float weight    = matteWeight * distFade * grazeFade;
    if (weight <= 0.01) {
        return hdrHere;
    }

    // CONTRACT.md §7.1: Branchless world-locked 16x16 tangent-plane texel center
    vec3  camFrac = fract(cameraPosition);
    vec3  pFrac   = camFrac + feetPos;
    float isX     = step(absN.y, absN.x) * step(absN.z, absN.x);
    float isY     = (1.0 - isX) * step(absN.z, absN.y);
    float isZ     = 1.0 - isX - isY;
    vec3  mask    = vec3(1.0 - isX, 1.0 - isY, 1.0 - isZ);

    const float D       = 16.0;
    const float invD    = 1.0 / 16.0;
    vec3  snappedFrac   = (floor(pFrac * D) + 0.5) * invD;
    vec3  delta         = (snappedFrac - pFrac) * mask;
    float maxDisp       = 0.70710678 * invD;
    float dispSq        = dot(delta, delta);
    float over          = step(maxDisp * maxDisp, dispSq);
    float clampScale    = mix(1.0, maxDisp * inversesqrt(max(dispSq, 1e-12)), over);
    vec3  snappedFeet   = feetPos + delta * clampScale;

    // Project snapped world texel center back to screen UV
    vec4 snapView = gbufferModelView * vec4(snappedFeet, 1.0);
    vec4 snapClip = gbufferProjection * snapView;
    if (snapClip.w <= 1e-4) {
        return hdrHere;
    }
    vec2 snapUv = (snapClip.xy / snapClip.w) * 0.5 + 0.5;
    if (any(lessThan(snapUv, vec2(0.001))) || any(greaterThan(snapUv, vec2(0.999)))) {
        return hdrHere;
    }

    // Validate snapped sample lies on the exact same unoccluded static block plane
    ivec2 snapGbufPx = clamp(ivec2(floor(snapUv * vec2(gbufSize))), ivec2(0), gbufSize - 1);
    vec4  col1Snap   = texelFetch(colortex1, snapGbufPx, 0);
    vec4  col3Snap   = texelFetch(colortex3, snapGbufPx, 0);
    float depthSnap  = texelFetch(depthtex0, snapGbufPx, 0).r;

    uint packedSnap = uint(round(col1Snap.a * 255.0));
    if ((packedSnap & MAT_EMISSIVE_TIER_MASK) > 0u ||
        (packedSnap & kSkipFlags) != 0u ||
        col3Snap.a > 0.5) {
        return hdrHere;
    }

    float nSnapLenSq = dot(col3Snap.rgb, col3Snap.rgb);
    if (nSnapLenSq < 1e-5) {
        return hdrHere;
    }
    vec3 NSnap = col3Snap.rgb * inversesqrt(nSnapLenSq);
    if (dot(NSnap, N) < 0.96) {
        return hdrHere;
    }

    vec3  feetSnapActual = reconstructFeetPos(snapUv, depthSnap, nearNdcZ, farNdcZ);
    float planeErr       = abs(dot(feetSnapActual - feetPos, N));
    float centerErr      = length(feetSnapActual - snappedFeet);
    if (planeErr > 0.035 || centerErr > 0.09) {
        return hdrHere;
    }

    // 5-tap intra-texel demodulated average around snapUv so texel snap smooths instead of amplifying DLSS-RR grain
    vec2  outTexel   = 1.0 / max(vec2(viewWidth, viewHeight), vec2(1.0));
    vec3  albedoHere = clamp(col1.rgb, vec3(0.02), vec3(0.99));
    vec3  irrSum     = max(texture(colortex5, snapUv).rgb, vec3(0.0)) / clamp(texture(colortex1, snapUv).rgb, vec3(0.04), vec3(0.99));
    float wSum       = 2.0;
    irrSum          *= 2.0;
    const vec2 kDiag[4] = vec2[4](vec2(-0.85, -0.85), vec2(0.85, -0.85), vec2(-0.85, 0.85), vec2(0.85, 0.85));
    for (int i = 0; i < 4; ++i) {
        vec2 suv = clamp(snapUv + kDiag[i] * outTexel, vec2(0.001), vec2(0.999));
        ivec2 gp = clamp(ivec2(floor(suv * vec2(gbufSize))), ivec2(0), gbufSize - 1);
        vec3 nt  = texelFetch(colortex3, gp, 0).rgb;
        if (dot(nt, N) > 0.94 && abs(texelFetch(depthtex0, gp, 0).r - depthSnap) < 0.002) {
            irrSum += max(texture(colortex5, suv).rgb, vec3(0.0)) / clamp(texture(colortex1, suv).rgb, vec3(0.04), vec3(0.99));
            wSum   += 1.0;
        }
    }
    vec3  snappedHdr = (irrSum / wSum) * albedoHere;

    // Gently relax snap during rapid camera pan so DLSS-RR temporal phase lag never creates moire lines
    vec2  mvPx       = texelFetch(colortex4, herePx, 0).rg * vec2(gbufSize);
    float motionFade = 1.0 - 0.65 * smoothstep(2.0, 14.0, length(mvPx));

    return mix(hdrHere, snappedHdr, weight * motionFade);
}
#endif

vec3 sampleBloomRevoxDual(vec2 uv, vec2 texel) {
    const vec2 wideOff[12] = vec2[12](
        vec2(-4.0, -4.0), vec2( 4.0, -4.0), vec2(-4.0,  4.0), vec2( 4.0,  4.0),
        vec2(-9.5,  0.0), vec2( 9.5,  0.0), vec2( 0.0, -9.5), vec2( 0.0,  9.5),
        vec2(-14.5,-7.5), vec2(14.5, -7.5), vec2(-14.5, 7.5), vec2(14.5,  7.5)
    );
    vec3 accum = vec3(0.0); float wSum = 0.0;
    for (int i = 0; i < 12; ++i) {
        vec3 s = max(texture(colortex5, clamp(uv + wideOff[i] * texel, vec2(0.002), vec2(0.998))).rgb, vec3(0.0));
        float lum = luminance(s);
        float soft = max(lum - 0.65, 0.0) / max(lum, 1e-4);
        vec3 br = s * soft;
        float kw = 1.0 / (1.0 + luminance(br) * 1.25);
        accum += br * kw; wSum += kw;
    }
    return accum / max(wSum, 1e-4);
}

float computeRevoxAutoExposure() {
    float logSum = 0.0; float wSum = 0.0;
    for (int y = 0; y < 5; ++y) {
        for (int x = 0; x < 5; ++x) {
            vec2 suv = vec2(0.18 + float(x) * 0.16, 0.18 + float(y) * 0.16);
            float w = 1.0 - 0.55 * length(suv - vec2(0.5));
            vec3 c = max(texture(colortex5, suv).rgb, vec3(0.0));
            float l = clamp(luminance(c), 0.025, 2.2);
            logSum += l * w; wSum += w;
        }
    }
    float avgL = logSum / max(wSum, 1e-4);
    return clamp(0.42 / (avgL + 0.34), 0.88, 1.18);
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

#if SHOW_VERSION_OVERLAY
// Crisp 3x5 bitmap font overlay in top-right corner ("VRT M4.0 U/P/B/Q/D")
vec3 applyVersionOverlay(vec3 col, vec2 fragCoord) {
#if DLSS_MODE == 0
    const int modeGlyph = 23407; // U (Ultra Performance)
#elif DLSS_MODE == 1
    const int modeGlyph = 31716; // P (Performance)
#elif DLSS_MODE == 2
    const int modeGlyph = 27566; // B (Balanced)
#elif DLSS_MODE == 3
    const int modeGlyph = 31609; // Q (Quality)
#else
    const int modeGlyph = 27502; // D (DLAA)
#endif
    const int glyphs[10] = int[10](
        23402, // V
        27565, // R
        29842, // T
        0,     // space
        24557, // M
        23497, // 4
        2,     // .
        31599, // 0
        0,     // space
        modeGlyph
    );

    const float scale = 3.0;
    const float padX  = 14.0;
    const float padY  = 14.0;
    const float textW = 39.0 * scale;
    const float textH = 5.0 * scale;

    vec2 topRight = vec2(viewWidth - padX - textW, viewHeight - padY - textH);
    vec2 local    = fragCoord - topRight;

    if (local.x >= -6.0 && local.x <= textW + 6.0 && local.y >= -5.0 && local.y <= textH + 5.0) {
        col = mix(col, vec3(0.03, 0.04, 0.06), 0.62);
    }

    if (local.x >= 0.0 && local.x < textW && local.y >= 0.0 && local.y < textH) {
        int gx   = int(floor(local.x / scale));
        int gy   = 4 - int(floor(local.y / scale));
        int ch   = gx / 4;
        int colX = gx - ch * 4;
        if (ch >= 0 && ch < 10 && colX < 3) {
            int bit = (4 - gy) * 3 + (2 - colX);
            if (((glyphs[ch] >> bit) & 1) != 0) {
                col = vec3(0.95, 0.98, 1.0);
            }
        }
    }
    return col;
}
#endif

void main() {
#if DEBUG_VIEW == 3
    vec2 mv  = texture(colortex4, vTexCoord).rg;
    vec3 dbg = vec3(clamp(abs(mv) * 50.0, 0.0, 1.0), 0.0);
#if SHOW_VERSION_OVERLAY
    dbg = applyVersionOverlay(dbg, gl_FragCoord.xy);
#endif
    outColor = vec4(dbg, 1.0);
    return;
#elif DEBUG_VIEW == 4
    vec3 nrm = texture(colortex3, vTexCoord).rgb * 0.5 + 0.5;
    vec3 dbg = clamp(nrm, 0.0, 1.0);
#if SHOW_VERSION_OVERLAY
    dbg = applyVersionOverlay(dbg, gl_FragCoord.xy);
#endif
    outColor = vec4(dbg, 1.0);
    return;
#elif DEBUG_VIEW == 5
    vec3 alb = linearToSrgb(clamp(texture(colortex1, vTexCoord).rgb, 0.0, 1.0));
#if SHOW_VERSION_OVERLAY
    alb = applyVersionOverlay(alb, gl_FragCoord.xy);
#endif
    outColor = vec4(alb, 1.0);
    return;
#endif

    vec2 texel    = 1.0 / max(vec2(viewWidth, viewHeight), vec2(1.0));
    vec2 sampleUv = vTexCoord;

#if ENABLE_UNDERWATER_FX
    if (isEyeInWater == 1) {
        float distAmt = float(UNDERWATER_DISTORTION) * 0.000022;
        sampleUv.x += sin(vTexCoord.y * 18.0 + frameTimeCounter * 2.4) * distAmt;
        sampleUv.y += cos(vTexCoord.x * 15.0 - frameTimeCounter * 2.0) * distAmt;
        sampleUv    = clamp(sampleUv, vec2(0.002), vec2(0.998));
    }
#endif

#if DEBUG_VIEW == 1
    vec3 hdr = max(texture(colortex0, sampleUv).rgb, vec3(0.0));
#else
    vec3 hdr = max(texture(colortex5, sampleUv).rgb, vec3(0.0));
#if ENABLE_POST_DLSS_TEXEL_SNAP
    hdr = applyPostDlssTexelSnap(sampleUv, hdr);
#endif
#endif

#if ENABLE_UNDERWATER_FX
    if (isEyeInWater == 1) {
        float rawD  = texture(depthtex0, sampleUv).r;
        float linD  = clamp((2.0 * near * far) / max(far + near - (rawD * 2.0 - 1.0) * (far - near), 1e-4), 0.0, 96.0);
        float dens  = float(UNDERWATER_FOG_DENSITY) * 0.01;
        vec3 absorb = exp(-linD * dens * vec3(0.055, 0.018, 0.009));
        float fogT  = 1.0 - exp(-linD * dens * 0.028);
        float caus  = 0.5 + 0.5 * sin(sampleUv.x * 42.0 + frameTimeCounter * 1.9 + cos(sampleUv.y * 36.0 - frameTimeCounter * 1.5));
        float vig   = 1.0 - smoothstep(0.38, 1.08, length(vTexCoord - vec2(0.5))) * 0.32;
        hdr         = hdr * absorb + vec3(0.02, 0.08, 0.10) * (caus * 0.08 * exp(-linD * 0.06));
        hdr         = mix(hdr, vec3(0.014, 0.085, 0.130), clamp(fogT, 0.0, 0.92)) * vig;
    } else if (isEyeInWater == 2) {
        float rawD = texture(depthtex0, sampleUv).r;
        float linD = (2.0 * near * far) / max(far + near - (rawD * 2.0 - 1.0) * (far - near), 1e-4);
        hdr        = mix(hdr, vec3(0.85, 0.22, 0.03), clamp(1.0 - exp(-clamp(linD, 0.0, 12.0) * 0.55), 0.0, 0.96));
    }
#endif

#if ENABLE_BLOOM
    float bloomAmt = float(BLOOM_STRENGTH) * 0.01;
    hdr += sampleBloomKaris(sampleUv, texel) * (0.070 * bloomAmt);
    hdr += sampleBloomRevoxDual(sampleUv, texel) * (0.055 * bloomAmt);
#endif
    hdr *= computeRevoxAutoExposure() * (float(EXPOSURE_PCT) * 0.01);
    float preLum = luminance(hdr);
    hdr += vec3(0.0042, 0.0038, 0.0035) * (1.0 - smoothstep(0.0, 0.14, preLum));
    float satRolloff = mix(1.03, 0.88, smoothstep(0.55, 2.20, preLum));
    hdr = mix(vec3(luminance(hdr)), hdr, satRolloff);
    vec3 srgb = pow(max(toneMapAgX(hdr), vec3(0.0)), vec3(1.02));
    float postLum = luminance(srgb);
    srgb *= mix(vec3(0.97, 0.99, 1.03), vec3(1.02, 1.00, 0.97), smoothstep(0.08, 0.65, postLum));
    srgb  = clamp(mix(vec3(luminance(srgb)), srgb, float(SATURATION_PCT) * 0.01), 0.0, 1.0);
    float vig = 1.0 - smoothstep(0.48, 1.18, length(vTexCoord - vec2(0.5))) * 0.14;
    srgb *= vig;

    // Clean 8-bit dither after AgX (16x16 texel-locked Bayer lighting crush runs in CSComposite)
    float dither  = (interleavedGradientNoise(gl_FragCoord.xy) - 0.5) / 255.0;
    vec3 finalCol = clamp(srgb + dither, 0.0, 1.0);

#if SHOW_VERSION_OVERLAY
    finalCol = applyVersionOverlay(finalCol, gl_FragCoord.xy);
#endif

    outColor = vec4(finalCol, 1.0);
}