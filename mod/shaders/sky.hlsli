#ifndef VANILLART_SKY_HLSLI
#define VANILLART_SKY_HLSLI
#include "contract_abi.hlsli"

float CloudHash2(float2 cell) { return frac(sin(dot(cell, float2(127.1, 311.7))) * 43758.5453123); }
float CloudValueNoise(float2 p) {
    float2 i = floor(p), f = p - i, u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(CloudHash2(i), CloudHash2(i + float2(1,0)), u.x), lerp(CloudHash2(i + float2(0,1)), CloudHash2(i + float2(1,1)), u.x), u.y);
}
float Pow4(float x) { float x2 = x * x; return x2 * x2; }
float Pow8(float x) { float x4 = Pow4(x); return x4 * x4; }

struct CloudLayerParams {
    float bottomY, topY, cellSize, macroScale, detailScale, driftSpeed, baseThresh, rainThresh, baseAlpha, rainAlpha, maxDist, fadeDist;
    float2 cellAspect;
};

float SampleCloudCell(int2 cell, CloudLayerParams lp) {
    float2 p = float2(cell) + 0.5;
    return CloudValueNoise(p * lp.macroScale) * 0.74 + CloudValueNoise(p * lp.detailScale + float2(19.3, 7.1)) * 0.26;
}

float ComputeCloudOpticalDepth(float2 hitGridXZ, float hitY, float3 sunDir, CloudLayerParams lp, float thresh) {
    float slabH = max(lp.topY - lp.bottomY, 1.0);
    float2 gridStep = sunDir.xz * lp.cellAspect * rcp(lp.cellSize);
    float occ = 0.0;
    [loop]
    for (int s = 1; s <= 9; ++s) {
        float stepDist = float(s) * lp.cellSize * 0.32;
        float sy = hitY + sunDir.y * stepDist;
        if (sy > lp.topY) break;
        if (SampleCloudCell(int2(floor(hitGridXZ + gridStep * stepDist)), lp) > thresh) {
            occ += 0.13 + 0.16 * saturate((lp.topY - sy) / slabH);
        }
    }
    return occ;
}

float3 EvaluateSingleCloudDeck(float3 dir, float3 sunDir, float rainStrength, float sssScale, CloudLayerParams lp, out float outAlpha, out float outHitT) {
    outAlpha = 0.0; outHitT = 1e9;
    float camY = g_CameraPos.y, tStart = 0.0, tEnd = 0.0;
    float3 entryNormal = float3(0, -1, 0);
    if (camY < lp.bottomY) {
        if (dir.y <= 0.014) return 0.0;
        float invY = rcp(dir.y); tStart = (lp.bottomY - camY) * invY; tEnd = (lp.topY - camY) * invY;
    } else if (camY > lp.topY) {
        if (dir.y >= -0.014) return 0.0;
        float invY = rcp(dir.y); tStart = (lp.topY - camY) * invY; tEnd = (lp.bottomY - camY) * invY; entryNormal = float3(0, 1, 0);
    } else {
        tEnd = (abs(dir.y) > 0.014) ? ((dir.y >= 0.0 ? (lp.topY - camY) : (lp.bottomY - camY)) * rcp(dir.y)) : lp.maxDist;
        entryNormal = float3(0, (dir.y >= 0.0) ? -1.0 : 1.0, 0);
    }
    tEnd = min(tEnd, lp.maxDist);
    if (tStart >= tEnd || tStart > lp.maxDist) return 0.0;

    float thresh = lerp(lp.baseThresh, lp.rainThresh, rainStrength), slabH = max(lp.topY - lp.bottomY, 1.0);
    float cloudTime = float(g_FrameIndex & 0xFFFFFFu) * 0.008;
    float2 drift = float2(cloudTime * lp.driftSpeed, cloudTime * lp.driftSpeed * 0.14);
    float2 gridScale = lp.cellAspect * rcp(lp.cellSize);
    float2 p0 = (g_CameraPos.xz + dir.xz * tStart + drift) * gridScale, dGrid = dir.xz * gridScale;
    int2 cell = int2(floor(p0)), stepI = int2(dGrid.x >= 0.0 ? 1 : -1, dGrid.y >= 0.0 ? 1 : -1);
    float2 invD = float2(abs(dGrid.x) > 1e-5 ? rcp(abs(dGrid.x)) : 1e9, abs(dGrid.y) > 1e-5 ? rcp(abs(dGrid.y)) : 1e9);
    float2 nextB = float2(dGrid.x >= 0.0 ? (float(cell.x) + 1.0 - p0.x) : (p0.x - float(cell.x)),
                          dGrid.y >= 0.0 ? (float(cell.y) + 1.0 - p0.y) : (p0.y - float(cell.y)));
    float2 tMax = tStart + nextB * invD;
    float tCur = tStart; float3 hitNorm = entryNormal; bool hit = false;
    [loop]
    for (int i = 0; i < 36; ++i) {
        if (tCur > tEnd) break;
        if (SampleCloudCell(cell, lp) > thresh) { hit = true; break; }
        if (tMax.x < tMax.y) { tCur = tMax.x; tMax.x += invD.x; cell.x += stepI.x; hitNorm = float3(-float(stepI.x), 0, 0); }
        else                 { tCur = tMax.y; tMax.y += invD.y; cell.y += stepI.y; hitNorm = float3(0, 0, -float(stepI.y)); }
    }
    if (!hit || tCur > lp.maxDist) return 0.0;

    float hitY = camY + dir.y * tCur, heightFrac = saturate((hitY - lp.bottomY) / slabH);
    float2 hitGridXZ = (g_CameraPos.xz + dir.xz * tCur + drift) * gridScale - hitNorm.xz * 0.025;
    float trans = exp(-ComputeCloudOpticalDepth(hitGridXZ, hitY, sunDir, lp, thresh) * 1.05);
    float g = 0.65, hgD = max(1.0 + g * g - 2.0 * g * dot(dir, sunDir), 0.08);
    float sss = trans * (0.35 + (1.0 - g * g) * rcp(hgD * sqrt(hgD)) * 0.297) * (1.0 - 0.55 * rainStrength) * sssScale;
    float faceShade = (hitNorm.y > 0.5) ? 1.0 : ((hitNorm.y < -0.5) ? (0.56 + 0.24 * trans) : (0.64 + 0.34 * saturate(dot(hitNorm, sunDir) * 0.55 + 0.45)));
    float3 skyBounce = (hitNorm.y < -0.5) ? ((g_SkyHorizon.rgb * 0.28 + g_SkyZenith.rgb * 0.14) * (1.0 - 0.4 * rainStrength)) : float3(0,0,0);
    float3 cloudCol = (g_SkyZenith.rgb * 0.52 + g_SkyHorizon.rgb * 0.48) * (faceShade * lerp(0.80, 1.08, heightFrac) * 0.92) +
                      skyBounce + (g_SunRadiance.rgb * 0.22) * (faceShade * trans * 0.85 + sss * 0.90);
    outAlpha = saturate(lerp(lp.baseAlpha, lp.rainAlpha, rainStrength) * (1.0 - smoothstep(lp.fadeDist, lp.maxDist, tCur)));
    outHitT  = tCur;
    return cloudCol;
}

float3 EvaluateBlockyClouds(float3 rayDir, float3 sunDir, float rainStrength, float sssScale, out float outAlpha) {
    CloudLayerParams lower = { 192.0, 216.0, 12.0, 0.07, 0.21, 0.55, 0.56, 0.42, 1.00, 1.00, 1850.0, 1100.0, float2(1.0, 1.0) };
    CloudLayerParams upper = { 318.0, 324.0,  9.0, 0.09, 0.26, 0.95, 0.68, 0.56, 0.55, 0.72, 2200.0, 1350.0, float2(0.65, 1.45) };
    float aL, tL, aH, tH;
    float3 cL = EvaluateSingleCloudDeck(rayDir, sunDir, rainStrength, sssScale, lower, aL, tL);
    float3 cH = EvaluateSingleCloudDeck(rayDir, sunDir, rainStrength, sssScale, upper, aH, tH);
    float3 nC = (tL <= tH) ? cL : cH, fC = (tL <= tH) ? cH : cL;
    float  nA = (tL <= tH) ? aL : aH, fA = (tL <= tH) ? aH : aL;
    outAlpha = nA + fA * (1.0 - nA);
    return (outAlpha > 1e-4) ? ((nC * nA + fC * fA * (1.0 - nA)) * rcp(outAlpha)) : float3(0,0,0);
}

static const float kSkyBayer4x4[16] = {
    0.0/16.0, 8.0/16.0, 2.0/16.0, 10.0/16.0, 12.0/16.0, 4.0/16.0, 14.0/16.0, 6.0/16.0,
    3.0/16.0, 11.0/16.0, 1.0/16.0, 9.0/16.0, 15.0/16.0, 7.0/16.0, 13.0/16.0, 5.0/16.0
};
float SkyBayerAtDir(float3 d) {
    float2 p = d.xz * rcp(abs(d.y) + 0.35);
    uint2 cell = uint2(int2(floor(p * 84.0))) & 3u;
    return kSkyBayer4x4[(cell.y << 2u) | cell.x];
}
float3 EvaluateCelestialAndStars(float3 d, float3 sunDir, float sunEl, float rain) {
    float3 outC = float3(0, 0, 0);
    float vis = (1.0 - 0.85 * rain) * smoothstep(-0.04, 0.04, d.y);
    if (vis <= 1e-4) return outC;
    float3 refAxis = (abs(sunDir.z) < 0.9) ? float3(0, 0, 1) : float3(1, 0, 0);
    float3 sR = normalize(cross(refAxis, sunDir)), sU = cross(sunDir, sR);
    float cosD = dot(d, sunDir);
    if (cosD > 0.0) {
        float2 uv = float2(dot(d, sR), dot(d, sU)) * rcp(max(cosD, 0.15));
        float box = max(abs(uv.x), abs(uv.y));
        if (sunEl >= -0.02) {
            float sunMask = 1.0 - smoothstep(0.048, 0.054, box);
            float core    = 1.0 - smoothstep(0.022, 0.048, box);
            float halo    = exp(-box * 18.0) * 0.65;
            float3 sCol   = lerp(float3(1.0, 0.42, 0.08), float3(1.0, 0.94, 0.78), saturate(sunEl * 3.5));
            outC += sCol * (sunMask * (9.0 + 7.0 * core) + halo * 2.2) * vis * smoothstep(-0.02, 0.05, sunEl);
        } else {
            float moonMask = 1.0 - smoothstep(0.038, 0.043, box);
            int2 mPx = int2(floor((uv * rcp(0.042) * 0.5 + 0.5) * 8.0));
            uint mh = uint(mPx.x * 73 + mPx.y * 151) ^ 0x5Au; mh = (mh ^ (mh >> 4u)) * 0x27d4eb2du;
            float crater = lerp(0.72, 1.08, float(mh & 7u) * (1.0 / 7.0));
            float mHalo = exp(-box * 22.0) * 0.35;
            outC += float3(0.76, 0.86, 1.05) * (moonMask * 4.8 * crater + mHalo) * vis * smoothstep(0.0, -0.08, sunEl);
        }
    }
    float nightF = saturate((-sunEl - 0.02) / 0.16) * vis * smoothstep(0.04, 0.22, d.y);
    if (nightF > 0.01) {
        int3 sCell = int3(floor(d * 115.0));
        uint sh = uint(sCell.x * 374761393 + sCell.y * 668265263 + sCell.z * 2147483647);
        sh = (sh ^ (sh >> 13u)) * 1274126177u; sh ^= (sh >> 16u);
        if ((sh & 0x3FFu) < 7u) {
            float br = 0.55 + 0.95 * (float((sh >> 10u) & 0xFFu) * (1.0 / 255.0));
            float3 stCol = lerp(float3(0.68, 0.80, 1.0), float3(1.0, 0.88, 0.70), float((sh >> 18u) & 0xFFu) * (1.0 / 255.0));
            outC += stCol * (br * nightF * 1.45);
        }
    }
    return outC;
}
float3 EvaluateSkyNoCloudsEx(float3 rayDir, float skySteps, float sunsetWarmth) {
    float3 d = normalize(rayDir), sunDir = normalize(g_SunDir.xyz);
    float up = saturate(d.y), sunEl = g_SunRadiance.w, rain = saturate(g_SkyZenith.w);
    float upS = up;
    float bayer = 0.5;
    if (skySteps >= 2.0) {
        bayer = SkyBayerAtDir(d);
        float effS = clamp(skySteps, 4.0, 18.0);
        float eWarp = pow(up, 0.65);
        float eStep = saturate(floor(eWarp * effS + bayer) * rcp(effS));
        upS = pow(eStep, 1.0 / 0.65);
    }
    float hC = Pow4(1.0 - upS), midC = saturate(1.0 - abs(upS - 0.24) * 3.0);
    float3 dayMid = lerp(g_SkyZenith.rgb, g_SkyHorizon.rgb, 0.44);
    float3 daySky = lerp(lerp(g_SkyZenith.rgb, dayMid, smoothstep(0.58, 0.16, upS)), g_SkyHorizon.rgb, hC);
    float twilight = saturate(1.0 - abs(sunEl - 0.03) / 0.17) * smoothstep(-0.14, -0.02, sunEl) * (1.0 - 0.65 * rain);
    float cosSun = saturate(dot(d, sunDir));
    float sunAz  = Pow4(cosSun) * saturate(1.0 - upS * 2.0);
    if (skySteps >= 2.0) { float hs = clamp(skySteps * 0.5, 4.0, 10.0); sunAz = saturate(floor(sunAz * hs + bayer) * rcp(hs)); }
    float3 twiSky = lerp(float3(0.032, 0.025, 0.200), float3(0.460, 0.085, 0.340), smoothstep(0.66, 0.24, upS));
    twiSky = lerp(twiSky, float3(1.180, 0.210, 0.120) * sunsetWarmth, smoothstep(0.30, 0.07, upS));
    twiSky = lerp(twiSky, float3(1.780, 0.540, 0.065) * sunsetWarmth, hC * (0.68 + 0.55 * sunAz));
    twiSky += float3(1.550, 0.440, 0.055) * (sunAz * 0.42 * sunsetWarmth);
    float3 nightSky = lerp(float3(0.0012, 0.0026, 0.011), float3(0.0055, 0.0110, 0.030), hC);
    float  nightF   = saturate((-sunEl - 0.02) / 0.14);
    float3 skyCol   = lerp(lerp(daySky, nightSky, nightF), twiSky, twilight * 0.94);
    float mie = Pow8(cosSun) * (0.18 + 0.36 * hC + 0.14 * midC);
    if (skySteps >= 2.0) { float ms = clamp(skySteps * 0.5, 4.0, 10.0); mie = saturate(floor(mie * ms + bayer) * rcp(ms)); }
    return max(skyCol + g_SunRadiance.rgb * (mie * 0.14), 0.0);
}
float3 EvaluateSkyNoClouds(float3 rayDir) { return EvaluateSkyNoCloudsEx(rayDir, 0.0, 1.15); }
float3 EvaluateSkyEx(float3 rayDir, bool includeSunDisk, float skySteps, float sunsetWarmth, float cloudSss) {
    float3 d = normalize(rayDir), sunDir = normalize(g_SunDir.xyz), skyCol = EvaluateSkyNoCloudsEx(d, skySteps, sunsetWarmth);
    if (includeSunDisk) skyCol += EvaluateCelestialAndStars(d, sunDir, g_SunRadiance.w, saturate(g_SkyZenith.w));
    float ca = 0.0; float3 cc = EvaluateBlockyClouds(d, sunDir, g_SkyZenith.w, cloudSss, ca);
    return lerp(skyCol, cc, ca);
}
float3 EvaluateSky(float3 rayDir, bool includeSunDisk) { return EvaluateSkyEx(rayDir, includeSunDisk, 0.0, 1.15, 1.0); }
float3 EvaluateSkyWithVanillaCelestialEx(float3 rayDir, float3 vanillaCel, float skySteps, float sunsetWarmth, float cloudSss) {
    float3 d = normalize(rayDir), sunDir = normalize(g_SunDir.xyz);
    float3 skyCol = EvaluateSkyNoCloudsEx(d, skySteps, sunsetWarmth) + EvaluateCelestialAndStars(d, sunDir, g_SunRadiance.w, saturate(g_SkyZenith.w)) + vanillaCel * 2.0;
    float ca = 0.0; float3 cc = EvaluateBlockyClouds(d, sunDir, g_SkyZenith.w, cloudSss, ca);
    return lerp(skyCol, cc, ca);
}
#endif