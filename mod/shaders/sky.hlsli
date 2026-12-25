#ifndef VIBRANTPT_SKY_HLSLI
#define VIBRANTPT_SKY_HLSLI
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

static const float kSkyBayer8x8[64] = {
     0.0/64.0, 32.0/64.0,  8.0/64.0, 40.0/64.0,  2.0/64.0, 34.0/64.0, 10.0/64.0, 42.0/64.0,
    48.0/64.0, 16.0/64.0, 56.0/64.0, 24.0/64.0, 50.0/64.0, 18.0/64.0, 58.0/64.0, 26.0/64.0,
    12.0/64.0, 44.0/64.0,  4.0/64.0, 36.0/64.0, 14.0/64.0, 46.0/64.0,  6.0/64.0, 38.0/64.0,
    60.0/64.0, 28.0/64.0, 52.0/64.0, 20.0/64.0, 62.0/64.0, 30.0/64.0, 54.0/64.0, 22.0/64.0,
     3.0/64.0, 35.0/64.0, 11.0/64.0, 43.0/64.0,  1.0/64.0, 33.0/64.0,  9.0/64.0, 41.0/64.0,
    51.0/64.0, 19.0/64.0, 59.0/64.0, 27.0/64.0, 49.0/64.0, 17.0/64.0, 57.0/64.0, 25.0/64.0,
    15.0/64.0, 47.0/64.0,  7.0/64.0, 39.0/64.0, 13.0/64.0, 45.0/64.0,  5.0/64.0, 37.0/64.0,
    63.0/64.0, 31.0/64.0, 55.0/64.0, 23.0/64.0, 61.0/64.0, 29.0/64.0, 53.0/64.0, 21.0/64.0
};

float SkyBayer8x8Value(uint2 bayerCoord) {
    uint2 bi = bayerCoord & 7u;
    return kSkyBayer8x8[(bi.y << 3u) | bi.x];
}

// Gentle 8x8 ordered Bayer sky dithering (0.42x step amplitude): eliminates flat concentric bands
// while keeping subtle DitherTracer character and zero harsh 4x4 screen-door checkerboard!
float3 ApplySoftBayerSkyDither(float3 col, uint2 bayerCoord, float levels, float amp) {
    float  lv    = max(levels, 3.0);
    float  d     = (SkyBayer8x8Value(bayerCoord) - 0.5) * amp * rcp(lv);
    float3 safeC = max(col, 0.0);
    float3 r     = safeC * rcp(1.0 + safeC);
    float3 p     = pow(max(r, 1e-6), 0.45);
    float3 q     = min(pow(floor(saturate(p + d) * lv + 0.5) * rcp(lv), 1.0 / 0.45), 0.996);
    return q * rcp(max(1.0 - q, 0.004));
}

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
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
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

void UnpackSkyArtFlags(out uint moonPhase, out uint skyDithMode, out uint auroraMode, out bool isColdBiome) {
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    uint pk     = uint(round(saturate(g_SkyTuningA.w) * 1024.0));
    moonPhase   = (pk >> 7u) & 7u;
    skyDithMode = pk & 3u;           // 0=Subtle Screen-Space, 1=Crisp Pixel-Art, 2=Off
    auroraMode  = (pk >> 2u) & 3u;   // 0=Auto (Cold/FullMoon), 1=Always, 2=Off
    isColdBiome = ((pk >> 4u) & 1u) != 0u;
#else
    moonPhase = 0u; skyDithMode = 0u; auroraMode = 0u; isColdBiome = false;
#endif
}

int2 SkyScreenBayerCoords(float3 d, uint skyDithMode) {
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    float4 sClip = mul(float4(d, 0.0), g_ViewProj);
    if (sClip.w > 1e-4) {
        float2 ndc = sClip.xy * rcp(sClip.w);
        float2 suv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        float  vH  = (skyDithMode == 1u) ? 270.0 : 540.0;
        float  asp = (g_RenderSize.y > 0u) ? (float(g_RenderSize.x) / float(g_RenderSize.y)) : 1.7777778;
        return int2(floor(suv * float2(vH * asp, vH)));
    }
#endif
    return SkySpherePixelCoords(d, SkyDitherGridRes());
}

struct CloudLayerParams {
    float bottomY, topY, cellSize, macroScale, detailScale, frontScale, driftSpeed, baseThresh, rainThresh, baseAlpha, rainAlpha, maxDist, fadeDist;
    float2 cellAspect;
    int numSlices, shearX, maxSteps;
    float4 sliceBias;
    float macroW, midW, fineW, streakW, vertTaper, edgeBevel, selfShadowDepth, frontContrast, windPhaseBlk, horizonFade;
};

float CloudVoxelDensityMarginContinuous(float2 finePos, int ly, CloudLayerParams lp, float thresh) {
    if (ly < 0 || ly >= lp.numSlices) return -1.0;
    float2 sc     = finePos - float2(float(ly) * float(lp.shearX), 0.0);
    float2 cp     = sc * 0.5;
    float2 fp     = sc;
    float front   = CloudValueNoise(cp * lp.frontScale + float2(7.3, -11.4));
    float frontBoost = (front - 0.50) * lp.frontContrast;
    float coreD   = CloudValueNoise(cp * lp.macroScale);
    float rimD    = CloudValueNoise(fp * lp.detailScale + float2(19.3, 7.1));
    float wispD   = CloudValueNoise(fp * (lp.detailScale * 1.45) + float2(-13.7, 27.4));
    float edgeBand = 1.0 - smoothstep(0.06, 0.22, abs(coreD - thresh));
    float wNorm   = rcp(max(lp.macroW + lp.midW + lp.fineW, 0.25));
    float cumulusField = (coreD * lp.macroW + rimD * (lp.midW * (0.65 + 0.65 * edgeBand)) + wispD * (lp.fineW * (0.45 + 0.85 * edgeBand))) * wNorm;
    float stratusCore  = CloudValueNoise(float2(cp.x * 1.85, cp.y * 0.70) * lp.macroScale + float2(31.7, -17.3));
    float stratusField = (stratusCore * (0.62 * lp.macroW + 0.20) + rimD * (0.28 * lp.midW + 0.14) + wispD * (0.35 * lp.fineW + 0.12))
                         * rcp(max(0.62 * lp.macroW + 0.28 * lp.midW + 0.35 * lp.fineW + 0.46, 0.25));
    float density = lerp(cumulusField, stratusField, saturate(lp.streakW)) + frontBoost;
    float yNorm   = ((float(ly) + 0.5) * rcp(float(lp.numSlices)) - 0.45) * 2.0;
    float dome    = Pow8(clamp(abs(yNorm), 0.001, 0.999)) * lp.vertTaper;
    float sBias   = ((ly == 0) ? lp.sliceBias.x : ((ly == 1) ? lp.sliceBias.y : ((ly == 2) ? lp.sliceBias.z : lp.sliceBias.w))) * lp.edgeBevel;
    return density - (thresh + sBias + dome);
}

bool IsCloudVoxelSolid(int2 fineCell, int ly, CloudLayerParams lp, float thresh) {
    if (ly < 0 || ly >= lp.numSlices) return false;
    int2 sc = fineCell - int2(ly * lp.shearX, 0);
    int2 coarse = int2(floor(float2(sc) * 0.5));
    float2 cp = float2(coarse) + 0.5;
    float2 fp = float2(sc) + 0.5;
    float front = CloudValueNoise(cp * lp.frontScale + float2(7.3, -11.4));
    float frontBoost = (front - 0.50) * lp.frontContrast;
    float coreD = CloudValueNoise(cp * lp.macroScale);
    float rimD  = CloudValueNoise(fp * lp.detailScale + float2(19.3, 7.1));
    float wispD = CloudValueNoise(fp * (lp.detailScale * 1.45) + float2(-13.7, 27.4));
    float edgeBand = 1.0 - smoothstep(0.06, 0.22, abs(coreD - thresh));
    // World-locked fixed-scale cumulus + stretched wispy stratus density blend (zero coordinate drift)
    float wNorm = rcp(max(lp.macroW + lp.midW + lp.fineW, 0.25));
    float cumulusField = (coreD * lp.macroW + rimD * (lp.midW * (0.65 + 0.65 * edgeBand)) + wispD * (lp.fineW * (0.45 + 0.85 * edgeBand))) * wNorm;
    float stratusCore  = CloudValueNoise(float2(cp.x * 1.85, cp.y * 0.70) * lp.macroScale + float2(31.7, -17.3));
    float stratusField = (stratusCore * (0.62 * lp.macroW + 0.20) + rimD * (0.28 * lp.midW + 0.14) + wispD * (0.35 * lp.fineW + 0.12))
                         * rcp(max(0.62 * lp.macroW + 0.28 * lp.midW + 0.35 * lp.fineW + 0.46, 0.25));
    float density      = lerp(cumulusField, stratusField, saturate(lp.streakW)) + frontBoost;
    float yNorm = ((float(ly) + 0.5) * rcp(float(lp.numSlices)) - 0.45) * 2.0;
    float dome = Pow8(clamp(abs(yNorm), 0.001, 0.999)) * lp.vertTaper;
    float sBias = ((ly == 0) ? lp.sliceBias.x : ((ly == 1) ? lp.sliceBias.y : ((ly == 2) ? lp.sliceBias.z : lp.sliceBias.w))) * lp.edgeBevel;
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
        // w77: Continuous smooth optical-depth evaluation prevents binary floor/threshold pops while panning clouds.
        float margin = CloudVoxelDensityMarginContinuous(hitGridXZ + gridStep * stepDist, sLy, lp, thresh);
        float wOcc   = smoothstep(-0.08, 0.08, margin);
        occ += wOcc * (0.22 + 0.22 * saturate((lp.topY - sy) / slabH));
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
    float maxD = lp.maxDist * lp.horizonFade;
    float fadeD = lp.fadeDist * lp.horizonFade;
    tEnd = min(tEnd, maxD);
    if (tStart >= tEnd || tStart > maxD) return 0.0;

    float thresh = lerp(lp.baseThresh, lp.rainThresh, rainStrength);
    float slabH = max(lp.topY - lp.bottomY, 1.0);
    float sliceH = slabH * rcp(float(lp.numSlices));
    float2 drift = float2(lp.windPhaseBlk * lp.driftSpeed, lp.windPhaseBlk * lp.driftSpeed * 0.14);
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
    if (!hit || tCur > maxD) return 0.0;

    float hitY = camY + dir.y * tCur;
    float heightFrac = saturate((hitY - lp.bottomY) / slabH);
    float2 hitWorldXZ = g_CameraPos.xz + dir.xz * tCur + drift;
    float2 hitGridXZ = hitWorldXZ * gridScale - hitNorm.xz * 0.04;
    float trans = exp(-ComputeCloudOpticalDepth(hitGridXZ, hitY + hitNorm.y * 0.04, sunDir, lp, thresh) * 1.05 * lp.selfShadowDepth);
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
    bool isThinCloud = (!hasAbove && !hasBelow);
    bool isHorizEdge = (!IsCloudVoxelSolid(cell + int2(1, 0), ly, lp, thresh) || !IsCloudVoxelSolid(cell + int2(-1, 0), ly, lp, thresh) ||
                        !IsCloudVoxelSolid(cell + int2(0, 1), ly, lp, thresh) || !IsCloudVoxelSolid(cell + int2(0, -1), ly, lp, thresh));
    float fringeBoost = isThinCloud ? 1.70 : (isHorizEdge ? 1.32 : 0.72);
    float g = 0.65, hgD = max(1.0 + g * g - 2.0 * g * dot(dir, sunDir), 0.08);
    float sss = trans * (0.35 + (1.0 - g * g) * rcp(hgD * sqrt(hgD)) * 0.297) * (1.0 - 0.55 * rainStrength) * sssScale * fringeBoost;
    float topGrad    = smoothstep(0.0, 1.0, heightFrac);
    float nightF     = saturate((-g_SunRadiance.w - 0.02) / 0.16);
    float dayCloudW  = smoothstep(0.02, 0.24, g_SunRadiance.w) * (1.0 - 0.65 * rainStrength);
    float nightDim   = lerp(1.0, 0.30, nightF);
    float underShade = lerp(0.46 + 0.26 * trans, 0.72 + 0.22 * trans, dayCloudW);
    float faceShade  = (hitNorm.y > 0.5) ? 1.0 : ((hitNorm.y < -0.5) ? underShade : (0.62 + 0.36 * saturate(dot(hitNorm, sunDir) * 0.5 + 0.5)));
    float3 cloudSkyAmb = lerp(g_SkyZenith.rgb * 0.78 + g_SkyHorizon.rgb * 0.54, g_SkyHorizon.rgb * 0.92 + g_SkyZenith.rgb * 0.36, topGrad) * nightDim;
    // Match Revox cool slate-navy night cloud puffs (dark soft silhouettes against the misty slate-blue night sky)
    float3 nightCloudAmb = lerp(float3(0.0028, 0.0052, 0.0088), float3(0.0068, 0.0115, 0.0180), topGrad);
    cloudSkyAmb = lerp(cloudSkyAmb, nightCloudAmb, nightF);
    // Raised lower-deck ambient sky-bounce floor on sunlit daytime undersides -> crisp silver-blue/white instead of muddy slate-grey
    float3 dayUnderBounce = (g_SkyHorizon.rgb * 0.78 + g_SkyZenith.rgb * 0.56 + float3(0.10, 0.12, 0.15) * dayCloudW) * (1.0 - 0.42 * rainStrength) * nightDim;
    float3 underSky = (hitNorm.y < -0.5) ? lerp(dayUnderBounce, float3(0.0024, 0.0046, 0.0078), nightF) : float3(0, 0, 0);
    float3 sunLit = (g_SunRadiance.rgb * lerp(0.27, 0.14, nightF)) * (faceShade * lerp(0.48, 1.10, topGrad) * trans + sss * 0.95);
    float3 cloudCol = (cloudSkyAmb * lerp(0.84, 1.08, faceShade) + underSky + sunLit) * creviceAo;
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    if (g_SkyOpticsA.w > 0.01) {
        float stormW = max(saturate(g_BiomeCloudTint.w), saturate(rainStrength * 0.65) * saturate(g_SkyOpticsA.w - 1.0));
        if (stormW > 0.04) {
            float tBeat = floor(float(g_FrameIndex & 0xFFFFu) * (1.0 / 10.0));
            float2 lCell = floor(float2(cell) * 0.125);
            float hFlash = CloudHash2(lCell + float2(tBeat * 3.17, -tBeat * 1.93));
            float flashPulse = smoothstep(0.965, 0.996, hFlash) * stormW * g_SkyOpticsA.w;
            float underW = (hitNorm.y < -0.2) ? 1.35 : 0.75;
            cloudCol += float3(0.72, 0.80, 1.25) * (flashPulse * underW * 1.85);
        }
    }
#endif
    // Smooth radial horizontal distance fade (eliminates razor-sharp diagonal DDA cutoff walls on day & night skies!)
    float horizDist = length(dir.xz) * tCur;
    float horizFade = smoothstep(maxD, maxD * 0.58, horizDist);
    float distFade  = exp(-max(horizDist - fadeD * 0.35, 0.0) * 0.0020) *
                      horizFade *
                      smoothstep(0.014, 0.095, abs(dir.y));
    if (camY >= lp.bottomY - 24.0 && camY <= lp.topY + 24.0) {
        distFade *= smoothstep(12.0, 76.0, tCur);
    }
    float baseOp = saturate(lerp(lp.baseAlpha, lp.rainAlpha, rainStrength));
    float coreOp = isThinCloud ? lerp(baseOp, 0.86, 0.45) : (isHorizEdge ? lerp(baseOp, 0.94, 0.60) : lerp(baseOp, 0.99, 0.82));
    outAlpha = saturate(coreOp * distFade);
    outHitT  = tCur;
    return cloudCol;
}

float3 EvaluateBlockyCloudsExWithDist(
    float3 rayDir,
    float3 sunDir,
    float  rainStrength,
    float  sssScale,
    float  crushLevels,
    out float outAlpha,
    out float outHitT
) {
    outHitT = 1e9;
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    if (g_BiomeSkyHorizonTint.w > 0.5) { outAlpha = 0.0; return float3(0.0, 0.0, 0.0); }
    float cov1   = saturate(g_BiomeCloudParams.x);
    float thick1 = clamp(g_BiomeCloudParams.y, 1.0, 14.0);
    float alt1   = clamp(g_BiomeCloudParams.z, 140.0, 250.0);
    float cov2   = saturate(g_BiomeCloudParams.w);
    float3 cTint = g_BiomeCloudTint.rgb;
    float macroW = g_CloudShapeLowerA.x;
    float midW   = g_CloudShapeLowerA.y;
    float fineW  = g_CloudShapeLowerA.z;
    float streakW = g_CloudShapeLowerA.w;
    float vertTaper = g_CloudShapeLowerB.x;
    float edgeBevel = g_CloudShapeLowerB.y;
    float selfShadowDepth = g_CloudShapeLowerB.z;
    float sssEff = sssScale * g_CloudShapeLowerB.w;
    float upAltOff = g_CloudShapeUpperA.x;
    float upThick  = g_CloudShapeUpperA.y;
    float upStreak = g_CloudShapeUpperA.z;
    float upOpac   = g_CloudShapeUpperA.w;
    float windPhaseBlk = g_CloudShapeMotion.x;
    float frontContrast = g_CloudShapeMotion.y;
    float horizonFade = max(g_CloudShapeMotion.z, 0.25);
#else
    float cov1   = 0.42;
    float thick1 = 6.0;
    float alt1   = 192.0;
    float cov2   = 0.25;
    float3 cTint = float3(1.0, 1.0, 1.0);
    float macroW = 0.78;
    float midW   = 0.22;
    float fineW  = 0.14;
    float streakW = 0.00;
    float vertTaper = 0.18;
    float edgeBevel = 0.55;
    float selfShadowDepth = 0.95;
    float sssEff = sssScale;
    float upAltOff = 48.0;
    float upThick  = 8.0;
    float upStreak = 0.65;
    float upOpac   = 0.72;
    float windPhaseBlk = 0.0;
    float frontContrast = 0.18;
    float horizonFade = 1.0;
#endif
    float th1 = lerp(0.74, 0.34, cov1);
    float th2 = lerp(0.84, 0.44, cov2);
    float top1 = alt1 + thick1 * 4.5;
    float alt2 = top1 + upAltOff;
    CloudLayerParams lower = { alt1, top1, 10.0, 0.11, 0.21, 0.026, 0.55, th1, min(th1, 0.43), 0.95, 1.00, 1850.0, 1100.0, float2(1.0, 1.0), 4, 0, 48, float4(0.03, -0.02, 0.02, 0.08), macroW, midW, fineW, streakW, vertTaper, edgeBevel, selfShadowDepth, frontContrast, windPhaseBlk, horizonFade };
    CloudLayerParams upper = { alt2, alt2 + upThick, 6.0, 0.12, 0.24, 0.030, 0.95, th2, min(th2, 0.52), saturate(cov2 * 1.45) * upOpac, 0.72 * upOpac, 2200.0, 1350.0, float2(0.65, 1.45), 2, 1, 24, float4(0.00, 0.075, 1.0, 1.0), macroW, midW, fineW, upStreak, vertTaper * 0.5, edgeBevel, selfShadowDepth * 0.85, frontContrast, windPhaseBlk, horizonFade };
    float aL, tL, aH = 0.0, tH = 1e9;
    float3 cL = EvaluateSingleCloudDeck(rayDir, sunDir, rainStrength, sssEff, crushLevels, lower, aL, tL) * cTint;
    float3 cH = (cov2 > 0.02 && upOpac > 0.01)
        ? (EvaluateSingleCloudDeck(rayDir, sunDir, rainStrength, sssEff, crushLevels, upper, aH, tH) * cTint)
        : float3(0.0, 0.0, 0.0);
    float3 nC = (tL <= tH) ? cL : cH, fC = (tL <= tH) ? cH : cL;
    float  nA = (tL <= tH) ? aL : aH, fA = (tL <= tH) ? aH : aL;
    outAlpha = nA + fA * (1.0 - nA);
    if (aL > 0.05 && aH > 0.05) outHitT = min(tL, tH);
    else if (aL > 0.05)         outHitT = tL;
    else if (aH > 0.05)         outHitT = tH;
    return (outAlpha > 1e-4) ? ((nC * nA + fC * fA * (1.0 - nA)) * rcp(outAlpha)) : float3(0, 0, 0);
}

float3 EvaluateBlockyCloudsEx(float3 rayDir, float3 sunDir, float rainStrength, float sssScale, float crushLevels, out float outAlpha) {
    float dummyHitT = 1e9;
    return EvaluateBlockyCloudsExWithDist(rayDir, sunDir, rainStrength, sssScale, crushLevels, outAlpha, dummyHitT);
}

float3 EvaluateBlockyClouds(float3 rayDir, float3 sunDir, float rainStrength, float sssScale, out float outAlpha) {
    return EvaluateBlockyCloudsEx(rayDir, sunDir, rainStrength, sssScale, 0.0, outAlpha);
}

// 1.2: Living 3-depth spectral pixel starfield + subtle diagonal pixel shooting stars
uint StarHash2D(int2 c, uint seed) {
    uint h = uint(c.x * 374761393) ^ uint(c.y * 668265263) ^ seed;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

float3 EvaluateMultiDepthStars(float3 d, float starVis, float starScale, float cosD, float timeS, float auroraLum = 0.0) {
    if (starVis <= 0.01 || starScale <= 0.001) return float3(0.0, 0.0, 0.0);
    float celMask  = 1.0 - saturate(Pow8(saturate(abs(cosD))) * 1.4);
    float starMask = saturate(1.0 - max(auroraLum * 1.4, 0.0));
    float baseRes  = max(SkyDitherGridRes(), 200.0);
    float3 acc     = float3(0.0, 0.0, 0.0);

    // Tier 1: Far faint cosmic dust (~0.44% spawn, crisp 1-texel pinpoint)
    int2 c1 = SkySpherePixelCoords(d, baseRes * 3.0);
    uint h1 = StarHash2D(c1, 0xA5A5A5A5u);
    if ((h1 & 0x7FFu) < 9u) {
        float m1 = float((h1 >> 11u) & 0xFFu) * (1.0 / 255.0);
        acc += float3(0.76, 0.84, 1.00) * lerp(0.04, 0.11, m1);
    }

    // Tier 2: Mid-depth stars (~0.34% spawn, O/B/A/G/K spectral tint + organic shimmer)
    int2 c2 = SkySpherePixelCoords(d, baseRes * 1.8);
    uint h2 = StarHash2D(c2, 0x3C6EF372u);
    if ((h2 & 0x7FFu) < 7u) {
        float mag2   = float((h2 >> 11u) & 0xFFu) * (1.0 / 255.0);
        float temp2  = float((h2 >> 19u) & 0xFFu) * (1.0 / 255.0);
        float phase2 = float((h2 >> 27u) & 0x1Fu) * (1.0 / 31.0);
        float twk2   = 0.78 + 0.22 * sin(timeS * 0.85 * (0.80 + phase2 * 0.65) + phase2 * 6.2831853);
        float3 col2  = (temp2 < 0.28) ? float3(0.72, 0.84, 1.00)
                     : (temp2 < 0.64) ? float3(0.98, 0.99, 1.00)
                     : (temp2 < 0.86) ? float3(1.00, 0.93, 0.76)
                                      : float3(1.00, 0.78, 0.58);
        acc += col2 * (lerp(0.14, 0.36, mag2 * mag2) * twk2);
    }

    // Tier 3: Bright pinpoint foreground stars (~0.17% spawn, crisp 1-texel spectral twinkle)
    float res3 = baseRes * 0.75;
    int2  c3   = SkySpherePixelCoords(d, res3);
    uint  h3   = StarHash2D(c3, 0x9E3779B9u);
    if ((h3 & 0xFFFu) < 7u) {
        float mag3   = float((h3 >> 12u) & 0xFFu) * (1.0 / 255.0);
        float temp3  = float((h3 >> 20u) & 0xFFu) * (1.0 / 255.0);
        float phase3 = float((h3 >> 28u) & 0x0Fu) * (1.0 / 15.0);
        float twk3   = 0.84 + 0.16 * sin(timeS * 1.15 * (0.75 + phase3 * 0.6) + phase3 * 6.2831853);
        float3 col3  = lerp(float3(0.72, 0.84, 1.00), float3(1.00, 0.84, 0.64), temp3);
        acc += col3 * (lerp(0.46, 0.88, mag3) * twk3);
    }

    // Tier 4: Rare 1-texel pixel shooting star every ~9 seconds in upper sky
    if (d.y > 0.18) {
        float slotT  = timeS * 0.11;
        uint  epoch  = uint(floor(slotT));
        float eFrac  = frac(slotT);
        uint  mh     = StarHash2D(int2(int(epoch), 17), 0x68BC21EBu);
        if ((mh & 3u) == 0u && eFrac < 0.14) {
            float uProg = eFrac * (1.0 / 0.14);
            int2  mCell = SkySpherePixelCoords(d, baseRes * 0.90);
            int2  start = int2(int((mh >> 4u) & 0xFFu) - 128, int((mh >> 12u) & 0x7Fu) + 32);
            int2  dirStep = int2(((mh & 0x100000u) != 0u) ? 1 : -1, -1);
            int2  head  = start + dirStep * int(floor(uProg * 28.0));
            int2  rel   = mCell - head;
            int   along = -(rel.x * dirStep.x + rel.y * dirStep.y);
            int   perp  = abs(rel.x * dirStep.y - rel.y * dirStep.x);
            if (perp == 0 && along >= 0 && along <= 10) {
                float fade = (1.0 - float(along) * 0.095) * sin(uProg * 3.14159265);
                acc += float3(0.88, 0.95, 1.00) * (1.35 * max(fade, 0.0));
            }
        }
    }
    return acc * (starVis * celMask * starMask * starScale);
}

// 1.2: Earth-accurate sky-spanning auroral ribbons (rose-pink lower fringe -> emerald/cyan body -> violet upper tips)
// + End violet vertical curtains. Controlled via g_SkyTuningA.w bits [6..7]: 0=Auto (Cold/FullMoon), 1=Always, 2=Off.
float3 EvaluateBlockyVerticalAurora(
    float3 dir,
    float  timeSec,
    uint   dimId,
    float  auroraStrength,
    float  endFlashIntensity,
    float  nightWeight
) {
    if (auroraStrength <= 0.001) return float3(0.0, 0.0, 0.0);
    uint mPhA, sDmA, aurMode; bool cBioA;
    UnpackSkyArtFlags(mPhA, sDmA, aurMode, cBioA);
    if (aurMode == 2u) return float3(0.0, 0.0, 0.0);

    const bool isEnd = (dimId == 2u);
    float effNight = (aurMode == 1u && !isEnd) ? max(nightWeight, 0.85) : nightWeight;
    if (!isEnd && effNight <= 0.01) return float3(0.0, 0.0, 0.0);

    float tSlow  = timeSec * 0.018;
    float azRad  = atan2(dir.z, dir.x);
    float azNorm = frac(azRad * 0.159154943 + 1.0);

    if (isEnd) {
        const float kColsA = (sDmA == 1u) ? 96.0 : 192.0;
        const float kColsB = (sDmA == 1u) ? 48.0 : 96.0;
        float angQ_A = (floor(azNorm * kColsA) + 0.5) * (6.2831853 / kColsA);
        float angQ_B = (floor(azNorm * kColsB) + 0.5) * (6.2831853 / kColsB);
        float angA   = (sDmA == 2u) ? (azNorm * 6.2831853) : angQ_A;
        float angB   = (sDmA == 2u) ? (azNorm * 6.2831853) : angQ_B;
        float yQ     = (floor(dir.y * 44.0) + 0.5) * (1.0 / 44.0);
        float yEval  = (sDmA == 2u) ? dir.y : lerp(dir.y, yQ, (sDmA == 1u) ? 0.85 : 0.30);
        float tEnd  = timeSec * 0.24;
        float waveA = 0.50 + 0.24 * sin(angA * 3.0 + tEnd * 1.15) + 0.18 * sin(angA * 7.0 - tEnd * 0.82 + 1.40) + 0.14 * sin(angA * 13.0 + tEnd * 0.58 + 2.90);
        float pillarA = smoothstep(0.40, 0.90, waveA);
        pillarA *= pillarA;
        float waveB = 0.50 + 0.28 * sin(angB * 2.0 - tEnd * 0.65 + 0.90) + 0.20 * sin(angB * 5.0 + tEnd * 0.48 + 2.10);
        float veilB = smoothstep(0.32, 0.88, waveB);
        float colHeight = lerp(0.32, 0.78, saturate(0.50 + 0.34 * sin(angA * 5.0 + tEnd * 0.45 + 1.10) + 0.24 * sin(angA * 11.0 - tEnd * 0.36 + 3.20)));
        float vBase  = smoothstep(-0.14, 0.10, yEval);
        float vTopA  = 1.0 - smoothstep(0.14, colHeight, yEval);
        float vTopB  = 1.0 - smoothstep(0.06, 0.46, yEval);
        float vBelly = exp(-pow((yEval - 0.15) * 3.4, 2.0));
        float curtain = (pillarA * vTopA * (0.60 + 0.48 * vBelly) + veilB * vTopB * 0.36) * vBase;
        curtain *= (0.82 + 0.18 * sin(angA * 37.0 + tEnd * 0.95));
        float3 col = lerp(float3(0.065, 0.014, 0.130), float3(0.175, 0.042, 0.285), smoothstep(0.06, 0.55, curtain));
        col = lerp(col, float3(0.30, 0.11, 0.46), smoothstep(0.55, 1.00, curtain) * 0.50);
        float flashBoost = 1.0 + saturate(endFlashIntensity) * 0.45;
        return col * (curtain * 0.32 * max(auroraStrength, 0.70) * flashBoost);
    }

    // Overworld: Slowly shifting & rippling overhead auroral ribbons (d.y 0.06..0.88) in crisp vertical pixel rays
    if (dir.y < 0.04) return float3(0.0, 0.0, 0.0);
    float  tFlow   = timeSec * 0.14;
    float  tShim   = timeSec * 0.55;
    float2 skyProj = dir.xz * rcp(max(dir.y + 0.22, 0.22));
    float  rayIdx  = floor(azNorm * 144.0);
    float  rayAng  = (rayIdx + 0.5) * (6.2831853 / 144.0);
    float  rayShim = 0.62 + 0.38 * sin(rayAng * 17.0 + tShim * 1.15 + 1.35 * sin(rayAng * 5.0 - tFlow * 1.3));

    // Two sweeping arcs slowly drifting & swaying across the upper hemisphere
    float driftX1   = skyProj.x + tFlow * 0.22;
    float driftX2   = skyProj.x - tFlow * 0.18;
    float sway1     = 0.09 * sin(tFlow * 0.65);
    float sway2     = 0.08 * cos(tFlow * 0.52 + 1.4);
    float arc1Coord = skyProj.y * 0.95 + 0.36 * sin(driftX1 * 1.35 + tFlow * 0.55) + 0.16 * cos(driftX1 * 2.5 - tFlow * 0.42) - 0.32 + sway1;
    float arc2Coord = skyProj.y * 0.85 - 0.32 * sin(driftX2 * 1.10 - tFlow * 0.48 + 1.2) + 0.14 * sin(driftX2 * 2.9 + tFlow * 0.36) + 0.28 + sway2;
    float band1 = exp(-pow(arc1Coord * 3.6, 2.0));
    float band2 = exp(-pow(arc2Coord * 3.2, 2.0)) * 0.78;
    float ribbon = saturate(max(band1, band2) * 1.25);

    // Altitude-true Earth auroral emission colors with gentle breathing along each vertical ray
    float rayH = saturate(ribbon * (0.72 + 0.42 * rayShim + 0.08 * sin(tShim * 0.7 + rayAng * 3.0)));
    float3 colPink   = float3(0.96, 0.24, 0.54); // lower nitrogen fringe
    float3 colGreen  = float3(0.14, 0.96, 0.56); // 557.7nm oxygen emerald core
    float3 colCyan   = float3(0.16, 0.86, 0.92); // upper-mid cyan transition
    float3 colViolet = float3(0.56, 0.28, 0.98); // high-altitude violet/magenta tips
    float3 aurCol = lerp(colPink, colGreen, smoothstep(0.12, 0.36, rayH));
    aurCol = lerp(aurCol, colCyan, smoothstep(0.52, 0.76, rayH));
    aurCol = lerp(aurCol, colViolet, smoothstep(0.76, 0.98, rayH) * 0.72);

    float elevMask = smoothstep(0.05, 0.22, dir.y) * (1.0 - smoothstep(0.78, 0.96, dir.y));
    float intensity = ribbon * rayShim * elevMask;
    if (sDmA != 2u) {
        int2  aurPx  = SkyScreenBayerCoords(dir, sDmA);
        float bThr   = SkyBayerValue(uint2(aurPx));
        float steps  = (sDmA == 1u) ? 7.0 : 12.0;
        intensity    = floor(saturate(intensity) * steps + bThr) * rcp(steps);
        float qH     = floor(saturate(rayH) * 5.0 + bThr) * 0.20;
        aurCol       = lerp(colPink, colGreen, smoothstep(0.10, 0.38, qH));
        aurCol       = lerp(aurCol, colCyan, smoothstep(0.50, 0.78, qH));
        aurCol       = lerp(aurCol, colViolet, smoothstep(0.76, 0.98, qH) * 0.72);
    }
    return aurCol * (intensity * 0.28 * effNight * auroraStrength);
}

// Crisp grid-locked procedural sun, cratered moon, and 3-depth pixel-grid stars (zero vanilla sky leaks)
float3 EvaluateCelestialAndStars(float3 d, float3 sunDir, float sunEl, float rain, float auroraLum = 0.0) {
    float3 outC = float3(0, 0, 0);
    float vis = (1.0 - 0.85 * rain) * smoothstep(-0.04, 0.04, d.y);
    if (vis <= 1e-4) return outC;
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    float starScale    = g_SkyTuningA.x;
    float moonScale    = g_SkyTuningA.y;
    float sunDiskScale = g_SkyTuningA.z;
    float timeS        = float(g_FrameIndex & 0xFFFFu) * 0.016667;
#else
    float starScale    = 1.0;
    float moonScale    = 1.0;
    float sunDiskScale = 1.0;
    float timeS        = 0.0;
#endif
    float3 refAxis = (abs(sunDir.z) < 0.9) ? float3(0, 0, 1) : float3(1, 0, 0);
    float3 sR = normalize(cross(refAxis, sunDir)), sU = cross(sunDir, sR);
    float cosD = dot(d, sunDir);
    bool  inMoonDisc = false;
    if (cosD > 0.0) {
        float2 uv = float2(dot(d, sR), dot(d, sU)) * rcp(max(cosD, 0.15));
        float box = max(abs(uv.x), abs(uv.y));
        if (sunEl >= -0.02) {
            float rOuter  = 0.046 * sunDiskScale;
            float rInner  = 0.032 * sunDiskScale;
            float sunMask = (box <= rOuter) ? 1.0 : 0.0;
            float core    = (box <= rInner) ? 1.0 : 0.0;
            float3 sCol   = lerp(float3(1.0, 0.56, 0.18), float3(1.0, 0.96, 0.86), saturate(sunEl * 3.0));
            outC += sCol * (sunMask * (10.0 + 6.0 * core)) * vis * smoothstep(-0.02, 0.04, sunEl);
        } else {
            float rMoon = 0.038 * clamp(sunDiskScale, 0.5, 2.0);
            if (box <= rMoon) {
                inMoonDisc = true;
                uint moonPhase, sDmM, aurM; bool cBioM;
                UnpackSkyArtFlags(moonPhase, sDmM, aurM, cBioM);
                float2 mUv  = uv * rcp(rMoon) * 0.5 + 0.5;
                int2   mPx  = clamp(int2(floor(mUv * 12.0)), int2(0, 0), int2(11, 11));
                float2 pN   = (float2(mPx) + 0.5) * (1.0 / 12.0);
                float litPx = 1.0;
                if (moonPhase == 1u)      litPx = (pN.x <= 0.75) ? 1.0 : 0.0;
                else if (moonPhase == 2u) litPx = (pN.x <= 0.50) ? 1.0 : 0.0;
                else if (moonPhase == 3u) litPx = (pN.x <= 0.25) ? 1.0 : 0.0;
                else if (moonPhase == 4u) litPx = 0.0;
                else if (moonPhase == 5u) litPx = (pN.x >= 0.75) ? 1.0 : 0.0;
                else if (moonPhase == 6u) litPx = (pN.x >= 0.50) ? 1.0 : 0.0;
                else if (moonPhase == 7u) litPx = (pN.x >= 0.25) ? 1.0 : 0.0;
                uint mh = uint(mPx.x * 73 + mPx.y * 151) ^ 0x5Au; mh = (mh ^ (mh >> 4u)) * 0x27d4eb2du;
                float maria  = (mPx.x >= 2 && mPx.x <= 6 && mPx.y >= 5 && mPx.y <= 9) ? 0.78 : ((mPx.x >= 7 && mPx.x <= 10 && mPx.y >= 2 && mPx.y <= 6) ? 0.82 : 1.0);
                float crater = lerp(0.76, 1.08, float(mh & 7u) * (1.0 / 7.0)) * maria;
                float edgeRim = (mPx.x == 0 || mPx.x == 11 || mPx.y == 0 || mPx.y == 11) ? 0.88 : 1.0;
                float3 litCol   = float3(0.84, 0.91, 1.06) * (4.8 * moonScale * crater * edgeRim);
                float3 earthCol = float3(0.035, 0.055, 0.095) * (0.65 + 0.35 * crater);
                outC += lerp(earthCol, litCol, litPx) * vis * smoothstep(0.0, -0.07, sunEl);
            }
        }
    }
    float starVis = inMoonDisc ? 0.0 : (saturate((-sunEl + 0.04) / 0.18) * vis * smoothstep(0.06, 0.32, d.y));
    outC += EvaluateMultiDepthStars(d, starVis, starScale, cosD, timeS, auroraLum);
    return outC;
}

// Re-architected Revox-saturated sky gradient + unified cubemap-grid 32-level RGB Bayer crush
float3 EvaluateSkyNoCloudsEx(float3 rayDir, float skySteps, float sunsetWarmth) {
    float3 d = normalize(rayDir), sunDir = normalize(g_SunDir.xyz);
    float up = saturate(d.y), sunEl = g_SunRadiance.w, rain = saturate(g_SkyZenith.w);
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    float3 bZenTint = g_BiomeSkyZenithTint.rgb;
    float3 bHorTint = g_BiomeSkyHorizonTint.rgb;
    float  dimId    = g_BiomeSkyHorizonTint.w;
    if (dimId > 0.5 && dimId < 1.5) {
        // v1.3 W1: Seamless enveloping Nether cavern dome (zero flat void horizon cut)
        float tN   = float(g_FrameIndex & 0xFFFFu) * 0.016667;
        float3 baseF = g_BiomeFogParams.rgb * 0.145;
        float band  = exp(-abs(d.y) * 3.6);
        float roofD = smoothstep(0.02, 0.72, d.y);
        float abyss = smoothstep(-0.02, -0.68, d.y);
        float wisp  = 0.5 + 0.5 * sin(d.x * 5.2 + d.z * 3.7 + tN * 0.18) * cos(d.z * 4.8 - d.y * 6.5 - tN * 0.12);
        float3 roofC  = baseF * lerp(0.54, 0.74, wisp);
        float3 abyssC = baseF * 0.46 + float3(0.040, 0.012, 0.002) * exp(-abs(d.y + 0.18) * 5.0);
        float3 dome   = (d.y >= 0.0) ? lerp(baseF * 1.08, roofC, roofD) : lerp(baseF * 1.08, abyssC, abyss);
        return dome + baseF * (band * 0.16);
    }
    if (dimId >= 1.5) {
        // v1.3 W3b: Vivid cosmic End sky (violet-indigo void, luminous horizon nebula, vertical curtains, crisp stars)
        float  timeS   = float(g_FrameIndex & 0xFFFFu) * 0.016667;
        float3 endHor  = float3(0.0095, 0.0035, 0.0210);
        float3 endZen  = float3(0.0020, 0.0008, 0.0052);
        float3 endLow  = float3(0.0012, 0.0004, 0.0030);
        float3 endVoid = (d.y >= 0.0)
            ? lerp(endHor, endZen, smoothstep(0.0, 0.55, d.y))
            : lerp(endHor, endLow, smoothstep(0.0, -0.40, d.y));
        float  nebBand = exp(-abs(d.y - 0.05) * 4.8);
        float  nebWisp = 0.5 + 0.5 * sin(d.x * 4.4 - d.z * 3.1 + timeS * 0.16) * cos(d.z * 5.6 + d.y * 7.2 - timeS * 0.12);
        endVoid       += lerp(float3(0.0070, 0.0018, 0.0155), float3(0.0035, 0.0065, 0.0140), nebWisp) * (nebBand * (0.45 + 0.55 * nebWisp));
        endVoid       += float3(0.042, 0.012, 0.088) * (g_EndFlashColorAndPhase.w * 0.35);
        float3 aurEnd  = EvaluateBlockyVerticalAurora(d, timeS, 2u, g_CloudShapeMotion.w, g_EndFlashDirAndIntensity.w, 1.0);
        endVoid       += aurEnd;
        if (g_EndFlashDirAndIntensity.w > 0.001 || g_EndFlashColorAndPhase.w > 0.001) {
            float3 fDir        = normalize(g_EndFlashDirAndIntensity.xyz);
            float  cosF        = saturate(dot(d, fDir));
            float  ang         = atan2(d.z - fDir.z, d.x - fDir.x);
            float  rays        = 0.82 + 0.18 * sin(ang * 7.0 + fDir.x * 12.0) * cos(ang * 11.0 - fDir.z * 9.0);
            float  coreMask    = pow(cosF, 24.0);
            float  burst       = (pow(cosF, 96.0) * 3.8 + pow(cosF, 10.0) * 0.85 * rays + pow(cosF, 2.5) * 0.18) * g_EndFlashColorAndPhase.w;
            float3 flashSkyCol = lerp(float3(0.48, 0.08, 0.95), float3(0.88, 0.56, 1.00), coreMask);
            endVoid           += flashSkyCol * burst;
        }
        // Gentle 8x8 ordered Bayer sky dithering (0.42x step amplitude, skips Smooth PT where skySteps < 3)
        float crushEnd = ResolveSkyCrushLevels(skySteps);
        if (crushEnd >= 3.0) {
            uint mPhE, sDmEnd, aurME; bool cBioE;
            UnpackSkyArtFlags(mPhE, sDmEnd, aurME, cBioE);
            if (sDmEnd != 2u) {
                int2  endPx = SkyScreenBayerCoords(d, sDmEnd);
                float endLv = max(crushEnd, 24.0) * 1.35;
                endVoid     = lerp(endVoid, ApplySoftBayerSkyDither(endVoid, uint2(endPx), endLv, 0.42), 0.60);
            }
        }
        float  aurLum  = dot(aurEnd, float3(0.2126, 0.7152, 0.0722));
        endVoid       += EvaluateMultiDepthStars(d, 1.0, max(g_SkyTuningA.x, 0.85), 0.0, timeS, aurLum) * 1.15;
        return max(endVoid, 0.0);
    }
#else
    float3 bZenTint = float3(1.0, 1.0, 1.0);
    float3 bHorTint = float3(1.0, 1.0, 1.0);
#endif
    float cosSun = dot(d, sunDir);
    float VdotSM1 = saturate(cosSun); VdotSM1 *= VdotSM1;
    float VdotSM2 = VdotSM1 * VdotSM1;

    // 1. Revox-inspired deeply saturated sky gradient (cobalt zenith -> luminous mid-sky -> warm/clear horizon)
    float dayT   = smoothstep(-0.04, 0.34, sunEl);
    float noonT  = smoothstep(0.14, 0.62, sunEl);
    float invNoon = 1.0 - noonT;
    float nightF = saturate((-sunEl - 0.02) / 0.14);
    float twilight = saturate(1.0 - abs(sunEl - 0.03) / 0.20) * smoothstep(-0.15, -0.02, sunEl) * (1.0 - 0.60 * rain);

    // Richly saturated Revox day sky modulated by biome zenith/horizon tints
    float  dayFactor   = saturate(sunEl * 2.5 + 0.35);
    float3 zenithCol   = g_SkyZenith.rgb * float3(0.92, 1.02, 1.18);
    float3 horizCol    = lerp(g_SkyHorizon.rgb * float3(1.08, 1.04, 1.06), float3(1.38, 0.86, 0.50) * sunsetWarmth, invNoon * (0.45 + 0.35 * VdotSM1) * (1.0 - 0.70 * rain));
    float  zLuma       = dot(zenithCol, float3(0.2126, 0.7152, 0.0722));
    float  hLuma       = dot(horizCol,  float3(0.2126, 0.7152, 0.0722));
    float3 blueTinge   = float3(0.32, 0.54, 1.00);
    float3 biomeZenCol = lerp(bZenTint, blueTinge, 0.15) * max(zLuma * 1.45, 0.18);
    float3 biomeHorCol = bHorTint * max(hLuma * 1.15, 0.12);
    zenithCol          = lerp(zenithCol, biomeZenCol, 0.85 * dayFactor);
    horizCol           = lerp(horizCol,  biomeHorCol, 0.85 * dayFactor);
    float3 dayZen      = zenithCol;
    float3 dayMid      = lerp(zenithCol * 1.18, horizCol * 0.98, 0.52);
    float3 dayHor      = horizCol;

    // Pure horizon-to-zenith gradient BEFORE Bayer dithering (radial VdotSM2 Mie aureole added AFTER dithering
    // so ApplySoftBayerSkyDither NEVER creates a 15-degree concentric bullseye ring around the sun!)
    float vGrad = pow(max(1.0 - up, 0.0), 1.85);
    float hGrad = pow(max(1.0 - up, 0.0), 3.4);
    float3 daySky = lerp(lerp(dayZen, dayMid, vGrad), dayHor, hGrad);

    // Smooth tamed golden-peach / muted-rose sunset gradient (zero neon-pink clipping!)
    float3 twiZen = float3(0.036, 0.044, 0.235);
    float3 twiMid = float3(0.340, 0.190, 0.285);
    float3 twiHor = float3(1.120, 0.500, 0.215) * sunsetWarmth;
    float3 twiSun = float3(1.480, 0.680, 0.220) * sunsetWarmth;
    float twiUp1  = pow(max(1.0 - up, 0.0), 1.55);
    float twiUp2  = pow(max(1.0 - up, 0.0), 3.2);
    float3 twiSky = lerp(lerp(twiZen, twiMid, twiUp1), twiHor, twiUp2);
    twiSky = lerp(twiSky, twiSun, twiUp2 * VdotSM1 * 0.72);
    // Soft highlight rolloff before saturation so upper sunset sky never clips to flat neon bubblegum-pink
    float twiPk = max(twiSky.r, max(twiSky.g, twiSky.b));
    if (twiPk > 1.10) {
        float tL = dot(twiSky, float3(0.2126, 0.7152, 0.0722));
        twiSky = lerp(twiSky, float3(tL * 1.18, tL * 0.88, tL * 0.68), saturate((twiPk - 1.10) * 0.35));
    }

    // A4: Softened midnight slate-navy -> gentle horizon mist gradient (zero harsh night horizon shelf)
    float3 nightZen = float3(0.0009, 0.0026, 0.0068);
    float3 nightMid = float3(0.0032, 0.0080, 0.0158);
    float3 nightHor = float3(0.0095, 0.0185, 0.0305);
    float  nUp1     = pow(max(1.0 - up, 0.0), 1.45);
    float  nUp2     = pow(max(1.0 - up, 0.0), 2.80);
    float3 nightSky = lerp(lerp(nightZen, nightMid, nUp1), nightHor, nUp2);

    float3 skyCol = lerp(lerp(daySky, nightSky, nightF), twiSky, twilight * 0.92);
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    // 1. Belt of Venus & Earth's Shadow (anti-solar twilight band, 0 extra rays)
    if (g_SkyOpticsA.y > 0.01 && twilight > 0.01 && d.y > -0.05) {
        float antiSun   = saturate((-cosSun) * 0.5 + 0.5);
        float antiMask  = antiSun * antiSun * twilight * g_SkyOpticsA.y * (1.0 - 0.65 * rain);
        float earthShad = (1.0 - smoothstep(0.00, 0.095, d.y)) * antiMask;
        float venusArch = smoothstep(0.03, 0.11, d.y) * (1.0 - smoothstep(0.11, 0.28, d.y)) * antiMask;
        skyCol = lerp(skyCol, skyCol * float3(0.55, 0.64, 0.82), saturate(earthShad * 0.68));
        skyCol += float3(0.28, 0.16, 0.20) * (venusArch * 0.36);
    }
    // 2. 1.2 Anti-Solar 7-Band ROYGBIV Pixel Rainbow (42 deg primary + Alexander's Dark Band + 51 deg reversed secondary)
    if (g_SkyOpticsA.x > 0.01 && sunEl > 0.01 && sunEl < 0.72 && d.y > 0.0) {
        float rainBowVis = max(smoothstep(0.02, 0.30, rain) * (1.0 - 0.45 * smoothstep(0.78, 1.0, rain)),
                               saturate(g_SkyOpticsA.x - 1.0) * 0.75);
        if (rainBowVis > 0.01) {
            float angDeg = acos(clamp(dot(d, -sunDir), -1.0, 1.0)) * 57.29578;
            float elFade = smoothstep(0.01, 0.10, sunEl) * (1.0 - smoothstep(0.46, 0.72, sunEl)) * smoothstep(0.0, 0.06, d.y);
            if (angDeg > 43.0 && angDeg < 50.2) {
                float alexW = sin(saturate((angDeg - 43.0) / 7.2) * 3.14159265);
                skyCol *= (1.0 - 0.09 * alexW * rainBowVis * elFade * min(g_SkyOpticsA.x, 1.5));
            }
            float pT = (angDeg - 40.0) * (1.0 / 2.8);
            float sT = (53.2 - angDeg) * (1.0 / 3.0);
            int   bIdx = -1;
            float rbInt = 0.0;
            if (pT >= 0.0 && pT < 1.0)      { bIdx = clamp(int(floor(pT * 7.0)), 0, 6); rbInt = 1.0; }
            else if (sT >= 0.0 && sT < 1.0) { bIdx = clamp(int(floor(sT * 7.0)), 0, 6); rbInt = 0.32; }
            if (bIdx >= 0) {
                static const float3 kRoygbiv[7] = {
                    float3(0.48, 0.18, 0.92), float3(0.18, 0.42, 0.98), float3(0.14, 0.84, 0.94),
                    float3(0.24, 0.92, 0.34), float3(0.98, 0.92, 0.18), float3(1.00, 0.54, 0.12), float3(0.98, 0.18, 0.14)
                };
                skyCol += kRoygbiv[bIdx] * (rbInt * rainBowVis * elFade * min(g_SkyOpticsA.x, 2.0) * 0.34);
            }
        }
    }
#endif
    // Smooth lower-hemisphere blend below horizon (eliminates stretched flat horizon bands below d.y = 0)
    if (d.y < 0.0) {
        float underT = smoothstep(0.0, -0.35, d.y);
        float3 underCol = lerp(g_SkyHorizon.rgb * 0.55, g_SkyZenith.rgb * 0.24 + float3(0.015, 0.025, 0.045), underT) * lerp(0.18, 1.0, dayT);
        float3 nightUnder = lerp(nightHor * 0.72, nightZen * 0.85, underT);
        underCol = lerp(underCol, nightUnder, nightF);
        skyCol = lerp(skyCol, underCol, underT * 0.85);
    }

    // Gentle 8x8 ordered Bayer sky dithering (0.42x step amplitude, finer steps on twilight/night):
    // Eliminates flat concentric sky bands while preserving subtle DitherTracer aesthetic (Smooth PT passes skySteps=0 -> off).
    float crushLv = ResolveSkyCrushLevels(skySteps);
    if (crushLv >= 3.0) {
        uint mPhS, sDmSky, aurMS; bool cBioS;
        UnpackSkyArtFlags(mPhS, sDmSky, aurMS, cBioS);
        if (sDmSky != 2u) {
            int2  skyPx  = SkyScreenBayerCoords(d, sDmSky);
            float skyLv  = max(crushLv, 18.0) * lerp(1.0, 1.45, max(twilight, nightF));
            float3 dCol  = ApplySoftBayerSkyDither(skyCol, uint2(skyPx), skyLv, 0.42);
            skyCol       = lerp(skyCol, dCol, lerp(0.88, 0.55, nightF));
        }
    }

    // Smooth radial Mie solar aureole + 22-degree ice halo + solar/lunar glow added AFTER skySteps dithering (zero bullseye rings!)
    skyCol += dayMid * (VdotSM2 * 0.16 * dayT * (1.0 - rain));
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    if (g_SkyOpticsA.z > 0.01 && d.y > 0.0) {
        float haloFade = (1.0 - 0.65 * rain) * smoothstep(0.0, 0.06, d.y) * g_SkyOpticsA.z;
        if (sunEl > 0.01) {
            float r22    = (cosSun - 0.9272) * 58.0;
            float ring22 = exp(-(r22 * r22));
            float py     = (d.y - sunDir.y) * 14.0;
            float parhel = ring22 * exp(-(py * py)) * 1.45;
            float3 haloC = lerp(float3(1.00, 0.88, 0.74), float3(0.84, 0.94, 1.05), saturate((cosSun - 0.915) * 45.0));
            skyCol += haloC * ((ring22 * 0.11 + parhel * 0.14) * haloFade * smoothstep(0.01, 0.12, sunEl));
        } else if (nightF > 0.05) {
            float c1     = (cosSun - 0.982) * 62.0;
            float c2     = (cosSun - 0.955) * 44.0;
            float corona = exp(-(c1 * c1)) * 0.10 + exp(-(c2 * c2)) * 0.045;
            skyCol += float3(0.68, 0.82, 1.05) * (corona * haloFade * nightF * g_SkyTuningA.y);
        }
    }
#endif
    float glareCos = saturate(cosSun);
    float glareP   = Pow8(glareCos);
    float glare    = (0.075 * rcp(1.0 - 0.925 * glareP) - 0.075) * (1.0 - 0.55 * rain);
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    float moonMistHalo = pow(glareCos, 5.0) * 0.026 * nightF * (1.0 - 0.45 * rain) * g_SkyTuningA.y;
#else
    float moonMistHalo = pow(glareCos, 5.0) * 0.026 * nightF * (1.0 - 0.45 * rain);
#endif
    float3 glareCol = lerp(float3(0.38, 0.50, 0.66), float3(1.15, 0.88, 0.62) * sunsetWarmth, dayT);
    skyCol += glareCol * (glare * lerp(0.28, 0.55, dayT) * (0.55 + 0.45 * hGrad) + moonMistHalo);
    return max(skyCol, 0.0);
}

float3 EvaluateSkyNoClouds(float3 rayDir) { return EvaluateSkyNoCloudsEx(rayDir, 0.0, 1.60); }

float3 EvaluateSkyEx(float3 rayDir, bool includeSunDisk, float skySteps, float sunsetWarmth, float cloudSss) {
    float3 d = normalize(rayDir), sunDir = normalize(g_SunDir.xyz);
    float3 skyCol = EvaluateSkyNoCloudsEx(d, skySteps, sunsetWarmth);
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    // WO-021: Nether (dimId==1) & The End (dimId==2) NEVER evaluate Overworld sun, moon, or clouds.
    if (g_BiomeSkyHorizonTint.w > 0.5) {
        return skyCol;
    }
#endif
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    // 1.2: Overworld Earth-accurate auroras (Auto: Cold Biomes or Full Moon; Always: every night; Off: disabled)
    uint   moonPhase, sDmE, aurModeE; bool isColdE;
    UnpackSkyArtFlags(moonPhase, sDmE, aurModeE, isColdE);
    float  nightAur  = saturate((-g_SunRadiance.w - 0.02) / 0.14) * (1.0 - 0.75 * saturate(g_SkyZenith.w));
    float3 owAur     = float3(0.0, 0.0, 0.0);
    bool   showOwAur = (aurModeE == 1u) || (aurModeE == 0u && (isColdE || moonPhase == 0u));
    if (showOwAur && nightAur > 0.02 && g_CloudShapeMotion.w > 0.01) {
        float timeSA = float(g_FrameIndex & 0xFFFFu) * 0.016667;
        owAur = EvaluateBlockyVerticalAurora(d, timeSA, 0u, g_CloudShapeMotion.w, 0.0, nightAur);
    }
    float owAurLum = dot(owAur, float3(0.2126, 0.7152, 0.0722));
    float3 celCol = includeSunDisk ? EvaluateCelestialAndStars(d, sunDir, g_SunRadiance.w, saturate(g_SkyZenith.w), owAurLum) : float3(0.0, 0.0, 0.0);
#else
    float3 owAur  = float3(0.0, 0.0, 0.0);
    float3 celCol = includeSunDisk ? EvaluateCelestialAndStars(d, sunDir, g_SunRadiance.w, saturate(g_SkyZenith.w), 0.0) : float3(0.0, 0.0, 0.0);
#endif
    float crushLv = ResolveSkyCrushLevels(skySteps);
    float ca = 0.0; float3 cc = EvaluateBlockyCloudsEx(d, sunDir, g_SkyZenith.w, cloudSss, crushLv, ca);
    // Strictly occlude night stars, meteors & celestials behind opaque/semi-opaque cloud cover
    float celCloudVis = 1.0 - saturate(ca * 1.15);
    skyCol += owAur + celCol * celCloudVis;
    return lerp(skyCol, cc, ca);
}

float3 EvaluateSkyBaseOnlyEx(float3 rayDir, bool includeSunDisk, float skySteps, float sunsetWarmth, float cloudAlphaOcc = 0.0) {
    float3 d = normalize(rayDir), sunDir = normalize(g_SunDir.xyz);
    float3 skyCol = EvaluateSkyNoCloudsEx(d, skySteps, sunsetWarmth);
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    if (g_BiomeSkyHorizonTint.w > 0.5) return skyCol;
    uint moonPhase, sDmB, aurModeB; bool isColdB;
    UnpackSkyArtFlags(moonPhase, sDmB, aurModeB, isColdB);
    float nightAur = saturate((-g_SunRadiance.w - 0.02) / 0.14) * (1.0 - 0.75 * saturate(g_SkyZenith.w));
    float3 owAur = float3(0.0, 0.0, 0.0);
    bool showOwAur = (aurModeB == 1u) || (aurModeB == 0u && (isColdB || moonPhase == 0u));
    if (showOwAur && nightAur > 0.02 && g_CloudShapeMotion.w > 0.01) {
        owAur = EvaluateBlockyVerticalAurora(d, float(g_FrameIndex & 0xFFFFu) * 0.016667, 0u, g_CloudShapeMotion.w, 0.0, nightAur);
    }
    float celCloudVis = 1.0 - saturate(cloudAlphaOcc * 1.15);
    if (includeSunDisk) skyCol += EvaluateCelestialAndStars(d, sunDir, g_SunRadiance.w, saturate(g_SkyZenith.w), dot(owAur, float3(0.2126, 0.7152, 0.0722))) * celCloudVis;
    skyCol += owAur;
#else
    float celCloudVis = 1.0 - saturate(cloudAlphaOcc * 1.15);
    if (includeSunDisk) skyCol += EvaluateCelestialAndStars(d, sunDir, g_SunRadiance.w, saturate(g_SkyZenith.w), 0.0) * celCloudVis;
#endif
    return skyCol;
}
float3 EvaluateSky(float3 rayDir, bool includeSunDisk) { return EvaluateSkyEx(rayDir, includeSunDisk, 0.0, 1.60, 1.0); }

float3 EvaluateSkyWithVanillaCelestialEx(float3 rayDir, float3 vanillaCel, float skySteps, float sunsetWarmth, float cloudSss) {
    // Intentionally ignores vanillaCel so vanilla Bedrock's flat sunset horizon ring & giant star quads never leak
    (void)vanillaCel;
    return EvaluateSkyEx(rayDir, true, skySteps, sunsetWarmth, cloudSss);
}

// Synchronized world-locked cloud shadow projection (1:1 density field parity with EvaluateBlockyCloudsEx & BedrockLOD!)
float EvaluateCloudShadowFactor(float3 worldPos, float3 sunDir) {
#ifdef VIBRANTPT_TEXEL_KEY_HLSLI
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_CLOUD_SHADOWS) == 0u || g_BiomeSkyHorizonTint.w > 0.5 ||
        g_SunRadiance.w <= 0.02 || g_VvParityParamsA.x <= 0.005) {
        return 1.0;
    }
    float distCam  = length(worldPos - g_CameraPos.xyz);
    float mistFade = 1.0 - smoothstep(260.0, 960.0, distCam);
    if (mistFade <= 0.005) return 1.0;
    float  sunY    = max(sunDir.y, 0.22);
    float  alt1    = clamp(g_BiomeCloudParams.z, 140.0, 250.0);
    float  alt     = max(alt1 - worldPos.y, 8.0);
    float  wind    = g_CloudShapeMotion.x * 0.55;
    float2 drift   = float2(wind, wind * 0.14);
    float2 projXZ  = worldPos.xz + sunDir.xz * (alt / sunY) + drift;
    // Exact lower-deck density field from EvaluateBlockyCloudsEx (cellSize=10.0, macro=0.11, detail=0.21, front=0.026)
    float2 fp      = projXZ * 0.10;
    float2 cp      = fp * 0.5;
    float  front   = CloudValueNoise(cp * 0.026 + float2(7.3, -11.4));
    float  coreD   = CloudValueNoise(cp * 0.11);
    float  rimD    = CloudValueNoise(fp * 0.21 + float2(19.3, 7.1));
    float  wNorm   = rcp(max(g_CloudShapeLowerA.x + g_CloudShapeLowerA.y, 0.25));
    float  dens    = (coreD * g_CloudShapeLowerA.x + rimD * g_CloudShapeLowerA.y) * wNorm + (front - 0.50) * g_CloudShapeMotion.y;
    float  thBase  = lerp(0.74, 0.34, saturate(g_BiomeCloudParams.x));
    float  thr     = lerp(thBase, min(thBase, 0.43), saturate(g_SkyZenith.w));
    float  occ     = smoothstep(thr - 0.05, thr + 0.11, dens);
    return 1.0 - occ * saturate(g_VvParityParamsA.x) * mistFade * 0.58;
#else
    return 1.0;
#endif
}
#endif
