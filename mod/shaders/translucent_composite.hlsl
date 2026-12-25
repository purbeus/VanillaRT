// VibrantPT Native-Res Translucent Composite (cs_6_5): Revox Textured Glass & Context-Aware Water
#include "texel_key.hlsli"
#include "dithertracer.hlsli"
#include "ray_helpers.hlsli"
#include "sky.hlsli"
#include "physical_atmosphere.hlsli"

// Fast 8-step exponential heightfield raymarch for distant LOD mountain/forest reflections in native water.
bool TraceLodWaterReflection(float3 startWorld, float3 R, float3 skyBg, out float3 outRefl) {
    outRefl = skyBg;
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_LOD_WATER_REFL) == 0u || g_LodAtmoParams.z < 0.5 || R.y <= 0.005) {
        return false;
    }
    float clipSize = max(g_LodClipParams.z, 256.0);
    float invClip  = rcp(clipSize);
    float tPrev    = 80.0;
    float hPrevErr = 1.0;
    bool  hit      = false;
    float tHit     = 0.0;

    static const float kSteps[8] = { 96.0, 148.0, 228.0, 350.0, 540.0, 820.0, 1220.0, 1800.0 };
    [unroll] for (uint s = 0u; s < 8u; ++s) {
        float  t   = kSteps[s];
        float3 p   = startWorld + R * t;
        float2 uv  = (p.xz - g_LodClipParams.xy) * invClip;
        if (uv.x <= 0.01 || uv.x >= 0.99 || uv.y <= 0.01 || uv.y >= 0.99) break;
        float  rawH = g_LodHeightClipmap.SampleLevel(g_LinearClamp, uv, 0);
        if (rawH <= 1e-4) { tPrev = t; continue; }
        float  mapH = rawH * 1023.0 - 64.0;
        float  err  = p.y - mapH;
        if (err <= 0.0) {
            // Skip false flat-plane grazing self-hits right at water level on step 0
            if (s == 0u && mapH <= startWorld.y + 1.5) { tPrev = t; hPrevErr = 1.0; continue; }
            float fracT = saturate(hPrevErr * rcp(max(hPrevErr - err, 1e-3)));
            tHit = lerp(tPrev, t, fracT);
            hit  = true;
            break;
        }
        tPrev    = t;
        hPrevErr = err;
    }
    if (!hit) return false;

    float3 hitW  = startWorld + R * tHit;
    float2 hitUv = (hitW.xz - g_LodClipParams.xy) * invClip;
    // Point-sample alpha class tag so bilinear interpolation between water (1.0) and grass (0.25)
    // NEVER falsely lands in the emissive tag band [0.68..0.82] and creates neon-green shoreline stripes!
    float4 cTapPt = g_LodColorClipmap.SampleLevel(g_PointClamp, hitUv, 0);
    if (cTapPt.a < 0.05 || cTapPt.a > 0.90) return false; // Empty or distant water surface -> let sky reflect cleanly
    float4 cTap = g_LodColorClipmap.SampleLevel(g_LinearClamp, hitUv, 0);

    // 2-tap finite-difference slope normal from 512x512 heightfield clipmap for true directional mountain shading
    const float hStepUv = 1.0 / 512.0;
    const float texBlocks = clipSize * hStepUv;
    float hC = g_LodHeightClipmap.SampleLevel(g_LinearClamp, hitUv, 0) * 1023.0;
    float hX = g_LodHeightClipmap.SampleLevel(g_LinearClamp, clamp(hitUv + float2(hStepUv, 0.0), 0.002, 0.998), 0) * 1023.0;
    float hZ = g_LodHeightClipmap.SampleLevel(g_LinearClamp, clamp(hitUv + float2(0.0, hStepUv), 0.002, 0.998), 0) * 1023.0;
    float3 hitN = normalize(float3(hC - hX, max(texBlocks * 0.85, 2.0), hC - hZ));

    float3 alb   = saturate(cTap.rgb) * saturate(cTap.rgb); // Clean linear decode
    float  sunEl = g_SunRadiance.w;
    float  dayF  = smoothstep(-0.08, 0.18, sunEl);
    float  nightF = 1.0 - dayF;
    float  rain  = saturate(g_SkyZenith.w);
    float3 sunL  = normalize(g_SunDir.xyz);
    uint   dimId = uint(round(g_BiomeSkyHorizonTint.w));
    float3 lit   = float3(0.0, 0.0, 0.0);
    if (dimId == 0u) {
        float3 skyBase = max(lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, 0.42), float3(0.0, 0.0, 0.0)) * (1.0 - 0.32 * rain);
        float3 nightSkyC = float3(0.006, 0.011, 0.020) * (1.0 - 0.35 * rain);
        float3 effSky  = lerp(min(skyBase, nightSkyC * 2.2), skyBase, dayF);
        float  ndl     = max(dot(hitN, sunL), 0.0);
        float3 moonDir = (sunEl < 0.0 && sunL.y > 0.05) ? sunL : normalize(float3(-sunL.x, max(-sunL.y, 0.18), -sunL.z));
        float  moonNdl = max(dot(hitN, moonDir), 0.0);
        float  slopeAo = lerp(0.72, 1.00, saturate(hitN.y));
        float3 directS = alb * g_SunRadiance.rgb * (ndl * 0.88 * dayF * (1.0 - 0.72 * rain));
        float3 directM = alb * float3(0.008, 0.013, 0.022) * (moonNdl * nightF * (1.0 - 0.65 * rain));
        float3 amb     = alb * effSky * (slopeAo * lerp(0.14, 0.56, dayF));
        lit = (directS + directM + amb) * 0.34;
        if (cTapPt.a > 0.68 && cTapPt.a < 0.82) {
            lit += alb * lerp(1.5, 0.7, dayF) * 0.34; // True point-sampled emissive block hint
        }
    } else if (dimId == 1u) {
        lit = alb * float3(0.28, 0.10, 0.08) * 0.36;
    } else {
        lit = alb * float3(0.22, 0.19, 0.28) * 0.36;
    }

    // Apply matching aerial fog / physical atmosphere along reflection distance
    if (dimId == 0u) {
        float fogStart   = (g_ArtStyleC.x > 1.0) ? max(g_ArtStyleC.z, 48.0) : max(g_FogParams.x, 48.0);
        float aerialDens = (g_ArtStyleC.x > 1.0) ? (max(g_ArtStyleC.y, 0.0) * clamp(g_BiomeFogParams.w, 0.40, 1.80)) : 0.0008;
        lit = EvaluatePhysicalAtmosphere(
            lit, startWorld, hitW, tHit,
            skyBg, fogStart, aerialDens,
            sunL, sunEl, g_SunRadiance.rgb, g_SkyZenith.rgb,
            rain, g_LodAtmoParams.y, g_LodAtmoParams.x, 1.0,
            (g_CacheFlags & TEXEL_CACHE_FLAG_PHYSICAL_ATMO) != 0u,
            (g_CacheFlags & TEXEL_CACHE_FLAG_VALLEY_MIST) != 0u,
            (g_CacheFlags & TEXEL_CACHE_FLAG_ALPENGLOW) != 0u
        );
    }
    // Clamp extreme grazing horizontal reflection streaks smoothly into horizon sky
    float grazeFade = smoothstep(0.010, 0.085, R.y);
    float distFade  = 1.0 - smoothstep(1200.0, 1800.0, tHit);
    outRefl = lerp(skyBg, lit, distFade * grazeFade);
    return true;
}

float3 F_SchlickT(float cosT, float3 f0) {
    float x = saturate(1.0 - cosT); float x2 = x * x;
    return f0 + (1.0 - f0) * (x2 * x2 * x);
}
float3 DecodeHitEmitT(uint instFlags) {
    uint m = (instFlags >> 8u) & 0xFFu;
    if (m == 15u) return float3(2.4, 3.3, 3.4);
    if (m == 16u) return float3(3.4, 1.9, 0.85);
    if (m == 17u) return float3(4.5, 1.8, 0.25);
    if (m == 18u) return float3(0.25, 2.8, 3.0);
    if (m == 19u) return float3(2.8, 0.45, 3.6);
    if (m == 20u) return float3(3.2, 0.15, 0.12);
    return float3(0, 0, 0);
}
float EvalProcTexelT(float3 wPos, float3 N) {
    uint face = DominantFaceIndex(N); int3 bp; float2 uv;
    FacePlaneCoords(wPos, face, bp, uv);
    int2 cell = clamp(int2(floor(uv * 16.0)), int2(0, 0), int2(15, 15));
    uint h = uint(bp.x * 73856093) ^ uint(bp.y * 19349663) ^ uint(bp.z * 83492791) ^ (face * 2654435761u) ^ (uint(cell.x) * 374761393u) ^ (uint(cell.y) * 668265263u);
    h = (h ^ (h >> 13u)) * 1274126177u;
    float g = float((h ^ (h >> 16u)) & 255u) * (1.0 / 255.0);
    float e = (cell.x == 0 
||
 cell.x == 15 
||
 cell.y == 0 
||
 cell.y == 15) ? 0.93 : 1.0;
    return (0.90 + g * 0.20) * e;
}
float3 ProbeSharcT(float3 wPos, float3 N, out float outSkyVis) {
    float3 T = normalize(cross((abs(N.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), N));
    float3 B = cross(N, T);
    static const float2 kJ[4] = { float2(-0.14,-0.14), float2(0.14,-0.14), float2(-0.14,0.14), float2(0.14,0.14) };
    float3 sum = 0.0; float skyS = 0.0; float w = 0.0;
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        uint s = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(wPos + T * kJ[i].x + B * kJ[i].y, N, 2u), g_TableMask, 8u);
        if (s != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[s].age16_lastFrame16) > 0u) {
            sum += min(UnpackRGB9E5(g_TexelCache[s].historyRGB9E5), float3(4.0, 4.0, 4.0));
            skyS += UnpackSkyVis(g_TexelCache[s].age16_lastFrame16);
            w += 1.0;
        }
    }
    float hSky = saturate(N.y * 0.5 + 0.5);
    outSkyVis = (w > 0.0) ? (skyS * rcp(w)) : 0.0;
    float3 skyAmb = lerp(g_SkyHorizon.rgb * 0.10, g_SkyZenith.rgb * 0.18 + g_SkyHorizon.rgb * 0.10, hSky) * outSkyVis;
    return (w > 0.0) ? max(sum * rcp(w), skyAmb) : max(skyAmb, float3(0.004, 0.004, 0.004));
}
float3 ShadeReflHitT(float3 hitWorld, float3 hitN, float hitDist, bool hasAtlas, out float outSkyVis, uint instFlags = 0u) {
    // Fast SHaRC-first reflection/translucent shading: when SHaRC already holds converged sun+blocklight+GI,
    // skip the 254-light scan and 3 emitter rays (cuts native-res CSTranslucent cost by ~4x!).
    const bool isFoliage = IsFoliageMaterial(instFlags);
    float pSky;
    uint  shHits = 0u;
    float3 T = normalize(cross((abs(hitN.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), hitN));
    float3 B = cross(hitN, T);
    static const float2 kJ[2] = { float2(-0.12, -0.12), float2(0.12, 0.12) };
    float3 shSum = 0.0; float shSky = 0.0;
    if (!isFoliage) {
        [unroll] for (uint j = 0u; j < 2u; ++j) {
            uint s = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hitWorld + T * kJ[j].x + B * kJ[j].y, hitN, 2u), g_TableMask, 6u);
            if (s != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[s].age16_lastFrame16) >= 2u) {
                shSum += min(UnpackRGB9E5(g_TexelCache[s].historyRGB9E5), float3(6.0, 6.0, 6.0));
                shSky += UnpackSkyVis(g_TexelCache[s].age16_lastFrame16);
                ++shHits;
            }
        }
        if (shHits > 0u) {
            float invH = rcp(float(shHits));
            outSkyVis = shSky * invH;
            return shSum * invH + float3(0.014, 0.013, 0.012);
        }
    }

    float3 hitRel = (hitWorld - g_CameraPos.xyz) + (isFoliage ? (hitN * 0.08 + float3(0.0, 0.04, 0.0)) : (hitN * max(0.03, hitDist * 0.0012)));
    float3 irrad = 0.0; float sunVis = 0.0;
    if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
        float3 sunDir = normalize(g_SunDir.xyz);
        float  ndl    = isFoliage
            ? (max(dot(hitN, sunDir), 0.0) + max(-dot(hitN, sunDir), 0.0) * 0.28)
            : saturate(dot(hitN, sunDir));
        if (ndl > 0.001) {
            float cS = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
            sunVis = isFoliage
                ? TraceShadowVisibility(hitRel, sunDir, 0.04, 200.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas)
                : TraceOpaqueShadowVisibility(hitRel, sunDir, 0.02, 200.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
            irrad += g_SunRadiance.rgb * (ndl * sunVis * cS);
        }
    }
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hitWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 blScale = g_BlocklightTint.rgb * g_BlocklightTint.w;
            uint   bestId = 0xFFFFFFFFu;
            float  bestSc = 0.004;
            float3 bestC  = float3(0, 0, 0);
            uint   nCell  = min(g_LightGridIndices[cBase], 64u);
            [loop] for (uint k = 0u; k < nCell; ++k) {
                uint lSlot = g_LightGridIndices[cBase + 1u + k];
                if (lSlot >= g_EmissiveLightCount) continue;
                EmissiveLight cl = g_EmissiveLights[lSlot]; if (cl.radius <= 0.0) continue;
                float3 toL = cl.position - hitWorld; float d2 = dot(toL, toL);
                if (d2 >= cl.radius * cl.radius) continue;
                float ndlRaw = dot(hitN, toL); if (ndlRaw <= 0.0) continue;
                float invDist = rsqrt(max(d2, 1e-6));
                float nl = saturate(ndlRaw * invDist);
                float r2 = d2 * rcp(max(cl.radius * cl.radius, 0.25)); float win = saturate(1.0 - r2 * r2);
                float3 c = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.55) * nl);
                float sc = dot(c, float3(0.2126, 0.7152, 0.0722));
                if (sc > bestSc) { bestSc = sc; bestId = lSlot; bestC = c; }
            }
            if (bestId != 0xFFFFFFFFu) {
                EmissiveLight cl = g_EmissiveLights[bestId];
                float3 toL = cl.position - hitWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float vis = TraceEmitterBlockOpaqueVis(cl, hitRel, L, dist, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
                irrad += bestC * vis;
            }
        }
    }
    float3 sharc = ProbeSharcT(hitWorld, isFoliage ? float3(0.0, 1.0, 0.0) : hitN, pSky);
    outSkyVis = max(sunVis, pSky);
    if (isFoliage) {
        float hSky = saturate(hitN.y * 0.5 + 0.5);
        float3 skyAmb = lerp(g_SkyHorizon.rgb * 0.10, g_SkyZenith.rgb * 0.16 + g_SkyHorizon.rgb * 0.10, hSky) * outSkyVis;
        return irrad + max(sharc * 0.45, skyAmb) + float3(0.008, 0.008, 0.008);
    }
    return irrad + sharc * 0.45 + float3(0.020, 0.018, 0.016);
}
float3 ApplyFogT(float3 col, float3 wPos, float dist, float skyVis) {
    uint dimId = uint(round(g_BiomeSkyHorizonTint.w));
    if (dimId == 1u) {
        float distScale = max(g_BiomeFogParams.w, 0.25) * max(g_FogParams.y * 0.85, 0.25);
        float fogFrac   = clamp(1.0 - exp(-max(dist - 9.0, 0.0) * 0.013 * distScale), 0.0, 0.86);
        return lerp(col, g_BiomeFogParams.rgb * 0.19, fogFrac);
    }
    if (dimId == 2u) {
        float distScale = max(g_BiomeFogParams.w, 0.25) * max(g_FogParams.y * 0.85, 0.25);
        float fogFrac   = clamp(1.0 - exp(-max(dist - 14.0, 0.0) * 0.010 * distScale), 0.0, 0.88);
        return lerp(col, float3(0.0065, 0.0024, 0.0145), fogFrac);
    }
    float outdoor = smoothstep(0.06, 0.32, skyVis);
    if (outdoor <= 0.01) return col;
    float3 viewDir = normalize(wPos - g_CameraPos.xyz);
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
    float fogF = 0.0;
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
            col, g_CameraPos.xyz, wPos, dist,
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
            float fogStart   = max(g_ArtStyleC.z, 48.0);
            float aerialDens = max(g_ArtStyleC.y, 0.0) * clamp(g_BiomeFogParams.w, 0.40, 1.80);
            float df = 1.0 - exp(-max(dist - fogStart, 0.0) * aerialDens);
            fogF = max(fogF, clamp(df, 0.0, 0.90) * outdoor);
        } else {
            float fogStart = max(g_FogParams.x, 24.0);
            float df = smoothstep(fogStart, fogStart + 185.0, dist);
            fogF = max(fogF, df * df * saturate(g_FogParams.y * g_BiomeFogParams.w) * outdoor);
        }
    }
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_GROUND_FOG) != 0u) {
        float hm = 1.0 - smoothstep(56.0, 56.0 + max(g_BiomeMistGradeParams.y * 2.5, 16.0), wPos.y);
        float dm = smoothstep(max(g_FogParams.z, 8.0), max(g_FogParams.z, 8.0) + 96.0, dist);
        float gTaper = lodUnifiedFog ? (1.0 - smoothstep(max(g_ArtStyleC.z, 32.0), max(g_ArtStyleC.w, 64.0), dist)) : 1.0;
        fogF = max(fogF, saturate(hm * dm * gTaper * saturate(g_FogParams.w * max(g_BiomeMistGradeParams.x, 0.0) * 1.45) * outdoor));
    }
    float nightMist = saturate((-g_SunRadiance.w - 0.01) / 0.14) * outdoor;
    if (nightMist > 0.01) {
        float altFrac = 1.0 - saturate((wPos.y - 63.0) / 60.0);
        float altW    = 0.24 + 0.76 * (altFrac * altFrac);
        float nmDens  = lodUnifiedFog
            ? max(max(g_ArtStyleC.y, 0.0) * clamp(g_BiomeFogParams.w, 0.40, 1.80) * 2.0, 0.0018)
            : (0.0105 * (0.65 + 0.45 * saturate(g_FogParams.y * g_BiomeFogParams.w)));
        float expFog  = 1.0 - exp(-max(dist - 24.0, 0.0) * nmDens);
        fogF = max(fogF, saturate(expFog * altW * (lodUnifiedFog ? 0.55 : 0.70)) * nightMist);
        fogCol = lerp(fogCol, float3(0.0150, 0.0275, 0.0425) * g_BiomeFogParams.rgb, 0.35 * nightMist);
    }
    return lerp(col, fogCol, saturate(fogF));
}

// Smooth deterministic post-DLSS volumetric sun/moon scattering in front of water/glass (zero grain/flicker)
float3 EvalVolumetricSunScatteringT(float3 viewDir, float maxDist, float xi) {
    uint volQ = GetVolumetricQuality();
    if (volQ == 0u || maxDist < 6.0) return float3(0.0, 0.0, 0.0);
    float sunLuma = dot(g_SunRadiance.rgb, float3(0.2126, 0.7152, 0.0722));
    if (sunLuma <= 1e-4) return float3(0.0, 0.0, 0.0);
    float3 sunDir = normalize(g_SunDir.xyz);
    float  sunEl  = g_SunRadiance.w;
    bool   isNight = (sunEl < -0.02);
    float  cosT   = dot(viewDir, sunDir);
    if (!isNight && cosT < -0.15) return float3(0.0, 0.0, 0.0);
    float  marchMax = min(maxDist, isNight ? 96.0 : 88.0);
    if (marchMax < 2.2) return float3(0.0, 0.0, 0.0);

    uint  steps    = (volQ >= 2u) ? 4u : 2u;
    float invSteps = rcp(float(steps));
    float visAcc = 0.0;
    float tPrev  = 1.2;
    [loop] for (uint s = 0u; s < steps; ++s) {
        float u0   = (float(s) + xi) * invSteps;
        float u1   = float(s + 1u) * invSteps;
        float t    = 1.2 + (marchMax - 1.2) * (u0 * u0 * 0.65 + u0 * 0.35);
        float tEnd = 1.2 + (marchMax - 1.2) * (u1 * u1 * 0.65 + u1 * 0.35);
        float dt   = max(tEnd - tPrev, 0.25);
        tPrev      = tEnd;
        float3 pRel = viewDir * t;
        float  vis  = TraceOpaqueShadowVisibility(pRel, sunDir, 0.05, 160.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
        float  hDen = isNight
            ? (0.42 + 0.88 * exp(-max(g_CameraPos.y + pRel.y - 63.0, 0.0) * 0.032))
            : (0.65 + 0.55 * exp(-max(g_CameraPos.y + pRel.y - 64.0, 0.0) * 0.025));
        visAcc     += vis * dt * hDen * exp(-t * (isNight ? 0.011 : 0.014));
    }
    if (visAcc <= 1e-4) return float3(0.0, 0.0, 0.0);

    float fogBoost = 0.70 + 0.45 * saturate(g_FogParams.y);
    if (isNight) {
        float  moonFade   = smoothstep(-0.02, -0.14, sunEl);
        float  vDotUM     = pow(1.0 - saturate(max(viewDir.y, 0.0)), 1.65);
        float  vDotLM     = 0.42 + 0.58 * saturate(cosT * 0.5 + 0.5);
        float  dM         = max(1.0 + 0.45 * 0.45 - 2.0 * 0.45 * cosT, 0.08);
        float  hgMoon     = (1.0 - 0.45 * 0.45) * rcp(12.5663706 * dM * sqrt(dM));
        float  nightPhase = (0.30 + 0.70 * vDotUM) * vDotLM + hgMoon * 0.48;
        float  cScaleM    = g_BlocklightGroupScale1.w;
        return min(g_SunRadiance.rgb * float3(0.50, 0.76, 1.02) * (visAcc * nightPhase * 0.0014 * fogBoost * moonFade * cScaleM), float3(0.032, 0.052, 0.080));
    }
    float  sunsetFac  = exp(-pow(max(sunEl - 0.06, 0.0) * 5.2, 2.0)) * smoothstep(-0.06, 0.03, sunEl);
    float  d1         = max(1.0 + 0.74 * 0.74 - 2.0 * 0.74 * cosT, 0.035);
    float  hgTight    = (1.0 - 0.74 * 0.74) * rcp(12.5663706 * d1 * sqrt(d1));
    float  d2         = max(1.0 + 0.30 * 0.30 - 2.0 * 0.30 * cosT, 0.08);
    float  hgWide     = (1.0 - 0.30 * 0.30) * rcp(12.5663706 * d2 * sqrt(d2));
    float  phase      = hgTight * 0.82 + hgWide * 0.24;
    float  horizonW   = 0.45 + 0.55 * pow(1.0 - saturate(abs(viewDir.y)), 1.6);
    float  cScale     = g_BlocklightGroupScale1.z;
    float  density    = lerp(0.0024, 0.0062, sunsetFac) * fogBoost * horizonW;
    float3 warmTint   = lerp(float3(1.0, 0.96, 0.88), float3(1.18, 0.82, 0.52), sunsetFac * saturate(g_SkyCloudParams.y));
    return min(g_SunRadiance.rgb * warmTint * (visAcc * phase * density * cScale), float3(1.15, 0.95, 0.78));
}

// Smooth deterministic post-DLSS volumetric blocklight mist in front of water/glass (noise-free analytic cell sum)
float3 EvalVolumetricBlocklightT(float3 viewDir, float maxDist, float skyVis, float xi) {
    uint volQ = GetVolumetricQuality();
    if (volQ == 0u || maxDist < 8.0) return float3(0.0, 0.0, 0.0);
    float nightW = saturate((-g_SunRadiance.w - 0.01) / 0.14);
    float envSky = (maxDist > 22.0) ? max(skyVis, 0.88) : skyVis;
    float sceneMult = lerp(lerp(0.55, 0.22, envSky), 0.82, nightW);
    float marchDist = min(maxDist, lerp(40.0, 96.0, nightW));
    if (marchDist <= 6.0 || g_LightGridCellSize != 8u || g_LightGridIndexCount != 32768u || g_EmissiveLightCount == 0u) return float3(0, 0, 0);

    float3 blScale = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
    float3 volRaw  = 0.0;
    uint   numSteps = (volQ >= 2u) ? 4u : 2u;
    float  invSteps = rcp(float(numSteps));
    float  tStart  = 4.0;
    float  tPrev   = tStart;
    [loop] for (uint step = 0u; step < numSteps; ++step) {
        float u0   = (float(step) + xi) * invSteps;
        float u1   = float(step + 1u) * invSteps;
        float t    = tStart + (marchDist - tStart) * (0.62 * u0 * u0 + 0.38 * u0);
        float tEnd = tStart + (marchDist - tStart) * (0.62 * u1 * u1 + 0.38 * u1);
        float dt   = max(tEnd - tPrev, 0.35);
        tPrev      = tEnd;
        float3 pRel   = viewDir * t;
        float3 pWorld = g_CameraPos.xyz + pRel;
        int3 tc = int3(floor((pWorld - float3(g_LightGridOrigin)) * 0.125));
        if (any(tc < 0) || any(tc >= int3(32, 32, 32))) continue;
        uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
        uint nNear = min(g_LightGridIndices[cBase], 14u);
        float3 cellSum = 0.0;
        uint   bestSlot = 0xFFFFFFFFu;
        float  bestW = 0.0;
        [loop] for (uint k = 0u; k < nNear; ++k) {
            uint lSlot = g_LightGridIndices[cBase + 1u + k];
            if (lSlot >= g_EmissiveLightCount) continue;
            EmissiveLight cl = g_EmissiveLights[lSlot];
            if (cl.radius <= 0.0) continue;
            float maxR = min(cl.radius * 0.68, 10.5);
            float3 toL = cl.position - pWorld; float d2 = dot(toL, toL);
            if (d2 >= maxR * maxR) continue;
            float invDist = rsqrt(max(d2, 1e-6));
            float3 L = toL * invDist;
            float cosT = dot(L, viewDir);
            float dHg = max(1.25 - 1.0 * cosT, 0.06);
            float phase = 0.75 * rcp(12.5663706 * dHg * sqrt(dHg));
            float rn2 = d2 * rcp(max(maxR * maxR, 0.25));
            float win = saturate(1.0 - rn2);
            float3 scRad = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win * win) * rcp(d2 + 1.25) * (0.38 + 0.62 * phase));
            float w = dot(scRad, float3(0.2126, 0.7152, 0.0722));
            if (w <= 0.0015) continue;
            cellSum += scRad;
            if (w > bestW) { bestW = w; bestSlot = lSlot; }
        }
        if (bestSlot != 0xFFFFFFFFu && bestW > 1e-5) {
            EmissiveLight l = g_EmissiveLights[bestSlot];
            float3 toL = l.position - pWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
            float vis = (t > 48.0) ? 1.0 : TraceEmitterBlockOpaqueVis(l, pRel, L, dist, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
            if (vis > 0.0) {
                float rnRamp   = saturate(t * (1.0 / 30.0));
                float nearRamp = rnRamp * rnRamp;
                float farEnv   = saturate(1.0 - t * (1.0 / 108.0));
                float dens     = lerp(0.0028, 0.0042, nightW);
                volRaw += min(cellSum, float3(2.8, 2.8, 2.8)) * (dt * dens * nearRamp * farEnv * sceneMult);
            }
        }
    }
    float volL = dot(volRaw, float3(0.2126, 0.7152, 0.0722));
    if (volL <= 1e-5) return float3(0.0, 0.0, 0.0);
    return min(volRaw * rcp(1.0 + volL * 1.45), float3(0.26, 0.26, 0.26));
}
float3 ReconstructOutRelPos(uint2 px, float depth) {
    float2 uv = (float2(px) + 0.5) / float2(g_OutputSize);
    float2 ndc = ScreenUvToNdc(uv);
    float4 h = mul(float4(ndc, depth, 1.0), g_InvViewProj);
    return h.xyz * ((abs(h.w) > 1e-6) ? rcp(h.w) : 1.0);
}
[numthreads(8, 8, 1)]
void CSTranslucent(uint3 dtid : SV_DispatchThreadID) {
    bool   inBounds = (dtid.x < g_OutputSize.x && dtid.y < g_OutputSize.y);
    uint2  px       = min(dtid.xy, g_OutputSize - 1u);
    float4 c7       = g_Colortex2.Load(int3(px, 0));
    float4 c6       = g_Colortex1.Load(int3(px, 0));
    float  opqDepth = g_Colortex3.Load(int3(px, 0)).r;
    bool   opqIsSky = (g_DepthInverted != 0u) ? (opqDepth <= 1e-6) : (opqDepth >= 1.0 - 1e-6);
    bool   hasTrans = inBounds && (c7.a >= 0.05 || c6.a > 0.01);
    if (WaveActiveAllTrue(!hasTrans && !(inBounds && opqIsSky))) return;

    float skySteps = ((g_CacheFlags & TEXEL_CACHE_FLAG_STEPPED_SKY) != 0u) ? g_SkyCloudParams.x : 0.0;
    float sunsetW  = g_SkyCloudParams.y, cloudSss = g_SkyCloudParams.w;
    bool  isRainOnly = inBounds && (c7.a < 0.05 && c6.a > 0.01);

    bool   isTrueWater = inBounds && !isRainOnly && (c7.a >= 0.05 && c7.a <= 0.37);
    float3 rawN   = c7.rgb * 2.0 - 1.0;
    float  nLenSq = dot(rawN, rawN);
    float3 N      = (nLenSq > 1e-5) ? (rawN * rsqrt(nLenSq)) : float3(0, 1, 0);
    uint   qWaterBit = (isTrueWater && N.y > 0.45 && ((g_CacheFlags & TEXEL_CACHE_FLAG_EYE_IN_WATER) == 0u)) ? 1u : 0u;
    bool   quadAllTopWater = ((QuadReadLaneAt(qWaterBit, 0u) & QuadReadLaneAt(qWaterBit, 1u) & QuadReadLaneAt(qWaterBit, 2u) & QuadReadLaneAt(qWaterBit, 3u)) != 0u);

    // w83: Native 4K analytical sky + smooth sky volumetrics bypass on interior sky pixels (all 3x3 g_Colortex3 opaqueDepth neighbors are far sky).
    // Preserves DLSS-RR's 1px anti-aliased silhouettes on trees, mountains & buildings while eliminating DLSS-RR sky marbling!
    float3 nativeSkyBehind = float3(0.0, 0.0, 0.0);
    bool   hasNativeSky    = false;
    bool   interiorSky     = false;
    if (inBounds && opqIsSky && c7.a < 0.05) {
        int2 outMax = int2(g_OutputSize) - 1; interiorSky = true;
        [unroll] for (int dy = -1; dy <= 1; ++dy) {
            [unroll] for (int dx = -1; dx <= 1; ++dx) {
                float nd = g_Colortex3.Load(int3(clamp(int2(px) + int2(dx, dy), int2(0, 0), outMax), 0)).r;
                if (!((g_DepthInverted != 0u) ? (nd <= 1e-6) : (nd >= 1.0 - 1e-6))) interiorSky = false;
            }
        }
    }
    uint intSkyBit = interiorSky ? 1u : 0u;
    bool quadAllIntSky = ((QuadReadLaneAt(intSkyBit, 0u) & QuadReadLaneAt(intSkyBit, 1u) & QuadReadLaneAt(intSkyBit, 2u) & QuadReadLaneAt(intSkyBit, 3u)) != 0u);
    if (quadAllIntSky || interiorSky) {
        float  farZ   = (g_DepthInverted != 0u) ? 0.001 : 0.999;
        float2 outUv  = (float2(px) + 0.5) / float2(g_OutputSize);
        float4 relH   = mul(float4(ScreenUvToNdc(outUv), farZ, 1.0), g_InvViewProj);
        float3 skyDir = normalize(relH.xyz * ((abs(relH.w) > 1e-6) ? rcp(relH.w) : 1.0));
        float3 skyCol;
        float  skyCloudA    = 0.0;
        float  skyCloudHitT = 1e9;
        if (quadAllIntSky) {
            float ca = 0.0; float ht = 1e9; float3 cc = float3(0.0, 0.0, 0.0);
            if (g_BiomeSkyHorizonTint.w <= 0.5 && (WaveGetLaneIndex() & 3u) == 0u) {
                cc = EvaluateBlockyCloudsExWithDist(skyDir, normalize(g_SunDir.xyz), g_SkyZenith.w, cloudSss, ResolveSkyCrushLevels(skySteps), ca, ht);
            }
            skyCloudA    = saturate(QuadReadLaneAt(ca, 0u));
            skyCloudHitT = QuadReadLaneAt(ht, 0u);
            skyCol = EvaluateSkyBaseOnlyEx(skyDir, true, skySteps, sunsetW, skyCloudA);
            skyCol = lerp(skyCol, QuadReadLaneAt(cc, 0u), skyCloudA);
        } else {
            float ca = 0.0; float ht = 1e9; float3 cc = float3(0.0, 0.0, 0.0);
            if (g_BiomeSkyHorizonTint.w <= 0.5) {
                cc = EvaluateBlockyCloudsExWithDist(skyDir, normalize(g_SunDir.xyz), g_SkyZenith.w, cloudSss, ResolveSkyCrushLevels(skySteps), ca, ht);
                skyCloudA    = saturate(ca);
                skyCloudHitT = ht;
            }
            skyCol = EvaluateSkyBaseOnlyEx(skyDir, true, skySteps, sunsetW, skyCloudA);
            skyCol = lerp(skyCol, cc, skyCloudA);
        }
        float3 volSky = SampleVolumetricBilateralUv(outUv, 128.0);
        skyCol = skyCol * rcp(1.0 + dot(volSky, float3(0.2126, 0.7152, 0.0722)) * 0.40) + volSky;
        nativeSkyBehind = (any(isnan(skyCol)) || any(isinf(skyCol))) ? float3(0.0, 0.0, 0.0) : clamp(skyCol, 0.0, 64.0);
        hasNativeSky = true;
        // Store exact negative 3D cloud voxel hit distance (-t in FP16) in alpha (0.0 = clear sky, 1.0 = opaque/water)
        // so CSFinalPost tests actual cloud voxel distance against lodDist without flat-plane or alpha-packing errors!
        float packedCloudAlpha = (skyCloudA > 0.20 && skyCloudHitT < 4096.0) ? -clamp(skyCloudHitT, 1.0, 4096.0) : 0.0;
        if (!isRainOnly) { g_OutColor0[px] = float4(nativeSkyBehind, packedCloudAlpha); return; }
    }

    if (!inBounds || (!isRainOnly && c7.a < 0.05)) return;
    float3 albedo = c6.rgb; float alpha = c6.a;
    float transDepth = g_DepthTex0.Load(int3(px, 0));
    float3 relPos = ReconstructOutRelPos(px, transDepth);
    float distToCam = length(relPos);
    float3 V = -relPos * rcp(max(distToCam, 1e-5));
    float3 worldPos = g_CameraPos.xyz + relPos;
    float opqDist = opqIsSky ? 128.0 : length(ReconstructOutRelPos(px, opqDepth));
    float3 rawBehind = g_OutColor0[px].rgb;
    float3 behindCol = hasNativeSky ? nativeSkyBehind : ((any(isnan(rawBehind)) || any(isinf(rawBehind))) ? 0.0 : clamp(rawBehind, 0.0, 64.0));
    bool hasAtlas = HasRealBlockAtlas();
    float3 radiance = behindCol;
    float  transSkyVis = 0.0; float volMissFrac = 0.0;
    if (isRainOnly) {
        // Atmospheric rain/snow weather streaks over sky & terrain (0 DXR rays, preserves c7 water underneath)
        float skyLuma = saturate(dot(g_SkyZenith.rgb + g_SkyHorizon.rgb, float3(0.2126, 0.7152, 0.0722)) * 0.5);
        float3 rainCol = albedo * (0.30 + 0.58 * skyLuma);
        radiance = lerp(behindCol, rainCol, saturate(alpha));
        g_OutColor0[px] = float4((any(isnan(radiance)) || any(isinf(radiance))) ? behindCol : clamp(radiance, 0.0, 64.0), 1.0);
        return;
    } else if (c7.a > 0.88) {
        // w89: Multi-layer parallax Nether portal dimensional vortex
        float  pTime = float(g_FrameIndex & 0xFFFFu) * 0.032;
        bool   pSnap = IsDitherTracerTexelSnap();
        float3 vortex = float3(0.0, 0.0, 0.0);
        [unroll] for (uint li = 0u; li < 4u; ++li) {
            float  dL  = 0.25 + float(li) * 0.38;
            float3 qP  = worldPos - V * dL;
            if (pSnap) qP = floor(qP * 16.0) * (1.0 / 16.0);
            float  ang = pTime * (0.75 + 0.35 * float(li)) + float(li) * 1.7;
            float  s1  = sin(qP.x * 4.2 + qP.z * 4.2 + ang) * cos(qP.y * 4.5 - ang * 0.8);
            float  s2  = sin((qP.x - qP.z) * 7.5 - qP.y * 5.2 + ang * 1.3);
            float  ed  = smoothstep(0.05, 0.92, 0.5 + 0.32 * s1 + 0.28 * s2);
            vortex    += lerp(float3(0.28, 0.02, 0.62), float3(1.25, 0.32, 1.75), ed) * (ed * rcp(1.0 + float(li) * 0.55) * 0.75);
        }
        float3 portalCore = albedo * float3(1.35, 0.45, 1.55) * 2.8 + vortex;
        radiance = behindCol * (1.0 - saturate(alpha * 0.82)) + portalCore * saturate(alpha * 1.10);
    } else if (c7.a > 0.62) {
        // 0.75: Crisp reflective glass & ice (w59: 16x16 texel-locked in DitherTracer, smooth in VibrantPT)
        float3 gN = (dot(N, V) < 0.0) ? -N : N;
        float3 reflOriginRel, R; float ndotv;
        ComputeGlassReflFrameDT(worldPos, relPos, gN, V, 0.03, reflOriginRel, R, ndotv);
        float3 glassF0 = float3(0.055, 0.055, 0.055);
        if (g_WaterOpticsA.w > 0.01) {
            float  qNdvG = (g_ArtStyleD.w > 0.005) ? lerp(ndotv, floor(ndotv * 5.0) * 0.20, saturate(g_ArtStyleD.w)) : ndotv;
            float3 iridG = 0.5 + 0.5 * cos(6.2831853 * (qNdvG * 2.1 + float3(0.0, 0.33, 0.67)));
            if (g_ArtStyleD.w > 0.005) iridG = lerp(iridG, iridG * 0.62 + float3(0.38, 0.38, 0.38), saturate(g_ArtStyleD.w * 0.65));
            glassF0 = lerp(glassF0, iridG * 0.20 + 0.04, saturate(g_WaterOpticsA.w * 0.45));
        }
        float3 F = F_SchlickT(ndotv, glassF0);
        float3 reflCol = 0.0; float rSky = 0.0;
        HitInfo rHit;
        if (TraceClosestHit(reflOriginRel, R, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
            if ((rHit.instanceFlags & 4u) != 0u) {
                rHit.worldNormal = normalize(float3(-R.x, max(-R.y, 0.35), -R.z));
            }
            float3 rw = SnapHitWorldDT(g_CameraPos.xyz + rHit.worldPos, rHit.worldNormal);
            float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProcTexelT(rw, rHit.worldNormal));
            reflCol = rAlb * ShadeReflHitT(rw, rHit.worldNormal, length(rHit.worldPos), hasAtlas, rSky, rHit.instanceFlags) + DecodeHitEmitT(rHit.instanceFlags);
        } else { reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); rSky = 0.90; }
        float pSky; float3 pIrr = ShadeReflHitT(SnapHitWorldDT(worldPos, gN), gN, distToCam, hasAtlas, pSky);
        transSkyVis = max(rSky, pSky);
        float glassOpac = saturate(alpha * g_MaterialParams.z);
        float isTinted = smoothstep(0.14, 0.34, alpha);
        float frameW = smoothstep(0.72, 0.94, alpha);
        float3 tint = lerp(float3(1, 1, 1), saturate(albedo * 1.35 + 0.14), saturate(glassOpac * 0.68) * isTinted);
        float3 transBody = behindCol * tint + albedo * pIrr * (saturate(glassOpac * 0.32) * isTinted);
        float3 frameCol = albedo * (pIrr * 0.85 + float3(0.018, 0.020, 0.024));
        float3 glassCol = lerp(transBody, frameCol, frameW * 0.85);
        volMissFrac = saturate(F.r + frameW * 0.55); radiance = ApplyFogT(glassCol * (1.0 - F) + reflCol * F, worldPos, distToCam, transSkyVis);
    } else if (c7.a > 0.44) {
        // 0.52: Translucent gel & non-water translucent blocks (Slime Block, Honey Block, custom translucents)
        // Preserves the block's own texture, color, and opacity with real DXR scene lighting + soft gelatinous Fresnel sheen!
        float3 gN = (dot(N, V) < 0.0) ? -N : N;
        float ndotv = max(dot(gN, V), 0.001);
        float3 F = F_SchlickT(ndotv, float3(0.036, 0.036, 0.036));
        float3 R = reflect(-V, gN), reflCol = 0.0; float rSky = 0.0;
        HitInfo rHit;
        if (TraceClosestHit(relPos + gN * 0.03, R, 0.01, 48.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
            if ((rHit.instanceFlags & 4u) != 0u) {
                rHit.worldNormal = normalize(float3(-R.x, max(-R.y, 0.35), -R.z));
            }
            float3 rw = g_CameraPos.xyz + rHit.worldPos;
            float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProcTexelT(rw, rHit.worldNormal));
            reflCol = rAlb * ShadeReflHitT(rw, rHit.worldNormal, length(rHit.worldPos), hasAtlas, rSky, rHit.instanceFlags) + DecodeHitEmitT(rHit.instanceFlags);
        } else { reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); rSky = 0.90; }
        float pSky; float3 surfIrr = ShadeReflHitT(worldPos, gN, distToCam, hasAtlas, pSky);
        transSkyVis = max(rSky, pSky);
        float bodyAlpha = saturate(alpha * 0.92);
        float3 gelTint  = lerp(float3(1.0, 1.0, 1.0), saturate(albedo * 1.45 + 0.16), saturate(bodyAlpha * 0.78));
        float3 litBody  = albedo * surfIrr;
        float3 transMix = lerp(behindCol * gelTint, litBody, bodyAlpha * 0.74) + litBody * (0.14 * (1.0 - bodyAlpha * 0.74));
        volMissFrac = saturate(bodyAlpha * 0.55 + F.r * 0.45); radiance = ApplyFogT(transMix * (1.0 - F * 0.55) + reflCol * (F * 0.55), worldPos, distToCam, transSkyVis);
    } else if (c7.a > 0.37) {
        // 0.40 (w70/w73): Opaque Cutout Metal (copper grates, spawners, vaults drawn in Mojang WaterPrepass DepthOnlyAlphaTest):
        // WaterPrepass DepthOnlyAlphaTest leaves gbuf1Unorm8 & gbuf2Fp16 holding whatever opaque surface sits behind the cutout,
        // so ALWAYS recover the grate's true normal & copper/patina albedo from RAY_MASK_CUTOUT BLAS first.
        float3 gN = (dot(N, V) < 0.0) ? -N : N;
        float3 metalAlb = albedo;
        HitInfo gHit;
        if (TraceClosestHit(relPos + V * 0.14, -V, 0.001, 0.40, RAY_MASK_CUTOUT | RAY_MASK_OPAQUE, hasAtlas, gHit)) {
            gN = (dot(gHit.worldNormal, V) < 0.0) ? -gHit.worldNormal : gHit.worldNormal;
            metalAlb = hasAtlas ? gHit.albedo : (gHit.albedo * EvalProcTexelT(worldPos, gN));
        } else if (dot(metalAlb, float3(0.2126, 0.7152, 0.0722)) < 0.05) {
            metalAlb = float3(0.58, 0.28, 0.16) * EvalProcTexelT(worldPos, gN);
        }
        float3 reflOriginRel, R; float ndotv;
        ComputeGlassReflFrameDT(worldPos, relPos, gN, V, 0.04, reflOriginRel, R, ndotv);
        float  patina      = smoothstep(0.02, 0.14, metalAlb.g - metalAlb.r) * smoothstep(0.01, 0.08, metalAlb.g - metalAlb.b * 0.90);
        float  copperMetal = lerp(0.74, 0.28, patina);
        float3 metalF0     = lerp(float3(0.045, 0.045, 0.045), clamp(metalAlb * 1.15, float3(0.20, 0.20, 0.20), float3(0.95, 0.95, 0.95)), copperMetal);
        float  metalR      = lerp(clamp(alpha, 0.18, 0.40), 0.62, patina);
        float3 F           = F_SchlickT(ndotv, metalF0);
        float3 reflCol     = 0.0; float rSky = 0.0;
        if (GetReflectionQuality() > 0u && distToCam < 64.0) {
            HitInfo rHit;
            if (TraceClosestHit(reflOriginRel, R, 0.08, 48.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
                if ((rHit.instanceFlags & 4u) != 0u) {
                    rHit.worldNormal = normalize(float3(-R.x, max(-R.y, 0.35), -R.z));
                }
                float3 rw   = SnapHitWorldDT(g_CameraPos.xyz + rHit.worldPos, rHit.worldNormal);
                float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProcTexelT(rw, rHit.worldNormal));
                reflCol     = rAlb * ShadeReflHitT(rw, rHit.worldNormal, length(rHit.worldPos), hasAtlas, rSky, rHit.instanceFlags) + DecodeHitEmitT(rHit.instanceFlags);
            } else { reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); rSky = 0.90; }
        }
        float pSky; float3 surfIrr = ShadeReflHitT(SnapHitWorldDT(worldPos + gN * 0.04, gN), gN, distToCam, hasAtlas, pSky);
        transSkyVis = max(rSky, pSky);
        float  specW   = (1.0 - smoothstep(0.22, 0.72, metalR));
        float3 diffLit = metalAlb * surfIrr * (1.0 - copperMetal * 0.42);
        float3 solidC  = diffLit + reflCol * (F * specW * 0.92);
        volMissFrac    = 0.0;
        radiance       = ApplyFogT(solidC, worldPos, distToCam, transSkyVis);
    } else {
        // 0.25: True Water ONLY (w59: 16x16 world-texel-snapped in DitherTracer, smooth continuous in VibrantPT)
        bool   useWaterTexelSnap = IsDitherTracerTexelSnap();
        float3 rawWaterN  = (dot(N, V) < 0.0) ? -N : N;
        float3 wN         = rawWaterN;
        bool   isCalmWater = (rawWaterN.y > 0.92);
        bool   isFlowWater = (rawWaterN.y > 0.25 && rawWaterN.y <= 0.92);
        bool   isTopWater  = (rawWaterN.y > 0.45);
        float2 camIntW    = floor(g_CameraPos.xz);
        float2 camFracW   = g_CameraPos.xz - camIntW;
        int2   texId      = int2(floor((camFracW + relPos.xz) * 16.0));
        float2 snapRelXZ  = (float2(texId) + 0.5) * (1.0 / 16.0) - camFracW;
        float2 snapWXZ    = camIntW + (float2(texId) + 0.5) * (1.0 / 16.0);
        float3 snapRelPos = (useWaterTexelSnap && isTopWater) ? float3(snapRelXZ.x, relPos.y, snapRelXZ.y) : relPos;
        float3 snapWorld  = (useWaterTexelSnap && isTopWater) ? float3(snapWXZ.x, worldPos.y, snapWXZ.y) : worldPos;
        float  snapDist   = length(snapRelPos);
        float3 V_w        = (useWaterTexelSnap && isTopWater) ? (-snapRelPos * rcp(max(snapDist, 1e-5))) : V;
        if (isTopWater) {
            float2 wCoord = useWaterTexelSnap ? snapWXZ : worldPos.xz;
            float2 wt  = wCoord - floor(wCoord * (1.0 / 64.0)) * 64.0;
            float  tW  = float(g_FrameIndex & 0xFFFFu) * (0.045 * max(g_WaterTuningA.y, 0.0));
            float  h1  = sin(wt.x * 2.45 + wt.y * 1.15 + tW * 1.10) * 0.55 + cos(wt.x * 1.20 - wt.y * 2.75 + tW * 0.85) * 0.45;
            float  h2  = sin(wt.x * 5.20 - wt.y * 3.80 - tW * 1.45) * 0.35 + cos(wt.x * 3.90 + wt.y * 5.60 + tW * 1.25) * 0.35;
            float2 fJit = float2(0.0, 0.0);
            if (useWaterTexelSnap) {
                uint fh = (uint(texId.x) * 374761393u) ^ (uint(texId.y) * 668265263u);
                fh = (fh ^ (fh >> 13u)) * 1274126177u;
                fJit = float2(float((fh >> 8u) & 255u), float((fh >> 16u) & 255u)) * (1.0 / 255.0) - 0.5;
            }
            float  dx  = (cos(wt.x * 2.45 + wt.y * 1.15 + tW * 1.10) * 0.55 - sin(wt.x * 1.20 - wt.y * 2.75 + tW * 0.85) * 0.22) + (h2 * 0.35) + (fJit.x * 0.24);
            float  dz  = (sin(wt.x * 1.20 - wt.y * 2.75 + tW * 0.85) * 0.45 + cos(wt.x * 2.45 + wt.y * 1.15 + tW * 1.10) * 0.25) - (h1 * 0.28) + (fJit.y * 0.24);
            float  amp = 0.042 * clamp(g_WaterTuningA.z, 0.0, 2.5) * (1.0 - smoothstep(28.0, 96.0, distToCam) * 0.65);
            wN         = normalize(float3(dx * amp, 1.0, dz * amp));
        }
        float  ndotv = max(dot(wN, V_w), 0.001);
        float3 F     = F_SchlickT(ndotv, float3(0.02, 0.02, 0.02)) * saturate(g_MaterialParams.y);
        float3 R     = reflect(-V_w, wN);
        if (isTopWater && ((g_CacheFlags & TEXEL_CACHE_FLAG_EYE_IN_WATER) == 0u) && R.y < 0.025) {
            R = normalize(float3(R.x, 0.025, R.z));
        }
        float3 reflCol = 0.0; float rSky = 0.0;
        uint   reflQ   = GetReflectionQuality();
        // w89: Honor Performance (56m) / High (96m) reflection budgets and quad-share mid/far 4K water reflections
        float  waterReflMaxDist = (reflQ >= 2u) ? 96.0 : ((reflQ == 1u) ? 56.0 : 0.0);
        bool   doTrace = true;
        if (quadAllTopWater) {
            int  l0x = QuadReadLaneAt(texId.x, 0u);
            int  l0y = QuadReadLaneAt(texId.y, 0u);
            bool sameAsL0 = (texId.x == l0x && texId.y == l0y);
            doTrace = (((WaveGetLaneIndex() & 3u) == 0u) || (useWaterTexelSnap && !sameAsL0 && distToCam < 10.0));
        }
        if (doTrace) {
            HitInfo rHit;
            if (waterReflMaxDist > 0.0 && TraceClosestHit(snapRelPos + wN * 0.03, R, 0.01, waterReflMaxDist, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
                if ((rHit.instanceFlags & 4u) != 0u) {
                    rHit.worldNormal = normalize(float3(-R.x, max(-R.y, 0.35), -R.z));
                }
                float3 rw   = g_CameraPos.xyz + rHit.worldPos;
                float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProcTexelT(rw, rHit.worldNormal));
                reflCol     = rAlb * ShadeReflHitT(rw, rHit.worldNormal, length(rHit.worldPos), hasAtlas, rSky, rHit.instanceFlags) + DecodeHitEmitT(rHit.instanceFlags);
            } else {
                float3 skyRefl = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss);
                float3 lodRefl;
                reflCol = TraceLodWaterReflection(snapWorld, R, skyRefl, lodRefl) ? lodRefl : skyRefl;
                rSky    = 0.95;
            }
            if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
                float3 sDirT = normalize(g_SunDir.xyz);
                float  glint = pow(saturate(dot(wN, normalize(V_w + sDirT))), 160.0) * ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z);
                if (glint > 0.005) {
                    float gVis = TraceOpaqueShadowVisibility(snapRelPos + wN * 0.04, sDirT, 0.02, max(waterReflMaxDist, 32.0), RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
                    reflCol += g_SunRadiance.rgb * (glint * gVis * 1.8);
                }
            }
        }
        if (quadAllTopWater) {
            float3 l0Refl = QuadReadLaneAt(reflCol, 0u);
            float  l0Sky  = QuadReadLaneAt(rSky, 0u);
            if (!doTrace) { reflCol = l0Refl; rSky = l0Sky; }
        }
        // w70: Suppress foreground cutout-over-water silhouette bleed (grass blades overhanging water)
        bool nearFgCutout = false;
        if (distToCam < 40.0) {
            int2 outMax = int2(g_OutputSize) - 1;
            int2 nbOff[4] = { int2(-2, 0), int2(2, 0), int2(0, -2), int2(0, 2) };
            [unroll] for (uint ni = 0u; ni < 4u; ++ni) {
                float nbOpqD = g_Colortex3.Load(int3(clamp(int2(px) + nbOff[ni], int2(0, 0), outMax), 0)).r;
                if ((g_DepthInverted != 0u) ? (nbOpqD > transDepth + 1e-5) : (nbOpqD < transDepth - 1e-5)) {
                    nearFgCutout = true;
                }
            }
        }
        float waterThick = opqIsSky ? 24.0 : max(opqDist - distToCam, 0.02);
        // Same-pixel UAV read (behindCol) avoids cross-wave UAV read-write data races on g_OutColor0
        float3 bedCol = behindCol;
        float  clarity = clamp(g_MaterialParams.x * g_BiomeWaterMistParams.w, 0.25, 2.5);
        float  daySun  = saturate(g_SunRadiance.w * 3.5 + 0.15);
        float  pSky    = 0.0;
        float3 surfIrr = float3(0.004, 0.004, 0.004);
        uint   wSlot   = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(snapWorld, wN, 2u), g_TableMask, 6u);
        if (wSlot != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[wSlot].age16_lastFrame16) > 0u) {
            surfIrr = min(UnpackRGB9E5(g_TexelCache[wSlot].historyRGB9E5), float3(4.0, 4.0, 4.0));
            pSky    = UnpackSkyVis(g_TexelCache[wSlot].age16_lastFrame16);
        }
        float  farOceanSky = saturate((distToCam - 24.0) * 0.03) * saturate(wN.y * 0.5 + 0.5);
        transSkyVis = max(max(rSky, pSky), farOceanSky);
        float  outdoorCtx  = saturate(transSkyVis);
        float3 waterTint   = max(g_BiomeWaterMistParams.rgb, float3(0.15, 0.15, 0.15));
        float3 sigmaT      = (float3(0.42, 0.18, 0.12) / waterTint) * rcp(clarity) * lerp(0.70, 1.05, outdoorCtx);
        float3 absorb      = exp(-waterThick * sigmaT);
        float3 deepTint    = lerp(float3(0.015, 0.042, 0.062), float3(0.025, 0.080, 0.108), daySun) * waterTint;
        float3 shallowTint = lerp(float3(0.016, 0.036, 0.040), float3(0.024, 0.056, 0.062), daySun) * waterTint;
        float3 bodyTint    = lerp(shallowTint, deepTint, smoothstep(0.50, 3.20, waterThick));
        float3 bodyLight   = (g_SkyHorizon.rgb * 0.35 + g_SkyZenith.rgb * 0.45 + g_SunRadiance.rgb * (0.28 * daySun)) * outdoorCtx + surfIrr * 0.32;
        float3 inScatter   = bodyTint * max(bodyLight, float3(0.018, 0.026, 0.036)) * g_WaterTuningB.x;
        float3 relFloor    = relPos - V * min(waterThick, 16.0);
        float3 sDirC       = normalize(g_SunDir.xyz);
        float  sunVisC     = saturate(g_SunRadiance.w * 4.0);
        float3 causticRGB  = EvalVibrantCaustic16RGB(relFloor, sDirC, waterThick, float(g_FrameIndex & 0xFFFFu) * 0.025);
        float  aboveFres   = 1.0 - max(F.r, max(F.g, F.b));
        // Ramp shallow caustics & teal scatter smoothly with water depth so submerged sand/seagrass reads natural warm-turquoise (zero neon-cyan glare!)
        float  causticDep  = smoothstep(0.45, 2.20, waterThick);
        float3 causticMul  = 1.0 + causticRGB * (0.30 * causticDep * g_WaterTuningA.x * sunVisC * outdoorCtx * saturate(aboveFres));
        float  shallowMask = smoothstep(0.65, 2.80, waterThick);
        float3 clampedBed  = min(bedCol * causticMul, float3(2.40, 2.40, 2.40));
        float3 safeScatter = min(inScatter, float3(0.32, 0.48, 0.56));
        float3 transCol    = clampedBed * absorb + safeScatter * ((1.0 - absorb) * shallowMask);
        if (g_ArtStyleC.x > 1.0) {
            float fadeS  = max(g_ArtStyleC.w, 32.0);
            float seamT  = smoothstep(fadeS * 0.55, fadeS + 24.0, distToCam);
            float3 farWaterBody = lerp(float3(0.0012, 0.0025, 0.0050), deepTint * max(bodyLight * 0.65, float3(0.02, 0.03, 0.04)), smoothstep(-0.08, 0.18, g_SunRadiance.w));
            transCol     = lerp(transCol, farWaterBody, seamT * 0.68);
        }
        float  omv = 1.0 - ndotv; float omv2 = omv * omv;
        float  reflW = saturate(F.r + (omv2 * omv2) * 0.22 * saturate(g_MaterialParams.y));
        if ((g_CacheFlags & TEXEL_CACHE_FLAG_EYE_IN_WATER) != 0u) {
            float3 surfN  = normalize(-N);
            float  cosUp  = saturate(dot(V, surfN));
            float  snellT = saturate(smoothstep(0.50, 0.74, cosUp) * g_WaterTuningA.w);
            float3 skyThrough = bedCol * exp(-min(distToCam, 3.0) * 0.08);
            float3 tirDir = reflect(-V, surfN);
            float3 tirCol = float3(0.014, 0.068, 0.105) * waterTint * (0.35 + 0.65 * daySun);
            HitInfo tirHit;
            if (TraceClosestHit(relPos + surfN * 0.03, tirDir, 0.02, 32.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, tirHit)) {
                float3 hw = g_CameraPos.xyz + tirHit.worldPos;
                float  hSky;
                float3 hAlb = hasAtlas ? tirHit.albedo : (tirHit.albedo * EvalProcTexelT(hw, tirHit.worldNormal));
                float3 hLit = hAlb * ShadeReflHitT(hw, tirHit.worldNormal, length(tirHit.worldPos), hasAtlas, hSky, tirHit.instanceFlags) + DecodeHitEmitT(tirHit.instanceFlags);
                float3 tirAbs = exp(-tirHit.t * (float3(0.26, 0.09, 0.055) / max(clarity, 0.35)));
                tirCol = lerp(tirCol, hLit * tirAbs, 0.88);
            }
            float3 underOut = lerp(tirCol, skyThrough, snellT);
            float3 waterAbs = exp(-distToCam * (float3(0.20, 0.075, 0.045) / max(clarity, 0.35)));
            radiance = lerp(float3(0.014, 0.068, 0.105) * waterTint * (0.35 + 0.65 * daySun), underOut, waterAbs);
        } else {
            volMissFrac = saturate(reflW + (1.0 - reflW) * (1.0 - dot(absorb, float3(0.333, 0.333, 0.334))));
            float3 waterOut = lerp(transCol, reflCol, reflW);
            if (isCalmWater && g_WaterOpticsA.x > 0.01 && !opqIsSky && !nearFgCutout) {
                float3 opqRelW    = ReconstructOutRelPos(px, opqDepth);
                float  vertDepth  = max(worldPos.y - (g_CameraPos.y + opqRelW.y), 0.0);
                float  tFoam      = float(g_FrameIndex & 0xFFFFu) * (0.045 * max(g_WaterTuningA.y, 0.15));
                if (useWaterTexelSnap) {
                    // Calm shoreline foam strictly gated to real banks or very shallow flats (1..3 texels, 1/16 world-texel-locked)
                    int2  fTex  = texId;
                    float wave  = 0.5 + 0.5 * sin(tFoam * 1.25 + float(fTex.x) * 0.14 + float(fTex.y) * 0.11)
                                            * cos(tFoam * 0.85 - float(fTex.x) * 0.09 + float(fTex.y) * 0.15);
                    float fN1   = CloudValueNoise(float2(fTex) * 0.28 + float2(tFoam * 0.45, -tFoam * 0.30));
                    float fN2   = CloudValueNoise(float2(fTex) * 0.58 - float2(tFoam * 0.70, tFoam * 0.50) + float2(13.7, -9.2));
                    float cellN = fN1 * 0.60 + fN2 * 0.40;
                    float shoreTexels = (vertDepth >= 0.015 && vertDepth <= 0.24) ? floor(vertDepth * 16.0) : 8.0;
                    // View-angle-invariant world-XZ bank proximity probe (only triggers against real raised banks!)
                    if (distToCam < 44.0) {
                        float bankTex = 8.0;
                        static const float2 kBankDir[4] = { float2(1.0, 0.0), float2(-1.0, 0.0), float2(0.0, 1.0), float2(0.0, -1.0) };
                        static const float  kBankRad[3] = { 0.085, 0.175, 0.265 };
                        int2 bMaxPx = int2(g_OutputSize) - 1;
                        [unroll] for (uint ri = 0u; ri < 3u; ++ri) {
                            if (bankTex <= float(ri)) break;
                            [unroll] for (uint di = 0u; di < 4u; ++di) {
                                float4 bClip = mul(float4(snapRelPos + float3(kBankDir[di].x * kBankRad[ri], 0.0, kBankDir[di].y * kBankRad[ri]), 1.0), g_ViewProj);
                                if (bClip.w <= 1e-4) continue;
                                float2 bUv = NdcToScreenUv(bClip.xy * rcp(bClip.w));
                                if (!all(bUv > 0.002) || !all(bUv < 0.998)) continue;
                                uint2  bPx = uint2(clamp(int2(floor(bUv * float2(g_OutputSize))), int2(0, 0), bMaxPx));
                                float  bD  = g_Colortex3.Load(int3(bPx, 0)).r;
                                if ((g_DepthInverted != 0u) ? (bD <= 1e-6) : (bD >= 1.0 - 1e-6)) continue;
                                float3 bRel = ReconstructOutRelPos(bPx, bD);
                                float  bYd  = (g_CameraPos.y + bRel.y) - worldPos.y;
                                if (bYd >= -0.06 && bYd <= 1.35 && length(bRel) >= distToCam - 0.45) {
                                    bankTex = min(bankTex, float(ri));
                                }
                            }
                        }
                        shoreTexels = min(shoreTexels, bankTex);
                    }
                    float lapSurge      = (g_ArtStyleD.z > 0.005) ? ((0.5 + 0.5 * sin(tFoam * 1.65 + float(fTex.x) * 0.11 + float(fTex.y) * 0.08)) * saturate(g_ArtStyleD.z)) : 0.0;
                    float maxFoamTexels = clamp(floor(1.5 + saturate(wave * 0.65 + cellN * 0.45) * 1.50 + lapSurge * 1.00), 1.0, 3.0);
                    if (shoreTexels < maxFoamTexels) {
                        float row0Pulse = 0.48 + 0.42 * smoothstep(0.18, 0.82, wave * 0.55 + cellN * 0.45 + lapSurge * 0.30);
                        float crestW    = step(shoreTexels, 0.5) * row0Pulse;
                        float midW      = step(0.5, shoreTexels) * step(shoreTexels, 1.5) * step(0.45, cellN * 0.55 + wave * 0.45 + lapSurge * 0.30);
                        float tipW      = step(1.5, shoreTexels) * step(shoreTexels, 2.5) * step(0.58, cellN * 0.55 + wave * 0.35 + lapSurge * 0.35);
                        float foamAmt   = saturate((crestW + midW * 0.62 + tipW * 0.38) * min(g_WaterOpticsA.x, 2.0) * 0.72);
                        float3 foamCol  = max(bodyLight * 1.05, float3(0.05, 0.07, 0.09)) * float3(0.92, 0.97, 1.00);
                        waterOut        = lerp(waterOut, foamCol, foamAmt);
                    }
                } else {
                    float shoreDepth = (vertDepth >= 0.015) ? min(waterThick, vertDepth * 1.25) : 8.0;
                    float baseWidth  = clamp(g_WaterOpticsA.y, 0.05, 0.24);
                    float lapWave    = 0.72 + 0.38 * sin(tFoam * 1.35 + snapWorld.x * 0.95 + snapWorld.z * 0.75)
                                            + 0.22 * sin(tFoam * 2.15 - snapWorld.x * 1.55 + snapWorld.z * 1.25);
                    float dynWidth   = baseWidth * max(lapWave, 0.28);
                    if (shoreDepth < dynWidth * 1.25) {
                        float2 fPos    = worldPos.xz * 4.48;
                        float  fN1     = CloudValueNoise(fPos + float2(tFoam * 0.55, -tFoam * 0.35));
                        float  fN2     = CloudValueNoise(fPos * 2.15 - float2(tFoam * 0.85, tFoam * 0.60) + float2(13.7, -9.2));
                        float  cellN   = fN1 * 0.60 + fN2 * 0.40;
                        float  fProx   = smoothstep(dynWidth * 1.20, 0.015, shoreDepth);
                        float  crestW  = step(0.54, cellN + fProx * 0.34) * smoothstep(dynWidth * 0.48, 0.01, shoreDepth);
                        float  laceW   = step(0.62, cellN + fProx * 0.22) * fProx * (1.0 - smoothstep(0.76, 0.90, cellN));
                        float  foamAmt = saturate((crestW * 0.80 + laceW * 0.40) * min(g_WaterOpticsA.x, 2.0) * 0.74);
                        float3 foamCol = max(bodyLight * 1.05, float3(0.05, 0.07, 0.09)) * float3(0.92, 0.97, 1.00);
                        waterOut       = lerp(waterOut, foamCol, foamAmt);
                    }
                }
            } else if (isFlowWater && g_WaterOpticsA.x > 0.01 && !nearFgCutout) {
                // Sloped flowing water: animated downhill whitewater streaks (1/16 texel-locked in DitherTracer, smooth in Smooth PT)
                float2 flowXZ = rawWaterN.xz;
                float  fLen   = max(length(flowXZ), 1e-4);
                float2 fDir   = flowXZ * rcp(fLen);
                float2 fPerp  = float2(-fDir.y, fDir.x);
                float  tFlow  = float(g_FrameIndex & 0xFFFFu) * (0.095 * max(g_WaterTuningA.y, 0.25));
                float  slopeW = smoothstep(0.08, 0.55, fLen);
                float2 sampleXZ = useWaterTexelSnap ? (floor(worldPos.xz * 16.0) * (1.0 / 16.0)) : worldPos.xz;
                float  uAlong = dot(sampleXZ, fDir) - tFlow;
                float  uPerp  = dot(sampleXZ, fPerp);
                float  streakN = CloudValueNoise(float2(uPerp * 3.80, uAlong * 1.15)) * 0.65
                               + CloudValueNoise(float2(uPerp * 7.60 + 4.3, uAlong * 2.30 - 2.1)) * 0.35;
                float  streakMask = useWaterTexelSnap
                    ? step(0.60, streakN) * (0.45 + 0.55 * step(0.72, streakN))
                    : smoothstep(0.54, 0.78, streakN);
                float  flowFoam = saturate(streakMask * slopeW * min(g_WaterOpticsA.x, 1.6) * 0.58);
                if (flowFoam > 0.01) {
                    float3 foamCol = max(bodyLight * 1.08, float3(0.05, 0.07, 0.09)) * float3(0.92, 0.97, 1.00);
                    waterOut = lerp(waterOut, foamCol, flowFoam);
                }
            }
            radiance = ApplyFogT(waterOut, snapWorld, distToCam, transSkyVis);
        }
    }
    // w39j: Reuse temporally filtered half-res B4v volumetrics (zero native-4K volumetric rays, zero double-add)
    if (volMissFrac > 0.01 && GetVolumetricQuality() > 0u) {
        float2 outUv    = (float2(px) + 0.5) / float2(g_OutputSize);
        float  volRefD  = opqIsSky ? 128.0 : opqDist;
        float3 volAir   = SampleVolumetricBilateralUv(outUv, volRefD);
        float  frontRat = opqIsSky ? saturate(distToCam * (1.0 / 88.0)) : saturate(distToCam * rcp(max(opqDist, 0.5)));
        float3 volFront = volAir * (frontRat * volMissFrac);
        float  volL     = dot(volFront, float3(0.2126, 0.7152, 0.0722));
        radiance = radiance * rcp(1.0 + volL * 0.40) + volFront;
    }
    g_OutColor0[px] = float4((any(isnan(radiance)) || any(isinf(radiance))) ? behindCol : clamp(radiance, 0.0, 64.0), 1.0);
}
