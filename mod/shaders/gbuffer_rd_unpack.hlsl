static const uint MAT_EMISSIVE_TIER_MASK  = 0x0Fu;
static const uint MAT_FLAG_FOLIAGE_CUTOUT = 0x10u;
static const uint MAT_FLAG_FIRST_PERSON_HAND  = 0x40u;

struct EntityMotionBox {
    float3 center;
    float  halfExtentXZ;
    float3 delta;
    float  halfExtentY;
    float  yawDelta;
    float3 _pad0;
};

cbuffer RdUnpackConstants : register(b0) {
    uint2 g_SrcSize;
    uint2 g_DstSize;
};

cbuffer RdCameraCB : register(b1) {
    row_major float4x4 g_ViewProj;
    row_major float4x4 g_InvViewProj;
    row_major float4x4 g_PrevViewProj;
    row_major float4x4 g_InvView;
    float4             g_CameraPos;
    float4             g_PrevCameraPos;
    uint               g_EntityCount;
    uint               g_DepthInverted;
    uint               g_EnableEntityMv;
    uint               g_Pad0;
};

Texture2D<float4>                 g_RdColorMetalSss    : register(t0);
Texture2D<uint4>                  g_RdEmissiveAmbRough : register(t1);
Texture2D<float4>                 g_RdNormal           : register(t2);
Texture2D<float>                  g_RdDepth            : register(t3);
StructuredBuffer<EntityMotionBox> g_EntityMotionBoxes  : register(t4);
Texture3D<uint>                   g_VoxelBlockIdTex    : register(t5);

RWTexture2D<unorm float4> g_DstC1    : register(u0);
RWTexture2D<unorm float4> g_DstC2    : register(u1);
RWTexture2D<float4>       g_DstC3    : register(u2);
RWTexture2D<float2>       g_DstC4    : register(u3);
RWTexture2D<float>        g_DstDepth : register(u4);

float3 SrgbToLinear(float3 c) {
    float3 lo = c / 12.92;
    float3 hi = pow(max((c + 0.055) / 1.055, 0.0), 2.4);
    return select((c <= 0.04045), lo, hi);
}

float2 ComputeStaticMotionVector(float3 relP, float2 currUv) {
    float3 worldPos = g_CameraPos.xyz + relP;
    float4 prevClip = mul(float4(worldPos - g_PrevCameraPos.xyz, 1.0), g_PrevViewProj);
    if (abs(prevClip.w) <= 1e-5) {
        return float2(0.0, 0.0);
    }
    float2 prevNdc = prevClip.xy * rcp(prevClip.w);
    float2 prevUv  = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
    float2 mv      = prevUv - currUv;
    return (any(isnan(mv)) || any(isinf(mv))) ? float2(0.0, 0.0) : mv;
}

bool TryPatchEntityMotionVector(float3 relP, float2 currUv, out float2 outMv) {
    outMv = float2(0.0, 0.0);
    float3 worldPos = g_CameraPos.xyz + relP;

    uint  cnt     = min(g_EntityCount, 128u);
    float bestD2  = 1e20;
    uint  bestIdx = 0xFFFFFFFFu;

    [loop]
    for (uint i = 0u; i < cnt; ++i) {
        EntityMotionBox b = g_EntityMotionBoxes[i];
        float3 diff = abs(worldPos - b.center);
        if (diff.x <= b.halfExtentXZ && diff.z <= b.halfExtentXZ && diff.y <= b.halfExtentY) {
            float d2 = dot(diff, diff);
            if (d2 < bestD2) {
                bestD2  = d2;
                bestIdx = i;
            }
        }
    }

    if (bestIdx == 0xFFFFFFFFu) {
        return false;
    }

    EntityMotionBox mb = g_EntityMotionBoxes[bestIdx];
    float3 localPos = worldPos - mb.center;
    if (abs(mb.yawDelta) > 1e-4) {
        float rotW = 0.35 + 0.65 * saturate((worldPos.y - (mb.center.y - mb.halfExtentY * 0.25)) / max(mb.halfExtentY * 0.85, 0.25));
        float ang  = mb.yawDelta * rotW;
        float sA, cA;
        sincos(ang, sA, cA);
        float px = localPos.x * cA - localPos.z * sA;
        float pz = localPos.z * cA + localPos.x * sA;
        localPos.x = px;
        localPos.z = pz;
    }
    float3 prevWorld = (mb.center - mb.delta) + localPos;
    float4 prevClip  = mul(float4(prevWorld - g_PrevCameraPos.xyz, 1.0), g_PrevViewProj);
    if (abs(prevClip.w) <= 1e-5) {
        return false;
    }

    float2 prevNdc = prevClip.xy * rcp(prevClip.w);
    float2 prevUv  = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
    float2 mv      = prevUv - currUv;
    if (any(isnan(mv)) || any(isinf(mv))) {
        return false;
    }
    outMv = mv;
    return true;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID) {
    uint2 dstPx = tid.xy;
    if (dstPx.x >= g_DstSize.x || dstPx.y >= g_DstSize.y) {
        return;
    }

    float2 scale = float2(g_SrcSize) / float2(g_DstSize);
    uint2  srcPx = min(uint2((float2(dstPx) + 0.5) * scale), g_SrcSize - 1u);

    float depth = g_RdDepth.Load(int3(srcPx, 0));
    bool  isSky = (g_DepthInverted == 0u) ? (depth >= 0.99999) : (depth <= 1e-5);
    if (isSky) {
        g_DstC1[dstPx]    = float4(0.0, 0.0, 0.0, 0.0);
        g_DstC2[dstPx]    = float4(0.04, 0.04, 0.04, 1.0);
        g_DstC3[dstPx]    = float4(0.0, 1.0, 0.0, 0.0);
        g_DstC4[dstPx]    = float2(0.0, 0.0);
        g_DstDepth[dstPx] = (g_DepthInverted == 0u) ? 1.0 : 0.0;
        return;
    }

    // 1. Color / Metalness / Subsurface (R8G8B8A8_UNORM)
    float4 c0           = g_RdColorMetalSss.Load(int3(srcPx, 0));
    float3 linearAlbedo = SrgbToLinear(c0.rgb);
    float  metalness    = saturate((c0.a - (128.0 / 255.0)) * (255.0 / 127.0));
    float  subsurface   = saturate(((127.0 / 255.0) - c0.a) * (255.0 / 127.0));

    // 2. Emissive / Ambient / LinearRoughness (R16G16B16A16_UINT)
    uint4 u               = g_RdEmissiveAmbRough.Load(int3(srcPx, 0));
    float emissive        = float(u.x & 0xFFu) * (1.0 / 255.0);
    float linearRoughness = clamp(float((u.x >> 8u) & 0xFFu) * (1.0 / 255.0), 0.04, 1.0);

    // 3. World-space octahedral normal (R16G16B16A16_FLOAT; verified in Mojang DXIL Container #12: already world-space)
    float2 nRaw   = g_RdNormal.Load(int3(srcPx, 0)).xy;
    float3 wn     = float3(nRaw.x, nRaw.y, 1.0 - abs(nRaw.x) - abs(nRaw.y));
    if (wn.z < 0.0) {
        wn.xy = (1.0 - abs(wn.yx)) * float2((wn.x >= 0.0) ? 1.0 : -1.0, (wn.y >= 0.0) ? 1.0 : -1.0);
    }
    float  wnLen2 = dot(wn, wn);
    float3 worldN = (wnLen2 > 1e-8) ? (wn * rsqrt(wnLen2)) : float3(0.0, 1.0, 0.0);

    // 4. Material flags (contract_abi.hlsli)
    uint matFlags = 0u;
    if (emissive > 0.02) {
        uint tier = uint(clamp(round(emissive * 15.0), 1.0, 15.0));
        matFlags |= (tier & MAT_EMISSIVE_TIER_MASK);
    }
    if (subsurface > 0.15) {
        matFlags |= MAT_FLAG_FOLIAGE_CUTOUT;
    }

    // 5. Analytical static + EntityMotionBox motion vectors
    float2 currUv = (float2(srcPx) + 0.5) / float2(g_SrcSize);
    float2 ndc    = float2(currUv.x * 2.0 - 1.0, 1.0 - currUv.y * 2.0);
    float4 relH   = mul(float4(ndc, depth, 1.0), g_InvViewProj);
    float3 relP   = relH.xyz * ((abs(relH.w) > 1e-6) ? rcp(relH.w) : 1.0);

    // w39k-1: Held/offhand items render cleanly in ItemInHandForwardPBR; no opaque eyeZ cutoff to clip wide-FOV corners.
    float2 mv         = ComputeStaticMotionVector(relP, currUv);
    float  entityMask = 0.0;
    if (g_EnableEntityMv != 0u && g_EntityCount > 0u) {
        float2 entMv;
        if (TryPatchEntityMotionVector(relP, currUv, entMv)) {
            mv         = entMv;
            entityMask = 0.75;
        }
    }

    // Unpack packed PBR precedence & boost controls from g_Pad0
    float packPbrBlend     = float(g_Pad0 & 0xFFu) * (1.0 / 255.0);
    float metalReflBoost   = 0.5 + float((g_Pad0 >> 8u) & 0xFFu) * (1.0 / 255.0);
    float dielecGlossBoost = 0.5 + float((g_Pad0 >> 16u) & 0xFFu) * (1.0 / 255.0);
    bool  genNormEnabled   = ((g_Pad0 >> 24u) & 1u) != 0u;

    // When VanillaRT IntegratedPBR+ has precedence (packPbrBlend -> 0), keep block face normals crisp & axis-aligned
    // so Stage D native-res extruded 16x16 bevel normals dominate over soft pack bump maps (e.g. Actions & Stuff).
    float3 origWorldN = worldN;
    if (genNormEnabled && packPbrBlend < 0.99 && entityMask < 0.5 && subsurface <= 0.15) {
        float3 absN = abs(worldN);
        if (max(absN.x, max(absN.y, absN.z)) > 0.78) {
            float  ix   = step(absN.y, absN.x) * step(absN.z, absN.x);
            float  iy   = (1.0 - ix) * step(absN.z, absN.y);
            float  iz   = 1.0 - ix - iy;
            float3 geoN = float3(ix * sign(worldN.x), iy * sign(worldN.y), iz * sign(worldN.z));
            worldN      = normalize(lerp(geoN, worldN, packPbrBlend));
        }
    }

    float3 worldPos      = g_CameraPos.xyz + relP;
    float  maxRelAxis    = max(abs(relP.x), max(abs(relP.y), abs(relP.z)));
    uint   blkClass      = 0u;
    bool   hasVoxelClass = (entityMask < 0.5 && maxRelAxis < 116.0);
    if (hasVoxelClass) {
        uint3 vc3 = uint3(int3(floor(worldPos + origWorldN * 0.03))) & 255u;
        uint  blkAbove = g_VoxelBlockIdTex.Load(int4(int3(vc3), 0));
        // w52: Flat 1/16-block rails sit at y+0.0625; check voxel above first so rails never fall through to hopper (30u)!
        if (origWorldN.y > 0.35 && blkAbove == 29u) {
            blkClass = 29u;
        } else {
            uint3 vc1 = uint3(int3(floor(worldPos - origWorldN * 0.06))) & 255u;
            blkClass = g_VoxelBlockIdTex.Load(int4(int3(vc1), 0));
            if (blkClass == 0u) {
                uint3 vc2 = uint3(int3(floor(worldPos - origWorldN * 0.22))) & 255u;
                blkClass = g_VoxelBlockIdTex.Load(int4(int3(vc2), 0));
            }
            if (blkClass == 0u) {
                blkClass = blkAbove;
            }
        }
    }
    if (blkClass == 1u) {
        matFlags |= MAT_FLAG_FOLIAGE_CUTOUT;
    }
    float3 s      = c0.rgb; float sPeak = max(s.r, max(s.g, s.b));
    float  albLum = dot(linearAlbedo, float3(0.2126, 0.7152, 0.0722));
    float3 ipbrF0 = float3(0.035, 0.035, 0.035);
    float  ipbrR  = clamp(0.84 - (albLum - 0.24) * 0.14, 0.72, 0.92);
    uint   ipbrEmT = 0u;
    if (blkClass == 1u 
||
 subsurface > 0.15) { ipbrF0 = float3(0.020, 0.020, 0.020); ipbrR = clamp(0.96 - albLum * 0.04, 0.90, 0.98); }
    else if (blkClass == 3u) { ipbrF0 = float3(0.035, 0.035, 0.035); ipbrR = 0.06; }
    else if (blkClass == 29u) {
        // w50: Rails - matte wooden ties, brushed-metal iron/gold rails (no mirror-chrome bloom!), subtle redstone accent
        bool isRedstoneRail = (s.r > 0.58 && s.g < 0.20 && s.b < 0.16 && s.r > s.g * 3.0);
        bool isWoodTie      = (!isRedstoneRail && s.r > s.b * 1.18 && s.g > s.b * 1.05 && s.r < 0.72);
        if (isRedstoneRail) {
            ipbrF0 = float3(0.05, 0.05, 0.05); ipbrR = 0.42; ipbrEmT = 4u;
        } else if (isWoodTie) {
            ipbrF0 = float3(0.030, 0.030, 0.030); ipbrR = 0.86;
            matFlags &= ~MAT_EMISSIVE_TIER_MASK; emissive = 0.0;
        } else {
            ipbrF0 = clamp(linearAlbedo * 0.36 * metalReflBoost, float3(0.08, 0.08, 0.08), float3(0.32, 0.32, 0.32));
            ipbrR  = clamp(0.68 - albLum * 0.06, 0.64, 0.76);
            matFlags &= ~MAT_EMISSIVE_TIER_MASK; emissive = 0.0;
        }
    } else if (blkClass == 30u) {
        float patina = smoothstep(0.02, 0.14, s.g - s.r) * smoothstep(0.01, 0.08, s.g - s.b * 0.90);
        float seamR  = (1.0 - smoothstep(0.04, 0.20, albLum)) * 0.14;
        float3 mF0   = clamp(lerp(float3(0.22, 0.22, 0.22), linearAlbedo * 0.95, 0.88) * metalReflBoost, float3(0.22, 0.22, 0.22), float3(0.94, 0.94, 0.94));
        ipbrF0 = lerp(mF0, float3(0.05, 0.05, 0.05), patina);
        ipbrR  = lerp(clamp((0.28 - albLum * 0.12 + seamR) * rcp(max(metalReflBoost, 0.5)), 0.12, 0.38), clamp(0.62 - albLum * 0.10, 0.48, 0.68), patina);
    } else if (blkClass == 31u) {
        bool isDia = (s.b > 0.62 
&&
 s.g > 0.62 
&&
 (s.b - s.r) > 0.12);
        ipbrF0 = isDia ? float3(0.16, 0.18, 0.19) : lerp(float3(0.065, 0.065, 0.065), clamp(linearAlbedo * 0.55, float3(0.065, 0.065, 0.065), float3(0.14, 0.14, 0.14)), 0.45);
        ipbrF0 = clamp(ipbrF0 * dielecGlossBoost, float3(0.04, 0.04, 0.04), float3(0.22, 0.22, 0.22));
        ipbrR  = isDia ? clamp(0.14 - albLum * 0.06, 0.08, 0.18) : clamp((0.24 - albLum * 0.10) * rcp(max(dielecGlossBoost, 0.5)), 0.10, 0.28);
    } else if (blkClass == 32u) {
        float tileSm = smoothstep(0.018, 0.10, albLum);
        float f0S = clamp(lerp(0.065, 0.115, smoothstep(0.02, 0.45, albLum)) * dielecGlossBoost, 0.04, 0.15);
        ipbrF0 = float3(f0S, f0S, f0S);
        ipbrR  = lerp(0.36, clamp((0.22 - albLum * 0.08) * rcp(max(dielecGlossBoost, 0.5)), 0.11, 0.24), tileSm);
    } else if (blkClass == 33u) { ipbrF0 = float3(0.09, 0.05, 0.05); ipbrR = clamp(0.26 - albLum * 0.10, 0.15, 0.32); if (s.r > 0.42) ipbrEmT = 7u; }
    else if (blkClass == 34u) { ipbrF0 = float3(0.05, 0.06, 0.10); ipbrR = clamp(0.28 - albLum * 0.10, 0.16, 0.34); }
    else if (blkClass == 35u) { ipbrF0 = float3(0.06, 0.14, 0.08); ipbrR = clamp(0.22 - albLum * 0.10, 0.12, 0.28); }
    else if (blkClass == 36u) { ipbrF0 = float3(0.11, 0.08, 0.16); ipbrR = 0.16; if (sPeak > 0.62) ipbrEmT = 8u; else if (sPeak > 0.32) ipbrEmT = 4u; }
    else if (blkClass == 37u) { ipbrF0 = float3(0.04, 0.04, 0.04); ipbrR = 0.68; if (sPeak > 0.52 
&&
 s.g >= s.r * 0.90) ipbrEmT = 3u; }
    else if (blkClass >= 40u 
&&
 blkClass <= 50u) {
        ipbrF0 = float3(0.04, 0.04, 0.04); ipbrR = clamp(0.74 - albLum * 0.16, 0.58, 0.84);
        bool isF = false; bool isM = false; uint oT = 0u;
        if (blkClass == 40u) { isF = ((s.r - s.b) > 0.085 
&&
 s.r > 0.44); isM = true; oT = 3u; }
        else if (blkClass == 41u 
||
 blkClass == 48u 
||
 blkClass == 49u) { isF = (s.r > 0.52 
&&
 s.g > 0.36 
&&
 (s.r - s.b) > 0.22 
&&
 (s.g - s.b) > 0.12); isM = true; oT = 6u; }
        else if (blkClass == 42u) { bool io = (s.r > 0.48 
&&
 (s.r - s.b) > 0.16); bool it = ((s.g - s.r) > 0.085 
&&
 s.g > 0.40); isF = io 
||
 it; isM = io; oT = io ? 5u : 4u; }
        else if (blkClass == 43u) { isF = (s.r > 0.40 
&&
 s.r > s.g * 1.42 
&&
 s.r > s.b * 1.42); oT = 8u; }
        else if (blkClass == 44u) { isF = (s.b > 0.36 
&&
 s.b > s.r * 1.32 
&&
 s.b > s.g * 1.12); oT = 6u; }
        else if (blkClass == 45u) { isF = (s.g > 0.40 
&&
 s.g > s.r * 1.32 
&&
 s.g > s.b * 1.22); oT = 7u; }
        else if (blkClass == 46u) { isF = (s.g > 0.50 
&&
 s.b > 0.50 
&&
 (s.b - s.r) > 0.11); oT = 9u; }
        else if (blkClass == 47u) { isF = (s.r > 0.60 
&&
 s.g > 0.54 
&&
 s.b > 0.46); oT = 4u; }
        else if (blkClass == 50u) { isF = (s.r > 0.42 
&&
 s.g > 0.28 
&&
 (s.r - s.b) > 0.11); isM = true; oT = 5u; }
        if (isF) { ipbrF0 = isM ? lerp(float3(0.08, 0.08, 0.08), clamp(linearAlbedo * 1.15, float3(0.08, 0.08, 0.08), float3(0.95, 0.95, 0.95)), 0.84) : lerp(float3(0.07, 0.07, 0.07), clamp(linearAlbedo * 0.90, float3(0.07, 0.07, 0.07), float3(0.32, 0.32, 0.32)), 0.50); ipbrR = isM ? 0.18 : 0.16; ipbrEmT = oT; }
    } else if (blkClass == 26u) {
        // w55: Dedicated brewing stand class — 100% of yellow-green/gold/orange blaze rod glows; gray stone & iron arms stay matte!
        ipbrF0 = float3(0.032, 0.032, 0.032);
        ipbrR  = 0.86;
        float warmPeak = max(s.r, s.g);
        if (warmPeak > 0.26 && (warmPeak - s.b) > 0.10 && s.r > 0.20) {
            ipbrEmT = 11u;
        }
    } else if (blkClass >= 11u && blkClass <= 25u) {
        uint bEm = blkClass - 10u;
        if (bEm == 4u || bEm == 7u || bEm == 9u || bEm == 10u) {
            // w47: Torches, candles, campfires: strictly matte wooden sticks, flame tip ONLY in upper block half
            ipbrF0 = float3(0.022, 0.022, 0.022);
            ipbrR  = 0.95;
            float locY = frac(worldPos.y);
            bool inFlameZone = (bEm == 10u || bEm == 9u) ? (locY > 0.47) : (locY > 0.30);
            if (inFlameZone && sPeak > 0.78 && s.r > 0.72) {
                ipbrEmT = bEm;
            } else if (!inFlameZone) {
                matFlags &= ~MAT_EMISSIVE_TIER_MASK;
                emissive = 0.0;
            }
        } else if (bEm == 6u) {
            // w54: Brewing stand blaze rod (including bright yellow-gold top), glow berries, magma, lava cauldron
            ipbrF0 = float3(0.032, 0.032, 0.032);
            ipbrR  = 0.88;
            float warmPeak = max(s.r, s.g);
            if (warmPeak > 0.32 && (warmPeak - s.b) > 0.14 && s.r >= s.g * 0.72) { ipbrEmT = 11u; }
        } else if (bEm == 3u) {
            // Ender chest, end portal frame, firefly bush, eyeblossom
            ipbrF0 = float3(0.05, 0.05, 0.05);
            ipbrR  = 0.52;
            float chroma = sPeak - min(s.r, min(s.g, s.b));
            if (sPeak > 0.40 && chroma > 0.14) { ipbrEmT = 6u; }
        } else if (bEm == 1u) {
            // Enchanting table / sculk
            ipbrF0 = float3(0.05, 0.05, 0.05);
            ipbrR  = 0.45;
            if (s.b > 0.42 && (s.b - s.r) > 0.12) { ipbrEmT = 5u; }
        } else {
            ipbrF0 = float3(0.055, 0.055, 0.055);
            ipbrR  = clamp(0.38 - albLum * 0.12, 0.22, 0.46);
        }
    } else if (blkClass == 38u) { ipbrF0 = float3(0.030, 0.030, 0.030); ipbrR = clamp(0.86 - (albLum - 0.22) * 0.12, 0.78, 0.92); }
    else if (blkClass == 39u) { ipbrF0 = float3(0.032, 0.032, 0.032); ipbrR = clamp(0.90 - albLum * 0.10, 0.80, 0.95); }    else if (blkClass == 0u && metalness > 0.55) {
        // w48: Only genuine metallic pack surfaces (metalness > 0.55) override matte default when unclassified;
        // eliminates glossy clingfilm sheen on matte wood, leaves, grass, and stone!
        ipbrF0 = clamp(lerp(float3(0.18, 0.18, 0.18), linearAlbedo * 0.65, 0.85) * metalReflBoost, float3(0.14, 0.14, 0.14), float3(0.52, 0.52, 0.52));
        ipbrR  = clamp(max(linearRoughness, 0.42), 0.40, 0.68);
    }
    if (ipbrEmT > 0u 
&&
 packPbrBlend < 0.75) {
        uint curT = matFlags 
&
 MAT_EMISSIVE_TIER_MASK;
        matFlags = (matFlags 
&
 ~MAT_EMISSIVE_TIER_MASK) 
|
 (max(curT, ipbrEmT) 
&
 MAT_EMISSIVE_TIER_MASK);
    }
    float3 rawF0    = lerp(float3(0.04, 0.04, 0.04), clamp(linearAlbedo, float3(0.04, 0.04, 0.04), float3(0.96, 0.96, 0.96)), metalness);
    float3 f0       = lerp(ipbrF0, rawF0, packPbrBlend);
    float  outRough = lerp(ipbrR, linearRoughness, packPbrBlend);
    if (emissive > 0.02) { outRough = max(outRough, 0.30); }

    g_DstC1[dstPx]    = float4(linearAlbedo, float(matFlags) / 255.0);
    g_DstC2[dstPx]    = float4(f0, outRough);
    g_DstC3[dstPx]    = float4(worldN, entityMask);
    g_DstC4[dstPx]    = mv;
    g_DstDepth[dstPx] = depth;
}
