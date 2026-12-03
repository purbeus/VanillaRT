#ifndef VANILLART_SKY_HLSLI
#define VANILLART_SKY_HLSLI

#include "contract_abi.hlsli"

float CloudHash2(float2 cell) {
    float h = dot(cell, float2(127.1, 311.7));
    return frac(sin(h) * 43758.5453123);
}

// Fast algebraic powers to avoid transcendental pow() in per-pixel sky/cloud loops
float Pow4(float x) { float x2 = x * x; return x2 * x2; }
float Pow8(float x) { float x4 = Pow4(x); return x4 * x4; }

struct CloudLayerParams {
    float  bottomY;
    float  topY;
    float  cellSize;
    float  coarseSize;
    float  driftSpeed;
    float  baseThresh;
    float  rainThresh;
    float  baseAlpha;
    float  rainAlpha;
    float  maxDist;
    float  fadeDist;
    float2 cellAspect;
};

float SampleCloudDensity(float2 worldXZ, CloudLayerParams lp) {
    float2 scaled  = worldXZ * lp.cellAspect;
    float2 cCoarse = floor(scaled * rcp(lp.coarseSize));
    float2 cBlock  = floor(scaled * rcp(lp.cellSize));
    return CloudHash2(cCoarse) * 0.68 + CloudHash2(cBlock) * 0.32;
}

float3 EvaluateSingleCloudDeck(
    float3           dir,
    float3           sunDir,
    float            rainStrength,
    float            timeOfDayNorm,
    CloudLayerParams lp,
    out float        outAlpha,
    out float        outHitT
) {
    outAlpha = 0.0;
    outHitT  = 1e9;

    float camY = g_CameraPos.y;
    float tMin = 0.0;
    float tMax = 0.0;

    if (camY < lp.bottomY) {
        if (dir.y <= 0.012) return 0.0;
        float invDirY = rcp(dir.y);
        tMin = (lp.bottomY - camY) * invDirY;
        tMax = (lp.topY    - camY) * invDirY;
    } else if (camY > lp.topY) {
        if (dir.y >= -0.012) return 0.0;
        float invDirY = rcp(dir.y);
        tMin = (lp.topY    - camY) * invDirY;
        tMax = (lp.bottomY - camY) * invDirY;
    } else {
        tMin = 0.0;
        tMax = (dir.y >= 0.0)
            ? ((lp.topY - camY) * rcp(max(dir.y, 0.012)))
            : ((lp.bottomY - camY) * rcp(min(dir.y, -0.012)));
    }

    if (tMin <= 0.0 || tMin > lp.maxDist) {
        return 0.0;
    }

    float2 drift  = float2(timeOfDayNorm * lp.driftSpeed, timeOfDayNorm * (lp.driftSpeed * 0.12));
    float2 pEntry = g_CameraPos.xz + dir.xz * tMin + drift;
    float  thresh = lerp(lp.baseThresh, lp.rainThresh, rainStrength);
    float  dens   = SampleCloudDensity(pEntry, lp);
    if (dens <= thresh) {
        return 0.0;
    }

    // World-locked cell-center neighbor check for beveled sun shading & self-shadow depth
    float2 scaled     = pEntry * lp.cellAspect;
    float2 cBlock     = floor(scaled * rcp(lp.cellSize));
    float2 cellFrac   = frac(scaled * rcp(lp.cellSize));
    float2 cellCenter = ((cBlock + 0.5) * lp.cellSize) * rcp(lp.cellAspect);

    float2 sunHoriz = (dot(sunDir.xz, sunDir.xz) > 1e-6) ? normalize(sunDir.xz) : float2(1.0, 0.0);
    float  sunStep  = lp.cellSize;
    float  occNear  = step(thresh, SampleCloudDensity(cellCenter + sunHoriz * sunStep, lp));
    float  occFar   = step(thresh, SampleCloudDensity(cellCenter + sunHoriz * (sunStep * 2.0), lp));
    float  selfShad = saturate(occNear * 0.65 + occFar * 0.35);

    // Subtle Complementary Reimagined cube bevel on sun-facing cell edge
    float2 edgeDist  = min(cellFrac, 1.0 - cellFrac);
    float  bevelMask = 1.0 - smoothstep(0.0, 0.18, min(edgeDist.x, edgeDist.y));
    float  sunEdge   = saturate(dot(cellFrac - 0.5, sunHoriz) * 2.0 + 0.5);
    float  bevelLit  = bevelMask * sunEdge * (1.0 - occNear);

    float  sunElev   = g_SunRadiance.w;
    float  dayWeight = saturate(sunElev * 3.0 + 0.28);
    float  twilight  = saturate(1.0 - abs(sunElev - 0.04) * 5.0);

    float3 sunTint  = lerp(float3(0.96, 0.98, 1.0), clamp(g_SunRadiance.rgb * 0.22 + 0.48, 0.18, 1.75), 0.72);
    float3 twiTint  = float3(1.15, 0.56, 0.32) * (twilight * (1.0 - rainStrength * 0.75));
    float3 skyUnder = lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, 0.42) * 0.88 + float3(0.10, 0.12, 0.16) * dayWeight;

    float3 cloudTop = (sunTint * dayWeight + twiTint * 0.45) * lerp(1.0, 0.52, rainStrength);
    float3 cloudBot = skyUnder * lerp(1.0, 0.58, rainStrength);

    float  litFactor = saturate(lerp(0.76, 0.22, selfShad) + bevelLit * 0.22);
    float3 litCol    = lerp(cloudBot, cloudTop, litFactor);

    // View-dependent side/top thickness shading when viewing from above the deck
    if (camY > lp.topY) {
        float sideMask = saturate((tMax - tMin) * rcp(max(tMin * 0.10, 6.0)));
        litCol = lerp(cloudTop, litCol, 0.38 * sideMask);
    }

    // Silver-lining forward scattering near solar disk
    float cosSun = saturate(dot(dir, sunDir));
    float silver = Pow8(cosSun) * cosSun * cosSun;
    litCol += g_SunRadiance.rgb * (silver * 0.14 * (1.0 - selfShad * 0.5) * (1.0 - rainStrength * 0.6));

    // Clean horizon & distance fade (no hard cutoff pop)
    float distFade    = exp(-tMin * rcp(lp.fadeDist));
    float horizonFade = smoothstep(0.012, 0.13, abs(dir.y));
    outAlpha = saturate(lerp(lp.baseAlpha, lp.rainAlpha, rainStrength) * distFade * horizonFade);
    outHitT  = tMin;
    return max(litCol, 0.0);
}

// Two-layer Complementary Reimagined-style cube clouds (lower cumulus + upper thin wispy deck)
float3 EvaluateBlockyClouds(
    float3    dir,
    float3    sunDir,
    float     rainStrength,
    float     timeOfDayNorm,
    out float outAlpha
) {
    CloudLayerParams lowerDeck;
    lowerDeck.bottomY    = 192.0;
    lowerDeck.topY       = 198.0;
    lowerDeck.cellSize   = 16.0;
    lowerDeck.coarseSize = 48.0;
    lowerDeck.driftSpeed = 240.0;
    lowerDeck.baseThresh = 0.56;
    lowerDeck.rainThresh = 0.34;
    lowerDeck.baseAlpha  = 0.86;
    lowerDeck.rainAlpha  = 0.94;
    lowerDeck.maxDist    = 1450.0;
    lowerDeck.fadeDist   = 680.0;
    lowerDeck.cellAspect = float2(1.0, 1.0);

    CloudLayerParams upperDeck;
    upperDeck.bottomY    = 268.0;
    upperDeck.topY       = 271.0;
    upperDeck.cellSize   = 24.0;
    upperDeck.coarseSize = 72.0;
    upperDeck.driftSpeed = 145.0;
    upperDeck.baseThresh = 0.66;
    upperDeck.rainThresh = 0.48;
    upperDeck.baseAlpha  = 0.42;
    upperDeck.rainAlpha  = 0.55;
    upperDeck.maxDist    = 2200.0;
    upperDeck.fadeDist   = 1050.0;
    upperDeck.cellAspect = float2(1.0, 1.65);

    float  aLower = 0.0, tLower = 1e9;
    float  aUpper = 0.0, tUpper = 1e9;
    float3 cLower = EvaluateSingleCloudDeck(dir, sunDir, rainStrength, timeOfDayNorm, lowerDeck, aLower, tLower);
    float3 cUpper = EvaluateSingleCloudDeck(dir, sunDir, rainStrength, timeOfDayNorm, upperDeck, aUpper, tUpper);

    // Front-to-back depth-sorted compositing (artifact-free below, between, or above decks)
    bool   lowerFront = (tLower <= tUpper);
    float3 frontCol   = lowerFront ? cLower : cUpper;
    float  frontA     = lowerFront ? aLower : aUpper;
    float3 backCol    = lowerFront ? cUpper : cLower;
    float  backA      = lowerFront ? aUpper : aLower;

    float  remA   = 1.0 - frontA;
    float  totalA = frontA + remA * backA;
    outAlpha      = saturate(totalA);

    if (totalA <= 1e-4) {
        return 0.0;
    }
    return (frontCol * frontA + backCol * (remA * backA)) * rcp(totalA);
}

// Analytic sky dome with Rayleigh/twilight horizon gradient + Mie halo + two-layer cube clouds
float3 EvaluateSky(float3 rayDir, bool includeSunDisk) {
    float3 dir    = normalize(rayDir);
    float3 sunDir = normalize(g_SunDir.xyz);

    float upFactor  = saturate(dir.y);
    float oneMinusU = 1.0 - upFactor;
    float horizon   = oneMinusU * oneMinusU * oneMinusU;
    float3 skyBase  = lerp(g_SkyZenith.rgb, g_SkyHorizon.rgb, horizon);

    float rainStrength = saturate(g_SkyZenith.w);
    float rainAtten    = 1.0 - rainStrength * 0.65;
    float sunElev      = g_SunRadiance.w;

    // Warm twilight horizon band near sunrise/sunset, aligned with FrameConstants
    float twilightWeight = saturate(1.0 - abs(sunElev - 0.02) * 4.5) * rainAtten;
    float sunAzimuthGlow = saturate(dot(normalize(float3(dir.x, 0.0, dir.z) + 1e-5), normalize(float3(sunDir.x, 0.0, sunDir.z) + 1e-5)) * 0.5 + 0.5);
    float horizonBand    = Pow4(oneMinusU);
    skyBase += float3(0.42, 0.16, 0.06) * (twilightWeight * horizonBand * (0.35 + 0.65 * sunAzimuthGlow));

    // Mie forward scattering halo around sun/moon (algebraic powers)
    float cosSun = saturate(dot(dir, sunDir));
    float c4     = Pow4(cosSun);
    float c8     = c4 * c4;
    float c12    = c8 * c4;
    float c32    = Pow4(c8);
    float c96    = c32 * c32 * c32;
    float mie    = c12 * 0.35 + c96 * 0.85;
    float3 skyColor = skyBase + g_SunRadiance.rgb * (mie * 0.14 * rainAtten);

    if (includeSunDisk) {
        float diskCos = cos(max(g_SunDir.w, 0.00465) * 2.2);
        float disk    = smoothstep(diskCos - 0.0005, diskCos + 0.0002, dot(dir, sunDir));
        skyColor     += g_SunRadiance.rgb * (disk * 4.0 * rainAtten);
    }

    float cloudAlpha = 0.0;
    float3 cloudCol  = EvaluateBlockyClouds(dir, sunDir, rainStrength, g_SkyHorizon.w, cloudAlpha);
    skyColor = lerp(skyColor, cloudCol, cloudAlpha);

    return max(skyColor, 0.0);
}

#endif // VANILLART_SKY_HLSLI