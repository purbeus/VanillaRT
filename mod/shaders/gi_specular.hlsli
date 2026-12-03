#ifndef VANILLART_GI_SPECULAR_HLSLI
#define VANILLART_GI_SPECULAR_HLSLI

#include "contract_abi.hlsli"
#include "brdf.hlsli"
#include "sky.hlsli"
#include "ray_helpers.hlsli"

float3 ShadeSecondaryHit(HitInfo hit, float3 incomingDir, bool hasRealAtlas, inout uint rng, out float outSkyVis) {
    float3 sunDir    = normalize(g_SunDir.xyz);
    float3 secOrigin = hit.worldPos + hit.worldNormal * 0.04;
    float3 bounce    = 0.0;

    float NdotL        = saturate(dot(hit.worldNormal, sunDir));
    bool  hasCelestial = (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4;
    if (NdotL > 0.0 && hasCelestial) {
        float vis = TraceShadowVisibility(
            secOrigin,
            sunDir,
            0.01,
            256.0,
            RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY,
            hasRealAtlas
        );
        bounce += hit.albedo * (1.0 / PI) * g_SunRadiance.rgb * (NdotL * vis);
    }

    // Real sky-visibility RayQuery (prevents sky light leaking into enclosed caves)
    float3 skyProbeDir = SampleCosineHemisphere(NextFloat2(rng), hit.worldNormal);
    float  skyVis      = TraceShadowVisibility(
        secOrigin,
        skyProbeDir,
        0.01,
        96.0,
        RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY,
        hasRealAtlas
    );
    outSkyVis = skyVis;
    bounce   += hit.albedo * EvaluateSky(skyProbeDir, false) * (skyVis * 0.55);

    // 1-bounce warm emissive light GI (from nearest active block lights)
    uint lightProbeCount = min(g_EmissiveLightCount, 8u);
    if (lightProbeCount > 0u) {
        float  bestLum     = 0.0;
        float3 bestContrib = 0.0;
        float3 bestDir     = 0.0;
        float  bestDist    = 0.0;
        float  bestClear   = 0.15;

        for (uint i = 0u; i < lightProbeCount; ++i) {
            EmissiveLight lgt = g_EmissiveLights[i];
            float3 toLight = (lgt.position - g_CameraPos.xyz) - secOrigin;
            float  distSq  = dot(toLight, toLight);
            float  maxR    = max(lgt.radius, 0.5);
            if (distSq > maxR * maxR || distSq < 1e-5) {
                continue;
            }
            float  invDist = rsqrt(distSq);
            float3 lDir    = toLight * invDist;
            float  ndotlL  = dot(hit.worldNormal, lDir);
            if (ndotlL <= 0.0) {
                continue;
            }
            float  r2      = distSq / (maxR * maxR);
            float  win     = saturate(1.0 - r2 * r2);
            float  atten   = (win * win) / (distSq + 0.35);
            float3 contrib = lgt.radiance * (atten * ndotlL);
            float  lum     = Luminance(contrib);
            if (lum > bestLum) {
                bestLum     = lum;
                bestContrib = contrib;
                bestDir     = lDir;
                bestDist    = rcp(invDist);
                bool solidEmitter = (lgt.blockTypeId & 0x80000000u) != 0u;
                float maxAxis     = max(max(abs(lDir.x), abs(lDir.y)), abs(lDir.z));
                bestClear         = solidEmitter ? (0.52 * rcp(max(maxAxis, 0.5))) : 0.15;
            }
        }

        if (bestLum > 1e-5) {
            float lVis = (bestDist <= bestClear + 0.05)
                ? 1.0
                : TraceShadowVisibility(
                    secOrigin,
                    bestDir,
                    0.01,
                    max(bestDist - bestClear, 0.02),
                    RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY,
                    hasRealAtlas
                );
            bounce += hit.albedo * (1.0 / PI) * bestContrib * lVis;
        }
    }

    (void)incomingDir;
    return bounce;
}

float3 EvaluateDiffuseGI(
    float3     rayOrigin,
    float3     N,
    float3     diffuseAlbedo,
    float3     F0,
    bool       isFoliage,
    bool       hasRealAtlas,
    inout uint rng
) {
    if ((g_Flags & FEATURE_FLAG_GI) == 0u) {
        return 0.0;
    }

    // Omit RAY_MASK_CUTOUT when tracing from foliage so leaves cannot self-trap inside voxel leaf cubes
    uint giMask = isFoliage
        ? (RAY_MASK_OPAQUE | RAY_MASK_ENTITY)
        : (RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY);

    float3  bounceDir0 = SampleCosineHemisphere(NextFloat2(rng), N);
    HitInfo hit0;
    float3  incoming = 0.0;
    float   skyVis0  = 1.0;

    if (TraceClosestHit(rayOrigin, bounceDir0, 0.01, 64.0, giMask, hasRealAtlas, hit0)) {
        incoming = ShadeSecondaryHit(hit0, bounceDir0, hasRealAtlas, rng, skyVis0);

        // Enclosed cave (skyVis == 0): trace a 2nd hemisphere sample (32-block indoor radius) to halve GI variance
        if (skyVis0 <= 0.0) {
            float3  bounceDir1 = SampleCosineHemisphere(NextFloat2(rng), N);
            HitInfo hit1;
            float   skyVis1    = 0.0;
            float3  incoming1  = 0.0;
            if (TraceClosestHit(rayOrigin, bounceDir1, 0.01, 32.0, giMask, hasRealAtlas, hit1)) {
                incoming1 = ShadeSecondaryHit(hit1, bounceDir1, hasRealAtlas, rng, skyVis1);
            } else {
                incoming1 = EvaluateSky(bounceDir1, false);
            }
            incoming = 0.5 * (incoming + incoming1);
        }
    } else {
        incoming = EvaluateSky(bounceDir0, false);
    }

    // Cosine-weighted PDF = NdotL / PI cancels diffuse BRDF (1 - F0) * albedo * NdotL / PI
    return (1.0 - F0) * diffuseAlbedo * incoming;
}

float3 EvaluateSpecularReflection(
    float3     rayOrigin,
    float3     N,
    float3     V,
    float3     F0,
    float      linearRoughness,
    uint       matFlags,
    bool       hasRealAtlas,
    inout uint rng,
    out float  outSpecHitDist
) {
    outSpecHitDist = 0.0;
    if ((g_Flags & FEATURE_FLAG_SPECULAR) == 0u) {
        return 0.0;
    }

    float3 H = SampleGGXVNDF(V, N, linearRoughness, NextFloat2(rng));
    float3 L = reflect(-V, H);
    float  NdotL = dot(N, L);
    if (NdotL <= 0.0) {
        return 0.0;
    }

    uint mask = RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY;
    if ((matFlags & MAT_FLAG_WATER_TRANSMISSIVE) == 0u) {
        mask |= RAY_MASK_WATER;
    }

    HitInfo hit;
    float3 reflected = 0.0;
    if (TraceClosestHit(rayOrigin, L, 0.01, 192.0, mask, hasRealAtlas, hit)) {
        outSpecHitDist = clamp(hit.t, 0.0, 65000.0);
        float specSkyVis = 0.0;
        reflected        = ShadeSecondaryHit(hit, L, hasRealAtlas, rng, specSkyVis);
    } else {
        outSpecHitDist = 0.0;
        reflected      = EvaluateSky(L, true);
    }

    float  VdotH = saturate(dot(V, H));
    float3 F     = F_Schlick(VdotH, F0);
    return F * reflected;
}

#endif // VANILLART_GI_SPECULAR_HLSLI