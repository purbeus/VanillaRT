#ifndef VIBRANTPT_COMPOSITE_SHARED_HLSLI
#define VIBRANTPT_COMPOSITE_SHARED_HLSLI

#include "texel_key.hlsli"
#include "brdf.hlsli"
#include "ray_helpers.hlsli"
#include "sky.hlsli"
#include "physical_atmosphere.hlsli"

static const float kBayer4x4[16] = {
    0.0/16.0, 8.0/16.0, 2.0/16.0, 10.0/16.0, 12.0/16.0, 4.0/16.0, 14.0/16.0, 6.0/16.0,
    3.0/16.0, 11.0/16.0, 1.0/16.0, 9.0/16.0, 15.0/16.0, 7.0/16.0, 13.0/16.0, 5.0/16.0
};

float3 DecodeHitEmissive(uint instFlags) {
    uint m = (instFlags >> 8u) & 0xFFu;
    if (m == 15u) return float3(2.4, 3.3, 3.4);   // Sea lantern / end rod / beacon
    if (m == 16u) return float3(3.4, 1.9, 0.85);  // Glowstone / lantern / lamp
    if (m == 17u) return float3(4.8, 1.8, 0.25);  // Brewing stand blaze rod / lava / magma
    if (m == 18u) return float3(0.25, 2.8, 3.0);  // Soul lantern / soul fire
    if (m == 19u) return float3(2.8, 0.45, 3.6);  // Nether portal / crying obsidian
    if (m == 20u) return float3(3.2, 0.15, 0.12); // Redstone block / torch
    return float3(0, 0, 0);
}

float3 TangentJitter(float3 N, inout uint rng, float radius) {
    float3 T = normalize(cross((abs(N.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), N));
    float3 B = cross(N, T);
    float2 j = (NextFloat2(rng) - 0.5) * (2.0 * radius);
    return T * j.x + B * j.y;
}

float3 ClampHueSafeGI(float3 c, float maxPeak) {
    float pk = max(c.r, max(c.g, c.b));
    return (pk > maxPeak) ? (c * (maxPeak * rcp(pk))) : c;
}

float3 EstimateColdHitIrradiance(float3 hWorld, float3 hN, float3 blScale, bool hasAtlas) {
    // Pure DXR GI: real direct sun ray + Bucket-0-capped local emitters for unwarmed SHaRC hits
    float3 irr = float3(0.004, 0.004, 0.004);
    if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
        float3 sunDir = normalize(g_SunDir.xyz);
        float  ndlS   = saturate(dot(hN, sunDir));
        if (ndlS > 0.001) {
            float3 hRel   = (hWorld - g_CameraPos.xyz) + hN * 0.04;
            float  sVis   = TraceOpaqueShadowVisibility(hRel, sunDir, 0.01, 256.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY);
            float  cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
            irr += g_SunRadiance.rgb * (ndlS * sVis * cScale);
        }
    }
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 localSum = 0.0;
            uint nCell = min(g_LightGridIndices[cBase], 12u);
            [loop] for (uint k = 0u; k < nCell; ++k) {
                uint lSlot = g_LightGridIndices[cBase + 1u + k];
                if (lSlot >= g_EmissiveLightCount) continue;
                EmissiveLight cl = g_EmissiveLights[lSlot];
                if (cl.radius <= 0.0) continue;
                float3 toL = cl.position - hWorld; float d2 = dot(toL, toL);
                if (d2 >= cl.radius * cl.radius) continue;
                float ndlRaw = dot(hN, toL);
                if (ndlRaw <= 0.0) continue;
                float invDist = rsqrt(max(d2, 1e-6));
                float nl = saturate(ndlRaw * invDist);
                float r2 = d2 * rcp(max(cl.radius * cl.radius, 0.25)); float win = saturate(1.0 - r2 * r2);
                localSum += (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.55) * nl);
            }
            irr += ClampHueSafeGI(localSum * 0.55, 3.2);
        }
    }
    return irr;
}

float3 ProbeFoliageBackIrradianceCacheOnly(float3 hWorld, float3 hN) {
    // Zero-ray, zero-light-grid-scan SHaRC-cache-only probe (CSTrace keeps leaf cells warm)
    float3 backN = -hN;
    uint   bSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hWorld, backN, 2u), g_TableMask, 8u);
    uint   bAge  = (bSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[bSlot].age16_lastFrame16) : 0u;
    float3 backIrr = (bAge > 0u) ? UnpackRGB9E5(g_TexelCache[bSlot].historyRGB9E5) : float3(0.0, 0.0, 0.0);

    if (hN.y < 0.7) {
        float3 upN   = float3(0.0, 1.0, 0.0);
        uint   uSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hWorld, upN, 2u), g_TableMask, 8u);
        uint   uAge  = (uSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[uSlot].age16_lastFrame16) : 0u;
        if (uAge > 0u) {
            backIrr = max(backIrr, UnpackRGB9E5(g_TexelCache[uSlot].historyRGB9E5));
        }
    }
    return backIrr;
}

float3 LookupCacheAtWorldHit(float3 hitWorld, float3 hitNormal, float hitDist, out float outSkyVis, bool isFoliage = false) {
    float3 T = normalize(cross((abs(hitNormal.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), hitNormal));
    float3 B = cross(hitNormal, T);
    float3 giSum = 0.0; float giW = 0.0; float skyAcc = 0.0;
    static const float2 kJit[2] = { float2(-0.12, -0.12), float2(0.12, 0.12) };
    if (!isFoliage) {
        [unroll] for (uint j = 0u; j < 2u; ++j) {
            float3 jw = hitWorld + T * kJit[j].x + B * kJit[j].y;
            uint s = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(jw, hitNormal, 2u), g_TableMask, 6u);
            if (s != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[s].age16_lastFrame16) >= 2u) {
                giSum += ClampHueSafeGI(UnpackRGB9E5(g_TexelCache[s].historyRGB9E5), 6.0);
                skyAcc += UnpackSkyVis(g_TexelCache[s].age16_lastFrame16);
                giW += 1.0;
            }
        }
        if (giW > 0.0) {
            outSkyVis = skyAcc * rcp(giW);
            return giSum * rcp(giW) + float3(0.008, 0.008, 0.008);
        }
    }

    float3 hitRel = hitWorld - g_CameraPos.xyz + (isFoliage ? (hitNormal * 0.08 + float3(0.0, 0.04, 0.0)) : (hitNormal * 0.03));
    float3 sunDir = normalize(g_SunDir.xyz);
    float  ndotl  = isFoliage
        ? (max(dot(hitNormal, sunDir), 0.0) + max(-dot(hitNormal, sunDir), 0.0) * 0.28)
        : saturate(dot(hitNormal, sunDir));
    float3 irrad  = 0.0;
    float  sunVis = 0.0;
    if (ndotl > 0.001 && (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
        sunVis = isFoliage
            ? TraceShadowVisibility(hitRel, sunDir, 0.04, 200.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, HasRealBlockAtlas())
            : TraceOpaqueShadowVisibility(hitRel, sunDir, 0.01, 200.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
        float cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
        irrad += g_SunRadiance.rgb * (ndotl * sunVis * cScale);
    }
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hitWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 blScale = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
            uint bestId = 0xFFFFFFFFu; float bestSc = 0.004; float3 bestC = float3(0,0,0);
            uint nCell = min(g_LightGridIndices[cBase], 16u);
            [loop] for (uint k = 0u; k < nCell; ++k) {
                uint lSlot = g_LightGridIndices[cBase + 1u + k];
                if (lSlot >= g_EmissiveLightCount) continue;
                EmissiveLight cl = g_EmissiveLights[lSlot];
                if (cl.radius <= 0.0) continue;
                float3 toL = cl.position - hitWorld;
                float d2 = dot(toL, toL);
                if (d2 >= cl.radius * cl.radius) continue;
                float ndlRaw = dot(hitNormal, toL);
                if (ndlRaw <= 0.0) continue;
                float invDist = rsqrt(max(d2, 1e-6));
                float nl = saturate(ndlRaw * invDist);
                float r2 = d2 * rcp(max(cl.radius * cl.radius, 0.25));
                float win = saturate(1.0 - r2 * r2);
                float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.55) * nl);
                float sc = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                if (sc > bestSc) { bestSc = sc; bestId = lSlot; bestC = contrib; }
            }
            if (bestId != 0xFFFFFFFFu) {
                EmissiveLight cl = g_EmissiveLights[bestId];
                float3 toL = cl.position - hitWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float tMax = max(dist - (((cl.blockTypeId & 0x80000000u) != 0u) ? 0.55 : 0.18), 0.02);
                float vis = (dist <= 0.25) ? 1.0 : TraceOpaqueShadowVisibility(hitRel, L, 0.01, tMax, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
                irrad += bestC * vis;
            }
        }
    }
    float hSky = saturate(hitNormal.y * 0.5 + 0.5);
    outSkyVis = sunVis;
    if (isFoliage) {
        uint fSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hitWorld, float3(0.0, 1.0, 0.0), 2u), g_TableMask, 4u);
        float fSky = (fSlot != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[fSlot].age16_lastFrame16) > 0u)
            ? UnpackSkyVis(g_TexelCache[fSlot].age16_lastFrame16) : 0.0;
        outSkyVis = max(sunVis, fSky);
        float3 skyAmb = lerp(g_SkyHorizon.rgb * 0.10, g_SkyZenith.rgb * 0.16 + g_SkyHorizon.rgb * 0.10, hSky) * outSkyVis;
        return irrad + skyAmb + float3(0.006, 0.006, 0.006);
    }
    float3 skyAmb = lerp(g_SkyHorizon.rgb * 0.10, g_SkyZenith.rgb * 0.18 + g_SkyHorizon.rgb * 0.10, hSky) * outSkyVis;
    return irrad + skyAmb + float3(0.004, 0.004, 0.004);
}

float3 ApplyTexelLockedBayerLightingCrush(float3 irrad, float3 worldPos, float3 N, uint lod, uint2 px, float distToCam) {
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_BAYER_BLEND) == 0u) return irrad;
    uint face = DominantFaceIndex(N); int3 bp; float2 uv; FacePlaneCoords(worldPos, face, bp, uv);
    int iRes = int(max(16u >> lod, 1u));
    int2 cell = clamp(int2(floor(uv * float(iRes))), int2(0,0), int2(iRes - 1, iRes - 1));
    int2 bt = (face <= 1u) ? int2(bp.z, bp.y) : ((face <= 3u) ? int2(bp.x, bp.z) : int2(bp.x, bp.y));
    uint2 biWorld  = uint2(bt * iRes + cell) & 3u;
    uint2 biScreen = px & 3u;
    float bWorld  = kBayer4x4[(biWorld.y  << 2u) | biWorld.x];
    float bScreen = kBayer4x4[(biScreen.y << 2u) | biScreen.x];
    float bVal    = lerp(bWorld, bScreen, smoothstep(12.0, 24.0, distToCam));
    float luma = dot(max(irrad, 0.0), float3(0.2126, 0.7152, 0.0722));
    if (luma <= 1e-5) return irrad;
    float r = luma * rcp(1.0 + luma);
    float lv = max(g_BayerLevels, 3.0);
    float p = pow(r, 0.45);
    float d = (bVal - 0.5) * rcp(lv);
    float q = min(pow(floor(saturate(p + d) * lv + 0.5) * rcp(lv), 1.0 / 0.45), 0.995);
    float lq = q * rcp(max(1.0 - q, 0.005));
    return irrad * (lq * rcp(luma));
}

float3 ApplyOutdoorFog(float3 radiance, float3 worldPos, float distToCam, float skyVis) {
    uint dimId = uint(round(g_BiomeSkyHorizonTint.w));
    if (dimId == 1u) {
        // v1.3 W2c: Readable Nether distance haze across all 5 biomes (~20% at 50m, ~45% at 100m, cap 78%)
        float3 nDir      = normalize(worldPos - g_CameraPos.xyz);
        float  bFogD     = clamp(0.66 + (g_BiomeFogParams.w - 1.0) * 0.40, 0.35, 1.32);
        float  distScale = bFogD * clamp(0.62 + g_FogParams.y * 0.36, 0.30, 1.45);
        float  lowThick  = 1.0 + 0.14 * (1.0 - smoothstep(28.0, 68.0, worldPos.y));
        float  fogFrac   = clamp(1.0 - exp(-max(distToCam - 16.0, 0.0) * 0.0080 * distScale * lowThick), 0.0, 0.78);
        float3 baseF     = g_BiomeFogParams.rgb * 0.145;
        float  band      = exp(-abs(nDir.y) * 3.6);
        float3 domeHaze  = ((nDir.y >= 0.0) ? lerp(baseF * 1.08, baseF * 0.64, smoothstep(0.02, 0.72, nDir.y)) : lerp(baseF * 1.08, baseF * 0.48, smoothstep(-0.02, -0.68, nDir.y))) + baseF * (band * 0.16);
        return lerp(radiance, domeHaze, fogFrac);
    }
    if (dimId == 2u) {
        // v1.3 W3: Seamless End cosmic abyss haze matched 1:1 to sky.hlsli (outer islands stay crisp)
        float3 eDir      = normalize(worldPos - g_CameraPos.xyz);
        float  distScale = clamp(g_BiomeFogParams.w, 0.40, 1.50) * clamp(0.65 + g_FogParams.y * 0.32, 0.35, 1.35);
        float  fogFrac   = clamp(1.0 - exp(-max(distToCam - 24.0, 0.0) * 0.0062 * distScale), 0.0, 0.82);
        float3 endHor    = float3(0.0095, 0.0035, 0.0210);
        float3 endZen    = float3(0.0020, 0.0008, 0.0052);
        float3 endLow    = float3(0.0012, 0.0004, 0.0030);
        float3 endHaze   = (eDir.y >= 0.0) ? lerp(endHor, endZen, smoothstep(0.0, 0.55, eDir.y)) : lerp(endHor, endLow, smoothstep(0.0, -0.40, eDir.y));
        endHaze         += float3(0.042, 0.012, 0.088) * (g_EndFlashColorAndPhase.w * 0.35);
        return lerp(radiance, endHaze, fogFrac);
    }
    float outdoor = smoothstep(0.06, 0.32, skyVis);
    float3 viewDir = normalize(worldPos - g_CameraPos.xyz);
    float3 skyFogDir = normalize(float3(viewDir.x, clamp(viewDir.y, 0.02, 0.35), viewDir.z));
    float3 fogCol = EvaluateSkyNoCloudsEx(skyFogDir, 0.0, g_SkyCloudParams.y);
    if (g_SunRadiance.w > -0.05) {
        float cosS = saturate(dot(viewDir, normalize(g_SunDir.xyz)));
        float mie  = pow(cosS, 4.0) * 0.45 + pow(cosS, 18.0) * 0.55;
        fogCol    += g_SunRadiance.rgb * (mie * 0.14 * smoothstep(-0.05, 0.08, g_SunRadiance.w));
    }
    float dayMidW   = smoothstep(0.06, 0.35, g_SunRadiance.w);
    float bFogLuma  = max(dot(g_BiomeFogParams.rgb, float3(0.2126, 0.7152, 0.0722)), 0.05);
    float3 bFogTint = g_BiomeFogParams.rgb * rcp(bFogLuma);
    fogCol = lerp(fogCol, fogCol * bFogTint, 0.22 * dayMidW);
    float fog = 0.0;
    const bool lodUnifiedFog = (g_ArtStyleC.x > 1.0);
    if (lodUnifiedFog && ((g_CacheFlags & (TEXEL_CACHE_FLAG_PHYSICAL_ATMO | TEXEL_CACHE_FLAG_VALLEY_MIST | TEXEL_CACHE_FLAG_ALPENGLOW)) != 0u)) {
        float fogStart   = max(g_ArtStyleC.z, 48.0);
        float aerialDens = ((g_CacheFlags & TEXEL_CACHE_FLAG_DIST_FOG) != 0u)
            ? (max(g_ArtStyleC.y, 0.0) * clamp(g_BiomeFogParams.w, 0.40, 1.80))
            : 0.0;
        float nightMist = saturate((-g_SunRadiance.w - 0.01) / 0.14);
        if (nightMist > 0.01) {
            float nmDens = max(aerialDens * 2.0, 0.0018);
            aerialDens   = lerp(aerialDens, max(aerialDens, nmDens * 0.55), nightMist);
            fogCol       = lerp(fogCol, float3(0.0150, 0.0275, 0.0425) * g_BiomeFogParams.rgb, 0.35 * nightMist);
        }
        return EvaluatePhysicalAtmosphere(
            radiance, g_CameraPos.xyz, worldPos, distToCam,
            fogCol, fogStart, aerialDens,
            normalize(g_SunDir.xyz), g_SunRadiance.w, g_SunRadiance.rgb, g_SkyZenith.rgb,
            saturate(g_SkyZenith.w), g_LodAtmoParams.y, g_LodAtmoParams.x, outdoor,
            (g_CacheFlags & TEXEL_CACHE_FLAG_PHYSICAL_ATMO) != 0u,
            (g_CacheFlags & TEXEL_CACHE_FLAG_VALLEY_MIST) != 0u,
            (g_CacheFlags & TEXEL_CACHE_FLAG_ALPENGLOW) != 0u
        );
    }
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_DIST_FOG) != 0u) {
        if (lodUnifiedFog) {
            // Exact unified exponential aerial perspective (shared fogStart + rainFogBoost + biomeFogScale with FinalPostPass!)
            float fogStart   = max(g_ArtStyleC.z, 48.0);
            float aerialDens = max(g_ArtStyleC.y, 0.0) * clamp(g_BiomeFogParams.w, 0.40, 1.80);
            float df = 1.0 - exp(-max(distToCam - fogStart, 0.0) * aerialDens);
            fog = max(fog, clamp(df, 0.0, 0.90) * outdoor);
        } else {
            float fogStart = max(g_FogParams.x, 24.0);
            float df = smoothstep(fogStart, fogStart + 185.0, distToCam);
            fog = max(fog, df * df * saturate(g_FogParams.y * g_BiomeFogParams.w) * outdoor);
        }
    }
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_GROUND_FOG) != 0u) {
        float hm = 1.0 - smoothstep(56.0, 56.0 + max(g_BiomeMistGradeParams.y * 2.5, 16.0), worldPos.y);
        float dm = smoothstep(max(g_FogParams.z, 8.0), max(g_FogParams.z, 8.0) + 96.0, distToCam);
        float gTaper = lodUnifiedFog ? (1.0 - smoothstep(max(g_ArtStyleC.z, 32.0), max(g_ArtStyleC.w, 64.0), distToCam)) : 1.0;
        fog = max(fog, saturate(hm * dm * gTaper * saturate(g_FogParams.w * max(g_BiomeMistGradeParams.x, 0.0) * 1.45) * outdoor));
    }
    float nightMist = saturate((-g_SunRadiance.w - 0.01) / 0.14) * outdoor;
    if (nightMist > 0.01) {
        float altFrac = 1.0 - saturate((worldPos.y - 63.0) / 60.0);
        float altW    = 0.24 + 0.76 * (altFrac * altFrac);
        float nmDens  = lodUnifiedFog
            ? max(max(g_ArtStyleC.y, 0.0) * clamp(g_BiomeFogParams.w, 0.40, 1.80) * 2.0, 0.0018)
            : (0.0105 * (0.65 + 0.45 * saturate(g_FogParams.y * g_BiomeFogParams.w)));
        float expFog  = 1.0 - exp(-max(distToCam - 24.0, 0.0) * nmDens);
        float nm      = saturate(expFog * altW * (lodUnifiedFog ? 0.55 : 0.70)) * nightMist;
        fog = max(fog, nm);
        float3 revoxNightMist = float3(0.0150, 0.0275, 0.0425) * g_BiomeFogParams.rgb;
        fogCol = lerp(fogCol, revoxNightMist, 0.35 * nightMist);
    }
    return lerp(radiance, fogCol, saturate(fog));
}

uint GetHeroCount(uint dlQual, float distToCam) {
    if (dlQual == 0u) return 0u;
    if (dlQual == 1u) return (distToCam <= 24.0) ? 2u : 0u;
    return (distToCam <= 32.0) ? 4u : 2u;
}

float3 EvalLocalEmitterContrib(EmissiveLight cl, float3 worldPos, float3 N, float3 blScale) {
    if (cl.radius <= 0.0) return float3(0.0, 0.0, 0.0);
    float3 toL = cl.position - worldPos;
    float  d2  = dot(toL, toL);
    if (d2 >= cl.radius * cl.radius) return float3(0.0, 0.0, 0.0);
    float ndlRaw = dot(N, toL);
    if (ndlRaw <= 0.0) return float3(0.0, 0.0, 0.0);
    float invDist = rsqrt(max(d2, 1e-6));
    float nl      = saturate(ndlRaw * invDist);
    float r2      = d2 * rcp(max(cl.radius * cl.radius, 0.25));
    float win     = saturate(1.0 - r2 * r2);
    float fall    = (win * win) * rcp(d2 + 0.55);
    return (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * (fall * nl);
}

#endif // VIBRANTPT_COMPOSITE_SHARED_HLSLI
