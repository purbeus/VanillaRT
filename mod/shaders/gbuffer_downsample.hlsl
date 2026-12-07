struct EntityMotionBox {
    float3 center;
    float  halfExtentXZ;
    float3 delta;
    float  halfExtentY;
    float  yawDelta;
    float3 _pad0;
};

cbuffer DownsampleConstants : register(b0) {
    uint2 g_SrcSize;
    uint2 g_DstSize;
};

cbuffer EntityMotionCB : register(b1) {
    row_major float4x4 g_ViewProj;
    row_major float4x4 g_InvViewProj;
    row_major float4x4 g_PrevViewProj;
    float4             g_CameraPos;
    float4             g_PrevCameraPos;
    uint               g_EntityCount;
    uint               g_DepthInverted;
    uint               g_EnableEntityMv;
    uint               g_Pad0;
};

Texture2D<float4>                  g_SrcC1             : register(t0);
Texture2D<float4>                  g_SrcC2             : register(t1);
Texture2D<float4>                  g_SrcC3             : register(t2);
Texture2D<float2>                  g_SrcC4             : register(t3);
Texture2D<float>                   g_SrcDepth          : register(t4);
StructuredBuffer<EntityMotionBox>  g_EntityMotionBoxes : register(t5);

RWTexture2D<unorm float4> g_DstC1    : register(u0);
RWTexture2D<unorm float4> g_DstC2    : register(u1);
RWTexture2D<float4>       g_DstC3    : register(u2);
RWTexture2D<float2>       g_DstC4    : register(u3);
RWTexture2D<float>        g_DstDepth : register(u4);

bool IsCloserDepth(float candD, float baseD) {
    return (g_DepthInverted != 0u) ? (candD > baseD) : (candD < baseD);
}

bool IsDynamicEntityAlpha(float a) {
    return (a > 0.60 && a < 0.88);
}

float2 PatchEntityMotionVector(uint2 srcPx, float depth, float2 fallbackMv) {
    float2 uv   = (float2(srcPx) + 0.5) / float2(g_SrcSize);
    float2 ndc  = float2(uv.x * 2.0 - 1.0, uv.y * 2.0 - 1.0);
    float4 relH = mul(float4(ndc, depth, 1.0), g_InvViewProj);
    float3 relP = relH.xyz * ((abs(relH.w) > 1e-6) ? rcp(relH.w) : 1.0);
    float3 worldPos = g_CameraPos.xyz + relP;

    uint   cnt      = min(g_EntityCount, 128u);
    float  bestD2   = 1e20;
    uint   bestIdx  = 0xFFFFFFFFu;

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
        return fallbackMv;
    }

    EntityMotionBox mb = g_EntityMotionBoxes[bestIdx];
    float3 localPos = worldPos - mb.center;
    if (abs(mb.yawDelta) > 1e-4) {
        // Smoothly weight head/upper-body rotation so turning heads & rotating mobs get crisp motion vectors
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
    float4 currClip  = mul(float4(relP, 1.0), g_ViewProj);
    float4 prevClip  = mul(float4(prevWorld - g_PrevCameraPos.xyz, 1.0), g_PrevViewProj);
    if (abs(currClip.w) <= 1e-5 || abs(prevClip.w) <= 1e-5) {
        return fallbackMv;
    }

    float2 currUv = (currClip.xy * rcp(currClip.w)) * 0.5 + 0.5;
    float2 prevUv = (prevClip.xy * rcp(prevClip.w)) * 0.5 + 0.5;
    float2 mv     = prevUv - currUv;
    return (any(isnan(mv)) || any(isinf(mv))) ? fallbackMv : mv;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID) {
    uint2 dstPx = tid.xy;
    if (dstPx.x >= g_DstSize.x || dstPx.y >= g_DstSize.y) {
        return;
    }

    float2 scale = float2(g_SrcSize) / float2(g_DstSize);
    uint2  srcPx = min(uint2((float2(dstPx) + 0.5) * scale), g_SrcSize - 1u);

    float4 c3    = g_SrcC3.Load(int3(srcPx, 0));
    float  depth = g_SrcDepth.Load(int3(srcPx, 0));

    // Distant entity preservation during downsampling: if a thin 1-2px moving entity occupies
    // the native footprint closer than the center background pixel, promote it so DLSS-RR gets
    // crisp foreground entity albedo, depth, and motion vectors instead of background smear!
    if (g_EnableEntityMv != 0u && !IsDynamicEntityAlpha(c3.a) && (g_SrcSize.x > g_DstSize.x || g_SrcSize.y > g_DstSize.y)) {
        uint2 minPx = min(uint2(float2(dstPx) * scale), g_SrcSize - 1u);
        uint2 maxPx = min(uint2((float2(dstPx) + 1.0) * scale) - 1u, g_SrcSize - 1u);
        uint2 corners[4] = {
            uint2(minPx.x, minPx.y),
            uint2(maxPx.x, minPx.y),
            uint2(minPx.x, maxPx.y),
            uint2(maxPx.x, maxPx.y)
        };
        [unroll]
        for (uint k = 0u; k < 4u; ++k) {
            float4 tc3 = g_SrcC3.Load(int3(corners[k], 0));
            if (IsDynamicEntityAlpha(tc3.a)) {
                float td = g_SrcDepth.Load(int3(corners[k], 0));
                if (IsCloserDepth(td, depth)) {
                    srcPx = corners[k];
                    c3    = tc3;
                    depth = td;
                }
            }
        }
    }

    float2 mv = g_SrcC4.Load(int3(srcPx, 0));
    bool   isDynEnt = (g_EnableEntityMv != 0u && g_EntityCount > 0u && IsDynamicEntityAlpha(c3.a));
    if (WaveActiveAnyTrue(isDynEnt)) {
        if (isDynEnt) {
            mv = PatchEntityMotionVector(srcPx, depth, mv);
        }
    }

    g_DstC1[dstPx]    = g_SrcC1.Load(int3(srcPx, 0));
    g_DstC2[dstPx]    = g_SrcC2.Load(int3(srcPx, 0));
    g_DstC3[dstPx]    = c3;
    g_DstC4[dstPx]    = mv;
    g_DstDepth[dstPx] = depth;
}
