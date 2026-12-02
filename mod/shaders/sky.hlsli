#ifndef VANILLART_SKY_HLSLI
#define VANILLART_SKY_HLSLI

#include "contract_abi.hlsli"

// Analytic sky dome with Rayleigh/Mie horizon gradient + Rethinking Voxels warm dusk/solar glow
float3 EvaluateSky(float3 rayDir, bool includeSunDisk) {
    float3 dir    = normalize(rayDir);
    float3 sunDir = normalize(g_SunDir.xyz);

    float upFactor = saturate(dir.y);
    float horizon  = pow(1.0 - upFactor, 3.2);
    float3 skyBase = lerp(g_SkyZenith.rgb, g_SkyHorizon.rgb, horizon);

    // Subtle Mie forward scattering halo around sun/moon
    float cosSun = saturate(dot(dir, sunDir));
    float mie    = pow(cosSun, 12.0) * 0.35 + pow(cosSun, 96.0) * 0.85;
    float rainAtten = 1.0 - saturate(g_SkyZenith.w) * 0.65;
    float3 skyColor = skyBase + g_SunRadiance.rgb * (mie * 0.14 * rainAtten);

    if (includeSunDisk) {
        float diskCos = cos(max(g_SunDir.w, 0.00465) * 2.2);
        float disk    = smoothstep(diskCos - 0.0005, diskCos + 0.0002, dot(dir, sunDir));
        skyColor     += g_SunRadiance.rgb * (disk * 4.0 * rainAtten);
    }

    return max(skyColor, 0.0);
}

#endif // VANILLART_SKY_HLSLI
