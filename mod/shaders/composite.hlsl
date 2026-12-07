#include "composite_shared.hlsli"
#include "brdf.hlsli"
#include "emissive_palette.hlsli"

float EvalProceduralTexelDetail(float3 worldPos, float3 N) {
    uint face = DominantFaceIndex(N); int3 bp; float2 uv;
    FacePlaneCoords(worldPos, face, bp, uv);
    int2 cell = clamp(int2(floor(uv * 16.0)), int2(0, 0), int2(15, 15));
    uint h = uint(bp.x * 73856093) ^ uint(bp.y * 19349663) ^ uint(bp.z * 83492791) ^ (face * 2654435761u) ^ (uint(cell.x) * 374761393u) ^ (uint(cell.y) * 668265263u);
    h = (h ^ (h >> 13u)) * 1274126177u;
    float grain = float((h ^ (h >> 16u)) & 255u) * (1.0 / 255.0);
    float edge = (cell.x == 0 || cell.x == 15 || cell.y == 0 || cell.y == 15) ? 0.93 : 1.0;
    return (0.90 + grain * 0.20) * edge;
}

float3 SampleWorldCacheProbe(float3 probeWorld, float3 N, out float outSkyVis) {
    int3 baseBlk = int3(floor(probeWorld));
    float3 sum = 0.0; float skySum = 0.0, wSum = 0.0;
    static const int3 kOffs[6] = { int3(0,-2,0), int3(0,-1,0), int3(1,-1,0), int3(-1,-1,0), int3(0,-1,1), int3(0,-1,-1) };
    [loop]
    for (uint i = 0u; i < 6u; ++i) {
        int3 bp = baseBlk + kOffs[i];
        uint s = TexelCacheLookup(g_TexelCache, MakeTexelKey(bp, 2u, uint2(2u, 2u), 2u), g_TableMask, 8u);
        if (s != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[s].age16_lastFrame16) > 0u) {
            sum += UnpackRGB9E5(g_TexelCache[s].historyRGB9E5); skySum += UnpackSkyVis(g_TexelCache[s].age16_lastFrame16); wSum += 1.0;
        }
    }
    if (wSum > 0.0) { outSkyVis = skySum / wSum; return (sum / wSum) * (0.72 + 0.28 * saturate(N.y * 0.5 + 0.5)); }
    outSkyVis = 0.5;
    return lerp(g_SkyHorizon.rgb * 0.20, g_SkyZenith.rgb * 0.38 + g_SkyHorizon.rgb * 0.20, saturate(N.y * 0.5 + 0.5));
}

// Low-cost Distant Terrain LOD Fallback (beyond the 128m TLAS streaming radius):
// 4-step screen-space depth horizon shadow raymarch keeps far hills & forests shadowed without extra BLAS/TLAS cost.
float TraceScreenSpaceSunVis(float3 relPos, float3 sunDir, float distToCam, inout uint rng) {
    float stepScale = clamp(distToCam * 0.030, 2.0, 12.0);
    float xi = NextFloat(rng);
    float occ = 0.0;
    [unroll] for (uint s = 0u; s < 4u; ++s) {
        float t = stepScale * (float(s) + 0.35 + 0.65 * xi);
        float3 pRel = relPos + sunDir * t;
        float4 clip = mul(float4(pRel, 1.0), g_ViewProj);
        if (clip.w <= 1e-4) continue;
        float3 ndc = clip.xyz / clip.w;
        float2 uv  = ndc.xy * 0.5 + 0.5;
        if (any(uv < 0.002) || any(uv > 0.998)) continue;
        int2 spx = clamp(int2(uv * float2(g_RenderSize)), int2(0, 0), int2(g_RenderSize) - 1);
        float sceneZ = g_DepthTex0.Load(int3(spx, 0));
        bool isSkyS  = (g_DepthInverted != 0u) ? (sceneZ <= 1e-5) : (sceneZ >= 0.99999);
        if (isSkyS) continue;
        float3 sceneRel = ReconstructRelPosTexel(uint2(spx), sceneZ);
        float dz = length(pRel) - length(sceneRel);
        if (dz > max(0.35, distToCam * 0.004) && dz < stepScale * 2.4) {
            occ = max(occ, 0.85);
        }
    }
    return 1.0 - occ;
}

// Short-range depth-buffer screen-space contact shadow (0.03..0.34m) for alpha-tested ground decals
// (leaf_litter, pink_petals, wildflowers, rails, grass roots, custom texture cutouts) using Arke's exact depthtex0.
float TraceSunContactShadow(float3 relPos, float3 sunDir, float distToCam, inout uint rng) {
    float fade = 1.0 - smoothstep(10.0, 15.0, distToCam);
    if (fade <= 0.01) return 1.0;
    float4 clip0 = mul(float4(relPos, 1.0), g_ViewProj);
    float4 clip1 = mul(float4(relPos + sunDir * 0.28, 1.0), g_ViewProj);
    float4 dClip = clip1 - clip0;
    float  xi    = NextFloat(rng);
    float  occ   = 0.0;
    [unroll] for (uint s = 0u; s < 3u; ++s) {
        float  fracT = (float(s) + 0.35 + 0.65 * xi) * (1.0 / 3.0);
        float4 clip  = clip0 + dClip * fracT;
        if (clip.w <= 1e-4) continue;
        float2 ndc = clip.xy * rcp(clip.w);
        float2 uv  = ndc * 0.5 + 0.5;
        if (any(uv < 0.002) || any(uv > 0.998)) continue;
        int2  spx    = clamp(int2(uv * float2(g_RenderSize)), int2(0, 0), int2(g_RenderSize) - 1);
        float sceneZ = g_DepthTex0.Load(int3(spx, 0));
        bool  isSkyS = (g_DepthInverted != 0u) ? (sceneZ <= 1e-5) : (sceneZ >= 0.99999);
        if (isSkyS) continue;
        float sceneInvW = ndc.x * g_InvViewProj[0][3] + ndc.y * g_InvViewProj[1][3] + sceneZ * g_InvViewProj[2][3] + g_InvViewProj[3][3];
        float dz        = clip.w - rcp(max(abs(sceneInvW), 1e-6));
        if (dz > 0.014 && dz < 0.13) {
            occ = max(occ, 1.0 - smoothstep(0.08, 0.13, dz));
        }
    }
    return 1.0 - occ * 0.45 * fade;
}

float EvalTreeNodeWeightPT(LightTreeNode node, float3 worldPos, float3 N) {
    if (node.totalFlux <= 0.0) return 0.0;
    float3 d = clamp(worldPos, node.bboxMin, node.bboxMax) - worldPos;
    float3 toC = 0.5 * (node.bboxMin + node.bboxMax) - worldPos;
    float lenC = length(toC);
    float cosB = (lenC > 1e-4) ? saturate(dot(N, toC / lenC) * 0.5 + 0.5) : 1.0;
    return node.totalFlux * max(cosB, 0.15) * rcp(dot(d, d) + 1.0);
}
bool SampleLightTreePT(float3 worldPos, float3 N, inout uint rng, out uint outSlot, out float outPdf) {
    outSlot = 0xFFFFFFFFu; outPdf = 1.0;
    if (g_EmissiveLightCount == 0u || g_LightTreeNodes[1u].totalFlux <= 0.0) return false;
    uint idx = 1u; float pdf = 1.0;
    [loop]
    for (uint depth = 0u; depth < 14u; ++depth) {
        uint lC = idx * 2u, rC = lC + 1u;
        float wL = EvalTreeNodeWeightPT(g_LightTreeNodes[lC], worldPos, N);
        float wR = EvalTreeNodeWeightPT(g_LightTreeNodes[rC], worldPos, N);
        float wS = wL + wR; if (wS <= 0.0) return false;
        float pL = wL / wS;
        if (NextFloat(rng) < pL) { idx = lC; pdf *= max(pL, 1e-6); } else { idx = rC; pdf *= max(1.0 - pL, 1e-6); }
    }
    LightTreeNode leaf = g_LightTreeNodes[idx];
    if (leaf.lightIndex == 0xFFFFFFFFu || leaf.lightIndex >= g_EmissiveLightCount) return false;
    outSlot = leaf.lightIndex; outPdf = pdf; return true;
}
float3 SampleSoftSunDirPT(inout uint rng) {
    float3 sunDir = normalize(g_SunDir.xyz);
    float  angRad = clamp(max(g_SunDir.w, 0.048) * max(g_ShadowSoftness, 0.0), 0.002, 0.10);
    float2 xi     = NextFloat2(rng);
    float  r = angRad * sqrt(xi.x), phi = 6.2831853 * xi.y;
    float3 T = normalize(cross((abs(sunDir.y) < 0.99) ? float3(0,1,0) : float3(1,0,0), sunDir));
    return normalize(sunDir + (T * cos(phi) + cross(sunDir, T) * sin(phi)) * r);
}
float3 TraceEmitterVisPT(EmissiveLight l, float3 originRel, float3 L, float dist, bool hasAtlas, bool allowTinted, uint entMask) {
    if (dist <= 0.19) return float3(1.0, 1.0, 1.0);
    float tMax = max(dist - 0.14, 0.02);
    if ((l.blockTypeId & 0x80000000u) != 0u) {
        float3 bMin = (l.position - g_CameraPos.xyz) - 0.502, bMax = (l.position - g_CameraPos.xyz) + 0.502;
        float3 invD = rcp(select(abs(L) > 1e-6, L, float3(1e-6, 1e-6, 1e-6)));
        float3 tS   = min((bMin - originRel) * invD, (bMax - originRel) * invD);
        float  tEnt = max(tS.x, max(tS.y, tS.z));
        if (tEnt <= 0.008) return float3(1.0, 1.0, 1.0);
        tMax = min(tMax, max(tEnt - 0.008, 0.015));
    }
    if (allowTinted && (g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u) {
        return TraceTintedShadowVisibility(originRel, L, 0.01, tMax, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask, hasAtlas);
    }
    return TraceOpaqueShadowVisibility(originRel, L, 0.01, tMax, RAY_MASK_OPAQUE | entMask).xxx;
}

[numthreads(8, 8, 1)]
void CSComposite(uint3 dtid : SV_DispatchThreadID) {
    uint2 px = dtid.xy;
    if (px.x >= g_RenderSize.x || px.y >= g_RenderSize.y) return;

    float4 c1 = g_Colortex1.Load(int3(px, 0)), c2 = g_Colortex2.Load(int3(px, 0)), c3 = g_Colortex3.Load(int3(px, 0));
    float  depth = g_DepthTex0.Load(int3(px, 0));
    uint   matFlags = uint(round(c1.a * 255.0));
    float  skySteps = ((g_CacheFlags & TEXEL_CACHE_FLAG_STEPPED_SKY) != 0u) ? g_SkyCloudParams.x : 0.0;
    float  sunsetW  = g_SkyCloudParams.y, cloudSss = g_SkyCloudParams.w;

    uint pxIdx = px.y * g_RenderSize.x + px.x;
    DIReservoir outRes; outRes.lightIndex = 0xFFFFFFFFu; outRes.targetPdf = 0.0; outRes.weightSum = 0.0; outRes.M = 0.0; outRes.hitPos = float3(0,0,0); outRes.rngState = 0u;
    bool isSky = IsSkyPixel(matFlags, depth);
    if (WaveActiveAllTrue(isSky)) {
        float3 skyDir = normalize(ReconstructRelPosTexel(px, (g_DepthInverted != 0u) ? 0.001 : 0.999));
        float3 skyCol = EvaluateSkyEx(skyDir, true, skySteps, sunsetW, cloudSss);
        float3 volCol = SampleVolumetricBilateral(px, 128.0);
        float  volL   = dot(volCol, float3(0.2126, 0.7152, 0.0722));
        skyCol = skyCol * rcp(1.0 + volL * 0.40) + volCol;
        g_OutColor0[px] = float4((any(isnan(skyCol)) || any(isinf(skyCol))) ? 0.0 : clamp(skyCol, 0.0, 64.0), 0.0);
        g_OutRoughness[px] = 1.0; g_OutSpecHitDist[px] = 0.0; g_CurrReservoirs[pxIdx] = outRes;
        return;
    }
    if (isSky) {
        float3 skyDir = normalize(ReconstructRelPosTexel(px, (g_DepthInverted != 0u) ? 0.001 : 0.999));
        float3 skyCol = EvaluateSkyEx(skyDir, true, skySteps, sunsetW, cloudSss);
        float3 volCol = SampleVolumetricBilateral(px, 128.0);
        float  volL   = dot(volCol, float3(0.2126, 0.7152, 0.0722));
        skyCol = skyCol * rcp(1.0 + volL * 0.40) + volCol;
        g_OutColor0[px] = float4((any(isnan(skyCol)) || any(isinf(skyCol))) ? 0.0 : clamp(skyCol, 0.0, 64.0), 0.0);
        g_OutRoughness[px] = 1.0; g_OutSpecHitDist[px] = 0.0; g_CurrReservoirs[pxIdx] = outRes;
        return;
    }

    float3 albedo = max(c1.rgb, 0.02), F0 = max(c2.rgb, 0.04);
    float  roughness = clamp(c2.a, 0.02, 1.0);
    float3 emissive = EvalEmissiveSurfaceRadiance(matFlags & MAT_EMISSIVE_TIER_MASK, albedo);
    float3 N = (dot(c3.rgb, c3.rgb) > 1e-6) ? normalize(c3.rgb) : float3(0,1,0);
    float3 relPos = ReconstructRelPosTexel(px, depth), worldPos = g_CameraPos.xyz + relPos, V = normalize(-relPos);
    float  distToCam = length(relPos), outRough = 0.95, outHitDist = 0.0, skyVis = 0.0;
    bool   hasAtlas = HasRealBlockAtlas(), isHand = (matFlags & MAT_FLAG_FIRST_PERSON_HAND) != 0u;
    bool   isTrans = (matFlags & MAT_FLAG_WATER_TRANSMISSIVE) != 0u;
    bool   isGlass = isTrans && (c3.a > 0.02) && (c3.a <= 0.48), isWater = isTrans && (c3.a <= 0.02);
    float3 radiance = 0.0;

    if (isWater) {
        bool fromBelow = (dot(N, V) < 0.0);
        float3 wN = fromBelow ? -N : N;
        float ndotv = max(dot(wN, V), 0.001);
        float3 F  = F_Schlick(ndotv, float3(0.02, 0.02, 0.02)) * saturate(g_MaterialParams.y);
        float3 R  = reflect(-V, wN), reflCol = 0.0;
        HitInfo rHit; float rDist = 96.0, tDist = 64.0;
        if (TraceClosestHit(relPos + wN * 0.03, R, 0.01, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
            float3 rw = g_CameraPos.xyz + rHit.worldPos; float rSky;
            float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProceduralTexelDetail(rw, rHit.worldNormal));
            reflCol = rAlb * LookupCacheAtWorldHit(rw, rHit.worldNormal, length(rHit.worldPos), rSky) + DecodeHitEmissive(rHit.instanceFlags);
            rDist = rHit.t; skyVis = max(skyVis, rSky);
        } else {
            reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); skyVis = 0.90;
        }
        if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
            float glint = pow(saturate(dot(wN, normalize(V + normalize(g_SunDir.xyz)))), 180.0) * ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z);
            reflCol += g_SunRadiance.rgb * (glint * 1.8);
        }
        float3 T = refract(-V, wN, fromBelow ? 1.333 : (1.0 / 1.333)), transCol = reflCol;
        if (dot(T, T) > 1e-4) {
            T = normalize(T); HitInfo tHit;
            float clarity = clamp(g_MaterialParams.x, 0.25, 2.5);
            float daySun = saturate(g_SunRadiance.w * 3.5 + 0.15);
            float3 sigmaT = float3(0.95, 0.44, 0.30) * rcp(clarity);
            if (TraceClosestHit(relPos - wN * 0.04, T, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, tHit)) {
                float3 tw = g_CameraPos.xyz + tHit.worldPos; float tSky;
                float3 tAlb = hasAtlas ? tHit.albedo : (tHit.albedo * EvalProceduralTexelDetail(tw, tHit.worldNormal));
                float3 tIrr = LookupCacheAtWorldHit(tw, tHit.worldNormal, length(tHit.worldPos), tSky);
                float pSky; float3 surfIrr = SampleWorldCacheProbe(worldPos, wN, pSky);
                skyVis = max(skyVis, max(tSky, pSky)); tDist = tHit.t;
                float outdoorCtx = saturate(max(pSky, tSky));
                float3 absorb = exp(-tHit.t * sigmaT * lerp(0.70, 1.15, outdoorCtx));
                float3 deepTint = lerp(float3(0.012, 0.032, 0.046), float3(0.022, 0.072, 0.095), daySun);
                float3 bodyLight = (g_SkyHorizon.rgb * 0.35 + g_SkyZenith.rgb * 0.45 + g_SunRadiance.rgb * (0.28 * daySun)) * outdoorCtx + surfIrr * 0.22;
                float3 inScatter = deepTint * max(bodyLight, float3(0.015, 0.020, 0.025));
                transCol = (tAlb * tIrr + DecodeHitEmissive(tHit.instanceFlags)) * absorb + inScatter * (1.0 - absorb);
            } else {
                float3 deepTint = float3(0.018, 0.062, 0.088);
                transCol = fromBelow ? EvaluateSkyEx(T, true, skySteps, sunsetW, cloudSss) : (deepTint * max(g_SkyHorizon.rgb * 0.4 + g_SkyZenith.rgb * 0.5, float3(0.03, 0.04, 0.05)));
                skyVis = 1.0;
            }
        }
        float omv = 1.0 - ndotv; float omv2 = omv * omv;
        float reflW = saturate(F.r + (omv2 * omv2) * 0.22 * saturate(g_MaterialParams.y));
        outHitDist = lerp(tDist, rDist, saturate(reflW * 2.5));
        radiance = ApplyOutdoorFog(lerp(transCol, reflCol, reflW), worldPos, distToCam, skyVis);
        outRough = 0.04;
        float3 volCol = SampleVolumetricBilateral(px, distToCam);
        float  volL   = dot(volCol, float3(0.2126, 0.7152, 0.0722));
        radiance = radiance * rcp(1.0 + volL * 0.40) + volCol;
        g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), 1.0);
        g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = outHitDist; g_CurrReservoirs[pxIdx] = outRes;
        return;
    } else if (isGlass) {
        float3 gN = (dot(N, V) < 0.0) ? -N : N;
        float glassAlpha = saturate((c3.a / 0.45) * g_MaterialParams.z);
        float3 F = F_Schlick(max(dot(gN, V), 0.001), float3(0.04, 0.04, 0.04)), R = reflect(-V, gN), reflCol = 0.0, transCol = 0.0;
        HitInfo rHit, tHit; float rDist = 64.0, tDist = 96.0;
        if (TraceClosestHit(relPos + gN * 0.03, R, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
            float3 rw = g_CameraPos.xyz + rHit.worldPos; float rSky;
            float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProceduralTexelDetail(rw, rHit.worldNormal));
            reflCol = rAlb * LookupCacheAtWorldHit(rw, rHit.worldNormal, length(rHit.worldPos), rSky) + DecodeHitEmissive(rHit.instanceFlags); rDist = rHit.t;
        } else { reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); }
        if (TraceClosestHit(relPos - gN * 0.04, -V, 0.01, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, tHit)) {
            float3 tw = g_CameraPos.xyz + tHit.worldPos; float tSky;
            float3 tAlb = hasAtlas ? tHit.albedo : (tHit.albedo * EvalProceduralTexelDetail(tw, tHit.worldNormal));
            transCol = tAlb * LookupCacheAtWorldHit(tw, tHit.worldNormal, length(tHit.worldPos), tSky) + DecodeHitEmissive(tHit.instanceFlags); skyVis = tSky; tDist = tHit.t;
        } else { transCol = EvaluateSkyEx(-V, true, skySteps, sunsetW, cloudSss); skyVis = 1.0; }
        float pSky; float3 pIrr = max(SampleWorldCacheProbe(worldPos, gN, pSky), float3(0.06, 0.055, 0.05)); skyVis = max(skyVis, pSky);
        float frameW = saturate((glassAlpha - 0.52) * 1.65);
        float3 tint = lerp(float3(1,1,1), saturate(albedo * 1.75 + 0.12), saturate(glassAlpha * 0.78));
        radiance = ApplyOutdoorFog(lerp(transCol * tint, albedo * pIrr, frameW * 0.62) * (1.0 - F) + reflCol * F, worldPos, distToCam, skyVis);
        outHitDist = lerp(tDist, rDist, saturate(F.r * 3.0));
        outRough = 0.06;
        float3 volCol = SampleVolumetricBilateral(px, distToCam);
        float  volL   = dot(volCol, float3(0.2126, 0.7152, 0.0722));
        radiance = radiance * rcp(1.0 + volL * 0.40) + volCol;
        g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), 1.0);
        g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = outHitDist; g_CurrReservoirs[pxIdx] = outRes;
        return;
    } else {
        outRough = roughness;
        float3 irrad = 0.0;
        float3 specRad = 0.0;
        bool skyExposed = false;
        if (isHand) {
            irrad = SampleWorldCacheProbe(g_CameraPos.xyz, N, skyVis);
            float3 sunDir = normalize(g_SunDir.xyz); float ndotl = saturate(dot(N, sunDir));
            if (ndotl > 0.001 && (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
                float vis = (skyVis > 0.15) ? 1.0 : 0.0;
                irrad += g_SunRadiance.rgb * (ndotl * vis * ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z) * 0.85);
            }
            radiance = albedo * irrad + specRad + emissive;
            g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), 1.0);
            g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = outHitDist; g_CurrReservoirs[pxIdx] = outRes;
            return;
        } else {
            bool isFoliage = (matFlags & MAT_FLAG_FOLIAGE_CUTOUT) != 0u;
            if (dot(N, V) < 0.0) N = -N;
            // Recover exact axis-aligned geometric face normal when generated normals tilt N (<= 24 deg -> cos >= 0.91 > 0.78).
            // Use geoN for ray-origin bias, 16x16 texel snap, and Bayer grid projection; keep perturbed N for shading & specular.
            float3 absN = abs(N);
            float3 geoN = N;
            if (!isFoliage && c3.a <= 0.5 && max(absN.x, max(absN.y, absN.z)) > 0.78) {
                uint fIdx = DominantFaceIndex(N);
                geoN = (fIdx == 0u) ? float3( 1.0,  0.0,  0.0)
                     : (fIdx == 1u) ? float3(-1.0,  0.0,  0.0)
                     : (fIdx == 2u) ? float3( 0.0,  1.0,  0.0)
                     : (fIdx == 3u) ? float3( 0.0, -1.0,  0.0)
                     : (fIdx == 4u) ? float3( 0.0,  0.0,  1.0)
                                    : float3( 0.0,  0.0, -1.0);
                if (dot(geoN, V) < 0.0) geoN = -geoN;
            }
            // Safe distance-quadratic bias for ray origins ONLY (eliminates D24_UNORM self-shadowing stripes & far acne).
            // Strictly decouple directWorld (true surface shading position, +0.014m only) from far rayOrigin bias so
            // flat ground tops viewed from Y=150+ NEVER get pushed above ground torches/lanterns (preserves dot(N, L) > 0!).
            float bias = max(0.018, distToCam * 0.0011 + distToCam * distToCam * 0.000024);
            float3 camPull = V * max(0.008, distToCam * 0.0004);
            float3 rayOrigin = relPos + geoN * bias + camPull;
            float3 shadeWorld = worldPos + geoN * 0.014;
            float3 directOrigin = rayOrigin;
            float3 directWorld  = shadeWorld;
            if (!isFoliage && c3.a <= 0.5 && distToCam <= 72.0) {
                float3 snapW = SnapToTexelCenter(worldPos, DominantFaceIndex(geoN), 0u);
                // Strictly tangent-plane snap! Never allow SnapToTexelCenter to jump along geoN on half-slabs or depth bands.
                float3 snapDelta = snapW - worldPos;
                snapDelta -= geoN * dot(snapDelta, geoN);
                float  snapLenSq = dot(snapDelta, snapDelta);
                if (snapLenSq > 0.001024) snapDelta *= (0.032 * rsqrt(snapLenSq));
                float3 tanSnapW  = worldPos + snapDelta;
                float3 candOrigin = (tanSnapW - g_CameraPos.xyz) + geoN * bias + camPull;
                float3 snapVec = candOrigin - rayOrigin;
                float  snapLen = length(snapVec);
                // Corner-safe guard: check BOTH 1.0 block edges AND 0.5 half-block creases (stairs & slabs!)
                // so inner step creases never bleed lit-side radiance onto shadowed risers while still skipping inner flat faces.
                float3 halfFrac  = frac(worldPos * 2.0);
                float3 edgeDist3 = min(halfFrac, 1.0 - halfFrac) * 0.5 + abs(geoN);
                float  edgeMin   = min(edgeDist3.x, min(edgeDist3.y, edgeDist3.z));
                bool snapBlocked = (edgeMin < 0.068 && snapLen > 0.002) &&
                    (TraceOpaqueShadowVisibility(rayOrigin, snapVec * rcp(snapLen), 0.001, snapLen + 0.004, RAY_MASK_OPAQUE) < 0.5);
                if (!snapBlocked) {
                    directWorld  = tanSnapW + geoN * 0.014;
                    directOrigin = candOrigin;
                }
            }
            uint rng = InitRng(px, g_FrameIndex);
            float farLodW = smoothstep(112.0, 148.0, distToCam);
            // Dynamic entities (c3.a in 0.60..0.88) exclude RAY_MASK_ENTITY so rotated mobs/ghasts NEVER self-intersect
            // their own coarse axis-aligned shadow box (entities still receive full terrain/tree shadows & cast shadows onto terrain!).
            bool isDynEntity = (c3.a > 0.60 && c3.a < 0.88);
            uint entMask     = isDynEntity ? 0u : RAY_MASK_ENTITY;
            uint sunMask     = RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask;
            if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
                float3 sunDir = SampleSoftSunDirPT(rng);
                float  ndotl  = dot(N, sunDir);
                float  cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
                if (ndotl > 0.001 || isFoliage) {
                    // For foliage, offset tMin to 0.24 so a leaf face never self-acnes while neighboring leaves & canopies cast shadows
                    float sunTMin = isFoliage ? 0.24 : 0.002;
                    float3 vis = 1.0;
                    if (farLodW < 0.99) {
                        vis = ((g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u && distToCam <= 48.0)
                            ? TraceTintedShadowVisibility(directOrigin, sunDir, sunTMin, 512.0, sunMask, hasAtlas)
                            : TraceShadowVisibility(directOrigin, sunDir, sunTMin, 512.0, sunMask, hasAtlas).xxx;
                    }
                    if (farLodW > 0.01) {
                        float ssVis = TraceScreenSpaceSunVis(relPos, sunDir, distToCam, rng);
                        vis = lerp(vis, ssVis.xxx, farLodW);
                    }
                    if (!isDynEntity && !isFoliage && geoN.y > 0.5 && ndotl > 0.14 && distToCam < 12.0 && max(vis.r, max(vis.g, vis.b)) > 0.05) {
                        vis *= TraceSunContactShadow(relPos, sunDir, distToCam, rng);
                    }
                    if (max(vis.r, max(vis.g, vis.b)) > 0.05) skyExposed = true;
                    if (ndotl > 0.001) irrad += g_SunRadiance.rgb * vis * (ndotl * cScale);
                    if (isFoliage) {
                        float backWrap = saturate(-ndotl * 0.65 + 0.35);
                        float viewSun  = saturate(dot(-V, sunDir));
                        float sssW     = 0.22 * backWrap + 0.38 * (viewSun * viewSun * viewSun);
                        irrad += g_SunRadiance.rgb * vis * (sssW * cScale);
                    }
                }
            }
            float3 blScale      = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
            uint   dlQual       = GetDirectLightQuality(); // 0=Fast(0), 1=Bal(2 <=24m), 2=Ultra(4 <=32m, 2 >32m)
            uint   kHeroCount   = GetHeroCount(dlQual, distToCam);
            bool   inGrid       = false;
            bool   cellOverflow = false;
            uint   heroIds[4]   = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
            uint   heroLim      = 0u;
            uint   risSlot      = 0xFFFFFFFFu;
            float  risWSum      = 0.0;
            float  risTarget    = 0.0;
            float  risM         = 0.0;
            if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
                int3 tc = int3(floor((directWorld - float3(g_LightGridOrigin)) * 0.125));
                if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
                    inGrid = true;
                    uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
                    cBase = WaveActiveAllEqual(cBase) ? WaveReadLaneFirst(cBase) : cBase;

                    uint rawCell0 = g_LightGridIndices[cBase];
                    if (rawCell0 > 191u) cellOverflow = true;
                    uint nCell0 = min(rawCell0, 191u);
                    heroLim     = min(nCell0, kHeroCount);

                    // 1. Cell-invariant deterministic hero lights (slots 0..heroLim-1)
                    [loop] for (uint k = 0u; k < heroLim; ++k) {
                        uint lSlot = g_LightGridIndices[cBase + 1u + k];
                        heroIds[k] = lSlot;
                        if (lSlot >= g_EmissiveLightCount) continue;
                        EmissiveLight cl = g_EmissiveLights[lSlot];
                        float3 contrib = EvalLocalEmitterContrib(cl, directWorld, N, blScale);
                        if (dot(contrib, float3(0.2126, 0.7152, 0.0722)) <= 1e-5) continue;
                        float3 toL = cl.position - directWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                        float area = (((cl.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, L) * 3.0);
                        float3 jOff = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * area;
                        jOff -= geoN * min(dot(jOff, geoN), 0.0);
                        float3 toS = (cl.position + jOff) - directWorld;
                        float sDist = length(toS);
                        float3 vis = TraceEmitterVisPT(cl, directOrigin, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasAtlas, (k == 0u && distToCam <= 24.0), entMask);
                        irrad += contrib * vis;
                        if (roughness < 0.82 && max(vis.r, max(vis.g, vis.b)) > 0.01) {
                            float3 H = normalize(V + L); float ndh = saturate(dot(N, H));
                            bool isMatte = (roughness >= 0.46); float specR = isMatte ? (roughness * 0.50) : roughness;
                            float a = max(specR * specR, 0.018); float a2 = a * a; float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                            float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                            float3 F = F_Schlick(saturate(dot(V, H)), isMatte ? float3(0.045, 0.045, 0.045) : F0);
                            float albL = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                            float matteGain = isMatte ? (0.38 * smoothstep(0.05, 0.32, albL) * (1.0 - smoothstep(0.66, 0.82, roughness))) : 0.36;
                            specRad += min(F * (D * matteGain), float3(2.8, 2.8, 2.8)) * contrib * vis;
                        }
                    }

                    // 2. Top-16 sorted remainder (slots heroLim .. min(nCell0, 16) - 1)
                    uint topEnd = min(nCell0, 16u);
                    [loop] for (uint k1 = heroLim; k1 < topEnd; ++k1) {
                        uint lSlot = g_LightGridIndices[cBase + 1u + k1];
                        if (lSlot >= g_EmissiveLightCount) continue;
                        float3 contrib = EvalLocalEmitterContrib(g_EmissiveLights[lSlot], directWorld, N, blScale);
                        float sc = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                        if (sc > 1e-5) {
                            risWSum += sc;
                            if (NextFloat(rng) * risWSum < sc) { risSlot = lSlot; risTarget = sc; }
                        }
                    }

                    // 3. Stratified unbiased tail for nCell0 > 16
                    if (nCell0 > 16u) {
                        uint  tailCount = nCell0 - 16u;
                        uint  S         = (dlQual >= 2u) ? 12u : 8u;
                        uint  numSteps  = min(tailCount, S);
                        float stride    = (tailCount <= S) ? 1.0 : (float(tailCount) * rcp(float(S)));
                        [loop] for (uint s = 0u; s < numSteps; ++s) {
                            uint k2 = (tailCount <= S)
                                ? (16u + s)
                                : (16u + min(uint((float(s) + NextFloat(rng)) * stride), tailCount - 1u));
                            uint lSlot = g_LightGridIndices[cBase + 1u + k2];
                            if (lSlot >= g_EmissiveLightCount) continue;
                            float3 contrib = EvalLocalEmitterContrib(g_EmissiveLights[lSlot], directWorld, N, blScale);
                            float sc = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                            if (sc > 1e-5) {
                                float w = sc * stride;
                                risWSum += w;
                                if (NextFloat(rng) * risWSum < w) { risSlot = lSlot; risTarget = sc; }
                            }
                        }
                    }

                    // 4. Bounded Bucket 1 (Subtle/Redstone, distToCam <= 24m)
                    if (distToCam <= 24.0) {
                        uint rawCell1 = g_LightGridIndices[cBase + 192u];
                        if (rawCell1 > 63u) cellOverflow = true;
                        uint nCell1 = min(rawCell1, 63u);
                        if (nCell1 > 0u) {
                            uint  S1        = 4u;
                            uint  numSteps1 = (nCell1 <= 6u) ? nCell1 : S1;
                            float stride1   = (nCell1 <= 6u) ? 1.0 : (float(nCell1) * rcp(float(S1)));
                            [loop] for (uint s1 = 0u; s1 < numSteps1; ++s1) {
                                uint k3 = (nCell1 <= 6u)
                                    ? s1
                                    : min(uint((float(s1) + NextFloat(rng)) * stride1), nCell1 - 1u);
                                uint lSlot = g_LightGridIndices[cBase + 193u + k3];
                                if (lSlot >= g_EmissiveLightCount) continue;
                                float3 contrib = EvalLocalEmitterContrib(g_EmissiveLights[lSlot], directWorld, N, blScale);
                                float sc = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                                if (sc > 1e-5) {
                                    float w = sc * stride1;
                                    risWSum += w;
                                    if (NextFloat(rng) * risWSum < w) { risSlot = lSlot; risTarget = sc; }
                                }
                            }
                        }
                    }
                    if (risSlot != 0xFFFFFFFFu) risM = 1.0;
                }
            }
            if (!inGrid || cellOverflow) {
                uint treeN = inGrid ? 4u : 6u;
                float treeWSum = 0.0; uint tSlot = 0xFFFFFFFFu; float tTarget = 0.0;
                [loop] for (uint c = 0u; c < treeN; ++c) {
                    uint cSlot; float cPdf;
                    if (SampleLightTreePT(directWorld, N, rng, cSlot, cPdf)) {
                        if (inGrid && (cSlot == heroIds[0] || cSlot == heroIds[1] || cSlot == heroIds[2] || cSlot == heroIds[3])) continue;
                        float3 contrib = EvalLocalEmitterContrib(g_EmissiveLights[cSlot], directWorld, N, blScale);
                        float pHat = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                        if (pHat > 1e-5) {
                            float w = pHat * rcp(max(cPdf, 1e-6));
                            treeWSum += w;
                            if (NextFloat(rng) * treeWSum < w) { tSlot = cSlot; tTarget = pHat; }
                        }
                    }
                }
                if (tSlot != 0xFFFFFFFFu && tTarget > 1e-6) {
                    float tw = treeWSum * rcp(float(treeN));
                    risWSum += tw; risM += 1.0;
                    if (NextFloat(rng) * risWSum < tw) { risSlot = tSlot; risTarget = tTarget; }
                }
            }

            // 5. Temporal ReSTIR combine + single visibility check -> handoff to B4b spatial reuse
            if (g_EmissiveLightCount > 0u) {
                float4 prevClip = mul(float4(worldPos - g_PrevCameraPos.xyz, 1.0), g_PrevViewProj);
                if (prevClip.w > 1e-4) {
                    float2 prevUv = (prevClip.xy / prevClip.w) * 0.5 + 0.5;
                    if (all(prevUv >= 0.0) && all(prevUv < 1.0)) {
                        int2 qPx = clamp(int2(prevUv * float2(g_RenderSize)), int2(0, 0), int2(g_RenderSize) - 1);
                        DIReservoir prevR = g_PrevReservoirs[uint(qPx.y) * g_RenderSize.x + uint(qPx.x)];
                        bool inHero = (prevR.lightIndex == heroIds[0] || prevR.lightIndex == heroIds[1] || prevR.lightIndex == heroIds[2] || prevR.lightIndex == heroIds[3]);
                        float3 dHit = prevR.hitPos - directWorld;
                        float planeTol = max(0.06, distToCam * 0.010);
                        float hitTolSq = max(0.25, distToCam * distToCam * 0.0014);
                        if (!inHero && prevR.lightIndex < g_EmissiveLightCount && prevR.M > 0.0 && prevR.weightSum > 0.0 && prevR.targetPdf > 1e-6 && dot(dHit, dHit) < hitTolSq && abs(dot(dHit, geoN)) < planeTol) {
                            float3 pContrib = EvalLocalEmitterContrib(g_EmissiveLights[prevR.lightIndex], directWorld, N, blScale);
                            float pHat = dot(pContrib, float3(0.2126, 0.7152, 0.0722));
                            if (pHat > 0.0005) {
                                float prevM = min(prevR.M, 7.0);
                                float prevAvgW = min(prevR.weightSum * rcp(max(prevR.M * prevR.targetPdf, 1e-6)), 10.0);
                                float prevW = pHat * prevAvgW * prevM;
                                risWSum += prevW; risM += prevM;
                                if (NextFloat(rng) * risWSum < prevW) {
                                    risSlot = prevR.lightIndex; risTarget = pHat;
                                }
                            }
                        }
                    }
                }
            }

            if (risSlot != 0xFFFFFFFFu && risTarget > 1e-6 && risM > 0.0) {
                EmissiveLight l = g_EmissiveLights[risSlot];
                float3 toL = l.position - directWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float area = (((l.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, L) * 3.0);
                float3 jOff = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * area;
                jOff -= geoN * min(dot(jOff, geoN), 0.0);
                float3 toS = (l.position + jOff) - directWorld;
                float sDist = length(toS);
                float3 vis = TraceEmitterVisPT(l, directOrigin, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasAtlas, false, entMask);
                if (max(vis.r, max(vis.g, vis.b)) > 0.01) {
                    outRes.lightIndex = risSlot;
                    outRes.targetPdf  = risTarget;
                    outRes.weightSum  = min(risWSum, risM * risTarget * 10.0);
                    outRes.M          = min(risM, 8.0);
                    outRes.hitPos     = directWorld;
                    outRes.rngState   = rng;
                }
            }
            if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4 && skyExposed && roughness < 0.82) {
                float3 snapRel  = directWorld - g_CameraPos.xyz;
                float3 V_spec   = (dot(snapRel, snapRel) > 1e-6) ? normalize(-snapRel) : V;
                float3 sL = normalize(g_SunDir.xyz);
                float ndlS = saturate(dot(N, sL));
                if (ndlS > 0.001) {
                    float3 H = normalize(V_spec + sL);
                    float ndh = saturate(dot(N, H));
                    bool isMatte = (roughness >= 0.46);
                    float specR = isMatte ? (roughness * 0.50) : roughness;
                    float a = max(specR * specR, 0.018);
                    float a2 = a * a;
                    float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                    float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                    float3 F = F_Schlick(saturate(dot(V_spec, H)), isMatte ? float3(0.045, 0.045, 0.045) : F0);
                    float albL = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                    float roughFade = 1.0 - smoothstep(0.66, 0.82, roughness);
                    float matteGain = isMatte ? (0.32 * smoothstep(0.05, 0.32, albL) * roughFade) : 0.32;
                    float cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
                    specRad += min(F * (D * matteGain * ndlS), float3(2.6, 2.6, 2.6)) * g_SunRadiance.rgb * cScale;
                }
            }
            if ((g_CacheFlags & TEXEL_CACHE_FLAG_BAYER_BLEND) != 0u) {
                irrad = ApplyTexelLockedBayerLightingCrush(irrad, directWorld, geoN, 0u, px, distToCam);
            }
        }
        radiance = albedo * irrad + specRad + emissive;
        g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), skyExposed ? 1.0 : 0.0);
        g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = 0.0;
        g_CurrReservoirs[pxIdx] = outRes;
    }
}
