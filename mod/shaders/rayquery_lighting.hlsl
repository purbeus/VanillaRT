#include "contract_abi.hlsli"
#include "brdf.hlsli"
#include "sky.hlsli"
#include "ray_helpers.hlsli"
#include "restir_di.hlsli"
#include "gi_specular.hlsli"

float3 ReconstructWorldPos(uint2 px, float depth) {
    float2 unjitteredUv = (float2(px) + 0.5 - g_JitterPx) / float2(g_RenderSize);
    float2 ndc          = float2(unjitteredUv.x * 2.0 - 1.0, 1.0 - unjitteredUv.y * 2.0);
    float4 clip         = float4(ndc, depth, 1.0);
    float4 world        = mul(clip, g_InvViewProj);
    return world.xyz / max(abs(world.w), 1e-6) * sign(world.w);
}

bool IsFarSkyDepth(float depth) {
    return (g_DepthInverted != 0u) ? (depth <= 1e-6) : (depth >= 1.0 - 1e-6);
}

float3 SampleSolarDiskDir(float3 sunDir, float angularRadiusRad, float2 u) {
    float r   = max(angularRadiusRad, 0.00465) * 1.8 * sqrt(u.x);
    float phi = 2.0 * PI * u.y;
    float3 T, B;
    BuildONB(sunDir, T, B);
    return normalize(sunDir + T * (r * cos(phi)) + B * (r * sin(phi)));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint2 px = dispatchThreadId.xy;
    if (px.x >= g_RenderSize.x || px.y >= g_RenderSize.y) {
        return;
    }

    float4 col1 = g_Colortex1.Load(int3(px, 0));
    float4 col2 = g_Colortex2.Load(int3(px, 0));
    float4 col3 = g_RWNormalHitDist[px];
    float2 mvec = g_Colortex4.Load(int3(px, 0));
    float  depth = g_DepthTex0.Load(int3(px, 0));

    uint  packedFlags  = (uint)round(col1.a * 255.0);
    uint  emissiveTier = packedFlags & MAT_EMISSIVE_TIER_MASK;
    uint  matFlags     = packedFlags & ~MAT_EMISSIVE_TIER_MASK;

    float3 albedo    = clamp(col1.rgb, 0.02, 0.99);
    float3 F0        = clamp(col2.rgb, 0.02, 0.99);
    float  roughness = clamp(col2.a, 0.02, 1.0);

    // Always output unpacked linear roughness for DLSS-RR
    g_OutRoughness[px] = roughness;

    // 1. Sky / unlit bypass
    if ((matFlags & MAT_FLAG_SKY_UNLIT) != 0u || IsFarSkyDepth(depth)) {
        float3 farPos  = ReconstructWorldPos(px, (g_DepthInverted != 0u) ? 0.001 : 0.999);
        float3 viewDir = normalize(farPos - g_CameraPos.xyz);
        float3 skyCol  = EvaluateSky(viewDir, true);

        g_OutColor0[px]       = float4(skyCol, 0.0);
        g_RWNormalHitDist[px] = float4(float3(0.0, 1.0, 0.0), 0.0);
        g_OutSpecHitDist[px]  = 0.0;

        DIReservoir emptyRes = (DIReservoir)0;
        emptyRes.lightIndex  = 0xFFFFFFFFu;
        g_CurrReservoirs[px.y * g_RenderSize.x + px.x] = emptyRes;
        return;
    }

    float3 N = (dot(col3.rgb, col3.rgb) > 1e-6) ? normalize(col3.rgb) : float3(0.0, 1.0, 0.0);
    float3 worldPos = ReconstructWorldPos(px, depth);
    float3 toCam    = g_CameraPos.xyz - worldPos;
    float  viewDist = max(length(toCam), 1e-4);
    float3 V        = toCam / viewDist;

    // Distance-scaled normal bias to prevent self-intersection across precision ranges
    float  bias      = max(0.015, viewDist * 0.0005);
    float3 rayOrigin = worldPos + N * bias;

    uint rng = InitRng(px, g_FrameIndex);

    // 2. Self-emission
    float3 radiance = albedo * EmissiveRadianceMultiplier(emissiveTier);

    // 3. Direct sun/moon lighting with soft solar disk shadow RayQuery
    float3 sunDir  = normalize(g_SunDir.xyz);
    float  NdotSun = dot(N, sunDir);
    if (g_SunRadiance.w > -0.05) {
        float3 shadowDir = SampleSolarDiskDir(sunDir, g_SunDir.w, NextFloat2(rng));
        float  sunVis    = TraceShadowVisibility(
            rayOrigin,
            shadowDir,
            0.01,
            384.0,
            RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY
        );

        if (NdotSun > 0.0) {
            radiance += g_SunRadiance.rgb * sunVis * EvalCookTorranceBRDF(albedo, F0, roughness, N, V, sunDir);
        } else if ((matFlags & MAT_FLAG_FOLIAGE_CUTOUT) != 0u) {
            // Thin foliage subsurface wrap transmission
            float backLit = saturate(-NdotSun) * 0.45;
            radiance += g_SunRadiance.rgb * sunVis * albedo * (backLit / PI);
        }
    }

    // 4. ReSTIR DI for voxel emissive block lights
    radiance += EvaluateReSTIRDI(px, g_RenderSize, worldPos, rayOrigin, N, V, albedo, F0, roughness, mvec, rng);

    // 5. 1-bounce diffuse GI
    radiance += EvaluateDiffuseGI(rayOrigin, N, albedo, F0, rng);

    // 6. 1-bounce GGX importance-sampled specular reflection + hit distance
    float specHitDist = 0.0;
    radiance += EvaluateSpecularReflection(rayOrigin, N, V, F0, roughness, matFlags, rng, specHitDist);

    // Sanitize NaN/Inf and softly clamp extreme fireflies before DLSS-RR
    if (any(isnan(radiance)) || any(isinf(radiance))) {
        radiance = 0.0;
    }
    radiance = clamp(radiance, 0.0, 64.0);

    g_OutColor0[px]       = float4(radiance, 1.0);
    g_RWNormalHitDist[px] = float4(N, specHitDist);
    g_OutSpecHitDist[px]  = specHitDist;
}
