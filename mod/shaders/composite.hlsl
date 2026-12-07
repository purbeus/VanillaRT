#include "texel_key.hlsli"
#include "brdf.hlsli"
#include "ray_helpers.hlsli"
#include "sky.hlsli"
#include "emissive_palette.hlsli"

static const float kBayer4x4[16] = {
    0.0/16.0, 8.0/16.0, 2.0/16.0, 10.0/16.0, 12.0/16.0, 4.0/16.0, 14.0/16.0, 6.0/16.0,
    3.0/16.0, 11.0/16.0, 1.0/16.0, 9.0/16.0, 15.0/16.0, 7.0/16.0, 13.0/16.0, 5.0/16.0
};

float3 DecodeHitEmissive(uint instFlags) {
    uint m = (instFlags >> 8u) & 0xFFu;
    if (m == 15u) return float3(2.4, 3.3, 3.4);   // Sea lantern / end rod / beacon
    if (m == 16u) return float3(3.4, 1.9, 0.85);  // Glowstone / lantern / lamp
    if (m == 17u) return float3(4.8, 1.8, 0.25);  // Brewing stand blaze rod / lava / magma
    if (m == 18u) return float3(0.25, 2.8, 3.0);  // Soul lantern / soul fire
    if (m == 19u) return float3(2.8, 0.45, 3.6);  // Nether portal / crying obsidian
    if (m == 20u) return float3(3.2, 0.15, 0.12); // Redstone block / torch
    return float3(0, 0, 0);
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

float3 TangentJitter(float3 N, inout uint rng, float radius) {
    float3 T = normalize(cross((abs(N.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), N));
    float3 B = cross(N, T);
    float2 j = (NextFloat2(rng) - 0.5) * (2.0 * radius);
    return T * j.x + B * j.y;
}

float3 EstimateColdHitIrradiance(float3 hWorld, float3 hN, float3 blScale, bool hasAtlas) {
    // Pure DXR GI: real direct sun ray + local emitters for unwarmed SHaRC hits (zero fake indoor sky leaks)
    float3 irr = float3(0.004, 0.004, 0.004);
    if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
        float3 sunDir = normalize(g_SunDir.xyz);
        float  ndlS   = saturate(dot(hN, sunDir));
        if (ndlS > 0.001) {
            float3 hRel   = (hWorld - g_CameraPos.xyz) + hN * 0.04;
            float  sVis   = TraceShadowVisibility(hRel, sunDir, 0.01, 256.0, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | RAY_MASK_ENTITY, hasAtlas);
            float  cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
            irr += g_SunRadiance.rgb * (ndlS * sVis * cScale);
        }
    }
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 localSum = 0.0;
            [loop] for (uint b = 0u; b < 2u; ++b) {
                uint bOff = (b == 0u) ? 0u : 192u;
                uint bCap = (b == 0u) ? 191u : 63u;
                uint nCell = min(g_LightGridIndices[cBase + bOff], bCap);
                [loop] for (uint k = 0u; k < nCell; ++k) {
                    uint lSlot = g_LightGridIndices[cBase + bOff + 1u + k];
                    if (lSlot >= g_EmissiveLightCount) continue;
                    EmissiveLight cl = g_EmissiveLights[lSlot];
                    if (cl.radius <= 0.0) continue;
                    float3 toL = cl.position - hWorld; float d2 = dot(toL, toL);
                    if (d2 >= cl.radius * cl.radius) continue;
                    float ndlRaw = dot(hN, toL);
                    if (ndlRaw <= 0.0) continue;
                    float invDist = rsqrt(max(d2, 1e-6));
                    float nl = saturate(ndlRaw * invDist);
                    float r2 = d2 * rcp(max(cl.radius * cl.radius, 0.25)); float win = saturate(1.0 - r2 * r2);
                    localSum += (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.45) * nl);
                }
            }
            irr += min(localSum * 0.55, float3(3.2, 3.2, 3.2));
        }
    }
    return irr;
}

// Hardware-raytraced volumetric sun & moon light scattering / night mist (Henyey-Greenstein Mie forward scattering).
// Automatically zero inside sealed rooms because TLAS shadow rays return vis == 0 indoors.
float3 EvalVolumetricSunScattering(float3 viewDir, float maxDist, float skyVis, bool hasAtlas, bool isSkyRay, inout uint rng) {
    uint volQ = GetVolumetricQuality();
    if (volQ == 0u) return float3(0.0, 0.0, 0.0);
    if (!isSkyRay && maxDist < 6.0 && skyVis < 0.02) return float3(0.0, 0.0, 0.0);
    float sunLuma = dot(g_SunRadiance.rgb, float3(0.2126, 0.7152, 0.0722));
    if (sunLuma <= 1e-4) return float3(0.0, 0.0, 0.0);
    float3 sunDir = normalize(g_SunDir.xyz);
    float  sunEl  = g_SunRadiance.w;
    bool   isNight = (sunEl < -0.02);
    float  cosT   = dot(viewDir, sunDir);
    if (!isNight && cosT < -0.15) return float3(0.0, 0.0, 0.0);

    float  marchMax   = isSkyRay ? (isNight ? 96.0 : 88.0) : min(maxDist, isNight ? 96.0 : 88.0);
    if (marchMax < 2.2) return float3(0.0, 0.0, 0.0);

    uint   steps      = (volQ >= 2u) ? ((!isNight && cosT > 0.40) ? 6u : 4u)
                                     : ((!isNight && cosT > 0.45) ? 3u : 2u);
    float  invSteps   = rcp(float(steps));
    float  xi         = NextFloat(rng);
    float  visAcc     = 0.0;
    float  tPrev      = 1.2;
    [loop] for (uint s = 0u; s < steps; ++s) {
        float u0 = (float(s) + xi) * invSteps;
        float u1 = (float(s + 1u)) * invSteps;
        float t  = 1.2 + (marchMax - 1.2) * (u0 * u0 * 0.65 + u0 * 0.35);
        float tEnd = 1.2 + (marchMax - 1.2) * (u1 * u1 * 0.65 + u1 * 0.35);
        float dt = max(tEnd - tPrev, 0.25);
        tPrev    = tEnd;
        float3 pRel = viewDir * t;
        float  vis  = TraceOpaqueShadowVisibility(pRel, sunDir, 0.05, 160.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
        // Denser scattering in lower humid atmosphere around terrain/trees (Revox ATM_FOG_ALTITUDE = 63)
        float  hDen = isNight
            ? (0.42 + 0.88 * exp(-max(g_CameraPos.y + pRel.y - 63.0, 0.0) * 0.032))
            : (0.65 + 0.55 * exp(-max(g_CameraPos.y + pRel.y - 64.0, 0.0) * 0.025));
        visAcc     += vis * dt * hDen * exp(-t * (isNight ? 0.011 : 0.014));
    }
    if (visAcc <= 1e-4) return float3(0.0, 0.0, 0.0);

    float  fogBoost   = 0.70 + 0.45 * saturate(g_FogParams.y);
    if (isNight) {
        // Subtle Revox nocturnal moonlight volumetric mist (volumetricLight.glsl: VdotUM * VdotLM + moon scatter)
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

    float  sunsetFac  = exp(-pow(max(sunEl - 0.06, 0.0) * 5.2, 2.0)) * smoothstep(-0.06, 0.03, sunEl);
    float  d1         = max(1.0 + 0.74 * 0.74 - 2.0 * 0.74 * cosT, 0.035);
    float  hgTight    = (1.0 - 0.74 * 0.74) * rcp(12.5663706 * d1 * sqrt(d1));
    float  d2         = max(1.0 + 0.30 * 0.30 - 2.0 * 0.30 * cosT, 0.08);
    float  hgWide     = (1.0 - 0.30 * 0.30) * rcp(12.5663706 * d2 * sqrt(d2));
    float  phase      = hgTight * 0.82 + hgWide * 0.24;
    float  horizonW   = 0.45 + 0.55 * pow(1.0 - saturate(abs(viewDir.y)), 1.6);
    float  cScale     = g_BlocklightGroupScale1.z;
    float  density    = lerp(0.0024, 0.0062, sunsetFac) * fogBoost * horizonW;
    float3 warmTint   = lerp(float3(1.0, 0.96, 0.88), float3(1.18, 0.82, 0.52), sunsetFac * saturate(g_SkyCloudParams.y));
    float3 shaftCol   = g_SunRadiance.rgb * warmTint * (visAcc * phase * density * cScale);
    return min(shaftCol, float3(1.15, 0.95, 0.78));
}

// Revox-tuned Localized Volumetric Blocklight Mist:
// Clean linear physical scattering (zero sub-linear smog amplification that washes the night sky orange).
// Keeps localized soft golden halos hugging lanterns, torches, and distant glowing signs while preserving a crisp cool night sky.
float3 EvalVolumetricBlocklight(float3 viewDir, float maxDist, float skyVis, bool hasAtlas, bool isSkyRay, inout uint rng) {
    uint volQ = GetVolumetricQuality();
    if (volQ == 0u || maxDist < 6.0) return float3(0.0, 0.0, 0.0);
    float nightW = saturate((-g_SunRadiance.w - 0.01) / 0.14);
    if (isSkyRay && nightW < 0.05) return float3(0.0, 0.0, 0.0);
    float envSky = (maxDist > 22.0) ? max(skyVis, 0.88) : skyVis;
    // Daytime stays untouched; at night use tight localized scattering so sky stays clean slate-blue
    float sceneMult  = lerp(lerp(0.55, 0.22, envSky), isSkyRay ? 0.52 : 0.82, nightW);
    float marchCap   = isSkyRay ? lerp(32.0, 96.0, nightW) : lerp(40.0, 96.0, nightW);
    float marchDist  = min(maxDist, marchCap);
    if (marchDist <= 4.5 || g_LightGridCellSize != 8u || g_LightGridIndexCount != 32768u || g_EmissiveLightCount == 0u) return float3(0, 0, 0);

    float3 blScale  = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
    uint   numSteps = (volQ >= 2u) ? (isSkyRay ? 4u : 6u) : (isSkyRay ? 2u : 3u);
    uint   lightCap = (volQ >= 2u) ? 24u : 16u;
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
            float maxR = min(cl.radius * 0.68, 10.5);
            float3 toL = cl.position - pWorld; float d2 = dot(toL, toL);
            if (d2 >= maxR * maxR) continue;
            float invDist = rsqrt(max(d2, 1e-6));
            float3 L = toL * invDist;
            float cosT = dot(L, viewDir);
            float dHg = max(1.25 - 1.0 * cosT, 0.06); // g = 0.50 forward-hugging local halo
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
                // Revox coloredLightFog.glsl distance-squared ramp: ZERO close-range haze (<15m), silky dreamy
                // mid/far lantern halos (30..95m), and horizon-weighted sky mask so upper night sky stays clean blue!
                float rnRamp   = saturate(t * (1.0 / 30.0));
                float nearRamp = rnRamp * rnRamp;
                float skyElev  = isSkyRay ? pow(1.0 - saturate(max(viewDir.y, 0.0)), 2.2) : 1.0;
                float farEnv   = saturate(1.0 - t * (1.0 / 108.0));
                float dens     = lerp(0.0028, 0.0042, nightW);
                volRaw += min(vRad * vMult, float3(2.8, 2.8, 2.8)) * (dt * dens * nearRamp * farEnv * skyElev * sceneMult);
            }
        }
    }
    float volL = dot(volRaw, float3(0.2126, 0.7152, 0.0722));
    if (volL <= 1e-5) return float3(0.0, 0.0, 0.0);
    // Clean physical soft-shoulder compression (linear near 0 -> ZERO sky-wide orange smog!)
    return min(volRaw * rcp(1.0 + volL * 1.45), float3(0.26, 0.26, 0.26));
}

float3 LookupCacheAtWorldHit(float3 hitWorld, float3 hitNormal, float hitDist, out float outSkyVis) {
    // SHaRC-first reflection hit lookup: when SHaRC is warm (age >= 2), skip tracing 3 extra rays + 254-light scan!
    float3 T = normalize(cross((abs(hitNormal.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), hitNormal));
    float3 B = cross(hitNormal, T);
    float3 giSum = 0.0; float giW = 0.0; float skyAcc = 0.0;
    static const float2 kJit[2] = { float2(-0.12, -0.12), float2(0.12, 0.12) };
    [unroll] for (uint j = 0u; j < 2u; ++j) {
        float3 jw = hitWorld + T * kJit[j].x + B * kJit[j].y;
        uint s = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(jw, hitNormal, 2u), g_TableMask, 6u);
        if (s != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[s].age16_lastFrame16) >= 2u) {
            giSum += min(UnpackRGB9E5(g_TexelCache[s].historyRGB9E5), float3(6.0, 6.0, 6.0));
            skyAcc += UnpackSkyVis(g_TexelCache[s].age16_lastFrame16);
            giW += 1.0;
        }
    }
    if (giW > 0.0) {
        outSkyVis = skyAcc * rcp(giW);
        return giSum * rcp(giW) + float3(0.008, 0.008, 0.008);
    }

    float3 hitRel = hitWorld - g_CameraPos.xyz + hitNormal * 0.03;
    float3 sunDir = normalize(g_SunDir.xyz);
    float  ndotl  = saturate(dot(hitNormal, sunDir));
    float3 irrad  = 0.0;
    float  sunVis = 0.0;
    if (ndotl > 0.001 && (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
        sunVis = TraceOpaqueShadowVisibility(hitRel, sunDir, 0.01, 200.0, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
        float cScale = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
        irrad += g_SunRadiance.rgb * (ndotl * sunVis * cScale);
    }
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hitWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 blScale = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
            uint bestId = 0xFFFFFFFFu; float bestSc = 0.004; float3 bestC = float3(0,0,0);
            uint nCell = min(g_LightGridIndices[cBase], 64u);
            [loop] for (uint k = 0u; k < nCell; ++k) {
                uint lSlot = g_LightGridIndices[cBase + 1u + k];
                if (lSlot >= g_EmissiveLightCount) continue;
                EmissiveLight cl = g_EmissiveLights[lSlot];
                if (cl.radius <= 0.0) continue;
                float3 toL = cl.position - hitWorld;
                float d2 = dot(toL, toL);
                if (d2 >= cl.radius * cl.radius) continue;
                float ndlRaw = dot(hitNormal, toL);
                if (ndlRaw <= 0.0) continue;
                float invDist = rsqrt(max(d2, 1e-6));
                float nl = saturate(ndlRaw * invDist);
                float r2 = d2 * rcp(max(cl.radius * cl.radius, 0.25));
                float win = saturate(1.0 - r2 * r2);
                float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.35) * nl);
                float sc = dot(contrib, float3(0.2126, 0.7152, 0.0722));
                if (sc > bestSc) { bestSc = sc; bestId = lSlot; bestC = contrib; }
            }
            if (bestId != 0xFFFFFFFFu) {
                EmissiveLight cl = g_EmissiveLights[bestId];
                float3 toL = cl.position - hitWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float tMax = max(dist - (((cl.blockTypeId & 0x80000000u) != 0u) ? 0.55 : 0.18), 0.02);
                float vis = (dist <= 0.25) ? 1.0 : TraceOpaqueShadowVisibility(hitRel, L, 0.01, tMax, RAY_MASK_OPAQUE | RAY_MASK_ENTITY);
                irrad += bestC * vis;
            }
        }
    }
    float hSky = saturate(hitNormal.y * 0.5 + 0.5);
    outSkyVis = sunVis;
    float3 skyAmb = lerp(g_SkyHorizon.rgb * 0.10, g_SkyZenith.rgb * 0.18 + g_SkyHorizon.rgb * 0.10, hSky) * outSkyVis;
    return irrad + skyAmb + float3(0.004, 0.004, 0.004);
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

float3 FilterTexelCacheBilateral(uint centerSlot, float3 worldPos, float3 N, uint lod) {
    TexelCacheEntry cE = g_TexelCache[centerSlot];
    float3 cIrr = UnpackRGB9E5(cE.historyRGB9E5);
    uint cAge = UnpackAge(cE.age16_lastFrame16);
    float cLum = dot(cIrr, float3(0.2126, 0.7152, 0.0722));
    uint face = DominantFaceIndex(N); int3 bp; float2 uv; FacePlaneCoords(worldPos, face, bp, uv);
    int iRes = int(max(16u >> lod, 1u));
    int2 cell = clamp(int2(floor(uv * float(iRes))), int2(0, 0), int2(iRes - 1, iRes - 1));
    static const int2 kOff[16] = {
        int2(-1,0), int2(1,0), int2(0,-1), int2(0,1),
        int2(-1,-1), int2(1,-1), int2(-1,1), int2(1,1),
        int2(-2,0), int2(2,0), int2(0,-2), int2(0,2),
        int2(-2,-2), int2(2,-2), int2(-2,2), int2(2,2)
    };
    static const float kSW[16] = {
        1.0, 1.0, 1.0, 1.0,
        0.707, 0.707, 0.707, 0.707,
        0.55, 0.55, 0.55, 0.55,
        0.38, 0.38, 0.38, 0.38
    };
    float3 ringIrr[8];
    float  ringAge[8];
    float3 rawSum = 0.0;
    float  rawW = 0.0, minCardLum = 1e9, maxCardLum = 0.0;
    uint   validCard = 0u;
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        ringIrr[i] = 0.0; ringAge[i] = 0.0;
        int2 nc = cell + kOff[i], bs = int2(0, 0); int3 nb = bp;
        while (nc.x < 0) { nc.x += iRes; bs.x -= 1; } while (nc.x >= iRes) { nc.x -= iRes; bs.x += 1; }
        while (nc.y < 0) { nc.y += iRes; bs.y -= 1; } while (nc.y >= iRes) { nc.y -= iRes; bs.y += 1; }
        if (face <= 1u) { nb.z += bs.x; nb.y += bs.y; } else if (face <= 3u) { nb.x += bs.x; nb.z += bs.y; } else { nb.x += bs.x; nb.y += bs.y; }
        uint ns = TexelCacheLookup(g_TexelCache, MakeTexelKey(nb, face, uint2(nc), lod), g_TableMask, 8u);
        if (ns != TEXEL_SLOT_INVALID) {
            uint nAge = UnpackAge(g_TexelCache[ns].age16_lastFrame16);
            if (nAge > 0u) {
                float3 nIrr = UnpackRGB9E5(g_TexelCache[ns].historyRGB9E5);
                ringIrr[i] = nIrr; ringAge[i] = float(nAge);
                if (nAge >= 2u || cAge <= 1u) {
                    rawSum += nIrr * kSW[i]; rawW += kSW[i];
                    if (i < 4u) {
                        float nl = dot(nIrr, float3(0.2126, 0.7152, 0.0722));
                        minCardLum = min(minCardLum, nl);
                        maxCardLum = max(maxCardLum, nl);
                        ++validCard;
                    }
                }
            }
        }
    }
    float3 refIrr = cIrr;
    float  cW = (cAge == 0u) ? 0.05 : ((cAge < 8u || lod >= 1u) ? 0.75 : 1.25);
    if (rawW >= 1.5) {
        float3 rawMean = rawSum * rcp(rawW);
        bool isoSpike = (validCard >= 2u) && (cLum > maxCardLum * 1.65 + 0.20);
        bool isoHole  = (validCard >= 3u) && (minCardLum > cLum * 2.20 + 0.08);
        if (isoSpike || isoHole || cAge <= 1u) {
            refIrr = lerp(rawMean, cIrr, (cAge <= 1u) ? 0.25 : 0.15);
            cW = 0.25;
        }
    }
    float refLum = dot(refIrr, float3(0.2126, 0.7152, 0.0722));
    float sigma  = (lod >= 1u) ? max(0.75 * refLum, 0.26) : max(0.45 * refLum, 0.14);
    float invSig = rcp(sigma);
    float invCol = rcp(max(sigma * sigma * 2.5, 0.02));
    float3 sum = refIrr * cW;
    float  wSum = cW;
    [unroll]
    for (uint k = 0u; k < 8u; ++k) {
        if (ringAge[k] > 0.0) {
            float3 nIrr = ringIrr[k];
            float3 diff = nIrr - refIrr;
            float  dl = (dot(nIrr, float3(0.2126, 0.7152, 0.0722)) - refLum) * invSig;
            float  dc = dot(diff, diff) * invCol;
            float  w = kSW[k] * exp(-0.5 * dl * dl - 0.35 * dc) * saturate(ringAge[k] * 0.25);
            sum += nIrr * w; wSum += w;
        }
    }
    uint extraTaps = (lod >= 1u) ? ((iRes >= 2) ? 16u : 12u) : ((iRes >= 4) ? 12u : 8u);
    [loop]
    for (uint j = 8u; j < extraTaps; ++j) {
        int2 nc = cell + kOff[j], bs = int2(0, 0); int3 nb = bp;
        while (nc.x < 0) { nc.x += iRes; bs.x -= 1; } while (nc.x >= iRes) { nc.x -= iRes; bs.x += 1; }
        while (nc.y < 0) { nc.y += iRes; bs.y -= 1; } while (nc.y >= iRes) { nc.y -= iRes; bs.y += 1; }
        if (face <= 1u) { nb.z += bs.x; nb.y += bs.y; } else if (face <= 3u) { nb.x += bs.x; nb.z += bs.y; } else { nb.x += bs.x; nb.y += bs.y; }
        uint ns = TexelCacheLookup(g_TexelCache, MakeTexelKey(nb, face, uint2(nc), lod), g_TableMask, 8u);
        if (ns != TEXEL_SLOT_INVALID) {
            uint nAge = UnpackAge(g_TexelCache[ns].age16_lastFrame16);
            if (nAge > 0u) {
                float3 nIrr = UnpackRGB9E5(g_TexelCache[ns].historyRGB9E5);
                float3 diff = nIrr - refIrr;
                float  dl = (dot(nIrr, float3(0.2126, 0.7152, 0.0722)) - refLum) * invSig;
                float  dc = dot(diff, diff) * invCol;
                float  w = kSW[j] * exp(-0.5 * dl * dl - 0.35 * dc) * saturate(float(nAge) * 0.25);
                sum += nIrr * w; wSum += w;
            }
        }
    }
    return sum * rcp(max(wSum, 1e-4));
}

float3 ApplyTexelLockedBayerLightingCrush(float3 irrad, float3 worldPos, float3 N, uint lod, uint2 px, float distToCam) {
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_BAYER_BLEND) == 0u) return irrad;
    uint face = DominantFaceIndex(N); int3 bp; float2 uv; FacePlaneCoords(worldPos, face, bp, uv);
    int iRes = int(max(16u >> lod, 1u));
    int2 cell = clamp(int2(floor(uv * float(iRes))), int2(0,0), int2(iRes - 1, iRes - 1));
    int2 bt = (face <= 1u) ? int2(bp.z, bp.y) : ((face <= 3u) ? int2(bp.x, bp.z) : int2(bp.x, bp.y));
    uint2 biWorld  = uint2(bt * iRes + cell) & 3u;
    uint2 biScreen = px & 3u;
    // Crossfade world-locked 16x16 Bayer -> screen-space 4x4 Bayer across 12..24m so foreshortened walls never
    // alias into vertical moire stripes under DLSS once 1/16 block approaches the Nyquist sub-pixel limit.
    float bWorld  = kBayer4x4[(biWorld.y  << 2u) | biWorld.x];
    float bScreen = kBayer4x4[(biScreen.y << 2u) | biScreen.x];
    float bVal    = lerp(bWorld, bScreen, smoothstep(12.0, 24.0, distToCam));
    float luma = dot(max(irrad, 0.0), float3(0.2126, 0.7152, 0.0722));
    if (luma <= 1e-5) return irrad;
    float r = luma * rcp(1.0 + luma);
    float lv = max(g_BayerLevels, 3.0);
    float p = pow(r, 0.45);
    float d = (bVal - 0.5) * rcp(lv);
    float q = min(pow(floor(saturate(p + d) * lv + 0.5) * rcp(lv), 1.0 / 0.45), 0.995);
    float lq = q * rcp(max(1.0 - q, 0.005));
    return irrad * (lq * rcp(luma));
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
    float fade = 1.0 - smoothstep(14.0, 22.0, distToCam);
    if (fade <= 0.01) return 1.0;
    float xi  = NextFloat(rng);
    float occ = 0.0;
    [unroll] for (uint s = 0u; s < 4u; ++s) {
        float  t    = 0.032 + 0.078 * (float(s) + xi);
        float3 pRel = relPos + sunDir * t;
        float4 clip = mul(float4(pRel, 1.0), g_ViewProj);
        if (clip.w <= 1e-4) continue;
        float3 ndc = clip.xyz / clip.w;
        float2 uv  = ndc.xy * 0.5 + 0.5;
        if (any(uv < 0.002) || any(uv > 0.998)) continue;
        int2  spx    = clamp(int2(uv * float2(g_RenderSize)), int2(0, 0), int2(g_RenderSize) - 1);
        float sceneZ = g_DepthTex0.Load(int3(spx, 0));
        bool  isSkyS = (g_DepthInverted != 0u) ? (sceneZ <= 1e-5) : (sceneZ >= 0.99999);
        if (isSkyS) continue;
        float3 sceneRel = ReconstructRelPosTexel(uint2(spx), sceneZ);
        float  dz       = length(pRel) - length(sceneRel);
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
    uint mask = RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask;
    return (allowTinted && (g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u)
        ? TraceTintedShadowVisibility(originRel, L, 0.01, tMax, mask, hasAtlas)
        : TraceShadowVisibility(originRel, L, 0.01, tMax, mask, hasAtlas).xxx;
}

float3 ApplyOutdoorFog(float3 radiance, float3 worldPos, float distToCam, float skyVis) {
    float outdoor = smoothstep(0.06, 0.32, skyVis);
    float3 viewDir = normalize(worldPos - g_CameraPos.xyz);
    float3 fogCol = EvaluateSkyNoCloudsEx(normalize(float3(viewDir.x, 0.04, viewDir.z)), 0.0, g_SkyCloudParams.y);
    // Warm Mie sun-aligned atmospheric glow in distant aerial haze (Revox golden horizon look)
    if (g_SunRadiance.w > -0.05) {
        float cosS = saturate(dot(viewDir, normalize(g_SunDir.xyz)));
        float mie  = pow(cosS, 4.0) * 0.45 + pow(cosS, 18.0) * 0.55;
        fogCol    += g_SunRadiance.rgb * (mie * 0.16 * smoothstep(-0.05, 0.08, g_SunRadiance.w));
    }
    float fog = 0.0;
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_DIST_FOG) != 0u) {
        float df = smoothstep(max(g_FogParams.x, 24.0), max(g_FogParams.x, 24.0) + 185.0, distToCam);
        fog = max(fog, df * df * saturate(g_FogParams.y) * outdoor);
    }
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_GROUND_FOG) != 0u) {
        float hm = 1.0 - smoothstep(56.0, 86.0, worldPos.y);
        float dm = smoothstep(max(g_FogParams.z, 8.0), max(g_FogParams.z, 8.0) + 96.0, distToCam);
        fog = max(fog, saturate(hm * dm * saturate(g_FogParams.w) * outdoor));
    }
    float nightMist = saturate((-g_SunRadiance.w - 0.01) / 0.14) * outdoor;
    if (nightMist > 0.01) {
        // Revox distance-based night mist (mainFog.glsl: ATM_FOG_ALTITUDE = 63, CRFTM = 60):
        // Zero haze on close foreground (<24m), silky cool pale slate-blue mist wrapping distant hills/windmills/tower!
        float altFrac = 1.0 - saturate((worldPos.y - 63.0) / 60.0);
        float altW    = 0.24 + 0.76 * (altFrac * altFrac);
        float expFog  = 1.0 - exp(-max(distToCam - 24.0, 0.0) * 0.0105 * (0.65 + 0.45 * saturate(g_FogParams.y)));
        float nm      = saturate(expFog * altW * 0.70) * nightMist;
        fog = max(fog, nm);
        float3 revoxNightMist = float3(0.0150, 0.0275, 0.0425);
        fogCol = lerp(fogCol, revoxNightMist, 0.78 * nightMist);
    }
    return lerp(radiance, fogCol, saturate(fog));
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
        uint skyVolRng = InitRng(px, g_FrameIndex ^ 0x9E3779B9u);
        bool skyAtlas = HasRealBlockAtlas();
        float3 skyVolBl = EvalVolumetricBlocklight(skyDir, 112.0, 1.0, skyAtlas, true, skyVolRng);
        float  skyVolL  = dot(skyVolBl, float3(0.2126, 0.7152, 0.0722));
        skyCol = skyCol * rcp(1.0 + skyVolL * 0.75) + skyVolBl;
        skyCol += EvalVolumetricSunScattering(skyDir, 96.0, 1.0, skyAtlas, true, skyVolRng);
        g_OutColor0[px] = float4((any(isnan(skyCol)) || any(isinf(skyCol))) ? 0.0 : clamp(skyCol, 0.0, 64.0), 0.0);
        g_OutRoughness[px] = 1.0; g_OutSpecHitDist[px] = 0.0; g_CurrReservoirs[pxIdx] = outRes;
        return;
    }
    if (isSky) {
        float3 skyDir = normalize(ReconstructRelPosTexel(px, (g_DepthInverted != 0u) ? 0.001 : 0.999));
        float3 skyCol = EvaluateSkyEx(skyDir, true, skySteps, sunsetW, cloudSss);
        uint skyVolRng = InitRng(px, g_FrameIndex ^ 0x9E3779B9u);
        bool skyAtlas = HasRealBlockAtlas();
        float3 skyVolBl = EvalVolumetricBlocklight(skyDir, 112.0, 1.0, skyAtlas, true, skyVolRng);
        float  skyVolL  = dot(skyVolBl, float3(0.2126, 0.7152, 0.0722));
        skyCol = skyCol * rcp(1.0 + skyVolL * 0.75) + skyVolBl;
        skyCol += EvalVolumetricSunScattering(skyDir, 96.0, 1.0, skyAtlas, true, skyVolRng);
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
    } else {
        outRough = roughness;
        float3 irrad = 0.0;
        float3 specRad = 0.0;
        if (isHand) {
            irrad = SampleWorldCacheProbe(g_CameraPos.xyz, N, skyVis);
            float3 sunDir = normalize(g_SunDir.xyz); float ndotl = saturate(dot(N, sunDir));
            if (ndotl > 0.001 && (g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
                float vis = (skyVis > 0.15) ? 1.0 : 0.0;
                irrad += g_SunRadiance.rgb * (ndotl * vis * ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z) * 0.85);
            }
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
            bool skyExposed = false;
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
                        vis = ((g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u && distToCam <= 128.0)
                            ? TraceTintedShadowVisibility(directOrigin, sunDir, sunTMin, 512.0, sunMask, hasAtlas)
                            : TraceShadowVisibility(directOrigin, sunDir, sunTMin, 512.0, sunMask, hasAtlas).xxx;
                    }
                    if (farLodW > 0.01) {
                        float ssVis = TraceScreenSpaceSunVis(relPos, sunDir, distToCam, rng);
                        vis = lerp(vis, ssVis.xxx, farLodW);
                    }
                    if (!isDynEntity && !isFoliage && ndotl > 0.14 && distToCam < 22.0 && max(vis.r, max(vis.g, vis.b)) > 0.05) {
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
            float3 blScale = max(g_BlocklightTint.rgb, float3(0.0, 0.0, 0.0)) * max(g_BlocklightTint.w, 0.0);
            uint dlQual = GetDirectLightQuality(); // 0=Fast(2+2), 1=Balanced(4+2), 2=Ultra(8+4)
            uint kTopCount  = (dlQual >= 2u) ? 8u : ((dlQual == 1u) ? 4u : 2u);
            uint kNearCount = (dlQual >= 2u) ? 4u : 2u;
            bool inGrid = false;
            bool cellOverflow = false;
            uint topIds[8]  = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
            uint nearIds[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
            uint risSlot = 0xFFFFFFFFu; float risWSum = 0.0, risTarget = 0.0, risM = 0.0; float3 risContrib = 0.0;
            uint risSlotB = 0xFFFFFFFFu; float risWSumB = 0.0, risTargetB = 0.0, risMB = 0.0; float3 risContribB = 0.0;
            if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
                int3 tc = int3(floor((directWorld - float3(g_LightGridOrigin)) * 0.125));
                if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
                    inGrid = true;
                    uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
                    float  bestSc[8]  = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
                    float3 bestC[8]   = { float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0) };
                    float  nearD2[4]  = { 196.0, 196.0, 196.0, 196.0 };
                    float3 nearC[4]   = { float3(0,0,0), float3(0,0,0), float3(0,0,0), float3(0,0,0) };
                    uint   lastTop    = kTopCount - 1u;
                    uint   lastNear   = kNearCount - 1u;
                    [loop] for (uint b = 0u; b < 2u; ++b) {
                        uint bOff = (b == 0u) ? 0u : 192u;
                        uint bCap = (b == 0u) ? 191u : 63u;
                        uint rawCell = g_LightGridIndices[cBase + bOff];
                        if (rawCell > bCap) cellOverflow = true;
                        uint nCell = min(rawCell, bCap);
                        [loop] for (uint k = 0u; k < nCell; ++k) {
                            uint lSlot = g_LightGridIndices[cBase + bOff + 1u + k];
                            if (lSlot >= g_EmissiveLightCount) continue;
                            EmissiveLight cl = g_EmissiveLights[lSlot];
                            if (cl.radius <= 0.0) continue;
                            float3 toL = cl.position - directWorld;
                            float d2 = dot(toL, toL);
                            if (d2 >= cl.radius * cl.radius) continue;
                            float ndlRaw = dot(N, toL);
                            if (ndlRaw <= 0.0) continue;
                            float invDist = rsqrt(max(d2, 1e-6));
                            float nl = saturate(ndlRaw * invDist);
                            float r2 = d2 * rcp(max(cl.radius * cl.radius, 0.25)); float win = saturate(1.0 - r2 * r2); float fall = (win * win) * rcp(d2 + 0.35);
                            float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * (fall * nl);
                            float sc = dot(max(contrib, float3(0.0, 0.0, 0.0)), float3(0.2126, 0.7152, 0.0722)); if (sc <= 1e-5) continue;
                            if (d2 < nearD2[lastNear]) {
                                nearD2[lastNear] = d2; nearIds[lastNear] = lSlot; nearC[lastNear] = contrib;
                                [loop] for (int ns = int(lastNear) - 1; ns >= 0; --ns) {
                                    if (nearD2[ns + 1] < nearD2[ns]) {
                                        float td = nearD2[ns]; nearD2[ns] = nearD2[ns + 1]; nearD2[ns + 1] = td;
                                        uint  ti = nearIds[ns]; nearIds[ns] = nearIds[ns + 1]; nearIds[ns + 1] = ti;
                                        float3 tc3 = nearC[ns]; nearC[ns] = nearC[ns + 1]; nearC[ns + 1] = tc3;
                                    } else { break; }
                                }
                            }
                            uint evSlot = lSlot; float evSc = sc; float3 evC = contrib;
                            if (sc > bestSc[lastTop]) {
                                evSlot = topIds[lastTop]; evSc = bestSc[lastTop]; evC = bestC[lastTop];
                                bestSc[lastTop] = sc; topIds[lastTop] = lSlot; bestC[lastTop] = contrib;
                                [loop] for (int s = int(lastTop) - 1; s >= 0; --s) {
                                    if (bestSc[s + 1] > bestSc[s]) {
                                        float ts = bestSc[s]; bestSc[s] = bestSc[s + 1]; bestSc[s + 1] = ts;
                                        uint ti = topIds[s]; topIds[s] = topIds[s + 1]; topIds[s + 1] = ti;
                                        float3 tc3 = bestC[s]; bestC[s] = bestC[s + 1]; bestC[s + 1] = tc3;
                                    } else { break; }
                                }
                            }
                            if (evSlot != 0xFFFFFFFFu && evSc > 0.0) {
                                // Stream evicted tail lights into TWO independent uncorrelated RIS reservoirs (A & B)
                                risWSum += evSc;
                                if (NextFloat(rng) * risWSum < evSc) { risSlot = evSlot; risTarget = evSc; risContrib = evC; }
                                risWSumB += evSc;
                                if (NextFloat(rng) * risWSumB < evSc) { risSlotB = evSlot; risTargetB = evSc; risContribB = evC; }
                            }
                        }
                    }
                    // Deduplicate nearIds against topIds & suppress RIS double-counting if risSlot is in nearIds
                    if (risSlot != 0xFFFFFFFFu && (risSlot == nearIds[0] || risSlot == nearIds[1] || risSlot == nearIds[2] || risSlot == nearIds[3])) {
                        risSlot = 0xFFFFFFFFu;
                    }
                    if (risSlotB != 0xFFFFFFFFu && (risSlotB == nearIds[0] || risSlotB == nearIds[1] || risSlotB == nearIds[2] || risSlotB == nearIds[3])) {
                        risSlotB = 0xFFFFFFFFu;
                    }
                    if (risSlot  != 0xFFFFFFFFu) risM  = 1.0;
                    if (risSlotB != 0xFFFFFFFFu && risWSumB > 0.015) risMB = 1.0;
                    uint totalDet = kTopCount + kNearCount;
                    [loop] for (uint m = 0u; m < totalDet; ++m) {
                        uint   lSlot = (m < kTopCount) ? topIds[m] : nearIds[m - kTopCount];
                        float3 lC    = (m < kTopCount) ? bestC[m]  : nearC[m - kTopCount];
                        if (lSlot == 0xFFFFFFFFu) {
                            if (m < kTopCount) { m = kTopCount - 1u; continue; }
                            break;
                        }
                        if (m >= kTopCount) {
                            bool dupTop = false;
                            [loop] for (uint ti = 0u; ti < kTopCount; ++ti) { if (lSlot == topIds[ti]) { dupTop = true; break; } }
                            if (dupTop) continue;
                        }
                        EmissiveLight cl = g_EmissiveLights[lSlot];
                        float3 toL = cl.position - directWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                        float area = (((cl.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, L) * 3.0);
                        float3 jOff = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * area;
                        jOff -= geoN * min(dot(jOff, geoN), 0.0);
                        float3 toS = (cl.position + jOff) - directWorld;
                        float sDist = length(toS);
                        float3 vis = TraceEmitterVisPT(cl, directOrigin, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasAtlas, (m == 0u && distToCam <= 36.0), entMask);
                        irrad += lC * vis;
                        // Direct blocklight GGX specular highlight (reuses traced vis, zero extra rays).
                        // Glossy blocks get full physical GGX; satin-matte stone/wood (0.46..0.78) gets a crisp sheen, while rough wool/sand/concrete (>0.80) stays matte.
                        if (roughness < 0.82 && max(vis.r, max(vis.g, vis.b)) > 0.01) {
                            float3 H = normalize(V + L);
                            float ndh = saturate(dot(N, H));
                            bool isMatte = (roughness >= 0.46);
                            float specR = isMatte ? (roughness * 0.50) : roughness;
                            float a = max(specR * specR, 0.018);
                            float a2 = a * a;
                            float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                            float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                            float3 F = F_Schlick(saturate(dot(V, H)), isMatte ? float3(0.045, 0.045, 0.045) : F0);
                            float albL = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                            float roughFade = 1.0 - smoothstep(0.66, 0.82, roughness);
                            float matteGain = isMatte ? (0.38 * smoothstep(0.05, 0.32, albL) * roughFade) : 0.36;
                            specRad += min(F * (D * matteGain), float3(2.8, 2.8, 2.8)) * lC * vis;
                        }
                    }
                }
            }
            if (!inGrid || cellOverflow) {
                uint treeN = inGrid ? 4u : 6u;
                float treeWSum = 0.0; uint tSlot = 0xFFFFFFFFu; float tTarget = 0.0; float3 tContrib = 0.0;
                [loop] for (uint c = 0u; c < treeN; ++c) {
                    uint cSlot; float cPdf;
                    if (SampleLightTreePT(directWorld, N, rng, cSlot, cPdf)) {
                        if (inGrid && (cSlot == topIds[0] || cSlot == topIds[1] || cSlot == topIds[2] || cSlot == topIds[3] || cSlot == topIds[4] || cSlot == topIds[5] || cSlot == topIds[6] || cSlot == topIds[7] || cSlot == nearIds[0] || cSlot == nearIds[1] || cSlot == nearIds[2] || cSlot == nearIds[3])) continue;
                        EmissiveLight cl = g_EmissiveLights[cSlot];
                        if (cl.radius > 0.0) {
                            float3 toL = cl.position - directWorld; float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                            if (dist < cl.radius) {
                                float3 L = toL / dist; float nl = saturate(dot(N, L));
                                if (nl > 0.001) {
                                    float r2 = (dist / max(cl.radius, 0.5)); r2 *= r2; float win = saturate(1.0 - r2 * r2);
                                    float3 contrib = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) / (d2 + 0.35) * nl);
                                    float pHat = dot(contrib, float3(0.2126, 0.7152, 0.0722)), w = pHat / max(cPdf, 1e-6);
                                    treeWSum += w;
                                    if (w > 0.0 && NextFloat(rng) * treeWSum < w) { tSlot = cSlot; tTarget = pHat; tContrib = contrib; }
                                }
                            }
                        }
                    }
                }
                if (tSlot != 0xFFFFFFFFu && tTarget > 1e-6) {
                    float tw = treeWSum * rcp(float(treeN));
                    risWSum += tw; risM += 1.0;
                    if (NextFloat(rng) * risWSum < tw) { risSlot = tSlot; risTarget = tTarget; risContrib = tContrib; }
                }
            }
            // Uncorrelated 2-Sample Visibility-Tested ReSTIR DI (DLSS-RR friendly: ZERO spatial blob-copying!):
            // Large multi-pixel spatial reuse creates correlated shadow patches on 72-lantern ceilings that DLSS-RR
            // sharpens into shifting zigzag polygons. Using 2 independent per-pixel RIS draws + tight temporal-only
            // reuse (M <= 6, exact reprojected pixel only) gives pure uncorrelated Monte Carlo that DLSS-RR denoises
            // into silky-smooth soft area-light shadows with ZERO drifting polygons or spherical cutoffs.
            float3 initVis = float3(0.0, 0.0, 0.0);
            if (risSlot != 0xFFFFFFFFu && risTarget > 1e-6 && risM > 0.0) {
                EmissiveLight lInit = g_EmissiveLights[risSlot];
                float3 toL = lInit.position - directWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float area = (((lInit.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, L) * 3.0);
                float3 jOff = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * area;
                jOff -= geoN * min(dot(jOff, geoN), 0.0);
                float3 toS = (lInit.position + jOff) - directWorld;
                float sDist = length(toS);
                initVis = TraceEmitterVisPT(lInit, directOrigin, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasAtlas, false, entMask);
                if (max(initVis.r, max(initVis.g, initVis.b)) <= 0.01) {
                    risWSum = 0.0; risSlot = 0xFFFFFFFFu; risTarget = 0.0; risContrib = 0.0;
                }
            }
            // Tight temporal-only reuse (exact reprojected pixel t=0 only, M <= 6 -> zero spatial blotches!)
            bool pickedFromReuse = false;
            if (g_EmissiveLightCount > 0u) {
                float4 prevClip = mul(float4(worldPos - g_PrevCameraPos.xyz, 1.0), g_PrevViewProj);
                if (prevClip.w > 1e-4) {
                    float2 prevUv = (prevClip.xy / prevClip.w) * 0.5 + 0.5;
                    if (all(prevUv >= 0.0) && all(prevUv < 1.0)) {
                        int2 qPx = clamp(int2(prevUv * float2(g_RenderSize)), int2(0, 0), int2(g_RenderSize) - 1);
                        DIReservoir prevR = g_PrevReservoirs[uint(qPx.y) * g_RenderSize.x + uint(qPx.x)];
                        bool inDet = (prevR.lightIndex == topIds[0] || prevR.lightIndex == topIds[1] || prevR.lightIndex == topIds[2] || prevR.lightIndex == topIds[3] || prevR.lightIndex == topIds[4] || prevR.lightIndex == topIds[5] || prevR.lightIndex == topIds[6] || prevR.lightIndex == topIds[7] || prevR.lightIndex == nearIds[0] || prevR.lightIndex == nearIds[1] || prevR.lightIndex == nearIds[2] || prevR.lightIndex == nearIds[3]);
                        float3 dHit = prevR.hitPos - directWorld;
                        float planeTol = max(0.06, distToCam * 0.010);
                        float hitTolSq = max(0.25, distToCam * distToCam * 0.0014);
                        if (!inDet && prevR.lightIndex < g_EmissiveLightCount && prevR.M > 0.0 && prevR.weightSum > 0.0 && prevR.targetPdf > 1e-6 && dot(dHit, dHit) < hitTolSq && abs(dot(dHit, geoN)) < planeTol) {
                            EmissiveLight pl = g_EmissiveLights[prevR.lightIndex];
                            if (pl.radius > 0.0) {
                                float3 toL = pl.position - directWorld; float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                                if (dist < pl.radius) {
                                    float3 L = toL / dist; float nl = saturate(dot(N, L));
                                    if (nl > 0.001) {
                                        float r2 = (dist / max(pl.radius, 0.5)); r2 *= r2; float win = saturate(1.0 - r2 * r2);
                                        float3 pContrib = (pl.radiance * blScale * GetBlocklightGroupScale(pl.blockTypeId)) * ((win * win) / (d2 + 0.35) * nl);
                                        float pHat = dot(pContrib, float3(0.2126, 0.7152, 0.0722));
                                        if (pHat > 0.0005) {
                                            float prevM = min(prevR.M, 5.0);
                                            float prevAvgW = min(prevR.weightSum * rcp(max(prevR.M * prevR.targetPdf, 1e-6)), 10.0);
                                            float prevW = pHat * prevAvgW * prevM;
                                            risWSum += prevW; risM += prevM;
                                            if (NextFloat(rng) * risWSum < prevW) {
                                                risSlot = prevR.lightIndex; risTarget = pHat; risContrib = pContrib;
                                                pickedFromReuse = true;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            float tailFade = saturate(1.0 - max(distToCam - 220.0, 0.0) * 0.012);
            float3 tailA = 0.0;
            bool   hasTailA = (risSlot != 0xFFFFFFFFu && risTarget > 1e-6 && risM > 0.0);
            bool   hasTailB = (risSlotB != 0xFFFFFFFFu && risTargetB > 1e-6 && risMB > 0.0);
            float  tailScale = (hasTailA && hasTailB) ? 0.5 : 1.0;
            if (hasTailA) {
                EmissiveLight l = g_EmissiveLights[risSlot];
                float3 toL = l.position - directWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float3 vis = initVis;
                if (pickedFromReuse) {
                    float area = (((l.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, L) * 3.0);
                    float3 jOff = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * area;
                    jOff -= geoN * min(dot(jOff, geoN), 0.0);
                    float3 toS = (l.position + jOff) - directWorld;
                    float sDist = length(toS);
                    vis = TraceEmitterVisPT(l, directOrigin, (sDist > 1e-4) ? (toS / sDist) : L, sDist, hasAtlas, false, entMask);
                }
                if (max(vis.r, max(vis.g, vis.b)) > 0.01) {
                    float tailMult = min(risWSum * rcp(max(risM * risTarget, 1e-6)), 10.0);
                    tailA = min(risContrib * (vis * tailMult * tailFade), float3(5.0, 5.0, 5.0));
                    irrad += tailA * tailScale;
                    if (roughness < 0.82) {
                        float3 H = normalize(V + L); float ndh = saturate(dot(N, H));
                        bool isMatte = (roughness >= 0.46); float specR = isMatte ? (roughness * 0.50) : roughness;
                        float a = max(specR * specR, 0.018); float a2 = a * a; float dn = ndh * ndh * (a2 - 1.0) + 1.0;
                        float D = a2 * rcp(3.14159265 * dn * dn + 1e-5);
                        float3 F = F_Schlick(saturate(dot(V, H)), isMatte ? float3(0.045, 0.045, 0.045) : F0);
                        float albL = dot(albedo, float3(0.2126, 0.7152, 0.0722));
                        float matteGain = isMatte ? (0.38 * smoothstep(0.05, 0.32, albL) * (1.0 - smoothstep(0.66, 0.82, roughness))) : 0.36;
                        specRad += min(F * (D * matteGain), float3(2.8, 2.8, 2.8)) * (tailA * tailScale);
                    }
                    outRes.lightIndex = risSlot; outRes.targetPdf = risTarget; outRes.weightSum = min(risWSum, risM * risTarget * 10.0); outRes.M = min(risM, 6.0); outRes.hitPos = directWorld; outRes.rngState = rng;
                }
            }
            // Second independent uncorrelated RIS tail ray (breaks any temporal correlation on 72-lantern ceilings!)
            if (hasTailB) {
                EmissiveLight lB = g_EmissiveLights[risSlotB];
                float3 toLB = lB.position - directWorld; float distB = length(toLB); float3 LB = toLB * rcp(max(distB, 1e-5));
                float areaB = (((lB.blockTypeId & 0x80000000u) != 0u) ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(N, LB) * 3.0);
                float3 jOffB = (float3(NextFloat(rng), NextFloat(rng), NextFloat(rng)) - 0.5) * areaB;
                jOffB -= geoN * min(dot(jOffB, geoN), 0.0);
                float3 toSB = (lB.position + jOffB) - directWorld;
                float sDistB = length(toSB);
                float3 visB = TraceEmitterVisPT(lB, directOrigin, (sDistB > 1e-4) ? (toSB / sDistB) : LB, sDistB, hasAtlas, false, entMask);
                if (max(visB.r, max(visB.g, visB.b)) > 0.01) {
                    float tailMultB = min(risWSumB * rcp(max(risMB * risTargetB, 1e-6)), 10.0);
                    float3 tailB = min(risContribB * (visB * tailMultB * tailFade), float3(5.0, 5.0, 5.0));
                    irrad += tailB * tailScale;
                    if (outRes.lightIndex == 0xFFFFFFFFu) {
                        outRes.lightIndex = risSlotB; outRes.targetPdf = risTargetB; outRes.weightSum = min(risWSumB, risMB * risTargetB * 10.0); outRes.M = 1.0; outRes.hitPos = directWorld; outRes.rngState = rng;
                    }
                }
            }
            float3 stochIrr = 0.0;
            // Distant Terrain LOD GI Fallback (> 104m): smoothly transition from short-range TLAS GI to analytic sky-hemisphere
            // + ground-bounce irradiance so mountains/forests beyond the 128m TLAS edge stay smoothly lit day & night.
            float farGiW = smoothstep(104.0, 144.0, distToCam);
            if (farGiW < 0.99) {
                float3 bDir = SampleCosineHemisphere(NextFloat2(rng), N);
                if (dot(bDir, geoN) < 0.04) bDir = SampleCosineHemisphere(NextFloat2(rng), geoN);
                HitInfo giHit;
                float giMaxT = (distToCam <= 64.0) ? 64.0 : 40.0;
                if (TraceClosestHit(rayOrigin, bDir, 0.002, giMaxT, RAY_MASK_OPAQUE | entMask, hasAtlas, giHit)) {
                    float3 hWorld = g_CameraPos.xyz + giHit.worldPos;
                    float3 jWorld = hWorld + TangentJitter(giHit.worldNormal, rng, 0.035);
                    uint hSlot = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(jWorld, giHit.worldNormal, 2u), g_TableMask, 12u);
                    uint hAge = (hSlot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[hSlot].age16_lastFrame16) : 0u;
                    float3 hIrr;
                    if (hAge >= 6u) {
                        hIrr = UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5);
                    } else {
                        float3 coldIrr = EstimateColdHitIrradiance(hWorld, giHit.worldNormal, blScale, hasAtlas);
                        hIrr = (hAge > 0u) ? lerp(coldIrr, UnpackRGB9E5(g_TexelCache[hSlot].historyRGB9E5), float(hAge) * (1.0 / 6.0)) : coldIrr;
                    }
                    hIrr = min(hIrr, float3(5.5, 5.5, 5.5));
                    float bLuma = dot(giHit.albedo, float3(0.2126, 0.7152, 0.0722));
                    // Preserve 92% of physical diffuse albedo chroma for vivid copper/terracotta/wood GI bounce
                    float3 bounceAlb = lerp(bLuma.xxx, giHit.albedo, 0.92);
                    stochIrr += min((bounceAlb * hIrr + DecodeHitEmissive(giHit.instanceFlags) * 0.12) * clamp(g_MaterialParams.w, 0.0, 2.5), float3(3.6, 3.6, 3.6)) * (1.0 - farGiW);
                } else {
                    skyExposed = true;
                    stochIrr += min(EvaluateSkyNoCloudsEx(bDir, 0.0, g_SkyCloudParams.y), float3(4.5, 4.5, 4.5)) * (1.0 - farGiW);
                }
            }
            if (farGiW > 0.01) {
                float hemiUp = saturate(N.y * 0.5 + 0.5);
                float3 skyUp = EvaluateSkyNoCloudsEx(normalize(float3(N.x * 0.35, max(N.y, 0.25), N.z * 0.35)), 0.0, g_SkyCloudParams.y);
                float3 skyHor = EvaluateSkyNoCloudsEx(normalize(float3(N.x, 0.05, N.z)), 0.0, g_SkyCloudParams.y);
                float3 farAmb = lerp(skyHor * 0.32, skyUp * 0.72 + skyHor * 0.28, hemiUp);
                stochIrr += farAmb * farGiW;
                if (N.y > -0.15) skyExposed = true;
            }
            uint packedSlot = g_InTexelSlot.Load(int3(px, 0));
            uint slot = UnpackSlotIndex(packedSlot);
            uint slotAge = (slot != TEXEL_SLOT_INVALID) ? UnpackAge(g_TexelCache[slot].age16_lastFrame16) : 0u;
            skyVis = (slotAge > 0u) ? UnpackSkyVis(g_TexelCache[slot].age16_lastFrame16) : (skyExposed ? 1.0 : 0.0);
            if (farGiW > 0.01) skyVis = max(skyVis, farGiW * saturate(N.y * 0.5 + 0.65));
            if (slotAge >= 4u) {
                float cLum = dot(UnpackRGB9E5(g_TexelCache[slot].historyRGB9E5), float3(0.2126, 0.7152, 0.0722));
                float sLum = dot(stochIrr, float3(0.2126, 0.7152, 0.0722));
                float boilCap = max(cLum * 1.8 + 0.65, 2.0);
                if (sLum > boilCap) stochIrr *= (boilCap + (sLum - boilCap) * 0.20) * rcp(max(sLum, 1e-4));
            }
            irrad += stochIrr;
            if ((g_CacheFlags & TEXEL_CACHE_FLAG_BAYER_BLEND) != 0u) {
                irrad = ApplyTexelLockedBayerLightingCrush(irrad, directWorld, geoN, 0u, px, distToCam);
            }
            // 16x16 texel-snapped view vector & origin for specular highlights + glossy GGX reflections
            float3 snapRel  = directWorld - g_CameraPos.xyz;
            float3 V_spec   = (dot(snapRel, snapRel) > 1e-6) ? normalize(-snapRel) : V;
            if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4 && skyExposed && roughness < 0.82) {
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
            uint reflQ = GetReflectionQuality();
            float reflMaxDist = (reflQ >= 2u) ? 72.0 : ((reflQ == 1u) ? 48.0 : 0.0);
            float reflActive  = 0.0;
            if (reflMaxDist > 0.0 && roughness < 0.46 && distToCam <= reflMaxDist) {
                float3 H = (roughness <= 0.04) ? N : SampleGGXVNDF(V_spec, N, roughness, NextFloat2(rng)), L = reflect(-V_spec, H);
                float fadeR = saturate((0.46 - roughness) / 0.14);
                reflActive = fadeR;
                if (dot(N, L) > 0.001 && dot(geoN, L) > 0.01) {
                    float3 F = F_Schlick(max(dot(V_spec, H), 0.0), max(F0, float3(0.06, 0.06, 0.06)));
                    HitInfo hit;
                    if (TraceClosestHit(directOrigin, L, 0.01, reflMaxDist, RAY_MASK_OPAQUE | RAY_MASK_CUTOUT | entMask, hasAtlas, hit)) {
                        float hSky; specRad += F * (hit.albedo * LookupCacheAtWorldHit(g_CameraPos.xyz + hit.worldPos, hit.worldNormal, length(hit.worldPos), hSky) + DecodeHitEmissive(hit.instanceFlags)) * fadeR;
                        outHitDist = hit.t;
                    } else { specRad += F * EvaluateSkyEx(L, true, skySteps, sunsetW, cloudSss) * fadeR; outHitDist = reflMaxDist; }
                }
            }
            // Physically-based metallic diffuse energy conservation:
            // Metals (F0 >= 0.22: copper, iron, gold) suppress diffuse kD proportionally to active glossy reflection
            // so total reflected energy stays <= 100% and copper NEVER glows like an emissive block in dim rooms!
            float  f0Peak = max(F0.r, max(F0.g, F0.b));
            float  metalW = smoothstep(0.18, 0.30, f0Peak);
            float3 kD     = lerp(float3(1.0, 1.0, 1.0) - F0 * (0.45 * reflActive),
                                 lerp(float3(1.0, 1.0, 1.0), float3(0.26, 0.26, 0.26), reflActive),
                                 metalW);
            irrad *= kD;
        }
        radiance = albedo * irrad + specRad + emissive;
        if (!isHand) radiance = ApplyOutdoorFog(radiance, worldPos, distToCam, skyVis);
    }

    if (!isHand) {
        uint volRng = InitRng(px, g_FrameIndex ^ 0x9E3779B9u);
        float3 volBl = EvalVolumetricBlocklight(-V, distToCam, skyVis, hasAtlas, false, volRng);
        float  volBlL = dot(volBl, float3(0.2126, 0.7152, 0.0722));
        // Subtle Revox coloredLightFog contrast softening so volumetric mist reads as airy haze, not neon
        radiance = radiance * rcp(1.0 + volBlL * 0.75) + volBl;
        radiance += EvalVolumetricSunScattering(-V, distToCam, skyVis, hasAtlas, false, volRng);
    }
    g_OutColor0[px] = float4((any(or(isnan(radiance), isinf(radiance)))) ? float3(0.0, 0.0, 0.0) : clamp(radiance, 0.0, 64.0), 1.0);
    g_OutRoughness[px] = outRough; g_OutSpecHitDist[px] = outHitDist;

    g_CurrReservoirs[pxIdx] = outRes;
}
