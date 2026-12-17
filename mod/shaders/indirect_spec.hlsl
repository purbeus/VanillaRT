// VanillaRT Stage B4b: 1-Bounce Diffuse GI + Glossy GGX Reflections + Fog/Volumetric Combine (cs_6_5)
#include "composite_shared.hlsli"
#include "brdf.hlsli"

[numthreads(8, 8, 1)]
void CSIndirectAndSpec(uint3 dtid : SV_DispatchThreadID) {
    uint2 px       = dtid.xy;
    bool  inBounds = (px.x < g_RenderSize.x && px.y < g_RenderSize.y);
    if (WaveActiveAllTrue(!inBounds)) return;

    float4 c1       = inBounds ? g_Colortex1.Load(int3(px, 0)) : float4(0.0, 0.0, 0.0, 0.0);
    float  depth    = inBounds ? g_DepthTex0.Load(int3(px, 0)) : 1.0;
    uint   matFlags = uint(round(c1.a * 255.0));
    bool   active   = inBounds && !IsSkyPixel(matFlags, depth) &&
                      ((matFlags & (MAT_FLAG_WATER_TRANSMISSIVE | MAT_FLAG_FIRST_PERSON_HAND)) == 0u);
    if (WaveActiveAllTrue(!active)) return;

    float4 c2 = 0.0, c3 = 0.0, c0 = 0.0;
    float3 directCol = 0.0, albedo = 0.0, F0 = 0.0, N = float3(0.0, 1.0, 0.0), geoN = float3(0.0, 1.0, 0.0);
    float3 relPos = 0.0, worldPos = 0.0, V = float3(0.0, 1.0, 0.0);
    float3 rayOrigin = 0.0, directWorld = 0.0, directOrigin = 0.0;
    float  roughness = 1.0, distToCam = 0.0, farGiW = 1.0;
    float  myLinD = 0.0;
    float3 myN    = float3(0.0, 0.0, 0.0);
    bool   skyExposed = false, isFoliage = false, hasAtlas = false, fastMv = false;
    uint   rng = 0u, entMask = RAY_MASK_ENTITY;
    float3 stochIrr = 0.0, blScale = 0.0;
    bool   coldGi = false; // WO-020: firefly guard applies ONLY to cold-hit (uncached) fallback rays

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
        // w82: Pre-DLSS texel snapping is strictly opt-in via TEXEL_CACHE_FLAG_PRE_DLSS_SHADOW_SNAP (OFF by default)
        // so DLSS-RR receives smooth, unsnapped per-pixel 1-bounce GI and glossy reflection origins/directions.
        bool isStaticBlock = !isFoliage && (c3.a <= 0.5) && (max(absN.x, max(absN.y, absN.z)) > 0.78);
        bool useTexelSnap  = ((g_CacheFlags & TEXEL_CACHE_FLAG_PRE_DLSS_SHADOW_SNAP) != 0u);
        if (useTexelSnap && isStaticBlock && distToCam <= 72.0) {
            float3 snapW     = SnapToTexelCenter(worldPos, DominantFaceIndex(geoN), 0u);
            float3 snapDelta = snapW - worldPos;
            snapDelta -= geoN * dot(snapDelta, geoN);
            float snapLenSq = dot(snapDelta, snapDelta);
            if (snapLenSq > 0.001024) snapDelta *= (0.032 * rsqrt(snapLenSq));
            float3 tanSnapW   = worldPos + snapDelta;
            float3 candOrigin = (tanSnapW - g_CameraPos.xyz) + geoN * bias + camPull;
            float3 snapVec    = candOrigin - rayOrigin;
            float  snapLen    = length(snapVec);
            float3 halfFrac   = frac(worldPos * 2.0);
            float3 edgeDist3  = min(halfFrac, 1.0 - halfFrac) * 0.5 + abs(geoN);
            float  edgeMin    = min(edgeDist3.x, min(edgeDist3.y, edgeDist3.z));
            bool snapBlocked  = (edgeMin < 0.068 && snapLen > 0.002) &&
                (TraceOpaqueShadowVisibility(rayOrigin, snapVec * rcp(snapLen), 0.001, snapLen + 0.004, RAY_MASK_OPAQUE) < 0.5);
            if (!snapBlocked) {
                directWorld  = tanSnapW + geoN * 0.014;
                directOrigin = candOrigin;
            }
        }

        rng              = InitRng(px, g_FrameIndex ^ 0xA511E9B3u);
        hasAtlas         = HasRealBlockAtlas();
        bool isDynEntity = (c3.a > 0.60 && c3.a < 0.88);
        entMask          = isDynEntity ? 0u : RAY_MASK_ENTITY;
        blScale          = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
        myLinD           = distToCam;
        myN              = N;
        farGiW           = smoothstep(104.0, 144.0, distToCam);
        float2 myMv      = g_Colortex4.Load(int3(px, 0));
        fastMv           = (dot(myMv, myMv) > (0.0045 * 0.0045));
    }

    // 1. Uniform in-wave quad-shared 1-Bounce Diffuse GI (w75/w79):
    // Skipped checkerboard lanes reuse matching depth+normal quad neighbors; edges/creases & fast-moving pixels trace full-res.
    bool doHalfGiRate  = ((g_CacheFlags & TEXEL_CACHE_FLAG_HALF_RATE_GI) != 0u) && (g_SrMode != 0u);
    bool isPrimaryHalf = (((px.x ^ px.y) & 1u) == (g_FrameIndex & 1u));
    bool needGi        = active && (farGiW < 0.99);

    uint   myQMeta = (needGi ? 1u : 0u) | (isPrimaryHalf ? 2u : 0u);
    uint   xQMeta  = QuadReadAcrossX(myQMeta);
    float  xLinD   = QuadReadAcrossX(myLinD);
    float3 xN      = QuadReadAcrossX(myN);
    uint   yQMeta  = QuadReadAcrossY(myQMeta);
    float  yLinD   = QuadReadAcrossY(myLinD);
    float3 yN      = QuadReadAcrossY(myN);

    float  linTol    = max(myLinD * 0.04, 0.08);
    bool   xMatch    = needGi && ((xQMeta & 3u) == 3u) && (abs(xLinD - myLinD) <= linTol) && (dot(xN, myN) > 0.92);
    bool   yMatch    = needGi && ((yQMeta & 3u) == 3u) && (abs(yLinD - myLinD) <= linTol) && (dot(yN, myN) > 0.92);
    bool   doTraceGi = needGi && (!doHalfGiRate || isPrimaryHalf || fastMv || (!xMatch && !yMatch));

    if (doTraceGi) {
        float3 bDir = SampleCosineHemisphere(NextFloat2(rng), N);
        if (dot(bDir, geoN) < 0.04) bDir = SampleCosineHemisphere(NextFloat2(rng), geoN);
        HitInfo giHit;
        float giTMax = isFoliage ? 9.0 :
                       ((distToCam <= 24.0) ? 26.0 :
                       ((distToCam <= 56.0) ? 14.0 : 9.0));
        if (TraceClosestHitOpaque(directOrigin, bDir, 0.002, giTMax, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask, hasAtlas, giHit)) {
            float3 hWorld = g_CameraPos.xyz + giHit.worldPos;
            float3 jWorld = hWorld + TangentJitter(giHit.worldNormal, rng, 0.035);
            uint hSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(jWorld, giHit.worldNormal, 2u), g_TableMask, 12u);
            uint hAge  = (hSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[hSlot].age16_lastFrame16) : 0u;
            float3 hIrr;
            if (hAge >= 6u) {
                hIrr = UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5); // converged SHaRC: physical, NEVER clamped here
            } else {
                float3 coldIrr = ClampHueSafeGI(EstimateColdHitIrradiance(hWorld, giHit.worldNormal, blScale, hasAtlas), 12.0);
                hIrr = (hAge > 0u) ? lerp(coldIrr, UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5), float(hAge) * (1.0 / 6.0)) : coldIrr;
                if (hAge == 0u) coldGi = true;
            }
            if (IsFoliageMaterial(giHit.instanceFlags)) {
                float3 backIrr = ProbeFoliageBackIrradianceCacheOnly(hWorld, giHit.worldNormal);
                hIrr = max(hIrr, hIrr * 0.65 + backIrr * 0.55);
            }
            float  bLuma     = dot(giHit.albedo, float3(0.2126, 0.7152, 0.0722));
            float  giChroma  = clamp(g_ArtColorA.x, 1.0, 2.2);
            float3 bounceAlb = clamp(lerp(bLuma.xxx, giHit.albedo, giChroma), 0.02, 0.99);
            float3 rawBounce = (bounceAlb * hIrr + DecodeHitEmissive(giHit.instanceFlags) * 0.12) * (1.25 * clamp(g_MaterialParams.w, 0.0, 2.5));
            if (giChroma > 1.05) {
                float rbL = dot(rawBounce, float3(0.2126, 0.7152, 0.0722));
                rawBounce = max(lerp(rbL.xxx, rawBounce, 1.0 + (giChroma - 1.0) * 0.45), 0.0);
            }
            stochIrr += ClampHueSafeGI(rawBounce, 24.0) * (1.0 - farGiW);
        } else {
            skyExposed = true;
            stochIrr += min(EvaluateSkyNoCloudsEx(bDir, 0.0, g_SkyCloudParams.y), float3(8.0, 8.0, 8.0)) * (1.0 - farGiW);
        }
        // w79: Soft-knee secondary-bounce firefly compression BEFORE quad-sharing so hot spikes in shadowed regions never pop/boil.
        float giLuma = dot(stochIrr, float3(0.2126, 0.7152, 0.0722));
        if (giLuma > 1.6) {
            float compressedL = 1.6 + (giLuma - 1.6) * rcp(1.0 + (giLuma - 1.6) * 0.50);
            stochIrr *= (compressedL * rcp(max(giLuma, 1e-4)));
        }
    }

    float3 xIrr  = QuadReadAcrossX(stochIrr);
    float3 yIrr  = QuadReadAcrossY(stochIrr);
    uint   mySky = skyExposed ? 1u : 0u;
    uint   xSky  = QuadReadAcrossX(mySky);
    uint   ySky  = QuadReadAcrossY(mySky);
    if (needGi && !doTraceGi) {
        float3 shareAcc = 0.0;
        float  shareW   = 0.0;
        bool   anySky   = false;
        if (xMatch) { shareAcc += xIrr; shareW += 1.0; anySky = anySky || (xSky != 0u); }
        if (yMatch) { shareAcc += yIrr; shareW += 1.0; anySky = anySky || (ySky != 0u); }
        stochIrr = (shareW > 0.0) ? (shareAcc * rcp(shareW)) : float3(0.0, 0.0, 0.0);
        if (anySky) skyExposed = true;
    }

    if (!active) return;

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

    if (coldGi && slotAge >= 4u) {
        float cLum    = dot(UnpackRGB9E5(g_TexelCache[slot].historyRGB9E5), float3(0.2126, 0.7152, 0.0722));
        float sLum    = dot(stochIrr, float3(0.2126, 0.7152, 0.0722));
        float boilCap = max(cLum * 1.8 + 0.65, 2.0);
        if (sLum > boilCap) stochIrr *= (boilCap + (sLum - boilCap) * 0.20) * rcp(max(sLum, 1e-4));
    }
    // WO-020: Bayer crush REMOVED from B4b. Never inject Bayer stipple in front of DLSS-RR; it runs post-DLSS in Stage D (final_post.hlsl).
    uint dimId = uint(round(g_BiomeSkyHorizonTint.w));
    float3 biomeAmb = g_BiomeAmbientParams.rgb * g_BiomeAmbientParams.w;
    if (dimId == 1u) {
        float3 netherBaseFill = float3(0.42, 0.34, 0.32); // preserves red netherrack & soul soil alike
        float3 netherAmbient  = lerp(netherBaseFill, g_BiomeFogParams.rgb, 0.45) * (0.085 * g_WaterTuningB.w) * biomeAmb;
        stochIrr += netherAmbient;
    } else if (dimId == 2u) {
        stochIrr += g_BiomeFogParams.rgb * (0.035 * g_WaterTuningB.w) * biomeAmb;
    } else {
        // Subtle per-biome cave/overhang ambient floor modulation (1.0 = neutral)
        stochIrr += float3(0.004, 0.005, 0.006) * g_WaterTuningB.w * biomeAmb;
    }
    // 1.2 Complementary Shadow Tinting (indirect ambient steers toward complement of live sun chroma)
    if (dimId == 0u && g_ArtColorA.y > 0.005 && skyVis > 0.04) {
        float  sPeak   = max(g_SunRadiance.r, max(g_SunRadiance.g, g_SunRadiance.b));
        float3 sNorm   = (sPeak > 1e-4) ? (g_SunRadiance.rgb * rcp(sPeak)) : float3(1.0, 0.95, 0.85);
        float3 compT   = clamp(float3(1.22, 1.16, 1.26) - sNorm * float3(0.46, 0.24, 0.16), 0.68, 1.32);
        float  dayMask = smoothstep(-0.08, 0.25, g_SunRadiance.w);
        compT          = lerp(float3(0.84, 0.92, 1.18), compT, dayMask);
        float  dirL    = dot(directCol, float3(0.2126, 0.7152, 0.0722));
        float  giL     = dot(stochIrr,  float3(0.2126, 0.7152, 0.0722));
        float  shOnly  = saturate(1.0 - smoothstep(giL * 0.6 + 0.05, giL * 2.2 + 0.35, dirL));
        float  ctW     = saturate(g_ArtColorA.y * 0.55) * saturate(skyVis) * shOnly;
        if (ctW > 0.005 && giL > 1e-5) {
            float3 ctIrr = stochIrr * lerp(float3(1.0, 1.0, 1.0), compT, ctW);
            stochIrr     = ctIrr * (giL * rcp(max(dot(ctIrr, float3(0.2126, 0.7152, 0.0722)), 1e-5)));
        }
    }
    float maxGiLuma = lerp(24.0, 3.5, smoothstep(24.0, 64.0, distToCam));
    stochIrr = ClampHueSafeGI(stochIrr, maxGiLuma);

    float puddleW = 0.0;
    if (g_BiomeSkyZenithTint.w > 0.01 && !isFoliage && skyExposed && N.y > 0.4) {
        float  rainWet     = saturate(g_BiomeSkyZenithTint.w * g_WaterTuningB.z);
        float2 pwSnap      = floor(worldPos.xz * 16.0) * (1.0 / 16.0);
        float  pNoise      = CloudValueNoise(pwSnap * 0.24) * 0.65 + CloudValueNoise(pwSnap * 0.62 + float2(11.3, -7.1)) * 0.35;
        float  pCov        = saturate(g_WeatherOpticsA.x);
        float  pThr        = 1.0 - pCov * 0.82;
        float  upMask      = step(0.55, N.y);
        float  inPuddleGeo = step(pThr, pNoise);
        float  softP       = smoothstep(pThr - 0.08, pThr + 0.08, pNoise) * rainWet * upMask;
        float  hardP       = inPuddleGeo * rainWet * upMask;
        puddleW            = (g_ArtStyleD.y > 0.005) ? lerp(softP, hardP, saturate(g_ArtStyleD.y * 0.85)) : softP;
        float  dampRing    = (g_ArtStyleD.y > 0.005)
            ? (smoothstep(pThr - 0.14, pThr - 0.015, pNoise) * (1.0 - inPuddleGeo) * rainWet * upMask * saturate(g_ArtStyleD.y))
            : 0.0;
        roughness          = lerp(roughness, min(roughness, 0.22), rainWet * 0.65);
        roughness          = lerp(roughness, 0.03, puddleW);
        albedo            *= (1.0 - (0.10 * rainWet + 0.10 * puddleW + 0.18 * dampRing));
        if (puddleW > 0.05 && g_WeatherOpticsA.y > 0.01 && distToCam < 36.0) {
            float  rt    = float(g_FrameIndex & 0xFFFFu) * (0.045 * max(g_WeatherOpticsA.z, 0.05));
            float2 rc    = floor(pwSnap * 0.5);
            float  rh    = CloudHash2(rc);
            float  phRaw = frac(rt + rh);
            float  ph    = (g_ArtStyleD.y > 0.005) ? lerp(phRaw, floor(phRaw * 6.0) * (1.0 / 6.0), saturate(g_ArtStyleD.y)) : phRaw;
            float2 dp    = (pwSnap * 0.5 - (rc + float2(0.25 + 0.5 * rh, 0.25 + 0.5 * frac(rh * 7.3))));
            float  rd    = length(dp);
            float  rDiff = (rd - ph * 0.48) * 26.0;
            float  ringS = exp(-(rDiff * rDiff));
            float  ringQ = smoothstep(0.085, 0.032, abs(rd - ph * 0.44));
            float  ring  = lerp(ringS, ringQ, saturate(g_ArtStyleD.y * 0.85)) * (1.0 - ph) * g_WeatherOpticsA.y * puddleW;
            float2 rDir  = (rd > 1e-4) ? (dp * rcp(rd)) : float2(0.0, 0.0);
            N = normalize(N + float3(rDir.x, 0.0, rDir.y) * (ring * 0.18));
        }
    }
    if (g_WaterOpticsA.w > 0.01 && (roughness < 0.38 || puddleW > 0.1)) {
        float  ndvI  = saturate(dot(N, V));
        float  qNdv  = (g_ArtStyleD.w > 0.005) ? lerp(ndvI, floor(ndvI * 5.0) * 0.20, saturate(g_ArtStyleD.w)) : ndvI;
        float3 iridC = 0.5 + 0.5 * cos(6.2831853 * (qNdv * 1.65 + float3(0.0, 0.33, 0.67)));
        if (g_ArtStyleD.w > 0.005) iridC = lerp(iridC, iridC * 0.62 + float3(0.38, 0.38, 0.38), saturate(g_ArtStyleD.w * 0.65));
        F0 = lerp(F0, max(F0, iridC * 0.24), saturate(g_WaterOpticsA.w * (0.24 + 0.35 * puddleW)));
    }

    // 2. Glossy GGX Reflection Ray (Perf: roughMax=0.34, maxDist=40m; Opaque-only for rough/mid-range)
    float  skySteps     = ((g_CacheFlags & TEXEL_CACHE_FLAG_STEPPED_SKY) != 0u) ? g_SkyCloudParams.x : 0.0;
    float  sunsetW      = g_SkyCloudParams.y;
    float  cloudSss     = g_SkyCloudParams.w;
    float3 snapRel      = directWorld - g_CameraPos.xyz;
    float3 V_spec       = ((g_CacheFlags & TEXEL_CACHE_FLAG_PRE_DLSS_SHADOW_SNAP) != 0u && dot(snapRel, snapRel) > 1e-6) ? normalize(-snapRel) : V;
    uint   reflQ        = GetReflectionQuality();
    float  reflMaxDist  = (reflQ >= 2u) ? 72.0 : ((reflQ == 1u) ? 40.0 : 0.0);
    float  reflRoughMax = (reflQ >= 2u) ? 0.44 : 0.36;
    float  reflFadeW    = 0.14;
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
                if ((hit.instanceFlags & 4u) != 0u) {
                    hit.worldNormal = normalize(float3(-L.x, max(-L.y, 0.35), -L.z));
                }
                float hSky;
                specReflRad += F * (hit.albedo * LookupCacheAtWorldHit(g_CameraPos.xyz + hit.worldPos, hit.worldNormal, length(hit.worldPos), hSky) + DecodeHitEmissive(hit.instanceFlags)) * fadeR;
                g_OutSpecHitDist[px] = hit.t;
            } else {
                float3 missSkyRad = EvaluateSkyEx(L, true, skySteps, sunsetW, cloudSss);
                if (c3.a <= 0.5 && slot != TEXEL_SLOT_INVALID && slotAge >= 2u && skyVis < 0.20) {
                    float  indoorSkyGate    = smoothstep(0.02, 0.20, skyVis);
                    float3 cacheIrr         = UnpackRGB9E5(g_TexelCache[slot].historyRGB9E5);
                    float3 enclosedFallback = max(cacheIrr * 0.30, float3(0.008, 0.008, 0.010));
                    missSkyRad = lerp(enclosedFallback, missSkyRad, indoorSkyGate);
                }
                specReflRad += F * missSkyRad * fadeR;
                g_OutSpecHitDist[px] = reflMaxDist;
            }
        }
    }

    float  f0Peak = max(F0.r, max(F0.g, F0.b));
    float  metalW = smoothstep(0.18, 0.30, f0Peak);
    float3 kD     = lerp(float3(1.0, 1.0, 1.0) - F0 * (0.45 * reflActive),
                         lerp(float3(1.0, 1.0, 1.0), float3(0.26, 0.26, 0.26), reflActive),
                         metalW);

    float3 radiance = directCol + albedo * (stochIrr * kD) + specReflRad;
    // 1.2 Painterly Aerial Color Perspective (chromatic cool-shadow depth separation on distant terrain)
    if (dimId == 0u && g_ArtColorB.w > 0.005 && distToCam > 18.0 && skyVis > 0.05) {
        float  apDist = smoothstep(18.0, 110.0, distToCam) * saturate(skyVis);
        float  rL     = dot(radiance, float3(0.2126, 0.7152, 0.0722));
        float  shBand = 1.0 - smoothstep(0.18, 1.10, rL);
        float  apW    = apDist * shBand * saturate(g_ArtColorB.w * 0.36);
        float3 skyAtm = max(lerp(g_SkyHorizon.rgb, g_SkyZenith.rgb, 0.35), float3(0.03, 0.06, 0.14));
        float  saL    = max(dot(skyAtm, float3(0.2126, 0.7152, 0.0722)), 1e-4);
        float3 atmHue = skyAtm * (rL * rcp(saL));
        radiance      = lerp(radiance, atmHue * float3(0.86, 0.95, 1.16), apW);
    }
    // 1.2 W3: DLSS-RR-Safe Layered Diorama Distance Fog + Stacked Creeping Ground Mist Strata (smooth-terraced plateaus, zero pre-DLSS Bayer stipple)
    if (dimId == 0u && skyVis > 0.05 && (g_ArtStyleC.x > 0.005 || g_ArtStyleC.y > 0.005)) {
        float3 fogSky   = EvaluateSkyNoCloudsEx(normalize(float3(-V.x, max(-V.y, 0.04), -V.z)), 0.0, g_SkyCloudParams.y);
        float  fogSkyL  = max(dot(fogSky, float3(0.2126, 0.7152, 0.0722)), 0.015);
        float3 mistTint = max(fogSky * 0.68 + g_BiomeFogParams.rgb * (fogSkyL * 0.52), float3(0.006, 0.010, 0.016));
        float  skyGate  = saturate(skyVis);
        float  diorW    = 0.0;
        if (g_ArtStyleC.x > 0.005 && distToCam > 24.0) {
            float dSc   = saturate((distToCam - 24.0) * (1.0 / 128.0)) * 4.0;
            float dBand = (floor(dSc) + smoothstep(0.38, 0.62, frac(dSc))) * 0.25;
            diorW       = saturate(dBand * 0.36 * g_ArtStyleC.x * skyGate);
        }
        float  mistW    = 0.0;
        if (g_ArtStyleC.y > 0.005 && distToCam > 8.0 && worldPos.y < 78.0) {
            float  mTime = float(g_FrameIndex & 0xFFFFu) * 0.012;
            float  ySc   = (worldPos.y - 60.0) * 0.5;
            float  yQ    = 60.0 + (floor(ySc) + smoothstep(0.35, 0.65, frac(ySc))) * 2.0;
            float  hBand = 1.0 - smoothstep(61.5, 74.5, yQ);
            float2 mPos  = floor(worldPos.xz * 2.0) * 0.5;
            float  mWisp = CloudValueNoise(mPos * 0.085 + float2(mTime, -mTime * 0.42));
            float  mSc   = saturate(hBand * mWisp * 1.45) * 3.0;
            float  mStep = (floor(mSc) + smoothstep(0.35, 0.65, frac(mSc))) * (1.0 / 3.0);
            float  mDist = smoothstep(8.0, 28.0, distToCam) * (1.0 - smoothstep(88.0, 140.0, distToCam));
            float  todW  = 0.45 + 0.55 * saturate(-g_SunRadiance.w * 3.0 + 0.45);
            mistW        = saturate(mStep * mDist * 0.38 * g_ArtStyleC.y * skyGate * todW);
        }
        float  combW    = min(max(diorW, mistW) + min(diorW, mistW) * 0.35, 0.48);
        float3 combCol  = lerp(mistTint, mistTint * float3(0.92, 0.98, 1.08), saturate(mistW * rcp(max(diorW + mistW, 1e-4))));
        radiance        = lerp(radiance, combCol, combW);
    }
    radiance = ApplyOutdoorFog(radiance, worldPos, distToCam, skyVis);
    float3 volCol = SampleVolumetricBilateral(px, distToCam);
    float  volL   = dot(volCol, float3(0.2126, 0.7152, 0.0722));
    radiance = radiance * rcp(1.0 + volL * 0.40) + volCol;

    g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), 1.0);
}
