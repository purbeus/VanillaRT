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

    // Real sky-visibility RayQuery (prevents sky light leaking into enclosed caves/underground halls)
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

    // Local World-Space Light Grid emissive bounce (0 extra rays, camera-independent)
    if ((g_Flags & FEATURE_FLAG_LIGHT_GRID) != 0u && g_LightGridCellSize > 0u && g_LightGridIndexCount > 0u) {
        float3 hitAbs = secOrigin + g_CameraPos.xyz;
        int3   cell   = int3(floor((hitAbs - float3(g_LightGridOrigin)) * rcp(float(g_LightGridCellSize))));
        if (all(cell >= 0) && all(cell < int3(g_LightGridDims))) {
            uint cellIdx = (uint(cell.z) * g_LightGridDims.y + uint(cell.y)) * g_LightGridDims.x + uint(cell.x);
            LightGridCell c = g_LightGridCells[cellIdx];
            uint cnt = min(c.count, 128u);
            float3 localEmit = 0.0;
            for (uint i = 0u; i < cnt; ++i) {
                uint lIdx = g_LightGridIndices[c.offset + i];
                if (lIdx >= g_EmissiveLightCount) continue;
                EmissiveLight lgt = g_EmissiveLights[lIdx];
                if (lgt.radius <= 0.0) continue;
                float3 toLight = (lgt.position - g_CameraPos.xyz) - secOrigin;
                float  distSq  = dot(toLight, toLight);
                float  maxR    = max(lgt.radius, 0.5);
                float  maxRSq  = maxR * maxR;
                if (distSq > maxRSq || distSq < 1e-5) continue;
                float  invDist = rsqrt(distSq);
                float  ndotlL  = dot(hit.worldNormal, toLight * invDist);
                if (ndotlL <= 0.0) continue;
                float r2    = distSq * rcp(maxRSq);
                float win   = saturate(1.0 - r2 * r2);
                float atten = (win * win) * rcp(distSq + 0.35);
                localEmit  += lgt.radiance * (atten * ndotlL);
            }
            bounce += hit.albedo * (0.85 / PI) * localEmit;
        }
    }

    (void)incomingDir;
    return min(bounce, 8.0);
}

float3 EvaluateDiffuseGI(
    float3     rayOrigin,
    float3     N,
    float3     diffuseAlbedo,
    float3     F0,
    uint       giMask,
    bool       hasRealAtlas,
    inout uint rng
) {
    if ((g_Flags & FEATURE_FLAG_GI) == 0u) {
        return 0.0;
    }

    float3  bounceDir0 = SampleCosineHemisphere(NextFloat2(rng), N);
    HitInfo hit0;
    float3  incoming = 0.0;
    float   skyVis0  = 1.0;

    if (TraceClosestHit(rayOrigin, bounceDir0, 0.01, 64.0, giMask, hasRealAtlas, hit0)) {
        incoming = ShadeSecondaryHit(hit0, bounceDir0, hasRealAtlas, rng, skyVis0);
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
    if ((g_Flags & FEATURE_FLAG_SPECULAR) == 0u ||
        (linearRoughness > 0.65 && (matFlags & MAT_FLAG_WATER_TRANSMISSIVE) == 0u)) {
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