#ifndef VANILLART_GI_SPECULAR_HLSLI
#define VANILLART_GI_SPECULAR_HLSLI

#include "contract_abi.hlsli"
#include "brdf.hlsli"
#include "sky.hlsli"
#include "ray_helpers.hlsli"

float3 ShadeSecondaryHit(HitInfo hit, float3 incomingDir, bool traceSkyProbe, bool hasRealAtlas, inout uint rng, out float outSkyVis) {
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
    if (skyVis > 0.0) { bounce += hit.albedo * EvaluateSkyNoClouds(skyProbeDir) * (skyVis * 0.55); }

    // Local World-Space Light Grid emissive bounce (0 extra rays, camera-independent)
    if (g_EmissiveLightCount > 0u && g_LightGridIndexCount > 0u) {
        float3 hitAbs = hit.worldPos + g_CameraPos.xyz;
        uint4  top4   = LoadTop4Lights(hitAbs);
        uint   tArr[4] = { top4.x, top4.y, top4.z, top4.w };
        [unroll] for (uint ti = 0u; ti < 4u; ++ti) {
            uint lIdx = tArr[ti];
            if (lIdx < g_EmissiveLightCount) {
                EmissiveLight lgt = g_EmissiveLights[lIdx];
                float3 toL  = (lgt.position - g_CameraPos.xyz) - hit.worldPos;
                float  dSq  = max(dot(toL, toL), 1e-4);
                float  maxR = max(lgt.radius, 0.5);
                if (dSq < maxR * maxR) {
                    float  invD  = rsqrt(dSq);
                    float  NdotL = saturate(dot(hit.worldNormal, toL * invD));
                    float  r2    = dSq * rcp(maxR * maxR);
                    float  win   = saturate(1.0 - r2 * r2);
                    float  atten = (win * win) * rcp(dSq + 0.35);
                    bounce += lgt.radiance * (atten * NdotL) * (hit.albedo * (1.0 / PI));
                }
            }
        }
        uint  lIdx;
        float lPdf;
        if (SampleLightTree(hitAbs, hit.worldNormal, rng, lIdx, lPdf) && !IsInTop4(lIdx, top4)) {
            EmissiveLight lgt = g_EmissiveLights[lIdx];
            float3 toL   = (lgt.position - g_CameraPos.xyz) - hit.worldPos;
            float  dSq   = max(dot(toL, toL), 1e-4);
            float  maxR  = max(lgt.radius, 0.5);
            if (dSq < maxR * maxR) {
                float  invD  = rsqrt(dSq);
                float  NdotL = saturate(dot(hit.worldNormal, toL * invD));
                float  r2    = dSq * rcp(maxR * maxR);
                float  win   = saturate(1.0 - r2 * r2);
                float  atten = (win * win) * rcp(dSq + 0.35);
                float3 contrib = lgt.radiance * (atten * NdotL) * (hit.albedo * (1.0 / PI)) * rcp(lPdf);
                bounce += min(contrib, 2.5);
            }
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
        incoming = ShadeSecondaryHit(hit0, bounceDir0, true, hasRealAtlas, rng, skyVis0);
    } else {
        incoming = EvaluateSkyNoClouds(bounceDir0);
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
        reflected        = ShadeSecondaryHit(hit, L, false, hasRealAtlas, rng, specSkyVis);
    } else {
        outSpecHitDist = 0.0;
        reflected      = EvaluateSky(L, true);
    }

    float  VdotH = saturate(dot(V, H));
    float3 F     = F_Schlick(VdotH, F0);
    return F * reflected;
}

#endif // VANILLART_GI_SPECULAR_HLSLI