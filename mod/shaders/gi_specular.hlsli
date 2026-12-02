#ifndef VANILLART_GI_SPECULAR_HLSLI
#define VANILLART_GI_SPECULAR_HLSLI

#include "contract_abi.hlsli"
#include "brdf.hlsli"
#include "sky.hlsli"
#include "ray_helpers.hlsli"

float3 ShadeSecondaryHit(HitInfo hit, float3 incomingDir) {
    float3 sunDir = normalize(g_SunDir.xyz);
    float3 bounce = 0.0;

    float NdotL = saturate(dot(hit.worldNormal, sunDir));
    if (NdotL > 0.0 && g_SunRadiance.w > -0.05) {
        float vis = TraceShadowVisibility(
            hit.worldPos + hit.worldNormal * 0.03,
            sunDir,
            0.01,
            256.0,
            RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY
        );
        bounce += hit.albedo * (1.0 / PI) * g_SunRadiance.rgb * (NdotL * vis);
    }

    // Approximate sky-ambient wrap on secondary bounce to avoid multi-bounce bias
    float skyFactor = saturate(hit.worldNormal.y * 0.5 + 0.5);
    float3 ambSky   = lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, skyFactor) * 0.25;
    bounce         += hit.albedo * ambSky;

    (void)incomingDir;
    return bounce;
}

float3 EvaluateDiffuseGI(
    float3     rayOrigin,
    float3     N,
    float3     diffuseAlbedo,
    float3     F0,
    inout uint rng
) {
    if ((g_Flags & FEATURE_FLAG_GI) == 0u) {
        return diffuseAlbedo * lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, saturate(N.y * 0.5 + 0.5)) * 0.25;
    }

    float3 bounceDir = SampleCosineHemisphere(NextFloat2(rng), N);
    HitInfo hit;
    float3 incoming = 0.0;

    if (TraceClosestHit(rayOrigin, bounceDir, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hit)) {
        incoming = ShadeSecondaryHit(hit, bounceDir);
    } else {
        incoming = EvaluateSky(bounceDir, false);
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
    if (TraceClosestHit(rayOrigin, L, 0.01, 192.0, mask, hit)) {
        outSpecHitDist = clamp(hit.t, 0.0, 65000.0);
        reflected      = ShadeSecondaryHit(hit, L);
    } else {
        outSpecHitDist = 0.0;
        reflected      = EvaluateSky(L, true);
    }

    float  VdotH = saturate(dot(V, H));
    float3 F     = F_Schlick(VdotH, F0);
    return F * reflected;
}

#endif // VANILLART_GI_SPECULAR_HLSLI
