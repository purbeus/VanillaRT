// VanillaRT Stage B4b: 1-Bounce Diffuse GI + Glossy GGX Reflections + Fog/Volumetric Combine (cs_6_5)
#include "composite_shared.hlsli"
#include "brdf.hlsli"

groupshared float4 gs_Gi[8][8];

[numthreads(8, 8, 1)]
void CSIndirectAndSpec(uint3 dtid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID) {
    uint2 px       = dtid.xy;
    bool  inBounds = (px.x < g_RenderSize.x && px.y < g_RenderSize.y);

    float4 c1       = 0.0;
    float  depth    = 0.0;
    uint   matFlags = 0u;
    bool   active   = false;
    if (inBounds) {
        c1       = g_Colortex1.Load(int3(px, 0));
        depth    = g_DepthTex0.Load(int3(px, 0));
        matFlags = uint(round(c1.a * 255.0));
        active   = !IsSkyPixel(matFlags, depth) &&
                   ((matFlags & (MAT_FLAG_WATER_TRANSMISSIVE | MAT_FLAG_FIRST_PERSON_HAND)) == 0u);
    }

    gs_Gi[gtid.y][gtid.x] = float4(0.0, 0.0, 0.0, -1.0);

    float4 c2 = 0.0, c3 = 0.0, c0 = 0.0;
    float3 directCol = 0.0, albedo = 0.0, F0 = 0.0, N = float3(0.0, 1.0, 0.0), geoN = float3(0.0, 1.0, 0.0);
    float3 relPos = 0.0, worldPos = 0.0, V = float3(0.0, 1.0, 0.0);
    float3 rayOrigin = 0.0, directWorld = 0.0, directOrigin = 0.0;
    float  roughness = 1.0, distToCam = 0.0, farGiW = 0.0;
    bool   skyExposed = false, isFoliage = false, hasAtlas = false;
    uint   rng = 0u, entMask = RAY_MASK_ENTITY;
    float3 stochIrr = 0.0, blScale = 0.0;

    const uint leadSubX = g_FrameIndex & 1u;
    const uint leadSubY = (g_FrameIndex >> 1u) & 1u;
    const bool isQuadLeader = ((gtid.x & 1u) == leadSubX) && ((gtid.y & 1u) == leadSubY);

    if (active) {
        c2 = g_Colortex2.Load(int3(px, 0));
        c3 = g_Colortex3.Load(int3(px, 0));
        c0 = g_OutColor0[px];

        directCol  = c0.rgb;
        skyExposed = (c0.a > 0.5);

        albedo    = max(c1.rgb, 0.02);
        F0        = max(c2.rgb, 0.04);
        roughness = clamp(c2.a, 0.02, 1.0);
        N         = (dot(c3.rgb, c3.rgb) > 1e-6) ? normalize(c3.rgb) : float3(0.0, 1.0, 0.0);
        relPos    = ReconstructRelPosTexel(px, depth);
        worldPos  = g_CameraPos.xyz + relPos;
        V         = normalize(-relPos);
        distToCam = length(relPos);

        isFoliage = (matFlags & MAT_FLAG_FOLIAGE_CUTOUT) != 0u;
        if (dot(N, V) < 0.0) N = -N;
        float3 absN = abs(N);
        geoN = N;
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

        float  bias       = max(0.018, distToCam * 0.0011 + distToCam * distToCam * 0.000024);
        float3 camPull    = V * max(0.008, distToCam * 0.0004);
        rayOrigin         = relPos + geoN * bias + camPull;
        directWorld       = worldPos + geoN * 0.014;
        directOrigin      = rayOrigin;
        if (!isFoliage && c3.a <= 0.5 && distToCam <= 72.0) {
            float3 snapW     = SnapToTexelCenter(worldPos, DominantFaceIndex(geoN), 0u);
            float3 snapDelta = snapW - worldPos;
            snapDelta -= geoN * dot(snapDelta, geoN);
            float snapLenSq = dot(snapDelta, snapDelta);
            if (snapLenSq > 0.001024) snapDelta *= (0.032 * rsqrt(snapLenSq));
            float3 tanSnapW = worldPos + snapDelta;
            directWorld  = tanSnapW + geoN * 0.014;
            directOrigin = (tanSnapW - g_CameraPos.xyz) + geoN * bias + camPull;
        }

        rng              = InitRng(px, g_FrameIndex ^ 0xA511E9B3u);
        hasAtlas         = HasRealBlockAtlas();
        bool isDynEntity = (c3.a > 0.60 && c3.a < 0.88);
        entMask          = isDynEntity ? 0u : RAY_MASK_ENTITY;
        blScale          = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);

        // 1. 1-Bounce Diffuse GI: full-res <= 22m, 2x2 shared > 22m (zero double-counting)
        farGiW = smoothstep(104.0, 144.0, distToCam);
        bool traceOwnGi = (farGiW < 0.99) && (distToCam <= 22.0 || isQuadLeader);
        if (traceOwnGi) {
            float3 bDir = SampleCosineHemisphere(NextFloat2(rng), N);
            if (dot(bDir, geoN) < 0.04) bDir = SampleCosineHemisphere(NextFloat2(rng), geoN);
            HitInfo giHit;
            float giMaxT = (distToCam <= 22.0) ? 32.0 : 28.0;
            if (TraceClosestHitOpaque(rayOrigin, bDir, 0.002, giMaxT, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask, hasAtlas, giHit)) {
                float3 hWorld = g_CameraPos.xyz + giHit.worldPos;
                float3 jWorld = hWorld + TangentJitter(giHit.worldNormal, rng, 0.035);
                uint hSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(jWorld, giHit.worldNormal, 2u), g_TableMask, 12u);
                uint hAge  = (hSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[hSlot].age16_lastFrame16) : 0u;
                float3 hIrr;
                if (hAge >= 6u) {
                    hIrr = UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5);
                } else {
                    float3 coldIrr = EstimateColdHitIrradiance(hWorld, giHit.worldNormal, blScale, hasAtlas);
                    hIrr = (hAge > 0u) ? lerp(coldIrr, UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5), float(hAge) * (1.0 / 6.0)) : coldIrr;
                }
                if (IsFoliageMaterial(giHit.instanceFlags)) {
                    float3 backIrr = ProbeFoliageBackIrradianceCacheOnly(hWorld, giHit.worldNormal);
                    hIrr = max(hIrr, hIrr * 0.65 + backIrr * 0.55);
                }
                hIrr = min(hIrr, float3(5.5, 5.5, 5.5));
                float  bLuma     = dot(giHit.albedo, float3(0.2126, 0.7152, 0.0722));
                float3 bounceAlb = clamp(lerp(bLuma.xxx, giHit.albedo, 1.04), 0.02, 0.99);
                stochIrr += min((bounceAlb * hIrr + DecodeHitEmissive(giHit.instanceFlags) * 0.12) * clamp(g_MaterialParams.w, 0.0, 2.5), float3(3.6, 3.6, 3.6)) * (1.0 - farGiW);
            } else {
                skyExposed = true;
                stochIrr += min(EvaluateSkyNoCloudsEx(bDir, 0.0, g_SkyCloudParams.y), float3(4.5, 4.5, 4.5)) * (1.0 - farGiW);
            }
            if (distToCam > 22.0) {
                gs_Gi[gtid.y][gtid.x] = float4(stochIrr, distToCam);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();
    if (!active) return;

    if (farGiW < 0.99 && distToCam > 22.0 && !isQuadLeader) {
        uint2 leadLocal = uint2((gtid.x & ~1u) | leadSubX, (gtid.y & ~1u) | leadSubY);
        float4 nbGi = gs_Gi[leadLocal.y][leadLocal.x];
        if (nbGi.a > 0.0 && abs(distToCam - nbGi.a) * rcp(max(distToCam, 1.0)) < 0.15) {
            stochIrr = nbGi.rgb;
        } else {
            float hemiUp = saturate(N.y * 0.5 + 0.5);
            stochIrr = lerp(g_SkyHorizon.rgb * 0.25, g_SkyZenith.rgb * 0.45 + g_SkyHorizon.rgb * 0.25, hemiUp) * (1.0 - farGiW);
        }
    }

    if (farGiW > 0.01) {
        float  hemiUp = saturate(N.y * 0.5 + 0.5);
        float3 skyUp  = EvaluateSkyNoCloudsEx(normalize(float3(N.x * 0.35, max(N.y, 0.25), N.z * 0.35)), 0.0, g_SkyCloudParams.y);
        float3 skyHor = EvaluateSkyNoCloudsEx(normalize(float3(N.x, 0.05, N.z)), 0.0, g_SkyCloudParams.y);
        float3 farAmb = lerp(skyHor * 0.32, skyUp * 0.72 + skyHor * 0.28, hemiUp);
        stochIrr += farAmb * farGiW;
        if (N.y > -0.15) skyExposed = true;
    }

    uint  packedSlot = g_InTexelSlot.Load(int3(px, 0));
    uint  slot       = UnpackSlotIndex(packedSlot);
    uint  slotAge    = (slot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[slot].age16_lastFrame16) : 0u;
    float skyVis     = (slotAge > 0u) ? UnpackSkyVis(g_TexelCache[slot].age16_lastFrame16) : (skyExposed ? 1.0 : 0.0);
    if (farGiW > 0.01) skyVis = max(skyVis, farGiW * saturate(N.y * 0.5 + 0.65));

    if (slotAge >= 4u) {
        float cLum    = dot(UnpackRGB9E5(g_TexelCache[slot].historyRGB9E5), float3(0.2126, 0.7152, 0.0722));
        float sLum    = dot(stochIrr, float3(0.2126, 0.7152, 0.0722));
        float boilCap = max(cLum * 1.8 + 0.65, 2.0);
        if (sLum > boilCap) stochIrr *= (boilCap + (sLum - boilCap) * 0.20) * rcp(max(sLum, 1e-4));
    }
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_BAYER_BLEND) != 0u) {
        stochIrr = ApplyTexelLockedBayerLightingCrush(stochIrr, directWorld, geoN, 0u, px, distToCam);
    }

    // 2. Glossy GGX Reflection Ray (Perf: roughMax=0.34, maxDist=40m; Opaque-only for rough/mid-range)
    float  skySteps     = ((g_CacheFlags & TEXEL_CACHE_FLAG_STEPPED_SKY) != 0u) ? g_SkyCloudParams.x : 0.0;
    float  sunsetW      = g_SkyCloudParams.y;
    float  cloudSss     = g_SkyCloudParams.w;
    float3 snapRel      = directWorld - g_CameraPos.xyz;
    float3 V_spec       = (dot(snapRel, snapRel) > 1e-6) ? normalize(-snapRel) : V;
    uint   reflQ        = GetReflectionQuality();
    float  reflMaxDist  = (reflQ >= 2u) ? 72.0 : ((reflQ == 1u) ? 40.0 : 0.0);
    float  reflRoughMax = (reflQ >= 2u) ? 0.46 : 0.34;
    float  reflFadeW    = (reflQ >= 2u) ? 0.14 : 0.12;
    float  reflActive   = 0.0;
    float3 specReflRad  = 0.0;
    if (reflMaxDist > 0.0 && roughness < reflRoughMax && distToCam <= reflMaxDist) {
        float3 H     = (roughness <= 0.04) ? N : SampleGGXVNDF(V_spec, N, roughness, NextFloat2(rng));
        float3 L     = reflect(-V_spec, H);
        float  fadeR = saturate((reflRoughMax - roughness) * rcp(reflFadeW));
        reflActive   = fadeR;
        if (dot(N, L) > 0.001 && dot(geoN, L) > 0.01) {
            float3 F = F_Schlick(max(dot(V_spec, H), 0.0), max(F0, float3(0.06, 0.06, 0.06)));
            HitInfo hit;
            bool gotRefl = (roughness <= 0.15 && distToCam <= 24.0)
                ? TraceClosestHit(directOrigin, L, 0.01, reflMaxDist, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask, hasAtlas, hit)
                : TraceClosestHitOpaque(directOrigin, L, 0.01, reflMaxDist, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask, hasAtlas, hit);
            if (gotRefl) {
                float hSky;
                specReflRad += F * (hit.albedo * LookupCacheAtWorldHit(g_CameraPos.xyz + hit.worldPos, hit.worldNormal, length(hit.worldPos), hSky) + DecodeHitEmissive(hit.instanceFlags)) * fadeR;
                g_OutSpecHitDist[px] = hit.t;
            } else {
                specReflRad += F * EvaluateSkyEx(L, true, skySteps, sunsetW, cloudSss) * fadeR;
                g_OutSpecHitDist[px] = reflMaxDist;
            }
        }
    }

    // 3. 3-Neighbor Same-Cell Spatial ReSTIR DI Reuse (reads B4a g_CurrReservoirs read-only)
    float3 restirDiffRad = 0.0;
    float3 restirSpecRad = 0.0;
    if (g_EmissiveLightCount > 0u) {
        uint dlQual      = GetDirectLightQuality();
        int3 myCell      = int3(floor((directWorld - float3(g_LightGridOrigin)) * 0.125));
        uint myHeroCount = GetHeroCount(dlQual, distToCam);

        DIReservoir centerRes = g_CurrReservoirs[px.y * g_RenderSize.x + px.x];
        uint   winSlot        = centerRes.lightIndex;
        float  winTarget      = 0.0;
        float3 winContrib     = 0.0;
        float  wSum           = 0.0;
        float  mSum           = 0.0;
        if (winSlot != 0xFFFFFFFFu && winSlot < g_EmissiveLightCount && centerRes.M > 0.0 && centerRes.weightSum > 0.0 && centerRes.targetPdf > 1e-6) {
            winContrib    = EvalLocalEmitterContrib(g_EmissiveLights[winSlot], directWorld, N, blScale);
            winTarget     = dot(winContrib, float3(0.2126, 0.7152, 0.0722));
            float centerW = min(centerRes.weightSum * rcp(max(centerRes.M * centerRes.targetPdf, 1e-6)), 10.0);
            wSum = winTarget * centerW * centerRes.M;
            mSum = centerRes.M;
        }

        bool pickedFromNeighbor = false;
        uint kSpatialNeighbors  = (dlQual >= 1u) ? 3u : 2u;
        float baseAng = NextFloat(rng) * 6.2831853;
        [loop] for (uint sn = 0u; sn < kSpatialNeighbors; ++sn) {
            float ang = baseAng + float(sn) * (6.2831853 / float(kSpatialNeighbors));
            float rad = 2.0 + 8.0 * sqrt(NextFloat(rng));
            int2 nbPx = clamp(int2(px) + int2(round(float2(cos(ang), sin(ang)) * rad)), int2(0, 0), int2(g_RenderSize) - 1);
            float  nbDepth = g_DepthTex0.Load(int3(nbPx, 0));
            float4 nbC1    = g_Colortex1.Load(int3(nbPx, 0));
            uint   nbFlags = uint(round(nbC1.a * 255.0));
            if (IsSkyPixel(nbFlags, nbDepth) || ((nbFlags & (MAT_FLAG_WATER_TRANSMISSIVE | MAT_FLAG_FIRST_PERSON_HAND)) != 0u)) continue;

            float3 nbRel  = ReconstructRelPosTexel(uint2(nbPx), nbDepth);
            float  nbDist = length(nbRel);
            if (abs(nbDist - distToCam) * rcp(max(distToCam, 1.0)) > 0.08) continue;

            float4 nbC3 = g_Colortex3.Load(int3(nbPx, 0));
            float3 nbN  = (dot(nbC3.rgb, nbC3.rgb) > 1e-6) ? normalize(nbC3.rgb) : float3(0.0, 1.0, 0.0);
            if (dot(nbN, N) < 0.90) continue;

            float3 nbWorld     = g_CameraPos.xyz + nbRel;
            int3   nbCell      = int3(floor((nbWorld - float3(g_LightGridOrigin)) * 0.125));
            uint   nbHeroCount = GetHeroCount(dlQual, nbDist);
            if (any(nbCell != myCell) || (nbHeroCount != myHeroCount)) continue;

            DIReservoir nbRes = g_CurrReservoirs[uint(nbPx.y) * g_RenderSize.x + uint(nbPx.x)];
            if (nbRes.lightIndex == 0xFFFFFFFFu || nbRes.lightIndex >= g_EmissiveLightCount || nbRes.M <= 0.0 || nbRes.weightSum <= 0.0 || nbRes.targetPdf <= 1e-6) continue;

            float3 nbContrib = EvalLocalEmitterContrib(g_EmissiveLights[nbRes.lightIndex], directWorld, N, blScale);
            float  nbTarget  = dot(nbContrib, float3(0.2126, 0.7152, 0.0722));
            if (nbTarget <= 1e-6) continue;

            float nbM = min(nbRes.M, 8.0);
            float nbW = min(nbRes.weightSum * rcp(max(nbRes.M * nbRes.targetPdf, 1e-6)), 10.0);
            float w   = nbTarget * nbW * nbM;
            wSum += w;
            mSum += nbM;
            if (w > 0.0 && NextFloat(rng) * wSum < w) {
                winSlot            = nbRes.lightIndex;
                winTarget          = nbTarget;
                winContrib         = nbContrib;
                pickedFromNeighbor = true;
            }
        }

        float finalW = (winTarget > 1e-6 && mSum > 0.0) ? min(wSum * rcp(winTarget * mSum), 16.0) : 0.0;
        if (finalW > 0.0 && winSlot != 0xFFFFFFFFu) {
            EmissiveLight l = g_EmissiveLights[winSlot];
            float3 toL  = l.position - directWorld;
            float  dist = length(toL);
            float3 L    = toL * rcp(max(dist, 1e-5));
            float  vis  = 1.0;
            if (pickedFromNeighbor && dist > 0.19) {
                float tMax = max(dist - (((l.blockTypeId & 0x80000000u) != 0u) ? 0.502 : 0.14), 0.02);
                vis = TraceOpaqueShadowVisibility(directOrigin, L, 0.01, tMax, RAY_MASK_OPAQUE | entMask);
            }
            if (vis > 0.01) {
                float tailFade = saturate(1.0 - max(distToCam - 220.0, 0.0) * 0.012);
                restirDiffRad = min(winContrib * (finalW * vis * tailFade), float3(12.0, 12.0, 12.0));
                if (roughness < 0.82) {
                    float3 H = normalize(V + L); float ndh = saturate(dot(N, H));
                    bool isMatte = (roughness >= 0.46); float specR = isMatte ? (roughness * 0.50) : roughness;
                    float a = max(specR * specR, 0.018); float a2 = a * a; float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                    float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                    float3 F = F_Schlick(saturate(dot(V, H)), isMatte ? float3(0.045, 0.045, 0.045) : F0);
                    float albL = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                    float matteGain = isMatte ? (0.38 * smoothstep(0.05, 0.32, albL) * (1.0 - smoothstep(0.66, 0.82, roughness))) : 0.36;
                    restirSpecRad = min(F * (D * matteGain), float3(2.8, 2.8, 2.8)) * restirDiffRad;
                }
            }
        }
    }

    float  f0Peak = max(F0.r, max(F0.g, F0.b));
    float  metalW = smoothstep(0.18, 0.30, f0Peak);
    float3 kD     = lerp(float3(1.0, 1.0, 1.0) - F0 * (0.45 * reflActive),
                         lerp(float3(1.0, 1.0, 1.0), float3(0.26, 0.26, 0.26), reflActive),
                         metalW);

    float3 radiance = directCol + albedo * ((stochIrr + restirDiffRad) * kD) + specReflRad + restirSpecRad;
    radiance = ApplyOutdoorFog(radiance, worldPos, distToCam, skyVis);
    float3 volCol = SampleVolumetricBilateral(px, distToCam);
    float  volL   = dot(volCol, float3(0.2126, 0.7152, 0.0722));
    radiance = radiance * rcp(1.0 + volL * 0.40) + volCol;

    g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), 1.0);
}
