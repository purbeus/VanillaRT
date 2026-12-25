// VibrantPT Stage D: Native HLSL Post-Processing Compute Shader (Phase 1 Decoupling)
// Replaces RenderDragon's final.fsh with a live-tunable cs_6_5 compute pass reading colortex5 HDR + native G-buffers
// and writing the final AgX-graded, bloomed, 8-bit dithered sRGB output back into colortex5.

#include "physical_atmosphere.hlsli"

static const uint MAT_EMISSIVE_TIER_MASK      = 0x0Fu;
static const uint MAT_FLAG_FOLIAGE_CUTOUT     = 0x10u;
static const uint MAT_FLAG_WATER_TRANSMISSIVE = 0x20u;
static const uint MAT_FLAG_FIRST_PERSON_HAND  = 0x40u;
static const uint MAT_FLAG_SKY_UNLIT          = 0x80u;

static const uint POST_FLAG_TEXEL_SNAP        = 1u << 0;
static const uint POST_FLAG_GEN_NORMALS       = 1u << 1;
static const uint POST_FLAG_BLOOM             = 1u << 2;
static const uint POST_FLAG_UNDERWATER_FX     = 1u << 3;
static const uint POST_FLAG_VERSION_BADGE     = 1u << 4;
static const uint FINAL_POST_FLAG_BAYER_CRUSH = 1u << 5;
static const uint POST_FLAG_D3D12_Y_DOWN        = 1u << 6;
static const uint POST_FLAG_HAS_FORWARD_HDR     = 1u << 7;
static const uint POST_FLAG_HAS_HAND_DEPTH      = 1u << 8;
static const uint POST_FLAG_HUE_SHIFT           = 1u << 13;
static const uint POST_FLAG_HAS_NATIVE_GBUF     = 1u << 22;
static const uint POST_FLAG_HAS_BEDROCK_LOD     = 1u << 23;
static const uint POST_FLAG_LOD_EDGE_DECONTAM   = 1u << 24;
static const uint POST_FLAG_PHYSICAL_ATMO       = 1u << 25;
static const uint POST_FLAG_VALLEY_MIST         = 1u << 26;
static const uint POST_FLAG_ALPENGLOW           = 1u << 27;
static const uint POST_FLAG_LOD_GODRAYS         = 1u << 28;

cbuffer FinalPostCB : register(b0) {
    row_major float4x4 g_ViewProj;
    row_major float4x4 g_InvViewProj;
    float4             g_CamPos;          // xyz = world cameraPos, w = nearPlane
    float4             g_CamRight;        // xyz = cameraRight,     w = farPlane
    float4             g_CamUp;           // xyz = cameraUp,        w = frameTimeSec
    uint2              g_OutSize;
    uint2              g_GbufSize;
    uint               g_DepthInverted;
    uint               g_Flags;
    uint               g_BloomQuality;
    uint               g_DebugView;
    uint               g_EyeMedium;       // 0=Air, 1=Water, 2=Lava
    uint               g_DlssMode;        // 0=U, 1=P, 2=B, 3=Q, 4=D
    float              g_GenNormalMult;
    float              g_BloomStrength;
    float              g_Exposure;
    float              g_Saturation;
    float              g_UnderwaterFogDens;
    float              g_UnderwaterDistort;
    uint2              g_BloomQtrSize;
    uint2              g_BloomEighthSize;
    float4             g_BiomeGradeParams; // x=colorGradeTemp, y=colorGradeSat
    float4             g_PostGradeA;       // x=contrast, y=agxPunch, z=bloomThreshold, w=vignetteStrength
    float4             g_PostGradeB;       // x=shadowLift, y=highlightRolloff, z=underwaterTintStrength, w=bayerLevels
    float4             g_PostOpticsA;      // x=genNormSharpness, y=genNormCrevice, z=purkinjeStr, w=purkinjeThresh
    float4             g_PostOpticsB;      // x=heatShimmerStr, y=heatShimmerSpd, z=starGlareStr, w=starGlareThresh
    float4             g_PostGradeC;       // x=vibrance, y=lowerCurve, z=upperCurve, w=colorTint
    float4             g_PostGradeD;       // x=colorTemp, y=highlightDesat, z=toneMapMode, w=sunEl
    float4             g_PostArtA;         // x=hueShiftStr, y=biomeSplitToneStr, z=shadowHueRampStr, w=biomeTempSign
    float4             g_PostArtB;         // xyz=biomeShadowTint, w=ditherPenumbraStr
    float4             g_PostArtC;         // x=matAwareBevelStr, y=pixelHeatShimmerStr, z=hybridBloomCoreStr, w=reserved
    float4             g_LodParams;        // x=fadeStart, y=fadeEnd, z=maxLodDist, w=fogDensity
    float4             g_LodFogColor;      // rgb=fogColor, a=active(fogStart)
    float4             g_SunDirAndRain;    // xyz=unit sunDir, w=rainLevel
    float4             g_SunRadAndMist;    // rgb=sunRadiance, w=valleyMistStrength
    float4             g_SkyZenithAndHum;  // rgb=skyZenith, w=biomeHumidity
    float4             g_LodClipParams;    // x=clipOriginX, y=clipOriginZ, z=clipSizeBlocks, w=hasClipmap
    float4             g_LodShadowParams;  // x=shadowRadius, y=hasShadowMap, z=timeOfDayNorm, w=sunsetWarmth
};

Texture2D<float4> g_SrcColor5      : register(t0);
Texture2D<float4> g_Color0         : register(t1);
Texture2D<float4> g_Color1         : register(t2);
Texture2D<float4> g_Color2         : register(t3);
Texture2D<float4> g_Color3         : register(t4);
Texture2D<float2> g_Color4         : register(t5);
Texture2D<float4> g_Color6         : register(t6);
Texture2D<float4> g_Color7         : register(t7);
Texture2D<float>  g_Depth0         : register(t8);
Texture2D<float4> g_BloomTex       : register(t9);
Texture2D<float4> g_DlssSpecAlbedo : register(t10);
Texture2D<float>  g_HandDepth      : register(t11);
Texture2D<float4> g_SelOutlineSnap : register(t12);
Texture2D<float4> g_NativeAlbedo   : register(t13);
Texture2D<float>  g_NativeDepth    : register(t14);
Texture2D<float4> g_LodColor       : register(t15);
Texture2D<float>  g_LodDepth       : register(t16);
Texture2D<float>  g_LodHeightClip  : register(t17);
Texture2D<float>  g_LodShadowMap   : register(t18);

RWTexture2D<float4> g_OutColor5 : register(u0);

SamplerState g_LinearClamp : register(s0);
SamplerState g_PointClamp  : register(s1);

float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 LinearToSrgb(float3 c) {
    c = max(c, float3(0.0, 0.0, 0.0));
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055);
}
float3 SrgbToLinearPost(float3 c) {
    c = max(c, 0.0);
    return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
}
int2 UvToOutPx(float2 uvIn) {
    return clamp(int2(floor(uvIn * float2(g_OutSize))), int2(0, 0), int2(g_OutSize) - 1);
}

bool IsFarSkyDepth(float d) {
    return (g_DepthInverted != 0u) ? (d <= 1e-6) : (d >= 1.0 - 1e-6);
}

float3 ReconstructRelPos(float2 uv, float depth) {
    bool   yDown = (g_Flags & POST_FLAG_D3D12_Y_DOWN) != 0u;
    float2 ndc   = float2(uv.x * 2.0 - 1.0, yDown ? (1.0 - uv.y * 2.0) : (uv.y * 2.0 - 1.0));
    float4 relH  = mul(float4(ndc, depth, 1.0), g_InvViewProj);
    return relH.xyz * ((abs(relH.w) > 1e-6) ? rcp(relH.w) : 1.0);
}

float LinearizeDist(float depth) {
    float n = max(g_CamPos.w, 0.01);
    float f = max(g_CamRight.w, n + 1.0);
    if (g_DepthInverted != 0u) {
        return clamp((n * f) / max(n + depth * (f - n), 1e-4), 0.0, 240.0);
    }
    return clamp((n * f) / max(f - depth * (f - n), 1e-4), 0.0, 240.0);
}

int2 UvToGbufPx(float2 uvIn) {
    return clamp(int2(floor(uvIn * float2(g_GbufSize) + g_BiomeGradeParams.zw)), int2(0, 0), int2(g_GbufSize) - 1);
}
float2 GbufPxToUv(int2 gpIn) {
    return (float2(gpIn) + 0.5 - g_BiomeGradeParams.zw) / float2(g_GbufSize);
}

float3 ApplyTexelSnapAndNormalRelief(float2 uv, float3 hdrHere) {
    if (g_GbufSize.x <= 1u || g_GbufSize.y <= 1u) {
        return hdrHere;
    }

    int2   gSize  = int2(g_GbufSize);
    int2   herePx = UvToGbufPx(uv);
    float4 col1   = g_Color1.Load(int3(herePx, 0));
    float4 col2   = g_Color2.Load(int3(herePx, 0));
    float4 col3   = g_Color3.Load(int3(herePx, 0));
    float  depth  = g_Depth0.Load(int3(herePx, 0));

    uint packedFlags  = uint(round(col1.a * 255.0));
    uint emissiveTier = packedFlags & MAT_EMISSIVE_TIER_MASK;
    uint matFlags     = packedFlags & ~MAT_EMISSIVE_TIER_MASK;

    const uint kSkipFlags = MAT_FLAG_SKY_UNLIT | MAT_FLAG_FIRST_PERSON_HAND |
                            MAT_FLAG_FOLIAGE_CUTOUT | MAT_FLAG_WATER_TRANSMISSIVE;
    if (IsFarSkyDepth(depth) || emissiveTier > 0u || (matFlags & kSkipFlags) != 0u || col3.a > 0.5 ||
        (g_Color7.SampleLevel(g_PointClamp, uv, 0).a > 0.1)) {
        return hdrHere;
    }

    float nLenSq = dot(col3.rgb, col3.rgb);
    if (nLenSq < 1e-5) {
        return hdrHere;
    }
    float3 N    = col3.rgb * rsqrt(nLenSq);
    float3 absN = abs(N);
    if (max(absN.x, max(absN.y, absN.z)) <= 0.76) {
        return hdrHere;
    }
    float  isX  = step(absN.y, absN.x) * step(absN.z, absN.x);
    float  isY  = (1.0 - isX) * step(absN.z, absN.y);
    float  isZ  = 1.0 - isX - isY;
    float3 geoN = float3(isX * sign(N.x), isY * sign(N.y), isZ * sign(N.z));

    if ((g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u) {
        float3 preFwd  = max(g_Color0.SampleLevel(g_LinearClamp, uv, 0).rgb, 0.0);
        float3 fwdDiff = abs(hdrHere - preFwd);
        float  relDiff = (fwdDiff.r + fwdDiff.g + fwdDiff.b) / max(preFwd.r + preFwd.g + preFwd.b + 0.05, 0.05);
        if (relDiff > 0.08) {
            return hdrHere;
        }
    }

    // v1.3 W6b: True native-4K albedo & depth reconstruction (zero 1080p->4K staircase on PT DLSS-RR)
    bool   hasNatGb    = (g_Flags & POST_FLAG_HAS_NATIVE_GBUF) != 0u;
    int2   hereOutPx   = UvToOutPx(uv);
    float  natDepthH   = hasNatGb ? g_NativeDepth.Load(int3(hereOutPx, 0)) : depth;
    float  linNatD     = LinearizeDist(natDepthH);
    float  linGbufD    = LinearizeDist(depth);
    bool   natSameSurf = hasNatGb && !IsFarSkyDepth(natDepthH) && (abs(linNatD - linGbufD) <= max(linGbufD * 0.03, 0.05));
    float3 natAlbHere  = natSameSurf ? clamp(SrgbToLinearPost(g_NativeAlbedo.Load(int3(hereOutPx, 0)).rgb), 0.03, 0.99) : clamp(col1.rgb, 0.03, 0.99);
    float3 feetPos;
    if (natSameSurf) {
        feetPos = ReconstructRelPos(uv, natDepthH);
    } else {
        float2 hereGbufUv  = (float2(herePx) + 0.5 - g_BiomeGradeParams.zw) / float2(g_GbufSize);
        float3 feetPosGbuf = ReconstructRelPos(hereGbufUv, depth);
        float3 rayDir4k    = normalize(ReconstructRelPos(uv, depth));
        float  rayDenom    = dot(rayDir4k, geoN);
        feetPos            = (abs(rayDenom) > 0.05) ? (rayDir4k * (dot(feetPosGbuf, geoN) / rayDenom)) : feetPosGbuf;
    }
    float  viewDist = length(feetPos);
    if (viewDist < 0.35) {
        return hdrHere;
    }
    float3 V        = -feetPos / viewDist;
    float2 outTexel = rcp(max(float2(g_OutSize), float2(1.0, 1.0)));

    // 1. Motion-invariant 16x16 world-texel snap
    float3 baseHdr = hdrHere;
    float appliedSnapW = 0.0;
    if ((g_Flags & POST_FLAG_TEXEL_SNAP) != 0u && (((g_Flags & POST_FLAG_HAS_HAND_DEPTH) != 0u) || viewDist >= 0.85)) {
        float distFade   = 1.0 - smoothstep(48.0, 80.0, viewDist);
        float grazeFade  = smoothstep(0.03, 0.10, abs(dot(geoN, V)));
        float snapWeight = distFade * grazeFade;
        if (snapWeight > 0.01 && max(absN.x, max(absN.y, absN.z)) > 0.78) {
            float3 camFrac     = frac(g_CamPos.xyz);
            float3 pFrac       = camFrac + feetPos;
            float3 mask        = float3(1.0 - isX, 1.0 - isY, 1.0 - isZ);

            const float D      = 16.0;
            const float invD   = 1.0 / 16.0;
            float3 snappedFrac = (floor(pFrac * D) + 0.5) * invD;
            float3 delta       = (snappedFrac - pFrac) * mask;
            float  maxDisp     = 0.70710678 * invD;
            float  dispSq      = dot(delta, delta);
            float  over        = step(maxDisp * maxDisp, dispSq);
            float  clampScale  = lerp(1.0, maxDisp * rsqrt(max(dispSq, 1e-12)), over);
            float3 snappedFeet = feetPos + delta * clampScale;

            float4 snapClip = mul(float4(snappedFeet, 1.0), g_ViewProj);
            if (snapClip.w > 1e-4) {
                float2 snapNdc = snapClip.xy / snapClip.w;
                float2 snapUv  = float2(
                    snapNdc.x * 0.5 + 0.5,
                    ((g_Flags & POST_FLAG_D3D12_Y_DOWN) != 0u) ? (0.5 - snapNdc.y * 0.5) : (snapNdc.y * 0.5 + 0.5)
                );
                if (all(snapUv > 0.001) && all(snapUv < 0.999)) {
                    int2   snapGbufPx = clamp(int2(floor(snapUv * float2(g_GbufSize) + g_BiomeGradeParams.zw)), int2(0, 0), gSize - 1);
                    float4 col1Snap   = g_Color1.Load(int3(snapGbufPx, 0));
                    float4 col3Snap   = g_Color3.Load(int3(snapGbufPx, 0));
                    float  depthSnap  = g_Depth0.Load(int3(snapGbufPx, 0));

                    uint  packedSnap = uint(round(col1Snap.a * 255.0));
                    float nSnapLenSq = dot(col3Snap.rgb, col3Snap.rgb);
                    if ((packedSnap & MAT_EMISSIVE_TIER_MASK) == 0u &&
                        (packedSnap & kSkipFlags) == 0u &&
                        col3Snap.a <= 0.5 && nSnapLenSq >= 1e-5) {
                        float3 NSnap    = col3Snap.rgb * rsqrt(nSnapLenSq);
                        float3 absNSnap = abs(NSnap);
                        float  sIsX     = step(absNSnap.y, absNSnap.x) * step(absNSnap.z, absNSnap.x);
                        float  sIsY     = (1.0 - sIsX) * step(absNSnap.z, absNSnap.y);
                        float  sIsZ     = 1.0 - sIsX - sIsY;
                        float3 geoNSnap = float3(sIsX * sign(NSnap.x), sIsY * sign(NSnap.y), sIsZ * sign(NSnap.z));
                        if (max(absNSnap.x, max(absNSnap.y, absNSnap.z)) > 0.78 && dot(geoNSnap, geoN) >= 0.98) {
                            float2 snapGbufUv     = (float2(snapGbufPx) + 0.5 - g_BiomeGradeParams.zw) / float2(g_GbufSize);
                            float3 feetSnapGbuf   = ReconstructRelPos(snapGbufUv, depthSnap);
                            float3 rayDirSnap     = normalize(ReconstructRelPos(snapUv, depthSnap));
                            float  snapDenom      = dot(rayDirSnap, geoNSnap);
                            float3 feetSnapActual = (abs(snapDenom) > 0.05) ? (rayDirSnap * (dot(feetSnapGbuf, geoNSnap) / snapDenom)) : feetSnapGbuf;
                            float  planeErr       = abs(dot(feetSnapActual - feetPos, geoN));
                            float  centerErr      = length(feetSnapActual - snappedFeet);
                            if (planeErr <= 0.065 && centerErr <= 0.12) {
                                float  f0Max      = max(col2.r, max(col2.g, col2.b));
                                float  glossyMask = max(1.0 - smoothstep(0.24, 0.44, col2.a), smoothstep(0.14, 0.30, f0Max));
                                float3 albedoHere = natAlbHere;
                                float3 c5Center   = max(((g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u ? g_Color0.SampleLevel(g_LinearClamp, snapUv, 0).rgb : g_SrcColor5.SampleLevel(g_LinearClamp, snapUv, 0).rgb), 0.0);
                                float3 albCenter  = natSameSurf ? clamp(SrgbToLinearPost(g_NativeAlbedo.Load(int3(UvToOutPx(snapUv), 0)).rgb), 0.03, 0.99) : max(col1Snap.rgb, 0.03);
                                float3 matteSum   = (c5Center * clamp(albedoHere / albCenter, 0.25, 4.0)) * 2.0;
                                float3 radSum     = c5Center * 2.0;
                                float  wSum       = 2.0;
                                static const float2 kDiag[4] = {
                                    float2(-0.85, -0.85), float2(0.85, -0.85), float2(-0.85, 0.85), float2(0.85, 0.85)
                                };
                                float snapLinD = LinearizeDist(depthSnap);
                                [unroll]
                                for (uint i = 0u; i < 4u; ++i) {
                                    float2 suv = clamp(snapUv + kDiag[i] * outTexel, 0.001, 0.999);
                                    int2   gp  = clamp(int2(floor(suv * float2(g_GbufSize) + g_BiomeGradeParams.zw)), int2(0, 0), gSize - 1);
                                    float  tapLinD = LinearizeDist(g_Depth0.Load(int3(gp, 0)));
                                    if (abs(tapLinD - snapLinD) <= max(snapLinD * 0.015, 0.02)) {
                                        float3 nt      = g_Color3.Load(int3(gp, 0)).rgb;
                                        float  ntLenSq = dot(nt, nt);
                                        if (ntLenSq > 1e-5 && dot(nt * rsqrt(ntLenSq), geoN) > 0.78) {
                                            float3 c5Tap  = max(((g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u ? g_Color0.SampleLevel(g_LinearClamp, suv, 0).rgb : g_SrcColor5.SampleLevel(g_LinearClamp, suv, 0).rgb), 0.0);
                                            float3 albTap = natSameSurf ? clamp(SrgbToLinearPost(g_NativeAlbedo.Load(int3(UvToOutPx(suv), 0)).rgb), 0.03, 0.99) : max(g_Color1.Load(int3(gp, 0)).rgb, 0.03);
                                            matteSum += c5Tap * clamp(albedoHere / albTap, 0.25, 4.0);
                                            radSum   += c5Tap;
                                            wSum     += 1.0;
                                        }
                                    }
                                }
                                float3 snappedMatte  = matteSum / wSum;
                                float3 snappedGlossy = radSum / wSum;
                                float3 snappedHdr    = lerp(snappedMatte, snappedGlossy, glossyMask);

                                baseHdr = lerp(hdrHere, snappedHdr, snapWeight); appliedSnapW = snapWeight;
                            }
                        }
                    }
                }
            }
        }
    }

    if (natSameSurf && appliedSnapW < 0.99 && g_GbufSize.x < g_OutSize.x) {
        float  f0M = max(col2.r, max(col2.g, col2.b));
        float  glM = max(1.0 - smoothstep(0.24, 0.44, col2.a), smoothstep(0.14, 0.30, f0M));
        float3 r4k = clamp(natAlbHere * rcp(clamp(col1.rgb, 0.03, 0.99)), 0.58, 1.72);
        baseHdr    = lerp(baseHdr, baseHdr * r4k, (1.0 - appliedSnapW) * (1.0 - glM) * 0.72);
    }
    // 2. Native-Resolution Perceptual Extruded 16x16 Tiny-Block Bevel Normals + Crevice Depth (w39k-2 / w74: 32m cull)
    if ((g_Flags & POST_FLAG_GEN_NORMALS) != 0u && viewDist < 32.0) {
        float  gnFade     = 1.0 - smoothstep(16.0, 32.0, viewDist);
        float  multScale0 = clamp(g_GenNormalMult, 0.25, 2.5);
        float3 effN       = N;
        float  creviceMul = 1.0;
        if (gnFade > 0.01) {
            float3 camFracN = frac(g_CamPos.xyz);
            float3 pFracN   = camFracN + feetPos;
            float3 faceU    = (isY > 0.5) ? float3(1.0, 0.0, 0.0) : ((isX > 0.5) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0));
            float3 faceV    = (isY > 0.5) ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
            float2 subT     = frac(float2(dot(pFracN, faceU), dot(pFracN, faceV)) * 16.0);
            float  sharp       = saturate(g_PostOpticsA.x);
            float  crevice     = saturate(g_PostOpticsA.y);
            float  matSlopeMul = 1.0;
            // 1.2 W3b: Calibrated Material-Aware Extruded Bevels (safe bounds, zero black rim cracks around torches)
            if (g_PostArtC.x > 0.005) {
                float mRough = clamp(col2.a, 0.04, 1.0);
                float mF0    = max(col2.r, max(col2.g, col2.b));
                float hardW  = saturate(smoothstep(0.16, 0.36, mF0) + (1.0 - smoothstep(0.28, 0.56, mRough)) * 0.70);
                float softW  = smoothstep(0.68, 0.90, mRough) * (1.0 - smoothstep(0.08, 0.20, mF0));
                float maAmt  = saturate(g_PostArtC.x * 0.75);
                sharp        = clamp(sharp   + (hardW * 0.12 - softW * 0.22) * maAmt, 0.15, 0.88);
                crevice      = clamp(crevice + (hardW * 0.10 - softW * 0.22) * maAmt, 0.05, 0.65);
                matSlopeMul  = clamp(1.0 + (hardW * 0.14 - softW * 0.26) * maAmt, 0.72, 1.16);
            }
            float  edgeW    = lerp(0.46, 0.20, sharp);
            float  rimPU    = smoothstep(1.0 - edgeW, 1.0 - edgeW * 0.15, subT.x);
            float  rimNU    = smoothstep(edgeW, edgeW * 0.15, subT.x);
            float  rimPV    = smoothstep(1.0 - edgeW, 1.0 - edgeW * 0.15, subT.y);
            float  rimNV    = smoothstep(edgeW, edgeW * 0.15, subT.y);
            float  anyRim   = max(max(rimPU, rimNU), max(rimPV, rimNV));
            if (anyRim > 0.005) {
                // Perceptual sqrt(luma) height gives 3-5x crisper mid-gray stone/brick steps while ignoring flat concrete noise
                float  hC       = sqrt(max(Luminance(natAlbHere), 0.0));
                bool   yDownG   = (g_Flags & POST_FLAG_D3D12_Y_DOWN) != 0u;
                const float stW = 1.0 / 16.0;
                float3 nbAxes[4] = { faceU, -faceU, faceV, -faceV };
                float  nbRims[4] = { rimPU,  rimNU, rimPV,  rimNV };
                float3 procTan   = float3(0.0, 0.0, 0.0);
                float  crevAcc   = 0.0;
                float  slopeGain = lerp(0.85, 2.20, sharp) * (0.65 + 0.45 * multScale0) * matSlopeMul;
                [unroll]
                for (uint ni = 0u; ni < 4u; ++ni) {
                    if (nbRims[ni] <= 0.005) continue;
                    float4 nClip = mul(float4(feetPos + nbAxes[ni] * stW, 1.0), g_ViewProj);
                    if (nClip.w <= 1e-4) continue;
                    float2 nNdc = nClip.xy * rcp(nClip.w);
                    float2 nUv  = float2(nNdc.x * 0.5 + 0.5, yDownG ? (0.5 - nNdc.y * 0.5) : (nNdc.y * 0.5 + 0.5));
                    if (!all(nUv > 0.001) || !all(nUv < 0.999)) continue;
                    float3 nFeet; float hN;
                    if (natSameSurf) {
                        int2  nOp = UvToOutPx(nUv);
                        float nD4 = g_NativeDepth.Load(int3(nOp, 0));
                        nFeet     = ReconstructRelPos(nUv, nD4);
                        hN        = sqrt(max(Luminance(SrgbToLinearPost(g_NativeAlbedo.Load(int3(nOp, 0)).rgb)), 0.0));
                    } else {
                        int2   nGp     = UvToGbufPx(nUv);
                        float  nD      = g_Depth0.Load(int3(nGp, 0));
                        float2 nGbufUv = GbufPxToUv(nGp);
                        nFeet          = ReconstructRelPos(nGbufUv, nD);
                        hN             = sqrt(max(Luminance(g_Color1.Load(int3(nGp, 0)).rgb), 0.0));
                    }
                    if (abs(dot(nFeet - feetPos, geoN)) > 0.035) continue;
                    float  dh   = hC - hN;
                    float  stepMag = smoothstep(0.014, 0.090, abs(dh));
                    if (dh > 0.0) {
                        procTan += nbAxes[ni] * (nbRims[ni] * stepMag * slopeGain);
                    } else if (dh < 0.0) {
                        crevAcc += nbRims[ni] * stepMag;
                    }
                }
                effN = normalize(N + procTan);
                float minCrevice = (abs(geoN.y) < 0.35) ? 0.84 : 0.62;
                creviceMul = max(1.0 - saturate(crevAcc) * saturate(crevice * 0.44 * min(multScale0, 1.8) * gnFade), minCrevice);
            }
        }
        float3 dN       = effN - geoN * dot(effN, geoN);
        float  bevelMag = length(dN);
        baseHdr        *= creviceMul;
        if (bevelMag >= 0.008 && gnFade > 0.01) {
            float3 albHere = clamp(col1.rgb, 0.04, 0.99);
            float3 irrHere = max(baseHdr, 0.0) / albHere;
            float  lumHere = Luminance(irrHere);

            float3 tanR   = g_CamRight.xyz - geoN * dot(g_CamRight.xyz, geoN);
            float3 tanU   = g_CamUp.xyz    - geoN * dot(g_CamUp.xyz,    geoN);
            float  rLenSq = dot(tanR, tanR);
            float  uLenSq = dot(tanU, tanU);
            tanR = (rLenSq > 1e-5) ? (tanR * rsqrt(rLenSq)) : float3(0.0, 0.0, 0.0);
            tanU = (uLenSq > 1e-5) ? (tanU * rsqrt(uLenSq)) : float3(0.0, 0.0, 0.0);

            float3 lightTan = float3(0.0, 0.0, 0.0);
            float3 peakIrr  = irrHere;
            float  peakLum  = lumHere;
            static const float2 kDirs[4] = {
                float2(7.0, 0.0), float2(-7.0, 0.0), float2(0.0, 7.0), float2(0.0, -7.0)
            };
            bool yDown = (g_Flags & POST_FLAG_D3D12_Y_DOWN) != 0u;
            float3 kWorldDir[4] = { tanR, -tanR, yDown ? -tanU : tanU, yDown ? tanU : -tanU };

            [unroll]
            for (uint i = 0u; i < 4u; ++i) {
                float2 suv = clamp(uv + kDirs[i] * outTexel, 0.002, 0.998);
                int2   gp  = UvToGbufPx(suv);
                float  dT  = g_Depth0.Load(int3(gp, 0));
                if (abs(dT - depth) > 0.008) continue;
                float4 c3T = g_Color3.Load(int3(gp, 0));
                float  lT  = dot(c3T.rgb, c3T.rgb);
                if (lT < 1e-5 || c3T.a > 0.5) continue;
                if (dot(c3T.rgb * rsqrt(lT), geoN) < 0.72) continue;

                float4 c1T = g_Color1.Load(int3(gp, 0));
                uint   pfT = uint(round(c1T.a * 255.0));
                if ((pfT & kSkipFlags) != 0u) continue;

                float3 irrT = max(((g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u ? g_Color0.SampleLevel(g_LinearClamp, suv, 0).rgb : g_SrcColor5.SampleLevel(g_LinearClamp, suv, 0).rgb), 0.0) / clamp(c1T.rgb, 0.04, 0.99);
                float  lIrr = Luminance(irrT);
                float  dLum = (lIrr - lumHere) / max(lumHere + lIrr * 0.35 + 0.10, 0.10);
                lightTan   += kWorldDir[i] * dLum;
                if (lIrr > peakLum) {
                    peakLum = lIrr;
                    peakIrr = irrT;
                }
            }

            float3 fallbackTan = (abs(geoN.y) < 0.5)
                ? float3(0.0, 1.0, 0.0)
                : normalize(float3(V.x, 0.0, V.z) + float3(1e-4, 0.0, 0.0));
            float  gradStr     = length(lightTan);
            // WO-020 noise-floor deadzone: sub-threshold DLSS-RR luminance gradients on flat concrete never steer the relight direction (no re-stipple)
            float  reliefGate  = smoothstep(0.04, 0.12, gradStr);
            float3 tanDir      = (gradStr > 1e-4)
                ? normalize(lerp(fallbackTan, lightTan / gradStr, reliefGate) + fallbackTan * (0.22 / (1.0 + gradStr * 5.0)))
                : fallbackTan;
            float3 L_eff       = normalize(geoN * 0.46 + tanDir * 0.89);

            float  multScale  = clamp(g_GenNormalMult, 0.25, 2.5);
            float  baseNdl    = max(dot(geoN, L_eff), 0.26);
            float  bevelNdl   = max(dot(effN, L_eff), 0.02);
            float  rawRatio   = bevelNdl * rcp(baseNdl);
            float  boostRatio = 1.0 + (rawRatio - 1.0) * (0.64 + 0.40 * multScale);
            float  minLambert = (abs(geoN.y) < 0.35) ? 0.78 : 0.54;
            float  lambertMod = clamp(boostRatio, minLambert, 1.58);

            float  strength   = saturate(0.78 * min(multScale, 1.8)) * gnFade;
            float  bevelMask  = smoothstep(0.008, 0.075, bevelMag);
            float3 outHdr     = baseHdr * lerp(1.0, lambertMod, saturate(strength * bevelMask));

            float rough = clamp(col2.a, 0.06, 0.96);
            // w47: Only glossy/metallic blocks (rough < 0.55) get specular bevel highlights; matte wood/stone/leaves stay crisp matte
            if (rough < 0.55 && bevelNdl > baseNdl) {
                float3 H         = normalize(V + L_eff);
                float  specExp   = lerp(52.0, 18.0, rough * 1.8);
                float  specDelta = max(pow(max(dot(effN, H), 0.0), specExp) - pow(max(dot(geoN, H), 0.0), specExp), 0.0);
                float3 f0        = max(col2.rgb, 0.040);
                float3 F         = f0 + (1.0 - f0) * pow(1.0 - max(dot(V, H), 0.0), 5.0);
                float  roughGain = (1.0 - smoothstep(0.18, 0.55, rough)) * 0.42;
                float3 specLight = lerp(irrHere, peakIrr, 0.45);
                outHdr += min(F * (specDelta * roughGain * 1.15 * strength * bevelMask) * specLight, 0.75);
            }
            return outHdr;
        }
    }

    return baseHdr;
}

static const float kBayer4x4D[16] = {
    0.0/16.0, 8.0/16.0, 2.0/16.0, 10.0/16.0, 12.0/16.0, 4.0/16.0, 14.0/16.0, 6.0/16.0,
    3.0/16.0, 11.0/16.0, 1.0/16.0, 9.0/16.0, 15.0/16.0, 7.0/16.0, 13.0/16.0, 5.0/16.0
};

// WO-020 Stage D: world-locked 16x16 Bayer lighting crush on the DEMODULATED clean irradiance, applied AFTER DLSS-RR.
// Skips sky, water/glass, emissives, entities/hand/foliage (and is never called for Debug View 2).
float3 ApplyStageDBayerCrush(float2 uv, float3 hdrHere) {
    if (g_GbufSize.x <= 1u || g_GbufSize.y <= 1u) return hdrHere;
    int2   gSize  = int2(g_GbufSize);
    int2   herePx = clamp(int2(floor(uv * float2(g_GbufSize) + g_BiomeGradeParams.zw)), int2(0, 0), gSize - 1);
    float4 col1   = g_Color1.Load(int3(herePx, 0));
    float4 col3   = g_Color3.Load(int3(herePx, 0));
    float  depth  = g_Depth0.Load(int3(herePx, 0));
    uint packedFlags  = uint(round(col1.a * 255.0));
    uint emissiveTier = packedFlags & MAT_EMISSIVE_TIER_MASK;
    uint matFlags     = packedFlags & ~MAT_EMISSIVE_TIER_MASK;
    const uint kSkip = MAT_FLAG_SKY_UNLIT | MAT_FLAG_FIRST_PERSON_HAND | MAT_FLAG_FOLIAGE_CUTOUT | MAT_FLAG_WATER_TRANSMISSIVE;
    if (IsFarSkyDepth(depth) || emissiveTier > 0u || (matFlags & kSkip) != 0u || col3.a > 0.5 ||
        (g_Color7.SampleLevel(g_PointClamp, uv, 0).a > 0.1)) {
        return hdrHere;
    }
    float nLenSq = dot(col3.rgb, col3.rgb);
    if (nLenSq < 1e-5) return hdrHere;
    float3 N    = col3.rgb * rsqrt(nLenSq);
    float3 absN = abs(N);
    if (max(absN.x, max(absN.y, absN.z)) <= 0.76) return hdrHere;
    uint   face = (absN.x >= absN.y && absN.x >= absN.z) ? ((N.x >= 0.0) ? 0u : 1u)
                : (absN.y >= absN.z)                     ? ((N.y >= 0.0) ? 2u : 3u)
                                                         : ((N.z >= 0.0) ? 4u : 5u);
    float3 fN   = (face == 0u) ? float3(1, 0, 0) : (face == 1u) ? float3(-1, 0, 0) : (face == 2u) ? float3(0, 1, 0)
                : (face == 3u) ? float3(0, -1, 0) : (face == 4u) ? float3(0, 0, 1) : float3(0, 0, -1);
    float2 hereGbufUv  = (float2(herePx) + 0.5 - g_BiomeGradeParams.zw) / float2(g_GbufSize);
    float3 feetPosGbuf = ReconstructRelPos(hereGbufUv, depth);
    float3 rayDir4k    = normalize(ReconstructRelPos(uv, depth));
    float  rayDenom    = dot(rayDir4k, fN);
    float3 feetPos     = (abs(rayDenom) > 0.05) ? (rayDir4k * (dot(feetPosGbuf, fN) / rayDenom)) : feetPosGbuf;
    float  viewDist    = length(feetPos);
    if (viewDist <= 1e-4) return hdrHere;
    float3 camInt  = floor(g_CamPos.xyz);
    float3 pFrac   = (g_CamPos.xyz - camInt) + feetPos - fN * 1e-3;
    int3   bp      = int3(camInt) + int3(floor(pFrac));
    float3 fp      = pFrac - floor(pFrac);
    float2 faceUv  = saturate((face <= 1u) ? fp.zy : ((face <= 3u) ? fp.xz : fp.xy));
    int2   cell    = clamp(int2(floor(faceUv * 16.0)), int2(0, 0), int2(15, 15));
    int2   bt      = (face <= 1u) ? int2(bp.z, bp.y) : ((face <= 3u) ? int2(bp.x, bp.z) : int2(bp.x, bp.y));
    uint2  biWorld  = uint2(bt * 16 + cell) & 3u;
    uint2  biScreen = uint2(floor(uv * float2(g_GbufSize))) & 3u;
    float  bWorld   = kBayer4x4D[(biWorld.y << 2u) | biWorld.x];
    float  bScreen  = kBayer4x4D[(biScreen.y << 2u) | biScreen.x];
    float  bVal     = lerp(bWorld, bScreen, smoothstep(12.0, 24.0, viewDist));

    bool   hasNatB = (g_Flags & POST_FLAG_HAS_NATIVE_GBUF) != 0u;
    float  natDB   = hasNatB ? g_NativeDepth.Load(int3(UvToOutPx(uv), 0)) : depth;
    bool   okNatB  = hasNatB && !IsFarSkyDepth(natDB) && (abs(LinearizeDist(natDB) - LinearizeDist(depth)) <= max(LinearizeDist(depth) * 0.03, 0.05));
    if (okNatB) feetPos = ReconstructRelPos(uv, natDB);
    float3 alb     = okNatB ? clamp(SrgbToLinearPost(g_NativeAlbedo.Load(int3(UvToOutPx(uv), 0)).rgb), 0.03, 0.99) : clamp(col1.rgb, 0.03, 0.99);
    float3 irr    = max(hdrHere, 0.0) / alb;
    float  luma   = Luminance(irr);
    if (luma <= 1e-5) return hdrHere;
    // Protect vertical 1-block dirt/grass step faces from dark-luma Bayer contour striping
    float  darkLo   = (abs(N.y) < 0.35) ? 0.080 : 0.015;
    float  darkHi   = (abs(N.y) < 0.35) ? 0.260 : 0.100;
    float  darkFade = smoothstep(darkLo, darkHi, luma);
    if (darkFade <= 0.001) return hdrHere;
    float  r  = luma * rcp(1.0 + luma);
    float  lv = max(g_PostGradeB.w, 3.0);
    float  p  = pow(r, 0.45);
    float  d  = (bVal - 0.5) * rcp(lv);
    float  q  = min(pow(floor(saturate(p + d) * lv + 0.5) * rcp(lv), 1.0 / 0.45), 0.995);
    float  lq = q * rcp(max(1.0 - q, 0.005));
    return lerp(hdrHere, hdrHere * (lq * rcp(luma)), darkFade);
}

[numthreads(8, 8, 1)]
void CSBloomPrefilter(uint3 tid : SV_DispatchThreadID) {
    uint2 px = tid.xy;
    if (px.x >= g_BloomQtrSize.x || px.y >= g_BloomQtrSize.y) {
        return;
    }
    float2 uv       = (float2(px) + 0.5) * rcp(max(float2(g_BloomQtrSize), float2(1.0, 1.0)));
    float2 srcTexel = rcp(max(float2(g_OutSize), float2(1.0, 1.0)));

    float skyProbeLum = 0.0;
    if (WaveIsFirstLane()) {
        float skyProbeV = ((g_Flags & POST_FLAG_D3D12_Y_DOWN) != 0u) ? 0.12 : 0.88;
        [unroll]
        for (uint p = 0u; p < 4u; ++p) {
            float2 puv = float2(0.20 + float(p) * 0.20, skyProbeV);
            skyProbeLum += Luminance(max(g_SrcColor5.SampleLevel(g_LinearClamp, puv, 0).rgb, 0.0));
        }
        skyProbeLum *= 0.25;
    }
    skyProbeLum = WaveReadLaneFirst(skyProbeLum);
    float nightBloomFogW = 1.0 - smoothstep(0.035, 0.14, skyProbeLum);

    float tapD    = g_Depth0.SampleLevel(g_PointClamp, uv, 0);
    float tapDist = IsFarSkyDepth(tapD) ? 240.0 : LinearizeDist(tapD);
    float distMist = 0.0;
    if (nightBloomFogW > 0.01) {
        float b1      = 1.0 - exp(-tapDist * 0.02);
        float b2      = b1 * b1;
        distMist      = b2 * b2 * nightBloomFogW;
    }

    static const float2 kBox[4] = {
        float2(-1.0, -1.0), float2( 1.0, -1.0), float2(-1.0,  1.0), float2( 1.0,  1.0)
    };
    float3 tightSum   = 0.0;
    float3 wideSum    = 0.0;
    float3 emTightMax = 0.0;
    float3 emWideMax  = 0.0;
    bool   anyEmTap   = false;
    float  threshScale = max(g_PostGradeA.z, 0.20);
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        float2 suv   = clamp(uv + kBox[i] * srcTexel, 0.001, 0.999);
        float3 s     = max(g_SrcColor5.SampleLevel(g_LinearClamp, suv, 0).rgb, 0.0);
        bool   isEmTap = (max(s.r, max(s.g, s.b)) > 0.04) && (g_GbufSize.x > 1u && g_GbufSize.y > 1u) &&
                         ((uint(round(g_Color1.Load(int3(UvToGbufPx(suv), 0)).a * 255.0)) & MAT_EMISSIVE_TIER_MASK) > 0u);
        if (isEmTap) {
            // Preserve small distant emissives (1-2px torches/lanterns/lava) from bilinear dilution below threshold
            float3 sPt = max(g_SrcColor5.SampleLevel(g_PointClamp, suv, 0).rgb, 0.0);
            if (max(sPt.r, max(sPt.g, sPt.b)) <= 120.0) {
                s = max(s, sPt);
            }
        }
        if ((g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u) {
            if (max(s.r, max(s.g, s.b)) > 120.0) {
                s = max(g_Color0.SampleLevel(g_LinearClamp, suv, 0).rgb, 0.0);
            }
            float c7b = g_Color7.SampleLevel(g_PointClamp, suv, 0).a;
            if (c7b > 0.10 && c7b < 0.85) {
                // w46: Sample clean DXR glass/water (g_Color0) instead of Mojang hazy cyan glass pane in deferredHdr
                s = max(g_Color0.SampleLevel(g_LinearClamp, suv, 0).rgb, 0.0);
            }
        }
        bool isHandBloomPx = false;
        if ((g_Flags & POST_FLAG_HAS_HAND_DEPTH) != 0u) {
            float hdB = g_HandDepth.SampleLevel(g_PointClamp, suv, 0);
            if (hdB > 1e-5 && hdB < (1.0 - 1e-5)) {
                // w53: Bounded Reinhard hand bloom cap (stops 20..100+ unshadowed morning VV lux from blooming hand/rockets)
                float hL = Luminance(s);
                float hCap = lerp(0.18, 0.55, nightBloomFogW);
                s *= (hCap * rcp(1.0 + hL * 1.65));
                isHandBloomPx = true;
            }
        }
        if (!isHandBloomPx && (g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u) {
            // w53/w83/A4: Bounded Reinhard forward-overlay bloom cap, preserving vivid near & distant BeaconBeam HDR across sky & LOD terrain
            float c7h = g_Color7.SampleLevel(g_PointClamp, suv, 0).a;
            if (c7h <= 0.10) {
                float3 preH       = max(g_Color0.SampleLevel(g_LinearClamp, suv, 0).rgb, 0.0);
                float3 fwdAdd     = max(s - preH, 0.0);
                float  fL         = Luminance(fwdAdd);
                float  sPeak      = max(s.r, max(s.g, s.b));
                float  preHPeak   = max(preH.r, max(preH.g, preH.b));
                float  addPeakB   = max(fwdAdd.r, max(fwdAdd.g, fwdAdd.b));
                float  excessPeak = max(abs(s.r - preH.r), max(abs(s.g - preH.g), abs(s.b - preH.b)));
                bool   isSkyB     = IsFarSkyDepth(g_Depth0.SampleLevel(g_PointClamp, suv, 0));
                float  nearWB     = (excessPeak > 0.24 && sPeak > preHPeak + 0.24) ? smoothstep(1.20, 2.50, sPeak) : 0.0;
                float  farWB      = (isSkyB && addPeakB > 0.04 && sPeak > preHPeak * 1.15 + 0.03) ? smoothstep(0.04, 0.22, addPeakB) : 0.0;
                float  beaconWB   = max(nearWB, farWB);
                float3 bBloomBase = (nearWB >= farWB) ? s : (preH + fwdAdd * lerp(1.65, 3.20, nightBloomFogW));
                float  bPeak      = max(bBloomBase.r, max(bBloomBase.g, bBloomBase.b));
                float3 bBloomCol  = bBloomBase * ((bPeak > 6.0) ? ((6.0 + (bPeak - 6.0) * 0.25) * rcp(bPeak)) : 1.0);
                float3 nBloomCol  = s;
                if (fL > 0.03) {
                    float fCap = lerp(0.14, 0.28, nightBloomFogW);
                    nBloomCol = preH + fwdAdd * (fCap * rcp(1.0 + fL * 1.10));
                }
                s = lerp(nBloomCol, bBloomCol, beaconWB);
            }
        }
        // v1.3 W2b: Energy-conserving firefly-clamped box prefilter + distant emissive peak retention
        // (eliminates 15-30x Karis collapse when distant glowing blocks shrink below a 4x4 bloom tile).
        float lum = Luminance(s);
        if (!isEmTap && lum > 8.0) {
            float capL = 8.0 + (lum - 8.0) * rcp(1.0 + (lum - 8.0) * 0.25);
            s  *= capL * rcp(max(lum, 1e-4));
            lum = capL;
        }
        float  invL  = rcp(max(lum, 1e-4));
        float3 tBr   = s * (max(lum - 0.95 * threshScale, 0.0) * invL);
        float  wSoft = max(lum - 0.44 * threshScale, 0.0) * invL;
        float3 wBr   = s * (wSoft * 0.82 + distMist * (0.55 + 0.55 * smoothstep(0.02, 0.25, lum)));
        tightSum    += tBr;
        wideSum     += wBr;
        if (isEmTap && !isHandBloomPx) {
            anyEmTap   = true;
            emTightMax = max(emTightMax, min(tBr, float3(10.0, 10.0, 10.0)));
            emWideMax  = max(emWideMax,  min(wBr, float3(10.0, 10.0, 10.0)));
        }
    }
    float3 tightCol = tightSum * 0.25;
    float3 wideCol  = wideSum  * 0.25;
    if (anyEmTap) {
        float distantEmW = smoothstep(14.0, 48.0, tapDist) * 0.72;
        tightCol = max(tightCol, lerp(tightCol, emTightMax * 0.62, distantEmW));
        wideCol  = max(wideCol,  lerp(wideCol,  emWideMax  * 0.62, distantEmW));
    }
    g_OutColor5[px] = float4(tightCol * 0.41 + wideCol * 0.59, 1.0);
}

[numthreads(8, 8, 1)]
void CSBloomDownsample(uint3 tid : SV_DispatchThreadID) {
    uint2 px = tid.xy;
    if (px.x >= g_BloomEighthSize.x || px.y >= g_BloomEighthSize.y) {
        return;
    }
    float2 uv = (float2(px) + 0.5) * rcp(max(float2(g_BloomEighthSize), float2(1.0, 1.0)));
    float2 ht = rcp(max(float2(g_BloomQtrSize), float2(1.0, 1.0)));
    float3 c  = g_SrcColor5.SampleLevel(g_LinearClamp, uv, 0).rgb * 0.5;
    c        += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2(-1.0, -1.0) * ht, 0.001, 0.999), 0).rgb * 0.125;
    c        += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2( 1.0, -1.0) * ht, 0.001, 0.999), 0).rgb * 0.125;
    c        += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2(-1.0,  1.0) * ht, 0.001, 0.999), 0).rgb * 0.125;
    c        += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2( 1.0,  1.0) * ht, 0.001, 0.999), 0).rgb * 0.125;
    g_OutColor5[px] = float4(max(c, 0.0), 1.0);
}

[numthreads(8, 8, 1)]
void CSBloomUpsample(uint3 tid : SV_DispatchThreadID) {
    uint2 px = tid.xy;
    if (px.x >= g_BloomQtrSize.x || px.y >= g_BloomQtrSize.y) {
        return;
    }
    float2 uv = (float2(px) + 0.5) * rcp(max(float2(g_BloomQtrSize), float2(1.0, 1.0)));
    float2 ht = rcp(max(float2(g_BloomEighthSize), float2(1.0, 1.0)));
    float3 wideUp;
    if (g_BloomQuality >= 2u) {
        float3 s = 0.0;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2(-1.5,  0.0) * ht, 0.001, 0.999), 0).rgb;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2( 1.5,  0.0) * ht, 0.001, 0.999), 0).rgb;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2( 0.0, -1.5) * ht, 0.001, 0.999), 0).rgb;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2( 0.0,  1.5) * ht, 0.001, 0.999), 0).rgb;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2(-0.85, -0.85) * ht, 0.001, 0.999), 0).rgb * 2.0;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2( 0.85, -0.85) * ht, 0.001, 0.999), 0).rgb * 2.0;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2(-0.85,  0.85) * ht, 0.001, 0.999), 0).rgb * 2.0;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2( 0.85,  0.85) * ht, 0.001, 0.999), 0).rgb * 2.0;
        wideUp = s * (1.0 / 12.0);
    } else {
        float3 s = 0.0;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2(-0.85, -0.85) * ht, 0.001, 0.999), 0).rgb;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2( 0.85, -0.85) * ht, 0.001, 0.999), 0).rgb;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2(-0.85,  0.85) * ht, 0.001, 0.999), 0).rgb;
        s += g_SrcColor5.SampleLevel(g_LinearClamp, clamp(uv + float2( 0.85,  0.85) * ht, 0.001, 0.999), 0).rgb;
        wideUp = s * 0.25;
    }
    float3 tightQtr = g_BloomTex.SampleLevel(g_LinearClamp, uv, 0).rgb;
    g_OutColor5[px] = float4(max(lerp(tightQtr, wideUp, 0.62), 0.0), 1.0);
}

float3 AgxContrastApprox(float3 x) {
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           - 6.868    * x2 * x
           + 0.4298   * x2
           + 0.1191   * x
           - 0.00232;
}

float3 ToneMapKhronos(float3 color, float sc, float dSat) {
    float3 col = max(color, float3(0.0, 0.0, 0.0)) * 0.80;
    float peak = max(col.r, max(col.g, col.b));
    if (peak >= sc) {
        float d       = 1.0 - sc;
        float newPeak = 1.0 - (d * d) * rcp(peak + d - sc);
        col          *= newPeak * rcp(max(peak, 1e-5));
        float g       = 1.0 - rcp(dSat * (peak - newPeak) + 1.0);
        // v1.3 W2c: Keep fiery orange lava/fire rolling into golden-amber instead of pastel peach-white
        bool  warmEm  = (color.r > color.b * 4.0) && (color.r > color.g * 1.05);
        float3 hiRoll = warmEm ? float3(newPeak, newPeak * 0.68, newPeak * 0.10) : float3(newPeak, newPeak, newPeak);
        col           = lerp(col, hiRoll, warmEm ? (g * 0.72) : g);
    }
    return saturate(LinearToSrgb(saturate(col)));
}

float3 ToneMapAgXClassic(float3 color) {
    float3 col = max(color, float3(0.0, 0.0, 0.0)) * 0.78;
    const float3x3 agxMat = float3x3(
        0.84247906, 0.04232824, 0.04237565,
        0.07843360, 0.87846864, 0.07843360,
        0.07922375, 0.07916613, 0.87914297
    );
    const float3x3 agxInv = float3x3(
        1.19687900, -0.05289685, -0.05297163,
        -0.09802088, 1.15190313, -0.09804345,
        -0.09902974, -0.09896118, 1.15107367
    );
    col = mul(col, agxMat);
    col = clamp(log2(max(col, 1e-5)), -12.47393, 4.026069);
    col = (col + 12.47393) / 16.5;
    float3 x2 = col * col;
    float3 x4 = x2 * x2;
    col = + 15.5 * x4 * x2 - 40.14 * x4 * col + 31.96 * x4 - 6.868 * x2 * col + 0.4298 * x2 + 0.1191 * col - 0.00232;
    col = mul(col, agxInv);
    return saturate(col);
}

float3 ToneMapSelect(float3 color) {
    uint tmMode = uint(round(g_PostGradeD.z));
    float dSat  = clamp(g_PostGradeD.y, 0.0, 0.80);
    if (tmMode == 0u) {
        return ToneMapKhronos(color, 0.68, dSat);
    } else if (tmMode == 2u) {
        return ToneMapAgXClassic(color);
    }
    // Mode 1 (Default): Soft Filmic Reimagined with warm blackbody fire/lava protection
    float lHdr = Luminance(color);
    if (lHdr > 1.15) {
        float hiW = saturate((lHdr - 1.15) * 0.45) * dSat;
        bool isWarmFire = (color.r > color.b * 3.5) && (color.g > color.b * 1.4);
        float3 hiTgt = isWarmFire ? (float3(1.22, 0.82, 0.26) * lHdr) : lHdr.xxx;
        color = lerp(color, hiTgt, hiW * (isWarmFire ? 0.42 : 0.65));
    }
    float3 s = ToneMapKhronos(color, 0.62, dSat);
    float up = clamp(g_PostGradeC.z, 0.60, 1.50);
    if (abs(up - 1.0) > 1e-3) {
        float hiMask = smoothstep(0.50, 1.0, Luminance(s));
        s = lerp(s, pow(max(s, 1e-5), up), hiMask);
    }
    return saturate(s);
}

float InterleavedGradientNoise(float2 px) {
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

// Crisp 3x5 bitmap badge in top-right corner ("VRT 5.2 U/P/B/Q/D [F8]")
float3 ApplyVersionBadge(float3 col, float2 fragCoord) {
    int modeGlyph = 27502; // D
    if (g_DlssMode == 0u)      modeGlyph = 23407; // U
    else if (g_DlssMode == 1u) modeGlyph = 31716; // P
    else if (g_DlssMode == 2u) modeGlyph = 27566; // B
    else if (g_DlssMode == 3u) modeGlyph = 31609; // Q

    int glyphs[13] = {
        23402, // V
        27565, // R
        29842, // T
        0,     // space
        31183, // 5
        2,     // .
        29671, // 2
        0,     // space
        modeGlyph,
        0,     // space
        31188, // F
        31727, // 8
        0
    };

    const float scale = (g_OutSize.y >= 1800u) ? 3.0 : 2.0;
    const float padX  = 14.0;
    const float padY  = 14.0;
    const float textW = 47.0 * scale;
    const float textH = 5.0 * scale;

    float2 topRight = float2(float(g_OutSize.x) - padX - textW, float(g_OutSize.y) - padY - textH);
    float2 local    = fragCoord - topRight;

    if (local.x >= -6.0 && local.x <= textW + 6.0 && local.y >= -5.0 && local.y <= textH + 5.0) {
        col = lerp(col, float3(0.03, 0.04, 0.06), 0.62);
    }
    if (local.x >= 0.0 && local.x < textW && local.y >= 0.0 && local.y < textH) {
        bool yDown = (g_Flags & POST_FLAG_D3D12_Y_DOWN) != 0u;
        int gx   = int(floor(local.x / scale));
        int gy   = yDown ? int(floor(local.y / scale)) : (4 - int(floor(local.y / scale)));
        int ch   = gx / 4;
        int colX = gx - ch * 4;
        if (ch >= 0 && ch < 12 && colX < 3) {
            int bit = (4 - gy) * 3 + (2 - colX);
            if (((glyphs[ch] >> bit) & 1) != 0) {
                col = float3(0.95, 0.98, 1.0);
            }
        }
    }
    return col;
}

[numthreads(8, 8, 1)]
void CSFinalPost(uint3 tid : SV_DispatchThreadID) {
    uint2 px = tid.xy;
    if (px.x >= g_OutSize.x || px.y >= g_OutSize.y) {
        return;
    }

    float2 fragCoord = float2(px) + 0.5;
    float2 uv        = fragCoord / float2(g_OutSize);
    float2 texel     = rcp(max(float2(g_OutSize), float2(1.0, 1.0)));

    if (g_DebugView == 3u) {
        float2 mv  = g_Color4.SampleLevel(g_LinearClamp, uv, 0);
        float3 dbg = float3(saturate(abs(mv) * 50.0), 0.0);
        if ((g_Flags & POST_FLAG_VERSION_BADGE) != 0u) dbg = ApplyVersionBadge(dbg, fragCoord);
        g_OutColor5[px] = float4(dbg, 1.0);
        return;
    }
    if (g_DebugView == 4u) {
        float3 nrm = saturate(g_Color3.SampleLevel(g_LinearClamp, uv, 0).rgb * 0.5 + 0.5);
        if ((g_Flags & POST_FLAG_VERSION_BADGE) != 0u) nrm = ApplyVersionBadge(nrm, fragCoord);
        g_OutColor5[px] = float4(nrm, 1.0);
        return;
    }
    if (g_DebugView == 5u) {
        float3 alb = LinearToSrgb(saturate(g_Color1.SampleLevel(g_LinearClamp, uv, 0).rgb));
        if ((g_Flags & POST_FLAG_VERSION_BADGE) != 0u) alb = ApplyVersionBadge(alb, fragCoord);
        g_OutColor5[px] = float4(alb, 1.0);
        return;
    }
    if (g_DebugView == 6u) {
        float4 c2  = g_Color2.SampleLevel(g_LinearClamp, uv, 0);
        float3 dbg = (uv.y < 0.05) ? float3(c2.a, c2.a, c2.a) : LinearToSrgb(saturate(c2.rgb));
        if ((g_Flags & POST_FLAG_VERSION_BADGE) != 0u) dbg = ApplyVersionBadge(dbg, fragCoord);
        g_OutColor5[px] = float4(dbg, 1.0);
        return;
    }
    if (g_DebugView == 7u) {
        float3 sa = LinearToSrgb(saturate(g_DlssSpecAlbedo.SampleLevel(g_LinearClamp, uv, 0).rgb));
        if ((g_Flags & POST_FLAG_VERSION_BADGE) != 0u) sa = ApplyVersionBadge(sa, fragCoord);
        g_OutColor5[px] = float4(sa, 1.0);
        return;
    }

    float2 sampleUv = uv;
    if ((g_Flags & POST_FLAG_UNDERWATER_FX) != 0u && g_EyeMedium == 1u) {
        float distAmt = g_UnderwaterDistort * 0.00055;
        sampleUv.x   += sin(uv.y * 18.0 + g_CamUp.w * 2.4) * distAmt;
        sampleUv.y   += cos(uv.x * 15.0 - g_CamUp.w * 2.0) * distAmt;
        sampleUv      = clamp(sampleUv, 0.002, 0.998);
    } else if (g_PostOpticsB.x > 0.01 && g_DebugView == 0u && (g_Flags & POST_FLAG_BLOOM) != 0u && g_BloomQuality > 0u) {
        // Rising heat shimmer above hot orange/lava bloom & emissive sources (1.2 W3: quantized pixel-column shimmer in DitherTracer)
        float3 hotB   = max(g_BloomTex.SampleLevel(g_LinearClamp, uv, 0).rgb, 0.0);
        float  heatW  = smoothstep(0.35, 1.80, hotB.r - hotB.b * 0.85) * g_PostOpticsB.x;
        if (g_PostArtC.y > 0.005 && g_GbufSize.x > 1u && g_GbufSize.y > 1u) {
            bool  yDownH = (g_Flags & POST_FLAG_D3D12_Y_DOWN) != 0u;
            float dirDn  = yDownH ? 1.0 : -1.0;
            float lavaW  = 0.0;
            [unroll] for (uint hi = 1u; hi <= 2u; ++hi) {
                float2 pUv = clamp(uv + float2(0.0, dirDn * float(hi) * 0.022), 0.002, 0.998);
                float4 pc1 = g_Color1.Load(int3(UvToGbufPx(pUv), 0));
                uint   pem = uint(round(pc1.a * 255.0)) & MAT_EMISSIVE_TIER_MASK;
                if (pem >= 10u && pc1.r > pc1.b * 1.75 && pc1.r > 0.36) {
                    lavaW = max(lavaW, 1.10 - float(hi) * 0.32);
                }
            }
            heatW = max(heatW, lavaW * g_PostOpticsB.x * saturate(g_PostArtC.y));
        }
        if (heatW > 0.01) {
            float  tH    = g_CamUp.w * (3.6 * max(g_PostOpticsB.y, 0.1));
            float  hAmt  = heatW * 0.00045;
            float2 smOff = float2(sin(uv.y * 42.0 - tH) * hAmt, cos(uv.x * 34.0 - tH * 0.8) * (hAmt * 0.5));
            if (g_PostArtC.y > 0.005) {
                float  colId = floor(uv.x * 480.0);
                float  rowId = floor(uv.y * 180.0);
                float  tStep = floor(tH * 2.2);
                float  qWave = floor(sin(colId * 1.65 + rowId * 0.45 - tStep * 1.15) * 1.5 + 0.5);
                float2 pxOff = float2(qWave * texel.x * (2.2 * heatW * g_PostArtC.y), 0.0);
                smOff        = lerp(smOff, pxOff, saturate(g_PostArtC.y));
            }
            sampleUv = clamp(sampleUv + smOff, 0.002, 0.998);
        }
    }

    float3 hdr;
    bool isSelOutlinePx = false;
    if (g_DebugView == 1u) {
        hdr = max(g_Color0.SampleLevel(g_LinearClamp, sampleUv, 0).rgb, 0.0);
    } else {
        float handD   = ((g_Flags & POST_FLAG_HAS_HAND_DEPTH) != 0u) ? g_HandDepth.Load(int3(px, 0)) : 1.0;
        bool isHandPx = ((g_Flags & POST_FLAG_HAS_HAND_DEPTH) != 0u) && (handD > 1e-5 && handD < (1.0 - 1e-5));
        if ((g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u && !isHandPx) {
            int2   selMax   = int2(g_OutSize) - 1;
            int2   selI     = int2(px);
            float3 exactSel = max(g_SelOutlineSnap.Load(int3(selI, 0)).rgb, 0.0);
            bool   selC     = (exactSel.r > 120.0 && exactSel.g > 120.0 && exactSel.b > 120.0);
            if (!selC) {
                float3 sR = g_SelOutlineSnap.Load(int3(clamp(selI + int2(1, 0), 0, selMax), 0)).rgb;
                float3 sD = g_SelOutlineSnap.Load(int3(clamp(selI + int2(0, 1), 0, selMax), 0)).rgb;
                selC = (sR.r > 120.0 && sR.g > 120.0 && sR.b > 120.0) || (sD.r > 120.0 && sD.g > 120.0 && sD.b > 120.0);
            }
            isSelOutlinePx = selC;
        }
        hdr = isSelOutlinePx
            ? max(g_Color0.SampleLevel(g_LinearClamp, sampleUv, 0).rgb, 0.0)
            : max(g_SrcColor5.SampleLevel(g_LinearClamp, isHandPx ? uv : sampleUv, 0).rgb, 0.0);
        if (!isSelOutlinePx && !isHandPx && (g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u && max(hdr.r, max(hdr.g, hdr.b)) > 120.0) {
            hdr = max(g_Color0.SampleLevel(g_LinearClamp, sampleUv, 0).rgb, 0.0);
        }
        bool isFwdBannerOverWater = false;
        if ((g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u && !isHandPx) {
            float c7a = g_Color7.SampleLevel(g_PointClamp, sampleUv, 0).a;
            if (c7a > 0.10 && c7a < 0.85) {
                float3 vrtHdr = max(g_Color0.SampleLevel(g_LinearClamp, sampleUv, 0).rgb, 0.0);
                if (c7a < 0.37) {
                    // w89d: Preserve opaque forward banners/entities in front of DXR water while compressing additive rain streaks
                    float3 wDiff    = hdr - vrtHdr;
                    float  wMinDrop = min(wDiff.r, min(wDiff.g, wDiff.b));
                    float  wAbsDiff = abs(wDiff.r) + abs(wDiff.g) + abs(wDiff.b);
                    float  hChr     = max(hdr.r, max(hdr.g, hdr.b)) - min(hdr.r, min(hdr.g, hdr.b));
                    float  c3Wa     = (g_GbufSize.x > 1u && g_GbufSize.y > 1u) ? g_Color3.Load(int3(UvToGbufPx(sampleUv), 0)).a : 0.0;
                    bool   wActor   = (c3Wa > 0.60 && c3Wa < 0.88);
                    if (wActor || wMinDrop < -0.012 || (wAbsDiff > 0.035 && hChr > 0.045)) {
                        isFwdBannerOverWater = true;
                    } else {
                        float3 rainAdd = max(wDiff, 0.0);
                        float  rLum    = Luminance(rainAdd);
                        hdr = vrtHdr + rainAdd * ((rLum > 0.01) ? (0.24 * rcp(1.0 + rLum * 1.45)) : 0.0);
                    }
                } else {
                    hdr = vrtHdr;
                }
            }
        }
        // w80: Deterministic sun-elevation day/night factor (zero view/probe lag or flicker)
        float sunEl   = g_PostGradeD.w;
        float dayFwdW = smoothstep(-0.08, 0.25, sunEl);
        bool isFwdOverlayHand = isHandPx;
        bool isRailRelit      = false;
        bool isOpaqueFwdDrawn = false;
        float  beaconW        = 0.0;
        float3 savedBeaconAdd = float3(0.0, 0.0, 0.0);
        float3 savedBeaconCol = float3(0.0, 0.0, 0.0);
        if (!isFwdOverlayHand && !isSelOutlinePx && (g_Flags & POST_FLAG_HAS_FORWARD_HDR) != 0u) {
            float c7Chk = g_Color7.SampleLevel(g_PointClamp, sampleUv, 0).a;
            if (c7Chk <= 0.10 || isFwdBannerOverWater) {
                float3 preF    = max(g_Color0.SampleLevel(g_LinearClamp, sampleUv, 0).rgb, 0.0);
                float3 fwdDiff = abs(hdr - preF);
                float  diffSum = fwdDiff.r + fwdDiff.g + fwdDiff.b;
                int2   fwdGp   = (g_GbufSize.x > 1u && g_GbufSize.y > 1u) ? UvToGbufPx(sampleUv) : int2(0, 0);
                float4 c3Mask  = g_Color3.Load(int3(fwdGp, 0));
                uint   pfMask  = uint(round(g_Color1.Load(int3(fwdGp, 0)).a * 255.0));
                bool   isRailU = ((pfMask & MAT_FLAG_WATER_TRANSMISSIVE) == 0u) && (c3Mask.a > 0.15 && c3Mask.a < 0.40);
                if (isRailU && diffSum > 0.008) {
                    // w57/w80: Unified day/night/indoor/outdoor forward rail relighting scaled for 0.20x pre-exposure
                    float3 hdrOrig = hdr;
                    float2 outInv  = rcp(max(float2(g_OutSize), float2(1.0, 1.0)));
                    float3 pkRgb   = hdrOrig;
                    static const float2 kPeakOff[8] = {
                        float2(-10.0, 0.0), float2(10.0, 0.0), float2(0.0, -10.0), float2(0.0, 10.0),
                        float2(-22.0, -14.0), float2(22.0, -14.0), float2(-22.0, 14.0), float2(22.0, 14.0)
                    };
                    [unroll] for (uint pi = 0u; pi < 8u; ++pi) {
                        float2 puv  = clamp(sampleUv + kPeakOff[pi] * outInv, 0.002, 0.998);
                        float  pC3a = g_Color3.SampleLevel(g_PointClamp, puv, 0).a;
                        if (pC3a > 0.15 && pC3a < 0.40) {
                            float3 pHdr = max(g_SrcColor5.SampleLevel(g_PointClamp, puv, 0).rgb, 0.0);
                            float3 pPre = max(g_Color0.SampleLevel(g_LinearClamp, puv, 0).rgb, 0.0);
                            float3 pDif = abs(pHdr - pPre);
                            if ((pDif.r + pDif.g + pDif.b) > 0.008) {
                                pkRgb = max(pkRgb, pHdr);
                            }
                        }
                    }
                    float3 irrAcc = float3(0.0, 0.0, 0.0);
                    static const float2 kIrrOff[5] = {
                        float2(0.0, 0.0), float2(-9.0, 0.0), float2(9.0, 0.0), float2(0.0, -9.0), float2(0.0, 9.0)
                    };
                    [unroll] for (uint ri = 0u; ri < 5u; ++ri) {
                        float2 ruv = clamp(sampleUv + kIrrOff[ri] * outInv, 0.002, 0.998);
                        float3 rc0 = max(g_Color0.SampleLevel(g_LinearClamp, ruv, 0).rgb, 0.0);
                        float3 rc1 = clamp(g_Color1.SampleLevel(g_LinearClamp, ruv, 0).rgb, 0.07, 0.99);
                        irrAcc    += min(rc0 * rcp(rc1), float3(3.0, 3.0, 3.0));
                    }
                    float3 irrLoc   = irrAcc * 0.20;
                    float  pkLum    = max(Luminance(pkRgb), 0.04);
                    float3 pkNorm   = max(pkRgb, float3(pkLum, pkLum, pkLum) * 0.35);
                    float3 refLight = lerp(float3(pkLum, pkLum, pkLum), pkNorm, 0.62);
                    float3 railAlb  = clamp((hdrOrig * rcp(max(refLight, float3(0.03, 0.03, 0.03)))) * 0.50, 0.02, 0.76);
                    hdr = railAlb * irrLoc;
                    if (hdrOrig.r > hdrOrig.g * 2.4 && hdrOrig.r > hdrOrig.b * 2.4 && Luminance(hdrOrig) > 0.04) {
                        hdr += float3(0.55, 0.04, 0.025);
                    }
                    isRailRelit = true;
                } else if (!isRailU) {
                    float3 fwdSigned = hdr - preF;
                    // w83: R11G11B10_FLOAT Blue has 5 mantissa bits (1/32 = 0.03125/bin); prevent bright blue sky from false-triggering forward overlay
                    float3 qEps      = max(preF, 0.0) * float3(0.016, 0.016, 0.035) + 0.004;
                    float3 fwdExcess = max(abs(fwdSigned) - qEps, 0.0);
                    float  excessMag = fwdExcess.r + fwdExcess.g + fwdExcess.b;
                    float3 fwdAdd    = max(fwdSigned, 0.0);
                    float  fLum      = Luminance(fwdAdd);
                    bool   isSkyDepth = (g_GbufSize.x > 1u && g_GbufSize.y > 1u)
                        ? IsFarSkyDepth(g_Depth0.Load(int3(fwdGp, 0)))
                        : false;
                    if ((g_Flags & POST_FLAG_HAS_HAND_DEPTH) == 0u && sampleUv.y > 0.32 && (diffSum * rcp(preF.r + preF.g + preF.b + 0.04)) > 0.28) {
                        // Note: Only fallback-classify bottom-right hand if handDepth unavailable AND not F1 soft particle
                        bool isPortalSkip = (fwdAdd.r > fwdAdd.g * 1.35 && fwdAdd.b > fwdAdd.g * 1.35);
                        if (!isPortalSkip && sampleUv.x > 0.45 && fLum > 0.08) { isFwdOverlayHand = true; }
                    }
                    if (!isFwdOverlayHand && excessMag <= 0.002 && isSkyDepth) {
                        // w83: Sky pixels with no forward beam/particle read full 16-bit float preF (never 5-bit Blue R11G11B10_FLOAT)
                        hdr = preF;
                    }
                    if (!isFwdOverlayHand && excessMag > 0.002) {
                        bool  isPortalFwd = (fwdAdd.r > fwdAdd.g * 1.35 && fwdAdd.b > fwdAdd.g * 1.35 && fLum > 0.005);
                        bool  isActorFwd  = (c3Mask.a > 0.60 && c3Mask.a < 0.88) || isFwdBannerOverWater;
                        float preLum      = Luminance(preF);
                        float hdrLum      = Luminance(hdr);
                        float prePeak     = max(preF.r, max(preF.g, preF.b));
                        float hdrPeak     = max(hdr.r, max(hdr.g, hdr.b));
                        float addPeak     = max(fwdAdd.r, max(fwdAdd.g, fwdAdd.b));
                        float excessPeak  = max(fwdExcess.r, max(fwdExcess.g, fwdExcess.b));
                        float minChanDrop = min(fwdSigned.r, min(fwdSigned.g, fwdSigned.b));
                        float hdrChroma   = max(hdr.r, max(hdr.g, hdr.b)) - min(hdr.r, min(hdr.g, hdr.b));
                        float nearBeaconW = (!isActorFwd && !isPortalFwd && excessPeak > 0.24 && hdrPeak > prePeak + 0.24)
                            ? smoothstep(1.20, 2.50, hdrPeak)
                            : 0.0;
                        // A4/B6.3: Distant BeaconBeam HDR core over opaqueDepth==1.0 (sky/LOD) — catches full-height narrow
                        // vertical sub-pixel beams against dark night sky & clouds while rejecting wide horizontal clouds!
                        float farBeaconW = 0.0;
                        if (isSkyDepth && !isActorFwd && !isPortalFwd && addPeak > 0.025 && hdrPeak > prePeak * 1.12 + 0.020) {
                            if (addPeak > 0.12 && hdrPeak > prePeak * 1.35 + 0.10) {
                                farBeaconW = smoothstep(0.12, 0.42, addPeak);
                            } else {
                                // Upper-altitude narrow vertical beam check (rejects wide clouds, preserves full-height distant beams!)
                                int2 szMaxB = int2(g_OutSize) - 1;
                                int  hOffB  = max(int(g_OutSize.x / 100u), 16);
                                int  vOffB  = max(int(g_OutSize.y / 120u), 10);
                                float2 invSB = rcp(max(float2(g_OutSize), float2(1.0, 1.0)));
                                int2 lPxB = clamp(int2(px) + int2(-hOffB, 0), int2(0, 0), szMaxB);
                                int2 rPxB = clamp(int2(px) + int2( hOffB, 0), int2(0, 0), szMaxB);
                                int2 uPxB = clamp(int2(px) + int2(0, -vOffB), int2(0, 0), szMaxB);
                                int2 dPxB = clamp(int2(px) + int2(0,  vOffB), int2(0, 0), szMaxB);
                                float3 lAddB = max(g_SrcColor5.Load(int3(lPxB, 0)).rgb - g_Color0.SampleLevel(g_LinearClamp, (float2(lPxB) + 0.5) * invSB, 0).rgb, 0.0);
                                float3 rAddB = max(g_SrcColor5.Load(int3(rPxB, 0)).rgb - g_Color0.SampleLevel(g_LinearClamp, (float2(rPxB) + 0.5) * invSB, 0).rgb, 0.0);
                                float3 uAddB = max(g_SrcColor5.Load(int3(uPxB, 0)).rgb - g_Color0.SampleLevel(g_LinearClamp, (float2(uPxB) + 0.5) * invSB, 0).rgb, 0.0);
                                float3 dAddB = max(g_SrcColor5.Load(int3(dPxB, 0)).rgb - g_Color0.SampleLevel(g_LinearClamp, (float2(dPxB) + 0.5) * invSB, 0).rgb, 0.0);
                                float  lPkB  = max(lAddB.r, max(lAddB.g, lAddB.b));
                                float  rPkB  = max(rAddB.r, max(rAddB.g, rAddB.b));
                                float  uPkB  = max(uAddB.r, max(uAddB.g, uAddB.b));
                                float  dPkB  = max(dAddB.r, max(dAddB.g, dAddB.b));
                                if (min(lPkB, rPkB) < addPeak * 0.35 && max(uPkB, dPkB) > addPeak * 0.25) {
                                    farBeaconW = smoothstep(0.025, 0.14, addPeak);
                                }
                            }
                        }
                        beaconW = max(nearBeaconW, farBeaconW);
                        if (isPortalFwd) {
                            // w89: Multi-layer parallax dimensional Nether portal vortex (16x16 quantized in DitherTracer, smooth in VibrantPT)
                            float  pDep   = (g_GbufSize.x > 1u && g_GbufSize.y > 1u) ? g_Depth0.Load(int3(fwdGp, 0)) : 0.5;
                            float3 pRel   = ReconstructRelPos(sampleUv, pDep);
                            float3 pDir   = (dot(pRel, pRel) > 1e-6) ? normalize(pRel) : float3(0.0, 0.0, 1.0);
                            float3 pW     = g_CamPos.xyz + pRel;
                            float  pTime  = g_CamUp.w * 1.15;
                            bool   pSnap  = ((g_Flags & POST_FLAG_TEXEL_SNAP) != 0u);
                            float3 vortex = float3(0.0, 0.0, 0.0);
                            [unroll] for (uint li = 0u; li < 4u; ++li) {
                                float  depthL = 0.25 + float(li) * 0.38;
                                float3 qP     = pW + pDir * depthL;
                                if (pSnap) qP = floor(qP * 16.0) * (1.0 / 16.0);
                                float  ang    = pTime * (0.75 + 0.35 * float(li)) + float(li) * 1.7;
                                float  s1     = sin(qP.x * 4.2 + qP.z * 4.2 + ang) * cos(qP.y * 4.5 - ang * 0.8);
                                float  s2     = sin((qP.x - qP.z) * 7.5 - qP.y * 5.2 + ang * 1.3);
                                float  eddy   = smoothstep(0.05, 0.92, 0.5 + 0.32 * s1 + 0.28 * s2);
                                float  layerW = rcp(1.0 + float(li) * 0.55);
                                float3 lCol   = lerp(float3(0.28, 0.02, 0.62), float3(1.15, 0.28, 1.65), eddy);
                                vortex       += lCol * (eddy * layerW * 0.52);
                            }
                            float3 basePortal = fwdAdd * (2.60 * rcp(1.0 + fLum * 0.85));
                            hdr = preF * 0.32 + basePortal + vortex * saturate(0.45 + fLum * 1.8);
                        } else if (isSkyDepth && !isActorFwd && beaconW <= 0.001 && hdrLum <= preLum + 0.015) {
                            // v1.3 W3b: Never let Mojang dark forward End/Overworld skyboxes overwrite VibrantPT sky (aurora/nebula/stars)
                            hdr = preF;
                        } else if (!isSkyDepth && !isActorFwd && beaconW <= 0.001 && hdrLum > preLum * 0.45 && ((max(preLum, prePeak * 0.72) > 2.0 && hdrLum < preLum) || (prePeak > 2.8 && hdrPeak < prePeak * 0.88))) {
                            // w89e: Preserve glowing VibrantPT cores under faint 0.20x veils without letting lanterns punch through solid opaque banners
                            hdr = preF;
                        } else {
                            // w89e: Solid opaque forward cloth/entities (banners, signs) use scene-uniform ceiling (zero per-pixel preLum watermark bleed!)
                            float darkOverlayW = isSkyDepth ? 0.0 : smoothstep(0.0005, 0.004, preLum - hdrLum);
                            float dropW        = isSkyDepth ? 0.0 : smoothstep(0.0005, 0.004, -minChanDrop);
                            float chromaW      = smoothstep(0.006, 0.022, hdrChroma);
                            float opaqueDarkW   = (preLum < 0.18)
                                ? smoothstep(preLum * 1.15 + 0.004, preLum * 1.35 + 0.016, hdrLum)
                                : 0.0;
                            float opaqueBrightW = (!isSkyDepth)
                                ? smoothstep(0.035, 0.095, hdrLum - preLum)
                                : 0.0;
                            float opaqueFwdW    = isActorFwd ? 1.0 : saturate(max(max(darkOverlayW, dropW), max(chromaW, max(opaqueDarkW, opaqueBrightW))));
                            if (opaqueFwdW > 0.50) { isOpaqueFwdDrawn = true; }

                            float  fwdDayCal  = lerp(1.55, 0.80, dayFwdW);
                            float  roomCeil   = isSkyDepth
                                ? 4.00
                                : lerp(max(preLum * 2.6 + 0.16, 0.30), 2.50, smoothstep(0.35, 0.95, preLum));
                            float  opaqueCeil = isSkyDepth ? 4.00 : lerp(0.95, 2.20, dayFwdW);
                            float3 opaqueCol  = hdr * fwdDayCal;
                            float  fOutLum    = Luminance(opaqueCol);
                            if (fOutLum > opaqueCeil) {
                                opaqueCol *= (opaqueCeil + (fOutLum - opaqueCeil) * 0.20) * rcp(max(fOutLum, 1e-4));
                            }

                            float3 smokeCol = opaqueCol;
                            if (opaqueFwdW < 0.999 && fLum > 0.001) {
                                float3 smokeAdd  = fwdAdd * fwdDayCal;
                                float  smokeLum  = Luminance(smokeAdd);
                                float  outerTrim = smoothstep(0.015, 0.050, smokeLum);
                                float3 fwdScaled = smokeAdd * (outerTrim * rcp(1.0 + smokeLum * lerp(0.85, 1.45, dayFwdW)));
                                if (g_DebugView == 0u && (g_Flags & FINAL_POST_FLAG_BAYER_CRUSH) != 0u && fLum < 0.18 && beaconW <= 0.25) {
                                    float  pStep  = max(floor(float(g_OutSize.y) * (1.0 / 480.0) + 0.5), 2.0);
                                    uint2  cellPx = uint2(floor(float2(px) / pStep));
                                    float2 snapUv = clamp((float2(cellPx) + 0.5) * pStep * rcp(max(float2(g_OutSize), float2(1.0, 1.0))), 0.001, 0.999);
                                    float3 sSrc   = max(g_SrcColor5.SampleLevel(g_PointClamp, snapUv, 0).rgb, 0.0);
                                    float3 sPre   = max(g_Color0.SampleLevel(g_PointClamp, snapUv, 0).rgb, 0.0);
                                    float3 sAdd   = max(sSrc - sPre, 0.0) * fwdDayCal;
                                    float  sRawL  = Luminance(sAdd);
                                    float  sDarkW = smoothstep(0.015, 0.10, sRawL);
                                    if (sDarkW > 0.001) {
                                        float  sLum   = sRawL * smoothstep(0.015, 0.050, sRawL);
                                        uint   bIdx   = ((cellPx.x & 3u) + (cellPx.y & 3u) * 4u) & 15u;
                                        static const float kB16[16] = {
                                             0.0/16.0,  8.0/16.0,  2.0/16.0, 10.0/16.0,
                                            12.0/16.0,  4.0/16.0, 14.0/16.0,  6.0/16.0,
                                             3.0/16.0, 11.0/16.0,  1.0/16.0,  9.0/16.0,
                                            15.0/16.0,  7.0/16.0, 13.0/16.0,  5.0/16.0
                                        };
                                        float bThr = kB16[bIdx];
                                        float qLum = floor(sLum * 8.0 + bThr) * 0.125;
                                        float3 qFwd = (sRawL > 1e-4) ? (sAdd * (qLum * rcp(sRawL)) * rcp(1.0 + qLum * lerp(0.85, 1.45, dayFwdW))) : float3(0.0, 0.0, 0.0);
                                        fwdScaled  = lerp(fwdScaled, qFwd, sDarkW);
                                    }
                                }
                                smokeCol = preF + fwdScaled;
                                float smkOutLum = Luminance(smokeCol);
                                if (smkOutLum > roomCeil) {
                                    smokeCol *= (roomCeil + (smkOutLum - roomCeil) * 0.20) * rcp(max(smkOutLum, 1e-4));
                                }
                            }
                            float3 normalFwdCol  = lerp(smokeCol, opaqueCol, opaqueFwdW);
                            float3 nearBeaconCol = hdr * ((hdrPeak > 5.5) ? ((5.5 + (hdrPeak - 5.5) * 0.25) * rcp(hdrPeak)) : 1.0);
                            // Preserve luminous cyan-white HDR core on distant night beacons (never dim to dark navy-blue!)
                            float3 farBoostAdd   = fwdAdd * lerp(6.50, 1.85, dayFwdW);
                            float  farAddL       = Luminance(farBoostAdd);
                            if (farBeaconW > 0.05 && dayFwdW < 0.35 && farAddL > 1e-4 && farAddL < 0.85) {
                                farBoostAdd *= (0.85 * rcp(farAddL));
                            }
                            float3 farRawCol     = preF + farBoostAdd;
                            float  farPeak       = max(farRawCol.r, max(farRawCol.g, farRawCol.b));
                            float3 farBeaconCol  = farRawCol * ((farPeak > 5.5) ? ((5.5 + (farPeak - 5.5) * 0.25) * rcp(farPeak)) : 1.0);
                            // Additive/max HDR lift preserves full-height solid bright beacon cores over night sky & bright white clouds!
                            float3 beaconCore    = lerp(farBeaconCol, nearBeaconCol, nearBeaconW);
                            float3 beaconCol     = max(preF + max(beaconCore - preF, 0.0), max(beaconCore, preF));
                            savedBeaconCol       = beaconCol;
                            savedBeaconAdd       = max(beaconCol - preF, 0.0);
                            hdr = lerp(normalFwdCol, beaconCol, beaconW);
                        }
                    }
                }
            }
        }
        if (isFwdOverlayHand) {
            // w80: Deterministic sun-elevation hand scaling against 0.90 (0.20x) neutral exposure (zero flicker/lag).
            float handCal = lerp(2.10, 0.95, dayFwdW);
            hdr *= handCal;
            float hLum = Luminance(hdr);
            if (hLum > 1.20) {
                float roll = (1.20 + (hLum - 1.20) * 0.25) * rcp(hLum);
                hdr *= roll;
            }
        } else if (!isRailRelit && !isOpaqueFwdDrawn && (beaconW <= 0.25) && g_DebugView != 2u) {
            bool doDetailPost = true;
            if (g_GbufSize.x > 1u && g_GbufSize.y > 1u) {
                int2   gpChk = UvToGbufPx(sampleUv);
                float  dChk  = g_Depth0.Load(int3(gpChk, 0));
                float4 c1Chk = g_Color1.Load(int3(gpChk, 0));
                float4 c3Chk = g_Color3.Load(int3(gpChk, 0));
                uint   pfChk = uint(round(c1Chk.a * 255.0));
                const uint kSkipD = MAT_EMISSIVE_TIER_MASK | MAT_FLAG_SKY_UNLIT | MAT_FLAG_FIRST_PERSON_HAND |
                                    MAT_FLAG_FOLIAGE_CUTOUT | MAT_FLAG_WATER_TRANSMISSIVE;
                doDetailPost = !IsFarSkyDepth(dChk) && ((pfChk & kSkipD) == 0u) && (c3Chk.a <= 0.5) &&
                               (g_Color7.SampleLevel(g_PointClamp, sampleUv, 0).a <= 0.1);
            }
            if (doDetailPost) {
                hdr = ApplyTexelSnapAndNormalRelief(sampleUv, hdr);
                // WO-020: Stage D Bayer lighting crush
                if (g_DebugView == 0u && (g_Flags & FINAL_POST_FLAG_BAYER_CRUSH) != 0u) {
                    hdr = ApplyStageDBayerCrush(sampleUv, hdr);
                }
            }
        }

        // BedrockLOD Post-DLSS Native-Resolution Compositing (zero DLSS-RR marbling)
        // + Silhouette Fringe Decontamination + Shared Physical Atmosphere + Volumetric LOD Godrays
        if ((g_Flags & POST_FLAG_HAS_BEDROCK_LOD) != 0u && g_DebugView == 0u && !isFwdOverlayHand && !isSelOutlinePx) {
            const bool hasNatGbD = ((g_Flags & POST_FLAG_HAS_NATIVE_GBUF) != 0u);
            float rawNatD = hasNatGbD
                ? g_NativeDepth.Load(int3(px, 0))
                : g_Depth0.SampleLevel(g_PointClamp, sampleUv, 0);
            bool  natSky  = IsFarSkyDepth(rawNatD);
            float transD  = g_Depth0.SampleLevel(g_PointClamp, sampleUv, 0);
            bool  transSky = IsFarSkyDepth(transD);
            float lodDist = g_LodDepth.Load(int3(px, 0));

            // 1. Silhouette Fringe Decontamination (runs BEFORE bloom & PostAA):
            //    On foreground native pixels adjacent to sky-over-LOD pixels, DLSS-RR mixes bright sky radiance
            //    into the 1-2px silhouette edge. Un-premultiply that bright sky halo and re-composite against
            //    the neighboring fogged LOD radiance, clamped strictly to the foreground-to-LOD neighborhood hull!
            if ((g_Flags & POST_FLAG_LOD_EDGE_DECONTAM) != 0u && !natSky && !transSky) {
                int2 szMaxE = int2(g_OutSize) - 1;
                static const int2 kNb4[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
                float3 nbLodCol = float3(0.0, 0.0, 0.0);
                float  nbLodW   = 0.0;
                float3 skyRefC  = float3(0.0, 0.0, 0.0);
                float3 fgMin    = float3(1e9, 1e9, 1e9);
                float3 fgMax    = float3(0.0, 0.0, 0.0);
                uint   fgCnt    = 0u;
                [unroll] for (uint ei = 0u; ei < 4u; ++ei) {
                    int2 np = clamp(int2(px) + kNb4[ei], int2(0, 0), szMaxE);
                    float nD = hasNatGbD ? g_NativeDepth.Load(int3(np, 0)) : g_Depth0.Load(int3(UvToGbufPx((float2(np) + 0.5) * texel), 0));
                    bool nSky = IsFarSkyDepth(nD);
                    if (nSky) {
                        float nLd = g_LodDepth.Load(int3(np, 0));
                        if (nLd > 1.0) {
                            float3 nLc = max(g_LodColor.Load(int3(np, 0)).rgb, 0.0);
                            float  nfT = clamp(1.0 - exp(-max(nLd - max(g_LodFogColor.a, 16.0), 0.0) * max(g_LodParams.w, 0.0)), 0.0, 0.90);
                            nLc = lerp(nLc, (g_LodFogColor.a > 0.5) ? g_LodFogColor.rgb : nLc, nfT);
                            nbLodCol += nLc;
                            skyRefC  += max(g_SrcColor5.Load(int3(np, 0)).rgb, 0.0);
                            nbLodW   += 1.0;
                        }
                    } else {
                        float3 fc = max(g_SrcColor5.Load(int3(np, 0)).rgb, 0.0);
                        fgMin = min(fgMin, fc);
                        fgMax = max(fgMax, fc);
                        ++fgCnt;
                    }
                }
                if (nbLodW > 0.5 && fgCnt > 0u) {
                    float invW  = rcp(nbLodW);
                    nbLodCol   *= invW;
                    skyRefC    *= invW;
                    float skyL  = Luminance(skyRefC);
                    float lodL  = Luminance(nbLodCol);
                    float hdrL  = Luminance(hdr);
                    float fgMaxL = Luminance(fgMax);
                    // Only decontaminate when sky is genuinely brighter than both foreground interior & LOD behind
                    if (skyL > max(fgMaxL, lodL) + 0.04 && hdrL > fgMaxL + 0.02) {
                        float bleed = saturate((hdrL - fgMaxL) * rcp(max(skyL - fgMaxL, 0.08)));
                        float3 unpremul = max(hdr - skyRefC * (bleed * 0.85), 0.0) * rcp(max(1.0 - bleed * 0.85, 0.15));
                        float3 recomp   = lerp(unpremul, nbLodCol, bleed * 0.65);
                        float3 hullLo   = min(fgMin, nbLodCol);
                        float3 hullHi   = max(fgMax, nbLodCol);
                        hdr = lerp(hdr, clamp(recomp, hullLo, hullHi), saturate(bleed * 1.15));
                    }
                }
            }

            if (lodDist > 1.0) {
                float fadeStart = max(g_LodParams.x, 24.0);
                float fadeEnd   = max(g_LodParams.y, fadeStart + 8.0);
                float maxDist   = max(g_LodParams.z, fadeEnd + 64.0);
                float natDist   = natSky ? 1e6 : length(ReconstructRelPos(sampleUv, rawNatD));
                // Check translucent depth so water/glass in front of LODs wins
                if (!transSky) {
                    natDist = min(natDist, length(ReconstructRelPos(sampleUv, transD)));
                    natSky  = false;
                }

                // Check g_Color7 (written by CSTranslucent/CSGlassComposite) so stained glass, copper grates & portals
                // are NEVER overwritten by opaque BedrockLOD terrain!
                float4 c7Lod        = g_Color7.SampleLevel(g_PointClamp, sampleUv, 0);
                bool   isGlassOverL = (c7Lod.a > 0.44 && c7Lod.a <= 0.88);
                bool   isBlockLodC7 = (c7Lod.a > 0.37 && c7Lod.a <= 0.44) || (c7Lod.a > 0.88); // Copper grate or Nether portal

                float lodWeight = 0.0;
                if (isBlockLodC7) {
                    lodWeight = 0.0;
                } else if (natSky) {
                    // Distant-Horizons-style crisp opaque sky replacement beyond tight near-clip (ZERO translucent wall!)
                    float nearClip = max(16.0, fadeStart * 0.35);
                    lodWeight = smoothstep(nearClip, nearClip + 8.0, lodDist);
                } else if (natDist >= fadeStart && lodDist >= natDist - 4.0) {
                    // Strict depth-ordered IGN dissolve on outer perimeter: NEVER let a closer/taller LOD hill slice
                    // over excavated native terrain or Realms builds (eliminates X-ray double exposure!)
                    float ign   = frac(52.9829189 * frac(dot(float2(px), float2(0.06711056, 0.00583715))));
                    float bandT = saturate((natDist - fadeStart) * rcp(max(fadeEnd - fadeStart, 1.0)));
                    float depthGap = lodDist - natDist;
                    float effT  = (depthGap > 18.0) ? smoothstep(0.76, 1.0, bandT) : bandT;
                    lodWeight   = smoothstep(ign - 0.07, ign + 0.07, effT);
                }

                if (lodWeight > 0.001) {
                    float3 lodHdr   = max(g_LodColor.Load(int3(px, 0)).rgb, 0.0);
                    float  fogStart = max(g_LodFogColor.a, 16.0);
                    float  horT     = smoothstep(maxDist * 0.76, maxDist, lodDist);
                    // Strictly cloudless atmospheric fog color (NEVER blend hdr clouds into LOD terrain!)
                    float3 fogCol   = (g_LodFogColor.a > 0.5) ? max(g_LodFogColor.rgb, 0.0) : float3(0.0, 0.0, 0.0);
                    float  farZ     = (g_DepthInverted != 0u) ? 0.001 : 0.999;
                    float3 rayDirP  = normalize(ReconstructRelPos(sampleUv, farZ));
                    float3 lodWorld = g_CamPos.xyz + rayDirP * lodDist;
                    uint   dimIdP   = uint(round(max(g_PostArtC.w, 0.0)));

                    // Shared Physical Atmosphere (Rayleigh + Mie g=0.72 + Alpenglow + Analytical Valley Mist)
                    if (dimIdP == 0u && ((g_Flags & (POST_FLAG_PHYSICAL_ATMO | POST_FLAG_VALLEY_MIST | POST_FLAG_ALPENGLOW)) != 0u)) {
                        lodHdr = EvaluatePhysicalAtmosphere(
                            lodHdr, g_CamPos.xyz, lodWorld, lodDist,
                            fogCol, fogStart, max(g_LodParams.w, 0.0),
                            normalize(g_SunDirAndRain.xyz), g_PostGradeD.w, g_SunRadAndMist.rgb, g_SkyZenithAndHum.rgb,
                            saturate(g_SunDirAndRain.w), g_SkyZenithAndHum.w, g_SunRadAndMist.w, 1.0,
                            (g_Flags & POST_FLAG_PHYSICAL_ATMO) != 0u,
                            (g_Flags & POST_FLAG_VALLEY_MIST) != 0u,
                            (g_Flags & POST_FLAG_ALPENGLOW) != 0u
                        );
                        lodHdr = lerp(lodHdr, fogCol, horT);
                    } else {
                        float fogT = clamp(1.0 - exp(-max(lodDist - fogStart, 0.0) * max(g_LodParams.w, 0.0)), 0.0, 0.90);
                        lodHdr = lerp(lodHdr, fogCol, saturate(max(fogT, horT)));
                    }

                    // 5-Step Volumetric Sun Shafts (Godrays) Over Distant LODs using BedrockLOD's Heightfield Clipmap
                    if (dimIdP == 0u && (g_Flags & POST_FLAG_LOD_GODRAYS) != 0u && g_LodClipParams.w > 0.5) {
                        float3 sDirG = normalize(g_SunDirAndRain.xyz);
                        float  sElG  = g_PostGradeD.w;
                        float  cosSG = dot(rayDirP, sDirG);
                        float  rainG = saturate(g_SunDirAndRain.w);
                        if (sElG > 0.01 && cosSG > 0.15 && rainG < 0.85 && sDirG.y > 0.03) {
                            float  marchEnd = min(lodDist, 1400.0);
                            float  marchBeg = min(fadeStart * 0.85, marchEnd * 0.25);
                            if (marchEnd > marchBeg + 24.0) {
                                float xiG   = InterleavedGradientNoise(fragCoord + float2(17.0, 31.0));
                                float clipSz = max(g_LodClipParams.z, 256.0);
                                float2 sunStepXZ = sDirG.xz * rcp(max(length(sDirG.xz), 1e-3));
                                float sunSlope   = sDirG.y * rcp(max(length(sDirG.xz), 1e-3));
                                float shaftAcc   = 0.0;
                                [unroll] for (uint gi = 0u; gi < 5u; ++gi) {
                                    float u = (float(gi) + 0.15 + 0.70 * xiG) * 0.20;
                                    float t = lerp(marchBeg, marchEnd, u * u * 0.60 + u * 0.40);
                                    float3 pW = g_CamPos.xyz + rayDirP * t;
                                    float lit = 1.0;
                                    // 2 shadow-height taps toward sun along heightfield clipmap
                                    [unroll] for (uint si = 0u; si < 2u; ++si) {
                                        float sd = (si == 0u) ? 72.0 : 190.0;
                                        float2 suv = (pW.xz + sunStepXZ * sd - g_LodClipParams.xy) / clipSz;
                                        if (suv.x > 0.01 && suv.x < 0.99 && suv.y > 0.01 && suv.y < 0.99) {
                                            float mh = g_LodHeightClip.SampleLevel(g_LinearClamp, suv, 0) * 1023.0 - 64.0;
                                            if (mh > pW.y + sd * sunSlope + 2.0) lit = 0.0;
                                        }
                                    }
                                    float hWeight = 0.35 + 0.65 * exp(-max(pW.y - 64.0, 0.0) * 0.018);
                                    shaftAcc += lit * hWeight * exp(-t * 0.0012);
                                }
                                float mieG   = EvalHenyeyGreensteinMie(cosSG, 0.72);
                                float lowSun = smoothstep(0.01, 0.10, sElG) * (1.0 - 0.55 * smoothstep(0.32, 0.75, sElG));
                                float3 godCol = g_SunRadAndMist.rgb * lerp(float3(1.00, 0.94, 0.82), float3(1.25, 0.76, 0.42), 1.0 - smoothstep(0.04, 0.28, sElG));
                                float  godAmt = (shaftAcc * 0.20) * saturate(mieG * 0.65) * lowSun * (1.0 - 0.75 * rainG) * 0.22;
                                lodHdr += min(godCol * godAmt, float3(0.45, 0.36, 0.28));
                            }
                        }
                    }

                    // True 3D Cloud-vs-LOD Depth Occlusion:
                    // Composite procedural clouds in front of an LOD pixel ONLY when t_cloud < lodDist!
                    // Mountains & tall towers closer than the cloud deck cleanly occlude clouds behind them.
                    if (dimIdP == 0u && natSky) {
                        float cloudAltY = clamp(g_LodShadowParams.z, 140.0, 250.0);
                        float cloudTopY = cloudAltY + 27.0;
                        float tCloud    = -1.0;
                        if (g_CamPos.y < cloudAltY && rayDirP.y > 0.002) {
                            tCloud = (cloudAltY - g_CamPos.y) * rcp(rayDirP.y);
                        } else if (g_CamPos.y > cloudTopY && rayDirP.y < -0.002) {
                            tCloud = (cloudTopY - g_CamPos.y) * rcp(rayDirP.y);
                        } else if (g_CamPos.y >= cloudAltY && g_CamPos.y <= cloudTopY) {
                            tCloud = 8.0;
                        }
                        if (tCloud > 0.0 && tCloud < lodDist && lodWorld.y < cloudAltY - 2.0) {
                            float4 skyTap = g_Color0.Load(int3(px, 0));
                            float  cloudA = (skyTap.a <= 0.52) ? saturate(skyTap.a * 2.0) : 0.0;
                            if (cloudA > 0.005) {
                                float depthFadeC = smoothstep(tCloud + 8.0, tCloud + 64.0, lodDist);
                                lodHdr = lerp(lodHdr, max(skyTap.rgb, 0.0), cloudA * depthFadeC);
                            }
                        }
                    }

                    if (natSky && isGlassOverL) {
                        // Composite fogged distant LOD cleanly *behind* stained/clear glass using the exact
                        // Beer-Lambert transmittance RGB packed into c7Lod.rgb by CSGlassComposite!
                        float3 glassTrans        = saturate(c7Lod.rgb);
                        float3 glassReflAndFrame = max(hdr - fogCol * glassTrans, 0.0);
                        float3 lodThroughGlass   = glassReflAndFrame + lodHdr * glassTrans;
                        hdr = lerp(hdr, lodThroughGlass, lodWeight);
                    } else {
                        hdr = lerp(hdr, lodHdr, lodWeight);
                    }
                    // A4/B6.3: Restore bright white-cyan BeaconBeam HDR core cleanly on top of blended+fogged LOD terrain
                    // (unattenuated by lodFog), while strictly rejecting wide horizontal forward clouds!
                    if (beaconW > 0.001) {
                        int2 szMax = int2(g_OutSize) - 1;
                        int  hOff  = max(int(g_OutSize.x / 100u), 16); // ~38px at 4K (clears even triple side-by-side beams, hits wide clouds!)
                        int  vOff  = max(int(g_OutSize.y / 120u), 10); // ~18px at 4K (verifies vertical beam continuity)
                        float3 cAdd  = max(g_SrcColor5.Load(int3(px, 0)).rgb - g_Color0.SampleLevel(g_LinearClamp, sampleUv, 0).rgb, 0.0);
                        float  cPeak = max(cAdd.r, max(cAdd.g, cAdd.b));

                        int2   lPx   = clamp(px + int2(-hOff, 0), int2(0, 0), szMax);
                        int2   rPx   = clamp(px + int2( hOff, 0), int2(0, 0), szMax);
                        int2   uPx   = clamp(px + int2(0, -vOff), int2(0, 0), szMax);
                        int2   dPx   = clamp(px + int2(0,  vOff), int2(0, 0), szMax);
                        float2 invSz = rcp(max(float2(g_OutSize), float2(1.0, 1.0)));

                        float3 lAdd  = max(g_SrcColor5.Load(int3(lPx, 0)).rgb - g_Color0.SampleLevel(g_LinearClamp, (float2(lPx) + 0.5) * invSz, 0).rgb, 0.0);
                        float3 rAdd  = max(g_SrcColor5.Load(int3(rPx, 0)).rgb - g_Color0.SampleLevel(g_LinearClamp, (float2(rPx) + 0.5) * invSz, 0).rgb, 0.0);
                        float3 uAdd  = max(g_SrcColor5.Load(int3(uPx, 0)).rgb - g_Color0.SampleLevel(g_LinearClamp, (float2(uPx) + 0.5) * invSz, 0).rgb, 0.0);
                        float3 dAdd  = max(g_SrcColor5.Load(int3(dPx, 0)).rgb - g_Color0.SampleLevel(g_LinearClamp, (float2(dPx) + 0.5) * invSz, 0).rgb, 0.0);

                        float lPeak = max(lAdd.r, max(lAdd.g, lAdd.b));
                        float rPeak = max(rAdd.r, max(rAdd.g, rAdd.b));
                        float uPeak = max(uAdd.r, max(uAdd.g, uAdd.b));
                        float dPeak = max(dAdd.r, max(dAdd.g, dAdd.b));

                        bool isNarrowHoriz = (min(lPeak, rPeak) < cPeak * 0.35);
                        bool isVertBeam    = (max(uPeak, dPeak) > cPeak * 0.25);
                        if (isNarrowHoriz && isVertBeam) {
                            float3 beamOverLod = max(hdr, max(hdr + savedBeaconAdd, savedBeaconCol));
                            hdr = lerp(hdr, beamOverLod, beaconW);
                        }
                    }
                }
            }
        }
    }

    if ((g_Flags & POST_FLAG_UNDERWATER_FX) != 0u) {
        if (g_EyeMedium == 1u) {
            float  rawD   = g_Depth0.SampleLevel(g_PointClamp, sampleUv, 0);
            float  linD   = clamp(LinearizeDist(rawD), 0.0, 96.0);
            float  dens   = max(g_UnderwaterFogDens * g_PostGradeB.z, 0.05);
            float3 absorb = exp(-linD * dens * float3(0.055, 0.018, 0.009));
            float  fogT   = (1.0 - exp(-linD * dens * 0.028)) * saturate(g_PostGradeB.z);
            float  vigW   = 1.0 - smoothstep(0.38, 1.08, length(uv - 0.5)) * 0.32;
            hdr           = lerp(hdr * absorb, float3(0.014, 0.085, 0.130), clamp(fogT, 0.0, 0.88)) * vigW;
        } else if (g_EyeMedium == 2u) {
            float rawD = g_Depth0.SampleLevel(g_PointClamp, sampleUv, 0);
            float linD = clamp(LinearizeDist(rawD), 0.0, 12.0);
            hdr        = lerp(hdr, float3(0.85, 0.22, 0.03), clamp(1.0 - exp(-linD * 0.55), 0.0, 0.96));
        }
    }

    if (g_DebugView != 1u && (g_Flags & POST_FLAG_BLOOM) != 0u && g_BloomQuality > 0u) {
        float3 smoothBloom = max(g_BloomTex.SampleLevel(g_LinearClamp, sampleUv, 0).rgb, 0.0);
        if (g_PostArtC.z > 0.005 && g_DebugView == 0u) {
            // 1.2 W3: Hybrid Crisp-Core / Smooth-Glow Bloom (tight sharpened Bayer-stepped bright core + silky smooth outer veil)
            float2 bTexQ   = rcp(max(float2(g_BloomQtrSize), float2(1.0, 1.0)));
            float3 bAvg    = (max(g_BloomTex.SampleLevel(g_LinearClamp, clamp(sampleUv + float2( bTexQ.x, 0.0), 0.002, 0.998), 0).rgb, 0.0)
                            + max(g_BloomTex.SampleLevel(g_LinearClamp, clamp(sampleUv - float2( bTexQ.x, 0.0), 0.002, 0.998), 0).rgb, 0.0)
                            + max(g_BloomTex.SampleLevel(g_LinearClamp, clamp(sampleUv + float2(0.0,  bTexQ.y), 0.002, 0.998), 0).rgb, 0.0)
                            + max(g_BloomTex.SampleLevel(g_LinearClamp, clamp(sampleUv - float2(0.0,  bTexQ.y), 0.002, 0.998), 0).rgb, 0.0)) * 0.25;
            float3 hotCore = max(smoothBloom + (smoothBloom - bAvg) * 1.45, 0.0);
            float  coreL   = Luminance(hotCore);
            if (coreL > 0.14) {
                float  coreW = smoothstep(0.14, 0.72, coreL) * saturate(g_PostArtC.z * 0.65);
                uint   bIdx  = ((px.y >> 1u) & 3u) * 4u + ((px.x >> 1u) & 3u);
                float  bValC = kBayer4x4D[bIdx];
                float  cNorm = coreL * rcp(1.0 + coreL);
                float  cQ    = min(floor(cNorm * 8.0 + bValC) * (1.0 / 8.0), 0.96);
                float  qLum  = cQ * rcp(max(1.0 - cQ, 0.04));
                float3 qCore = hotCore * (qLum * rcp(max(coreL, 1e-4)));
                smoothBloom  = lerp(smoothBloom, max(smoothBloom * 0.82, qCore * 1.12), coreW);
            }
        }
        hdr += smoothBloom * (0.28 * g_BloomStrength);
        if (g_PostOpticsB.z > 0.01 && g_DebugView == 0u) {
            // Retro 4-axis cross-star highlight glare on ultra-bright beacons/glints/lanterns
            float2 bTex = rcp(max(float2(g_BloomQtrSize), float2(1.0, 1.0)));
            float  gThr = max(g_PostOpticsB.w, 1.0);
            float3 starAcc = float3(0.0, 0.0, 0.0);
            static const float2 kStarOff[4] = { float2(2.0, 0.0), float2(-2.0, 0.0), float2(0.0, 2.0), float2(0.0, -2.0) };
            [unroll] for (uint si = 0u; si < 4u; ++si) {
                float3 t1 = max(g_BloomTex.SampleLevel(g_LinearClamp, clamp(sampleUv + kStarOff[si] * bTex, 0.002, 0.998), 0).rgb, 0.0);
                float3 t2 = max(g_BloomTex.SampleLevel(g_LinearClamp, clamp(sampleUv + kStarOff[si] * (2.5 * bTex), 0.002, 0.998), 0).rgb, 0.0);
                starAcc += max(t1 - gThr * 0.25, 0.0) * 0.55 + max(t2 - gThr * 0.25, 0.0) * 0.30;
            }
            hdr += min(starAcc * (0.11 * g_PostOpticsB.z), float3(1.8, 1.8, 1.8));
        }
    }

    hdr *= g_Exposure;
    // w55: Scotopic Purkinje Shift strictly gated to true night/pitch-dark caves (reuses wave-uniform maxProbeL!)
    if (g_PostOpticsA.z > 0.01 && g_DebugView == 0u) {
        float pEnvL = 0.0;
        if (WaveIsFirstLane()) {
            float pSkyV = ((g_Flags & POST_FLAG_D3D12_Y_DOWN) != 0u) ? 0.12 : 0.88;
            [unroll] for (uint pi = 0u; pi < 4u; ++pi) {
                float pxU = 0.20 + float(pi) * 0.20;
                pEnvL = max(pEnvL, Luminance(max(g_Color0.SampleLevel(g_LinearClamp, float2(pxU, pSkyV), 0).rgb, 0.0)));
                pEnvL = max(pEnvL, Luminance(max(g_Color0.SampleLevel(g_LinearClamp, float2(pxU, 0.45), 0).rgb, 0.0)));
            }
        }
        pEnvL = WaveReadLaneFirst(pEnvL);
        float nightOnlyW = 1.0 - smoothstep(0.025, 0.095, pEnvL);
        if (nightOnlyW > 0.01) {
            float pLum = Luminance(hdr);
            float pThr = clamp(g_PostOpticsA.w * 0.55, 0.008, 0.040);
            float rodW = (1.0 - smoothstep(pThr * 0.25, pThr * 2.0, pLum)) * saturate(g_PostOpticsA.z * 0.30) * nightOnlyW;
            float3 rodCol = float3(pLum * 0.84, pLum * 0.96, pLum * 1.14);
            hdr = lerp(hdr, rodCol, rodW);
        }
    }
    float tGrade = g_BiomeGradeParams.x + g_PostGradeD.x;
    float gTint  = g_PostGradeC.w;
    if (abs(tGrade) > 1e-4 || abs(gTint) > 1e-4 || abs(g_BiomeGradeParams.y - 1.0) > 1e-4) {
        float lumGrade = dot(hdr, float3(0.2126, 0.7152, 0.0722));
        hdr = max(lerp(float3(lumGrade, lumGrade, lumGrade), hdr, g_BiomeGradeParams.y), 0.0);
        hdr *= float3(
            max(1.0 + tGrade * 0.25 - gTint * 0.12, 0.5),
            max(1.0 + tGrade * 0.03 + gTint * 0.22, 0.5),
            max(1.0 - tGrade * 0.28 - gTint * 0.12, 0.5)
        );
    }
    float  rOff    = max(g_PostGradeB.y, 0.50);
    if (abs(rOff - 1.0) > 1e-4) {
        float lHdr = Luminance(hdr);
        hdr *= rcp(max(1.0 + lHdr * (rOff - 1.0) * 0.08, 0.25));
    }
    float3 srgb    = pow(max(ToneMapSelect(hdr), 0.0), 1.04 * max(g_PostGradeA.y, 0.50));
    float  lowC    = clamp(g_PostGradeC.y, 0.60, 1.50);
    if (abs(lowC - 1.0) > 1e-3) {
        float loMask = 1.0 - smoothstep(0.0, 0.55, Luminance(srgb));
        srgb = lerp(srgb, pow(max(srgb, 1e-5), lowC), loMask);
    }
    srgb           = saturate((srgb - 0.5) * g_PostGradeA.x + 0.5 + g_PostGradeB.x);
    // w78: Highlight-tapered selective vibrance + midday chartreuse-to-emerald balance (natural lush grass)
    float  maxC     = max(srgb.r, max(srgb.g, srgb.b));
    float  minC     = min(srgb.r, min(srgb.g, srgb.b));
    float  curSat   = (maxC > 1e-4) ? ((maxC - minC) / maxC) : 0.0;
    float  vLum     = Luminance(srgb);
    float  hiTaper  = 1.0 - 0.55 * smoothstep(0.42, 0.82, vLum);
    float  vibAmt   = g_PostGradeC.x * (1.0 - curSat) * (1.0 - curSat * 0.35) * hiTaper;
    srgb            = saturate(lerp(vLum.xxx, srgb, max(1.0 + vibAmt, 0.0)));
    if (srgb.g > srgb.b * 1.45 && srgb.r > srgb.b * 1.25 && vLum > 0.38) {
        float ygW = smoothstep(0.38, 0.72, vLum) * saturate((srgb.g - srgb.b * 1.45) * 3.0) * saturate((srgb.r - srgb.b * 1.25) * 3.0);
        srgb.r    = lerp(srgb.r, srgb.r * 0.84 + srgb.b * 0.16, ygW * 0.85);
        srgb.g    = lerp(srgb.g, srgb.g * 0.90 + srgb.b * 0.10, ygW * 0.65);
    }
    float  satTaper = (g_Saturation > 1.0) ? (1.0 + (g_Saturation - 1.0) * hiTaper) : g_Saturation;
    srgb            = saturate(lerp(Luminance(srgb).xxx, srgb, satTaper));
    // 1.2 Wave 2 Post-Tonemap Art Pass: Pixel-Art Hue Shift + Biome Split-Toning + Curated Shadow-Hue Ramp (exempt sky/emissives/hand)
    if (g_DebugView == 0u && (g_PostArtA.x > 0.005 || g_PostArtA.y > 0.005 || g_PostArtA.z > 0.005) && g_GbufSize.x > 1u && g_GbufSize.y > 1u) {
        int2   hsGp  = UvToGbufPx(sampleUv);
        float  hsD   = g_Depth0.Load(int3(hsGp, 0));
        uint   hsPf  = uint(round(g_Color1.Load(int3(hsGp, 0)).a * 255.0));
        bool   hsOk  = !IsFarSkyDepth(hsD) && ((hsPf & (MAT_EMISSIVE_TIER_MASK | MAT_FLAG_SKY_UNLIT | MAT_FLAG_FIRST_PERSON_HAND)) == 0u);
        if (hsOk) {
            float  sL     = Luminance(srgb);
            float  dayS   = saturate(smoothstep(-0.08, 0.25, g_PostGradeD.w) + 0.20);
            float  shW    = (1.0 - smoothstep(0.08, 0.44, sL)) * smoothstep(0.015, 0.08, sL);
            float  hiW    = smoothstep(0.42, 0.85, sL) * dayS;
            // A. Pixel-Art Hue Shift
            if (g_PostArtA.x > 0.005) {
                float3 shMul   = lerp(float3(1.0, 1.0, 1.0), float3(0.76, 0.89, 1.28), saturate(shW * 0.72 * g_PostArtA.x));
                float3 hiMul   = lerp(float3(1.0, 1.0, 1.0), float3(1.14, 1.04, 0.78), saturate(hiW * 0.58 * g_PostArtA.x));
                float3 shifted = saturate(srgb * shMul * hiMul);
                float  newL    = max(Luminance(shifted), 1e-4);
                srgb           = saturate(shifted * lerp(1.0, sL * rcp(newL), 0.55));
            }
            // B. Biome-Coordinated Illustrative Split-Toning
            if (g_PostArtA.y > 0.005) {
                float3 bioSh   = max(g_PostArtB.rgb, float3(0.5, 0.5, 0.5));
                float3 bioHi   = lerp(float3(1.08, 1.03, 0.90), float3(0.96, 1.04, 1.10), saturate(0.5 - 0.5 * g_PostArtA.w));
                float  stShW   = saturate(shW * 0.55 * g_PostArtA.y);
                float  stHiW   = saturate(hiW * 0.35 * g_PostArtA.y);
                float3 stCol   = saturate(srgb * lerp(float3(1.0, 1.0, 1.0), bioSh, stShW) * lerp(float3(1.0, 1.0, 1.0), bioHi, stHiW));
                float  stL     = max(Luminance(stCol), 1e-4);
                srgb           = saturate(stCol * lerp(1.0, Luminance(srgb) * rcp(stL), 0.65));
            }
            // C. Curated Harmonic Shadow-Hue Quantization (steers muddy darks cleanly into 4 crisp harmonic shadow anchors)
            if (g_PostArtA.z > 0.005 && sL > 0.015 && sL < 0.36) {
                float  qW      = (1.0 - smoothstep(0.14, 0.36, sL)) * smoothstep(0.015, 0.06, sL) * saturate(g_PostArtA.z * 0.42);
                float3 nC      = srgb * rcp(max(length(srgb), 1e-4));
                static const float3 kAnchors[4] = {
                    float3(0.32, 0.64, 0.70), // deep pine-teal
                    float3(0.38, 0.48, 0.79), // slate-indigo
                    float3(0.72, 0.54, 0.44), // warm umber
                    float3(0.58, 0.42, 0.70)  // plum-violet
                };
                float3 bestA = kAnchors[1];
                float  bestD = -1.0;
                [unroll] for (uint ai = 0u; ai < 4u; ++ai) {
                    float dA = dot(nC, kAnchors[ai]);
                    if (dA > bestD) { bestD = dA; bestA = kAnchors[ai]; }
                }
                float3 qCol    = bestA * (Luminance(srgb) * rcp(max(Luminance(bestA), 1e-4)));
                srgb           = saturate(lerp(srgb, qCol, qW));
            }
        }
    }
    float  vig     = 1.0 - smoothstep(0.48, 1.18, length(uv - 0.5)) * saturate(0.08 + g_PostGradeA.w);
    srgb          *= vig;

    float  dither   = (InterleavedGradientNoise(fragCoord) - 0.5) / 255.0;
    float3 finalCol = saturate(srgb + dither);

    if (isSelOutlinePx && g_DebugView == 0u) {
        uint selMode = (g_Flags >> 11u) & 3u;
        if (selMode != 3u) {
            int2 maxPx = int2(g_OutSize) - 1;
            int2 pI    = int2(px);
            float3 nL = g_SelOutlineSnap.Load(int3(clamp(pI + int2(-2,  0), 0, maxPx), 0)).rgb;
            float3 nR = g_SelOutlineSnap.Load(int3(clamp(pI + int2( 2,  0), 0, maxPx), 0)).rgb;
            float3 nU = g_SelOutlineSnap.Load(int3(clamp(pI + int2( 0, -2), 0, maxPx), 0)).rgb;
            float3 nD = g_SelOutlineSnap.Load(int3(clamp(pI + int2( 0,  2), 0, maxPx), 0)).rgb;
            bool allIn = (nL.r > 120.0 && nL.g > 120.0 && nL.b > 120.0) &&
                         (nR.r > 120.0 && nR.g > 120.0 && nR.b > 120.0) &&
                         (nU.r > 120.0 && nU.g > 120.0 && nU.b > 120.0) &&
                         (nD.r > 120.0 && nD.g > 120.0 && nD.b > 120.0);
            if (!allIn) {
                if (selMode == 0u) {
                    float  bgL     = Luminance(finalCol);
                    float3 lineCol = (bgL > 0.42) ? float3(0.03, 0.03, 0.04) : float3(0.98, 0.99, 1.00);
                    finalCol       = lerp(finalCol, lineCol, (bgL > 0.42) ? 0.90 : 0.92);
                } else if (selMode == 1u) {
                    finalCol = lerp(finalCol, float3(1.0, 1.0, 1.0), 0.92);
                } else if (selMode == 2u) {
                    finalCol = lerp(finalCol, float3(0.0, 0.0, 0.0), 0.85);
                }
            } else {
                float  bgL = Luminance(finalCol);
                finalCol   = lerp(finalCol, (bgL > 0.55) ? float3(0.08, 0.08, 0.10) : float3(0.95, 0.97, 1.00), 0.07);
            }
        }
    }
    if ((g_Flags & POST_FLAG_VERSION_BADGE) != 0u) {
        finalCol = ApplyVersionBadge(finalCol, fragCoord);
    }

    g_OutColor5[px] = float4(finalCol, 1.0);
}
