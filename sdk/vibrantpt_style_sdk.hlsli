#ifndef VIBRANTPT_STYLE_SDK_HLSLI
#define VIBRANTPT_STYLE_SDK_HLSLI

// ============================================================================
// VibrantPT Public Style Pack SDK (ABI v1)
// Compile custom Tier 2 cs_6_5 shaders with:
//   dxc.exe -T cs_6_5 -E CSFinalPost -O3 -I sdk -Fo my_post.cso my_post.hlsl
// ============================================================================

static const uint VPT_STYLE_SDK_VERSION = 1u;

// FinalPostCB flags (b0)
static const uint VPT_POST_FLAG_TEXEL_SNAP      = 1u << 0;
static const uint VPT_POST_FLAG_GEN_NORMALS     = 1u << 1;
static const uint VPT_POST_FLAG_BLOOM           = 1u << 2;
static const uint VPT_POST_FLAG_UNDERWATER_FX   = 1u << 3;
static const uint VPT_POST_FLAG_VERSION_BADGE   = 1u << 4;
static const uint VPT_POST_FLAG_BAYER_CRUSH     = 1u << 5;
static const uint VPT_POST_FLAG_D3D12_Y_DOWN    = 1u << 6;
static const uint VPT_POST_FLAG_HAS_FORWARD_HDR = 1u << 7;
static const uint VPT_POST_FLAG_HAS_HAND_DEPTH  = 1u << 8;

cbuffer VptFinalPostCB : register(b0) {
    row_major float4x4 g_ViewProj;
    row_major float4x4 g_InvViewProj;
    float4             g_CamPos;          // xyz = world cameraPos, w = nearPlane
    float4             g_CamRight;        // xyz = cameraRight,     w = farPlane
    float4             g_CamUp;           // xyz = cameraUp,        w = frameTimeSec
    uint2              g_OutSize;
    uint2              g_GbufSize;
    uint               g_DepthInverted;
    uint               g_Flags;
    uint               g_BloomQuality;
    uint               g_DebugView;
    uint               g_EyeMedium;       // 0=Air, 1=Water, 2=Lava
    uint               g_DlssMode;        // 0=U, 1=P, 2=B, 3=Q, 4=D
    float              g_GenNormalMult;
    float              g_BloomStrength;
    float              g_Exposure;
    float              g_Saturation;
    float              g_UnderwaterFogDens;
    float              g_UnderwaterDistort;
    uint2              g_BloomQtrSize;
    uint2              g_BloomEighthSize;
    float4             g_BiomeGradeParams;
    float4             g_PostGradeA;
    float4             g_PostGradeB;
    float4             g_PostOpticsA;
    float4             g_PostOpticsB;
};

// Standard FinalPost Root Signature Bindings
Texture2D<float4>   g_SrcColor5      : register(t0);
Texture2D<float4>   g_Color0         : register(t1);
Texture2D<float4>   g_Color1         : register(t2);
Texture2D<float4>   g_Color2         : register(t3);
Texture2D<float4>   g_Color3         : register(t4);
Texture2D<float2>   g_Color4         : register(t5);
Texture2D<float4>   g_Color6         : register(t6);
Texture2D<float4>   g_Color7         : register(t7);
Texture2D<float>    g_Depth0         : register(t8);
Texture2D<float4>   g_BloomTex       : register(t9);
Texture2D<float4>   g_DlssSpecAlbedo : register(t10);
Texture2D<float>    g_HandDepth      : register(t11);

RWTexture2D<float4> g_OutColor5      : register(u0);

SamplerState        g_LinearClamp    : register(s0);
SamplerState        g_PointClamp     : register(s1);

float VptLuminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 VptLinearToSrgb(float3 c) {
    c = max(c, float3(0.0, 0.0, 0.0));
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

#endif // VIBRANTPT_STYLE_SDK_HLSLI
