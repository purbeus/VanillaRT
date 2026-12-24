// VanillaRT Stage B4v: Half-Resolution Temporal Volumetric Sun Scattering & Blocklight Mist (cs_6_5)
#include "texel_key.hlsli"
#include "brdf.hlsli"
#include "ray_helpers.hlsli"
#include "sky.hlsli"

float3 EvalVolumetricSunScattering(float3 viewDir, float maxDist, float skyVis, bool isSkyRay, float2 pixCoord, inout uint rng) {
    uint volQ = GetVolumetricQuality();
    if (volQ == 0u) return float3(0.0, 0.0, 0.0);
    if (!isSkyRay && maxDist < 6.0 && skyVis < 0.02) return float3(0.0, 0.0, 0.0);
    uint dimIdS = uint(round(g_BiomeSkyHorizonTint.w));
    if (dimIdS == 2u) {
        if (g_EndFlashDirAndIntensity.w <= 0.002) return float3(0.0, 0.0, 0.0);
        float3 fDir = normalize(g_EndFlashDirAndIntensity.xyz);
        float  cosF = dot(viewDir, fDir);
        if (cosF < -0.20) return float3(0.0, 0.0, 0.0);
        float  mMaxE = isSkyRay ? 80.0 : min(max(maxDist - 0.35, 0.0), 80.0);
        if (mMaxE < 2.5) return float3(0.0, 0.0, 0.0);
        float  gE = 0.62;
        float  dHgE = max(1.0 + gE * gE - 2.0 * gE * cosF, 0.05);
        float  phaseE = (1.0 - gE * gE) * rcp(12.5663706 * dHgE * sqrt(dHgE));
        float  xiE = isSkyRay ? 0.5 : NextFloat(rng);
        float  eAcc = 0.0;
        float  dtE = (mMaxE - 2.0) * (1.0 / 3.0);
        [unroll] for (uint es = 0u; es < 3u; ++es) {
            float tE = 2.0 + (float(es) + xiE) * dtE;
            float vE = TraceOpaqueShadowVisibility(viewDir * tE, fDir, 0.08, 128.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
            eAcc += vE * exp(-tE * 0.022) * dtE;
        }
        float  eFade  = smoothstep(0.002, 0.08, g_EndFlashDirAndIntensity.w);
        float3 eShaft = g_EndFlashColorAndPhase.rgb * (eAcc * phaseE * 0.0075 * g_EndFlashDirAndIntensity.w * eFade * max(g_LightingTuningA.z, 0.25));
        return min(eShaft, float3(0.65, 0.24, 0.85));
    }
    float sunLuma = dot(g_SunRadiance.rgb, float3(0.2126, 0.7152, 0.0722));
    if (sunLuma <= 1e-4) return float3(0.0, 0.0, 0.0);
    float3 sunDir  = normalize(g_SunDir.xyz);
    float  sunEl   = g_SunRadiance.w;
    bool   isNight = (sunEl < -0.02);
    float  cosT    = dot(viewDir, sunDir);
    if (!isNight && cosT < -0.15) return float3(0.0, 0.0, 0.0);

    float marchMax = isSkyRay ? (isNight ? 96.0 : 88.0) : min(max(maxDist - 0.25, 0.0), isNight ? 96.0 : 88.0);
    if (marchMax < 2.2) return float3(0.0, 0.0, 0.0);

    // w39k-2: Seal enclosed halls against low-elevation sunrise/sunset horizon rays escaping the streamed TLAS.
    if (!isSkyRay && !isNight && skyVis < 0.14 && sunEl < 0.28) {
        float roofA = TraceOpaqueShadowVisibility(viewDir * (marchMax * 0.45), float3(0.0, 1.0, 0.0), 0.1, 48.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT);
        if (roofA < 0.5) {
            float roofB = TraceOpaqueShadowVisibility(viewDir * (marchMax * 0.80), float3(0.0, 1.0, 0.0), 0.1, 48.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT);
            if (roofB < 0.5) return float3(0.0, 0.0, 0.0);
        }
    }

    bool   lowSunSky = (isSkyRay && !isNight && sunEl > -0.02 && sunEl < 0.25);
    // w83: Smoothly damp high-elevation sky volumetric scattering (zero terrain godrays above viewDir.y > 0.28)
    // and avoid full-amplitude quarter-res IGN spatial jumps on sky rays so 8x upsampling never creates rings under clouds.
    float  skyElevMask = isSkyRay ? (1.0 - smoothstep(0.10, 0.28, viewDir.y)) : 1.0;
    if (skyElevMask <= 1e-4) return float3(0.0, 0.0, 0.0);
    uint   steps     = lowSunSky
        ? ((volQ >= 2u) ? 6u : 4u)
        : ((volQ >= 2u) ? ((!isNight && cosT > 0.40) ? 4u : 3u)
                        : ((!isNight && cosT > 0.55) ? 3u : 2u));
    float  invSteps  = rcp(float(steps));
    float  ignSky    = frac(52.9829189 * frac(dot(pixCoord, float2(0.06711056, 0.00583715))));
    float  xi        = isSkyRay ? (0.5 + (ignSky - 0.5) * 0.20) : NextFloat(rng);
    float  lowSunAtt   = lowSunSky ? lerp(0.52, 1.0, smoothstep(-0.02, 0.25, sunEl)) : 1.0;
    uint   visMask     = isSkyRay ? (RAY_MASK_OPAQUE | RAY_MASK_ENTITY) : (RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY);
    bool   hasAtlasVol = HasRealBlockAtlas();
    float3 visAcc      = float3(0.0, 0.0, 0.0);
    float  tPrev       = 1.2;
    [loop] for (uint s = 0u; s < steps; ++s) {
        float u0   = (float(s) + xi) * invSteps;
        float u1   = float(s + 1u) * invSteps;
        float t    = 1.2 + (marchMax - 1.2) * (u0 * u0 * 0.65 + u0 * 0.35);
        float tEnd = 1.2 + (marchMax - 1.2) * (u1 * u1 * 0.65 + u1 * 0.35);
        float dt   = max(tEnd - tPrev, 0.25);
        tPrev      = tEnd;
        float3 pRel = viewDir * t;
        float3 visRGB;
        if (!isSkyRay && !isNight && t <= 44.0) {
            float3 tVis = TraceTintedShadowVisibility(pRel, sunDir, 0.05, 96.0, visMask, hasAtlasVol);
            float  tMaxC = max(tVis.r, max(tVis.g, tVis.b));
            float  tMinC = min(tVis.r, min(tVis.g, tVis.b));
            float  chromaW = smoothstep(0.10, 0.38, tMaxC - tMinC);
            visRGB = tVis * (1.0 + 0.75 * chromaW);
        } else {
            float visS = TraceOpaqueShadowVisibility(pRel, sunDir, 0.05, 96.0, visMask);
            visRGB = float3(visS, visS, visS);
        }
        float  hDen = isNight
            ? (0.42 + 0.88 * exp(-max(g_CameraPos.y + pRel.y - 63.0, 0.0) * 0.032))
            : (0.65 + 0.55 * exp(-max(g_CameraPos.y + pRel.y - 64.0, 0.0) * 0.025));
        float  stepAttn = lerp(lowSunAtt * (0.65 + 0.35 * (float(s) * invSteps)), 1.0, smoothstep(-0.02, 0.25, sunEl));
        visAcc     += visRGB * (dt * hDen * exp(-t * (isNight ? 0.011 : 0.014)) * (lowSunSky ? stepAttn : 1.0));
    }
    visAcc *= skyElevMask;
    if (max(visAcc.r, max(visAcc.g, visAcc.b)) <= 1e-4) return float3(0.0, 0.0, 0.0);

    float fogBoost = 0.70 + 0.45 * saturate(g_FogParams.y);
    if (isNight) {
        float  moonFade   = smoothstep(-0.02, -0.14, sunEl);
        float  vDotUM     = pow(1.0 - saturate(max(viewDir.y, 0.0)), 1.65);
        float  vDotLM     = 0.42 + 0.58 * saturate(cosT * 0.5 + 0.5);
        float  dM         = max(1.0 + 0.45 * 0.45 - 2.0 * 0.45 * cosT, 0.08);
        float  hgMoon     = (1.0 - 0.45 * 0.45) * rcp(12.5663706 * dM * sqrt(dM));
        float  nightPhase = (0.30 + 0.70 * vDotUM) * vDotLM + hgMoon * 0.48;
        float  cScaleM    = g_BlocklightGroupScale1.w;
        float3 mistTint   = float3(0.50, 0.76, 1.02);
        float3 moonShaft  = g_SunRadiance.rgb * mistTint * (visAcc * nightPhase * 0.0014 * fogBoost * moonFade * cScaleM);
        return min(moonShaft, float3(0.032, 0.052, 0.080));
    }

    float  sunsetFac = exp(-pow(max(sunEl - 0.06, 0.0) * 5.2, 2.0)) * smoothstep(-0.06, 0.03, sunEl);
    float  d1        = max(1.0 + 0.74 * 0.74 - 2.0 * 0.74 * cosT, 0.035);
    float  hgTight   = (1.0 - 0.74 * 0.74) * rcp(12.5663706 * d1 * sqrt(d1));
    float  d2        = max(1.0 + 0.30 * 0.30 - 2.0 * 0.30 * cosT, 0.08);
    float  hgWide    = (1.0 - 0.30 * 0.30) * rcp(12.5663706 * d2 * sqrt(d2));
    float  phase     = hgTight * 0.82 + hgWide * 0.24;
    float  horizonW  = 0.45 + 0.55 * pow(1.0 - saturate(abs(viewDir.y)), 1.6);
    float  cScale    = g_BlocklightGroupScale1.z;
    float  density   = lerp(0.0024, 0.0062, sunsetFac) * fogBoost * horizonW;
    float3 warmTint  = lerp(float3(1.0, 0.96, 0.88), float3(1.18, 0.82, 0.52), sunsetFac * saturate(g_SkyCloudParams.y));
    float3 shaftCol  = g_SunRadiance.rgb * warmTint * (visAcc * phase * density * cScale * g_LightingTuningA.z);
    return min(shaftCol, float3(1.15, 0.95, 0.78) * max(g_LightingTuningA.z, 1.0));
}

float3 EvalVolumetricBlocklight(float3 viewDir, float maxDist, float skyVis, bool isSkyRay, inout uint rng) {
    uint volQ = GetVolumetricQuality();
    if (volQ == 0u || maxDist < 6.0) return float3(0.0, 0.0, 0.0);
    bool  isNetherV = (g_BiomeSkyHorizonTint.w > 0.5 && g_BiomeSkyHorizonTint.w < 1.5);
    bool  isEndV    = (g_BiomeSkyHorizonTint.w >= 1.5);
    float nightW    = (isNetherV || isEndV) ? 1.0 : saturate((-g_SunRadiance.w - 0.01) / 0.14);
    if (isSkyRay && nightW < 0.05) return float3(0.0, 0.0, 0.0);
    float envSky    = (maxDist > 22.0) ? max(skyVis, 0.88) : skyVis;
    float sceneMult = isNetherV ? (isSkyRay ? 0.95 : 1.35) : (isEndV ? (isSkyRay ? 0.80 : 1.15) : lerp(lerp(0.55, 0.22, envSky), isSkyRay ? 0.52 : 0.82, nightW));
    float marchCap  = isSkyRay ? lerp(32.0, 96.0, nightW) : lerp(40.0, 96.0, nightW);
    float marchDist = min(maxDist, marchCap);
    if (marchDist <= 4.5 || g_LightGridCellSize != 8u || g_LightGridIndexCount != 32768u || g_EmissiveLightCount == 0u) return float3(0, 0, 0);

    float3 blScale  = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
    uint   numSteps = (volQ >= 2u) ? 3u : 2u;
    uint   lightCap = (volQ >= 2u) ? 16u : 12u;
    float  invSteps = rcp(float(numSteps));
    float  xi       = NextFloat(rng);
    float3 volRaw   = 0.0;
    float  tStart   = 4.0;
    float  tPrev    = tStart;
    [loop] for (uint step = 0u; step < numSteps; ++step) {
        float u0   = (float(step) + xi) * invSteps;
        float u1   = float(step + 1u) * invSteps;
        float t    = tStart + (marchDist - tStart) * (0.62 * u0 * u0 + 0.38 * u0);
        float tEnd = tStart + (marchDist - tStart) * (0.62 * u1 * u1 + 0.38 * u1);
        float dt   = max(tEnd - tPrev, 0.35);
        tPrev      = tEnd;
        float3 pRel   = viewDir * t;
        float3 pWorld = g_CameraPos.xyz + pRel;
        int3 tc = int3(floor((pWorld - float3(g_LightGridOrigin)) * 0.125));
        if (any(tc < 0) || any(tc >= int3(32, 32, 32))) continue;
        uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
        uint nNear = min(g_LightGridIndices[cBase], lightCap);
        uint vSlot = 0xFFFFFFFFu; float vWSum = 0.0, vW = 0.0; float3 vRad = 0.0;
        [loop] for (uint k = 0u; k < nNear; ++k) {
            uint lSlot = g_LightGridIndices[cBase + 1u + k];
            if (lSlot >= g_EmissiveLightCount) continue;
            EmissiveLight cl = g_EmissiveLights[lSlot];
            if (cl.radius <= 0.0) continue;
            float maxR = (isNetherV || isEndV) ? min(cl.radius * 0.85, 13.5) : min(cl.radius * 0.68, 10.5);
            float3 toL = cl.position - pWorld; float d2 = dot(toL, toL);
            if (d2 >= maxR * maxR) continue;
            float invDist = rsqrt(max(d2, 1e-6));
            float3 L = toL * invDist;
            float cosT = dot(L, viewDir);
            float dHg = max(1.25 - 1.0 * cosT, 0.06);
            float phase = 0.75 * rcp(12.5663706 * dHg * sqrt(dHg));
            float rn2 = d2 * rcp(max(maxR * maxR, 0.25));
            float win = saturate(1.0 - rn2);
            float3 scRad = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win * win) * rcp(d2 + 1.25) * (0.38 + 0.62 * phase));
            float w = dot(scRad, float3(0.2126, 0.7152, 0.0722));
            if (w <= 0.0015) continue;
            vWSum += w;
            if (NextFloat(rng) * vWSum < w) { vSlot = lSlot; vW = w; vRad = scRad; }
        }
        if (vSlot != 0xFFFFFFFFu && vW > 1e-5) {
            EmissiveLight l = g_EmissiveLights[vSlot];
            float3 toL = l.position - pWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
            float clr = ((l.blockTypeId & 0x80000000u) != 0u) ? 0.60 : 0.20;
            float vis = (dist <= clr + 0.05 || t > 52.0) ? 1.0 : TraceOpaqueShadowVisibility(pRel, L, 0.02, max(dist - clr, 0.02), RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
            if (vis > 0.0) {
                float vMult = min(vWSum * rcp(max(vW, 1e-6)), 8.0);
                float rnRamp   = saturate(t * (1.0 / 30.0));
                float nearRamp = rnRamp * rnRamp;
                float skyElev  = isSkyRay ? pow(1.0 - saturate(max(viewDir.y, 0.0)), 2.2) : 1.0;
                float farEnv   = saturate(1.0 - t * (1.0 / 108.0));
                float dens     = lerp(0.0028, 0.0042, nightW);
                volRaw += min(vRad * vMult, float3(2.8, 2.8, 2.8)) * (dt * dens * nearRamp * farEnv * skyElev * sceneMult * g_LightingTuningA.w);
            }
        }
    }
    float volL = dot(volRaw, float3(0.2126, 0.7152, 0.0722));
    if (volL <= 1e-5) return float3(0.0, 0.0, 0.0);
    return min(volRaw * rcp(1.0 + volL * 1.45), float3(0.26, 0.26, 0.26));
}

[numthreads(8, 8, 1)]
void CSVolumetrics(uint3 dtid : SV_DispatchThreadID) {
    uint2 halfSize = (g_RenderSize + 1u) >> 1u;
    if (dtid.x >= halfSize.x || dtid.y >= halfSize.y) return;

    if (GetVolumetricQuality() == 0u) {
        g_OutVolumetric[dtid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    uint2 basePx = min(dtid.xy * 2u, g_RenderSize - 1u);
    float depthBase = g_DepthTex0.Load(int3(basePx, 0));
    uint  matBase   = uint(round(g_Colortex1.Load(int3(basePx, 0)).a * 255.0));
    bool  isSkyBase = IsSkyPixel(matBase, depthBase);

    uint2 sub    = uint2(g_FrameIndex & 1u, (g_FrameIndex >> 1u) & 1u);
    uint2 fullPx = isSkyBase ? basePx : min(dtid.xy * 2u + sub, g_RenderSize - 1u);

    float  depth    = isSkyBase ? depthBase : g_DepthTex0.Load(int3(fullPx, 0));
    float4 c1       = g_Colortex1.Load(int3(fullPx, 0));
    uint   matFlags = isSkyBase ? matBase : uint(round(c1.a * 255.0));
    bool   isSky    = isSkyBase || IsSkyPixel(matFlags, depth);

    float3 relPos   = ReconstructRelPosTexel(isSky ? basePx : fullPx, depth);
    float  maxDist  = isSky ? 128.0 : length(relPos);
    float3 viewDir  = (dot(relPos, relPos) > 1e-6) ? normalize(relPos) : float3(0.0, 1.0, 0.0);

    float skyVis = 1.0;
    if (!isSky) {
        uint packedSlot = g_InTexelSlot.Load(int3(fullPx, 0));
        uint slot       = UnpackSlotIndex(packedSlot);
        uint slotAge    = (slot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[slot].age16_lastFrame16) : 0u;
        skyVis          = (slotAge > 0u) ? UnpackSkyVis(g_TexelCache[slot].age16_lastFrame16) : 0.0;
    }

    // w64: Deterministic spatial RNG on sky pixels eliminates stationary sky volumetric flicker
    uint   rng    = isSky ? InitRng(dtid.xy, 0x9E3779B9u) : InitRng(dtid.xy, g_FrameIndex ^ 0x9E3779B9u);
    float3 curVol = EvalVolumetricBlocklight(viewDir, maxDist, skyVis, isSky, rng)
                  + EvalVolumetricSunScattering(viewDir, maxDist, skyVis, isSky, float2(dtid.xy) + 0.5, rng);
    // WO-021 Task 5B: Underwater Volumetric Light Shafts (4-step jittered march + HG g=0.68 + caustic shimmer)
    uint dimIdV = uint(round(g_BiomeSkyHorizonTint.w));
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_EYE_IN_WATER) != 0u && dimIdV == 0u && g_SunRadiance.w > 0.06 && g_VvParityParamsA.z > 0.01) {
        float tMaxW = min(maxDist, 26.0);
        if (tMaxW > 0.85) {
            float3 sunDirW = normalize(g_SunDir.xyz);
            float  cosTW   = dot(viewDir, sunDirW);
            float  gW      = 0.68;
            float  dHgW    = max(1.0 + gW * gW - 2.0 * gW * cosTW, 0.04);
            float  hgW     = (1.0 - gW * gW) * rcp(12.5663706 * dHgW * sqrt(dHgW));
            float  xiW     = NextFloat(rng);
            float  wtW     = float(g_FrameIndex & 0xFFFFu) * 0.025 * max(g_WaterTuningA.y, 0.01);
            float2 camIntW = floor(g_CameraPos.xz);
            float2 camFracW= g_CameraPos.xz - camIntW;
            float  dtW     = (tMaxW - 0.8) * 0.25;
            float  uwAcc   = 0.0;
            [unroll] for (uint s = 0u; s < 4u; ++s) {
                float  tW     = 0.8 + (float(s) + xiW) * dtW;
                float3 pW     = viewDir * tW;
                float  visW   = TraceOpaqueShadowVisibility(pW, sunDirW, 0.05, 48.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
                float2 pSnapW = camIntW + (floor((camFracW + pW.xz) * 16.0) + 0.5) * (1.0 / 16.0);
                float2 pWrapW = pSnapW - floor(pSnapW * (1.0 / 64.0)) * 64.0;
                float  caustW = 0.35 + 0.65 * EvalCausticWebScalar16(pWrapW, wtW);
                uwAcc        += visW * caustW * exp(-tW * 0.085) * dtW;
            }
            float3 uwTint = g_BiomeWaterMistParams.rgb * float3(0.65, 0.95, 1.05);
            curVol += g_SunRadiance.rgb * uwTint * (uwAcc * hgW * g_VvParityParamsA.z * 0.28);
        }
    }
    curVol = min(max(curVol, 0.0), float3(4.0, 4.0, 4.0));

    float2 currUv   = (float2(fullPx) + 0.5) / float2(g_RenderSize);
    bool   histValid = false;
    float3 blended  = curVol;
    // w66: Bypass g_PrevVolumetric temporal history on sky pixels (sky march is already deterministic,
    // so bypassing temporal reprojection eliminates sky ghosting & erratic movement flashes).
    if (!isSky && (g_CacheFlags & TEXEL_CACHE_FLAG_RESET_VOLUMETRIC) == 0u) {
        float2 prevUv = float2(-1.0, -1.0);
        bool   hasUv  = false;
        if (!isSky) {
            float2 mvec = g_Colortex4.Load(int3(fullPx, 0)).xy;
            prevUv = currUv + mvec;
            hasUv  = all(prevUv >= 0.0) && all(prevUv < 1.0);
        } else {
            float3 worldPos = g_CameraPos.xyz + viewDir * 128.0;
            float4 prevClip = mul(float4(worldPos - g_PrevCameraPos.xyz, 1.0), g_PrevViewProj);
            if (prevClip.w > 1e-4) {
                prevUv = NdcToScreenUv(prevClip.xy / prevClip.w);
                hasUv  = all(prevUv >= 0.0) && all(prevUv < 1.0);
            }
        }
        if (hasUv) {
            int2   hMax = max(int2(halfSize) - 1, int2(0, 0));
            float2 pf   = prevUv * float2(halfSize) - 0.5;
            int2   p0   = clamp(int2(floor(pf)), int2(0, 0), hMax);
            float2 fr   = saturate(pf - float2(p0));
            float3 hSum = 0.0;
            float  hW   = 0.0;
            [unroll] for (int dy = 0; dy <= 1; ++dy) {
                [unroll] for (int dx = 0; dx <= 1; ++dx) {
                    int2   tc   = clamp(p0 + int2(dx, dy), int2(0, 0), hMax);
                    float4 ptap = g_PrevVolumetric.Load(int3(tc, 0));
                    bool   pSky = (ptap.a > 100.0);
                    if (isSky != pSky) continue;
                    float  dRel = abs(ptap.a - maxDist) / max(max(ptap.a, maxDist), 2.0);
                    if (!isSky && dRel >= 0.08) continue;
                    float  bw   = ((dx == 0) ? (1.0 - fr.x) : fr.x) * ((dy == 0) ? (1.0 - fr.y) : fr.y);
                    float  dw   = isSky ? 1.0 : exp(-dRel * 18.0);
                    float  w    = bw * dw;
                    hSum += min(max(ptap.rgb, 0.0), float3(4.0, 4.0, 4.0)) * w;
                    hW   += w;
                }
            }
            if (hW > 0.05) {
                histValid = true;
                blended   = lerp(hSum * rcp(hW), curVol, 0.14);
            }
        }
    }
    if (!histValid) {
        // Motion disocclusion guard: clamp single-sample inscatter so fast pans never inject fireflies
        blended = min(curVol, float3(2.5, 2.5, 2.5));
    }

    if (any(or(isnan(blended), isinf(blended)))) blended = float3(0.0, 0.0, 0.0);
    g_OutVolumetric[dtid.xy] = float4(blended, maxDist);
}
