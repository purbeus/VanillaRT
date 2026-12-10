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

    float3 camFwd            = -g_InvView[2].xyz;
    float  camFwdLen2        = dot(camFwd, camFwd);
    float  eyeZ              = (camFwdLen2 > 1e-6) ? dot(relP, camFwd * rsqrt(camFwdLen2)) : length(relP);
    bool   isFirstPersonHand = (eyeZ > 0.0 && eyeZ < 0.295);
    float2 mv                = isFirstPersonHand ? float2(0.0, 0.0) : ComputeStaticMotionVector(relP, currUv);
    float  entityMask        = isFirstPersonHand ? 1.0 : 0.0;
    if (isFirstPersonHand) {
        matFlags |= MAT_FLAG_FIRST_PERSON_HAND;
    } else if (g_EnableEntityMv != 0u && g_EntityCount > 0u) {
        float2 entMv;
        if (TryPatchEntityMotionVector(relP, currUv, entMv)) {
            mv         = entMv;
            entityMask = 0.75;
        }
    }

    // w39d: Native MERS + IntegratedPBR+ polish (bounded metallic F0 <= 0.92, glossy dielectric sheen, crisp matte terrain)
    float  glossMask   = smoothstep(0.58, 0.18, linearRoughness);
    float3 dielecF0    = lerp(float3(0.04, 0.04, 0.04), float3(0.088, 0.088, 0.088), glossMask);
    float3 metalF0     = clamp(lerp(float3(0.22, 0.22, 0.22), linearAlbedo * 0.95, 0.88), float3(0.22, 0.22, 0.22), float3(0.92, 0.92, 0.92));
    float3 f0          = lerp(dielecF0, metalF0, metalness);
    float  metalRough  = clamp(linearRoughness * 0.78, 0.08, 0.42);
    float  dielecRough = lerp(linearRoughness, clamp(linearRoughness * 0.84, 0.06, 0.52), glossMask);
    float  outRough    = lerp(dielecRough, metalRough, metalness);
    if (emissive > 0.02) {
        outRough = max(outRough, 0.30);
    }

    g_DstC1[dstPx]    = float4(linearAlbedo, float(matFlags) / 255.0);
    g_DstC2[dstPx]    = float4(f0, outRough);
    g_DstC3[dstPx]    = float4(worldN, entityMask);
    g_DstC4[dstPx]    = mv;
    g_DstDepth[dstPx] = depth;
}
