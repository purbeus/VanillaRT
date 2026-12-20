#ifndef VANILLART_RESTIR_DI_HLSLI
#define VANILLART_RESTIR_DI_HLSLI

#include "contract_abi.hlsli"
#include "brdf.hlsli"
#include "ray_helpers.hlsli"

static const uint  kHardLightCount = 4u;   // Top-4 deterministic + 1 RIS inside local Light Grid cell
static const uint  kMaxCellScan    = 64u; // CONTRACT.md Â§4.4: max lights per 8x8x8 world cell
static const float kMaxTemporalM   = 12.0; // CONTRACT.md Â§4.4: clamp ONLY M, never W

float EvalLightTreeNodeWeight(LightTreeNode node, float3 worldPos, float3 N) {
    if (node.totalFlux <= 0.0) return 0.0;
    float3 d   = max(max(node.bboxMin - worldPos, worldPos - node.bboxMax), 0.0);
    // Reject boxes completely behind the surface normal plane (with 0.5-block margin for grazing)
    float3 bestCorner = float3(
        (N.x >= 0.0) ? node.bboxMax.x : node.bboxMin.x,
        (N.y >= 0.0) ? node.bboxMax.y : node.bboxMin.y,
        (N.z >= 0.0) ? node.bboxMax.z : node.bboxMin.z
    );
    float side = dot(bestCorner - worldPos, N);
    float hemi = (side < -0.25) ? 0.02 : 1.0;
    return node.totalFlux * hemi * rcp(dot(d, d) + 1.0);
}

uint4 LoadTop4Lights(float3 absPos) {
    int3 gridMin = int3(floor(g_CameraPos.xyz * 0.125)) * 8 - 128;
    int3 cell    = int3(floor((absPos - float3(gridMin)) * 0.125));
    if (all(cell >= 0) && all(cell < 32)) {
        uint cellIdx = (uint)cell.x + (uint)cell.y * 32u + (uint)cell.z * 1024u;
        IrradianceCacheEntry e = g_IrradianceCache[cellIdx];
        return uint4(e.keyLo, e.keyHi, e.lastFrame, e.sampleCount);
    }
    return uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);
}

bool IsInTop4(uint idx, uint4 top4) {
    return (idx == top4.x) || (idx == top4.y) || (idx == top4.z) || (idx == top4.w);
}

bool SampleLightTree(float3 worldPos, float3 N, inout uint rng, out uint outLightIdx, out float outPdf) {
    outLightIdx = 0xFFFFFFFFu;
    outPdf      = 0.0;
    LightTreeNode root = g_LightTreeNodes[1u];
    if (root.totalFlux <= 0.0) return false;

    uint  nodeIdx = 1u;
    float pdf     = 1.0;
    [unroll] for (uint depth = 0u; depth < 14u; ++depth) {
        uint leftIdx  = nodeIdx * 2u;
        uint rightIdx = leftIdx + 1u;
        float wL = EvalLightTreeNodeWeight(g_LightTreeNodes[leftIdx],  worldPos, N);
        float wR = EvalLightTreeNodeWeight(g_LightTreeNodes[rightIdx], worldPos, N);
        float wSum = wL + wR;
        if (wSum <= 0.0) return false;

        float pL = wL * rcp(wSum);
        if (NextFloat(rng) < pL) {
            nodeIdx = leftIdx;
            pdf    *= pL;
        } else {
            nodeIdx = rightIdx;
            pdf    *= (1.0 - pL);
        }
    }

    LightTreeNode leaf = g_LightTreeNodes[nodeIdx];
    if (leaf.lightIndex >= g_EmissiveLightCount || leaf.totalFlux <= 0.0) return false;
    outLightIdx = leaf.lightIndex;
    outPdf      = max(pdf, 1e-4);
    return true;
}

float EvalEmissiveTargetPdf(
    EmissiveLight light,
    float3        relPos,
    float3        N,
    float3        V,
    float3        albedo,
    float3        F0,
    float         roughness,
    out float3    outContrib
) {
    outContrib = 0.0;
    if (light.radius <= 0.0) {
        return 0.0;
    }
    float3 lightRelPos = light.position - g_CameraPos.xyz;
    float3 toLight     = lightRelPos - relPos;
    float  distSq      = dot(toLight, toLight);
    float  maxR        = max(light.radius, 0.5);
    float  maxRSq      = maxR * maxR;
    if (distSq > maxRSq || distSq < 1e-5) {
        return 0.0;
    }

    float  invDist = rsqrt(distSq);
    float3 L       = toLight * invDist;
    float  NdotL   = dot(N, L);
    if (NdotL <= 0.0) {
        return 0.0;
    }

    float r2    = distSq * rcp(maxRSq);
    float win   = saturate(1.0 - r2 * r2);
    float atten = (win * win) * rcp(distSq + 0.35);
    float3 brdf = EvalCookTorranceBRDF(albedo, F0, roughness, N, V, L);

    outContrib = light.radiance * atten * brdf;
    return Luminance(outContrib);
}

float EvalEmissiveLambertPdf(EmissiveLight light, float3 relPos, float3 N) {
    if (light.radius <= 0.0) return 0.0;
    float3 toLight = (light.position - g_CameraPos.xyz) - relPos;
    float  distSq  = dot(toLight, toLight);
    float  maxR    = max(light.radius, 0.5);
    float  maxRSq  = maxR * maxR;
    if (distSq > maxRSq || distSq < 1e-5) return 0.0;
    float  invDist = rsqrt(distSq);
    float  NdotL   = dot(N, toLight * invDist);
    if (NdotL <= 0.0) return 0.0;
    float r2    = distSq * rcp(maxRSq);
    float win   = saturate(1.0 - r2 * r2);
    float atten = (win * win) * rcp(distSq + 0.35);
    return Luminance(light.radiance) * (atten * NdotL);
}

void UpdateReservoir(
    inout DIReservoir r,
    uint              lightIdx,
    float             targetPdf,
    float             weight,
    float3            hitPos,
    inout uint        rng
) {
    r.weightSum += weight;
    r.M         += 1.0;
    if (r.weightSum > 0.0 && NextFloat(rng) * r.weightSum <= weight) {
        r.lightIndex = lightIdx;
        r.targetPdf  = targetPdf;
        r.hitPos     = hitPos;
    }
}

float3 TraceEmitterVisibility(EmissiveLight sel, float3 rayOrigin, bool hasRealAtlas, inout uint rng) {
    bool   solidEmitter = (sel.blockTypeId & 0x80000000u) != 0u;
    float3 center       = sel.position - g_CameraPos.xyz;
    float3 toCenter     = center - rayOrigin;
    float  centerDistSq = max(dot(toCenter, toCenter), 1e-10);
    float3 centerDir    = toCenter * rsqrt(centerDistSq);

    float2 u     = NextFloat2(rng);
    float  diskR = (solidEmitter ? 0.10 : 0.035) * sqrt(u.x);
    float  sPhi, cPhi;
    sincos(2.0 * PI * u.y, sPhi, cPhi);
    float3 T, B;
    BuildONB(centerDir, T, B);
    float3 offset = (T * cPhi + B * sPhi) * diskR;
    if (solidEmitter) {
        offset = clamp(offset, -0.42, 0.42);
    }
    float3 target = center + offset;

    float3 toLight = target - rayOrigin;
    float  distSq  = max(dot(toLight, toLight), 1e-10);
    float  invDist = rsqrt(distSq);
    float  dist    = rcp(invDist);
    float3 L       = toLight * invDist;

    float tMax;
    if (solidEmitter) {
        float3 safeL = float3(
            abs(L.x) > 1e-6 ? L.x : (L.x >= 0.0 ? 1e-6 : -1e-6),
            abs(L.y) > 1e-6 ? L.y : (L.y >= 0.0 ? 1e-6 : -1e-6),
            abs(L.z) > 1e-6 ? L.z : (L.z >= 0.0 ? 1e-6 : -1e-6)
        );
        float3 invL   = rcp(safeL);
        float3 t0     = (center - 0.51 - rayOrigin) * invL;
        float3 t1     = (center + 0.51 - rayOrigin) * invL;
        float3 tNear  = min(t0, t1);
        float  tEnter = max(max(tNear.x, tNear.y), tNear.z);
        if (tEnter <= 0.03) {
            return 1.0;
        }
        tMax = max(tEnter - 0.015, 0.02);
    } else {
        const float selfClear = 0.14;
        if (dist <= selfClear + 0.05) {
            return 1.0;
        }
        tMax = max(dist - selfClear, 0.02);
    }

    return TraceTintedShadowVisibility(
        rayOrigin,
        L,
        0.01,
        tMax,
        RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY,
        hasRealAtlas
    );
}

float3 EvaluateReSTIRDI(
    uint2      px,
    uint2      renderSize,
    float3     relPos,
    float3     rayOrigin,
    float3     N,
    float3     V,
    float3     albedo,
    float3     F0,
    float      roughness,
    float2     motionVec,
    bool       hasRealAtlas,
    inout uint rng
) {
    uint pixelIdx = px.y * renderSize.x + px.x;

    DIReservoir r = (DIReservoir)0;
    r.lightIndex  = 0xFFFFFFFFu;
    r.hitPos      = relPos;
    r.rngState    = rng;

    if (g_EmissiveLightCount == 0u || (g_Flags & FEATURE_FLAG_RESTIR) == 0u) {
        g_CurrReservoirs[pixelIdx] = r;
        return 0.0;
    }

    if (g_EmissiveLightCount == 0u || g_LightGridIndexCount == 0u) {
        g_CurrReservoirs[pixelIdx] = r;
        return 0.0;
    }

    bool   farNoShadow   = (dot(relPos, relPos) > 3136.0); // > 56 blocks: keep lit, skip shadow rays
    float3 finalRadiance = 0.0;
    float3 absPos        = rayOrigin + g_CameraPos.xyz;
    uint4  top4          = LoadTop4Lights(absPos);

    // 0) Deterministic Top-4 local lights (zero variance, restores original wall/ceiling stability)
    uint topArr[4] = { top4.x, top4.y, top4.z, top4.w };
    [unroll] for (uint ti = 0u; ti < 4u; ++ti) {
        uint lIdx = topArr[ti];
        if (lIdx < g_EmissiveLightCount) {
            EmissiveLight sel = g_EmissiveLights[lIdx];
            float3 contrib;
            float  pHat = EvalEmissiveTargetPdf(sel, relPos, N, V, albedo, F0, roughness, contrib);
            if (pHat > 1e-6) {
                float3 vis = farNoShadow ? 1.0 : TraceEmitterVisibility(sel, rayOrigin, hasRealAtlas, rng);
                finalRadiance += contrib * vis;
            }
        }
    }

    // 1) GPU Light Tree importance sampling for remaining tail lights (skips Top-4, zero cell seams)
    [unroll] for (uint s = 0u; s < 16u; ++s) {
        uint  candIdx;
        float treePdf;
        if (SampleLightTree(absPos, N, rng, candIdx, treePdf)) {
            if (!IsInTop4(candIdx, top4)) {
                float pHat = EvalEmissiveLambertPdf(g_EmissiveLights[candIdx], relPos, N);
                if (pHat > 1e-6) {
                    UpdateReservoir(r, candIdx, pHat, pHat * rcp(treePdf), relPos, rng);
                }
            }
        }
    }
    if (r.targetPdf > 1e-6 && r.M > 0.0) {
        r.weightSum = (r.weightSum * (1.0 / 16.0)) * rcp(r.targetPdf);
        r.M         = 1.0;
    } else {
        r.weightSum  = 0.0;
        r.M          = 0.0;
        r.lightIndex = 0xFFFFFFFFu;
    }

    if (true) {
        // RTXDI-style initial visibility check: discard blocked initial candidate BEFORE temporal merge
        if (!farNoShadow && r.lightIndex < g_EmissiveLightCount && r.weightSum > 0.0) {
            float3 initVis = TraceEmitterVisibility(g_EmissiveLights[r.lightIndex], rayOrigin, hasRealAtlas, rng);
            if (max(initVis.r, max(initVis.g, initVis.b)) <= 0.05) {
                r.weightSum  = 0.0;
                r.M          = 0.0;
                r.lightIndex = 0xFFFFFFFFu;
            }
        }

        // 1) Lightweight temporal reuse ONLY (M <= 6.0, tight 0.25 distSq — no spatial blobs, no ghosting)
        if ((g_Flags & FEATURE_FLAG_RESET_RESERVOIRS) == 0u) {
            float2 currUv = (float2(px) + 0.5) / float2(renderSize);
            float2 prevUv = currUv + motionVec;
            if (all(prevUv >= 0.0) && all(prevUv < 1.0)) {
                int2 prevCenter = clamp((int2)(prevUv * float2(renderSize)), int2(0, 0), int2(renderSize) - 1);
                uint prevIdx0   = (uint)prevCenter.y * renderSize.x + (uint)prevCenter.x;
                DIReservoir prevR0 = g_PrevReservoirs[prevIdx0];
                float3 prevRel0 = prevR0.hitPos + (g_PrevCameraPos.xyz - g_CameraPos.xyz);
                float3 dP0      = prevRel0 - relPos;

                if (prevR0.lightIndex < g_EmissiveLightCount && !IsInTop4(prevR0.lightIndex, top4) &&
                    prevR0.M > 0.0 &&
                    dot(dP0, dP0) < 0.25 &&
                    g_EmissiveLights[prevR0.lightIndex].radius > 0.0) {

                    float prevM0    = min(prevR0.M, 6.0);
                    float currPHat0 = EvalEmissiveLambertPdf(g_EmissiveLights[prevR0.lightIndex], relPos, N);
                    DIReservoir tempC = (DIReservoir)0;
                    tempC.lightIndex  = 0xFFFFFFFFu;
                    tempC.hitPos      = relPos;
                    tempC.rngState    = rng;

                    float wCurr  = r.targetPdf * r.weightSum * r.M;
                    float mTotal = r.M + prevM0;
                    if (r.lightIndex < g_EmissiveLightCount && wCurr > 0.0) {
                        UpdateReservoir(tempC, r.lightIndex, r.targetPdf, wCurr, relPos, rng);
                    }
                    if (currPHat0 > 1e-6) {
                        float wPrev0 = currPHat0 * prevR0.weightSum * prevM0;
                        UpdateReservoir(tempC, prevR0.lightIndex, currPHat0, wPrev0, relPos, rng);
                    }
                    if (tempC.targetPdf > 1e-6 && mTotal > 0.0) {
                        tempC.weightSum = (tempC.weightSum * rcp(mTotal)) * rcp(tempC.targetPdf);
                        tempC.M         = min(mTotal, 6.0);
                        r = tempC;
                    }
                }
            }
        }

        // Shade Sample 1 (lightweight temporal reservoir r)
        float3 rad1 = 0.0;
        if (r.lightIndex < g_EmissiveLightCount && r.weightSum > 0.0) {
            EmissiveLight sel = g_EmissiveLights[r.lightIndex];
            float3 contrib;
            float  pHat = EvalEmissiveTargetPdf(sel, relPos, N, V, albedo, F0, roughness, contrib);
            if (pHat > 1e-6) {
                float3 vis = farNoShadow ? 1.0 : TraceEmitterVisibility(sel, rayOrigin, hasRealAtlas, rng);
                if (max(vis.r, max(vis.g, vis.b)) > 0.05) {
                    rad1 = contrib * vis * r.weightSum;
                } else {
                    r.weightSum  = 0.0;
                    r.M          = 0.0;
                    r.lightIndex = 0xFFFFFFFFu;
                }
            }
        }

        // Shade Sample 2 (fresh 8-descent uncorrelated Light Tree sample — halves variance cleanly for DLSS-RR)
        DIReservoir r2 = (DIReservoir)0;
        r2.lightIndex  = 0xFFFFFFFFu;
        r2.hitPos      = relPos;
        r2.rngState    = rng;
        [unroll] for (uint s2 = 0u; s2 < 8u; ++s2) {
            uint  candIdx2;
            float treePdf2;
            if (SampleLightTree(absPos, N, rng, candIdx2, treePdf2) && !IsInTop4(candIdx2, top4)) {
                float pHat2 = EvalEmissiveLambertPdf(g_EmissiveLights[candIdx2], relPos, N);
                if (pHat2 > 1e-6) {
                    UpdateReservoir(r2, candIdx2, pHat2, pHat2 * rcp(treePdf2), relPos, rng);
                }
            }
        }
        float3 rad2 = 0.0;
        if (r2.targetPdf > 1e-6 && r2.M > 0.0 && r2.lightIndex < g_EmissiveLightCount) {
            float w2 = (r2.weightSum * (1.0 / 8.0)) * rcp(r2.targetPdf);
            EmissiveLight sel2 = g_EmissiveLights[r2.lightIndex];
            float3 contrib2;
            float  pHat2Full = EvalEmissiveTargetPdf(sel2, relPos, N, V, albedo, F0, roughness, contrib2);
            if (pHat2Full > 1e-6) {
                float3 vis2 = farNoShadow ? 1.0 : TraceEmitterVisibility(sel2, rayOrigin, hasRealAtlas, rng);
                if (max(vis2.r, max(vis2.g, vis2.b)) > 0.05) {
                    rad2 = contrib2 * vis2 * w2;
                }
            }
        }

        finalRadiance += 0.5 * (rad1 + rad2);
    }

    r.rngState                 = rng;
    g_CurrReservoirs[pixelIdx] = r;
    return finalRadiance;
}

#endif // VANILLART_RESTIR_DI_HLSLI