#ifndef VANILLART_SKY_HLSLI
#define VANILLART_SKY_HLSLI

#include "contract_abi.hlsli"

float CloudHash2(float2 cell) {
    float h = dot(cell, float2(127.1, 311.7));
    return frac(sin(h) * 43758.5453123);
}

// Smooth 2D value noise evaluated at integer cloud-cell centers for cohesive Complementary Reimagined cloud banks
float CloudValueNoise(float2 p) {
    float2 i = floor(p);
    float2 f = p - i;
    float2 u = f * f * (3.0 - 2.0 * f);

    float a = CloudHash2(i);
    float b = CloudHash2(i + float2(1.0, 0.0));
    float c = CloudHash2(i + float2(0.0, 1.0));
    float d = CloudHash2(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

// Fast algebraic powers to avoid transcendental pow() in per-pixel sky/cloud loops
float Pow4(float x) { float x2 = x * x; return x2 * x2; }
float Pow8(float x) { float x4 = Pow4(x); return x4 * x4; }

struct CloudLayerParams {
    float  bottomY;
    float  topY;
    float  cellSize;
    float  macroScale;
    float  detailScale;
    float  heightTiers;  // 4.0 = stepped 3D cumulus puffs, 1.0 = uniform thin wispy deck
    float  driftSpeed;
    float  baseThresh;
    float  rainThresh;
    float  baseAlpha;
    float  rainAlpha;
    float  maxDist;
    float  fadeDist;
    float2 cellAspect;
};

float SampleCloudCell(int2 cell, CloudLayerParams lp) {
    float2 p       = float2(cell) + 0.5;
    float  nMacro  = CloudValueNoise(p * lp.macroScale);
    float  nDetail = CloudValueNoise(p * lp.detailScale + float2(19.3, 7.1));
    return nMacro * 0.74 + nDetail * 0.26;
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

    float  camY        = g_CameraPos.y;
    float  tStart      = 0.0;
    float  tEnd        = 0.0;
    float3 entryNormal = float3(0.0, -1.0, 0.0);

    if (camY < lp.bottomY) {
        if (dir.y <= 0.014) return 0.0;
        float invDirY = rcp(dir.y);
        tStart        = (lp.bottomY - camY) * invDirY;
        tEnd          = (lp.topY    - camY) * invDirY;
        entryNormal   = float3(0.0, -1.0, 0.0);
    } else if (camY > lp.topY) {
        if (dir.y >= -0.014) return 0.0;
        float invDirY = rcp(dir.y);
        tStart        = (lp.topY    - camY) * invDirY;
        tEnd          = (lp.bottomY - camY) * invDirY;
        entryNormal   = float3(0.0, 1.0, 0.0);
    } else {
        tStart = 0.0;
        tEnd   = (abs(dir.y) > 0.014)
            ? ((dir.y >= 0.0 ? (lp.topY - camY) : (lp.bottomY - camY)) * rcp(dir.y))
            : lp.maxDist;
        entryNormal = float3(0.0, (dir.y >= 0.0) ? -1.0 : 1.0, 0.0);
    }

    tEnd = min(tEnd, lp.maxDist);
    if (tStart >= tEnd || tStart > lp.maxDist) {
        return 0.0;
    }

    float  thresh = lerp(lp.baseThresh, lp.rainThresh, rainStrength);
    float  slabH  = max(lp.topY - lp.bottomY, 1.0);
    float2 drift  = float2(timeOfDayNorm * lp.driftSpeed, timeOfDayNorm * (lp.driftSpeed * 0.12));

    // 2D XZ DDA through the 3D stepped-height cloud slab [bottomY, topY]
    float2 gridScale = lp.cellAspect * rcp(lp.cellSize);
    float2 p0        = (g_CameraPos.xz + dir.xz * tStart + drift) * gridScale;
    float2 dGrid     = dir.xz * gridScale;

    int2   cell  = int2(floor(p0));
    int2   stepI = int2(dGrid.x >= 0.0 ? 1 : -1, dGrid.y >= 0.0 ? 1 : -1);
    float2 invD  = float2(
        abs(dGrid.x) > 1e-6 ? rcp(abs(dGrid.x)) : 1e9,
        abs(dGrid.y) > 1e-6 ? rcp(abs(dGrid.y)) : 1e9
    );
    float2 fracP = p0 - floor(p0);
    float2 tNext = float2(
        (dGrid.x >= 0.0 ? (1.0 - fracP.x) : fracP.x) * invD.x,
        (dGrid.y >= 0.0 ? (1.0 - fracP.y) : fracP.y) * invD.y
    );

    bool   hit        = false;
    float  tHit       = tStart;
    float3 hitNormal  = entryNormal;
    float  hitColBot  = lp.bottomY;
    float  hitColTop  = lp.topY;
    float  tCellStart = tStart;

    [loop]
    for (int i = 0; i < 24; ++i) {
        float tStepNext = min(tNext.x, tNext.y);
        float tCellExit = min(tStart + tStepNext, tEnd);

        float dens = SampleCloudCell(cell, lp);
        if (dens > thresh) {
            float colBot = lp.bottomY;
            float colTop = lp.topY;
            if (lp.heightTiers > 1.5) {
                float excess   = saturate((dens - thresh) * rcp(max(1.0 - thresh, 0.05)));
                float tierFrac = max(1.0, floor(excess * lp.heightTiers + 0.999)) * rcp(lp.heightTiers);
                // Puffy stepped 3D cumulus column: slightly recessed edges, thick full-height core
                colBot = lp.bottomY + (1.0 - tierFrac) * (slabH * 0.22);
                colTop = lp.bottomY + lerp(0.36, 1.0, tierFrac) * slabH;
            }

            float y0  = camY + dir.y * tCellStart;
            float y1  = camY + dir.y * tCellExit;
            float yLo = min(y0, y1);
            float yHi = max(y0, y1);

            if (yHi >= colBot && yLo <= colTop) {
                if (y0 >= colBot && y0 <= colTop) {
                    tHit      = tCellStart;
                    hitNormal = entryNormal;
                } else if (y0 < colBot) {
                    tHit      = (colBot - camY) * rcp(max(dir.y, 1e-5));
                    hitNormal = float3(0.0, -1.0, 0.0);
                } else {
                    tHit      = (colTop - camY) * rcp(min(dir.y, -1e-5));
                    hitNormal = float3(0.0, 1.0, 0.0);
                }
                hitColBot = colBot;
                hitColTop = colTop;
                hit       = true;
                break;
            }
        }

        if (tCellExit >= tEnd) {
            break;
        }

        if (tNext.x < tNext.y) {
            tCellStart  = tStart + tNext.x;
            tNext.x    += invD.x;
            cell.x     += stepI.x;
            entryNormal = float3(-float(stepI.x), 0.0, 0.0);
        } else {
            tCellStart  = tStart + tNext.y;
            tNext.y    += invD.y;
            cell.y     += stepI.y;
            entryNormal = float3(0.0, 0.0, -float(stepI.y));
        }
    }

    if (!hit) {
        return 0.0;
    }

    float hitY       = camY + dir.y * tHit;
    float heightFrac = saturate((hitY - hitColBot) * rcp(max(hitColTop - hitColBot, 1.0)));

    // Use true sun azimuth even during late twilight (when g_SunDir flips to moon at sy = -0.06)
    float  sunElev    = g_SunRadiance.w;
    float2 lightHoriz = (dot(sunDir.xz, sunDir.xz) > 1e-6) ? normalize(sunDir.xz) : float2(1.0, 0.0);
    int2   sunStep    = int2(round(lightHoriz.x), round(lightHoriz.y));
    float  occNear    = step(thresh, SampleCloudCell(cell + sunStep, lp));
    float  occFar     = step(thresh, SampleCloudCell(cell + sunStep * 2, lp));
    float  selfShad   = saturate(occNear * 0.55 + occFar * 0.45);

    // Smooth day -> twilight -> night weights (no step at sy = -0.05)
    float dayWeight = smoothstep(-0.16, 0.22, sunElev);
    float twilight  = smoothstep(-0.18, 0.02, sunElev) * (1.0 - smoothstep(0.02, 0.24, sunElev));

    float3 dayTop   = lerp(float3(0.98, 0.99, 1.02), clamp(g_SunRadiance.rgb * 0.24 + 0.58, 0.22, 1.85), 0.70);
    float3 nightTop = float3(0.055, 0.075, 0.125);
    float3 twiTint  = float3(1.15, 0.48, 0.24) * (twilight * (1.0 - rainStrength * 0.75));
    float3 skyUnder = lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, 0.62) * 0.62 + float3(0.04, 0.06, 0.11) * dayWeight;

    float3 cloudTop = (lerp(nightTop, dayTop, dayWeight) + twiTint * 0.55) * lerp(1.0, 0.52, rainStrength);
    float3 cloudBot = skyUnder * lerp(1.0, 0.58, rainStrength);

    // High-contrast 3D Complementary Reimagined face shading:
    // Underside (-Y) is cool shaded blue-grey; vertical side walls are always noticeably brighter
    // with distinct X/Z directional contrast + strong bottom-to-top volumetric gradient.
    float sideSun  = saturate(dot(hitNormal.xz, lightHoriz) * 0.5 + 0.5);
    float axisBias = abs(hitNormal.x) * 0.10;
    float litFactor;
    if (hitNormal.y > 0.5) {
        litFactor = 1.0;
    } else if (hitNormal.y < -0.5) {
        // Underside: darker in thick cloud core, slightly softer at thin outer tiers
        float thinRim = saturate((hitColBot - lp.bottomY) * rcp(slabH * 0.22 + 1e-4));
        litFactor     = lerp(0.16, 0.34, (1.0 - selfShad * 0.65) * 0.6 + thinRim * 0.4);
    } else {
        // Vertical 3D side wall: unmistakable volumetric ramp from shaded base to bright top
        float wallBase = lerp(0.46, 0.92, sideSun * (1.0 - selfShad * 0.32)) + axisBias;
        litFactor      = saturate(lerp(wallBase * 0.66, wallBase * 1.10, heightFrac));
    }

    float3 litCol = lerp(cloudBot, cloudTop, litFactor);

    // Subtle silver-lining forward scattering near sun/moon disk
    float cosSun = saturate(dot(dir, sunDir));
    float silver = Pow8(cosSun) * cosSun * cosSun;
    litCol += g_SunRadiance.rgb * (silver * 0.12 * (1.0 - selfShad * 0.5) * (1.0 - rainStrength * 0.6));

    float distFade    = exp(-tHit * rcp(lp.fadeDist));
    float horizonFade = smoothstep(0.014, 0.14, abs(dir.y));
    outAlpha = saturate(lerp(lp.baseAlpha, lp.rainAlpha, rainStrength) * distFade * horizonFade);
    outHitT  = tHit;
    return max(litCol, 0.0);
}

// Two-layer Complementary Reimagined-style 3D volumetric cube clouds
// Lower cumulus deck: large, thick stepped 3D puffs (y=[192,224])
// Upper wispy deck: thin, elongated wispy clouds topping out at topY=324 (y=[318,324])
float3 EvaluateBlockyClouds(
    float3    dir,
    float3    sunDir,
    float     rainStrength,
    float     timeOfDayNorm,
    out float outAlpha
) {
    CloudLayerParams lowerDeck;
    lowerDeck.bottomY     = 192.0;
    lowerDeck.topY        = 224.0;
    lowerDeck.cellSize    = 14.0;
    lowerDeck.macroScale  = 0.11;
    lowerDeck.detailScale = 0.28;
    lowerDeck.heightTiers = 4.0;
    lowerDeck.driftSpeed  = 220.0;
    lowerDeck.baseThresh  = 0.55;
    lowerDeck.rainThresh  = 0.36;
    lowerDeck.baseAlpha   = 0.94;
    lowerDeck.rainAlpha   = 0.97;
    lowerDeck.maxDist     = 1800.0;
    lowerDeck.fadeDist    = 820.0;
    lowerDeck.cellAspect  = float2(1.0, 1.0);

    CloudLayerParams upperDeck;
    upperDeck.bottomY     = 318.0;
    upperDeck.topY        = 324.0;
    upperDeck.cellSize    = 12.0;
    upperDeck.macroScale  = 0.14;
    upperDeck.detailScale = 0.38;
    upperDeck.heightTiers = 1.0;
    upperDeck.driftSpeed  = 130.0;
    upperDeck.baseThresh  = 0.67;
    upperDeck.rainThresh  = 0.49;
    upperDeck.baseAlpha   = 0.34;
    upperDeck.rainAlpha   = 0.48;
    upperDeck.maxDist     = 2600.0;
    upperDeck.fadeDist    = 1300.0;
    upperDeck.cellAspect  = float2(0.45, 1.95);

    float  aLower = 0.0, tLower = 1e9;
    float  aUpper = 0.0, tUpper = 1e9;
    float3 cLower = EvaluateSingleCloudDeck(dir, sunDir, rainStrength, timeOfDayNorm, lowerDeck, aLower, tLower);
    float3 cUpper = EvaluateSingleCloudDeck(dir, sunDir, rainStrength, timeOfDayNorm, upperDeck, aUpper, tUpper);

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

// Analytic sky dome with smooth Rayleigh/twilight horizon gradient + Mie halo + two-layer 3D volumetric clouds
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

    // Smooth twilight horizon band pinned to true sun azimuth (never jumps 180 deg when g_SunDir flips to moon)
    float  twilightWeight = smoothstep(-0.18, 0.02, sunElev) * (1.0 - smoothstep(0.02, 0.24, sunElev)) * rainAtten;
    float3 trueSunHoriz   = (sunElev < -0.06) ? float3(-sunDir.x, 0.0, -sunDir.z) : float3(sunDir.x, 0.0, sunDir.z);
    float  sunAzimuthGlow = saturate(dot(normalize(float3(dir.x, 0.0, dir.z) + 1e-5), normalize(trueSunHoriz + 1e-5)) * 0.5 + 0.5);
    float  horizonBand    = Pow4(oneMinusU);
    skyBase += float3(0.46, 0.17, 0.06) * (twilightWeight * horizonBand * (0.30 + 0.70 * sunAzimuthGlow));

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