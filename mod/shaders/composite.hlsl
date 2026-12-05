#include "texel_key.hlsli"
#include "brdf.hlsli"
#include "ray_helpers.hlsli"
#include "sky.hlsli"
#include "emissive_palette.hlsli"

static const float kBayer4x4[16] = {
    0.0/16.0, 8.0/16.0, 2.0/16.0, 10.0/16.0, 12.0/16.0, 4.0/16.0, 14.0/16.0, 6.0/16.0,
    3.0/16.0, 11.0/16.0, 1.0/16.0, 9.0/16.0, 15.0/16.0, 7.0/16.0, 13.0/16.0, 5.0/16.0
};

float3 DecodeHitEmissive(uint instFlags) {
    uint m = (instFlags >> 8u) & 0xFFu;
    if (m == 15u) return float3(2.4, 3.3, 3.4);
    if (m == 16u) return float3(3.4, 1.9, 0.85);
    return float3(0, 0, 0);
}

float3 LookupCacheAtWorldHit(float3 hitWorld, float3 hitNormal, float hitDist, out float outSkyVis) {
    uint lod = SelectTexelLod(ComputeTexelFootprintPx(hitDist));
    uint s   = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hitWorld, hitNormal, lod), g_TableMask, 12u);
    if (s == TEXEL_SLOT_INVALID && lod > 0u) s = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hitWorld, hitNormal, 0u), g_TableMask, 12u);
    if (s != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[s].age16_lastFrame16) > 0u) {
        outSkyVis = UnpackSkyVis(g_TexelCache[s].age16_lastFrame16);
        return UnpackRGB9E5(g_TexelCache[s].historyRGB9E5);
    }
    float3 hitRel = hitWorld - g_CameraPos.xyz + hitNormal * 0.03;
    float3 sunDir = normalize(g_SunDir.xyz);
    float  ndotl  = saturate(dot(hitNormal, sunDir));
    float3 irrad  = 0.0;
    bool   hasAtlas = HasRealBlockAtlas();
    float  sunVis = 0.0;
    if (ndotl > 0.001 && (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
        sunVis = TraceShadowVisibility(hitRel, sunDir, 0.01, 256.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas);
        float cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
        irrad += g_SunRadiance.rgb * (ndotl * sunVis * cScale);
    }
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hitWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 8u;
            float3 blScale = g_BlocklightTint.rgb * g_BlocklightTint.w;
            uint traced = 0u;
            [loop]
            for (uint k = 0u; k < 8u && traced < 4u; ++k) {
                uint lSlot = g_LightGridIndices[cBase + k];
                if (lSlot >= g_EmissiveLightCount) break;
                EmissiveLight cl = g_EmissiveLights[lSlot];
                if (cl.radius <= 0.0) continue;
                float3 toL = cl.position - hitWorld;
                float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                if (dist >= cl.radius) continue;
                float3 L = toL / dist; float nl = saturate(dot(hitNormal, L));
                if (nl <= 0.001) continue;
                float r2 = (dist / max(cl.radius, 0.5)); r2 *= r2;
                float win = saturate(1.0 - r2 * r2);
                float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) / (d2 + 0.35) * nl);
                if (dot(contrib, float3(0.2126, 0.7152, 0.0722)) <= 0.005) continue;
                ++traced;
                float tMax = max(dist - 0.18, 0.02);
                if ((cl.blockTypeId & 0x80000000u) != 0u) { tMax = max(dist - 0.55, 0.02); }
                float vis = (dist <= 0.25) ? 1.0 : TraceShadowVisibility(hitRel, L, 0.01, tMax, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas);
                irrad += contrib * vis;
            }
        }
    }
    float hSky = saturate(hitNormal.y * 0.5 + 0.5);
    outSkyVis = max(sunVis, hSky * 0.25);
    return irrad + lerp(g_SkyHorizon.rgb * 0.08, g_SkyZenith.rgb * 0.14 + g_SkyHorizon.rgb * 0.08, hSky) * (0.25 + 0.75 * sunVis);
}

float3 SampleWorldCacheProbe(float3 probeWorld, float3 N, out float outSkyVis) {
    int3 baseBlk = int3(floor(probeWorld));
    float3 sum = 0.0; float skySum = 0.0, wSum = 0.0;
    static const int3 kOffs[6] = { int3(0,-2,0), int3(0,-1,0), int3(1,-1,0), int3(-1,-1,0), int3(0,-1,1), int3(0,-1,-1) };
    [loop]
    for (uint i = 0u; i < 6u; ++i) {
        int3 bp = baseBlk + kOffs[i];
        uint s = TexelCacheLookup(g_TexelCache, MakeTexelKey(bp, 2u, uint2(8u, 8u), 0u), g_TableMask, 8u);
        if (s == TEXEL_SLOT_INVALID) s = TexelCacheLookup(g_TexelCache, MakeTexelKey(bp, 2u, uint2(4u, 4u), 1u), g_TableMask, 8u);
        if (s != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[s].age16_lastFrame16) > 0u) {
            sum += UnpackRGB9E5(g_TexelCache[s].historyRGB9E5); skySum += UnpackSkyVis(g_TexelCache[s].age16_lastFrame16); wSum += 1.0;
        }
    }
    if (wSum > 0.0) { outSkyVis = skySum / wSum; return (sum / wSum) * (0.72 + 0.28 * saturate(N.y * 0.5 + 0.5)); }
    outSkyVis = 0.5;
    return lerp(g_SkyHorizon.rgb * 0.20, g_SkyZenith.rgb * 0.38 + g_SkyHorizon.rgb * 0.20, saturate(N.y * 0.5 + 0.5));
}

float3 FilterTexelCacheBilateral(uint centerSlot, float3 worldPos, float3 N, uint lod) {
    TexelCacheEntry cE = g_TexelCache[centerSlot];
    float3 cIrr = UnpackRGB9E5(cE.historyRGB9E5);
    uint cAge = UnpackAge(cE.age16_lastFrame16);
    float cLum = dot(cIrr, float3(0.2126, 0.7152, 0.0722));
    uint face = DominantFaceIndex(N); int3 bp; float2 uv; FacePlaneCoords(worldPos, face, bp, uv);
    int iRes = int(max(16u >> lod, 1u));
    int2 cell = clamp(int2(floor(uv * float(iRes))), int2(0, 0), int2(iRes - 1, iRes - 1));
    static const int2 kOff[16] = {
        int2(-1,0), int2(1,0), int2(0,-1), int2(0,1),
        int2(-1,-1), int2(1,-1), int2(-1,1), int2(1,1),
        int2(-2,0), int2(2,0), int2(0,-2), int2(0,2),
        int2(-2,-2), int2(2,-2), int2(-2,2), int2(2,2)
    };
    static const float kSW[16] = {
        1.0, 1.0, 1.0, 1.0,
        0.707, 0.707, 0.707, 0.707,
        0.55, 0.55, 0.55, 0.55,
        0.38, 0.38, 0.38, 0.38
    };
    float3 ringIrr[8];
    float  ringAge[8];
    float3 rawSum = 0.0;
    float  rawW = 0.0, minCardLum = 1e9, maxCardLum = 0.0;
    uint   validCard = 0u;
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        ringIrr[i] = 0.0; ringAge[i] = 0.0;
        int2 nc = cell + kOff[i], bs = int2(0, 0); int3 nb = bp;
        while (nc.x < 0) { nc.x += iRes; bs.x -= 1; } while (nc.x >= iRes) { nc.x -= iRes; bs.x += 1; }
        while (nc.y < 0) { nc.y += iRes; bs.y -= 1; } while (nc.y >= iRes) { nc.y -= iRes; bs.y += 1; }
        if (face <= 1u) { nb.z += bs.x; nb.y += bs.y; } else if (face <= 3u) { nb.x += bs.x; nb.z += bs.y; } else { nb.x += bs.x; nb.y += bs.y; }
        uint ns = TexelCacheLookup(g_TexelCache, MakeTexelKey(nb, face, uint2(nc), lod), g_TableMask, 8u);
        if (ns != TEXEL_SLOT_INVALID) {
            uint nAge = UnpackAge(g_TexelCache[ns].age16_lastFrame16);
            if (nAge > 0u) {
                float3 nIrr = UnpackRGB9E5(g_TexelCache[ns].historyRGB9E5);
                ringIrr[i] = nIrr; ringAge[i] = float(nAge);
                if (nAge >= 2u || cAge <= 1u) {
                    rawSum += nIrr * kSW[i]; rawW += kSW[i];
                    if (i < 4u) {
                        float nl = dot(nIrr, float3(0.2126, 0.7152, 0.0722));
                        minCardLum = min(minCardLum, nl);
                        maxCardLum = max(maxCardLum, nl);
                        ++validCard;
                    }
                }
            }
        }
    }
    float3 refIrr = cIrr;
    float  cW = (cAge == 0u) ? 0.05 : ((cAge < 8u || lod >= 1u) ? 0.75 : 1.25);
    if (rawW >= 1.5) {
        float3 rawMean = rawSum * rcp(rawW);
        bool isoSpike = (validCard >= 2u) && (cLum > maxCardLum * 1.65 + 0.20);
        bool isoHole  = (validCard >= 3u) && (minCardLum > cLum * 2.20 + 0.08);
        if (isoSpike || isoHole || cAge <= 1u) {
            refIrr = lerp(rawMean, cIrr, (cAge <= 1u) ? 0.25 : 0.15);
            cW = 0.25;
        }
    }
    float refLum = dot(refIrr, float3(0.2126, 0.7152, 0.0722));
    float sigma  = (lod >= 1u) ? max(0.75 * refLum, 0.26) : max(0.45 * refLum, 0.14);
    float invSig = rcp(sigma);
    float invCol = rcp(max(sigma * sigma * 2.5, 0.02));
    float3 sum = refIrr * cW;
    float  wSum = cW;
    [unroll]
    for (uint k = 0u; k < 8u; ++k) {
        if (ringAge[k] > 0.0) {
            float3 nIrr = ringIrr[k];
            float3 diff = nIrr - refIrr;
            float  dl = (dot(nIrr, float3(0.2126, 0.7152, 0.0722)) - refLum) * invSig;
            float  dc = dot(diff, diff) * invCol;
            float  w = kSW[k] * exp(-0.5 * dl * dl - 0.35 * dc) * saturate(ringAge[k] * 0.25);
            sum += nIrr * w; wSum += w;
        }
    }
    uint extraTaps = (lod >= 1u) ? ((iRes >= 2) ? 16u : 12u) : ((iRes >= 4) ? 12u : 8u);
    [loop]
    for (uint j = 8u; j < extraTaps; ++j) {
        int2 nc = cell + kOff[j], bs = int2(0, 0); int3 nb = bp;
        while (nc.x < 0) { nc.x += iRes; bs.x -= 1; } while (nc.x >= iRes) { nc.x -= iRes; bs.x += 1; }
        while (nc.y < 0) { nc.y += iRes; bs.y -= 1; } while (nc.y >= iRes) { nc.y -= iRes; bs.y += 1; }
        if (face <= 1u) { nb.z += bs.x; nb.y += bs.y; } else if (face <= 3u) { nb.x += bs.x; nb.z += bs.y; } else { nb.x += bs.x; nb.y += bs.y; }
        uint ns = TexelCacheLookup(g_TexelCache, MakeTexelKey(nb, face, uint2(nc), lod), g_TableMask, 8u);
        if (ns != TEXEL_SLOT_INVALID) {
            uint nAge = UnpackAge(g_TexelCache[ns].age16_lastFrame16);
            if (nAge > 0u) {
                float3 nIrr = UnpackRGB9E5(g_TexelCache[ns].historyRGB9E5);
                float3 diff = nIrr - refIrr;
                float  dl = (dot(nIrr, float3(0.2126, 0.7152, 0.0722)) - refLum) * invSig;
                float  dc = dot(diff, diff) * invCol;
                float  w = kSW[j] * exp(-0.5 * dl * dl - 0.35 * dc) * saturate(float(nAge) * 0.25);
                sum += nIrr * w; wSum += w;
            }
        }
    }
    return sum * rcp(max(wSum, 1e-4));
}

float3 ApplyTexelLockedBayerLightingCrush(float3 irrad, float3 worldPos, float3 N, uint lod) {
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_BAYER_BLEND) == 0u) return irrad;
    uint face = DominantFaceIndex(N); int3 bp; float2 uv; FacePlaneCoords(worldPos, face, bp, uv);
    int iRes = int(max(16u >> lod, 1u));
    int2 cell = clamp(int2(floor(uv * float(iRes))), int2(0,0), int2(iRes - 1, iRes - 1));
    int2 bt = (face <= 1u) ? int2(bp.z, bp.y) : ((face <= 3u) ? int2(bp.x, bp.z) : int2(bp.x, bp.y));
    uint2 bi = uint2(bt * iRes + cell) & 3u;
    float3 r = max(irrad, 0.0); r = r * rcp(1.0 + r);
    float lv = max(g_BayerLevels, 3.0);
    float3 q = min(pow(floor(saturate(pow(r, 1.0/2.2) + (kBayer4x4[(bi.y << 2u) | bi.x] - 0.5) / lv) * lv + 0.5) / lv, 2.2), 0.995);
    return q * rcp(max(1.0 - q, 0.005));
}

float3 ApplyOutdoorFog(float3 radiance, float3 worldPos, float distToCam, float skyVis) {
    float outdoor = smoothstep(0.06, 0.32, skyVis);
    float3 fogCol = EvaluateSkyNoCloudsEx(normalize(float3(worldPos.x - g_CameraPos.x, 0.04, worldPos.z - g_CameraPos.z)), 0.0, g_SkyCloudParams.y);
    float fog = 0.0;
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_DIST_FOG) != 0u) {
        float df = smoothstep(max(g_FogParams.x, 24.0), max(g_FogParams.x, 24.0) + 185.0, distToCam);
        fog = max(fog, df * df * saturate(g_FogParams.y) * outdoor);
    }
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_GROUND_FOG) != 0u) {
        float hm = 1.0 - smoothstep(56.0, 86.0, worldPos.y);
        float dm = smoothstep(max(g_FogParams.z, 8.0), max(g_FogParams.z, 8.0) + 96.0, distToCam);
        fog = max(fog, saturate(hm * dm * saturate(g_FogParams.w) * outdoor));
    }
    return lerp(radiance, fogCol, saturate(fog));
}

[numthreads(8, 8, 1)]
void CSComposite(uint3 dtid : SV_DispatchThreadID) {
    uint2 px = dtid.xy;
    if (px.x >= g_RenderSize.x || px.y >= g_RenderSize.y) return;

    float4 c1 = g_Colortex1.Load(int3(px, 0)), c2 = g_Colortex2.Load(int3(px, 0)), c3 = g_Colortex3.Load(int3(px, 0));
    float  depth = g_DepthTex0.Load(int3(px, 0));
    uint   matFlags = uint(round(c1.a * 255.0));
    float  skySteps = ((g_CacheFlags & TEXEL_CACHE_FLAG_STEPPED_SKY) != 0u) ? g_SkyCloudParams.x : 0.0;
    float  sunsetW  = g_SkyCloudParams.y, cloudSss = g_SkyCloudParams.w;

    if (IsSkyPixel(matFlags, depth)) {
        float3 skyCol = EvaluateSkyWithVanillaCelestialEx(normalize(ReconstructRelPosTexel(px, (g_DepthInverted != 0u) ? 0.001 : 0.999)), c1.rgb, skySteps, sunsetW, cloudSss);
        g_OutColor0[px] = float4((any(isnan(skyCol)) || any(isinf(skyCol))) ? 0.0 : clamp(skyCol, 0.0, 64.0), 0.0);
        g_OutRoughness[px] = 1.0; g_OutSpecHitDist[px] = 0.0;
        return;
    }

    float3 albedo = max(c1.rgb, 0.02), F0 = max(c2.rgb, 0.04);
    float  roughness = clamp(c2.a, 0.02, 1.0);
    float3 emissive = EvalEmissiveSurfaceRadiance(matFlags & MAT_EMISSIVE_TIER_MASK, albedo);
    float3 N = (dot(c3.rgb, c3.rgb) > 1e-6) ? normalize(c3.rgb) : float3(0,1,0);
    float3 relPos = ReconstructRelPosTexel(px, depth), worldPos = g_CameraPos.xyz + relPos, V = normalize(-relPos);
    float  distToCam = length(relPos), outRough = 0.95, outHitDist = 0.0, skyVis = 0.0;
    bool   hasAtlas = HasRealBlockAtlas(), isHand = (matFlags & MAT_FLAG_FIRST_PERSON_HAND) != 0u;
    bool   isTrans = (matFlags & MAT_FLAG_WATER_TRANSMISSIVE) != 0u;
    bool   isGlass = isTrans && (c3.a > 0.02) && (c3.a <= 0.48), isWater = isTrans && (c3.a <= 0.02);
    float3 radiance = 0.0;

    if (isWater) {
        bool fromBelow = (dot(N, V) < 0.0);
        float3 wN = fromBelow ? -N : N;
        float3 F  = F_Schlick(max(dot(wN, V), 0.001), float3(0.02, 0.02, 0.02)) * saturate(g_MaterialParams.y);
        float3 R  = reflect(-V, wN), reflCol = 0.0;
        HitInfo rHit;
        if (TraceClosestHit(relPos + wN * 0.03, R, 0.01, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
            float rSky; reflCol = rHit.albedo * LookupCacheAtWorldHit(g_CameraPos.xyz + rHit.worldPos, rHit.worldNormal, length(rHit.worldPos), rSky) + DecodeHitEmissive(rHit.instanceFlags);
            outHitDist = rHit.t;
        } else {
            reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); outHitDist = 96.0; skyVis = 0.85;
        }
        if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
            float glint = pow(saturate(dot(wN, normalize(V + normalize(g_SunDir.xyz)))), 180.0) * ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z);
            reflCol += g_SunRadiance.rgb * (glint * 1.8);
        }
        float3 T = refract(-V, wN, fromBelow ? 1.333 : (1.0 / 1.333)), transCol = reflCol;
        if (dot(T, T) > 1e-4) {
            T = normalize(T); HitInfo tHit;
            if (TraceClosestHit(relPos - wN * 0.04, T, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, tHit)) {
                float tSky; float3 tIrr = LookupCacheAtWorldHit(g_CameraPos.xyz + tHit.worldPos, tHit.worldNormal, length(tHit.worldPos), tSky);
                skyVis = max(skyVis, tSky);
                float3 absorb = exp(-tHit.t * (float3(0.26, 0.085, 0.048) / max(g_MaterialParams.x, 0.15)));
                transCol = (tHit.albedo * tIrr + DecodeHitEmissive(tHit.instanceFlags)) * absorb + float3(0.015, 0.085, 0.13) * (1.0 - absorb) * (0.25 + 0.75 * max(tSky, 0.2));
            } else { transCol = EvaluateSkyEx(T, true, skySteps, sunsetW, cloudSss); skyVis = 1.0; }
        }
        radiance = ApplyOutdoorFog(lerp(transCol, reflCol, saturate(F.r)), worldPos, distToCam, skyVis);
        outRough = 0.04;
    } else if (isGlass) {
        float3 gN = (dot(N, V) < 0.0) ? -N : N;
        float glassAlpha = saturate((c3.a / 0.45) * g_MaterialParams.z);
        float3 F = F_Schlick(max(dot(gN, V), 0.001), float3(0.04, 0.04, 0.04)), R = reflect(-V, gN), reflCol = 0.0, transCol = 0.0;
        HitInfo rHit, tHit;
        if (TraceClosestHit(relPos + gN * 0.03, R, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
            float rSky; reflCol = rHit.albedo * LookupCacheAtWorldHit(g_CameraPos.xyz + rHit.worldPos, rHit.worldNormal, length(rHit.worldPos), rSky) + DecodeHitEmissive(rHit.instanceFlags); outHitDist = rHit.t;
        } else { reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); outHitDist = 64.0; }
        if (TraceClosestHit(relPos - gN * 0.04, -V, 0.01, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, tHit)) {
            float tSky; transCol = tHit.albedo * LookupCacheAtWorldHit(g_CameraPos.xyz + tHit.worldPos, tHit.worldNormal, length(tHit.worldPos), tSky) + DecodeHitEmissive(tHit.instanceFlags); skyVis = tSky;
        } else { transCol = EvaluateSkyEx(-V, true, skySteps, sunsetW, cloudSss); skyVis = 1.0; }
        float pSky; float3 pIrr = SampleWorldCacheProbe(worldPos, gN, pSky); skyVis = max(skyVis, pSky);
        float3 tint = lerp(float3(1,1,1), saturate(albedo * 1.95 + 0.06), saturate(glassAlpha * 0.92));
        radiance = ApplyOutdoorFog(lerp(transCol * tint, albedo * pIrr, saturate((glassAlpha - 0.65) * 1.10) * 0.25) * (1.0 - F) + reflCol * F, worldPos, distToCam, skyVis);
        outRough = 0.06;
    } else {
        uint packedSlot = g_InTexelSlot.Load(int3(px, 0));
        uint slot = UnpackSlotIndex(packedSlot), lod = UnpackSlotLod(packedSlot);
        float3 irrad = 0.0;
        if (slot != TEXEL_SLOT_INVALID) {
            skyVis = UnpackSkyVis(g_TexelCache[slot].age16_lastFrame16);
            irrad  = FilterTexelCacheBilateral(slot, worldPos, N, lod);
        } else {
            irrad = SampleWorldCacheProbe(isHand ? g_CameraPos.xyz : worldPos, N, skyVis);
            float3 sunDir = normalize(g_SunDir.xyz); float ndotl = saturate(dot(N, sunDir));
            if (ndotl > 0.001 && (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
                float vis = isHand ? (skyVis > 0.15 ? 1.0 : 0.0) : TraceShadowVisibility(relPos + N * 0.03, sunDir, 0.01, 256.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT, hasAtlas);
                irrad += g_SunRadiance.rgb * (ndotl * vis * ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z) * 0.85);
            }
        }
        float3 specRad = 0.0;
        if (!isHand && roughness < 0.25 && distToCam <= 96.0) {
            uint rng = InitRng(px, g_FrameIndex ^ 0x9E3779B9u);
            float3 H = (roughness <= 0.04) ? N : SampleGGXVNDF(V, N, roughness, NextFloat2(rng)), L = reflect(-V, H);
            if (dot(N, L) > 0.001) {
                float3 F = F_Schlick(max(dot(V, H), 0.0), F0); float fadeR = saturate((0.25 - roughness) / 0.12);
                HitInfo hit;
                if (TraceClosestHit(relPos + N * 0.03, L, 0.01, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, hit)) {
                    float hSky; specRad = F * (hit.albedo * LookupCacheAtWorldHit(g_CameraPos.xyz + hit.worldPos, hit.worldNormal, length(hit.worldPos), hSky) + DecodeHitEmissive(hit.instanceFlags)) * fadeR;
                    outHitDist = hit.t; outRough = roughness;
                } else { specRad = F * EvaluateSkyEx(L, true, skySteps, sunsetW, cloudSss) * fadeR; outHitDist = 96.0; outRough = roughness; }
            }
        }
        radiance = albedo * irrad + specRad + emissive;
        if (!isHand) radiance = ApplyOutdoorFog(radiance, worldPos, distToCam, skyVis);
    }

    g_OutColor0[px] = float4((any(isnan(radiance)) || any(isinf(radiance))) ? 0.0 : clamp(radiance, 0.0, 64.0), 1.0);
    g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = outHitDist;
}