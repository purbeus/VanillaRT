#ifndef VANILLART_RESTIR_DI_HLSLI
#define VANILLART_RESTIR_DI_HLSLI

#include "contract_abi.hlsli"
#include "brdf.hlsli"
#include "ray_helpers.hlsli"

static const uint kNearLightCount = 96u; // lights [0, 24) are the nearest to the camera (sorted on CPU)
static const uint kHardLightCount = 8u;  // nearest-contribution lights shaded deterministically with soft penumbra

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
    float3 lightRelPos = light.position - g_CameraPos.xyz;
    float3 toLight     = lightRelPos - relPos;
    float  distSq      = dot(toLight, toLight);
    float  maxR        = max(light.radius, 0.5);
    if (distSq > maxR * maxR || distSq < 1e-5) {
        return 0.0;
    }

    float  invDist = rsqrt(distSq);
    float3 L       = toLight * invDist;
    float  NdotL   = dot(N, L);
    if (NdotL <= 0.0) {
        return 0.0;
    }

    float r2    = distSq / (maxR * maxR);
    float win   = saturate(1.0 - r2 * r2);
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

// Calibrated area-light shadow ray: disk-jittered inside emitter bounds so DLSS-RR denoises a smooth
// ~3-texel penumbra that post-DLSS 16x16 texel snapping quantizes into ~3 gradual shadow steps.
float TraceEmitterVisibility(EmissiveLight sel, float3 rayOrigin, bool hasRealAtlas, inout uint rng) {
    bool   solidEmitter = (sel.blockTypeId & 0x80000000u) != 0u;
    float3 center       = sel.position - g_CameraPos.xyz;
    float3 toCenter     = center - rayOrigin;
    float  centerDistSq = max(dot(toCenter, toCenter), 1e-10);
    float3 centerDir    = toCenter * rsqrt(centerDistSq);

    float2 u     = NextFloat2(rng);
    float  diskR = (solidEmitter ? 0.10 : 0.05) * sqrt(u.x);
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
        // Exact analytical ray-entry distance to emitter's [-0.51, +0.51]^3 cube prevents
        // both emitter self-shadowing and leaking through adjacent occluding walls.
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
        const float selfClear = 0.06;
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

// relPos = (possibly texel-snapped) shading position, rayOrigin = shadow ray origin.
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

    float3 finalRadiance = 0.0;

    // 1. Deterministic hard-shadowed shading of the top-K contributing near lights
    uint nearCount = min(g_EmissiveLightCount, kNearLightCount);
    uint  topIdx[kHardLightCount];
    float topPdf[kHardLightCount];
    [unroll] for (uint t = 0u; t < kHardLightCount; ++t) {
        topIdx[t] = 0xFFFFFFFFu;
        topPdf[t] = 0.0;
    }

    for (uint i = 0u; i < nearCount; ++i) {
        float3 dummyContrib;
        float  pHat = EvalEmissiveTargetPdf(g_EmissiveLights[i], relPos, N, V, albedo, F0, roughness, dummyContrib);
        if (pHat <= 1e-6) {
            continue;
        }
        // insertion into sorted top-K
        uint  curIdx = i;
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

    // 2. ReSTIR RIS over the remaining (far) lights only
    if (g_EmissiveLightCount > nearCount) {
        uint  farCount = g_EmissiveLightCount - nearCount;
        uint  farK     = min(24u, farCount);
        float farScale = float(farCount) / float(farK);
        for (uint j = 0u; j < farK; ++j) {
            uint candIdx = nearCount + min((uint)(NextFloat(rng) * float(farCount)), farCount - 1u);
            float3 dummyContrib;
            float  pHat = EvalEmissiveTargetPdf(g_EmissiveLights[candIdx], relPos, N, V, albedo, F0, roughness, dummyContrib);
            UpdateReservoir(r, candIdx, pHat, pHat * farScale, relPos, rng);
        }

        r.M = 1.0;
        if (r.targetPdf > 1e-6) {
            r.weightSum = r.weightSum / r.targetPdf;
        } else {
            r.weightSum  = 0.0;
            r.lightIndex = 0xFFFFFFFFu;
        }

        // Temporal reuse via motion vectors (texel-snapped positions keep this stable)
        float2 currUv = (float2(px) + 0.5) / float2(renderSize);
        float2 prevUv = currUv + motionVec;
        if (all(prevUv >= 0.0) && all(prevUv < 1.0)) {
            int2 prevPx = clamp((int2)(prevUv * float2(renderSize)), int2(0, 0), int2(renderSize) - 1);
            uint prevIdx = (uint)prevPx.y * renderSize.x + (uint)prevPx.x;
            DIReservoir prevR = g_PrevReservoirs[prevIdx];

            float3 prevInCurrRel = prevR.hitPos + (g_PrevCameraPos.xyz - g_CameraPos.xyz);
            float3 deltaP        = prevInCurrRel - relPos;
            if (prevR.lightIndex >= nearCount && prevR.lightIndex < g_EmissiveLightCount &&
                prevR.M > 0.0 && dot(deltaP, deltaP) < 0.75) {
                float prevM = min(prevR.M, 12.0);
                float3 dummyContrib;
                float currPHat = EvalEmissiveTargetPdf(g_EmissiveLights[prevR.lightIndex], relPos, N, V, albedo, F0, roughness, dummyContrib);

                DIReservoir combined = (DIReservoir)0;
                combined.lightIndex  = 0xFFFFFFFFu;
                combined.hitPos      = relPos;
                combined.rngState    = rng;

                float wCurr = r.targetPdf * r.weightSum * r.M;
                float wPrev = currPHat * prevR.weightSum * prevM;

                UpdateReservoir(combined, r.lightIndex, r.targetPdf, wCurr, relPos, rng);
                UpdateReservoir(combined, prevR.lightIndex, currPHat, wPrev, relPos, rng);

                // Divide by the UNclamped sample count; clamp only the M stored for the next frame.
                // (Clamping before dividing made W grow every static frame -> ever-brightening light.)
                float mTotal = r.M + prevM;
                if (combined.targetPdf > 1e-6 && mTotal > 0.0) {
                    combined.weightSum = (combined.weightSum / mTotal) / combined.targetPdf;
                } else {
                    combined.weightSum  = 0.0;
                    combined.lightIndex = 0xFFFFFFFFu;
                }
                combined.M = min(mTotal, 12.0);
                r = combined;
            }
        }

        // Final hard shadow ray for the selected far light
        if (r.lightIndex < g_EmissiveLightCount && r.weightSum > 0.0) {
            EmissiveLight sel = g_EmissiveLights[r.lightIndex];
            float3 contrib;
            float  pHat = EvalEmissiveTargetPdf(sel, relPos, N, V, albedo, F0, roughness, contrib);
            if (pHat > 1e-6) {
                float vis = TraceEmitterVisibility(sel, rayOrigin, hasRealAtlas, rng);
                if (vis > 0.5) {
                    finalRadiance += contrib * min(r.weightSum, 3.5);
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
