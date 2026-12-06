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

float EvalProceduralTexelDetail(float3 worldPos, float3 N) {
    uint face = DominantFaceIndex(N); int3 bp; float2 uv;
    FacePlaneCoords(worldPos, face, bp, uv);
    int2 cell = clamp(int2(floor(uv * 16.0)), int2(0, 0), int2(15, 15));
    uint h = uint(bp.x * 73856093) ^ uint(bp.y * 19349663) ^ uint(bp.z * 83492791) ^ (face * 2654435761u) ^ (uint(cell.x) * 374761393u) ^ (uint(cell.y) * 668265263u);
    h = (h ^ (h >> 13u)) * 1274126177u;
    float grain = float((h ^ (h >> 16u)) & 255u) * (1.0 / 255.0);
    float edge = (cell.x == 0 || cell.x == 15 || cell.y == 0 || cell.y == 15) ? 0.93 : 1.0;
    return (0.90 + grain * 0.20) * edge;
}

float3 TangentJitter(float3 N, inout uint rng, float radius) {
    float3 T = normalize(cross((abs(N.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), N));
    float3 B = cross(N, T);
    float2 j = (NextFloat2(rng) - 0.5) * (2.0 * radius);
    return T * j.x + B * j.y;
}

float3 EstimateColdHitIrradiance(float3 hWorld, float3 hN, float3 blScale) {
    float3 irr = lerp(g_SkyHorizon.rgb * 0.06, g_SkyZenith.rgb * 0.12 + g_SkyHorizon.rgb * 0.07, saturate(hN.y * 0.5 + 0.5));
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 localSum = 0.0;
            [loop] for (uint b = 0u; b < 2u; ++b) {
                uint bOff = (b == 0u) ? 0u : 192u;
                uint bCap = (b == 0u) ? 191u : 63u;
                uint nCell = min(g_LightGridIndices[cBase + bOff], bCap);
                [loop] for (uint k = 0u; k < nCell; ++k) {
                    uint lSlot = g_LightGridIndices[cBase + bOff + 1u + k];
                    if (lSlot >= g_EmissiveLightCount) continue;
                    EmissiveLight cl = g_EmissiveLights[lSlot];
                    if (cl.radius <= 0.0) continue;
                    float3 toL = cl.position - hWorld; float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                    if (dist >= cl.radius) continue;
                    float nl = saturate(dot(hN, toL / dist));
                    if (nl <= 0.001) continue;
                    float r2 = dist / max(cl.radius, 0.5); r2 *= r2; float win = saturate(1.0 - r2 * r2);
                    localSum += (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.45) * nl);
                }
            }
            irr += min(localSum * 0.48, float3(2.5, 2.5, 2.5));
        }
    }
    return irr;
}

float3 EvalVolumetricBlocklight(float3 viewDir, float maxDist, float skyVis, bool hasAtlas, inout uint rng) {
    float nightW = saturate(-g_SunRadiance.w * 5.0 + 0.20);
    float marchDist = min(maxDist, lerp(26.0, 44.0, nightW));
    if (marchDist <= 0.35 || g_LightGridCellSize != 8u || g_LightGridIndexCount != 32768u || g_EmissiveLightCount == 0u) return float3(0, 0, 0);
    float3 blScale = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
    float envSky = (maxDist > 22.0) ? max(skyVis, 0.88) : skyVis;
    float envDensity = lerp(0.0026, 0.0009, envSky * (1.0 - nightW)) * lerp(1.0, 2.35, nightW);
    float segLen = (marchDist - 0.25) * (1.0 / 6.0);
    float3 vol = 0.0;
    [loop] for (uint step = 0u; step < 6u; ++step) {
        float t = 0.25 + (float(step) + NextFloat(rng)) * segLen;
        float3 pRel = viewDir * t;
        float3 pWorld = g_CameraPos.xyz + pRel;
        int3 tc = int3(floor((pWorld - float3(g_LightGridOrigin)) * 0.125));
        if (any(tc < 0) || any(tc >= int3(32, 32, 32))) continue;
        uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
        uint nNear = min(g_LightGridIndices[cBase], 63u);
        uint vSlot = 0xFFFFFFFFu; float vWSum = 0.0, vW = 0.0; float3 vRad = 0.0;
        [loop] for (uint k = 0u; k < nNear; ++k) {
            uint lSlot = g_LightGridIndices[cBase + 1u + k];
            if (lSlot >= g_EmissiveLightCount) continue;
            EmissiveLight cl = g_EmissiveLights[lSlot];
            if (cl.radius <= 0.0) continue;
            float maxR = min(cl.radius, 12.0);
            float3 toL = cl.position - pWorld; float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
            if (dist >= maxR) continue;
            float3 L = toL / dist;
            float cosT = dot(L, viewDir);
            float dHg = max(1.1444 - 0.76 * cosT, 0.05);
            float phase = 0.8556 * rcp(12.5663706 * dHg * sqrt(dHg));
            float rn = dist * rcp(max(maxR, 0.5)); float win = saturate(1.0 - rn * rn);
            float3 scRad = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 1.0) * (0.24 + 0.76 * phase));
            float w = dot(scRad, float3(0.2126, 0.7152, 0.0722));
            if (w <= 0.003) continue;
            vWSum += w;
            if (NextFloat(rng) * vWSum < w) { vSlot = lSlot; vW = w; vRad = scRad; }
        }
        if (vSlot != 0xFFFFFFFFu && vW > 1e-5) {
            EmissiveLight l = g_EmissiveLights[vSlot];
            float3 toL = l.position - pWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
            float clr = ((l.blockTypeId & 0x80000000u) != 0u) ? 0.55 : 0.18;
            float vis = (dist <= clr + 0.05) ? 1.0 : TraceShadowVisibility(pRel, L, 0.02, max(dist - clr, 0.02), RAY_MASK_OPAQUE | RAY_MASK_ENTITY, hasAtlas);
            if (vis > 0.0) {
                float vMult = min(vWSum * rcp(max(vW, 1e-6)), 2.5);
                float distFade = exp(-t * 0.085);
                vol += min(vRad * vMult, float3(1.2, 1.2, 1.2)) * (segLen * envDensity * distFade);
            }
        }
    }
    return min(vol, float3(0.32, 0.32, 0.32));
}

float3 LookupCacheAtWorldHit(float3 hitWorld, float3 hitNormal, float hitDist, out float outSkyVis) {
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
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 blScale = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
            uint bestId[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
            float bestSc[4] = { 0.0, 0.0, 0.0, 0.0 };
            float3 bestC[4] = { float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0) };
            [loop] for (uint b = 0u; b < 2u; ++b) {
                uint bOff = (b == 0u) ? 0u : 192u;
                uint bCap = (b == 0u) ? 191u : 63u;
                uint nCell = min(g_LightGridIndices[cBase + bOff], bCap);
                [loop] for (uint k = 0u; k < nCell; ++k) {
                uint lSlot = g_LightGridIndices[cBase + bOff + 1u + k];
                if (lSlot >= g_EmissiveLightCount) continue;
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
                float sc = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                if (sc > bestSc[3]) {
                    bestSc[3] = sc; bestId[3] = lSlot; bestC[3] = contrib;
                    [unroll] for (int s = 2; s >= 0; --s) {
                        if (bestSc[s + 1] > bestSc[s]) {
                            float ts = bestSc[s]; bestSc[s] = bestSc[s + 1]; bestSc[s + 1] = ts;
                            uint ti = bestId[s]; bestId[s] = bestId[s + 1]; bestId[s + 1] = ti;
                            float3 tc3 = bestC[s]; bestC[s] = bestC[s + 1]; bestC[s + 1] = tc3;
                        }
                    }
                }
            }
            }
            [loop] for (uint m = 0u; m < 4u; ++m) {
                uint lSlot = bestId[m];
                if (lSlot == 0xFFFFFFFFu) break;
                EmissiveLight cl = g_EmissiveLights[lSlot];
                float3 toL = cl.position - hitWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float tMax = max(dist - 0.18, 0.02);
                if ((cl.blockTypeId & 0x80000000u) != 0u) { tMax = max(dist - 0.55, 0.02); }
                float vis = (dist <= 0.25) ? 1.0 : TraceShadowVisibility(hitRel, L, 0.01, tMax, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas);
                irrad += bestC[m] * vis;
            }
        }
    }
    float hSky = saturate(hitNormal.y * 0.5 + 0.5);
    float3 T = normalize(cross((abs(hitNormal.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), hitNormal));
    float3 B = cross(hitNormal, T);
    float3 giSum = 0.0; float giW = 0.0; float skyAcc = 0.0;
    static const float2 kJit[4] = { float2(-0.14,-0.14), float2(0.14,-0.14), float2(-0.14,0.14), float2(0.14,0.14) };
    [unroll] for (uint j = 0u; j < 4u; ++j) {
        float3 jw = hitWorld + T * kJit[j].x + B * kJit[j].y;
        uint s = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(jw, hitNormal, 2u), g_TableMask, 8u);
        if (s != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[s].age16_lastFrame16) > 0u) {
            giSum += min(UnpackRGB9E5(g_TexelCache[s].historyRGB9E5), float3(3.5, 3.5, 3.5));
            skyAcc += UnpackSkyVis(g_TexelCache[s].age16_lastFrame16);
            giW += 1.0;
        }
    }
    outSkyVis = (giW > 0.0) ? max(sunVis, skyAcc * rcp(giW)) : max(sunVis, hSky * 0.25);
    float3 skyAmb = lerp(g_SkyHorizon.rgb * 0.14, g_SkyZenith.rgb * 0.24 + g_SkyHorizon.rgb * 0.14, hSky) * (0.28 + 0.72 * outSkyVis);
    float3 sharcGi = (giW > 0.0) ? (giSum * rcp(giW) * 0.42) : float3(0.0, 0.0, 0.0);
    float3 caveFill = float3(0.024, 0.021, 0.019);
    return irrad + max(skyAmb, sharcGi) + caveFill;
}

float3 SampleWorldCacheProbe(float3 probeWorld, float3 N, out float outSkyVis) {
    int3 baseBlk = int3(floor(probeWorld));
    float3 sum = 0.0; float skySum = 0.0, wSum = 0.0;
    static const int3 kOffs[6] = { int3(0,-2,0), int3(0,-1,0), int3(1,-1,0), int3(-1,-1,0), int3(0,-1,1), int3(0,-1,-1) };
    [loop]
    for (uint i = 0u; i < 6u; ++i) {
        int3 bp = baseBlk + kOffs[i];
        uint s = TexelCacheLookup(g_TexelCache, MakeTexelKey(bp, 2u, uint2(2u, 2u), 2u), g_TableMask, 8u);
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
    float luma = dot(max(irrad, 0.0), float3(0.2126, 0.7152, 0.0722));
    if (luma <= 1e-5) return irrad;
    float r = luma * rcp(1.0 + luma);
    float lv = max(g_BayerLevels, 3.0);
    float p = pow(r, 0.45);
    float d = (kBayer4x4[(bi.y << 2u) | bi.x] - 0.5) * rcp(lv);
    float q = min(pow(floor(saturate(p + d) * lv + 0.5) * rcp(lv), 1.0 / 0.45), 0.995);
    float lq = q * rcp(max(1.0 - q, 0.005));
    return irrad * (lq * rcp(luma));
}

float EvalTreeNodeWeightPT(LightTreeNode node, float3 worldPos, float3 N) {
    if (node.totalFlux <= 0.0) return 0.0;
    float3 d = clamp(worldPos, node.bboxMin, node.bboxMax) - worldPos;
    float3 toC = 0.5 * (node.bboxMin + node.bboxMax) - worldPos;
    float lenC = length(toC);
    float cosB = (lenC > 1e-4) ? saturate(dot(N, toC / lenC) * 0.5 + 0.5) : 1.0;
    return node.totalFlux * max(cosB, 0.15) * rcp(dot(d, d) + 1.0);
}
bool SampleLightTreePT(float3 worldPos, float3 N, inout uint rng, out uint outSlot, out float outPdf) {
    outSlot = 0xFFFFFFFFu; outPdf = 1.0;
    if (g_EmissiveLightCount == 0u || g_LightTreeNodes[1u].totalFlux <= 0.0) return false;
    uint idx = 1u; float pdf = 1.0;
    [loop]
    for (uint depth = 0u; depth < 14u; ++depth) {
        uint lC = idx * 2u, rC = lC + 1u;
        float wL = EvalTreeNodeWeightPT(g_LightTreeNodes[lC], worldPos, N);
        float wR = EvalTreeNodeWeightPT(g_LightTreeNodes[rC], worldPos, N);
        float wS = wL + wR; if (wS <= 0.0) return false;
        float pL = wL / wS;
        if (NextFloat(rng) < pL) { idx = lC; pdf *= max(pL, 1e-6); } else { idx = rC; pdf *= max(1.0 - pL, 1e-6); }
    }
    LightTreeNode leaf = g_LightTreeNodes[idx];
    if (leaf.lightIndex == 0xFFFFFFFFu || leaf.lightIndex >= g_EmissiveLightCount) return false;
    outSlot = leaf.lightIndex; outPdf = pdf; return true;
}
float3 SampleSoftSunDirPT(inout uint rng) {
    float3 sunDir = normalize(g_SunDir.xyz);
    float  angRad = clamp(max(g_SunDir.w, 0.048) * max(g_ShadowSoftness, 0.0), 0.002, 0.10);
    float2 xi     = NextFloat2(rng);
    float  r = angRad * sqrt(xi.x), phi = 6.2831853 * xi.y;
    float3 T = normalize(cross((abs(sunDir.y) < 0.99) ? float3(0,1,0) : float3(1,0,0), sunDir));
    return normalize(sunDir + (T * cos(phi) + cross(sunDir, T) * sin(phi)) * r);
}
float3 TraceEmitterVisPT(EmissiveLight l, float3 originRel, float3 L, float dist, bool hasAtlas) {
    if (dist <= 0.19) return float3(1.0, 1.0, 1.0);
    float tMax = max(dist - 0.14, 0.02);
    if ((l.blockTypeId & 0x80000000u) != 0u) {
        float3 bMin = (l.position - g_CameraPos.xyz) - 0.51, bMax = (l.position - g_CameraPos.xyz) + 0.51;
        float3 invD = rcp(select(abs(L) > 1e-6, L, float3(1e-6, 1e-6, 1e-6)));
        float3 tS   = min((bMin - originRel) * invD, (bMax - originRel) * invD);
        float  tEnt = max(tS.x, max(tS.y, tS.z));
        if (tEnt <= 0.03) return float3(1.0, 1.0, 1.0);
        tMax = min(tMax, max(tEnt - 0.015, 0.02));
    }
    uint mask = RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY;
    return ((g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u)
        ? TraceTintedShadowVisibility(originRel, L, 0.01, tMax, mask, hasAtlas)
        : TraceShadowVisibility(originRel, L, 0.01, tMax, mask, hasAtlas).xxx;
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
    float nightMist = saturate((-g_SunRadiance.w - 0.02) / 0.14) * outdoor;
    if (nightMist > 0.01) {
        float nm = smoothstep(18.0, 145.0, distToCam) * 0.52 * nightMist;
        fog = max(fog, nm);
        fogCol = lerp(fogCol, float3(0.009, 0.016, 0.032), 0.55 * nightMist);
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

    uint pxIdx = px.y * g_RenderSize.x + px.x;
    DIReservoir outRes; outRes.lightIndex = 0xFFFFFFFFu; outRes.targetPdf = 0.0; outRes.weightSum = 0.0; outRes.M = 0.0; outRes.hitPos = float3(0,0,0); outRes.rngState = 0u;
    if (IsSkyPixel(matFlags, depth)) {
        float3 skyDir = normalize(ReconstructRelPosTexel(px, (g_DepthInverted != 0u) ? 0.001 : 0.999));
        float3 skyCol = EvaluateSkyWithVanillaCelestialEx(skyDir, c1.rgb, skySteps, sunsetW, cloudSss);
        uint skyVolRng = InitRng(px, g_FrameIndex ^ 0x9E3779B9u);
        skyCol += EvalVolumetricBlocklight(skyDir, 26.0, 1.0, HasRealBlockAtlas(), skyVolRng);
        g_OutColor0[px] = float4((any(isnan(skyCol)) || any(isinf(skyCol))) ? 0.0 : clamp(skyCol, 0.0, 64.0), 0.0);
        g_OutRoughness[px] = 1.0; g_OutSpecHitDist[px] = 0.0; g_CurrReservoirs[pxIdx] = outRes;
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
        float ndotv = max(dot(wN, V), 0.001);
        float3 F  = F_Schlick(ndotv, float3(0.02, 0.02, 0.02)) * saturate(g_MaterialParams.y);
        float3 R  = reflect(-V, wN), reflCol = 0.0;
        HitInfo rHit; float rDist = 96.0, tDist = 64.0;
        if (TraceClosestHit(relPos + wN * 0.03, R, 0.01, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
            float3 rw = g_CameraPos.xyz + rHit.worldPos; float rSky;
            float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProceduralTexelDetail(rw, rHit.worldNormal));
            reflCol = rAlb * LookupCacheAtWorldHit(rw, rHit.worldNormal, length(rHit.worldPos), rSky) + DecodeHitEmissive(rHit.instanceFlags);
            rDist = rHit.t; skyVis = max(skyVis, rSky);
        } else {
            reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); skyVis = 0.90;
        }
        if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
            float glint = pow(saturate(dot(wN, normalize(V + normalize(g_SunDir.xyz)))), 180.0) * ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z);
            reflCol += g_SunRadiance.rgb * (glint * 1.8);
        }
        float3 T = refract(-V, wN, fromBelow ? 1.333 : (1.0 / 1.333)), transCol = reflCol;
        if (dot(T, T) > 1e-4) {
            T = normalize(T); HitInfo tHit;
            float clarity = clamp(g_MaterialParams.x, 0.25, 2.5);
            float daySun = saturate(g_SunRadiance.w * 3.5 + 0.15);
            float3 sigmaT = float3(0.95, 0.44, 0.30) * rcp(clarity);
            if (TraceClosestHit(relPos - wN * 0.04, T, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, tHit)) {
                float3 tw = g_CameraPos.xyz + tHit.worldPos; float tSky;
                float3 tAlb = hasAtlas ? tHit.albedo : (tHit.albedo * EvalProceduralTexelDetail(tw, tHit.worldNormal));
                float3 tIrr = LookupCacheAtWorldHit(tw, tHit.worldNormal, length(tHit.worldPos), tSky);
                float pSky; float3 surfIrr = SampleWorldCacheProbe(worldPos, wN, pSky);
                skyVis = max(skyVis, max(tSky, pSky)); tDist = tHit.t;
                float outdoorCtx = saturate(max(pSky, tSky));
                float3 absorb = exp(-tHit.t * sigmaT * lerp(0.70, 1.15, outdoorCtx));
                float3 deepTint = lerp(float3(0.012, 0.032, 0.046), float3(0.022, 0.072, 0.095), daySun);
                float3 bodyLight = (g_SkyHorizon.rgb * 0.35 + g_SkyZenith.rgb * 0.45 + g_SunRadiance.rgb * (0.28 * daySun)) * outdoorCtx + surfIrr * 0.22;
                float3 inScatter = deepTint * max(bodyLight, float3(0.015, 0.020, 0.025));
                transCol = (tAlb * tIrr + DecodeHitEmissive(tHit.instanceFlags)) * absorb + inScatter * (1.0 - absorb);
            } else {
                float3 deepTint = float3(0.018, 0.062, 0.088);
                transCol = fromBelow ? EvaluateSkyEx(T, true, skySteps, sunsetW, cloudSss) : (deepTint * max(g_SkyHorizon.rgb * 0.4 + g_SkyZenith.rgb * 0.5, float3(0.03, 0.04, 0.05)));
                skyVis = 1.0;
            }
        }
        float omv = 1.0 - ndotv; float omv2 = omv * omv;
        float reflW = saturate(F.r + (omv2 * omv2) * 0.22 * saturate(g_MaterialParams.y));
        outHitDist = lerp(tDist, rDist, saturate(reflW * 2.5));
        radiance = ApplyOutdoorFog(lerp(transCol, reflCol, reflW), worldPos, distToCam, skyVis);
        outRough = 0.04;
    } else if (isGlass) {
        float3 gN = (dot(N, V) < 0.0) ? -N : N;
        float glassAlpha = saturate((c3.a / 0.45) * g_MaterialParams.z);
        float3 F = F_Schlick(max(dot(gN, V), 0.001), float3(0.04, 0.04, 0.04)), R = reflect(-V, gN), reflCol = 0.0, transCol = 0.0;
        HitInfo rHit, tHit; float rDist = 64.0, tDist = 96.0;
        if (TraceClosestHit(relPos + gN * 0.03, R, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
            float3 rw = g_CameraPos.xyz + rHit.worldPos; float rSky;
            float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProceduralTexelDetail(rw, rHit.worldNormal));
            reflCol = rAlb * LookupCacheAtWorldHit(rw, rHit.worldNormal, length(rHit.worldPos), rSky) + DecodeHitEmissive(rHit.instanceFlags); rDist = rHit.t;
        } else { reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); }
        if (TraceClosestHit(relPos - gN * 0.04, -V, 0.01, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, tHit)) {
            float3 tw = g_CameraPos.xyz + tHit.worldPos; float tSky;
            float3 tAlb = hasAtlas ? tHit.albedo : (tHit.albedo * EvalProceduralTexelDetail(tw, tHit.worldNormal));
            transCol = tAlb * LookupCacheAtWorldHit(tw, tHit.worldNormal, length(tHit.worldPos), tSky) + DecodeHitEmissive(tHit.instanceFlags); skyVis = tSky; tDist = tHit.t;
        } else { transCol = EvaluateSkyEx(-V, true, skySteps, sunsetW, cloudSss); skyVis = 1.0; }
        float pSky; float3 pIrr = max(SampleWorldCacheProbe(worldPos, gN, pSky), float3(0.06, 0.055, 0.05)); skyVis = max(skyVis, pSky);
        float frameW = saturate((glassAlpha - 0.52) * 1.65);
        float3 tint = lerp(float3(1,1,1), saturate(albedo * 1.75 + 0.12), saturate(glassAlpha * 0.78));
        radiance = ApplyOutdoorFog(lerp(transCol * tint, albedo * pIrr, frameW * 0.62) * (1.0 - F) + reflCol * F, worldPos, distToCam, skyVis);
        outHitDist = lerp(tDist, rDist, saturate(F.r * 3.0));
        outRough = 0.06;
    } else {
        outRough = roughness;
        float3 irrad = 0.0;
        float3 specRad = 0.0;
        if (isHand) {
            irrad = SampleWorldCacheProbe(g_CameraPos.xyz, N, skyVis);
            float3 sunDir = normalize(g_SunDir.xyz); float ndotl = saturate(dot(N, sunDir));
            if (ndotl > 0.001 && (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
                float vis = (skyVis > 0.15) ? 1.0 : 0.0;
                irrad += g_SunRadiance.rgb * (ndotl * vis * ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z) * 0.85);
            }
        } else {
            bool isFoliage = (matFlags & MAT_FLAG_FOLIAGE_CUTOUT) != 0u;
            if (dot(N, V) < 0.0) N = -N;
            float bias = max(0.025, distToCam * 0.0008 + distToCam * distToCam * 0.000015);
            float3 rayOrigin = relPos + N * bias + V * max(0.012, distToCam * 0.0004);
            float3 shadeWorld = g_CameraPos.xyz + rayOrigin;
            float3 directOrigin = rayOrigin;
            float3 directWorld  = shadeWorld;
            if (!isFoliage && c3.a <= 0.5 && distToCam <= 72.0) {
                float3 snapW = SnapToTexelCenter(worldPos, DominantFaceIndex(N), 0u);
                float3 snapDelta = snapW - worldPos;
                float  snapLenSq = dot(snapDelta, snapDelta);
                if (snapLenSq > 0.001024) snapW = worldPos + snapDelta * (0.032 * rsqrt(snapLenSq));
                float3 camPull = V * max(0.010, distToCam * 0.0003);
                directWorld  = snapW + N * bias + camPull;
                directOrigin = (snapW - g_CameraPos.xyz) + N * bias + camPull;
            }
            uint rng = InitRng(px, g_FrameIndex);
            bool skyExposed = false;
            uint sunMask = isFoliage ? (RAY_MASK_OPAQUE | RAY_MASK_ENTITY) : (RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY);
            if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
                float3 sunDir = SampleSoftSunDirPT(rng);
                float  ndotl  = dot(N, sunDir);
                float  cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
                if (ndotl > 0.001 || isFoliage) {
                    float3 vis = ((g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u && distToCam <= 128.0)
                        ? TraceTintedShadowVisibility(directOrigin, sunDir, 0.002, 512.0, sunMask, hasAtlas)
                        : TraceShadowVisibility(directOrigin, sunDir, 0.002, 512.0, sunMask, hasAtlas).xxx;
                    if (max(vis.r, max(vis.g, vis.b)) > 0.05) skyExposed = true;
                    if (ndotl > 0.001) irrad += g_SunRadiance.rgb * vis * (ndotl * cScale);
                    if (isFoliage) {
                        float backWrap = saturate(-ndotl * 0.65 + 0.35);
                        float viewSun  = saturate(dot(-V, sunDir));
                        float sssW     = 0.24 * backWrap + 0.42 * (viewSun * viewSun * viewSun);
                        irrad += g_SunRadiance.rgb * vis * (sssW * cScale);
                    }
                }
            }
            float3 blScale = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
            bool inGrid = false;
            bool cellOverflow = false;
            uint topIds[8] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
            uint risSlot = 0xFFFFFFFFu; float risWSum = 0.0, risTarget = 0.0, risM = 0.0; float3 risContrib = 0.0;
            if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
                int3 tc = int3(floor((directWorld - float3(g_LightGridOrigin)) * 0.125));
                if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
                    inGrid = true;
                    uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
                    float bestSc[8] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
                    float3 bestC[8] = { float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0) };
                    [loop] for (uint b = 0u; b < 2u; ++b) {
                        uint bOff = (b == 0u) ? 0u : 192u;
                        uint bCap = (b == 0u) ? 191u : 63u;
                        uint rawCell = g_LightGridIndices[cBase + bOff];
                        if (rawCell > bCap) cellOverflow = true;
                        uint nCell = min(rawCell, bCap);
                        [loop] for (uint k = 0u; k < nCell; ++k) {
                            uint lSlot = g_LightGridIndices[cBase + bOff + 1u + k];
                            if (lSlot >= g_EmissiveLightCount) continue;
                            EmissiveLight cl = g_EmissiveLights[lSlot];
                            if (cl.radius <= 0.0) continue;
                            float3 toL = cl.position - directWorld;
                            float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                            if (dist >= cl.radius) continue;
                            float3 L = toL / dist; float nl = saturate(dot(N, L));
                            if (nl <= 0.001) continue;
                            float r2 = dist * rcp(max(cl.radius, 0.5)); r2 *= r2; float win = saturate(1.0 - r2 * r2); float fall = (win * win) * rcp(d2 + 0.35);
                            float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * (fall * nl);
                            float sc = dot(max(contrib, float3(0.0, 0.0, 0.0)), float3(0.2126, 0.7152, 0.0722)); if (sc <= 1e-5) continue;
                            uint evSlot = lSlot; float evSc = sc; float3 evC = contrib;
                            if (sc > bestSc[7]) {
                                evSlot = topIds[7]; evSc = bestSc[7]; evC = bestC[7];
                                bestSc[7] = sc; topIds[7] = lSlot; bestC[7] = contrib;
                                [unroll] for (int s = 6; s >= 0; --s) {
                                    if (bestSc[s + 1] > bestSc[s]) {
                                        float ts = bestSc[s]; bestSc[s] = bestSc[s + 1]; bestSc[s + 1] = ts;
                                        uint ti = topIds[s]; topIds[s] = topIds[s + 1]; topIds[s + 1] = ti;
                                        float3 tc3 = bestC[s]; bestC[s] = bestC[s + 1]; bestC[s + 1] = tc3;
                                    }
                                }
                            }
                            if (evSlot != 0xFFFFFFFFu && evSc > 0.0) {
                                risWSum += evSc;
                                if (NextFloat(rng) * risWSum < evSc) { risSlot = evSlot; risTarget = evSc; risContrib = evC; }
                            }
                        }
                    }
                    if (risSlot != 0xFFFFFFFFu) risM = 1.0;
                    [loop] for (uint m = 0u; m < 8u; ++m) {
                        uint lSlot = topIds[m];
                        if (lSlot == 0xFFFFFFFFu) break;
                        EmissiveLight cl = g_EmissiveLights[lSlot];
                        float3 toL = cl.position - directWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                        float area = (((cl.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, L) * 3.0);
                        float3 jOff = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * area;
                        jOff -= N * min(dot(jOff, N), 0.0);
                        float3 toS = (cl.position + jOff) - directWorld;
                        float sDist = length(toS);
                        float3 vis = TraceEmitterVisPT(cl, directOrigin, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasAtlas);
                        irrad += bestC[m] * vis;
                    }
                }
            }
            if (!inGrid || cellOverflow) {
                uint treeN = inGrid ? 4u : 6u;
                float treeWSum = 0.0; uint tSlot = 0xFFFFFFFFu; float tTarget = 0.0; float3 tContrib = 0.0;
                [loop] for (uint c = 0u; c < treeN; ++c) {
                    uint cSlot; float cPdf;
                    if (SampleLightTreePT(directWorld, N, rng, cSlot, cPdf)) {
                        if (inGrid && (cSlot == topIds[0] || cSlot == topIds[1] || cSlot == topIds[2] || cSlot == topIds[3] || cSlot == topIds[4] || cSlot == topIds[5] || cSlot == topIds[6] || cSlot == topIds[7])) continue;
                        EmissiveLight cl = g_EmissiveLights[cSlot];
                        if (cl.radius > 0.0) {
                            float3 toL = cl.position - directWorld; float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                            if (dist < cl.radius) {
                                float3 L = toL / dist; float nl = saturate(dot(N, L));
                                if (nl > 0.001) {
                                    float r2 = (dist / max(cl.radius, 0.5)); r2 *= r2; float win = saturate(1.0 - r2 * r2);
                                    float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) / (d2 + 0.35) * nl);
                                    float pHat = dot(contrib, float3(0.2126, 0.7152, 0.0722)), w = pHat / max(cPdf, 1e-6);
                                    treeWSum += w;
                                    if (w > 0.0 && NextFloat(rng) * treeWSum < w) { tSlot = cSlot; tTarget = pHat; tContrib = contrib; }
                                }
                            }
                        }
                    }
                }
                if (tSlot != 0xFFFFFFFFu && tTarget > 1e-6) {
                    float tw = treeWSum * rcp(float(treeN));
                    risWSum += tw; risM += 1.0;
                    if (NextFloat(rng) * risWSum < tw) { risSlot = tSlot; risTarget = tTarget; risContrib = tContrib; }
                }
            }
            if (g_EmissiveLightCount > 0u) {
                float4 prevClip = mul(float4(worldPos - g_PrevCameraPos.xyz, 1.0), g_PrevViewProj);
                if (prevClip.w > 1e-4) {
                    float2 prevUv = (prevClip.xy / prevClip.w) * 0.5 + 0.5;
                    if (all(prevUv >= 0.0) && all(prevUv < 1.0)) {
                        int2 basePrev = int2(prevUv * float2(g_RenderSize));
                        int rot = int(g_FrameIndex & 3u);
                        int2 tapOff[3] = { int2(0, 0), (rot == 0) ? int2(3, 1) : ((rot == 1) ? int2(-3, 1) : ((rot == 2) ? int2(1, -3) : int2(-1, 3))), (rot == 0) ? int2(-2, -3) : ((rot == 1) ? int2(2, -3) : ((rot == 2) ? int2(-3, 2) : int2(3, -2))) };
                        [unroll] for (uint t = 0u; t < 3u; ++t) {
                            int2 qPx = clamp(basePrev + tapOff[t], int2(0, 0), int2(g_RenderSize) - 1);
                            DIReservoir prevR = g_PrevReservoirs[uint(qPx.y) * g_RenderSize.x + uint(qPx.x)];
                            bool inTop8 = (prevR.lightIndex == topIds[0] || prevR.lightIndex == topIds[1] || prevR.lightIndex == topIds[2] || prevR.lightIndex == topIds[3] || prevR.lightIndex == topIds[4] || prevR.lightIndex == topIds[5] || prevR.lightIndex == topIds[6] || prevR.lightIndex == topIds[7]);
                            float3 dHit = prevR.hitPos - directWorld;
                            float hitTolSq = max(0.25, distToCam * distToCam * 0.0014);
                            if (!inTop8 && prevR.lightIndex < g_EmissiveLightCount && prevR.M > 0.0 && prevR.weightSum > 0.0 && prevR.targetPdf > 1e-6 && dot(dHit, dHit) < hitTolSq) {
                                EmissiveLight pl = g_EmissiveLights[prevR.lightIndex];
                                if (pl.radius > 0.0) {
                                    float3 toL = pl.position - directWorld; float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                                    if (dist < pl.radius) {
                                        float3 L = toL / dist; float nl = saturate(dot(N, L));
                                        if (nl > 0.001) {
                                            float r2 = (dist / max(pl.radius, 0.5)); r2 *= r2; float win = saturate(1.0 - r2 * r2);
                                            float3 pContrib = (pl.radiance * blScale * GetBlocklightGroupScale(pl.blockTypeId)) * ((win * win) / (d2 + 0.35) * nl);
                                            float pHat = dot(pContrib, float3(0.2126, 0.7152, 0.0722));
                                            if (pHat > 0.002) {
                                                float prevM = min(prevR.M, (t == 0u) ? 16.0 : 4.0);
                                                float prevAvgW = min(prevR.weightSum * rcp(max(prevR.M * prevR.targetPdf, 1e-6)), 6.0);
                                                float prevW = pHat * prevAvgW * prevM;
                                                risWSum += prevW; risM += prevM;
                                                if (NextFloat(rng) * risWSum < prevW) { risSlot = prevR.lightIndex; risTarget = pHat; risContrib = pContrib; }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            float3 stochIrr = 0.0;
            if (risSlot != 0xFFFFFFFFu && risTarget > 1e-6 && risM > 0.0) {
                EmissiveLight l = g_EmissiveLights[risSlot];
                float3 toL = l.position - directWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float area = (((l.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, L) * 3.0);
                float3 jOff = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * area;
                jOff -= N * min(dot(jOff, N), 0.0);
                float3 toS = (l.position + jOff) - directWorld;
                float sDist = length(toS);
                float3 vis = TraceEmitterVisPT(l, directOrigin, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasAtlas);
                if (max(vis.r, max(vis.g, vis.b)) > 0.01) {
                    float tailMult = min(risWSum * rcp(max(risM * risTarget, 1e-6)), 6.0);
                    float tailFade = saturate(1.0 - max(distToCam - 72.0, 0.0) * 0.025);
                    stochIrr += min(risContrib * (vis * tailMult * tailFade), float3(3.5, 3.5, 3.5));
                    outRes.lightIndex = risSlot; outRes.targetPdf = risTarget; outRes.weightSum = min(risWSum, risM * risTarget * 6.0); outRes.M = min(risM, 20.0); outRes.hitPos = directWorld; outRes.rngState = rng;
                }
            }
            float3 bDir = SampleCosineHemisphere(NextFloat2(rng), N);
            HitInfo giHit;
            float giMaxT = (distToCam <= 64.0) ? 64.0 : 40.0;
            if (TraceClosestHit(rayOrigin, bDir, 0.002, giMaxT, RAY_MASK_OPAQUE | RAY_MASK_ENTITY, hasAtlas, giHit)) {
                float3 hWorld = g_CameraPos.xyz + giHit.worldPos;
                float3 jWorld = hWorld + TangentJitter(giHit.worldNormal, rng, 0.035);
                uint hSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(jWorld, giHit.worldNormal, 2u), g_TableMask, 12u);
                uint hAge = (hSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[hSlot].age16_lastFrame16) : 0u;
                float3 hIrr = (hAge >= 6u) ? UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5) : ((hAge > 0u) ? lerp(EstimateColdHitIrradiance(hWorld, giHit.worldNormal, blScale), UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5), float(hAge) * (1.0 / 6.0)) : EstimateColdHitIrradiance(hWorld, giHit.worldNormal, blScale));
                hIrr = min(hIrr, float3(3.0, 3.0, 3.0));
                float bLuma = dot(giHit.albedo, float3(0.2126, 0.7152, 0.0722));
                float3 bounceAlb = lerp(bLuma.xxx, giHit.albedo, 0.55);
                stochIrr += min((bounceAlb * hIrr + DecodeHitEmissive(giHit.instanceFlags) * 0.10) * clamp(g_MaterialParams.w, 0.0, 1.0), float3(2.2, 2.2, 2.2));
            } else {
                skyExposed = true;
                stochIrr += min(EvaluateSkyNoCloudsEx(bDir, 0.0, g_SkyCloudParams.y), float3(4.5, 4.5, 4.5));
            }
            uint packedSlot = g_InTexelSlot.Load(int3(px, 0));
            uint slot = UnpackSlotIndex(packedSlot);
            uint slotAge = (slot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[slot].age16_lastFrame16) : 0u;
            skyVis = (slotAge > 0u) ? UnpackSkyVis(g_TexelCache[slot].age16_lastFrame16) : (skyExposed ? 1.0 : 0.0);
            if (slotAge >= 4u) {
                float cLum = dot(UnpackRGB9E5(g_TexelCache[slot].historyRGB9E5), float3(0.2126, 0.7152, 0.0722));
                float sLum = dot(stochIrr, float3(0.2126, 0.7152, 0.0722));
                float boilCap = max(cLum * 1.8 + 0.65, 2.0);
                if (sLum > boilCap) stochIrr *= (boilCap + (sLum - boilCap) * 0.20) * rcp(max(sLum, 1e-4));
            }
            if (skyVis > 0.30 && g_SunRadiance.w > 0.0) {
                float3 skyFloor = lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, saturate(N.y * 0.5 + 0.5)) * (0.14 * skyVis);
                stochIrr = max(stochIrr, skyFloor);
            }
            irrad += stochIrr;
            if ((g_CacheFlags & TEXEL_CACHE_FLAG_BAYER_BLEND) != 0u) {
                irrad = ApplyTexelLockedBayerLightingCrush(irrad, directWorld, N, 0u);
            }
            if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4 && skyExposed && roughness < 0.72) {
                float3 sL = normalize(g_SunDir.xyz);
                float ndlS = saturate(dot(N, sL));
                if (ndlS > 0.001) {
                    float3 H = normalize(V + sL);
                    float ndh = saturate(dot(N, H));
                    float a = max(roughness * roughness, 0.025);
                    float a2 = a * a;
                    float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                    float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                    float3 F = F_Schlick(saturate(dot(V, H)), F0);
                    float cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
                    specRad += min(F * (D * 0.22 * ndlS), float3(2.0, 2.0, 2.0)) * g_SunRadiance.rgb * cScale;
                }
            }
            if (roughness < 0.52 && distToCam <= 96.0) {
                float3 H = (roughness <= 0.04) ? N : SampleGGXVNDF(V, N, roughness, NextFloat2(rng)), L = reflect(-V, H);
                if (dot(N, L) > 0.001) {
                    float3 F = F_Schlick(max(dot(V, H), 0.0), F0); float fadeR = saturate((0.52 - roughness) / 0.22);
                    HitInfo hit;
                    if (TraceClosestHit(rayOrigin, L, 0.01, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, hit)) {
                        float hSky; specRad += F * (hit.albedo * LookupCacheAtWorldHit(g_CameraPos.xyz + hit.worldPos, hit.worldNormal, length(hit.worldPos), hSky) + DecodeHitEmissive(hit.instanceFlags)) * fadeR;
                        outHitDist = hit.t;
                    } else { specRad += F * EvaluateSkyEx(L, true, skySteps, sunsetW, cloudSss) * fadeR; outHitDist = 96.0; }
                }
            }
        }
        radiance = albedo * irrad + specRad + emissive;
        if (!isHand) radiance = ApplyOutdoorFog(radiance, worldPos, distToCam, skyVis);
    }

    if (!isHand) {
        uint volRng = InitRng(px, g_FrameIndex ^ 0x9E3779B9u);
        radiance += EvalVolumetricBlocklight(-V, distToCam, skyVis, hasAtlas, volRng);
    }
    g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), 1.0);
    g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = outHitDist;

    g_CurrReservoirs[pxIdx] = outRes;
}
