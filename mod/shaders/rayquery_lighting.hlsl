#include "contract_abi.hlsli"
#include "brdf.hlsli"
#include "emissive_palette.hlsli"
#include "sky.hlsli"
#include "ray_helpers.hlsli"
#include "restir_di.hlsli"
#include "gi_specular.hlsli"

float3 ReconstructRelPos(uint2 px, float depth) {
    float2 unjitteredUv = (float2(px) + 0.5 - g_JitterPx) / float2(g_RenderSize);
    // Arke's OpenGL-backed D3D12 interop textures store row 0 at bottom of screen (ndc.y = -1)
    float2 ndc          = float2(unjitteredUv.x * 2.0 - 1.0, unjitteredUv.y * 2.0 - 1.0);
    float4 clip         = float4(ndc, depth, 1.0);
    float4 rel          = mul(clip, g_InvViewProj);
    return rel.xyz * rcp(max(abs(rel.w), 1e-6)) * ((rel.w >= 0.0) ? 1.0 : -1.0);
}

bool IsFarSkyDepth(float depth) {
    return (g_DepthInverted != 0u) ? (depth <= 1e-6) : (depth >= 1.0 - 1e-6);
}

float3 SampleSolarDiskDir(float3 sunDir, float angularRadiusRad, float2 u) {
    float r   = max(angularRadiusRad, 0.00465) * sqrt(u.x);
    float phi = 2.0 * PI * u.y;
    float3 T, B;
    BuildONB(sunDir, T, B);
    return normalize(sunDir + T * (r * cos(phi)) + B * (r * sin(phi)));
}

bool IsAxisAlignedNormal(float3 N) {
    return max(max(abs(N.x), abs(N.y)), abs(N.z)) > 0.97;
}

// CONTRACT.md §7.1: Branchless world-locked 16x16 tangent-plane texel snapping in camera-relative precision.
float3 SnapToTexel(float3 relPos, float3 N, float viewDist, float density) {
    float3 camFrac = frac(g_CameraPos.xyz);
    float3 pFrac   = camFrac + relPos;
    float3 a       = abs(N);

    float  isX  = step(a.y, a.x) * step(a.z, a.x);
    float  isY  = (1.0 - isX) * step(a.z, a.y);
    float  isZ  = 1.0 - isX - isY;
    float3 mask = float3(1.0 - isX, 1.0 - isY, 1.0 - isZ);

    float  invD           = rcp(density);
    float3 snappedFrac    = (floor(pFrac * density) + 0.5) * invD;
    float3 delta          = (snappedFrac - pFrac) * mask;
    float  maxDisp        = 0.70710678 * invD;
    float  dispSq         = dot(delta, delta);
    float  over           = step(maxDisp * maxDisp, dispSq);
    float  clampScale     = lerp(1.0, maxDisp * rsqrt(max(dispSq, 1e-12)), over);
    float3 tangentSnapped = pFrac + delta * clampScale;

    // Normal axis: pin near-camera full-block faces to integer plane without distant quantization leaks.
    float3 planeSnap = round(pFrac);
    float3 nearPin   = step(abs(pFrac - planeSnap), 0.035) * step(viewDist, 32.0);
    float3 onPlane   = lerp(pFrac, planeSnap, nearPin);

    float3 resultFrac = lerp(onPlane, tangentSnapped, mask);
    return resultFrac - camFrac;
}

float3 UpdateIrradianceCache16x16(float3 absPos, float3 N, float3 rawIrradiance) {
    int3   cell   = int3(floor(absPos * 16.0));
    float3 absN   = abs(N);
    uint   faceId = (absN.y >= absN.x && absN.y >= absN.z) ? ((N.y >= 0.0) ? 0u : 1u)
                  : (absN.x >= absN.z)                     ? ((N.x >= 0.0) ? 2u : 3u)
                                                           : ((N.z >= 0.0) ? 4u : 5u);
    uint kLo = (asuint(cell.x) * 73856093u) ^ (asuint(cell.y) * 19349663u) ^ (asuint(cell.z) * 83492791u) ^ (faceId * 2654435761u);
    uint kHi = (asuint(cell.x) * 2654435761u) ^ (asuint(cell.y) * 2246822519u) ^ (asuint(cell.z) * 3266489917u) ^ (faceId + 1u);
    if (kLo == 0u && kHi == 0u) kLo = 1u;

    uint baseSlot = (kLo ^ (kLo >> 16u)) & 0x7FFFFu;
    [unroll] for (uint p = 0u; p < 4u; ++p) {
        uint slot = (baseSlot + p) & 0x7FFFFu;
        IrradianceCacheEntry e = g_IrradianceCache[slot];
        bool match = (e.keyLo == kLo && e.keyHi == kHi && (g_FrameIndex - e.lastFrame) <= 90u);
        bool stale = (e.keyLo == 0u && e.keyHi == 0u) || ((g_FrameIndex - e.lastFrame) > 90u);
        if (match) {
            uint   nCnt    = min(e.sampleCount + 1u, 24u);
            float3 safeIrr = min(rawIrradiance, max(e.irradiance * 4.0 + 2.0, 6.0));
            float  alpha   = (nCnt >= 8u) ? 0.0625 : rcp(float(nCnt));
            float3 merged  = lerp(e.irradiance, safeIrr, alpha);
            e.irradiance  = merged;
            e.sampleCount = nCnt;
            e.lastFrame   = g_FrameIndex;
            g_IrradianceCache[slot] = e;
            return merged;
        }
        if (stale) {
            e.keyLo       = kLo;
            e.keyHi       = kHi;
            e.lastFrame   = g_FrameIndex;
            e.sampleCount = 1u;
            e.irradiance  = rawIrradiance;
            e._pad        = 0.0;
            g_IrradianceCache[slot] = e;
            return rawIrradiance;
        }
    }
    return rawIrradiance;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint2 px = dispatchThreadId.xy;
    if (px.x >= g_RenderSize.x || px.y >= g_RenderSize.y) {
        return;
    }

    float4 col1  = g_Colortex1.Load(int3(px, 0));
    float4 col2  = g_Colortex2.Load(int3(px, 0));
    float4 col3  = g_Colortex3.Load(int3(px, 0));
    float2 mvec  = g_Colortex4.Load(int3(px, 0));
    float  depth = g_DepthTex0.Load(int3(px, 0));

    uint  packedFlags  = (uint)round(col1.a * 255.0);
    uint  emissiveTier = packedFlags & MAT_EMISSIVE_TIER_MASK;
    uint  matFlags     = packedFlags & ~MAT_EMISSIVE_TIER_MASK;

    float3 albedo    = clamp(col1.rgb, 0.02, 0.99);
    float3 F0        = clamp(col2.rgb, 0.02, 0.99);
    float  roughness = clamp(col2.a, 0.02, 1.0);

    // Always output unpacked linear perceptual roughness for DLSS-RR
    g_OutRoughness[px] = roughness;

    // 1. Sky / unlit bypass (wave-coherent fast-out when an entire 8x8 wave views sky)
    bool isSky = ((matFlags & MAT_FLAG_SKY_UNLIT) != 0u || IsFarSkyDepth(depth));
    if (WaveActiveAllTrue(isSky) || isSky) {
        float3 farRel  = ReconstructRelPos(px, (g_DepthInverted != 0u) ? 0.001 : 0.999);
        float3 viewDir = normalize(farRel);
        float3 skyCol  = EvaluateSky(viewDir, true);

        g_OutColor0[px]      = float4(skyCol, 0.0);
        g_OutSpecHitDist[px] = 0.0;

        DIReservoir emptyRes = (DIReservoir)0;
        emptyRes.lightIndex  = 0xFFFFFFFFu;
        g_CurrReservoirs[px.y * g_RenderSize.x + px.x] = emptyRes;
        return;
    }

    bool   hasRealAtlas    = HasRealBlockAtlas();
    bool   isDynamicEntity = (col3.a > 0.5);
    float3 rawN            = (any(isnan(col3.rgb)) || any(isinf(col3.rgb))) ? float3(0.0, 1.0, 0.0) : col3.rgb;
    float3 N               = (dot(rawN, rawN) > 1e-6) ? normalize(rawN) : float3(0.0, 1.0, 0.0);
    float3 sunDir          = normalize(g_SunDir.xyz);
    bool   hasCelestial    = (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4;

    // 1b. First-person viewmodel hand uses a separate projection (depth incompatible with g_InvViewProj)
    if ((matFlags & MAT_FLAG_FIRST_PERSON_HAND) != 0u) {
        float3 farRel     = ReconstructRelPos(px, (g_DepthInverted != 0u) ? 0.001 : 0.999);
        float3 handV      = normalize(-farRel);
        if (dot(N, handV) < 0.0) {
            N = -N;
        }
        float  ndotl      = saturate(dot(N, sunDir));
        float  handSunVis = hasCelestial
            ? TraceShadowVisibility(
                float3(0.0, 0.0, 0.0),
                sunDir,
                0.25,
                256.0,
                RAY_MASK_OPAQUE | RAY_MASK_CUTOUT,
                hasRealAtlas
              )
            : 0.0;
        float  handSkyVis = TraceShadowVisibility(
            float3(0.0, 0.0, 0.0),
            float3(0.0, 1.0, 0.0),
            0.25,
            96.0,
            RAY_MASK_OPAQUE | RAY_MASK_CUTOUT,
            hasRealAtlas
        );
        float3 handLit    = EvalEmissiveSurfaceRadiance(emissiveTier, albedo)
                        + albedo * 0.004
                        + g_SunRadiance.rgb * handSunVis * ndotl * EvalCookTorranceBRDF(albedo, F0, roughness, N, handV, sunDir)
                        + (1.0 - F0) * albedo * EvaluateSky(N, false) * (0.45 * handSkyVis);
        if (any(isnan(handLit)) || any(isinf(handLit))) {
            handLit = 0.0;
        }
        g_OutColor0[px]      = float4(clamp(handLit, 0.0, 64.0), 1.0);
        g_OutSpecHitDist[px] = 0.0;

        DIReservoir emptyHand = (DIReservoir)0;
        emptyHand.lightIndex  = 0xFFFFFFFFu;
        g_CurrReservoirs[px.y * g_RenderSize.x + px.x] = emptyHand;
        return;
    }

    float3 relPos   = ReconstructRelPos(px, depth);
    float3 toCam    = -relPos;
    float  viewDist = max(length(toCam), 1e-4);
    float3 V        = toCam * rcp(viewDist);

    // Ensure double-sided foliage/cutout faces always orient normal toward camera so rays never fire inward
    if (dot(N, V) < 0.0) {
        N = -N;
    }

    // Distance-scaled normal + view bias to prevent self-intersection across quantized 24-bit depth
    float  bias      = max(0.025, viewDist * 0.0008 + viewDist * viewDist * 0.000015);
    float3 rayOrigin = relPos + N * bias + V * max(0.012, viewDist * 0.0004);

    // Uncorrelated per-pixel RNG so DLSS-RR denoises GI/penumbrae cleanly before post-DLSS 16x16 texel snap
    uint rng = InitRng(px, g_FrameIndex);

    // 2. Revox self-emission + minimal pitch-dark cave floor
    float3 radiance = EvalEmissiveSurfaceRadiance(emissiveTier, albedo) + albedo * 0.0012;

    // 3. World-locked 16x16 texel-snapped ray origin & view vector for crisp direct sun, ReSTIR DI & GI geometry
    bool   isFoliage   = (matFlags & MAT_FLAG_FOLIAGE_CUTOUT) != 0u;
    float3 blockRelPos = relPos;
    float3 blockOrigin = rayOrigin;
    float3 blockV      = V;

    bool snapBlock = ((g_Flags & FEATURE_FLAG_TEXEL_SNAP) != 0u) &&
                     (g_TexelGridDensity > 0u) &&
                     !isDynamicEntity &&
                     IsAxisAlignedNormal(N) &&
                     ((matFlags & (MAT_FLAG_FOLIAGE_CUTOUT | MAT_FLAG_WATER_TRANSMISSIVE)) == 0u);
    if (snapBlock) {
        blockRelPos     = SnapToTexel(relPos, N, viewDist, float(g_TexelGridDensity));
        float blockDist = max(length(-blockRelPos), 1e-4);
        blockV          = (-blockRelPos) * rcp(blockDist);
        float blockBias = max(0.025, blockDist * 0.0008 + blockDist * blockDist * 0.000015);
        blockOrigin     = blockRelPos + N * blockBias;
    }

    // Exclude RAY_MASK_CUTOUT from foliage rays and RAY_MASK_ENTITY from dynamic-entity rays
    uint sunMask = RAY_MASK_OPAQUE;
    if (!isFoliage)       sunMask |= RAY_MASK_CUTOUT;
    if (!isDynamicEntity) sunMask |= RAY_MASK_ENTITY;

    bool   isTransmissive = (matFlags & MAT_FLAG_WATER_TRANSMISSIVE) != 0u;
    float  NdotSun        = dot(N, sunDir);
    float3 sunVisRgb      = 1.0;
    if (hasCelestial && (NdotSun > 0.0 || isFoliage)) {
        float  shadowSunRad = max(g_SunDir.w, 0.00465) * 4.5;
        float3 shadowDir    = SampleSolarDiskDir(sunDir, shadowSunRad, NextFloat2(rng));
        sunVisRgb = TraceTintedShadowVisibility(
            blockOrigin,
            shadowDir,
            0.01,
            384.0,
            sunMask,
            hasRealAtlas
        );

        if (NdotSun > 0.0 && !isTransmissive) {
            radiance += g_SunRadiance.rgb * sunVisRgb * EvalCookTorranceBRDF(albedo, F0, roughness, N, blockV, sunDir);
        } else if (NdotSun > 0.0 && isTransmissive) {
            // Keep crisp specular sun glint on water/glass without opaque diffuse wash
            radiance += g_SunRadiance.rgb * sunVisRgb * EvalCookTorranceBRDF(float3(0.0, 0.0, 0.0), F0, roughness, N, V, sunDir);
        }
        if (isFoliage) {
            float backWrap   = saturate(-NdotSun * 0.65 + 0.35);
            float viewSun    = saturate(dot(-V, sunDir));
            float fwdScatter = viewSun * viewSun * viewSun;
            float3 sssWeight = (0.28 * backWrap + 0.52 * fwdScatter) * sunVisRgb;
            float3 leafTint  = albedo * float3(1.08, 1.18, 0.82);
            radiance        += g_SunRadiance.rgb * leafTint * (sssWeight * (1.0 / PI));
        }
    }

    // 4 & 5. ReSTIR DI + Diffuse GI (opaque/cutout surfaces only; transmissive water/glass refracts instead)
    if (!isTransmissive) {
        radiance += EvaluateReSTIRDI(px, g_RenderSize, blockRelPos, blockOrigin, N, blockV, albedo, F0, roughness, mvec, hasRealAtlas, rng);
        if (dot(relPos, relPos) < 4096.0) {
            uint giMask = sunMask & ~RAY_MASK_CUTOUT;
            radiance += EvaluateDiffuseGI(blockOrigin, N, albedo, F0, giMask, hasRealAtlas, rng);
        } else {
            radiance += albedo * g_SkyHorizon.rgb * 0.045;
        }
        // Non-atomic cache bypassed so DLSS-RR receives clean uncorrelated 1-spp input
    }

    // 6. 1-bounce GGX specular reflection + transparent refracted water/glass
    float  specHitDist = 0.0;
    float3 specRefl    = EvaluateSpecularReflection(rayOrigin, N, V, F0, roughness, matFlags, hasRealAtlas, rng, specHitDist);
    if (isTransmissive) {
        bool   isWaterLike = (albedo.b > albedo.r * 1.45) && (albedo.g > albedo.r * 1.25);
        float  eta         = isWaterLike ? 0.75 : 0.98;
        float3 transDir    = refract(-V, N, eta);
        if (dot(transDir, transDir) < 1e-4) {
            transDir = -V;
        }
        float  surfDist    = max(length(-relPos), 1e-4);
        float3 transOrigin = relPos - N * max(0.03, surfDist * 0.001);
        HitInfo transHit;
        float3 transmitted = 0.0;
        if (TraceClosestHit(transOrigin, transDir, 0.02, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas, transHit)) {
            float  transSkyVis = 0.0;
            float3 behindCol   = ShadeSecondaryHit(transHit, transDir, false, hasRealAtlas, rng, transSkyVis);
            if (isWaterLike) {
                float3 absorb = exp(-float3(0.32, 0.11, 0.06) * max(transHit.t, 0.20));
                transmitted   = behindCol * absorb;
            } else {
                float3 glassTint = lerp(float3(0.90, 0.90, 0.90), saturate(albedo * 1.75 + 0.15), 0.55);
                transmitted      = behindCol * glassTint;
            }
        } else {
            float3 skyBehind = EvaluateSky(transDir, true);
            transmitted      = isWaterLike
                ? (skyBehind * float3(0.20, 0.45, 0.60))
                : (skyBehind * lerp(float3(0.90, 0.90, 0.90), saturate(albedo * 1.75 + 0.15), 0.55));
        }

        float3 fresnel = F_Schlick(saturate(dot(N, V)), F0);
        radiance      += specRefl + (1.0 - fresnel) * transmitted;
    } else {
        radiance += specRefl;
    }

    // Sanitize NaN/Inf and softly clamp extreme fireflies before DLSS-RR
    if (any(isnan(radiance)) || any(isinf(radiance))) {
        radiance = 0.0;
    }
    radiance = clamp(radiance, 0.0, 64.0);

    g_OutColor0[px]      = float4(radiance, 1.0);
    g_OutSpecHitDist[px] = specHitDist;
}