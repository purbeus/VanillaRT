cbuffer RdTransUnpackConstants : register(b0) {
    uint2 g_SrcSize;
    uint2 g_DstSize;
};

cbuffer RdTransCameraCB : register(b1) {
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

Texture2D<float4> g_RdColorMetalSss    : register(t0);
Texture2D<uint4>  g_RdEmissiveAmbRough : register(t1);
Texture2D<float4> g_RdNormal           : register(t2);
Texture2D<float>  g_RdTransDepth       : register(t3);
Texture2D<float>  g_OpaqueDepthCopy    : register(t4);
Texture3D<uint>   g_VoxelBlockIdTex    : register(t5);

RWTexture2D<unorm float4> g_OutC6 : register(u0);
RWTexture2D<float4>       g_OutC7 : register(u1);

float3 SrgbToLinear(float3 c) {
    float3 lo = c / 12.92;
    float3 hi = pow(max((c + 0.055) / 1.055, 0.0), 2.4);
    return select((c <= 0.04045), lo, hi);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID) {
    uint2 px = tid.xy;
    if (px.x >= g_DstSize.x || px.y >= g_DstSize.y) {
        return;
    }

    float transD = g_RdTransDepth.Load(int3(px, 0));
    float opqD   = g_OpaqueDepthCopy.Load(int3(px, 0));
    bool  isTrans = (g_DepthInverted == 0u)
        ? (transD < opqD - 2e-7 && transD < 0.99999)
        : (transD > opqD + 2e-7 && transD > 1e-5);

    if (WaveActiveAllTrue(!isTrans)) {
        g_OutC6[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_OutC7[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    if (!isTrans) {
        g_OutC6[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_OutC7[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float4 c0           = g_RdColorMetalSss.Load(int3(px, 0));
    float3 linearAlbedo = SrgbToLinear(c0.rgb);

    uint4 u               = g_RdEmissiveAmbRough.Load(int3(px, 0));
    float emissive        = float(u.x & 0xFFu) * (1.0 / 255.0);
    float linearRoughness = clamp(float((u.x >> 8u) & 0xFFu) * (1.0 / 255.0), 0.04, 1.0);

    // Verified in Mojang DXIL: s_NormalTexture octahedral normal is already in world space (do NOT multiply by g_InvView)
    float2 nRaw   = g_RdNormal.Load(int3(px, 0)).xy;
    float3 wn     = float3(nRaw.x, nRaw.y, 1.0 - abs(nRaw.x) - abs(nRaw.y));
    if (wn.z < 0.0) {
        wn.xy = (1.0 - abs(wn.yx)) * float2((wn.x >= 0.0) ? 1.0 : -1.0, (wn.y >= 0.0) ? 1.0 : -1.0);
    }
    float  wnLen2 = dot(wn, wn);
    float3 worldN = (wnLen2 > 1e-8) ? (wn * rsqrt(wnLen2)) : float3(0.0, 1.0, 0.0);

    float metalness = saturate((c0.a - (128.0 / 255.0)) * (255.0 / 127.0));
    float2 currUv = (float2(px) + 0.5) / float2(max(g_SrcSize, uint2(1u, 1u)));
    float2 ndc    = float2(currUv.x * 2.0 - 1.0, 1.0 - currUv.y * 2.0);
    float4 relH   = mul(float4(ndc, transD, 1.0), g_InvViewProj);
    float3 relP   = relH.xyz * ((abs(relH.w) > 1e-6) ? rcp(relH.w) : 1.0);
    bool isWaterColor = (linearRoughness <= 0.28 && metalness < 0.15 &&
                         ((worldN.y > 0.35 && linearAlbedo.b >= linearAlbedo.r * 0.72) ||
                          (linearAlbedo.b >= linearAlbedo.r * 0.85 && linearAlbedo.b >= linearAlbedo.g * 0.65)));
    // w71: Do NOT hijack first-person held items (e.g., held copper grates/stained glass from ItemInHandForwardPBR)
    if (dot(relP, relP) < (0.35 * 0.35) && !isWaterColor) {
        g_OutC6[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_OutC7[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    float3 worldPos = g_CameraPos.xyz + relP;
    float  maxRelAxis = max(abs(relP.x), max(abs(relP.y), abs(relP.z)));
    uint   blkClass   = 0u;
    bool   isGrate    = false;
    if (maxRelAxis < 116.0) {
        // w69: Step strictly INWARD along camera view ray (+inDir), -worldN, and -Y so +X/+Y/+Z faces (coord == b + 1.000)
        // never overshoot into adjacent air and fall through to translucent glass classification.
        float3 inDir = (dot(relP, relP) > 1e-8) ? normalize(relP) : -worldN;
        uint cIn0 = g_VoxelBlockIdTex.Load(int4(int3(uint3(int3(floor(worldPos + inDir  * 0.02))) & 255u), 0));
        uint cIn1 = g_VoxelBlockIdTex.Load(int4(int3(uint3(int3(floor(worldPos + inDir  * 0.07))) & 255u), 0));
        uint cIn2 = g_VoxelBlockIdTex.Load(int4(int3(uint3(int3(floor(worldPos + inDir  * 0.18))) & 255u), 0));
        uint cN1  = g_VoxelBlockIdTex.Load(int4(int3(uint3(int3(floor(worldPos - worldN * 0.08))) & 255u), 0));
        uint cN2  = g_VoxelBlockIdTex.Load(int4(int3(uint3(int3(floor(worldPos - worldN * 0.22))) & 255u), 0));
        uint cTop = (inDir.y < -0.10 || worldN.y > 0.25)
            ? g_VoxelBlockIdTex.Load(int4(int3(uint3(int3(floor(worldPos - float3(0.0, 0.08, 0.0)))) & 255u), 0))
            : 0u;
        isGrate  = (cIn0 == 28u || cIn1 == 28u || cIn2 == 28u || cN1 == 28u || cN2 == 28u || cTop == 28u);
        blkClass = (cN1 != 0u) ? cN1 : ((cIn0 != 0u) ? cIn0 : ((cIn1 != 0u) ? cIn1 : cN2));
    }
    // w70: Copper grates (28) / spawners / vaults / metallic blend cutouts get dedicated opaque metal classId=0.40
    // (shades as full-alpha opaque DXR metal in translucent_composite & suppresses Mojang's pink RenderChunkForwardPBR overlay!).
    float classId   = 0.75; // Default: glass / ice
    float alpha     = 0.45;
    if (isGrate || blkClass == 28u || (metalness >= 0.35 && emissive <= 0.35)) {
        classId = 0.40;
        alpha   = max(linearRoughness, 0.14); // carry MERS roughness inside 0.14..1.0 for copper patina shading
    } else if (blkClass == 53u) {
        classId = 0.52; // Slime / honey gel
        alpha   = 0.76;
    } else if (blkClass == 52u) {
        classId = 0.68; // Tinted glass (smoked darkened glass in (0.62, 0.85))
        alpha   = 0.72;
    } else if (blkClass == 25u) {
        classId = 0.75; // w83: Beacon outer glass shell -> crystal clear so glowing inner star core shines cleanly
        alpha   = 0.08;
    } else if (emissive > 0.35) {
        classId = 1.0; // Portal
        alpha   = 0.75;
    } else if (isWaterColor) {
        classId = 0.25; // Water
        alpha   = 0.25;
    }

    g_OutC6[px] = float4(linearAlbedo, alpha);
    g_OutC7[px] = float4(worldN * 0.5 + 0.5, classId);
}
