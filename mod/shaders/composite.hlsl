#include "composite_shared.hlsli"
#include "dithertracer.hlsli"
#include "brdf.hlsli"
#include "emissive_palette.hlsli"

float3 EnvBRDFApproxDLSS(float3 F0, float linearRoughness, float NdotV) {
    const float4 c0 = float4(-1.0, -0.0275, -0.572,  0.022);
    const float4 c1 = float4( 1.0,  0.0425,  1.040, -0.040);
    float4 r    = linearRoughness * c0 + c1;
    float  a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
    float2 AB   = float2(-1.04, 1.04) * a004 + r.zw;
    return saturate(F0 * AB.x + AB.y * saturate(50.0 * F0.g));
}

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
        float2 uv  = NdcToScreenUv(ndc.xy);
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
// (leaf_litter, pink_petals, wildflowers, rails, grass roots, custom texture cutouts) using RenderDragon's exact depthtex0.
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
        float2 uv  = NdcToScreenUv(ndc);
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

// Distant LOD mountains casting real sunrise/sunset shadows onto native chunks via exported shadowMap + heightClipmap.
float SampleDistantLodSunShadow(float3 worldPos, float3 relPos, float3 N, float3 sunDir) {
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_DISTANT_TERRAIN_SHD) == 0u || sunDir.y <= 0.02 || sunDir.y >= 0.65) {
        return 1.0;
    }
    float vis = 1.0;
    // Tier-1: Texel-snapped ortho D16 shadow map exported by BedrockLOD (world-locked to g_LodShadowOrigin!)
    float3 shadDelta = worldPos - g_LodShadowOrigin.xyz;
    if (g_LodAtmoParams.w > 0.5 && length(shadDelta.xz) < max(g_LodClipParams.w, 128.0)) {
        float3 biasedRel = shadDelta + N * 0.65;
        float4 sc = mul(float4(biasedRel, 1.0), g_LodSunViewProj);
        float2 uv = float2(sc.x * 0.5 + 0.5, 0.5 - sc.y * 0.5);
        if (uv.x > 0.01 && uv.x < 0.99 && uv.y > 0.01 && uv.y < 0.99 && sc.z > 0.0 && sc.z < 1.0) {
            float bias = 0.0022;
            float d0 = g_LodShadowMap.SampleLevel(g_PointClamp, uv, 0);
            float d1 = g_LodShadowMap.SampleLevel(g_PointClamp, uv + float2(0.0009, 0.0006), 0);
            float s0 = ((sc.z - bias) <= d0) ? 1.0 : 0.0;
            float s1 = ((sc.z - bias) <= d1) ? 1.0 : 0.0;
            vis = min(vis, 0.5 * (s0 + s1));
        }
    }
    // Tier-2: Fast 3-step heightfield raymarch for distant ranges beyond shadow map radius
    if (g_LodAtmoParams.z > 0.5 && vis > 0.1) {
        float clipSize = max(g_LodClipParams.z, 256.0);
        float xzLen    = length(sunDir.xz);
        if (xzLen > 1e-3) {
            float2 stepDir = sunDir.xz * rcp(xzLen);
            float  slope   = sunDir.y * rcp(xzLen);
            static const float kDists[3] = { 64.0, 160.0, 340.0 };
            [unroll] for (uint si = 0u; si < 3u; ++si) {
                float  d  = kDists[si];
                float2 uv = (worldPos.xz + stepDir * d - g_LodClipParams.xy) / clipSize;
                if (uv.x > 0.01 && uv.x < 0.99 && uv.y > 0.01 && uv.y < 0.99) {
                    float rawH = g_LodHeightClipmap.SampleLevel(g_LinearClamp, uv, 0);
                    if (rawH > 1e-4) {
                        float mapH = rawH * 1023.0 - 64.0;
                        float rayH = worldPos.y + d * slope + 4.0;
                        if (mapH > rayH) {
                            vis = min(vis, 1.0 - saturate((mapH - rayH) * 0.12) * 0.85);
                        }
                    }
                }
            }
        }
    }
    return vis;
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
    float  angRad = clamp(max(g_SunDir.w, 0.062) * max(g_ShadowSoftness, 0.0), 0.004, 0.115);
    float2 xi     = NextFloat2(rng);
    float  r = angRad * sqrt(xi.x), phi = 6.2831853 * xi.y;
    float3 T = normalize(cross((abs(sunDir.y) < 0.99) ? float3(0,1,0) : float3(1,0,0), sunDir));
    return normalize(sunDir + (T * cos(phi) + cross(sunDir, T) * sin(phi)) * r);
}
float3 TraceEmitterVisPT(EmissiveLight l, float3 originRel, float3 L, float dist, bool hasAtlas, bool allowTinted, uint entMask) {
    return TraceEmitterBlockVis(l, originRel, L, dist, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask, hasAtlas, allowTinted);
}

[numthreads(8, 8, 1)]
void CSComposite(uint3 dtid : SV_DispatchThreadID) {
    uint2 px = dtid.xy;
    if (px.x >= g_RenderSize.x || px.y >= g_RenderSize.y) return;

    float4 c1 = g_Colortex1.Load(int3(px, 0));
    float  depth = g_DepthTex0.Load(int3(px, 0));
    uint   matFlags = uint(round(c1.a * 255.0));
    float  skySteps = ((g_CacheFlags & TEXEL_CACHE_FLAG_STEPPED_SKY) != 0u) ? g_SkyCloudParams.x : 0.0;
    float  sunsetW  = g_SkyCloudParams.y, cloudSss = g_SkyCloudParams.w;

    uint pxIdx = px.y * g_RenderSize.x + px.x;
    DIReservoir outRes; outRes.lightIndex = 0xFFFFFFFFu; outRes.targetPdf = 0.0; outRes.weightSum = 0.0; outRes.M = 0.0; outRes.hitPos = float3(0,0,0); outRes.rngState = 0u;
    bool isSky = IsSkyPixel(matFlags, depth);
    if (WaveActiveAllTrue(isSky)) {
        float3 skyDir = ReconstructUnjitteredDirTexel(px);
        float3 skyCol = EvaluateSkyEx(skyDir, true, skySteps, sunsetW, cloudSss);
        float3 volCol = SampleVolumetricBilateral(px, 128.0);
        float  volL   = dot(volCol, float3(0.2126, 0.7152, 0.0722));
        skyCol = skyCol * rcp(1.0 + volL * 0.40) + volCol;
        g_OutColor0[px] = float4((any(isnan(skyCol)) || any(isinf(skyCol))) ? 0.0 : clamp(skyCol, 0.0, 64.0), 0.0);
        g_OutRoughness[px] = 1.0; g_OutSpecHitDist[px] = 0.0; g_OutSpecAlbedo[px] = float4(0.04, 0.04, 0.04, 1.0); g_CurrReservoirs[pxIdx] = outRes;
        return;
    }
    if (isSky) {
        float3 skyDir = ReconstructUnjitteredDirTexel(px);
        float3 skyCol = EvaluateSkyEx(skyDir, true, skySteps, sunsetW, cloudSss);
        float3 volCol = SampleVolumetricBilateral(px, 128.0);
        float  volL   = dot(volCol, float3(0.2126, 0.7152, 0.0722));
        skyCol = skyCol * rcp(1.0 + volL * 0.40) + volCol;
        g_OutColor0[px] = float4((any(isnan(skyCol)) || any(isinf(skyCol))) ? 0.0 : clamp(skyCol, 0.0, 64.0), 0.0);
        g_OutRoughness[px] = 1.0; g_OutSpecHitDist[px] = 0.0; g_OutSpecAlbedo[px] = float4(0.04, 0.04, 0.04, 1.0); g_CurrReservoirs[pxIdx] = outRes;
        return;
    }

    float4 c2 = g_Colortex2.Load(int3(px, 0)), c3 = g_Colortex3.Load(int3(px, 0));
    float3 albedo = max(c1.rgb, 0.02), F0 = max(c2.rgb, 0.04);
    float  roughness = clamp(c2.a, 0.02, 1.0);
    uint   emTier   = matFlags & MAT_EMISSIVE_TIER_MASK;
    float3 emissive = float3(0.0, 0.0, 0.0);
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_D3D12_Y_DOWN) != 0u) {
        // w39d: Native RenderDragon stores scalar MERS emissive (1..15); preserve exact hue & core brightness (no lava 1.4-lum clamp).
        if (emTier > 0u) {
            float emFrac = float(emTier) * (1.0 / 15.0);
            bool isFieryEm = (emTier >= 10u) && (albedo.r > albedo.b * 3.0) && (albedo.r > albedo.g * 1.10);
            float3 emAlb = isFieryEm ? lerp(albedo, float3(albedo.r, clamp(albedo.g, albedo.r * 0.30, albedo.r * 0.52), min(albedo.b, albedo.r * 0.010)), 0.55) : albedo;
            emissive = emAlb * (emFrac * emFrac * (isFieryEm ? 6.8 : 9.2) + emFrac * 1.25);
        }
    } else {
        emissive = (((g_CacheFlags & TEXEL_CACHE_FLAG_D3D12_Y_DOWN) != 0u) ? (((emTier) > 0u) ? ((albedo) * (pow(float(emTier) * (1.0 / 15.0), 0.72) * 8.5)) : float3(0.0, 0.0, 0.0)) : EvalEmissiveSurfaceRadiance(emTier, albedo));
    }
    float  emDesat  = saturate(g_LightingTuningA.y);
    if (emDesat > 1e-4) {
        float emLum = dot(emissive, float3(0.2126, 0.7152, 0.0722));
        bool fieryD = (emissive.r > emissive.b * 4.0) && (emissive.r > emissive.g * 1.10);
        float3 desatTgt = fieryD ? float3(emLum * 1.32, emLum * 0.78, emLum * 0.14) : (float3(emLum, emLum, emLum) * 1.15);
        emissive = lerp(emissive, desatTgt, emDesat * saturate(emLum * 0.18) * (fieryD ? 0.45 : 1.0));
    }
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
            reflCol = rAlb * LookupCacheAtWorldHit(rw, rHit.worldNormal, length(rHit.worldPos), rSky, IsFoliageMaterial(rHit.instanceFlags)) + DecodeHitEmissive(rHit.instanceFlags);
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
            float clarity = clamp(g_MaterialParams.x * g_BiomeWaterMistParams.w, 0.25, 2.5);
            float daySun = saturate(g_SunRadiance.w * 3.5 + 0.15);
            float3 waterTint = max(g_BiomeWaterMistParams.rgb, float3(0.15, 0.15, 0.15));
            float3 sigmaT = (float3(0.95, 0.44, 0.30) / waterTint) * rcp(clarity);
            if (TraceClosestHit(relPos - wN * 0.04, T, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, tHit)) {
                float3 tw = g_CameraPos.xyz + tHit.worldPos; float tSky;
                float3 tAlb = hasAtlas ? tHit.albedo : (tHit.albedo * EvalProceduralTexelDetail(tw, tHit.worldNormal));
                float3 tIrr = LookupCacheAtWorldHit(tw, tHit.worldNormal, length(tHit.worldPos), tSky);
                float pSky; float3 surfIrr = SampleWorldCacheProbe(worldPos, wN, pSky);
                skyVis = max(skyVis, max(tSky, pSky)); tDist = tHit.t;
                float outdoorCtx = saturate(max(pSky, tSky));
                float3 absorb = exp(-tHit.t * sigmaT * lerp(0.70, 1.15, outdoorCtx));
                float3 deepTint = lerp(float3(0.012, 0.032, 0.046), float3(0.022, 0.072, 0.095), daySun) * waterTint;
                float3 bodyLight = (g_SkyHorizon.rgb * 0.35 + g_SkyZenith.rgb * 0.45 + g_SunRadiance.rgb * (0.28 * daySun)) * outdoorCtx + surfIrr * 0.22;
                float3 inScatter = deepTint * max(bodyLight, float3(0.015, 0.020, 0.025)) * g_WaterTuningB.x;
                float3 sDirW     = normalize(g_SunDir.xyz);
                float  sunVisW   = saturate(g_SunRadiance.w * 4.0);
                float3 causticRGB = EvalVibrantCaustic16RGB(tHit.worldPos, sDirW, tHit.t, float(g_FrameIndex & 0xFFFFu) * 0.025);
                // WO-022: Depth-ramped Voronoi caustics + warm shallow turquoise floor (kills shallow neon-cyan glare)
                float  aboveFres  = 1.0 - max(F.r, max(F.g, F.b));
                float  causticDep = smoothstep(0.45, 2.20, tHit.t);
                float3 floorColor = (tAlb * tIrr) * (1.0 + causticRGB * (0.30 * causticDep * g_WaterTuningA.x * sunVisW * outdoorCtx * saturate(aboveFres)));
                float  shallowMask = smoothstep(0.65, 2.80, tHit.t);
                transCol = (min(floorColor, float3(1.65, 1.65, 1.65)) + DecodeHitEmissive(tHit.instanceFlags)) * absorb + min(inScatter, float3(0.28, 0.42, 0.48)) * ((1.0 - absorb) * shallowMask);
            } else {
                float3 deepTint = float3(0.018, 0.062, 0.088) * waterTint;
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
        g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = outHitDist;
        g_OutSpecAlbedo[px] = float4(EnvBRDFApproxDLSS(float3(0.02, 0.02, 0.02), outRough, saturate(dot(wN, V))), 1.0);
        g_CurrReservoirs[pxIdx] = outRes;
        return;
    } else if (isGlass) {
        float3 gN = (dot(N, V) < 0.0) ? -N : N;
        float glassAlpha = saturate((c3.a / 0.45) * g_MaterialParams.z);
        float3 reflOriginRel, R; float ndotv;
        ComputeGlassReflFrameDT(worldPos, relPos, gN, V, 0.03, reflOriginRel, R, ndotv);
        float3 F = F_Schlick(ndotv, float3(0.04, 0.04, 0.04)), reflCol = 0.0, transCol = 0.0;
        HitInfo rHit, tHit; float rDist = 64.0, tDist = 96.0;
        if (TraceClosestHit(reflOriginRel, R, 0.01, 64.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, rHit)) {
            float3 rw = SnapHitWorldDT(g_CameraPos.xyz + rHit.worldPos, rHit.worldNormal); float rSky;
            float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProceduralTexelDetail(rw, rHit.worldNormal));
            reflCol = rAlb * LookupCacheAtWorldHit(rw, rHit.worldNormal, length(rHit.worldPos), rSky, IsFoliageMaterial(rHit.instanceFlags)) + DecodeHitEmissive(rHit.instanceFlags); rDist = rHit.t;
        } else { reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); }
        if (TraceClosestHit(relPos - gN * 0.04, -V, 0.01, 96.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas, tHit)) {
            float3 tw = g_CameraPos.xyz + tHit.worldPos; float tSky;
            float3 tAlb = hasAtlas ? tHit.albedo : (tHit.albedo * EvalProceduralTexelDetail(tw, tHit.worldNormal));
            transCol = tAlb * LookupCacheAtWorldHit(tw, tHit.worldNormal, length(tHit.worldPos), tSky, IsFoliageMaterial(tHit.instanceFlags)) + DecodeHitEmissive(tHit.instanceFlags); skyVis = tSky; tDist = tHit.t;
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
        g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = outHitDist;
        g_OutSpecAlbedo[px] = float4(EnvBRDFApproxDLSS(float3(0.04, 0.04, 0.04), outRough, saturate(dot(gN, V))), 1.0);
        g_CurrReservoirs[pxIdx] = outRes;
        return;
    } else {
        outRough = roughness;
        float3 irrad = 0.0;
        float3 specRad = 0.0;
        bool skyExposed = false;
        bool rainExposed = false;
        if (isHand) {
            // w39g: Shade first-person held/offhand items with direct sun visibility (clearing player body),
            // sky hemisphere, nearby cell emitters, and SHaRC so items never crush black in mid-air or caves.
            float  skyVisUp = 0.0;
            float3 shIrr    = SampleWorldCacheProbe(g_CameraPos.xyz, N, skyVis);
            float3 shUp     = SampleWorldCacheProbe(g_CameraPos.xyz, float3(0.0, 1.0, 0.0), skyVisUp);
            float  effSkyV  = max(skyVis, skyVisUp);
            float3 sunDir   = normalize(g_SunDir.xyz);
            float  sunVisH  = ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4)
                              ? TraceOpaqueShadowVisibility(float3(0.0, 0.0, 0.0), sunDir, 0.35, 96.0, RAY_MASK_OPAQUE)
                              : 0.0;
            float  hemiSky  = max(effSkyV, sunVisH * 0.85);
            float3 skyAmb   = lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, saturate(N.y * 0.5 + 0.5)) * (0.48 * hemiSky);
            irrad           = max(shIrr, shUp * 0.72) + skyAmb + float3(0.07, 0.07, 0.08);
            float  ndotl    = saturate(dot(N, sunDir) * 0.75 + 0.25);
            specRad += lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, 0.5) * F0 * (0.28 * hemiSky * (1.0 - roughness * 0.70));
            if (sunVisH > 0.01 && (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
                float  cScaleH = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
                irrad += g_SunRadiance.rgb * (ndotl * sunVisH * cScaleH * 0.85);
                float3 hHalf = normalize(V + sunDir);
                float  hSpec = pow(saturate(dot(N, hHalf)), lerp(96.0, 12.0, roughness * roughness)) * (1.0 - roughness * 0.65);
                specRad += g_SunRadiance.rgb * F0 * (hSpec * sunVisH * cScaleH * 1.15);
            }
            if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
                int3 htc = int3(floor((g_CameraPos.xyz - float3(g_LightGridOrigin)) * 0.125));
                if (all(htc >= 0) && all(htc < int3(32, 32, 32))) {
                    uint hcBase  = (uint(htc.z) * 1024u + uint(htc.y) * 32u + uint(htc.x)) * 256u;
                    uint hnCell  = min(g_LightGridIndices[hcBase], 8u);
                    float3 hBlSc = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
                    [loop] for (uint hk = 0u; hk < hnCell; ++hk) {
                        uint hs = g_LightGridIndices[hcBase + 1u + hk];
                        if (hs >= g_EmissiveLightCount) continue;
                        EmissiveLight hl = g_EmissiveLights[hs];
                        if (hl.radius <= 0.0) continue;
                        float3 hToL = hl.position - g_CameraPos.xyz;
                        float  hd2  = dot(hToL, hToL);
                        if (hd2 < hl.radius * hl.radius) {
                            float hFall = rcp(hd2 + 1.25) * saturate(1.0 - sqrt(hd2) * rcp(max(hl.radius, 0.5)));
                            irrad += hl.radiance * hBlSc * (hFall * 0.32);
                        }
                    }
                }
            }
            radiance = albedo * irrad + specRad + emissive;
            g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), 1.0);
            g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = outHitDist;
            g_OutSpecAlbedo[px] = float4(EnvBRDFApproxDLSS(F0, outRough, saturate(dot(N, V))), 1.0);
            g_CurrReservoirs[pxIdx] = outRes;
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
            // WO-020 (B4a): pre-DLSS 16x16 tangent-plane snap is OPT-IN. Default = exact continuous surface position
            // (directWorld = worldPos + geoN * 0.014) with per-pixel penumbra jitter so DLSS-RR gets continuous, uncorrelated shadow + GI radiance.
            bool isEntity   = (c3.a > 0.60 && c3.a < 0.88);
            bool usePreSnap = ((g_CacheFlags & TEXEL_CACHE_FLAG_PRE_DLSS_SHADOW_SNAP) != 0u) && !isEntity;
            if (usePreSnap && !isFoliage && c3.a <= 0.5 && distToCam <= 72.0) {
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
            bool isDynEntity     = (c3.a > 0.60 && c3.a < 0.88);
            bool allowEntSelfShd = ((g_CacheFlags & TEXEL_CACHE_FLAG_ENTITY_SELF_SHADOW) != 0u);
            uint entMask         = (isDynEntity && !allowEntSelfShd) ? 0u : RAY_MASK_ENTITY;
            uint sunMask     = RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask;
            uint   dimId        = uint(round(g_BiomeSkyHorizonTint.w));
            bool   isEndFlash   = (dimId == 2u) && (g_EndFlashDirAndIntensity.w > 0.005);
            bool   hasDirLight  = isEndFlash || ((dimId == 0u) && ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4));
            float3 sunVis       = 0.0;
            float3 sunDir       = normalize(g_SunDir.xyz);
            float3 dirRad       = g_SunRadiance.rgb;
            bool   useWorldTexelRt = IsWorldTexelRTMode() && !isDynEntity;
            if (useWorldTexelRt) {
                uint  pkSlot  = g_InTexelSlot.Load(int3(px, 0));
                uint  fSlot   = UnpackSlotIndex(pkSlot);
                uint  rtLod   = UnpackSlotLod(pkSlot);
                uint  cAge    = (fSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[fSlot].age16_lastFrame16) : 0u;
                float cSkyV   = (fSlot != TEXEL_SLOT_INVALID) ? UnpackSkyVis(g_TexelCache[fSlot].age16_lastFrame16) : 0.0;
                float3 cIrr   = (fSlot != TEXEL_SLOT_INVALID) ? UnpackRGB9E5(g_TexelCache[fSlot].historyRGB9E5) : float3(0.0, 0.0, 0.0);
                if (isFoliage) {
                    if (hasDirLight && !isEndFlash) {
                        float fSv = TraceShadowVisibility(directOrigin, sunDir, 0.24, 256.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY, hasAtlas);
                        if (fSv > 0.05) { skyExposed = true; sunVis = fSv.xxx; }
                        float fNdl = dot(N, sunDir);
                        float fSc  = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
                        float fRim = (saturate(-fNdl * 0.55 + 0.45) * 0.32 + pow(saturate(dot(-V, sunDir)), 3.0) * 0.45) * g_LightingTuningA.x;
                        cIrr = max(cIrr, dirRad * (fSv * fSc * (saturate(fNdl) + fRim)));
                    }
                } else {
                    if (cAge == 0u && dot(cIrr, cIrr) <= 1e-8) {
                        if (hasDirLight) {
                            float3 fSD = isEndFlash ? normalize(g_EndFlashDirAndIntensity.xyz) : sunDir;
                            float3 fDR = isEndFlash ? (g_EndFlashColorAndPhase.rgb * (g_EndFlashDirAndIntensity.w * 1.45)) : dirRad;
                            float ndlFb = saturate(dot(geoN, fSD));
                            if (ndlFb > 0.001) { float vFb = TraceOpaqueShadowVisibility(directOrigin, fSD, 0.01, 200.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY); float cSFb = isEndFlash ? 1.0 : ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z); cIrr += fDR * (ndlFb * vFb * cSFb); cSkyV = max(cSkyV, vFb); }
                        }
                        if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
                            int3 tcFb = int3(floor((directWorld - float3(g_LightGridOrigin)) * 0.125));
                            if (all(tcFb >= 0) && all(tcFb < int3(32,32,32))) {
                                uint cbFb = (uint(tcFb.z) * 1024u + uint(tcFb.y) * 32u + uint(tcFb.x)) * 256u;
                                float3 blFb = max(g_BlocklightTint.rgb, float3(0.0,0.0,0.0)) * max(g_BlocklightTint.w, 0.0);
                                uint nFb = min(g_LightGridIndices[cbFb], 24u);
                                uint fbId[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu }; float fbSc[4] = { 0,0,0,0 }; float3 fbC[4] = { float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0) };
                                [loop] for (uint kFb = 0u; kFb < nFb; ++kFb) {
                                    uint lsFb = g_LightGridIndices[cbFb + 1u + kFb]; if (lsFb >= g_EmissiveLightCount) continue;
                                    float3 eC = EvalLocalEmitterContrib(g_EmissiveLights[lsFb], directWorld, geoN, blFb);
                                    float eS = dot(eC, float3(0.2126, 0.7152, 0.0722));
                                    if (eS > fbSc[3]) { fbSc[3] = eS; fbId[3] = lsFb; fbC[3] = eC; [unroll] for (uint fs = 3u; fs > 0u; --fs) { if (fbSc[fs] > fbSc[fs-1u]) { float ts=fbSc[fs-1u]; fbSc[fs-1u]=fbSc[fs]; fbSc[fs]=ts; uint ti=fbId[fs-1u]; fbId[fs-1u]=fbId[fs]; fbId[fs]=ti; float3 tc3=fbC[fs-1u]; fbC[fs-1u]=fbC[fs]; fbC[fs]=tc3; } } }
                                }
                                [unroll] for (uint fi = 0u; fi < 4u; ++fi) {
                                    if (fbId[fi] == 0xFFFFFFFFu) break;
                                    EmissiveLight clF = g_EmissiveLights[fbId[fi]]; float3 toF = clF.position - directWorld; float dF = length(toF);
                                    cIrr += fbC[fi] * TraceEmitterBlockOpaqueVis(clF, directOrigin, toF * rcp(max(dF, 1e-5)), dF, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
                                }
                            }
                        }
                    }
                    uint   faceR = DominantFaceIndex(geoN);
                    float3 tU    = (faceR <= 1u) ? float3(0, 0, 1) : ((faceR <= 3u) ? float3(1, 0, 0) : float3(1, 0, 0));
                    float3 tV    = (faceR <= 1u) ? float3(0, 1, 0) : ((faceR <= 3u) ? float3(0, 0, 1) : float3(0, 1, 0));
                    static const float2 kGiTap[5] = { float2(0,0), float2(-0.25,0), float2(0.25,0), float2(0,-0.25), float2(0,0.25) };
                    float3 giSum = float3(0.0, 0.0, 0.0); float giWSum = 0.0; float giSkyS = 0.0;
                    [unroll] for (uint gi = 0u; gi < 5u; ++gi) {
                        float3 gPos = worldPos + tU * kGiTap[gi].x + tV * kGiTap[gi].y;
                        uint   gS   = TexelCacheLookup(g_TexelCache, BuildRtCoarseGiKeyFromWorld(gPos, geoN), g_TableMask, 6u);
                        if (gS != TEXEL_SLOT_INVALID) {
                            uint gAge = UnpackAge(g_TexelCache[gS].age16_lastFrame16);
                            if (gAge > 0u) {
                                float wG = ((gi == 0u) ? 2.0 : 1.0) * min(float(gAge), 12.0);
                                giSum  += UnpackRGB9E5(g_TexelCache[gS].historyRGB9E5) * wG;
                                giSkyS += UnpackSkyVis(g_TexelCache[gS].age16_lastFrame16) * wG;
                                giWSum += wG;
                            }
                        }
                    }
                    float3 coarseGi = (giWSum > 1e-4) ? (giSum * rcp(giWSum)) : (lerp(g_SkyHorizon.rgb * 0.10, g_SkyZenith.rgb * 0.18, saturate(geoN.y * 0.5 + 0.5)) * max(cSkyV, 0.12));
                    if (giWSum > 1e-4) cSkyV = max(cSkyV, giSkyS * rcp(giWSum));
                    if (fSlot != TEXEL_SLOT_INVALID && IsWorldTexelSmoothFilter()) {
                        float  stepW = rcp(float(RtResFromLod(rtLod)));
                        float  cLum  = dot(cIrr, float3(0.2126, 0.7152, 0.0722));
                        float3 bSum  = cIrr * 2.0; float wSum = 2.0;
                        static const float2 kNb4[4] = { float2(-1,0), float2(1,0), float2(0,-1), float2(0,1) };
                        [unroll] for (uint ni = 0u; ni < 4u; ++ni) {
                            float3 nbW = worldPos + (tU * kNb4[ni].x + tV * kNb4[ni].y) * stepW;
                            uint   nbS = TexelCacheLookup(g_TexelCache, BuildRtTexelKeyFromWorld(nbW, geoN, rtLod), g_TableMask, 6u);
                            if (nbS != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[nbS].age16_lastFrame16) > 0u) {
                                float3 nbIrr = UnpackRGB9E5(g_TexelCache[nbS].historyRGB9E5);
                                float  nbLum = dot(nbIrr, float3(0.2126, 0.7152, 0.0722));
                                float  edgeW = exp(-abs(nbLum - cLum) * rcp(max(cLum * 0.65 + 0.12, 0.12)));
                                bSum += nbIrr * edgeW; wSum += edgeW;
                            }
                        }
                        cIrr = bSum * rcp(max(wSum, 1e-4));
                    }
                    cIrr += coarseGi;
                }
                if (cSkyV > 0.12) { skyExposed = true; }
                if (geoN.y > 0.5 && skyExposed && distToCam < 12.0 && hasDirLight && !isEndFlash) {
                    cIrr *= TraceSunContactShadow(relPos, sunDir, distToCam, rng);
                }
                if (!isFoliage && !IsWorldTexelSmoothFilter()) {
                    uint bayLod = (rtLod > 0u) ? (rtLod - 1u) : 0u;
                    cIrr = ApplyTexelLockedBayerLightingCrush(cIrr, worldPos, geoN, bayLod, px, distToCam);
                }
                irrad += cIrr;
                if (roughness < 0.62 && g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
                    int3 tcR = int3(floor((directWorld - float3(g_LightGridOrigin)) * 0.125));
                    if (all(tcR >= 0) && all(tcR < int3(32,32,32))) {
                        float3 blRt = max(g_BlocklightTint.rgb, float3(0.0,0.0,0.0)) * max(g_BlocklightTint.w, 0.0);
                        uint cbR = (uint(tcR.z) * 1024u + uint(tcR.y) * 32u + uint(tcR.x)) * 256u;
                        uint nR = min(g_LightGridIndices[cbR], 32u);
                        uint rtSpId[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
                        float rtSpSc[4] = { 0.0, 0.0, 0.0, 0.0 };
                        float3 rtSpC[4] = { float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0) };
                        [loop] for (uint kR = 0u; kR < nR; ++kR) {
                            uint lsR = g_LightGridIndices[cbR + 1u + kR]; if (lsR >= g_EmissiveLightCount) continue;
                            float3 cR = EvalLocalEmitterContrib(g_EmissiveLights[lsR], directWorld, N, blRt);
                            float scR = dot(cR, float3(0.2126, 0.7152, 0.0722));
                            if (scR > rtSpSc[3] && scR > 0.004) {
                                rtSpSc[3] = scR; rtSpId[3] = lsR; rtSpC[3] = cR;
                                [unroll] for (uint rs = 3u; rs > 0u; --rs) {
                                    if (rtSpSc[rs] > rtSpSc[rs - 1u]) {
                                        float ts = rtSpSc[rs - 1u]; rtSpSc[rs - 1u] = rtSpSc[rs]; rtSpSc[rs] = ts;
                                        uint ti = rtSpId[rs - 1u]; rtSpId[rs - 1u] = rtSpId[rs]; rtSpId[rs] = ti;
                                        float3 tc3 = rtSpC[rs - 1u]; rtSpC[rs - 1u] = rtSpC[rs]; rtSpC[rs] = tc3;
                                    }
                                }
                            }
                        }
                        uint nSp = (distToCam <= 16.0) ? 4u : ((distToCam <= 48.0 && roughness < 0.36) ? 2u : 0u);
                        [loop] for (uint si = 0u; si < nSp; ++si) {
                            if (rtSpId[si] == 0xFFFFFFFFu) break;
                            EmissiveLight clR = g_EmissiveLights[rtSpId[si]];
                            float3 toR = clR.position - directWorld; float dR = length(toR); float3 LR = toR * rcp(max(dR, 1e-5));
                            float3 HR = normalize(V + LR); float ndhLR = saturate(dot(N, HR));
                            float aLR = max(roughness * roughness, 0.020); float a2LR = aLR * aLR; float dnLR = ndhLR * ndhLR * (a2LR - 1.0) + 1.0;
                            float DLR = a2LR * rcp(3.14159265 * dnLR * dnLR + 1e-5);
                            if (DLR <= 0.002) continue;
                            float vR = TraceEmitterBlockOpaqueVis(clR, directOrigin, LR, dR, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
                            if (vR <= 0.01) continue;
                            float3 FLR = F_Schlick(saturate(dot(V, HR)), (roughness >= 0.46) ? float3(0.045, 0.045, 0.045) : F0);
                            specRad += min(FLR * (DLR * 0.34), float3(2.2, 2.2, 2.2)) * rtSpC[si] * (vR * ((roughness < 0.36) ? 1.0 : 0.60));
                        }
                    }
                }
            } else {

            if (hasDirLight) {
                if (isEndFlash) {
                    sunDir = normalize(g_EndFlashDirAndIntensity.xyz);
                    dirRad = g_EndFlashColorAndPhase.rgb * (g_EndFlashDirAndIntensity.w * 1.45);
                } else {
                    sunDir = SampleSoftSunDirPT(rng);
                    dirRad = g_SunRadiance.rgb;
                }
                float  ndotl  = dot(N, sunDir);
                float  cScale = isEndFlash ? 1.0 : ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z);
                if (ndotl > 0.001 || isFoliage) {
                    // For foliage, offset tMin to 0.24 so a leaf face never self-acnes; for self-shadowing actors, raise bias slightly
                    float3 sunOrigin = (isDynEntity && allowEntSelfShd) ? (directOrigin + geoN * 0.020) : directOrigin;
                    float  sunTMin   = isFoliage ? 0.24 : ((isDynEntity && allowEntSelfShd) ? 0.032 : 0.002);
                    float3 vis = 1.0;
                    if (farLodW < 0.99) {
                        vis = ((g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u && distToCam <= 48.0)
                            ? TraceTintedShadowVisibility(sunOrigin, sunDir, sunTMin, 512.0, sunMask, hasAtlas)
                            : TraceSoftFoliageShadowVisibility(sunOrigin, sunDir, sunTMin, 512.0, sunMask, hasAtlas);
                    }
                    if (farLodW > 0.01 && !isEndFlash) {
                        float ssVis = TraceScreenSpaceSunVis(relPos, sunDir, distToCam, rng);
                        vis = lerp(vis, ssVis.xxx, farLodW);
                    }
                    if (!isDynEntity && !isFoliage && geoN.y > 0.5 && ndotl > 0.14 && distToCam < 12.0 && max(vis.r, max(vis.g, vis.b)) > 0.05) {
                        vis *= TraceSunContactShadow(relPos, sunDir, distToCam, rng);
                    }
                    // Preserve outdoor skyExposed BEFORE cloud/distant-mountain shadow attenuation so ambient GI never crushes!
                    if (max(vis.r, max(vis.g, vis.b)) > 0.05) skyExposed = true;
                    if (!isEndFlash && dimId == 0u && max(vis.r, max(vis.g, vis.b)) > 0.05) {
                        vis *= EvaluateCloudShadowFactor(directWorld, sunDir);
                        if (max(vis.r, max(vis.g, vis.b)) > 0.5) {
                            vis *= SampleDistantLodSunShadow(directWorld, relPos, geoN, sunDir);
                        }
                    }
                    float sunVisL = dot(vis, float3(0.2126, 0.7152, 0.0722));
                    sunVis = vis;
                    float sunVisMax = max(vis.r, max(vis.g, vis.b));
                    if (ndotl > 0.001) {
                        float3 sunContrib = dirRad * vis * (ndotl * cScale);
                        // 1.2 Saturated Shadow Terminators (warm-chroma surge along 0.15..0.75 shadow & grazing terminator)
                        if (!isEndFlash && g_ArtColorA.z > 0.005 && g_SunRadiance.w > -0.02) {
                            float penTerm = smoothstep(0.04, 0.36, sunVisL) * (1.0 - smoothstep(0.44, 0.90, sunVisL));
                            float ndlTerm = smoothstep(0.01, 0.24, ndotl) * (1.0 - smoothstep(0.30, 0.68, ndotl)) * saturate(sunVisL * 1.4);
                            float termW   = saturate(max(penTerm, ndlTerm * 0.72)) * saturate(g_ArtColorA.z * 0.50);
                            if (termW > 0.005) {
                                float  scL    = dot(sunContrib, float3(0.2126, 0.7152, 0.0722));
                                float3 scSat  = max(lerp(scL.xxx, sunContrib * float3(1.18, 1.00, 0.80), 1.0 + termW * 0.85), 0.0);
                                sunContrib    = lerp(sunContrib, scSat * (scL * rcp(max(dot(scSat, float3(0.2126, 0.7152, 0.0722)), 1e-5))), termW);
                            }
                        }
                        if (!isEndFlash && (g_CacheFlags & TEXEL_CACHE_FLAG_EYE_IN_WATER) != 0u && g_SunRadiance.w > 0.02 && sunVisMax > 0.05) {
                            float  approxDepth = max(g_CameraPos.y - directWorld.y + 1.5, 0.4);
                            float3 caustRGB    = EvalVibrantCaustic16RGB(directWorld - g_CameraPos.xyz, sunDir, approxDepth, float(g_FrameIndex & 0xFFFFu) * 0.025);
                            // WO-022: Voronoi underwater caustics (focused sunlight modulation + subtle scatter boost)
                            float  cGain       = g_WaterTuningA.x * g_WaterTuningB.y * sunVisMax * max(dot(geoN, sunDir), 0.25);
                            albedo            *= (1.0 + caustRGB * (0.42 * cGain));
                        }
                        irrad += sunContrib;
                    }
                    if (isFoliage && !isEndFlash && g_SunRadiance.w > 0.01) {
                        // Wide cloud-style forward-scatter phase toward the sun
                        float cosSun   = saturate(dot(-V, sunDir));
                        float hgPhase  = pow(cosSun, 6.0) * 1.15 + pow(cosSun, 2.0) * 0.40 + 0.08;
                        float backMask = 0.25 + 0.75 * (1.0 - saturate(dot(N, sunDir)));
                        float sunLeak  = max(sunVis.r, max(sunVis.g, sunVis.b));
                        float edgeMask = saturate(max(smoothstep(0.02, 0.55, sunLeak) * 1.15, smoothstep(0.12, 0.70, skyVis) * 0.65));
                        float rimBoost = 0.68;
                        float3 sssTint = pow(max(albedo, float3(0.02, 0.02, 0.02)), 0.70);
                        irrad += dirRad * sssTint * (hgPhase * backMask * edgeMask * rimBoost * 0.95 * g_LightingTuningA.x);
                    }
                }
                // WO-021 Task 5A: Expanded MERS-style SSS (0 extra rays: entities, snow/ice, wax/honey/coral)
                float f0MaxMers = max(F0.r, max(F0.g, F0.b));
                if (!isFoliage && !isEndFlash && f0MaxMers < 0.15 && g_VvParityParamsA.y > 0.01 && g_SunRadiance.w > 0.01) {
                    float  aLum = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                    float  aMax = max(albedo.r, max(albedo.g, albedo.b));
                    float  aMin = min(albedo.r, min(albedo.g, albedo.b));
                    float  aSat = (aMax - aMin) / max(aMax, 1e-4);
                    float  sssW = 0.0;
                    float3 sssT = float3(1.0, 1.0, 1.0);
                    if (isDynEntity) {
                        sssW = 0.35;
                        sssT = float3(1.15, 0.78, 0.62);
                    } else if (aLum > 0.68 && aSat < 0.18 && roughness > 0.55) {
                        sssW = 0.42;
                        sssT = float3(0.76, 0.94, 1.12);
                    }
                    // w49: Strictly entities and sunlit snow/ice get SSS (removed broad aSat>0.38 wrap that washed out wood/dirt/grass)
                    if (sssW > 0.0) {
                        float sVisM   = max(sunVis.r, max(sunVis.g, sunVis.b));
                        if (sVisM > 0.02) {
                            float wrap    = saturate((dot(N, sunDir) + 0.30) / 1.30) * (1.0 - saturate(dot(N, sunDir)));
                            float backLit = pow(saturate(dot(V, -sunDir) * 0.5 + 0.5), 3.0) * sVisM;
                            irrad += sssT * dirRad * ((wrap * 0.16 + backLit * 0.14) * sssW * g_VvParityParamsA.y * sVisM);
                        }
                    }
                }
            }
            // WO-022: Reflected water caustics strictly on shaded shoreline walls, docks & undersides (never sunlit top sand)
            if (dimId == 0u && (g_CacheFlags & TEXEL_CACHE_FLAG_EYE_IN_WATER) == 0u && !isFoliage && !isDynEntity &&
                skyExposed && distToCam < 32.0 && geoN.y < 0.35 && dot(geoN, sunDir) < 0.35 && g_SunRadiance.w > 0.08 &&
                g_VvParityParamsA.w > 0.01 && g_WaterTuningA.x > 0.01) {
                float3 waterProbeDir = normalize(float3(geoN.x * 0.45 - sunDir.x * 0.30, -0.82, geoN.z * 0.45 - sunDir.z * 0.30));
                RayDesc wRay;
                wRay.Origin    = rayOrigin;
                wRay.Direction = waterProbeDir;
                wRay.TMin      = 0.05;
                wRay.TMax      = 4.5;
                RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> wQ;
                wQ.TraceRayInline(g_SceneTLAS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, RAY_MASK_WATER, wRay);
                if (wQ.Proceed() == false && wQ.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
                    uint wFlags = g_InstanceMetadata[wQ.CommittedInstanceID()].instanceFlags;
                    if ((wFlags & 2u) != 0u) {
                        float wHitT = wQ.CommittedRayT();
                        if (TraceOpaqueShadowVisibility(rayOrigin, waterProbeDir, 0.05, max(wHitT - 0.04, 0.05), RAY_MASK_OPAQUE | RAY_MASK_ENTITY) > 0.5) {
                            float3 caustRGB   = EvalVibrantCaustic16RGB(directWorld - g_CameraPos.xyz + float3(0.0, 0.5, 0.0), sunDir, 1.2, float(g_FrameIndex & 0xFFFFu) * 0.025);
                            float  bounceFade = exp(-wHitT * 0.65) * saturate((0.35 - dot(geoN, sunDir)) * 2.5) * smoothstep(32.0, 18.0, distToCam);
                            irrad += dirRad * caustRGB * (0.18 * bounceFade * g_VvParityParamsA.w * g_WaterTuningA.x);
                        }
                    }
                }
            }
            float3 blScale      = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
            uint   dlQual       = GetDirectLightQuality(); // 0=Fast(2+1), 1=Bal(2+2), 2=Ultra(4+2)
            uint   kTopCount    = (dlQual >= 2u) ? 4u : 2u;
            uint   kNearCount   = (dlQual == 0u) ? 1u : 2u;
            bool   inGrid       = false;
            bool   cellOverflow = false;
            uint   bestId[4]    = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
            float  bestSc[4]    = { 0.0, 0.0, 0.0, 0.0 };
            float  bestD2[4]    = { 1e20, 1e20, 1e20, 1e20 };
            float3 bestC[4]     = { float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0) };
            uint   nearId[2]    = { 0xFFFFFFFFu, 0xFFFFFFFFu };
            float  nearD2[2]    = { 1e20, 1e20 };
            float  nearSc[2]    = { 0.0, 0.0 };
            float3 nearC[2]     = { float3(0, 0, 0), float3(0, 0, 0) };
            uint   risSlot      = 0xFFFFFFFFu;
            float  risWSum      = 0.0;
            float  risTarget    = 0.0;
            float  risM         = 0.0;
            uint   risSlotB     = 0xFFFFFFFFu;
            float  risWSumB     = 0.0;
            float  risTargetB   = 0.0;
            if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
                int3 tc = int3(floor((directWorld - float3(g_LightGridOrigin)) * 0.125));
                if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
                    inGrid = true;
                    uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
                    cBase = WaveActiveAllEqual(cBase) ? WaveReadLaneFirst(cBase) : cBase;

                    uint rawCell0 = g_LightGridIndices[cBase];
                    cellOverflow  = (rawCell0 > 191u);
                    uint nCell0   = min(rawCell0, 191u);

                    bool  isRdNative   = ((g_CacheFlags & TEXEL_CACHE_FLAG_D3D12_Y_DOWN) != 0u);
                    int3  surfVoxel    = int3(floor(directWorld - geoN * 0.08));
                    float albLuma      = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                    float albPeak      = max(albedo.r, max(albedo.g, albedo.b));
                    float f0Peak       = max(F0.r, max(F0.g, F0.b));
                    // w39f: Only emit on solid/bright cores (never dark iron lantern cages or wooden torch sticks).
                    bool  needSurfEmit = isRdNative && (f0Peak < 0.34) && (emTier == 0u || (max(emissive.r, max(emissive.g, emissive.b)) < 0.8));

                    // 1. Bounded sorted Bucket 0 scan (w39i: uniform directCap removes 8x8 cellOverflow brightness cliff;
                    //    surface-voxel & beacon-beam emission folded directly into this loop to cut b4a_ms).
                    uint directCap = (distToCam > 24.0) ? min(nCell0, 40u) : min(nCell0, 56u);
                    if (needSurfEmit && albPeak > 0.03 && nCell0 > directCap) {
                        [loop] for (uint ek = directCap; ek < nCell0; ++ek) {
                            uint eSlot = g_LightGridIndices[cBase + 1u + ek];
                            if (eSlot >= g_EmissiveLightCount) continue;
                            EmissiveLight ecl = g_EmissiveLights[eSlot];
                            int3 cVox        = int3(floor(ecl.position));
                            bool isSolidSrc  = ((ecl.blockTypeId & 0x80000000u) != 0u);
                            bool isBeaconSrc = ((ecl.blockTypeId & 0x08000000u) != 0u);
                            bool isBeamCol   = isBeaconSrc &&
                                               (cVox.x == surfVoxel.x && cVox.z == surfVoxel.z &&
                                                surfVoxel.y > cVox.y && surfVoxel.y <= 320);
                            if (isBeamCol) {
                                float  beamPeak = max(albPeak, 0.04);
                                float3 beamHue  = albedo * rcp(beamPeak);
                                float3 vividCol = lerp(beamHue, float3(1.0, 1.0, 1.0), 0.16);
                                float  beamAttn = lerp(0.85, 1.0, saturate(1.0 - float(surfVoxel.y - cVox.y) * (1.0 / 384.0)));
                                emissive        = max(emissive, vividCol * (5.2 * beamAttn));
                                needSurfEmit    = false;
                                break;
                            } else if (albPeak > 0.28 && all(cVox == surfVoxel)) {
                                if (isSolidSrc || (albPeak > 0.72 && albLuma > 0.48)) {
                                    float  peakC        = max(ecl.radiance.r, max(ecl.radiance.g, ecl.radiance.b));
                                    float3 emitTint     = (peakC > 1e-4) ? (ecl.radiance / peakC) : float3(1.0, 1.0, 1.0);
                                    float  emitStrength = isSolidSrc ? clamp(peakC * 0.40, 1.3, 4.4) : clamp(peakC * 0.62, 1.6, 8.5);
                                    emissive            = max(emissive, albedo * lerp(float3(1.0, 1.0, 1.0), emitTint, 0.45) * emitStrength);
                                    needSurfEmit        = false;
                                    break;
                                }
                            }
                        }
                    }
                    [loop] for (uint k = 0u; k < directCap; ++k) {
                        uint lSlot = g_LightGridIndices[cBase + 1u + k];
                        if (lSlot >= g_EmissiveLightCount) continue;
                        EmissiveLight cl = g_EmissiveLights[lSlot];
                        if (cl.radius <= 0.0) continue;
                        if (needSurfEmit && albPeak > 0.03) {
                            int3 cVox        = int3(floor(cl.position));
                            bool isSolidSrc  = ((cl.blockTypeId & 0x80000000u) != 0u);
                            bool isBeaconSrc = ((cl.blockTypeId & 0x08000000u) != 0u);
                            bool isBeamCol   = isBeaconSrc &&
                                               (cVox.x == surfVoxel.x && cVox.z == surfVoxel.z &&
                                                surfVoxel.y > cVox.y && surfVoxel.y <= 320);
                            if (isBeamCol) {
                                float  beamPeak = max(albPeak, 0.04);
                                float3 beamHue  = albedo * rcp(beamPeak);
                                float3 vividCol = lerp(beamHue, float3(1.0, 1.0, 1.0), 0.16);
                                float  beamAttn = lerp(0.85, 1.0, saturate(1.0 - float(surfVoxel.y - cVox.y) * (1.0 / 384.0)));
                                emissive        = max(emissive, vividCol * (5.2 * beamAttn));
                                needSurfEmit    = false;
                            } else if (albPeak > 0.28 && all(cVox == surfVoxel)) {
                                if (isSolidSrc || (albPeak > 0.72 && albLuma > 0.48)) {
                                    float  peakC        = max(cl.radiance.r, max(cl.radiance.g, cl.radiance.b));
                                    float3 emitTint     = (peakC > 1e-4) ? (cl.radiance / peakC) : float3(1.0, 1.0, 1.0);
                                    float  emitStrength = isSolidSrc ? clamp(peakC * 0.40, 1.3, 4.4) : clamp(peakC * 0.62, 1.6, 8.5);
                                    emissive            = max(emissive, albedo * lerp(float3(1.0, 1.0, 1.0), emitTint, 0.45) * emitStrength);
                                    needSurfEmit        = false;
                                }
                            }
                        }
                        float3 toL   = cl.position - directWorld;
                        float  d2    = dot(toL, toL);
                        float  r2Max = cl.radius * cl.radius;
                        if (d2 >= r2Max) continue;
                        if (dot(N, toL) <= 0.0) continue;
                        float3 contrib = EvalLocalEmitterContrib(cl, directWorld, N, blScale);
                        float  sc      = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                        if (sc <= 1e-6) continue;
                        float  rankSc  = max(sc, max(contrib.r, max(contrib.g, contrib.b)) * 0.42);

                        uint  minIdx = 0u;
                        float minSc  = bestSc[0];
                        [unroll] for (uint b = 1u; b < 4u; ++b) {
                            if (b < kTopCount && bestSc[b] < minSc) { minSc = bestSc[b]; minIdx = b; }
                        }
                        uint   evSlot = lSlot;
                        float  evSc   = sc;
                        float  evD2   = d2;
                        float3 evC    = contrib;
                        if (rankSc > minSc) {
                            evSlot         = bestId[minIdx];
                            evD2           = bestD2[minIdx];
                            evC            = bestC[minIdx];
                            evSc           = dot(evC, float3(0.2126, 0.7152, 0.0722));
                            bestId[minIdx] = lSlot;
                            bestSc[minIdx] = rankSc;
                            bestD2[minIdx] = d2;
                            bestC[minIdx]  = contrib;
                        }
                        if (evSlot != 0xFFFFFFFFu && evSc > 1e-6) {
                            uint  maxNearIdx = 0u;
                            float maxNearD2  = nearD2[0];
                            if (kNearCount > 1u && nearD2[1] > maxNearD2) { maxNearD2 = nearD2[1]; maxNearIdx = 1u; }
                            if (evD2 < maxNearD2) {
                                uint   oldN = nearId[maxNearIdx];
                                float  oldS = nearSc[maxNearIdx];
                                nearId[maxNearIdx] = evSlot;
                                nearD2[maxNearIdx] = evD2;
                                nearSc[maxNearIdx] = evSc;
                                nearC[maxNearIdx]  = evC;
                                evSlot = oldN;
                                evSc   = oldS;
                            }
                            if (evSlot != 0xFFFFFFFFu && evSc > 1e-6) {
                                risWSum += evSc;
                                if (NextFloat(rng) * risWSum < evSc) { risSlot = evSlot; risTarget = evSc; }
                                if (dlQual >= 1u) {
                                    risWSumB += evSc;
                                    if (NextFloat(rng) * risWSumB < evSc) { risSlotB = evSlot; risTargetB = evSc; }
                                }
                            }
                        }
                    }

                    // 1a. Narrow self-emit overflow tail for very bright solid cores (e.g., dense 8x8 sea-lantern ceilings)
                    if (needSurfEmit && (nCell0 > directCap) && (albPeak > 0.48)) {
                        [loop] for (uint ke = directCap; ke < nCell0; ++ke) {
                            uint eSlot = g_LightGridIndices[cBase + 1u + ke];
                            if (eSlot >= g_EmissiveLightCount) continue;
                            EmissiveLight ce = g_EmissiveLights[eSlot];
                            if (ce.radius <= 0.0) continue;
                            if (((ce.blockTypeId & 0x80000000u) != 0u) && all(int3(floor(ce.position)) == surfVoxel)) {
                                float  peakC        = max(ce.radiance.r, max(ce.radiance.g, ce.radiance.b));
                                float3 emitTint     = (peakC > 1e-4) ? (ce.radiance / peakC) : float3(1.0, 1.0, 1.0);
                                emissive            = albedo * lerp(float3(1.0, 1.0, 1.0), emitTint, 0.45) * clamp(peakC * 0.40, 1.3, 4.4);
                                needSurfEmit        = false;
                                break;
                            }
                        }
                    }

                    // 1b. Stratified unbiased tail for nCell0 > directCap (w39i: always active, zero 8x8 cell cliff)
                    if (nCell0 > directCap) {
                        uint  tailCount = nCell0 - directCap;
                        uint  S         = (dlQual >= 2u) ? 12u : 8u;
                        uint  numSteps  = min(tailCount, S);
                        float stride    = (tailCount <= S) ? 1.0 : (float(tailCount) * rcp(float(S)));
                        [loop] for (uint s = 0u; s < numSteps; ++s) {
                            uint k2 = (tailCount <= S)
                                ? (directCap + s)
                                : (directCap + min(uint((float(s) + NextFloat(rng)) * stride), tailCount - 1u));
                            uint lSlot = g_LightGridIndices[cBase + 1u + k2];
                            if (lSlot >= g_EmissiveLightCount) continue;
                            EmissiveLight clT = g_EmissiveLights[lSlot];
                            if (clT.radius <= 0.0) continue;
                            float3 toLT = clT.position - directWorld;
                            if (dot(toLT, toLT) >= clT.radius * clT.radius || dot(N, toLT) <= 0.0) continue;
                            float3 contrib = EvalLocalEmitterContrib(clT, directWorld, N, blScale);
                            float  sc      = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                            if (sc > 1e-6) {
                                float w = sc * stride;
                                risWSum += w;
                                if (NextFloat(rng) * risWSum < w) { risSlot = lSlot; risTarget = sc; }
                                if (dlQual >= 1u) {
                                    risWSumB += w;
                                    if (NextFloat(rng) * risWSumB < w) { risSlotB = lSlot; risTargetB = sc; }
                                }
                            }
                        }
                    }

                    // 2. Deterministic shading of winning Top-K + Nearest-K lights (zero arc seams)
                    float  sunLum   = dot(irrad, float3(0.2126, 0.7152, 0.0722));
                    uint   totalDet = kTopCount + kNearCount;
                    [loop] for (uint tk = 0u; tk < totalDet; ++tk) {
                        bool   isTop = (tk < kTopCount);
                        uint   lSlot = isTop ? bestId[tk] : nearId[tk - kTopCount];
                        if (lSlot == 0xFFFFFFFFu || lSlot >= g_EmissiveLightCount) continue;
                        float3 contrib = isTop ? bestC[tk] : nearC[tk - kTopCount];
                        float  candLum = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                        if (sunLum > 0.45 && candLum < 0.002) continue;
                        EmissiveLight cl = g_EmissiveLights[lSlot];
                        float3 toL = cl.position - directWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                        float3 xiS  = float3(NextFloat(rng), NextFloat(rng), NextFloat(rng));
                        float3 toS  = SampleJitteredEmitterTarget(cl, directWorld, geoN, xiS) - directWorld;
                        float sDist = length(toS);
                        bool isBrightest = isTop && (bestSc[tk] >= bestSc[0] && bestSc[tk] >= bestSc[1] && bestSc[tk] >= bestSc[2] && bestSc[tk] >= bestSc[3]);
                        float3 vis = TraceEmitterVisPT(cl, directOrigin, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasAtlas, (isBrightest && distToCam <= 24.0), entMask);
                        irrad += contrib * vis;
                        if (roughness < 0.62 && max(vis.r, max(vis.g, vis.b)) > 0.01) {
                            float3 H = normalize(V + L); float ndh = saturate(dot(N, H));
                            bool isMatte = (roughness >= 0.46); float specR = roughness;
                            float a = max(specR * specR, 0.018); float a2 = a * a; float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                            float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                            float3 F = F_Schlick(saturate(dot(V, H)), isMatte ? float3(0.045, 0.045, 0.045) : F0);
                            float albL = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                            float matteGain = isMatte ? (0.38 * smoothstep(0.05, 0.32, albL) * (1.0 - smoothstep(0.66, 0.82, roughness))) : 0.36;
                            specRad += min(F * (D * matteGain), float3(2.8, 2.8, 2.8)) * contrib * vis;
                        }
                    }

                    // 3. Direct Top-2 Bucket 1 (Redstone/Subtle, distToCam <= 18m): direct DXR shadow evaluation ranked by peak channel so vivid redstone never loses to 0.2126 Rec.709 red luma
                    if (distToCam <= 18.0) {
                        uint rawCell1 = g_LightGridIndices[cBase + 192u];
                        uint nCell1 = min(rawCell1, 63u);
                        uint   b1Id[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
                        float  b1Sc[2] = { 0.0, 0.0 };
                        float3 b1C[2]  = { float3(0, 0, 0), float3(0, 0, 0) };
                        [loop] for (uint k3 = 0u; k3 < nCell1; ++k3) {
                            uint lSlot = g_LightGridIndices[cBase + 193u + k3];
                            if (lSlot >= g_EmissiveLightCount) continue;
                            EmissiveLight cl1 = g_EmissiveLights[lSlot];
                            if (cl1.radius <= 0.0) continue;
                            float3 toL1 = cl1.position - directWorld;
                            if (dot(toL1, toL1) >= cl1.radius * cl1.radius || dot(N, toL1) <= 0.0) continue;
                            float3 contrib = EvalLocalEmitterContrib(cl1, directWorld, N, blScale);
                            float  sc      = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                            float  rank1   = max(sc, max(contrib.r, max(contrib.g, contrib.b)) * 0.55);
                            if (rank1 <= 1e-6) continue;
                            uint   evSlot = lSlot;
                            float  evSc   = rank1;
                            uint   minB1  = (b1Sc[1] < b1Sc[0]) ? 1u : 0u;
                            if (rank1 > b1Sc[minB1]) {
                                evSlot      = b1Id[minB1];
                                evSc        = b1Sc[minB1];
                                b1Id[minB1] = lSlot;
                                b1Sc[minB1] = rank1;
                                b1C[minB1]  = contrib;
                            }
                            if (evSlot != 0xFFFFFFFFu && evSc > 1e-6) {
                                risWSum += evSc;
                                if (NextFloat(rng) * risWSum < evSc) { risSlot = evSlot; risTarget = evSc; }
                                if (dlQual >= 1u) {
                                    risWSumB += evSc;
                                    if (NextFloat(rng) * risWSumB < evSc) { risSlotB = evSlot; risTargetB = evSc; }
                                }
                            }
                        }
                        [unroll] for (uint bi = 0u; bi < 2u; ++bi) {
                            if (b1Id[bi] == 0xFFFFFFFFu) continue;
                            EmissiveLight clB = g_EmissiveLights[b1Id[bi]];
                            float3 toB  = clB.position - directWorld;
                            float  dB   = length(toB);
                            float3 LB   = toB * rcp(max(dB, 1e-5));
                            float3 visB = TraceEmitterVisPT(clB, directOrigin, LB, dB, hasAtlas, false, entMask);
                            irrad      += b1C[bi] * visB;
                            if (roughness < 0.72) {
                                float3 HB   = normalize(LB + V);
                                float  ndhB = saturate(dot(N, HB));
                                float  aB   = max(roughness * roughness, 0.025);
                                float  a2B  = aB * aB;
                                float  dnB  = ndhB * ndhB * (a2B - 1.0) + 1.0;
                                float  DB   = a2B * rcp(3.14159265 * dnB * dnB + 1e-5);
                                float3 FB   = F_Schlick(saturate(dot(V, HB)), F0);
                                specRad    += min(FB * (DB * 0.30), float3(2.2, 2.2, 2.2)) * b1C[bi] * visB;
                            }
                        }
                    }
                    if (risSlot != 0xFFFFFFFFu) risM = 1.0;
                }
            }
            if (!inGrid) {
                // Light Tree spans 100% of world emitters outside bestId[0..3] and nearId[0..1].
                // MUST replace (never add to) grid risWSum to avoid 2.0x double-counting on cellOverflow!
                uint treeN = (distToCam > 120.0) ? 12u : 6u;
                float treeWSum = 0.0; uint tSlot = 0xFFFFFFFFu; float tTarget = 0.0;
                float treeWSumB = 0.0; uint tSlotB = 0xFFFFFFFFu; float tTargetB = 0.0;
                [loop] for (uint c = 0u; c < treeN; ++c) {
                    uint cSlot; float cPdf;
                    if (SampleLightTreePT(directWorld, N, rng, cSlot, cPdf)) {
                        if (inGrid && (cSlot == bestId[0] || cSlot == bestId[1] || cSlot == bestId[2] || cSlot == bestId[3] || cSlot == nearId[0] || cSlot == nearId[1])) continue;
                        float3 contrib = EvalLocalEmitterContrib(g_EmissiveLights[cSlot], directWorld, N, blScale);
                        float pHat = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                        if (pHat > 1e-6) {
                            float w = pHat * rcp(max(cPdf, 1e-6));
                            treeWSum += w;
                            if (NextFloat(rng) * treeWSum < w) { tSlot = cSlot; tTarget = pHat; }
                            if (dlQual >= 1u) {
                                treeWSumB += w;
                                if (NextFloat(rng) * treeWSumB < w) { tSlotB = cSlot; tTargetB = pHat; }
                            }
                        }
                    }
                }
                risSlot    = tSlot;
                risTarget  = tTarget;
                risWSum    = (tSlot != 0xFFFFFFFFu && tTarget > 1e-6) ? (treeWSum * rcp(float(treeN))) : 0.0;
                risSlotB   = tSlotB;
                risTargetB = tTargetB;
                risWSumB   = (tSlotB != 0xFFFFFFFFu && tTargetB > 1e-6) ? (treeWSumB * rcp(float(treeN))) : 0.0;
                risM       = 1.0; // Always count this frame's unbiased tree trial even if all 8 hit bestId/nearId/backface
            }

            // 5. Unbiased Temporal ReSTIR combine: validate current candidate BEFORE temporal merge
            float initVis = 0.0;
            if (risSlot != 0xFFFFFFFFu && risWSum > 1e-6 && risTarget > 1e-6) {
                EmissiveLight cInit = g_EmissiveLights[risSlot];
                float3 toInit = cInit.position - directWorld;
                float  dInit  = length(toInit);
                if (dInit > 0.05) {
                    float3 lInit  = toInit * rcp(dInit);
                    float3 xiI    = float3(NextFloat(rng), NextFloat(rng), NextFloat(rng));
                    float3 toSI   = SampleJitteredEmitterTarget(cInit, directWorld, geoN, xiI) - directWorld;
                    float  sDistI = length(toSI);
                    float3 vInit  = TraceEmitterVisPT(cInit, directOrigin, (sDistI > 1e-4) ? (toSI / sDistI) : lInit, sDistI, hasAtlas, false, entMask);
                    initVis = max(vInit.r, max(vInit.g, vInit.b));
                } else {
                    initVis = 1.0;
                }
            }
            float curW = (initVis > 0.01 && risTarget > 1e-6) ? (risWSum * rcp(risTarget)) : 0.0;
            uint  curM = (risWSum > 1e-6 || risM > 0.5) ? 1u : 0u;

            uint  winSlot         = (curW > 0.0) ? risSlot : 0xFFFFFFFFu;
            float winTarget       = (curW > 0.0) ? risTarget : 0.0;
            float combWSum        = (curW > 0.0) ? (risTarget * curW) : 0.0;
            uint  combM           = curM;
            bool  pickedFromReuse = false;

            float distTaper   = smoothstep(20.0, 64.0, distToCam);
            float maxW        = lerp(64.0, 6.0, distTaper);
            float maxTailDiff = lerp(14.0, 2.0, distTaper);
            uint  prevMCap    = 14u;
            bool  prevValid   = false;

            if (g_EmissiveLightCount > 0u) {
                float2 currUv = (float2(px) + 0.5) / float2(g_RenderSize);
                float2 mvec   = g_Colortex4.Load(int3(px, 0)).xy;
                float2 prevUv = currUv + mvec;
                if (all(prevUv >= 0.0) && all(prevUv < 1.0)) {
                    int2 qPx = clamp(int2(prevUv * float2(g_RenderSize)), int2(0, 0), int2(g_RenderSize) - 1);
                    float3 prevNRaw = g_Colortex3.Load(int3(qPx, 0)).rgb;
                    float3 prevN    = (dot(prevNRaw, prevNRaw) > 1e-6) ? normalize(prevNRaw) : N;
                    DIReservoir prevR = g_PrevReservoirs[uint(qPx.y) * g_RenderSize.x + uint(qPx.x)];
                    float3 dHit = prevR.hitPos - directWorld;
                    float planeTol = min(max(0.06, distToCam * 0.006), 0.22);
                    float hitTolSq = min(max(0.25, distToCam * distToCam * 0.00045), 1.40);
                    if (dot(prevN, N) >= 0.90 && prevR.M > 0.0 && dot(dHit, dHit) < hitTolSq && abs(dot(dHit, geoN)) < planeTol) {
                        prevValid = true;
                        bool inTopK = (prevR.lightIndex == bestId[0] || prevR.lightIndex == bestId[1] || prevR.lightIndex == bestId[2] || prevR.lightIndex == bestId[3] || prevR.lightIndex == nearId[0] || prevR.lightIndex == nearId[1]);
                        if (!inTopK && prevR.lightIndex < g_EmissiveLightCount && prevR.weightSum > 0.0) {
                            float3 pContrib = EvalLocalEmitterContrib(g_EmissiveLights[prevR.lightIndex], directWorld, N, blScale);
                            float pHat = dot(pContrib, float3(0.2126, 0.7152, 0.0722));
                            bool pHatValid = (pHat > 1e-6) && !(prevR.targetPdf > 1e-6 && (pHat > prevR.targetPdf * 6.0 || prevR.targetPdf > pHat * 6.0));
                            if (pHatValid) {
                                uint  prevM    = min(uint(prevR.M), prevMCap);
                                float prevAvgW = min(prevR.weightSum, maxW);
                                float prevW    = pHat * prevAvgW * float(prevM);
                                combWSum += prevW;
                                combM    += prevM;
                                if (prevW > 0.0 && NextFloat(rng) * combWSum < prevW) {
                                    winSlot         = prevR.lightIndex;
                                    winTarget       = pHat;
                                    pickedFromReuse = true;
                                }
                            }
                        }
                    }
                }
            }

            // Motion disocclusion 2-sample boost (!prevValid only): validate 2nd initial candidate so newly revealed pixels lock on frame 1
            if (!prevValid && risSlotB != 0xFFFFFFFFu && risWSumB > 1e-6 && risTargetB > 1e-6 && risSlotB != risSlot) {
                float initVisB = 0.0;
                EmissiveLight cInitB = g_EmissiveLights[risSlotB];
                float3 toInitB = cInitB.position - directWorld;
                float  dInitB  = length(toInitB);
                if (dInitB > 0.05) {
                    float3 lInitB  = toInitB * rcp(dInitB);
                    float3 xiIB    = float3(NextFloat(rng), NextFloat(rng), NextFloat(rng));
                    float3 toSIB   = SampleJitteredEmitterTarget(cInitB, directWorld, geoN, xiIB) - directWorld;
                    float  sDistIB = length(toSIB);
                    float3 vInitB  = TraceEmitterVisPT(cInitB, directOrigin, (sDistIB > 1e-4) ? (toSIB / sDistIB) : lInitB, sDistIB, hasAtlas, false, entMask);
                    initVisB = max(vInitB.r, max(vInitB.g, vInitB.b));
                } else {
                    initVisB = 1.0;
                }
                float curWB = (initVisB > 0.01) ? (risWSumB * rcp(risTargetB)) : 0.0;
                if (curWB > 0.0) {
                    float wB = risTargetB * curWB;
                    combWSum += wB;
                    combM    += 1u;
                    if (NextFloat(rng) * combWSum < wB) {
                        winSlot         = risSlotB;
                        winTarget       = risTargetB;
                        pickedFromReuse = false;
                    }
                } else {
                    combM += 1u;
                }
            }

            float finalW = (winSlot != 0xFFFFFFFFu && winTarget > 1e-6 && combM > 0u) ? min(combWSum * rcp(winTarget * float(combM)), maxW) : 0.0;
            bool   hasTailB  = (risSlotB != 0xFFFFFFFFu && risTargetB > 1e-6) && (dlQual >= 2u || (dlQual == 1u && distToCam <= 28.0 && risWSumB > 0.02));
            float  tailScale = (finalW > 0.0 && hasTailB) ? 0.5 : 1.0;
            if (finalW > 0.0) {
                EmissiveLight l = g_EmissiveLights[winSlot];
                float3 toL = l.position - directWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float finalVis = 1.0;
                if (pickedFromReuse && winSlot != risSlot) {
                    float3 xiR  = float3(NextFloat(rng), NextFloat(rng), NextFloat(rng));
                    float3 toS  = SampleJitteredEmitterTarget(l, directWorld, geoN, xiR) - directWorld;
                    float sDist = length(toS);
                    float3 vReuse = TraceEmitterVisPT(l, directOrigin, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasAtlas, false, entMask);
                    finalVis = max(vReuse.r, max(vReuse.g, vReuse.b));
                } else if (pickedFromReuse) {
                    finalVis = initVis;
                }
                if (finalVis <= 0.01) {
                    finalW  = 0.0;
                    winSlot = 0xFFFFFFFFu;
                } else {
                    outRes.lightIndex = winSlot;
                    outRes.targetPdf  = winTarget;
                    outRes.weightSum  = finalW;
                    outRes.M          = float(min(combM, 14u));
                    outRes.hitPos     = directWorld;
                    outRes.rngState   = rng;

                    float3 tempContrib = EvalLocalEmitterContrib(l, directWorld, N, blScale);
                    float3 tempDiff    = min(tempContrib * (finalVis * finalW), float3(maxTailDiff, maxTailDiff, maxTailDiff)) * tailScale;
                    irrad += tempDiff;
                    if (roughness < 0.62) {
                        float3 H = normalize(V + L); float ndh = saturate(dot(N, H));
                        bool isMatte = (roughness >= 0.46); float specR = roughness;
                        float a = max(specR * specR, 0.018); float a2 = a * a; float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                        float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                        float3 F = F_Schlick(saturate(dot(V, H)), isMatte ? float3(0.045, 0.045, 0.045) : F0);
                        float albL = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                        float matteGain = isMatte ? (0.38 * smoothstep(0.05, 0.32, albL) * (1.0 - smoothstep(0.66, 0.82, roughness))) : 0.36;
                        specRad += min(F * (D * matteGain), float3(2.8, 2.8, 2.8)) * tempDiff;
                    }
                }
            }
            if (hasTailB) {
                EmissiveLight lB = g_EmissiveLights[risSlotB];
                float3 toLB = lB.position - directWorld; float distB = length(toLB); float3 LB = toLB * rcp(max(distB, 1e-5));
                float3 xiB   = float3(NextFloat(rng), NextFloat(rng), NextFloat(rng));
                float3 toSB  = SampleJitteredEmitterTarget(lB, directWorld, geoN, xiB) - directWorld;
                float sDistB = length(toSB);
                float3 vB = TraceEmitterVisPT(lB, directOrigin, (sDistB > 1e-4) ? (toSB / sDistB) : LB, sDistB, hasAtlas, false, entMask);
                float visB = max(vB.r, max(vB.g, vB.b));
                if (visB > 0.01) {
                    float  tailWB    = min(risWSumB * rcp(risTargetB), maxW);
                    float3 contribB  = EvalLocalEmitterContrib(lB, directWorld, N, blScale);
                    float3 tempDiffB = min(contribB * (visB * tailWB), float3(maxTailDiff, maxTailDiff, maxTailDiff)) * ((finalW > 0.0) ? 0.5 : 1.0);
                    irrad += tempDiffB;
                    if (roughness < 0.62) {
                        float3 H = normalize(V + LB); float ndh = saturate(dot(N, H));
                        bool isMatte = (roughness >= 0.46); float specR = roughness;
                        float a = max(specR * specR, 0.018); float a2 = a * a; float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                        float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                        float3 F = F_Schlick(saturate(dot(V, H)), isMatte ? float3(0.045, 0.045, 0.045) : F0);
                        float albL = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                        float matteGain = isMatte ? (0.38 * smoothstep(0.05, 0.32, albL) * (1.0 - smoothstep(0.66, 0.82, roughness))) : 0.36;
                        specRad += min(F * (D * matteGain), float3(2.8, 2.8, 2.8)) * tempDiffB;
                    }
                    if (outRes.lightIndex == 0xFFFFFFFFu) {
                        outRes.lightIndex = risSlotB; outRes.targetPdf = risTargetB; outRes.weightSum = tailWB;
                        outRes.M = 1.0; outRes.hitPos = directWorld; outRes.rngState = rng;
                    }
                }
            }
            }
            float puddleW = 0.0;
            // A3: Strict outdoor rain gate:
            //   1. g_BiomeSkyZenithTint.w > 0.02 (already zeroed in Desert/Badlands/Savanna/Frozen/Nether/End)
            //   2. Strict native skylight==15 (rawSkyLight >= 0.96, >=245/255 encoded in c3.a) — blocks doorway bleed!
            //   3. Single upward DXR roof ray ONLY when rain > 0.02 && hasFullSkyLight && geoN.y > 0.85 (0 indoor ray cost)
            bool hasFullSkyLight = (c3.a > 0.04 && c3.a < 0.14) || (c3.a > 0.29 && c3.a < 0.38);
            if (g_BiomeSkyZenithTint.w > 0.02 && !isFoliage && hasFullSkyLight) {
                float rainWet = saturate(g_BiomeSkyZenithTint.w * g_WaterTuningB.z);
                if (geoN.y > 0.85) {
                    float roofVis = TraceOpaqueShadowVisibility(
                        relPos + float3(0.0, 0.08, 0.0),
                        float3(0.0, 1.0, 0.0),
                        0.05,
                        160.0,
                        RAY_MASK_OPAQUE | RAY_MASK_CUTOUT
                    );
                    if (roofVis > 0.5) {
                        rainExposed = true;
                        float2 pwSnap      = floor(directWorld.xz * 16.0) * (1.0 / 16.0);
                        float2 pGrid       = (g_ArtStyleD.y > 0.005) ? (floor(directWorld.xz * 4.0) * 0.25) : pwSnap;
                        float  pNoise      = CloudValueNoise(pGrid * 0.24) * 0.65 + CloudValueNoise(pGrid * 0.62 + float2(11.3, -7.1)) * 0.35;
                        float  pCov        = saturate(g_WeatherOpticsA.x);
                        float  pThr        = 1.0 - pCov * 0.82;
                        float  upMask      = step(0.85, geoN.y);
                        float  inPuddleGeo = step(pThr, pNoise);
                        float  softP       = smoothstep(pThr - 0.08, pThr + 0.08, pNoise) * rainWet * upMask;
                        float  hardP       = inPuddleGeo * rainWet * upMask;
                        puddleW            = (g_ArtStyleD.y > 0.005) ? lerp(softP, hardP, saturate(g_ArtStyleD.y)) : softP;
                        float  dampRing    = (g_ArtStyleD.y > 0.005)
                            ? (step(pThr - 0.11, pNoise) * (1.0 - inPuddleGeo) * rainWet * upMask * saturate(g_ArtStyleD.y))
                            : 0.0;
                        roughness     = lerp(roughness, min(roughness, 0.22), rainWet * 0.65);
                        roughness     = lerp(roughness, 0.03, puddleW);
                        outRough      = roughness;
                        albedo       *= (1.0 - (0.10 * rainWet + 0.10 * puddleW + 0.18 * dampRing));
                        if (puddleW > 0.05 && g_WeatherOpticsA.y > 0.01 && distToCam < 36.0) {
                            float  rt    = float(g_FrameIndex & 0xFFFFu) * (0.045 * max(g_WeatherOpticsA.z, 0.05));
                            float2 rc    = floor(pwSnap * 0.5);
                            float  rh    = CloudHash2(rc);
                            float  phRaw = frac(rt + rh);
                            float  ph    = (g_ArtStyleD.y > 0.005) ? lerp(phRaw, floor(phRaw * 5.0) * 0.20, saturate(g_ArtStyleD.y)) : phRaw;
                            float2 dp    = (pwSnap * 0.5 - (rc + float2(0.25 + 0.5 * rh, 0.25 + 0.5 * frac(rh * 7.3))));
                            float  rdEuc = length(dp);
                            float  rdOct = max(max(abs(dp.x), abs(dp.y)), (abs(dp.x) + abs(dp.y)) * 0.72);
                            float  rd    = (g_ArtStyleD.y > 0.005) ? lerp(rdEuc, rdOct, saturate(g_ArtStyleD.y)) : rdEuc;
                            float  rDiff = (rd - ph * 0.48) * 26.0;
                            float  ringS = exp(-(rDiff * rDiff));
                            float  ringQ = step(abs(rd - (0.06 + ph * 0.40)), 0.046);
                            float  ring  = lerp(ringS, ringQ, saturate(g_ArtStyleD.y)) * (1.0 - ph * 0.82) * g_WeatherOpticsA.y * puddleW;
                            float2 rDir  = (rdEuc > 1e-4) ? (dp * rcp(rdEuc)) : float2(0.0, 0.0);
                            N = normalize(N + float3(rDir.x, 0.0, rDir.y) * (ring * 0.34));
                            if (g_ArtStyleD.y > 0.005) {
                                specRad += max(g_SkyHorizon.rgb, float3(0.05, 0.07, 0.10)) * (ring * 0.14 * saturate(g_ArtStyleD.y));
                            }
                        }
                    }
                } else if (abs(geoN.y) < 0.45 && g_ArtStyleD.x > 0.005 && distToCam < 36.0 && frac(directWorld.y) < 0.095) {
                    // 1.2 W3d: True exterior overhang test + upward roof check + wet-lip drip sheen
                    float wallRoofVis = TraceOpaqueShadowVisibility(relPos + geoN * 0.15 + float3(0.0, 0.08, 0.0), float3(0.0, 1.0, 0.0), 0.05, 160.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT);
                    float airInFront = (wallRoofVis > 0.5) ? TraceOpaqueShadowVisibility(directOrigin, float3(0.0, -1.0, 0.0), 0.01, 0.24, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT) : 0.0;
                    if (airInFront > 0.5) {
                        float airUnderWall = TraceOpaqueShadowVisibility(directOrigin + float3(0.0, -0.20, 0.0), -geoN, 0.01, 0.28, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT);
                        if (airUnderWall > 0.5) {
                            float  wCoord   = (abs(geoN.x) > 0.5) ? directWorld.z : directWorld.x;
                            int    colT     = int(floor(wCoord * 16.0));
                            float  cHash    = CloudHash2(float2(float(colT), floor(directWorld.y)));
                            float  tRun     = float(g_FrameIndex & 0xFFFFu) * 0.080 * (0.7 + 0.5 * cHash);
                            float  dripEdge = smoothstep(0.18, 0.72, sin(tRun * 0.90 + cHash * 6.2831853)) * step(0.32, cHash);
                            float  sheenW   = saturate(dripEdge * rainWet * g_ArtStyleD.x);
                            roughness       = lerp(roughness, min(roughness, 0.14), sheenW * 0.70);
                            outRough        = roughness;
                            albedo         *= (1.0 - 0.10 * sheenW);
                            specRad        += max(g_SkyHorizon.rgb, float3(0.06, 0.08, 0.12)) * (sheenW * 0.24);
                        }
                    }
                }
            }
            if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4 && skyExposed && roughness < 0.62) {
                float3 snapRel  = directWorld - g_CameraPos.xyz;
                float3 V_spec   = (dot(snapRel, snapRel) > 1e-6) ? normalize(-snapRel) : V;
                float3 sL = normalize(g_SunDir.xyz);
                float ndlS = saturate(dot(N, sL));
                if (ndlS > 0.001) {
                    float3 H = normalize(V_spec + sL);
                    float ndh = saturate(dot(N, H));
                    bool isMatte = (roughness >= 0.46);
                    float specR = roughness;
                    float a = max(specR * specR, 0.018);
                    float a2 = a * a;
                    float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                    float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                    float3 effF0 = isMatte ? float3(0.045, 0.045, 0.045) : F0;
                    if (g_WaterOpticsA.w > 0.01 && (roughness < 0.38 || puddleW > 0.1)) {
                        float ndvI = saturate(dot(N, V_spec));
                        float qNdv = (g_ArtStyleD.w > 0.005) ? lerp(ndvI, floor(ndvI * 5.0) * 0.20, saturate(g_ArtStyleD.w)) : ndvI;
                        float3 iridC = 0.5 + 0.5 * cos(6.2831853 * (qNdv * 1.65 + float3(0.0, 0.33, 0.67)));
                        if (g_ArtStyleD.w > 0.005) iridC = lerp(iridC, iridC * 0.62 + float3(0.38, 0.38, 0.38), saturate(g_ArtStyleD.w * 0.65));
                        effF0 = lerp(effF0, max(effF0, iridC * 0.24), saturate(g_WaterOpticsA.w * (0.28 + 0.35 * puddleW)));
                    }
                    float3 F = F_Schlick(saturate(dot(V_spec, H)), effF0);
                    float albL = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                    float roughFade = 1.0 - smoothstep(0.66, 0.82, roughness);
                    float matteGain = isMatte ? (0.32 * smoothstep(0.05, 0.32, albL) * roughFade) : 0.32;
                    float cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
                    float3 specTint = (g_ArtColorB.y > 0.005)
                        ? lerp(float3(1.0, 1.0, 1.0), float3(1.16, 1.04, 0.82), saturate(g_ArtColorB.y * 0.55) * saturate(g_SunRadiance.w * 3.0 + 0.25))
                        : float3(1.0, 1.0, 1.0);
                    float rtSv = (IsWorldTexelRTMode() && !isDynEntity && !isFoliage) ? TraceOpaqueShadowVisibility(directOrigin, sL, 0.01, 256.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY) : 1.0;
                    if (IsWorldTexelRTMode() && !isDynEntity && !isFoliage) sunVis = rtSv.xxx;
                    specRad += min(F * (D * matteGain * ndlS), float3(2.6, 2.6, 2.6)) * g_SunRadiance.rgb * specTint * (cScale * rtSv);
                }
            }
            if (isEndFlash && skyExposed && roughness < 0.68) {
                // v1.3 W3: Direct End Flash GGX specular sheen on obsidian pillars, purpur and End Stone
                float3 fL = normalize(g_EndFlashDirAndIntensity.xyz);
                float  ndlF = saturate(dot(N, fL));
                if (ndlF > 0.001) {
                    float3 Hf = normalize(V + fL);
                    float  ndhF = saturate(dot(N, Hf));
                    float  aF = max(roughness * roughness, 0.022);
                    float  a2F = aF * aF;
                    float  dnF = ndhF * ndhF * (a2F - 1.0) + 1.0;
                    float  DF = a2F * rcp(3.14159265 * dnF * dnF + 1e-5);
                    float3 FF = F_Schlick(saturate(dot(V, Hf)), max(F0, float3(0.05, 0.05, 0.05)));
                    float  visF = (IsWorldTexelRTMode() && !isDynEntity && !isFoliage) ? TraceOpaqueShadowVisibility(directOrigin, fL, 0.01, 256.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY) : max(sunVis.r, max(sunVis.g, sunVis.b));
                    specRad += min(FF * (DF * 0.34 * ndlF), float3(2.4, 2.4, 2.4)) * (g_EndFlashColorAndPhase.rgb * (g_EndFlashDirAndIntensity.w * 1.45 * visF));
                }
            }
            // (1.2 Wave 2c: Grazing Rim Highlights removed)
            // Sunlit + 1.2 W3 Moonlit 16x16 Snow & Sand Crystal Micro-Sparkle (0 extra rays)
            bool isNightTwk = (g_ArtStyleD.w > 0.005 && g_SunRadiance.w < -0.04);
            if (g_WeatherOpticsA.w > 0.01 && skyExposed && !isFoliage && !isDynEntity && roughness > 0.45 && distToCam < 28.0 && (g_SunRadiance.w > 0.04 || isNightTwk)) {
                float aLumSp = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                float aMaxSp = max(albedo.r, max(albedo.g, albedo.b));
                float aMinSp = min(albedo.r, min(albedo.g, albedo.b));
                float aSatSp = (aMaxSp - aMinSp) / max(aMaxSp, 1e-4);
                bool  isSnowOrSand = (aLumSp > 0.58 && aSatSp < 0.16) || (aLumSp > 0.42 && albedo.r > albedo.b * 1.15 && albedo.g > albedo.b * 1.05 && aSatSp < 0.48);
                float spVisOk = (IsWorldTexelRTMode() && !isDynEntity && !isFoliage && isSnowOrSand) ? TraceOpaqueShadowVisibility(directOrigin, normalize(g_SunDir.xyz), 0.01, 200.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY) : max(sunVis.r, max(sunVis.g, sunVis.b));
                if (isSnowOrSand && spVisOk > 0.12) {
                    int3   tx3 = int3(floor(directWorld * 16.0));
                    uint   sh  = uint(tx3.x * 73856093) ^ uint(tx3.y * 19349663) ^ uint(tx3.z * 83492791);
                    sh = (sh ^ (sh >> 13u)) * 1274126177u; sh ^= (sh >> 16u);
                    float  spawn = float(sh & 0xFFu) * (1.0 / 255.0);
                    if (spawn < saturate(0.18 * g_PbrOpticsA.w)) {
                        float2 tilt = (float2(float((sh >> 8u) & 255u), float((sh >> 16u) & 255u)) * (1.0 / 255.0) - 0.5) * 0.52;
                        float3 tA = normalize(cross((abs(geoN.y) < 0.9) ? float3(0, 1, 0) : float3(1, 0, 0), geoN));
                        float3 tB = cross(geoN, tA);
                        float3 fN = normalize(geoN + tA * tilt.x + tB * tilt.y);
                        float3 H  = normalize(V + normalize(g_SunDir.xyz));
                        float  sp = pow(saturate(dot(fN, H)), isNightTwk ? 110.0 : 192.0) * (1.0 - smoothstep(14.0, 28.0, distToCam));
                        float3 spCol = isNightTwk ? (float3(0.72, 0.88, 1.25) * (0.45 * g_ArtStyleD.w)) : g_SunRadiance.rgb;
                        specRad += spCol * (sp * 3.2 * g_WeatherOpticsA.w);
                    }
                }
            }
        }
        radiance = albedo * irrad + specRad + emissive;
        g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), rainExposed ? 2.0 : (skyExposed ? 1.0 : 0.0));
        g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = 0.0;
        float matteSpecW = 1.0 - smoothstep(0.42, 0.74, outRough);
        g_OutSpecAlbedo[px] = float4(EnvBRDFApproxDLSS(F0, outRough, saturate(dot(N, V))) * matteSpecW, 1.0);
        g_CurrReservoirs[pxIdx] = outRes;
    }
}
