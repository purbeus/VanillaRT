#ifndef VANILLART_SKY_HLSLI
#define VANILLART_SKY_HLSLI
#include "contract_abi.hlsli"

// Fast branchless integer hash (replaces slow SFU sin() in cloud raymarching)
float CloudHash2(float2 cell) {
    int2 ic = int2(floor(cell));
    uint h  = uint(ic.x * 374761393) ^ uint(ic.y * 668265263) ^ 0x9E3779B9u;
    h       = (h ^ (h >> 13u)) * 1274126177u;
    return float((h ^ (h >> 16u)) & 0xFFFFu) * (1.0 / 65535.0);
}
float CloudValueNoise(float2 p) {
    float2 i = floor(p), f = p - i, u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(CloudHash2(i), CloudHash2(i + float2(1, 0)), u.x),
                lerp(CloudHash2(i + float2(0, 1)), CloudHash2(i + float2(1, 1)), u.x), u.y);
}
float Pow4(float x) { float x2 = x * x; return x2 * x2; }
float Pow8(float x) { float x4 = Pow4(x); return x4 * x4; }

static const float kSkyBayer4x4[16] = {
    0.0/16.0, 8.0/16.0, 2.0/16.0, 10.0/16.0, 12.0/16.0, 4.0/16.0, 14.0/16.0, 6.0/16.0,
    3.0/16.0, 11.0/16.0, 1.0/16.0, 9.0/16.0, 15.0/16.0, 7.0/16.0, 13.0/16.0, 5.0/16.0
};

// Seamless Equal-Area Latitude-Ring Spherical Pixel Grid:
// Uniform 1:1 square pixels from horizon to zenith with ZERO cubemap corner seams or pole pinching.
int2 SkySpherePixelCoords(float3 d, float sphereRes) {
    float res       = clamp(sphereRes, 64.0, 640.0);
    float theta     = acos(clamp(d.y, -1.0, 1.0));
    float phi       = atan2(d.z, d.x);
    int   ring      = int(floor(theta * (res * 0.318309886)));
    float ringTheta = (float(ring) + 0.5) * (3.14159265 * rcp(res));
    float ringCols  = max(4.0, round(res * 2.0 * sin(ringTheta)));
    int   col       = int(floor((phi * 0.159154943 + 0.5) * ringCols));
    return int2(col, ring);
}

float SkyDitherGridRes() {
#ifdef VANILLART_TEXEL_KEY_HLSLI
    return clamp(g_SkyCloudParams.z, 64.0, 640.0);
#else
    return 240.0;
#endif
}

float SkyBayerValue(uint2 bayerCoord) {
    uint2 bi = bayerCoord & 3u;
    return kSkyBayer4x4[(bi.y << 2u) | bi.x];
}

// Perceptual tone-compressed 4x4 RGB Bayer crush (exact N levels when levels = N - 1)
float3 ApplyPerceptualBayerCrushRGB(float3 col, uint2 bayerCoord, float levels) {
    float lv = max(levels, 3.0);
    float d  = (SkyBayerValue(bayerCoord) - 0.5) * rcp(lv);
    float3 safeC = max(col, 0.0);
    float3 r     = safeC * rcp(1.0 + safeC);
    float3 p     = pow(max(r, 1e-6), 0.45);
    float3 q     = min(pow(floor(saturate(p + d) * lv + 0.5) * rcp(lv), 1.0 / 0.45), 0.996);
    return q * rcp(max(1.0 - q, 0.004));
}

float ResolveSkyCrushLevels(float skySteps) {
    return (skySteps >= 3.0) ? max(skySteps - 1.0, 3.0) : 0.0;
}

struct CloudLayerParams {
    float bottomY, topY, cellSize, macroScale, detailScale, frontScale, driftSpeed, baseThresh, rainThresh, baseAlpha, rainAlpha, maxDist, fadeDist;
    float2 cellAspect;
    int numSlices, shearX, maxSteps;
    float4 sliceBias;
};

bool IsCloudVoxelSolid(int2 fineCell, int ly, CloudLayerParams lp, float thresh) {
    if (ly < 0 || ly >= lp.numSlices) return false;
    int2 sc = fineCell - int2(ly * lp.shearX, 0);
    int2 coarse = int2(floor(float2(sc) * 0.5));
    float2 cp = float2(coarse) + 0.5;
    float2 fp = float2(sc) + 0.5;
    float front = CloudValueNoise(cp * lp.frontScale + float2(7.3, -11.4));
    float frontBoost = (front - 0.50) * 0.18;
    float coreD = CloudValueNoise(cp * lp.macroScale);
    float rimD  = CloudValueNoise(fp * lp.detailScale + float2(19.3, 7.1));
    float wispD = CloudValueNoise(fp * (lp.detailScale * 1.45) + float2(-13.7, 27.4));
    float edgeBand = 1.0 - smoothstep(0.06, 0.22, abs(coreD - thresh));
    float density = coreD * 0.78 + rimD * (0.14 + 0.16 * edgeBand) + wispD * (0.08 * edgeBand) + frontBoost;
    float yNorm = ((float(ly) + 0.5) * rcp(float(lp.numSlices)) - 0.45) * 2.0;
    float dome = Pow8(clamp(abs(yNorm), 0.001, 0.999)) * 0.18;
    float sBias = (ly == 0) ? lp.sliceBias.x : ((ly == 1) ? lp.sliceBias.y : ((ly == 2) ? lp.sliceBias.z : lp.sliceBias.w));
    return density > (thresh + sBias + dome);
}

float ComputeCloudOpticalDepth(float2 hitGridXZ, float hitY, float3 sunDir, CloudLayerParams lp, float thresh) {
    float slabH = max(lp.topY - lp.bottomY, 1.0);
    float sliceH = slabH * rcp(float(lp.numSlices));
    float2 gridStep = sunDir.xz * lp.cellAspect * rcp(lp.cellSize);
    float occ = 0.0;
    [loop] for (int s = 1; s <= 5; ++s) {
        float stepDist = float(s) * lp.cellSize * 0.72;
        float sy = hitY + sunDir.y * stepDist;
        if (sy >= lp.topY) break;
        int sLy = int(floor((sy - lp.bottomY) * rcp(sliceH)));
        if (sLy < 0 || sLy >= lp.numSlices) continue;
        if (IsCloudVoxelSolid(int2(floor(hitGridXZ + gridStep * stepDist)), sLy, lp, thresh)) {
            occ += 0.22 + 0.22 * saturate((lp.topY - sy) / slabH);
        }
    }
    return occ;
}

float3 EvaluateSingleCloudDeck(float3 dir, float3 sunDir, float rainStrength, float sssScale, float crushLevels, CloudLayerParams lp, out float outAlpha, out float outHitT) {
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

    float thresh = lerp(lp.baseThresh, lp.rainThresh, rainStrength);
    float slabH = max(lp.topY - lp.bottomY, 1.0);
    float sliceH = slabH * rcp(float(lp.numSlices));
    float cloudTime = float(g_FrameIndex & 0xFFFFFFu) * 0.008;
    float2 drift = float2(cloudTime * lp.driftSpeed, cloudTime * lp.driftSpeed * 0.14);
    float2 gridScale = lp.cellAspect * rcp(lp.cellSize);
    float2 p0 = (g_CameraPos.xz + dir.xz * tStart + drift) * gridScale, dGrid = dir.xz * gridScale;
    int2 cell = int2(floor(p0)), stepI = int2(dGrid.x >= 0.0 ? 1 : -1, dGrid.y >= 0.0 ? 1 : -1);
    float2 invD = float2(abs(dGrid.x) > 1e-5 ? rcp(abs(dGrid.x)) : 1e9, abs(dGrid.y) > 1e-5 ? rcp(abs(dGrid.y)) : 1e9);
    float2 nextB = float2(dGrid.x >= 0.0 ? (float(cell.x) + 1.0 - p0.x) : (p0.x - float(cell.x)),
                          dGrid.y >= 0.0 ? (float(cell.y) + 1.0 - p0.y) : (p0.y - float(cell.y)));
    float2 tMax = tStart + nextB * invD;
    int ly = (camY < lp.bottomY) ? 0 : ((camY > lp.topY) ? (lp.numSlices - 1) : clamp(int(floor((camY - lp.bottomY) * rcp(sliceH))), 0, lp.numSlices - 1));
    int stepY = (dir.y >= 0.0) ? 1 : -1;
    float invDY = (abs(dir.y) > 1e-5) ? (sliceH * rcp(abs(dir.y))) : 1e9;
    float py0 = ((camY + dir.y * tStart) - lp.bottomY) * rcp(sliceH);
    float nextY = (camY < lp.bottomY || camY > lp.topY) ? 1.0 : ((dir.y >= 0.0) ? (1.0 - frac(py0)) : max(frac(py0), 1e-4));
    float tMaxY = tStart + nextY * invDY;
    float tCur = tStart; float3 hitNorm = entryNormal; bool hit = false;
    [loop] for (int i = 0; i < lp.maxSteps; ++i) {
        if (tCur > tEnd || ly < 0 || ly >= lp.numSlices) break;
        if (IsCloudVoxelSolid(cell, ly, lp, thresh)) { hit = true; break; }
        if (tMax.x <= tMax.y && tMax.x <= tMaxY) { tCur = tMax.x; tMax.x += invD.x; cell.x += stepI.x; hitNorm = float3(-float(stepI.x), 0.0, 0.0); }
        else if (tMax.y <= tMaxY)                 { tCur = tMax.y; tMax.y += invD.y; cell.y += stepI.y; hitNorm = float3(0.0, 0.0, -float(stepI.y)); }
        else                                      { tCur = tMaxY;  tMaxY  += invDY;  ly     += stepY;   hitNorm = float3(0.0, -float(stepY), 0.0); }
    }
    if (!hit || tCur > lp.maxDist) return 0.0;

    float hitY = camY + dir.y * tCur;
    float heightFrac = saturate((hitY - lp.bottomY) / slabH);
    float2 hitWorldXZ = g_CameraPos.xz + dir.xz * tCur + drift;
    float2 hitGridXZ = hitWorldXZ * gridScale - hitNorm.xz * 0.04;
    float trans = exp(-ComputeCloudOpticalDepth(hitGridXZ, hitY + hitNorm.y * 0.04, sunDir, lp, thresh) * 1.05);
    bool hasAbove = IsCloudVoxelSolid(cell, ly + 1, lp, thresh);
    bool hasBelow = IsCloudVoxelSolid(cell, ly - 1, lp, thresh);
    float creviceAo = 1.0;
    if (hitNorm.y > 0.5) {
        int occN = (IsCloudVoxelSolid(cell + int2(1, 0), ly + 1, lp, thresh) ? 1 : 0) + (IsCloudVoxelSolid(cell + int2(-1, 0), ly + 1, lp, thresh) ? 1 : 0) +
                   (IsCloudVoxelSolid(cell + int2(0, 1), ly + 1, lp, thresh) ? 1 : 0) + (IsCloudVoxelSolid(cell + int2(0, -1), ly + 1, lp, thresh) ? 1 : 0);
        creviceAo = 1.0 - float(occN) * 0.045;
    } else if (abs(hitNorm.y) < 0.5) {
        int2 adj = cell + int2(int(round(hitNorm.x)), int(round(hitNorm.z)));
        if (IsCloudVoxelSolid(adj, ly - 1, lp, thresh)) creviceAo *= 0.88;
        if (IsCloudVoxelSolid(adj, ly + 1, lp, thresh)) creviceAo *= 0.90;
    } else {
        if (hasAbove) creviceAo = 0.93;
    }
    float fringeBoost = (!hasAbove && !hasBelow) ? 1.45 : 1.0;
    float g = 0.65, hgD = max(1.0 + g * g - 2.0 * g * dot(dir, sunDir), 0.08);
    float sss = trans * (0.35 + (1.0 - g * g) * rcp(hgD * sqrt(hgD)) * 0.297) * (1.0 - 0.55 * rainStrength) * sssScale * fringeBoost;
    float topGrad = smoothstep(0.0, 1.0, heightFrac);
    float faceShade = (hitNorm.y > 0.5) ? 1.0 : ((hitNorm.y < -0.5) ? (0.42 + 0.26 * trans) : (0.58 + 0.38 * saturate(dot(hitNorm, sunDir) * 0.5 + 0.5)));
    float nightF = saturate((-g_SunRadiance.w - 0.02) / 0.16);
    float nightDim = lerp(1.0, 0.30, nightF);
    float3 cloudSkyAmb = lerp(g_SkyZenith.rgb * 0.78 + g_SkyHorizon.rgb * 0.50, g_SkyHorizon.rgb * 0.90 + g_SkyZenith.rgb * 0.32, topGrad) * nightDim;
    // Match Revox cool slate-navy night cloud puffs (dark soft silhouettes against the misty slate-blue night sky)
    float3 nightCloudAmb = lerp(float3(0.0028, 0.0052, 0.0088), float3(0.0068, 0.0115, 0.0180), topGrad);
    cloudSkyAmb = lerp(cloudSkyAmb, nightCloudAmb, nightF);
    float3 underSky = (hitNorm.y < -0.5) ? (lerp((g_SkyZenith.rgb * 0.50 + g_SkyHorizon.rgb * 0.46) * (1.0 - 0.45 * rainStrength) * nightDim, float3(0.0024, 0.0046, 0.0078), nightF)) : float3(0, 0, 0);
    float3 sunLit = (g_SunRadiance.rgb * lerp(0.27, 0.14, nightF)) * (faceShade * lerp(0.45, 1.10, topGrad) * trans + sss * 0.95);
    float3 cloudCol = (cloudSkyAmb * lerp(0.72, 1.05, faceShade) + underSky + sunLit) * creviceAo;
    if (crushLevels >= 3.0) {
        // World-locked 4x4 Bayer crush on cloud voxel surfaces (matches 32-level terrain Bayer crush)
        int2 cB;
        if (abs(hitNorm.y) > 0.5)      cB = int2(floor(hitWorldXZ * 1.25));
        else if (abs(hitNorm.x) > 0.5) cB = int2(floor(float2(hitWorldXZ.y, hitY) * 1.25));
        else                           cB = int2(floor(float2(hitWorldXZ.x, hitY) * 1.25));
        cloudCol = ApplyPerceptualBayerCrushRGB(cloudCol, uint2(cB), crushLevels);
    }
    float distFade = saturate((lp.maxDist - tCur) * rcp(max(lp.maxDist - lp.fadeDist * 0.55, 1.0)));
    outAlpha = saturate(lerp(lp.baseAlpha, lp.rainAlpha, rainStrength) * min(distFade, 0.88));
    outHitT  = tCur;
    return cloudCol;
}

float3 EvaluateBlockyCloudsEx(float3 rayDir, float3 sunDir, float rainStrength, float sssScale, float crushLevels, out float outAlpha) {
    CloudLayerParams lower = { 192.0, 222.0, 10.0, 0.11, 0.21, 0.026, 0.55, 0.60, 0.43, 0.95, 1.00, 1850.0, 1100.0, float2(1.0, 1.0), 4, 0, 32, float4(0.03, -0.02, 0.02, 0.08) };
    CloudLayerParams upper = { 318.0, 326.0, 6.0, 0.12, 0.24, 0.030, 0.95, 0.67, 0.54, 0.55, 0.72, 2200.0, 1350.0, float2(0.65, 1.45), 2, 1, 24, float4(0.00, 0.075, 1.0, 1.0) };
    float aL, tL, aH, tH;
    float3 cL = EvaluateSingleCloudDeck(rayDir, sunDir, rainStrength, sssScale, crushLevels, lower, aL, tL);
    float3 cH = EvaluateSingleCloudDeck(rayDir, sunDir, rainStrength, sssScale, crushLevels, upper, aH, tH);
    float3 nC = (tL <= tH) ? cL : cH, fC = (tL <= tH) ? cH : cL;
    float  nA = (tL <= tH) ? aL : aH, fA = (tL <= tH) ? aH : aL;
    outAlpha = nA + fA * (1.0 - nA);
    return (outAlpha > 1e-4) ? ((nC * nA + fC * fA * (1.0 - nA)) * rcp(outAlpha)) : float3(0, 0, 0);
}

float3 EvaluateBlockyClouds(float3 rayDir, float3 sunDir, float rainStrength, float sssScale, out float outAlpha) {
    return EvaluateBlockyCloudsEx(rayDir, sunDir, rainStrength, sssScale, 0.0, outAlpha);
}

// Crisp grid-locked procedural sun, cratered moon, and 1x1 pixel-grid stars (zero vanilla sky leaks)
float3 EvaluateCelestialAndStars(float3 d, float3 sunDir, float sunEl, float rain) {
    float3 outC = float3(0, 0, 0);
    float vis = (1.0 - 0.85 * rain) * smoothstep(-0.04, 0.04, d.y);
    if (vis <= 1e-4) return outC;
    float3 refAxis = (abs(sunDir.z) < 0.9) ? float3(0, 0, 1) : float3(1, 0, 0);
    float3 sR = normalize(cross(refAxis, sunDir)), sU = cross(sunDir, sR);
    float cosD = dot(d, sunDir);
    if (cosD > 0.0) {
        float2 uv = float2(dot(d, sR), dot(d, sU)) * rcp(max(cosD, 0.15));
        // Snap sun/moon disc onto crisp 16x16 angular pixel cells
        float box = max(abs(uv.x), abs(uv.y));
        if (sunEl >= -0.02) {
            float sunMask = (box <= 0.046) ? 1.0 : 0.0;
            float core    = (box <= 0.032) ? 1.0 : 0.0;
            float3 sCol   = lerp(float3(1.0, 0.56, 0.18), float3(1.0, 0.96, 0.86), saturate(sunEl * 3.0));
            outC += sCol * (sunMask * (10.0 + 6.0 * core)) * vis * smoothstep(-0.02, 0.04, sunEl);
        } else {
            float moonMask = (box <= 0.036) ? 1.0 : 0.0;
            int2 mPx = int2(floor((uv * rcp(0.036) * 0.5 + 0.5) * 8.0));
            uint mh = uint(mPx.x * 73 + mPx.y * 151) ^ 0x5Au; mh = (mh ^ (mh >> 4u)) * 0x27d4eb2du;
            float crater = lerp(0.72, 1.08, float(mh & 7u) * (1.0 / 7.0));
            outC += float3(0.78, 0.88, 1.08) * (moonMask * 5.0 * crater) * vis * smoothstep(0.0, -0.07, sunEl);
        }
    }
    // Fine 1x1 pixel stars locked to seamless equal-area spherical grid (fade softly into Revox misty night horizon)
    float starVis = saturate((-sunEl + 0.04) / 0.18) * vis * smoothstep(0.06, 0.32, d.y);
    if (starVis > 0.01) {
        // Suppress stars right next to the moon/sun
        float celMask = 1.0 - saturate(Pow8(saturate(abs(cosD))) * 1.4);
        int2  sCell   = SkySpherePixelCoords(d, max(SkyDitherGridRes() * 2.0, 400.0));
        uint  sh      = uint(sCell.x * 374761393) ^ uint(sCell.y * 668265263) ^ 0xA5A5A5A5u;
        sh = (sh ^ (sh >> 13u)) * 1274126177u; sh ^= (sh >> 16u);
        if ((sh & 0x1FFu) < 3u) {
            float mag = float((sh >> 9u) & 0xFFu) * (1.0 / 255.0);
            float br  = (0.30 + 1.05 * (mag * mag));
            float3 stCol = lerp(float3(0.68, 0.84, 1.04), float3(1.00, 0.90, 0.74), float((sh >> 17u) & 0xFFu) * (1.0 / 255.0));
            outC += stCol * (br * starVis * celMask * 1.05);
        }
    }
    return outC;
}

// Re-architected Revox-saturated sky gradient + unified cubemap-grid 32-level RGB Bayer crush
float3 EvaluateSkyNoCloudsEx(float3 rayDir, float skySteps, float sunsetWarmth) {
    float3 d = normalize(rayDir), sunDir = normalize(g_SunDir.xyz);
    float up = saturate(d.y), sunEl = g_SunRadiance.w, rain = saturate(g_SkyZenith.w);
    float cosSun = dot(d, sunDir);
    float VdotSM1 = saturate(cosSun); VdotSM1 *= VdotSM1;
    float VdotSM2 = VdotSM1 * VdotSM1;

    // 1. Revox-inspired deeply saturated sky gradient (cobalt zenith -> luminous mid-sky -> warm/clear horizon)
    float dayT   = smoothstep(-0.04, 0.34, sunEl);
    float noonT  = smoothstep(0.14, 0.62, sunEl);
    float invNoon = 1.0 - noonT;
    float nightF = saturate((-sunEl - 0.02) / 0.14);
    float twilight = saturate(1.0 - abs(sunEl - 0.03) / 0.20) * smoothstep(-0.15, -0.02, sunEl) * (1.0 - 0.60 * rain);

    // Richly saturated Revox day sky: deep cobalt-indigo zenith -> periwinkle mid -> bright sky/golden-peach horizon
    float3 dayZen = g_SkyZenith.rgb * float3(0.92, 1.02, 1.18);
    float3 dayMid = lerp(g_SkyZenith.rgb * float3(1.45, 1.65, 1.52), g_SkyHorizon.rgb * float3(0.88, 0.94, 1.10), 0.56);
    float3 dayHor = lerp(g_SkyHorizon.rgb * float3(1.08, 1.04, 1.06), float3(1.38, 0.86, 0.50) * sunsetWarmth, invNoon * (0.45 + 0.35 * VdotSM1) * (1.0 - 0.70 * rain));

    float vGrad = pow(max(1.0 - up, 0.0), 1.85 - VdotSM2 * 0.45);
    float hGrad = pow(max(1.0 - up, 0.0), 3.4);
    float3 daySky = lerp(lerp(dayZen, dayMid, vGrad), dayHor, hGrad);
    daySky *= (1.0 + VdotSM2 * 0.18 * (1.0 - rain));

    // Smooth sunset / twilight gradient (zero hard horizontal band)
    float3 twiZen = float3(0.030, 0.032, 0.340);
    float3 twiMid = float3(0.420, 0.145, 0.460);
    float3 twiHor = float3(1.420, 0.460, 0.165) * sunsetWarmth;
    float3 twiSun = float3(1.850, 0.720, 0.140) * sunsetWarmth;
    float twiUp1  = pow(max(1.0 - up, 0.0), 1.55);
    float twiUp2  = pow(max(1.0 - up, 0.0), 3.2);
    float3 twiSky = lerp(lerp(twiZen, twiMid, twiUp1), twiHor, twiUp2);
    twiSky = lerp(twiSky, twiSun, twiUp2 * VdotSM1 * 0.75);

    // Revox-calibrated cool slate-navy -> luminous misty slate-teal night sky (matches skyColors.glsl linear HDR)
    float3 nightZen = float3(0.0009, 0.0030, 0.0076);
    float3 nightMid = float3(0.0042, 0.0105, 0.0198);
    float3 nightHor = float3(0.0150, 0.0275, 0.0425);
    float  nUp1     = pow(max(1.0 - up, 0.0), 1.75);
    float  nUp2     = pow(max(1.0 - up, 0.0), 3.60);
    float3 nightSky = lerp(lerp(nightZen, nightMid, nUp1), nightHor, nUp2);

    float3 skyCol = lerp(lerp(daySky, nightSky, nightF), twiSky, twilight * 0.92);

    // Smooth Revox-style solar/lunar atmospheric glare + humid night moon mist halo
    float glareCos = saturate(cosSun);
    float glareP   = Pow8(glareCos);
    float glare    = (0.075 * rcp(1.0 - 0.925 * glareP) - 0.075) * (1.0 - 0.55 * rain);
    float moonMistHalo = pow(glareCos, 5.0) * 0.026 * nightF * (1.0 - 0.45 * rain);
    float3 glareCol = lerp(float3(0.38, 0.50, 0.66), float3(1.15, 0.88, 0.62) * sunsetWarmth, dayT);
    skyCol += glareCol * (glare * lerp(0.28, 0.55, dayT) * (0.55 + 0.45 * hGrad) + moonMistHalo);

    // Smooth lower-hemisphere blend below horizon (eliminates stretched flat horizon bands below d.y = 0)
    if (d.y < 0.0) {
        float underT = smoothstep(0.0, -0.35, d.y);
        float3 underCol = lerp(g_SkyHorizon.rgb * 0.55, g_SkyZenith.rgb * 0.24 + float3(0.015, 0.025, 0.045), underT) * lerp(0.18, 1.0, dayT);
        float3 nightUnder = lerp(nightHor * 0.72, nightZen * 0.85, underT);
        underCol = lerp(underCol, nightUnder, nightF);
        skyCol = lerp(skyCol, underCol, underT * 0.85);
    }

    // Seamless spherical equal-area Bayer crush controlled by SKY_DITHER_SIZE & SKY_BIT_CRUSH
    // Gently soften dither in ultra-dark midnight sky (< 0.012 luma) so dark lower horizon never shows coarse 0/1 blocks
    float crushLv = ResolveSkyCrushLevels(skySteps);
    if (crushLv >= 3.0) {
        int2 skyCell = SkySpherePixelCoords(d, SkyDitherGridRes());
        float3 crushed = ApplyPerceptualBayerCrushRGB(skyCol, uint2(skyCell), crushLv);
        float skyLuma  = dot(skyCol, float3(0.2126, 0.7152, 0.0722));
        float darkBlend = smoothstep(0.018, 0.055, skyLuma);
        skyCol = lerp(skyCol, crushed, darkBlend);
    }
    return max(skyCol, 0.0);
}

float3 EvaluateSkyNoClouds(float3 rayDir) { return EvaluateSkyNoCloudsEx(rayDir, 0.0, 1.60); }

float3 EvaluateSkyEx(float3 rayDir, bool includeSunDisk, float skySteps, float sunsetWarmth, float cloudSss) {
    float3 d = normalize(rayDir), sunDir = normalize(g_SunDir.xyz);
    float3 skyCol = EvaluateSkyNoCloudsEx(d, skySteps, sunsetWarmth);
    if (includeSunDisk) skyCol += EvaluateCelestialAndStars(d, sunDir, g_SunRadiance.w, saturate(g_SkyZenith.w));
    float crushLv = ResolveSkyCrushLevels(skySteps);
    float ca = 0.0; float3 cc = EvaluateBlockyCloudsEx(d, sunDir, g_SkyZenith.w, cloudSss, crushLv, ca);
    return lerp(skyCol, cc, ca);
}

float3 EvaluateSky(float3 rayDir, bool includeSunDisk) { return EvaluateSkyEx(rayDir, includeSunDisk, 0.0, 1.60, 1.0); }

float3 EvaluateSkyWithVanillaCelestialEx(float3 rayDir, float3 vanillaCel, float skySteps, float sunsetWarmth, float cloudSss) {
    // Intentionally ignores vanillaCel so vanilla Bedrock's flat sunset horizon ring & giant star quads never leak
    (void)vanillaCel;
    return EvaluateSkyEx(rayDir, true, skySteps, sunsetWarmth, cloudSss);
}
#endif
