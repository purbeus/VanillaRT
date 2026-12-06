// VanillaRT Native-Res Translucent Composite (cs_6_5): Revox Textured Glass & Context-Aware Water
#include "texel_key.hlsli"
#include "ray_helpers.hlsli"
#include "sky.hlsli"

float3 F_SchlickT(float cosT, float3 f0) {
    float x = saturate(1.0 - cosT); float x2 = x * x;
    return f0 + (1.0 - f0) * (x2 * x2 * x);
}
float3 DecodeHitEmitT(uint instFlags) {
    uint m = (instFlags >> 8u) & 0xFFu;
    if (m == 15u) return float3(2.4, 3.3, 3.4);
    if (m == 16u) return float3(3.4, 1.9, 0.85);
    return float3(0, 0, 0);
}
float EvalProcTexelT(float3 wPos, float3 N) {
    uint face = DominantFaceIndex(N); int3 bp; float2 uv;
    FacePlaneCoords(wPos, face, bp, uv);
    int2 cell = clamp(int2(floor(uv * 16.0)), int2(0, 0), int2(15, 15));
    uint h = uint(bp.x * 73856093) ^ uint(bp.y * 19349663) ^ uint(bp.z * 83492791) ^ (face * 2654435761u) ^ (uint(cell.x) * 374761393u) ^ (uint(cell.y) * 668265263u);
    h = (h ^ (h >> 13u)) * 1274126177u;
    float g = float((h ^ (h >> 16u)) & 255u) * (1.0 / 255.0);
    float e = (cell.x == 0 
||
 cell.x == 15 
||
 cell.y == 0 
||
 cell.y == 15) ? 0.93 : 1.0;
    return (0.90 + g * 0.20) * e;
}
float3 ProbeSharcT(float3 wPos, float3 N, out float outSkyVis) {
    float3 T = normalize(cross((abs(N.y) < 0.99) ? float3(0, 1, 0) : float3(1, 0, 0), N));
    float3 B = cross(N, T);
    static const float2 kJ[4] = { float2(-0.14,-0.14), float2(0.14,-0.14), float2(-0.14,0.14), float2(0.14,0.14) };
    float3 sum = 0.0; float skyS = 0.0; float w = 0.0;
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        uint s = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(wPos + T * kJ[i].x + B * kJ[i].y, N, 2u), g_TableMask, 8u);
        if (s != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[s].age16_lastFrame16) > 0u) {
            sum += min(UnpackRGB9E5(g_TexelCache[s].historyRGB9E5), float3(4.0, 4.0, 4.0));
            skyS += UnpackSkyVis(g_TexelCache[s].age16_lastFrame16);
            w += 1.0;
        }
    }
    float hSky = saturate(N.y * 0.5 + 0.5);
    outSkyVis = (w > 0.0) ? (skyS * rcp(w)) : (hSky * 0.35);
    float3 skyAmb = lerp(g_SkyHorizon.rgb * 0.14, g_SkyZenith.rgb * 0.24 + g_SkyHorizon.rgb * 0.14, hSky) * (0.25 + 0.75 * outSkyVis);
    return (w > 0.0) ? max(sum * rcp(w), skyAmb) : skyAmb;
}
float3 ShadeReflHitT(float3 hitWorld, float3 hitN, float hitDist, bool hasAtlas, out float outSkyVis) {
    float3 hitRel = (hitWorld - g_CameraPos.xyz) + hitN * max(0.03, hitDist * 0.0012);
    float3 irrad = 0.0; float sunVis = 0.0;
    if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
        float3 sunDir = normalize(g_SunDir.xyz); float ndl = saturate(dot(hitN, sunDir));
        if (ndl > 0.001) {
            float cS = (g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z;
            sunVis = TraceShadowVisibility(hitRel, sunDir, 0.02, 256.0, RAY_MASK_OPAQUE 
|
 RAY_MASK_CUTOUT 
|
 RAY_MASK_ENTITY, hasAtlas);
            irrad += g_SunRadiance.rgb * (ndl * sunVis * cS);
        }
    }
    if (g_LightGridCellSize == 8u && g_LightGridIndexCount == 32768u && g_EmissiveLightCount > 0u) {
        int3 tc = int3(floor((hitWorld - float3(g_LightGridOrigin)) * 0.125));
        if (all(tc >= 0) && all(tc < int3(32, 32, 32))) {
            uint cBase = (uint(tc.z) * 1024u + uint(tc.y) * 32u + uint(tc.x)) * 256u;
            float3 blScale = g_BlocklightTint.rgb * g_BlocklightTint.w;
            uint bestId[3] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
            float bestSc[3] = { 0.0, 0.0, 0.0 };
            float3 bestC[3] = { float3(0,0,0), float3(0,0,0), float3(0,0,0) };
            [loop] for (uint b = 0u; b < 2u; ++b) {
                uint bOff = (b == 0u) ? 0u : 192u; uint bCap = (b == 0u) ? 191u : 63u; uint nCell = min(g_LightGridIndices[cBase + bOff], bCap);
                [loop] for (uint k = 0u; k < nCell; ++k) {
                    uint lSlot = g_LightGridIndices[cBase + bOff + 1u + k];
                    if (lSlot >= g_EmissiveLightCount) continue;
                    EmissiveLight cl = g_EmissiveLights[lSlot]; if (cl.radius <= 0.0) continue;
                    float3 toL = cl.position - hitWorld; float d2 = dot(toL, toL), dist = sqrt(max(d2, 1e-6));
                    if (dist >= cl.radius) continue;
                    float nl = saturate(dot(hitN, toL / dist)); if (nl <= 0.001) continue;
                    float r2 = dist / max(cl.radius, 0.5); r2 *= r2; float win = saturate(1.0 - r2 * r2);
                    float3 c = (cl.radiance * blScale * GetBlocklightGroupScale(cl.blockTypeId)) * ((win * win) * rcp(d2 + 0.35) * nl);
                    float sc = dot(c, float3(0.2126, 0.7152, 0.0722));
                    if (sc > 0.004 && sc > bestSc[2]) {
                        bestSc[2] = sc; bestId[2] = lSlot; bestC[2] = c;
                        [unroll] for (int s = 1; s >= 0; --s) {
                            if (bestSc[s + 1] > bestSc[s]) {
                                float ts = bestSc[s]; bestSc[s] = bestSc[s + 1]; bestSc[s + 1] = ts;
                                uint ti = bestId[s]; bestId[s] = bestId[s + 1]; bestId[s + 1] = ti;
                                float3 tc3 = bestC[s]; bestC[s] = bestC[s + 1]; bestC[s + 1] = tc3;
                            }
                        }
                    }
                }
            }
            [loop] for (uint m = 0u; m < 3u; ++m) {
                uint lSlot = bestId[m]; if (lSlot == 0xFFFFFFFFu) break;
                EmissiveLight cl = g_EmissiveLights[lSlot];
                float3 toL = cl.position - hitWorld; float dist = length(toL); float3 L = toL * rcp(max(dist, 1e-5));
                float clr = ((cl.blockTypeId & 0x80000000u) != 0u) ? 0.55 : 0.18;
                float vis = (dist <= clr + 0.05) ? 1.0 : TraceShadowVisibility(hitRel, L, 0.01, max(dist - clr, 0.02), RAY_MASK_OPAQUE 
|
 RAY_MASK_CUTOUT 
|
 RAY_MASK_ENTITY, hasAtlas);
                irrad += bestC[m] * vis;
            }
        }
    }
    float pSky; float3 sharc = ProbeSharcT(hitWorld, hitN, pSky);
    outSkyVis = max(sunVis, pSky);
    return irrad + sharc * 0.45 + float3(0.020, 0.018, 0.016);
}
float3 ApplyFogT(float3 col, float3 wPos, float dist, float skyVis) {
    float outdoor = saturate(skyVis * 1.35);
    if (outdoor <= 0.01) return col;
    float3 fogCol = lerp(g_SkyHorizon.rgb * 0.92, g_SkyZenith.rgb * 0.45 + g_SkyHorizon.rgb * 0.65, 0.25);
    float fogF = 0.0;
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_DIST_FOG) != 0u) {
        float d = max(dist - g_FogParams.x, 0.0);
        fogF = max(fogF, (1.0 - exp(-d * g_FogParams.y)) * 0.78);
    }
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_GROUND_FOG) != 0u) {
        float d = max(dist - g_FogParams.z, 0.0);
        float hW = exp(-max(wPos.y - 62.0, 0.0) * 0.075);
        fogF = max(fogF, (1.0 - exp(-d * g_FogParams.w * hW)) * 0.65);
    }
    return lerp(col, fogCol, saturate(fogF * outdoor));
}
float3 ReconstructOutRelPos(uint2 px, float depth) {
    float2 uv = (float2(px) + 0.5) / float2(g_OutputSize);
    float2 ndc = float2(uv.x * 2.0 - 1.0, uv.y * 2.0 - 1.0);
    float4 h = mul(float4(ndc, depth, 1.0), g_InvViewProj);
    return h.xyz * ((abs(h.w) > 1e-6) ? rcp(h.w) : 1.0);
}
[numthreads(8, 8, 1)]
void CSTranslucent(uint3 dtid : SV_DispatchThreadID) {
    uint2 px = dtid.xy;
    if (px.x >= g_OutputSize.x 
||
 px.y >= g_OutputSize.y) return;
    float4 c7 = g_Colortex2.Load(int3(px, 0));
    if (WaveActiveAllTrue(c7.a < 0.12)) return;
    if (c7.a < 0.12) return;
    float4 c6 = g_Colortex1.Load(int3(px, 0));
    float3 albedo = c6.rgb; float alpha = c6.a;
    float3 rawN = c7.rgb * 2.0 - 1.0;
    float nLenSq = dot(rawN, rawN);
    float3 N = (nLenSq > 1e-5) ? (rawN * rsqrt(nLenSq)) : float3(0, 1, 0);
    float transDepth = g_DepthTex0.Load(int3(px, 0));
    float opqDepth = g_Colortex3.Load(int3(px, 0)).r;
    float3 relPos = ReconstructOutRelPos(px, transDepth);
    float distToCam = length(relPos);
    float3 V = -relPos * rcp(max(distToCam, 1e-5));
    float3 worldPos = g_CameraPos.xyz + relPos;
    bool opqIsSky = (g_DepthInverted != 0u) ? (opqDepth <= 1e-5) : (opqDepth >= 0.99999);
    float opqDist = opqIsSky ? 128.0 : length(ReconstructOutRelPos(px, opqDepth));
    float3 behindCol = max(g_OutColor0[px].rgb, 0.0);
    bool hasAtlas = HasRealBlockAtlas();
    float skySteps = ((g_CacheFlags & TEXEL_CACHE_FLAG_STEPPED_SKY) != 0u) ? g_SkyCloudParams.x : 0.0;
    float sunsetW = g_SkyCloudParams.y, cloudSss = g_SkyCloudParams.w;
    float3 radiance = behindCol;
    if (c7.a > 0.5) {
        float3 gN = (dot(N, V) < 0.0) ? -N : N;
        float ndotv = max(dot(gN, V), 0.001);
        float3 F = F_SchlickT(ndotv, float3(0.04, 0.04, 0.04));
        float3 R = reflect(-V, gN), reflCol = 0.0; float rSky = 0.0;
        HitInfo rHit;
        if (TraceClosestHit(relPos + gN * 0.03, R, 0.01, 64.0, RAY_MASK_OPAQUE 
|
 RAY_MASK_CUTOUT 
|
 RAY_MASK_ENTITY, hasAtlas, rHit)) {
            float3 rw = g_CameraPos.xyz + rHit.worldPos;
            float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProcTexelT(rw, rHit.worldNormal));
            reflCol = rAlb * ShadeReflHitT(rw, rHit.worldNormal, length(rHit.worldPos), hasAtlas, rSky) + DecodeHitEmitT(rHit.instanceFlags);
        } else { reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); rSky = 0.90; }
        float pSky; float3 pIrr = max(ProbeSharcT(worldPos, gN, pSky), float3(0.06, 0.055, 0.05));
        float skyVis = max(rSky, pSky);
        float glassOpac = saturate(alpha * g_MaterialParams.z);
        float isTinted = smoothstep(0.08, 0.24, alpha);
        float frameW = smoothstep(0.68, 0.92, alpha);
        float3 tint = lerp(float3(1, 1, 1), saturate(albedo * 1.45 + 0.14), saturate(glassOpac * 0.85) * isTinted);
        float3 transBody = behindCol * tint + (albedo * pIrr) * (glassOpac * isTinted * 0.14);
        float3 glassCol = lerp(transBody, albedo * pIrr, frameW * 0.78);
        radiance = ApplyFogT(glassCol * (1.0 - F) + reflCol * F, worldPos, distToCam, skyVis);
    } else {
        float3 wN = (dot(N, V) < 0.0) ? -N : N;
        float ndotv = max(dot(wN, V), 0.001);
        float3 F = F_SchlickT(ndotv, float3(0.02, 0.02, 0.02)) * saturate(g_MaterialParams.y);
        float3 R = reflect(-V, wN), reflCol = 0.0; float rSky = 0.0;
        HitInfo rHit;
        if (TraceClosestHit(relPos + wN * 0.03, R, 0.01, 96.0, RAY_MASK_OPAQUE 
|
 RAY_MASK_CUTOUT 
|
 RAY_MASK_ENTITY, hasAtlas, rHit)) {
            float3 rw = g_CameraPos.xyz + rHit.worldPos;
            float3 rAlb = hasAtlas ? rHit.albedo : (rHit.albedo * EvalProcTexelT(rw, rHit.worldNormal));
            reflCol = rAlb * ShadeReflHitT(rw, rHit.worldNormal, length(rHit.worldPos), hasAtlas, rSky) + DecodeHitEmitT(rHit.instanceFlags);
        } else { reflCol = EvaluateSkyEx(R, true, skySteps, sunsetW, cloudSss); rSky = 0.95; }
        if ((g_SunRadiance.r + g_SunRadiance.g + g_SunRadiance.b) > 1e-4) {
            float glint = pow(saturate(dot(wN, normalize(V + normalize(g_SunDir.xyz)))), 180.0) * ((g_SunRadiance.w < 0.0) ? g_BlocklightGroupScale1.w : g_BlocklightGroupScale1.z);
            reflCol += g_SunRadiance.rgb * (glint * 1.8);
        }
        float waterThick = opqIsSky ? 24.0 : max(opqDist - distToCam, 0.0);
        int2 refrOff = int2(round(wN.xz * (14.0 * saturate(waterThick * 0.5) * rcp(max(distToCam * 0.35, 1.0)))));
        int2 refrPx = clamp(int2(px) + refrOff, int2(0, 0), int2(g_OutputSize) - 1);
        float refrOpqD = g_Colortex3.Load(int3(refrPx, 0)).r;
        bool refrBehind = (g_DepthInverted != 0u) ? (refrOpqD <= transDepth) : (refrOpqD >= transDepth);
        float3 bedCol = refrBehind ? max(g_OutColor0[refrPx].rgb, 0.0) : behindCol;
        float clarity = clamp(g_MaterialParams.x, 0.25, 2.5);
        float daySun = saturate(g_SunRadiance.w * 3.5 + 0.15);
        float pSky; float3 surfIrr = ProbeSharcT(worldPos, wN, pSky);
        float outdoorCtx = saturate(max(rSky, pSky));
        float3 sigmaT = float3(0.95, 0.44, 0.30) * rcp(clarity) * lerp(0.70, 1.15, outdoorCtx);
        float3 absorb = exp(-waterThick * sigmaT);
        float3 deepTint = lerp(float3(0.012, 0.032, 0.046), float3(0.022, 0.072, 0.095), daySun);
        float3 bodyLight = (g_SkyHorizon.rgb * 0.35 + g_SkyZenith.rgb * 0.45 + g_SunRadiance.rgb * (0.28 * daySun)) * outdoorCtx + surfIrr * 0.24;
        float3 inScatter = deepTint * max(bodyLight, float3(0.015, 0.020, 0.025));
        float3 transCol = bedCol * absorb + inScatter * (1.0 - absorb);
        float omv = 1.0 - ndotv; float omv2 = omv * omv;
        float reflW = saturate(F.r + (omv2 * omv2) * 0.24 * saturate(g_MaterialParams.y));
        radiance = ApplyFogT(lerp(transCol, reflCol, reflW), worldPos, distToCam, max(rSky, pSky));
    }
    g_OutColor0[px] = float4((any(isnan(radiance)) 
||
 any(isinf(radiance))) ? behindCol : clamp(radiance, 0.0, 64.0), 1.0);
}
