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

#if ENABLE_POST_DLSS_TEXEL_SNAP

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

    // Recover axis-aligned geometric face normal even under generated normal tilts (<= 24 deg -> cos >= 0.91 > 0.78)
    // so 16x16 post-DLSS texel snap layers cleanly ON TOP of generated normals while angled/curved meshes stay smooth.
    vec3 absN = abs(N);
    if (max(absN.x, max(absN.y, absN.z)) <= 0.78) {
        return hdrHere;
    }
    float isX  = step(absN.y, absN.x) * step(absN.z, absN.x);
    float isY  = (1.0 - isX) * step(absN.z, absN.y);
    float isZ  = 1.0 - isX - isY;
    vec3  geoN = vec3(isX * sign(N.x), isY * sign(N.y), isZ * sign(N.z));

    // Snap BOTH matte surfaces and glossy/metallic specular reflectors onto Minecraft's 16x16 world texel grid!
    float f0Max       = max(col2.r, max(col2.g, col2.b));
    float glossyMask  = max(1.0 - smoothstep(0.24, 0.44, col2.a), smoothstep(0.14, 0.30, f0Max));

    vec3  feetPos  = reconstructFeetPos(uv, depth, nearNdcZ, farNdcZ);
    float viewDist = length(feetPos);
    float distFade = 1.0 - smoothstep(48.0, 80.0, viewDist);
    if (distFade <= 0.01 || viewDist <= 1e-4) {
        return hdrHere;
    }

    vec3  V         = -feetPos / viewDist;
    float grazeFade = smoothstep(0.05, 0.14, abs(dot(geoN, V)));
    float weight    = distFade * grazeFade;
    if (weight <= 0.01) {
        return hdrHere;
    }

    // CONTRACT.md §7.1: Branchless world-locked 16x16 tangent-plane texel center
    vec3  camFrac = fract(cameraPosition);
    vec3  pFrac   = camFrac + feetPos;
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
    vec3 NSnap    = col3Snap.rgb * inversesqrt(nSnapLenSq);
    vec3 absNSnap = abs(NSnap);
    if (max(absNSnap.x, max(absNSnap.y, absNSnap.z)) <= 0.78) {
        return hdrHere;
    }
    float sIsX     = step(absNSnap.y, absNSnap.x) * step(absNSnap.z, absNSnap.x);
    float sIsY     = (1.0 - sIsX) * step(absNSnap.z, absNSnap.y);
    float sIsZ     = 1.0 - sIsX - sIsY;
    vec3  geoNSnap = vec3(sIsX * sign(NSnap.x), sIsY * sign(NSnap.y), sIsZ * sign(NSnap.z));
    if (dot(geoNSnap, geoN) < 0.98) {
        return hdrHere;
    }

    vec3  feetSnapActual = reconstructFeetPos(snapUv, depthSnap, nearNdcZ, farNdcZ);
    float planeErr       = abs(dot(feetSnapActual - feetPos, geoN));
    float centerErr      = length(feetSnapActual - snappedFeet);
    if (planeErr > 0.035 || centerErr > 0.09) {
        return hdrHere;
    }

    // 5-tap intra-texel average around snapUv: demodulate diffuse irradiance on matte blocks,
    // and directly snap full HDR specular+diffuse radiance on glossy/metallic reflectors so reflections lock to 16x16 texels!
    vec2  outTexel   = 1.0 / max(vec2(viewWidth, viewHeight), vec2(1.0));
    vec3  albedoHere = clamp(col1.rgb, vec3(0.02), vec3(0.99));
    vec3  c5Center   = max(texture(colortex5, snapUv).rgb, vec3(0.0));
    vec3  irrSum     = c5Center / clamp(texture(colortex1, snapUv).rgb, vec3(0.04), vec3(0.99));
    vec3  radSum     = c5Center;
    float wSum       = 2.0;
    irrSum          *= 2.0;
    radSum          *= 2.0;
    const vec2 kDiag[4] = vec2[4](vec2(-0.85, -0.85), vec2(0.85, -0.85), vec2(-0.85, 0.85), vec2(0.85, 0.85));
    for (int i = 0; i < 4; ++i) {
        vec2 suv = clamp(snapUv + kDiag[i] * outTexel, vec2(0.001), vec2(0.999));
        ivec2 gp = clamp(ivec2(floor(suv * vec2(gbufSize))), ivec2(0), gbufSize - 1);
        vec3 nt  = texelFetch(colortex3, gp, 0).rgb;
        float ntLenSq = dot(nt, nt);
        if (ntLenSq > 1e-5 && abs(texelFetch(depthtex0, gp, 0).r - depthSnap) < 0.002) {
            vec3 ntN = nt * inversesqrt(ntLenSq);
            vec3 aNt = abs(ntN);
            float tIsX = step(aNt.y, aNt.x) * step(aNt.z, aNt.x);
            float tIsY = (1.0 - tIsX) * step(aNt.z, aNt.y);
            float tIsZ = 1.0 - tIsX - tIsY;
            vec3 geoNt = vec3(tIsX * sign(ntN.x), tIsY * sign(ntN.y), tIsZ * sign(ntN.z));
            if (max(aNt.x, max(aNt.y, aNt.z)) > 0.78 && dot(geoNt, geoN) > 0.98) {
                vec3 c5Tap = max(texture(colortex5, suv).rgb, vec3(0.0));
                irrSum += c5Tap / clamp(texture(colortex1, suv).rgb, vec3(0.04), vec3(0.99));
                radSum += c5Tap;
                wSum   += 1.0;
            }
        }
    }
    vec3  snappedMatte  = (irrSum / wSum) * albedoHere;
    vec3  snappedGlossy = (radSum / wSum);
    vec3  snappedHdr    = mix(snappedMatte, snappedGlossy, glossyMask);

    // Gently relax snap during rapid camera pan; keep full 16x16 texel snap across the whole texel base
    // so native-res 1/8-texel generated normal bevels carve cleanly ON TOP of the 16x16-snapped base!
    vec2  mvPx       = texelFetch(colortex4, herePx, 0).rg * vec2(gbufSize);
    float motionFade = 1.0 - 0.65 * smoothstep(2.0, 14.0, length(mvPx));

    return mix(hdrHere, snappedHdr, weight * motionFade);
}
#endif

// Native-Resolution Revox 1/8-Texel Generated Normal Bevel Relighting:
// DLSS Ultra Performance / Performance downsamples G-buffers by 2x-3x before DXR shading and DLSS-RR smooths
// 1-2px normal spikes. Here at full native resolution we read the exact native colortex3 carved bevel normal
// (flat pixel interiors have bevelMag == 0 -> untouched!) and relight ONLY the 1/8-texel bevel rim using the
// real local 3D DXR irradiance gradient measured from colortex5 / colortex1 on the same block face.
vec3 applyNativeGeneratedNormalRelief(vec2 uv, vec3 hdrHere) {
#if GENERATED_NORMALS == 0
    return hdrHere;
#else
    ivec2 gbufSize = textureSize(colortex3, 0);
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
    const uint kSkipFlags = MAT_FLAG_SKY_UNLIT | MAT_FLAG_FIRST_PERSON_HAND |
                            MAT_FLAG_FOLIAGE_CUTOUT | MAT_FLAG_WATER_TRANSMISSIVE;
    if (isFarSky || emissiveTier > 0u || (matFlags & kSkipFlags) != 0u || col3.a > 0.5 ||
        (texelFetch(colortex7, herePx, 0).a > 0.1 && texelFetch(colortex6, herePx, 0).a > 0.0)) {
        return hdrHere;
    }

    float nLenSq = dot(col3.rgb, col3.rgb);
    if (nLenSq < 1e-5) {
        return hdrHere;
    }
    vec3 N    = col3.rgb * inversesqrt(nLenSq);
    vec3 absN = abs(N);
    if (max(absN.x, max(absN.y, absN.z)) <= 0.76) {
        return hdrHere;
    }
    float isX  = step(absN.y, absN.x) * step(absN.z, absN.x);
    float isY  = (1.0 - isX) * step(absN.z, absN.y);
    float isZ  = 1.0 - isX - isY;
    vec3  geoN = vec3(isX * sign(N.x), isY * sign(N.y), isZ * sign(N.z));

    // Pure tangent-plane bevel displacement (zero across the flat interior of every 16x16 pixel!)
    vec3  dN       = N - geoN * dot(N, geoN);
    float bevelMag = length(dN);
    if (bevelMag < 0.012) {
        return hdrHere;
    }

    vec3  feetPos  = reconstructFeetPos(uv, depth, nearNdcZ, farNdcZ);
    float viewDist = length(feetPos);
    float distFade = 1.0 - smoothstep(14.0, 36.0, viewDist);
    if (distFade <= 0.01 || viewDist <= 1e-4) {
        return hdrHere;
    }
    vec3 V = -feetPos / viewDist;

    // Measure the REAL local 3D DXR irradiance gradient on this exact geometric face from colortex5 / colortex1
    vec2  outTexel   = 1.0 / max(vec2(viewWidth, viewHeight), vec2(1.0));
    vec3  albHere    = clamp(col1.rgb, vec3(0.04), vec3(0.99));
    vec3  irrHere    = max(hdrHere, vec3(0.0)) / albHere;
    float lumHere    = luminance(irrHere);

    vec3  lightTan   = vec3(0.0);
    vec3  peakIrr    = irrHere;
    float peakLum    = lumHere;
    const vec2 kDirs[8] = vec2[8](
        vec2( 5.0,  0.0), vec2(-5.0,  0.0), vec2( 0.0,  5.0), vec2( 0.0, -5.0),
        vec2(14.0,  0.0), vec2(-14.0, 0.0), vec2( 0.0, 14.0), vec2( 0.0, -14.0)
    );
    const float kW[8] = float[8](1.0, 1.0, 1.0, 1.0, 0.75, 0.75, 0.75, 0.75);

    for (int i = 0; i < 8; ++i) {
        vec2  suv = clamp(uv + kDirs[i] * outTexel, vec2(0.002), vec2(0.998));
        ivec2 gp  = clamp(ivec2(floor(suv * vec2(gbufSize))), ivec2(0), gbufSize - 1);
        float dT  = texelFetch(depthtex0, gp, 0).r;
        if (abs(dT - depth) > 0.008) continue;
        vec4 c3T  = texelFetch(colortex3, gp, 0);
        float lT  = dot(c3T.rgb, c3T.rgb);
        if (lT < 1e-5 || c3T.a > 0.5) continue;
        vec3 nT   = c3T.rgb * inversesqrt(lT);
        if (dot(nT, geoN) < 0.72) continue;

        vec4 c1T  = texelFetch(colortex1, gp, 0);
        uint pfT  = uint(round(c1T.a * 255.0));
        if ((pfT & kSkipFlags) != 0u) continue;

        vec3 irrT = max(texture(colortex5, suv).rgb, vec3(0.0)) / clamp(c1T.rgb, vec3(0.04), vec3(0.99));
        float lIrr = luminance(irrT);
        vec3 pT   = reconstructFeetPos(suv, dT, nearNdcZ, farNdcZ);
        vec3 dP   = pT - feetPos;
        dP       -= geoN * dot(dP, geoN);
        float dPLenSq = dot(dP, dP);
        if (dPLenSq > 1e-5) {
            float dLum = (lIrr - lumHere) / max(lumHere + lIrr * 0.35 + 0.04, 0.04);
            lightTan  += (dP * inversesqrt(dPLenSq)) * (dLum * kW[i]);
        }
        if (lIrr > peakLum) {
            peakLum = lIrr;
            peakIrr = irrT;
        }
    }

    // Subtle physically-grounded overhead fallback only when local irradiance across the face is completely uniform
    vec3 fallbackTan = (abs(geoN.y) < 0.5) ? vec3(0.0, 1.0, 0.0) : normalize(vec3(V.x, 0.0, V.z) + vec3(1e-4, 0.0, 0.0));
    float gradStr    = length(lightTan);
    vec3  tanDir     = (gradStr > 1e-4)
        ? normalize((lightTan / gradStr) + fallbackTan * (0.24 / (1.0 + gradStr * 5.0)))
        : fallbackTan;
    vec3  L_eff      = normalize(geoN * 0.50 + tanDir * 0.86);

    float baseNdl    = max(dot(geoN, L_eff), 0.25);
    float bevelNdl   = max(dot(N, L_eff), 0.04);
    float lambertMod = clamp(bevelNdl / baseNdl, 0.56, 1.38);

    float multScale = clamp(float(GENERATED_NORMAL_MULT) * 0.01, 0.25, 2.5);
    float strength  = clamp(0.45 * multScale, 0.12, 1.05) * distFade;
#if DLSS_MODE >= 3
    strength *= 0.72;
#endif
    float bevelMask = smoothstep(0.015, 0.15, bevelMag);
    vec3  outHdr    = hdrHere * mix(1.0, lambertMod, clamp(strength * bevelMask, 0.0, 1.0));

    // Crisp native-res bevel rim specular catching the exact local DXR light color (subtle & refined at 100%)
    float rough = clamp(col2.a, 0.06, 0.96);
    if (rough < 0.86 && bevelNdl > baseNdl) {
        vec3  H         = normalize(V + L_eff);
        float specExp   = mix(46.0, 14.0, rough);
        float specDelta = max(pow(max(dot(N, H), 0.0), specExp) - pow(max(dot(geoN, H), 0.0), specExp), 0.0);
        vec3  f0        = max(col2.rgb, vec3(0.045));
        vec3  F         = f0 + (1.0 - f0) * pow(1.0 - max(dot(V, H), 0.0), 5.0);
        float roughGain = (1.0 - smoothstep(0.54, 0.86, rough)) * 0.34 + 0.10;
        vec3  specLight = mix(irrHere, peakIrr, 0.40);
        outHdr += min(F * (specDelta * roughGain * 1.05 * strength * bevelMask) * specLight, vec3(0.85));
    }

    return outHdr;
#endif
}

// Revox-Exact Distance-Based Bloom + Nocturnal BLOOM_FOG (bloomFog.glsl):
// Zero haziness on close foreground objects (< 15m), silky dreamy mist halo wrapping distant lights,
// cherry trees, windmills, moon, and the cool slate-blue night horizon (daytime stays crisp & untouched!).
vec3 sampleBloomRevoxDual(vec2 uv, vec2 texel) {
    float nearNdcZ, farNdcZ;
    getDepthNdcRange(nearNdcZ, farNdcZ);

    // Estimate scene darkness from upper sky / frame luminance so nocturnal BLOOM_FOG activates ONLY at night
    float skyProbeLum = 0.0;
    for (int p = 0; p < 4; ++p) {
        vec2 puv = vec2(0.20 + float(p) * 0.20, 0.88);
        skyProbeLum += luminance(max(texture(colortex5, puv).rgb, vec3(0.0)));
    }
    skyProbeLum *= 0.25;
    float nightBloomFogW = 1.0 - smoothstep(0.035, 0.14, skyProbeLum);

    const vec2 wideOff[16] = vec2[16](
        vec2(-5.5,  -5.5), vec2( 5.5,  -5.5), vec2(-5.5,   5.5), vec2( 5.5,   5.5),
        vec2(-14.0,  0.0), vec2(14.0,   0.0), vec2( 0.0, -14.0), vec2( 0.0,  14.0),
        vec2(-24.0,-13.0), vec2(24.0, -13.0), vec2(-24.0, 13.0), vec2(24.0,  13.0),
        vec2(-38.0,  0.0), vec2(38.0,   0.0), vec2( 0.0, -38.0), vec2( 0.0,  38.0)
    );
    const float radW[16] = float[16](
        1.00, 1.00, 1.00, 1.00,
        0.84, 0.84, 0.84, 0.84,
        0.65, 0.65, 0.65, 0.65,
        0.46, 0.46, 0.46, 0.46
    );
    vec3 accum = vec3(0.0); float wSum = 0.0;
    for (int i = 0; i < 16; ++i) {
        vec2 suv = clamp(uv + wideOff[i] * texel, vec2(0.002), vec2(0.998));
        vec3 s   = max(texture(colortex5, suv).rgb, vec3(0.0));
        float lum = luminance(s);

        // Revox bloomFog.glsl: pow4(1 - exp(-dist * 0.02)) -> 0.00 at 5m, 0.06 at 35m, 0.41 at 80m, 1.0 on distant horizon!
        float tapD   = texture(depthtex0, suv).r;
        bool  tapSky = (nearNdcZ > farNdcZ) ? (tapD <= 1e-5) : (tapD >= 1.0 - 1e-5);
        float tapDist = tapSky ? 240.0 : length(reconstructFeetPos(suv, tapD, nearNdcZ, farNdcZ));
        float b1      = 1.0 - exp(-tapDist * 0.02);
        float b2      = b1 * b1;
        float distMist = b2 * b2 * nightBloomFogW;

        float softBright = max(lum - 0.44, 0.0) / max(lum, 1e-4);
        // Distance-gated dreamy night mist bloom: lifts distant lanterns, horizon haze, cherry trees & tower sign
        // without adding ANY haze to close foreground objects (< 18m)!
        vec3 br = s * (softBright * 0.82 + distMist * (0.55 + 0.55 * smoothstep(0.02, 0.25, lum)));
        float kw = radW[i] / (1.0 + luminance(br) * 0.72);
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
    hdr = applyNativeGeneratedNormalRelief(sampleUv, hdr);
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
    hdr += sampleBloomKaris(sampleUv, texel) * (0.115 * bloomAmt);
    hdr += sampleBloomRevoxDual(sampleUv, texel) * (0.165 * bloomAmt);
#endif
    hdr *= (float(EXPOSURE_PCT) * 0.01);
    vec3 srgb = pow(max(toneMapAgX(hdr), vec3(0.0)), vec3(1.14));
    float postLum = luminance(srgb);
    // Neutral deep shadows (no artificial blue cast on dark charcoal blackstone); subtle warmth on bright highlights
    srgb *= mix(vec3(1.0, 1.0, 1.0), vec3(1.02, 1.005, 0.98), smoothstep(0.18, 0.72, postLum));
    float vib = float(SATURATION_PCT) * 0.0102;
    srgb  = clamp(mix(vec3(luminance(srgb)), srgb, vib), 0.0, 1.0);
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