#ifndef VANILLART_RESTIR_DI_HLSLI
#define VANILLART_RESTIR_DI_HLSLI

#include "contract_abi.hlsli"
#include "brdf.hlsli"
#include "ray_helpers.hlsli"

float EvalEmissiveTargetPdf(
    EmissiveLight light,
    float3        worldPos,
    float3        N,
    float3        V,
    float3        albedo,
    float3        F0,
    float         roughness,
    out float3    outContrib
) {
    outContrib = 0.0;
    float3 toLight = light.position - worldPos;
    float  distSq  = dot(toLight, toLight);
    float  maxR    = max(light.radius, 0.5);
    if (distSq > maxR * maxR || distSq < 1e-5) {
        return 0.0;
    }

    float  dist = sqrt(distSq);
    float3 L    = toLight / dist;
    float  NdotL = dot(N, L);
    if (NdotL <= 0.0) {
        return 0.0;
    }

    float win   = saturate(1.0 - pow(dist / maxR, 4.0));
    float atten = (win * win) / (distSq + 0.35);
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

float3 EvaluateReSTIRDI(
    uint2      px,
    uint2      renderSize,
    float3     worldPos,
    float3     rayOrigin,
    float3     N,
    float3     V,
    float3     albedo,
    float3     F0,
    float      roughness,
    float2     motionVec,
    inout uint rng
) {
    uint pixelIdx = px.y * renderSize.x + px.x;

    DIReservoir r = (DIReservoir)0;
    r.lightIndex  = 0xFFFFFFFFu;
    r.hitPos      = worldPos;
    r.rngState    = rng;

    if (g_EmissiveLightCount == 0u || (g_Flags & FEATURE_FLAG_RESTIR) == 0u) {
        g_CurrReservoirs[pixelIdx] = r;
        return 0.0;
    }

    // 1. Initial RIS candidate sampling (8 uniform candidates)
    const uint kCandidates = min(8u, g_EmissiveLightCount);
    float invSourcePdf = float(g_EmissiveLightCount);

    for (uint i = 0u; i < kCandidates; ++i) {
        uint candIdx = min((uint)(NextFloat(rng) * (float)g_EmissiveLightCount), g_EmissiveLightCount - 1u);
        float3 dummyContrib;
        float  pHat = EvalEmissiveTargetPdf(g_EmissiveLights[candIdx], worldPos, N, V, albedo, F0, roughness, dummyContrib);
        float  w    = pHat * invSourcePdf;
        UpdateReservoir(r, candIdx, pHat, w, worldPos, rng);
    }

    r.M = (float)kCandidates;
    if (r.targetPdf > 1e-6 && r.M > 0.0) {
        r.weightSum = (r.weightSum / r.M) / r.targetPdf; // Store unbiased weight W temporarily
    } else {
        r.weightSum  = 0.0;
        r.lightIndex = 0xFFFFFFFFu;
    }

    // 2. Temporal reuse via colortex4 motion vectors (prevUv = currUv + motionVec)
    float2 currUv = (float2(px) + 0.5) / float2(renderSize);
    float2 prevUv = currUv + motionVec;
    if (all(prevUv >= 0.0) && all(prevUv < 1.0)) {
        int2 prevPx = clamp((int2)(prevUv * float2(renderSize)), int2(0, 0), int2(renderSize) - 1);
        uint prevIdx = (uint)prevPx.y * renderSize.x + (uint)prevPx.x;
        DIReservoir prevR = g_PrevReservoirs[prevIdx];

        float3 deltaP = prevR.hitPos - worldPos;
        if (prevR.lightIndex < g_EmissiveLightCount && prevR.M > 0.0 && dot(deltaP, deltaP) < 0.75) {
            float prevM = min(prevR.M, 20.0);
            float3 dummyContrib;
            float currPHat = EvalEmissiveTargetPdf(g_EmissiveLights[prevR.lightIndex], worldPos, N, V, albedo, F0, roughness, dummyContrib);

            // Combine current reservoir and temporal reservoir
            DIReservoir combined = (DIReservoir)0;
            combined.lightIndex  = 0xFFFFFFFFu;
            combined.hitPos      = worldPos;
            combined.rngState    = rng;

            float wCurr = r.targetPdf * r.weightSum * r.M;
            float wPrev = currPHat * prevR.weightSum * prevM;

            UpdateReservoir(combined, r.lightIndex, r.targetPdf, wCurr, worldPos, rng);
            UpdateReservoir(combined, prevR.lightIndex, currPHat, wPrev, worldPos, rng);

            combined.M = min(r.M + prevM, 20.0);
            if (combined.targetPdf > 1e-6 && combined.M > 0.0) {
                combined.weightSum = (combined.weightSum / combined.M) / combined.targetPdf;
            } else {
                combined.weightSum  = 0.0;
                combined.lightIndex = 0xFFFFFFFFu;
            }
            r = combined;
        }
    }

    // 3. Final single-ray visibility check
    float3 finalRadiance = 0.0;
    if (r.lightIndex < g_EmissiveLightCount && r.weightSum > 0.0) {
        EmissiveLight sel = g_EmissiveLights[r.lightIndex];
        float3 contrib;
        float  pHat = EvalEmissiveTargetPdf(sel, worldPos, N, V, albedo, F0, roughness, contrib);
        if (pHat > 1e-6) {
            float3 toLight = sel.position - rayOrigin;
            float  dist    = length(toLight);
            if (dist > 0.05) {
                float vis = TraceShadowVisibility(
                    rayOrigin,
                    toLight / dist,
                    0.01,
                    max(dist - 0.15, 0.02),
                    RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY
                );
                if (vis > 0.5) {
                    finalRadiance = contrib * r.weightSum;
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
