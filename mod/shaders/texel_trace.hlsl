#include "texel_key.hlsli"
#include "brdf.hlsli"
#include "ray_helpers.hlsli"
#include "sky.hlsli"

float EvalTreeNodeWeight(LightTreeNode node, float3 worldPos, float3 N) {
    if (node.totalFlux <= 0.0) return 0.0;
    float3 d = clamp(worldPos, node.bboxMin, node.bboxMax) - worldPos;
    float3 toC = 0.5 * (node.bboxMin + node.bboxMax) - worldPos;
    float lenC = length(toC);
    float cosB = (lenC > 1e-4) ? saturate(dot(N, toC / lenC) * 0.5 + 0.5) : 1.0;
    return node.totalFlux * max(cosB, 0.15) * rcp(dot(d, d) + 1.0);
}

bool SampleLightTree(float3 worldPos, float3 N, inout uint rng, out uint outSlot, out float outPdf) {
    outSlot = 0xFFFFFFFFu; outPdf = 1.0;
    if (g_EmissiveLightCount == 0u || g_LightTreeNodes[1u].totalFlux <= 0.0) return false;
    uint idx = 1u; float pdf = 1.0;
    [loop]
    for (uint depth = 0u; depth < 14u; ++depth) {
        uint lC = idx * 2u, rC = lC + 1u;
        float wL = EvalTreeNodeWeight(g_LightTreeNodes[lC], worldPos, N);
        float wR = EvalTreeNodeWeight(g_LightTreeNodes[rC], worldPos, N);
        float wS = wL + wR; if (wS <= 0.0) return false;
        float pL = wL / wS;
        if (NextFloat(rng) < pL) { idx = lC; pdf *= max(pL, 1e-6); } else { idx = rC; pdf *= max(1.0 - pL, 1e-6); }
    }
    LightTreeNode leaf = g_LightTreeNodes[idx];
    if (leaf.lightIndex == 0xFFFFFFFFu || leaf.lightIndex >= g_EmissiveLightCount) return false;
    outSlot = leaf.lightIndex; outPdf = pdf; return true;
}

float3 TraceEmitterVisibilityTexel(EmissiveLight l, float3 originRel, float3 L, float dist, bool hasRealAtlas) {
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
    return ((g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u)
        ? TraceTintedShadowVisibility(originRel, L, 0.01, tMax, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas)
        : TraceShadowVisibility(originRel, L, 0.01, tMax, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas).xxx;
}

float3 EstimateColdHitIrradianceTexel(float3 hWorld, float3 hN, float3 blScale) {
    float3 irr = lerp(g_SkyHorizon.rgb * 0.06, g_SkyZenith.rgb * 0.12 + g_SkyHorizon.rgb * 0.07, saturate(hN.y * 0.5 + 0.5));
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 localSum = 0.0;
            [loop] for (uint b = 0u; b < 2u; ++b) {
                uint bOff = (b == 0u) ? 0u : 192u; uint bCap = (b == 0u) ? 191u : 63u; uint nCell = min(g_LightGridIndices[cBase + bOff], bCap);
                [loop] for (uint k = 0u; k < nCell; ++k) {
                    uint lSlot = g_LightGridIndices[cBase + bOff + 1u + k];
                    if (lSlot >= g_EmissiveLightCount) continue;
                    EmissiveLight cl = g_EmissiveLights[lSlot]; if (cl.radius <= 0.0) continue;
                    float3 toL = cl.position - hWorld; float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                    if (dist >= cl.radius) continue;
                    float nl = saturate(dot(hN, toL / dist)); if (nl <= 0.001) continue;
                    float r2 = dist / max(cl.radius, 0.5); r2 *= r2; float win = saturate(1.0 - r2 * r2);
                    localSum += (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.45) * nl);
                }
            }
            irr += min(localSum * 0.48, float3(2.5, 2.5, 2.5));
        }
    }
    return irr;
}

float3 SampleSoftSunDir(inout uint rng) {
    float3 sunDir = normalize(g_SunDir.xyz);
    float  angRad = clamp(max(g_SunDir.w, 0.048) * max(g_ShadowSoftness, 0.0), 0.002, 0.10);
    float2 xi     = NextFloat2(rng);
    float  r = angRad * sqrt(xi.x), phi = 6.2831853 * xi.y;
    float3 T = normalize(cross((abs(sunDir.y) < 0.99) ? float3(0,1,0) : float3(1,0,0), sunDir));
    return normalize(sunDir + (T * cos(phi) + cross(sunDir, T) * sin(phi)) * r);
}

[numthreads(8, 8, 1)]
void CSTrace(uint3 dtid : SV_DispatchThreadID) {
    uint2 px = dtid.xy;
    if (px.x >= g_RenderSize.x || px.y >= g_RenderSize.y) return;
    uint packedSlot = g_InTexelSlot.Load(int3(px, 0));
    uint slot = UnpackSlotIndex(packedSlot), lod = UnpackSlotLod(packedSlot);
    if (slot == TEXEL_SLOT_INVALID) return;
    float4 c3 = g_Colortex3.Load(int3(px, 0));
    float  depth = g_DepthTex0.Load(int3(px, 0));
    float3 N = (dot(c3.rgb, c3.rgb) > 1e-6) ? normalize(c3.rgb) : float3(0, 1, 0);
    float3 relPos = ReconstructRelPosTexel(px, depth);
    float  distToCam = length(relPos);
    float  nDotV = abs(dot(N, relPos * rcp(max(distToCam, 1e-4))));
    if (UnpackAge(g_TexelCache[slot].age16_lastFrame16) >= 6u && (((px.x ^ px.y) & 1u) != (g_FrameIndex & 1u))) return;
    float3 snappedWorld = SnapToTexelCenter(g_CameraPos.xyz + relPos, DominantFaceIndex(N), lod);
    float3 originRel = (snappedWorld - g_CameraPos.xyz) + N * 0.025;

    uint rng = InitRng(px, g_FrameIndex);
    bool hasRealAtlas = HasRealBlockAtlas(), skyExposed = false;
    float3 irrad = float3(0, 0, 0);

    // 1. Direct Sun / Moon (tinted shadows through stained glass & water)
    if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
        float3 sunDir = SampleSoftSunDir(rng);
        float  ndotl  = saturate(dot(N, sunDir));
        if (ndotl > 0.001) {
            float3 vis = ((g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u && distToCam <= 128.0)
                ? TraceTintedShadowVisibility(originRel, sunDir, 0.01, 512.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas)
                : TraceShadowVisibility(originRel, sunDir, 0.01, 512.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas).xxx;
            if (max(vis.r, max(vis.g, vis.b)) > 0.05) skyExposed = true;
            float cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
            irrad += g_SunRadiance.rgb * vis * (ndotl * cScale);
        }
    }

    // 2. Local Emissives: Deterministic GPU Top-8 Local Grid (0 selection variance) + Unbiased Light Tree Tail
    float3 blScale = g_BlocklightTint.rgb * g_BlocklightTint.w;
    uint topIds[8] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    bool hasTopGrid = (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u);
    if (hasTopGrid) {
        int3 tc = int3(floor((snappedWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            uint bestId[8] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
            float bestSc[8] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
            float3 bestC[8] = { float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0) };
            [loop] for (uint b = 0u; b < 2u; ++b) {
                uint bOff = (b == 0u) ? 0u : 192u;
                uint bCap = (b == 0u) ? 191u : 63u;
                uint nCell = min(g_LightGridIndices[cBase + bOff], bCap);
                [loop] for (uint k = 0u; k < nCell; ++k) {
                uint lSlot = g_LightGridIndices[cBase + bOff + 1u + k];
                if (lSlot >= g_EmissiveLightCount) continue;
                EmissiveLight cl = g_EmissiveLights[lSlot];
                if (cl.radius <= 0.0) continue;
                float3 toL = cl.position - snappedWorld;
                float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                if (dist >= cl.radius) continue;
                float3 L = toL / dist; float nl = saturate(dot(N, L));
                if (nl <= 0.001) continue;
                float r2 = (dist / max(cl.radius, 0.5)); r2 *= r2;
                float win = saturate(1.0 - r2 * r2);
                float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) / (d2 + 0.35) * nl);
                float sc = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                if (sc > bestSc[7]) {
                    bestSc[7] = sc; bestId[7] = lSlot; bestC[7] = contrib;
                    [unroll] for (int s = 6; s >= 0; --s) {
                        if (bestSc[s + 1] > bestSc[s]) {
                            float ts = bestSc[s]; bestSc[s] = bestSc[s + 1]; bestSc[s + 1] = ts;
                            uint ti = bestId[s]; bestId[s] = bestId[s + 1]; bestId[s + 1] = ti;
                            float3 tc3 = bestC[s]; bestC[s] = bestC[s + 1]; bestC[s + 1] = tc3;
                        }
                    }
                }
            }
            }
            [loop] for (uint m = 0u; m < 8u; ++m) {
                uint lSlot = bestId[m];
                if (lSlot == 0xFFFFFFFFu || distToCam > 120.0) break;
                topIds[m] = lSlot;
                EmissiveLight cl = g_EmissiveLights[lSlot];
                float3 toL = cl.position - snappedWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float area = (((cl.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, L) * 3.0);
                float3 jOff = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * area;
                jOff -= N * min(dot(jOff, N), 0.0);
                float3 toS = (cl.position + jOff) - snappedWorld;
                float sDist = length(toS);
                float3 vis = TraceEmitterVisibilityTexel(cl, originRel, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasRealAtlas);
                irrad += bestC[m] * vis;
            }
        }
    }
    uint risCands = (lod >= 1u) ? 8u : 4u, bestSlot = 0xFFFFFFFFu;
    float bestTarget = 0.0, wSum = 0.0;
    float3 bestContrib = 0.0, bestL = float3(0,1,0);
    [loop]
    for (uint c = 0u; c < risCands; ++c) {
        uint cSlot; float cPdf;
        if (SampleLightTree(snappedWorld, N, rng, cSlot, cPdf)) {
            bool inTop = (cSlot == topIds[0] || cSlot == topIds[1] || cSlot == topIds[2] || cSlot == topIds[3] || cSlot == topIds[4] || cSlot == topIds[5] || cSlot == topIds[6] || cSlot == topIds[7]);
            if (!inTop) {
                EmissiveLight cl = g_EmissiveLights[cSlot];
                if (cl.radius > 0.0) {
                    float3 toL = cl.position - snappedWorld;
                    float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                    if (dist < cl.radius) {
                        float3 L = toL / dist; float nl = saturate(dot(N, L));
                        if (nl > 0.001) {
                            float r2 = (dist / max(cl.radius, 0.5)); r2 *= r2;
                            float win = saturate(1.0 - r2 * r2);
                            float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) / (d2 + 0.35) * nl);
                            float pHat = dot(contrib, float3(0.2126, 0.7152, 0.0722)), w = pHat / max(cPdf, 1e-6);
                            wSum += w;
                            if (w > 0.0 && NextFloat(rng) * wSum < w) { bestSlot = cSlot; bestTarget = pHat; bestContrib = contrib; bestL = L; }
                        }
                    }
                }
            }
        }
    }
    if (bestSlot != 0xFFFFFFFFu && bestTarget > 1e-6) {
        EmissiveLight l = g_EmissiveLights[bestSlot];
        if (distToCam <= 96.0) {
            float area = (((l.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, bestL) * 3.0);
            float3 jOff = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * area;
            jOff -= N * min(dot(jOff, N), 0.0);
            float3 toS = (l.position + jOff) - snappedWorld;
            float sDist = length(toS);
            float3 vis = TraceEmitterVisibilityTexel(l, originRel, (sDist > 1e-4) ? (toS / sDist) : bestL, sDist, hasRealAtlas);
            float3 tailIrr = bestContrib * (vis * min((wSum * rcp(float(risCands))) / max(bestTarget, 1e-6), 1.75));
            irrad += min(tailIrr, float3(1.5, 1.5, 1.5));
        }
    }

    // 3. Recursive Multi-Bounce GI + Far Fallback
    if (distToCam <= 64.0) {
        float3 bDir = SampleCosineHemisphere(NextFloat2(rng), N);
        HitInfo hit;
        if (TraceClosestHit(originRel, bDir, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY, hasRealAtlas, hit)) {
            float3 hWorld = g_CameraPos.xyz + hit.worldPos;
            float3 hT = normalize(cross((abs(hit.worldNormal.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), hit.worldNormal));
            float3 hB = cross(hit.worldNormal, hT);
            float2 hJ = (NextFloat2(rng) - 0.5) * 0.28;
            uint hSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hWorld + hT * hJ.x + hB * hJ.y, hit.worldNormal, 2u), g_TableMask, 12u);
            uint hAge = (hSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[hSlot].age16_lastFrame16) : 0u;
            float3 coldIrr = EstimateColdHitIrradianceTexel(hWorld, hit.worldNormal, blScale) + (skyExposed ? (g_SunRadiance.rgb * (saturate(dot(hit.worldNormal, normalize(g_SunDir.xyz))) * ((g_SunRadiance.w < 0.0) ? 0.08 : 0.20))) : float3(0, 0, 0));
            float3 hIrr = (hAge >= 6u) ? UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5) : ((hAge > 0u) ? lerp(coldIrr, UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5), float(hAge) * (1.0 / 6.0)) : coldIrr);
            hIrr = min(hIrr, float3(6.0, 6.0, 6.0));
            uint hMat = (hit.instanceFlags >> 8u) & 0xFFu;
            float3 hEmit = (hMat == 15u) ? float3(2.4, 3.3, 3.4) : ((hMat == 16u) ? float3(3.4, 1.9, 0.85) : float3(0.0, 0.0, 0.0));
            float bLuma = dot(hit.albedo, float3(0.2126, 0.7152, 0.0722));
            float3 bounceAlb = lerp(bLuma.xxx, hit.albedo, 0.55);
            irrad += min((bounceAlb * hIrr + hEmit * 0.30) * clamp(g_MaterialParams.w, 0.0, 1.0), float3(3.5, 3.5, 3.5));
        } else {
            skyExposed = true;
            irrad += min(EvaluateSkyNoCloudsEx(bDir, 0.0, g_SkyCloudParams.y), float3(8.0, 8.0, 8.0));
        }
    } else {
        if (N.y > -0.15) skyExposed = true;
        irrad += lerp(g_SkyHorizon.rgb * 0.30, g_SkyZenith.rgb * 0.52 + g_SkyHorizon.rgb * 0.34, saturate(N.y * 0.5 + 0.5));
    }

    if (any(isnan(irrad)) || any(isinf(irrad))) irrad = 0.0;
    irrad = clamp(irrad, 0.0, TEXEL_MAX_SAMPLE_RADIANCE);
    uint prevCount = 0u;
    InterlockedAdd(g_TexelCache[slot].sampleCount, 1u | (skyExposed ? 0x00010000u : 0u), prevCount);
    if ((prevCount & 0xFFFFu) < TEXEL_MAX_SAMPLES_PER_FRAME) {
        uint3 q = uint3(round(irrad * TEXEL_ACCUM_FIXED_SCALE));
        InterlockedAdd(g_TexelCache[slot].accumR, q.r);
        InterlockedAdd(g_TexelCache[slot].accumG, q.g);
        InterlockedAdd(g_TexelCache[slot].accumB, q.b);
    }
}