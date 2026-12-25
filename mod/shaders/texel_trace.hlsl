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
    return TraceEmitterBlockVis(l, originRel, L, dist, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas, true);
}

float3 ClampHueSafeT(float3 c, float maxPeak) {
    float pk = max(c.r, max(c.g, c.b));
    return (pk > maxPeak) ? (c * (maxPeak * rcp(pk))) : c;
}

float3 EstimateColdHitIrradianceTexel(float3 hWorld, float3 hN, float3 blScale, bool hasRealAtlas) {
    // Pure DXR GI: real direct sun check + local emitters for unwarmed SHaRC hits (zero fake indoor sky leaks)
    float3 irr = float3(0.004, 0.004, 0.004);
    if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
        float3 sunDir = normalize(g_SunDir.xyz);
        float  ndlS   = saturate(dot(hN, sunDir));
        if (ndlS > 0.001) {
            float3 hRel = (hWorld - g_CameraPos.xyz) + hN * 0.04;
            float  sVis = TraceShadowVisibility(hRel, sunDir, 0.01, 256.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas);
            float  cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
            irr += g_SunRadiance.rgb * (ndlS * sVis * cScale);
        }
    }
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 localSum = 0.0;
            [loop] for (uint b = 0u; b < 2u; ++b) {
                uint bOff = (b == 0u) ? 0u : 192u; uint bCap = (b == 0u) ? 24u : 8u; uint nCell = min(g_LightGridIndices[cBase + bOff], bCap);
                [loop] for (uint k = 0u; k < nCell; ++k) {
                    uint lSlot = g_LightGridIndices[cBase + bOff + 1u + k];
                    if (lSlot >= g_EmissiveLightCount) continue;
                    EmissiveLight cl = g_EmissiveLights[lSlot]; if (cl.radius <= 0.0) continue;
                    float3 toL = cl.position - hWorld; float d2 = dot(toL, toL);
                    if (d2 >= cl.radius * cl.radius) continue;
                    float ndlRaw = dot(hN, toL); if (ndlRaw <= 0.0) continue;
                    float invDist = rsqrt(max(d2, 1e-6));
                    float nl = saturate(ndlRaw * invDist);
                    float r2 = d2 * rcp(max(cl.radius * cl.radius, 0.25)); float win = saturate(1.0 - r2 * r2);
                    localSum += (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.55) * nl);
                }
            }
            irr += ClampHueSafeT(localSum * 0.55, 3.2);
        }
    }
    return irr;
}

float3 ProbeOrEstimateFoliageBackIrradianceTexel(float3 hWorld, float3 hN, float3 blScale, bool hasRealAtlas) {
    float3 backN = -hN;
    uint bSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hWorld, backN, 2u), g_TableMask, 12u);
    uint bAge  = (bSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[bSlot].age16_lastFrame16) : 0u;
    float3 backIrr = (bAge >= 4u)
        ? UnpackRGB9E5(g_TexelCache[bSlot].historyRGB9E5)
        : EstimateColdHitIrradianceTexel(hWorld, backN, blScale, hasRealAtlas);

    if (hN.y < 0.7) {
        float3 upN = float3(0.0, 1.0, 0.0);
        uint uSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hWorld, upN, 2u), g_TableMask, 12u);
        uint uAge  = (uSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[uSlot].age16_lastFrame16) : 0u;
        float3 upIrr = (uAge >= 4u)
            ? UnpackRGB9E5(g_TexelCache[uSlot].historyRGB9E5)
            : EstimateColdHitIrradianceTexel(hWorld, upN, blScale, hasRealAtlas);
        backIrr = max(backIrr, upIrr);
    }
    return backIrr;
}

float3 SampleSoftSunDir(inout uint rng) {
    float3 sunDir = normalize(g_SunDir.xyz);
    float  angRad = clamp(max(g_SunDir.w, 0.048) * max(g_ShadowSoftness, 0.0), 0.002, 0.10);
    float2 xi     = NextFloat2(rng);
    float  r = angRad * sqrt(xi.x), phi = 6.2831853 * xi.y;
    float3 T = normalize(cross((abs(sunDir.y) < 0.99) ? float3(0,1,0) : float3(1,0,0), sunDir));
    return normalize(sunDir + (T * cos(phi) + cross(sunDir, T) * sin(phi)) * r);
}

[numthreads(64, 1, 1)]
void CSTrace(uint3 dtid : SV_DispatchThreadID) {
    uint workIdx   = dtid.x;
    uint workCount = g_SharcWorkList[SHARC_WORK_COUNT_IDX].x;
    if (workIdx >= workCount) return;

    uint2 item = g_SharcWorkList[workIdx];
    uint  slot = UnpackSlotIndex(item.x);
    uint  lod  = UnpackSlotLod(item.x);
    uint2 px   = uint2(item.y & 0xFFFFu, (item.y >> 16u) & 0xFFFFu);
    if (slot == TEXEL_SLOT_INVALID || px.x >= g_RenderSize.x || px.y >= g_RenderSize.y) return;
    float4 c3 = g_Colortex3.Load(int3(px, 0));
    float  depth = g_DepthTex0.Load(int3(px, 0));
    float3 N = (dot(c3.rgb, c3.rgb) > 1e-6) ? normalize(c3.rgb) : float3(0, 1, 0);
    float3 absN = abs(N);
    float3 geoN = N;
    if (max(absN.x, max(absN.y, absN.z)) > 0.78) {
        uint fIdx = DominantFaceIndex(N);
        geoN = (fIdx == 0u) ? float3( 1.0,  0.0,  0.0)
             : (fIdx == 1u) ? float3(-1.0,  0.0,  0.0)
             : (fIdx == 2u) ? float3( 0.0,  1.0,  0.0)
             : (fIdx == 3u) ? float3( 0.0, -1.0,  0.0)
             : (fIdx == 4u) ? float3( 0.0,  0.0,  1.0)
                            : float3( 0.0,  0.0, -1.0);
    }
    float3 relPos = ReconstructRelPosTexel(px, depth);
    float  distToCam = length(relPos);
    float3 worldPos  = g_CameraPos.xyz + relPos;
    bool   isRtCoarseGi = IsWorldTexelRTMode() && (lod == 6u);
    bool   isFineRt     = IsWorldTexelRTMode() && (lod != 7u) && (lod != 6u);
    uint   effLod       = (lod >= 6u) ? 2u : lod;
    float3 rawSnap      = isFineRt ? SnapToRtTexelCenter(worldPos, DominantFaceIndex(geoN), effLod) : SnapToTexelCenter(worldPos, DominantFaceIndex(geoN), effLod);
    // Tangent-plane snap only: never jump along geoN on half-slabs or D24 depth quantization seams
    float3 snapDelta = rawSnap - worldPos;
    snapDelta -= geoN * dot(snapDelta, geoN);
    float3 snappedWorld = worldPos + snapDelta;
    float  tBias = max(0.020, distToCam * 0.0009 + distToCam * distToCam * 0.000018);
    if (isFineRt && GetWorldTexelResTier() >= 2u && effLod == 1u) {
        uint qIdx = g_FrameIndex & 3u;
        float3 qU = (abs(geoN.x) > 0.5) ? float3(0,0,1) : float3(1,0,0);
        float3 qV = (abs(geoN.y) > 0.5) ? float3(0,0,1) : float3(0,1,0);
        float qOffU = ((qIdx & 1u) != 0u) ? 0.015625 : -0.015625;
        float qOffV = ((qIdx & 2u) != 0u) ? 0.015625 : -0.015625;
        snappedWorld += qU * qOffU + qV * qOffV;
    }
    float3 originRel = (snappedWorld - g_CameraPos.xyz) + geoN * tBias;

    uint rng = InitRng(uint2(slot & 0xFFFFu, (slot >> 16u) & 0xFFFFu), g_FrameIndex);
    bool hasRealAtlas = HasRealBlockAtlas(), skyExposed = false;
    float3 irrad = float3(0, 0, 0);

    if (isRtCoarseGi) {
        float3 blScaleG = g_BlocklightTint.rgb * g_BlocklightTint.w;
        float3 giAcc    = float3(0.0, 0.0, 0.0);
        if (distToCam <= 64.0) {
            uint curGiAge = UnpackAge(g_TexelCache[slot].age16_lastFrame16);
            uint nGiRays  = (curGiAge < 2u) ? 4u : 2u;
            float giChrG  = clamp(g_ArtColorA.x, 1.0, 2.2);
            float3 gT = normalize(cross((abs(geoN.y) < 0.99) ? float3(0,1,0) : float3(1,0,0), geoN));
            float3 gB = cross(geoN, gT);
            float  phiBase = NextFloat(rng) * (6.2831853 / float(nGiRays));
            [loop] for (uint gr = 0u; gr < nGiRays; ++gr) {
                float u1  = (float(gr) + 0.15 + 0.70 * NextFloat(rng)) / float(nGiRays);
                float phi = phiBase + (float(gr) + 0.5) * (6.2831853 / float(nGiRays));
                float rr  = sqrt(saturate(u1));
                float3 bDir = normalize(gT * (rr * cos(phi)) + gB * (rr * sin(phi)) + geoN * sqrt(saturate(1.0 - u1)));
                HitInfo hit;
                if (TraceClosestHitOpaque(originRel, bDir, 0.01, 44.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas, hit)) {
                    float3 hWorld = g_CameraPos.xyz + hit.worldPos;
                    uint hSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hWorld, hit.worldNormal, 2u), g_TableMask, 10u);
                    uint hAge  = (hSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[hSlot].age16_lastFrame16) : 0u;
                    float3 hIrr = (hAge >= 4u) ? UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5) : ClampHueSafeT(EstimateColdHitIrradianceTexel(hWorld, hit.worldNormal, blScaleG, hasRealAtlas), 8.0);
                    if (hAge > 0u && hAge < 4u) hIrr = lerp(hIrr, UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5), float(hAge) * 0.25);
                    uint hMat = (hit.instanceFlags >> 8u) & 0xFFu;
                    float3 hEmit = (hMat == 15u) ? float3(2.4,3.3,3.4) : (hMat == 16u) ? float3(3.4,1.9,0.85) : (hMat == 17u) ? float3(4.8,1.8,0.25) : (hMat == 18u) ? float3(0.25,2.8,3.0) : (hMat == 19u) ? float3(2.8,0.45,3.6) : (hMat == 20u) ? float3(3.2,0.15,0.12) : float3(0,0,0);
                    float bLuma = dot(hit.albedo, float3(0.2126, 0.7152, 0.0722));
                    float3 bounceAlb = clamp(lerp(bLuma.xxx, hit.albedo, giChrG), 0.02, 0.99);
                    giAcc += ClampHueSafeT((bounceAlb * hIrr + hEmit * 0.28) * clamp(g_MaterialParams.w, 0.0, 2.5), 24.0);
                } else {
                    skyExposed = true;
                    giAcc += min(EvaluateSkyNoCloudsEx(bDir, 0.0, g_SkyCloudParams.y), float3(12.0, 12.0, 12.0));
                }
            }
            giAcc *= rcp(float(nGiRays));
        } else {
            if (geoN.y > -0.15) skyExposed = true;
            giAcc = lerp(g_SkyHorizon.rgb * 0.30, g_SkyZenith.rgb * 0.52 + g_SkyHorizon.rgb * 0.34, saturate(geoN.y * 0.5 + 0.5));
        }
        if (any(isnan(giAcc)) || any(isinf(giAcc))) giAcc = 0.0;
        giAcc = ClampHueSafeT(max(giAcc, 0.0), TEXEL_MAX_SAMPLE_RADIANCE);
        uint3 qG = uint3(round(giAcc * TEXEL_ACCUM_FIXED_SCALE));
        g_TexelCache[slot].accumR = qG.r; g_TexelCache[slot].accumG = qG.g; g_TexelCache[slot].accumB = qG.b;
        g_TexelCache[slot].sampleCount = 1u | (skyExposed ? 0x00010000u : 0u);
        return;
    }
    // 1. Direct Sun / Moon (tinted shadows within 64m for secondary GI)
    uint dimIdT = uint(round(g_BiomeSkyHorizonTint.w));
    bool isEndFlashT = (dimIdT == 2u) && (g_EndFlashDirAndIntensity.w > 0.005);
    if (isEndFlashT || ((dimIdT == 0u) && ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4))) {
        float3 sunDir = isEndFlashT ? normalize(g_EndFlashDirAndIntensity.xyz) : (isFineRt ? normalize(g_SunDir.xyz) : SampleSoftSunDir(rng));
        float3 dirRad = isEndFlashT ? (g_EndFlashColorAndPhase.rgb * (g_EndFlashDirAndIntensity.w * 1.45)) : g_SunRadiance.rgb;
        float  ndotl  = saturate(dot(isFineRt ? geoN : N, sunDir));
        if (ndotl > 0.001) {
            float3 vis = ((g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u && distToCam <= 64.0)
                ? TraceTintedShadowVisibility(originRel, sunDir, 0.01, 256.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas)
                : TraceShadowVisibility(originRel, sunDir, 0.01, 256.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas).xxx;
            if (!isEndFlashT && dimIdT == 0u && max(vis.r, max(vis.g, vis.b)) > 0.05) {
                vis *= EvaluateCloudShadowFactor(snappedWorld, sunDir);
            }
            if (max(vis.r, max(vis.g, vis.b)) > 0.05) skyExposed = true;
            float cScale = isEndFlashT ? 1.0 : ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z);
            irrad += dirRad * vis * (ndotl * cScale);
        }
    }

    // 2. Local Emissives: Top-2 opaque-shadowed local grid + 1 RIS cell tail (feeds 2nd-bounce diffuse GI only)
    float3 blScale = g_BlocklightTint.rgb * g_BlocklightTint.w;
    uint topIds[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    bool hasTopGrid = (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u);
    bool cellOverflow = false;
    bool inGrid = false;
    if (hasTopGrid) {
        int3 tc = int3(floor((snappedWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            inGrid = true;
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            uint bestId[8] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
            float bestSc[8] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
            float3 bestC[8] = { float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0) };
            uint tailSlot = 0xFFFFFFFFu; float tailWSum = 0.0, tailTarget = 0.0; float3 tailC = 0.0;
            float3 evalN = isFineRt ? geoN : N;
            uint kLimit = isFineRt ? 8u : 2u;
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
                    float3 toL = cl.position - snappedWorld;
                    float d2 = dot(toL, toL);
                    if (d2 >= cl.radius * cl.radius) continue;
                    float ndlRaw = dot(evalN, toL);
                    if (ndlRaw <= 0.0) continue;
                    float invDist = rsqrt(max(d2, 1e-6));
                    float nl = saturate(ndlRaw * invDist);
                    float r2 = d2 * rcp(max(cl.radius * cl.radius, 0.25));
                    float win = saturate(1.0 - r2 * r2);
                    float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.55) * nl);
                    float sc = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                    uint evSlot = lSlot; float evSc = sc; float3 evC = contrib;
                    uint lastK = kLimit - 1u;
                    if (sc > bestSc[lastK]) {
                        evSlot = bestId[lastK]; evSc = bestSc[lastK]; evC = bestC[lastK];
                        bestSc[lastK] = sc; bestId[lastK] = lSlot; bestC[lastK] = contrib;
                        [loop] for (uint s = lastK; s > 0u; --s) {
                            if (bestSc[s] > bestSc[s - 1u]) {
                                float ts = bestSc[s - 1u]; bestSc[s - 1u] = bestSc[s]; bestSc[s] = ts;
                                uint ti = bestId[s - 1u]; bestId[s - 1u] = bestId[s]; bestId[s] = ti;
                                float3 tc3 = bestC[s - 1u]; bestC[s - 1u] = bestC[s]; bestC[s] = tc3;
                            } else break;
                        }
                    }
                    if (!isFineRt && evSlot != 0xFFFFFFFFu && evSc > 0.002) {
                        tailWSum += evSc;
                        if (NextFloat(rng) * tailWSum < evSc) { tailSlot = evSlot; tailTarget = evSc; tailC = evC; }
                    }
                }
            }
            [loop] for (uint m = 0u; m < kLimit; ++m) {
                uint lSlot = bestId[m];
                if (lSlot == 0xFFFFFFFFu || distToCam > 88.0) break;
                if (m < 4u) topIds[m] = lSlot;
                EmissiveLight cl = g_EmissiveLights[lSlot];
                float3 toL = cl.position - snappedWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float3 vis = (isFineRt && m < 4u) ? TraceEmitterVisibilityTexel(cl, originRel, L, dist, hasRealAtlas) : TraceEmitterBlockOpaqueVis(cl, originRel, L, dist, RAY_MASK_OPAQUE | RAY_MASK_ENTITY).xxx;
                irrad += bestC[m] * vis;
            }
            if (!isFineRt && tailSlot != 0xFFFFFFFFu && tailTarget > 1e-5 && distToCam <= 72.0) {
                EmissiveLight cl = g_EmissiveLights[tailSlot];
                float3 toL = cl.position - snappedWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float vis = TraceEmitterBlockOpaqueVis(cl, originRel, L, dist, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
                irrad += ClampHueSafeT(tailC * (vis * min(tailWSum * rcp(tailTarget), 8.0)), 3.0);
            }
        }
    }
    // Only walk the 14-level Light Tree if outside the lossless grid or the cell overflowed!
    if (!isFineRt && (!inGrid || cellOverflow)) {
        uint risCands = 3u, bestSlot = 0xFFFFFFFFu;
        float bestTarget = 0.0, wSum = 0.0;
        float3 bestContrib = 0.0, bestL = float3(0,1,0);
        [loop]
        for (uint c = 0u; c < risCands; ++c) {
            uint cSlot; float cPdf;
            if (SampleLightTree(snappedWorld, N, rng, cSlot, cPdf)) {
                bool inTop = (cSlot == topIds[0] || cSlot == topIds[1] || cSlot == topIds[2] || cSlot == topIds[3]);
                if (!inTop) {
                    EmissiveLight cl = g_EmissiveLights[cSlot];
                    if (cl.radius > 0.0) {
                        float3 toL = cl.position - snappedWorld;
                        float d2 = dot(toL, toL);
                        if (d2 < cl.radius * cl.radius) {
                            float ndlRaw = dot(N, toL);
                            if (ndlRaw > 0.0) {
                                float invDist = rsqrt(max(d2, 1e-6));
                                float3 L = toL * invDist; float nl = saturate(ndlRaw * invDist);
                                float r2 = d2 * rcp(max(cl.radius * cl.radius, 0.25));
                                float win = saturate(1.0 - r2 * r2);
                                float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.55) * nl);
                                float pHat = dot(contrib, float3(0.2126, 0.7152, 0.0722)), w = pHat * rcp(max(cPdf, 1e-6));
                                wSum += w;
                                if (w > 0.0 && NextFloat(rng) * wSum < w) { bestSlot = cSlot; bestTarget = pHat; bestContrib = contrib; bestL = L; }
                            }
                        }
                    }
                }
            }
        }
        if (bestSlot != 0xFFFFFFFFu && bestTarget > 1e-6 && distToCam <= 80.0) {
            EmissiveLight l = g_EmissiveLights[bestSlot];
            float3 toL = l.position - snappedWorld; float dist = length(toL);
            float vis = TraceEmitterBlockOpaqueVis(l, originRel, bestL, dist, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
            float3 tailIrr = bestContrib * (vis * min((wSum * rcp(float(risCands))) * rcp(max(bestTarget, 1e-6)), 2.5));
            irrad += ClampHueSafeT(tailIrr, 2.0);
        }
    }

    // 3. Recursive Multi-Bounce GI + Far Fallback (skipped on fine RT direct cells; runs in 4x4 coarse GI)
    if (!isFineRt) {
    if (distToCam <= 64.0) {
        float3 bDir = SampleCosineHemisphere(NextFloat2(rng), N);
        if (dot(bDir, geoN) < 0.04) bDir = SampleCosineHemisphere(NextFloat2(rng), geoN);
        HitInfo hit;
        if (TraceClosestHitOpaque(originRel, bDir, 0.01, 48.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasRealAtlas, hit)) {
            float3 hWorld = g_CameraPos.xyz + hit.worldPos;
            float3 hT = normalize(cross((abs(hit.worldNormal.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), hit.worldNormal));
            float3 hB = cross(hit.worldNormal, hT);
            float2 hJ = (NextFloat2(rng) - 0.5) * 0.28;
            uint hSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(hWorld + hT * hJ.x + hB * hJ.y, hit.worldNormal, 2u), g_TableMask, 12u);
            uint hAge = (hSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[hSlot].age16_lastFrame16) : 0u;
            float3 hIrr;
            if (hAge >= 6u) {
                hIrr = UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5);
            } else {
                float3 coldIrr = ClampHueSafeT(EstimateColdHitIrradianceTexel(hWorld, hit.worldNormal, blScale, hasRealAtlas), 12.0); // cold-hit firefly guard ONLY
                hIrr = (hAge > 0u) ? lerp(coldIrr, UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5), float(hAge) * (1.0 / 6.0)) : coldIrr;
            }
            if (IsFoliageMaterial(hit.instanceFlags)) {
                float3 backIrr = ProbeOrEstimateFoliageBackIrradianceTexel(hWorld, hit.worldNormal, blScale, hasRealAtlas);
                hIrr = max(hIrr, hIrr * 0.65 + backIrr * 0.55);
            }
            uint hMat = (hit.instanceFlags >> 8u) & 0xFFu;
            float3 hEmit = (hMat == 15u) ? float3(2.4, 3.3, 3.4)
                         : (hMat == 16u) ? float3(3.4, 1.9, 0.85)
                         : (hMat == 17u) ? float3(4.8, 1.8, 0.25)
                         : (hMat == 18u) ? float3(0.25, 2.8, 3.0)
                         : (hMat == 19u) ? float3(2.8, 0.45, 3.6)
                         : (hMat == 20u) ? float3(3.2, 0.15, 0.12)
                                         : float3(0.0, 0.0, 0.0);
            float bLuma = dot(hit.albedo, float3(0.2126, 0.7152, 0.0722));
            float  giChrT    = isFineRt ? clamp(g_ArtColorA.x, 1.0, 2.2) : 1.22;
            float3 bounceAlb = clamp(lerp(bLuma.xxx, hit.albedo, giChrT), 0.02, 0.99);
            irrad += ClampHueSafeT((bounceAlb * hIrr + hEmit * 0.30) * clamp(g_MaterialParams.w, 0.0, 2.5), 40.0);
        } else {
            skyExposed = true;
            irrad += min(EvaluateSkyNoCloudsEx(bDir, 0.0, g_SkyCloudParams.y), float3(16.0, 16.0, 16.0));
        }
    } else {
        if (N.y > -0.15) skyExposed = true;
        irrad += lerp(g_SkyHorizon.rgb * 0.30, g_SkyZenith.rgb * 0.52 + g_SkyHorizon.rgb * 0.34, saturate(N.y * 0.5 + 0.5));
    }
    }

    if (any(isnan(irrad)) || any(isinf(irrad))) irrad = 0.0;
    irrad = ClampHueSafeT(max(irrad, 0.0), TEXEL_MAX_SAMPLE_RADIANCE);
    uint3 q = uint3(round(irrad * TEXEL_ACCUM_FIXED_SCALE));
    g_TexelCache[slot].accumR      = q.r;
    g_TexelCache[slot].accumG      = q.g;
    g_TexelCache[slot].accumB      = q.b;
    g_TexelCache[slot].sampleCount = 1u | (skyExposed ? 0x00010000u : 0u);
}