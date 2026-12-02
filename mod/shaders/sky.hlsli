#ifndef VANILLART_SKY_HLSLI
#define VANILLART_SKY_HLSLI

#include "contract_abi.hlsli"

float CloudHash2(float2 cell) {
    float h = dot(cell, float2(127.1, 311.7));
    return frac(sin(h) * 43758.5453123);
}

// World-locked vanilla-style 3D blocky clouds at y = [192, 197]
float3 EvaluateBlockyClouds(
    float3 dir,
    float3 sunDir,
    float  rainStrength,
    float  timeOfDayNorm,
    out float outAlpha
) {
    outAlpha = 0.0;

    static const float kCloudBottomY = 192.0;
    static const float kCloudTopY    = 197.0;
    float camY = g_CameraPos.y;

    float tMin = 0.0;
    float tMax = 0.0;
    if (camY < kCloudBottomY) {
        if (dir.y <= 0.015) return 0.0;
        tMin = (kCloudBottomY - camY) / dir.y;
        tMax = (kCloudTopY - camY) / dir.y;
    } else if (camY > kCloudTopY) {
        if (dir.y >= -0.015) return 0.0;
        tMin = (kCloudTopY - camY) / dir.y;
        tMax = (kCloudBottomY - camY) / dir.y;
    } else {
        tMin = 0.0;
        tMax = (dir.y >= 0.0)
            ? ((kCloudTopY - camY) / max(dir.y, 0.015))
            : ((kCloudBottomY - camY) / min(dir.y, -0.015));
    }

    if (tMin <= 0.0 || tMin > 1400.0) {
        return 0.0;
    }

    float2 drift   = float2(timeOfDayNorm * 240.0, 0.0);
    float2 p       = g_CameraPos.xz + dir.xz * tMin + drift;

    float2 cCoarse = floor(p / 48.0);
    float2 cBlock  = floor(p / 16.0);
    float  hCoarse = CloudHash2(cCoarse);
    float  hBlock  = CloudHash2(cBlock);
    float  thresh  = lerp(0.56, 0.34, rainStrength);
    float  density = hCoarse * 0.70 + hBlock * 0.30;
    if (density <= thresh) {
        return 0.0;
    }

    // Check sunlit neighbor block strictly from world-space cell center (stable under camera rotation)
    float2 sunHoriz  = (dot(sunDir.xz, sunDir.xz) > 1e-6) ? normalize(sunDir.xz) : float2(1.0, 0.0);
    float2 sunSample = (cBlock + 0.5) * 16.0 + sunHoriz * 16.0;
    float2 sunCell   = floor(sunSample / 16.0);
    float2 sunCoarse = floor(sunSample / 48.0);
    bool   sunOcc    = (CloudHash2(sunCoarse) * 0.70 + CloudHash2(sunCell) * 0.30) > thresh;

    float dayWeight = saturate(g_SunRadiance.w * 2.5 + 0.25);
    float3 sunTint  = lerp(float3(0.96, 0.97, 1.0), clamp(g_SunRadiance.rgb * 0.20 + 0.50, 0.2, 1.6), 0.65);
    float3 skyUnder = lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, 0.45) * 0.90 + float3(0.14, 0.16, 0.20);
    float3 cloudTop = sunTint * dayWeight * lerp(1.0, 0.55, rainStrength);
    float3 cloudBot = skyUnder * lerp(1.0, 0.60, rainStrength);

    float3 litCol = lerp(cloudBot, cloudTop, sunOcc ? 0.25 : 0.72);
    if (camY > kCloudTopY) {
        float sideMask = saturate((tMax - tMin) / max(tMin * 0.12, 6.0));
        litCol = lerp(cloudTop, litCol, 0.35 * sideMask);
    }

    // Subtle silver-lining forward scattering near solar disk
    float cosSun = saturate(dot(dir, sunDir));
    litCol += g_SunRadiance.rgb * (pow(cosSun, 10.0) * 0.12);

    float distFade = exp(-tMin / 700.0) * smoothstep(0.015, 0.12, abs(dir.y));
    outAlpha = saturate(lerp(0.84, 0.94, rainStrength) * distFade);
    return max(litCol, 0.0);
}

// Analytic sky dome with Rayleigh/Mie horizon gradient + world-locked blocky clouds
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

    float cloudAlpha = 0.0;
    float3 cloudCol  = EvaluateBlockyClouds(dir, sunDir, saturate(g_SkyZenith.w), g_SkyHorizon.w, cloudAlpha);
    skyColor = lerp(skyColor, cloudCol, cloudAlpha);

    return max(skyColor, 0.0);
}

#endif // VANILLART_SKY_HLSLI
