#ifndef VANILLART_RESTIR_DI_HLSLI
#define VANILLART_RESTIR_DI_HLSLI

#include "contract_abi.hlsli"
#include "brdf.hlsli"
#include "ray_helpers.hlsli"

static const uint  kHardLightCount = 4u;   // Top-4 deterministic + 1 RIS inside local Light Grid cell
static const uint  kMaxCellScan    = 128u; // CONTRACT.md §4.4: max lights per 8x8x8 world cell
static const float kMaxTemporalM   = 12.0; // CONTRACT.md §4.4: clamp ONLY M, never W

bool LookupLightGridCell(float3 worldPos, out LightGridCell outCell) {
    outCell.offset = 0u;
    outCell.count  = 0u;
    if ((g_Flags & FEATURE_FLAG_LIGHT_GRID) == 0u || g_LightGridCellSize == 0u || g_LightGridIndexCount == 0u) {
        return false;
    }
    int3 cell = int3(floor((worldPos - float3(g_LightGridOrigin)) * rcp(float(g_LightGridCellSize))));
    if (any(cell < 0) || any(cell >= int3(g_LightGridDims))) {
        return false;
    }
    uint cellIdx = (uint(cell.z) * g_LightGridDims.y + uint(cell.y)) * g_LightGridDims.x + uint(cell.x);
    outCell = g_LightGridCells[cellIdx];
    return outCell.count > 0u;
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

float TraceEmitterVisibility(EmissiveLight sel, float3 rayOrigin, bool hasRealAtlas, inout uint rng) {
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

    return TraceShadowVisibility(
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

    LightGridCell cell;
    if (!LookupLightGridCell(rayOrigin + g_CameraPos.xyz, cell)) {
        g_CurrReservoirs[pixelIdx] = r;
        return 0.0;
    }

    uint cellCount = min(cell.count, kMaxCellScan);
    uint  topIdx[kHardLightCount];
    float topPdf[kHardLightCount];
    [unroll] for (uint t = 0u; t < kHardLightCount; ++t) {
        topIdx[t] = 0xFFFFFFFFu;
        topPdf[t] = 0.0;
    }

    // 1. Scan local world cell for top-2 deterministic lights (camera-independent)
    for (uint i = 0u; i < cellCount; ++i) {
        uint lIdx = g_LightGridIndices[cell.offset + i];
        if (lIdx >= g_EmissiveLightCount) {
            continue;
        }
        float3 dummyContrib;
        float  pHat = EvalEmissiveTargetPdf(g_EmissiveLights[lIdx], relPos, N, V, albedo, F0, roughness, dummyContrib);
        if (pHat <= 1e-6) {
            continue;
        }
        uint  curIdx = lIdx;
        float curPdf = pHat;
        [unroll] for (uint k = 0u; k < kHardLightCount; ++k) {
            if (curPdf > topPdf[k]) {
                uint  si = topIdx[k];
                float sp = topPdf[k];
                topIdx[k] = curIdx;
                topPdf[k] = curPdf;
                curIdx    = si;
                curPdf    = sp;
            }
        }
    }

    float3 finalRadiance = 0.0;

    [unroll] for (uint h = 0u; h < kHardLightCount; ++h) {
        if (topIdx[h] == 0xFFFFFFFFu) {
            continue;
        }
        EmissiveLight sel = g_EmissiveLights[topIdx[h]];
        float3 contrib;
        float  pHat = EvalEmissiveTargetPdf(sel, relPos, N, V, albedo, F0, roughness, contrib);
        if (pHat > 1e-6) {
            float vis = TraceEmitterVisibility(sel, rayOrigin, hasRealAtlas, rng);
            finalRadiance += contrib * vis;
        }
    }

    // 2. Local RIS over remaining cell lights (if > kHardLightCount) — NO clamp on W
    if (cellCount > kHardLightCount) {
        uint remCount = 0u;
        for (uint i = 0u; i < cellCount; ++i) {
            uint lIdx = g_LightGridIndices[cell.offset + i];
            if (lIdx >= g_EmissiveLightCount || lIdx == topIdx[0] || lIdx == topIdx[1] ||
                lIdx == topIdx[2] || lIdx == topIdx[3]) {
                continue;
            }
            float3 dummyContrib;
            float  pHat = EvalEmissiveTargetPdf(g_EmissiveLights[lIdx], relPos, N, V, albedo, F0, roughness, dummyContrib);
            if (pHat > 1e-6) {
                UpdateReservoir(r, lIdx, pHat, pHat, relPos, rng);
                ++remCount;
            }
        }

        // Exact local RIS over all remaining cell candidates: M = 1, W = W_sum / p_hat
        r.M = 1.0;
        if (r.targetPdf > 1e-6 && remCount > 0u) {
            r.weightSum = r.weightSum * rcp(r.targetPdf);
        } else {
            r.weightSum  = 0.0;
            r.lightIndex = 0xFFFFFFFFu;
        }

        // Temporal reuse (validated against current cell & reset flags)
        if ((g_Flags & FEATURE_FLAG_RESET_RESERVOIRS) == 0u) {
            float2 currUv = (float2(px) + 0.5) / float2(renderSize);
            float2 prevUv = currUv + motionVec;
            if (all(prevUv >= 0.0) && all(prevUv < 1.0)) {
                int2 prevPx  = clamp((int2)(prevUv * float2(renderSize)), int2(0, 0), int2(renderSize) - 1);
                uint prevIdx = (uint)prevPx.y * renderSize.x + (uint)prevPx.x;
                DIReservoir prevR = g_PrevReservoirs[prevIdx];

                float3 prevInCurrRel = prevR.hitPos + (g_PrevCameraPos.xyz - g_CameraPos.xyz);
                float3 deltaP        = prevInCurrRel - relPos;
                if (prevR.lightIndex < g_EmissiveLightCount &&
                    prevR.lightIndex != topIdx[0] &&
                    prevR.lightIndex != topIdx[1] &&
                    prevR.lightIndex != topIdx[2] &&
                    prevR.lightIndex != topIdx[3] &&
                    prevR.M > 0.0 &&
                    dot(deltaP, deltaP) < 0.75 &&
                    g_EmissiveLights[prevR.lightIndex].radius > 0.0) {

                    // Verify prevR.lightIndex still belongs to this pixel's current cell
                    bool inCell = false;
                    for (uint ci = 0u; ci < cellCount; ++ci) {
                        if (g_LightGridIndices[cell.offset + ci] == prevR.lightIndex) {
                            inCell = true;
                            break;
                        }
                    }

                    if (inCell) {
                        float  prevM = min(prevR.M, kMaxTemporalM);
                        float3 dummyContrib;
                        float  currPHat = EvalEmissiveTargetPdf(g_EmissiveLights[prevR.lightIndex], relPos, N, V, albedo, F0, roughness, dummyContrib);

                        DIReservoir combined = (DIReservoir)0;
                        combined.lightIndex  = 0xFFFFFFFFu;
                        combined.hitPos      = relPos;
                        combined.rngState    = rng;

                        float wCurr = r.targetPdf * r.weightSum * r.M;
                        float wPrev = currPHat * prevR.weightSum * prevM;

                        UpdateReservoir(combined, r.lightIndex, r.targetPdf, wCurr, relPos, rng);
                        UpdateReservoir(combined, prevR.lightIndex, currPHat, wPrev, relPos, rng);

                        float mTotal = r.M + prevM;
                        if (combined.targetPdf > 1e-6 && mTotal > 0.0) {
                            combined.weightSum = (combined.weightSum * rcp(mTotal)) * rcp(combined.targetPdf);
                        } else {
                            combined.weightSum  = 0.0;
                            combined.lightIndex = 0xFFFFFFFFu;
                        }
                        combined.M = min(mTotal, kMaxTemporalM);
                        r = combined;
                    }
                }
            }
        }

        if (r.lightIndex < g_EmissiveLightCount && r.weightSum > 0.0) {
            EmissiveLight sel = g_EmissiveLights[r.lightIndex];
            float3 contrib;
            float  pHat = EvalEmissiveTargetPdf(sel, relPos, N, V, albedo, F0, roughness, contrib);
            if (pHat > 1e-6) {
                float vis = TraceEmitterVisibility(sel, rayOrigin, hasRealAtlas, rng);
                if (vis > 0.5) {
                    finalRadiance += contrib * r.weightSum;
                } else {
                    r.weightSum = 0.0;
                }
            }
        }
    }

    r.rngState                 = rng;
    g_CurrReservoirs[pixelIdx] = r;
    return finalRadiance;
}

#endif // VANILLART_RESTIR_DI_HLSLI