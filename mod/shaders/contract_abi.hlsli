#ifndef VIBRANTPT_CONTRACT_ABI_HLSLI
#define VIBRANTPT_CONTRACT_ABI_HLSLI

// ============================================================================
// CONTRACT.md §2.3 Material & Emissive Flags
// ============================================================================
static const uint MAT_EMISSIVE_TIER_MASK      = 0x0Fu;
static const uint MAT_FLAG_FOLIAGE_CUTOUT     = 0x10u;
static const uint MAT_FLAG_WATER_TRANSMISSIVE = 0x20u;
static const uint MAT_FLAG_FIRST_PERSON_HAND  = 0x40u;
static const uint MAT_FLAG_SKY_UNLIT          = 0x80u;

static const uint EMITTER_FLAG_SOLID_CUBE     = 0x80000000u;
static const uint EMITTER_FLAG_BEACON_BEAM    = 0x08000000u;
static const uint EMITTER_OPEN_FACE_MASK      = 0x0000003Fu; // Bits 0..5 = +Y,-Y,+X,-X,+Z,-Z exposed faces

// ============================================================================
// CONTRACT.md §4.3 DXR 1.1 Instance Masks
// ============================================================================
static const uint RAY_MASK_OPAQUE = 0x01u;
static const uint RAY_MASK_CUTOUT = 0x02u;
static const uint RAY_MASK_WATER  = 0x04u;
static const uint RAY_MASK_ENTITY = 0x08u;

// Feature toggles (FrameConstants.flags)
static const uint FEATURE_FLAG_GI              = 1u << 0;
static const uint FEATURE_FLAG_RESTIR          = 1u << 1;
static const uint FEATURE_FLAG_SPECULAR        = 1u << 2;
static const uint FEATURE_FLAG_TEXEL_SNAP      = 1u << 3;
static const uint FEATURE_FLAG_LIGHT_GRID       = 1u << 4;
static const uint FEATURE_FLAG_RESET_RESERVOIRS = 1u << 5;
static const uint FEATURE_FLAG_TEXEL_CACHE      = 1u << 6;

// M3a World-Space Texel Irradiance Cache Constants (CONTRACT.md §10)
static const uint  TEXEL_CACHE_CAPACITY         = 1u << 20;
static const uint  TEXEL_CACHE_MASK             = TEXEL_CACHE_CAPACITY - 1u;
static const uint  TEXEL_CACHE_MAX_PROBES       = 32u;
static const uint  TEXEL_MAX_SAMPLES_PER_FRAME  = 4096u;
static const float TEXEL_MAX_SAMPLE_RADIANCE    = 48.0;
static const float TEXEL_ACCUM_FIXED_SCALE      = 16384.0;
static const uint  TEXEL_SLOT_INVALID           = 0xFFFFFFFFu;

static const uint  TEXEL_CACHE_FLAG_LOD_ENABLED = 1u << 0;
static const uint  TEXEL_CACHE_FLAG_BAYER_BLEND = 1u << 1;
static const uint  TEXEL_CACHE_FLAG_SUN_CHANGED = 1u << 2;
static const uint  TEXEL_CACHE_FLAG_FORCE_RESET = 1u << 3;
static const uint TEXEL_CACHE_FLAG_DIST_FOG    = (1u << 4u);
static const uint TEXEL_CACHE_FLAG_GROUND_FOG  = (1u << 5u);
static const uint TEXEL_CACHE_FLAG_TINTED_SHADOWS = (1u << 6u);
static const uint TEXEL_CACHE_FLAG_STEPPED_SKY    = (1u << 7u);
static const uint TEXEL_CACHE_FLAG_RESET_VOLUMETRIC = (1u << 8u);
static const uint TEXEL_CACHE_FLAG_EYE_IN_WATER     = (1u << 9u);
static const uint TEXEL_CACHE_FLAG_PRE_DLSS_SHADOW_SNAP = (1u << 10u);
static const uint TEXEL_CACHE_FLAG_D3D12_Y_DOWN         = (1u << 11u);
static const uint TEXEL_CACHE_FLAG_SMOOTH_PT       = (1u << 15u);
static const uint TEXEL_CACHE_FLAG_ENTITY_SELF_SHADOW = (1u << 16u);
static const uint TEXEL_CACHE_FLAG_HALF_RATE_GI     = (1u << 17u);
static const uint TEXEL_CACHE_FLAG_HAS_FORWARD_HDR  = (1u << 18u);
static const uint TEXEL_CACHE_FLAG_FREEZE_SHARC_WRITES = (1u << 19u);
static const uint TEXEL_CACHE_FLAG_PHYSICAL_ATMO       = (1u << 20u);
static const uint TEXEL_CACHE_FLAG_VALLEY_MIST         = (1u << 21u);
static const uint TEXEL_CACHE_FLAG_ALPENGLOW           = (1u << 22u);
static const uint TEXEL_CACHE_FLAG_CLOUD_SHADOWS       = (1u << 23u);
static const uint TEXEL_CACHE_FLAG_LOD_WATER_REFL      = (1u << 24u);
static const uint TEXEL_CACHE_FLAG_DISTANT_TERRAIN_SHD = (1u << 25u);
static const uint TEXEL_CACHE_FLAG_PRE_DLSS_SKY_PAD    = (1u << 26u);

// ============================================================================
// CONTRACT.md §4.2 Shared Structs (32 bytes each)
// ============================================================================
struct InstanceMetadata {
    uint   vertexByteOffset;
    uint   indexByteOffset;
    uint   vertexStrideBytes;
    uint   instanceFlags;
    float3 chunkOrigin;
    uint   _pad;
};

struct EmissiveLight {
    float3 position;
    float  radius;
    float3 radiance;
    uint   blockTypeId;
};

struct LightTreeNode {
    float3 bboxMin;
    float  totalFlux;
    float3 bboxMax;
    uint   lightIndex;
};

struct TexelCacheEntry {
    uint keyLo;
    uint keyHi;
    uint accumR;
    uint accumG;
    uint accumB;
    uint sampleCount;
    uint historyRGB9E5;
    uint age16_lastFrame16;
};

struct EmitterSortKey {
    uint mortonKey;
    uint emitterSlot;
};

struct LightGridCell {
    uint offset;
    uint count;
};

struct EntityMotionBox {
    float3 center;
    float  halfExtentXZ;
    float3 delta;
    float  halfExtentY;
    float  yawDelta;
    float3 _pad0;
};

struct DIReservoir {
    uint   lightIndex;
    float  targetPdf;
    float  weightSum;
    float  M;
    float3 hitPos;
    uint   rngState;
};

// ============================================================================
// CONTRACT.md §4.1 Root Signature Bindings (space0)
// ============================================================================
cbuffer FrameConstantsCB : register(b0, space0) {
    row_major float4x4 g_ViewProj;      // Unjittered camera-relative world -> clip
    row_major float4x4 g_InvViewProj;   // Unjittered clip -> camera-relative world
    row_major float4x4 g_PrevViewProj;  // Previous unjittered camera-relative world -> clip
    float4 g_CameraPos;      // xyz = absolute world camera position, w = nearPlane
    float4 g_PrevCameraPos;  // xyz = previous absolute world camera position, w = farPlane
    float4 g_SunDir;         // xyz = unit sun/moon vector, w = sunAngularRadiusRad
    float4 g_SunRadiance;    // rgb = linear solar/lunar radiance, w = sunElevationSin
    float4 g_SkyZenith;      // rgb = linear zenith radiance, w = rainStrength
    float4 g_SkyHorizon;     // rgb = linear horizon radiance, w = timeOfDayNorm
    uint2  g_RenderSize;
    uint2  g_OutputSize;
    float2 g_JitterPx;
    uint   g_FrameIndex;
    uint   g_EmissiveLightCount;
    uint   g_DepthInverted;
    uint   g_Flags;
    uint   g_TexelGridDensity;
    uint   g_LightGridCellSize;
    int3   g_LightGridOrigin;
    uint   g_LightGridIndexCount;
    uint3  g_LightGridDims;
    uint   g_Pad0;
};

RaytracingAccelerationStructure    g_SceneTLAS        : register(t0, space0);
Texture2D<float4>                  g_Colortex1        : register(t1, space0);
Texture2D<float4>                  g_Colortex2        : register(t2, space0);
Texture2D<float4>                  g_Colortex3        : register(t3, space0);
Texture2D<float2>                  g_Colortex4        : register(t4, space0);
Texture2D<float>                   g_DepthTex0        : register(t5, space0);
ByteAddressBuffer                  g_ChunkVertices    : register(t6, space0);
ByteAddressBuffer                  g_ChunkIndices     : register(t7, space0);
StructuredBuffer<InstanceMetadata> g_InstanceMetadata : register(t8, space0);
StructuredBuffer<EmissiveLight>    g_EmissiveLights   : register(t9, space0);
StructuredBuffer<DIReservoir>      g_PrevReservoirs   : register(t10, space0);
Texture2D<float4>                  g_BlockAtlas       : register(t11, space0);
StructuredBuffer<LightTreeNode>    g_LightTreeNodes   : register(t12, space0);
StructuredBuffer<uint>             g_LightGridIndices : register(t13, space0);

RWTexture2D<float4>                g_OutColor0        : register(u0, space0);
RWTexture2D<unorm float>           g_OutRoughness     : register(u1, space0);
RWTexture2D<float>                 g_OutSpecHitDist   : register(u2, space0);
struct IrradianceCacheEntry {
    uint   keyLo;
    uint   keyHi;
    uint   lastFrame;
    uint   sampleCount;
    float3 irradiance;
    float  _pad;
};

RWStructuredBuffer<DIReservoir>          g_CurrReservoirs  : register(u3, space0);
RWStructuredBuffer<IrradianceCacheEntry> g_IrradianceCache : register(u4, space0);

SamplerState g_PointClamp  : register(s0, space0);
SamplerState g_LinearClamp : register(s1, space0);

// ============================================================================
// Shared Decoding & Hit Geometry Helpers
// ============================================================================
float3 SrgbToLinear(float3 c) {
    float3 safeC = max(c, 0.0);
    float3 low   = safeC / 12.92;
    float3 high  = pow((safeC + 0.055) / 1.055, 2.4);
    return select((safeC <= 0.04045), low, high);
}

float EmissiveRadianceMultiplier(uint tier) {
    if (tier == 0u) return 0.0;
    float norm = float(tier) / 15.0;
    return lerp(0.8, 12.0, norm * norm);
}

float3 UnpackNormalFrom24Bit(uint packed) {
    int nx = (int)(packed << 24) >> 24;
    int ny = (int)(packed << 16) >> 24;
    int nz = (int)(packed << 8)  >> 24;
    float3 n = float3((float)nx, (float)ny, (float)nz);
    return (dot(n, n) > 1e-6) ? normalize(n) : float3(0.0, 1.0, 0.0);
}

void FetchHitTriangle(
    uint       instanceId,
    uint       primIndex,
    float2     bary,
    out float2 outUv,
    out float3 outNormal
) {
    InstanceMetadata meta = g_InstanceMetadata[instanceId];
    if (meta.vertexStrideBytes == 0u) {
        outUv     = float2(-1.0, -1.0);
        outNormal = float3(0.0, 1.0, 0.0);
        return;
    }
    uint idxBase = meta.indexByteOffset + primIndex * 12u;
    uint3 idx = g_ChunkIndices.Load3(idxBase);

    uint stride = max(meta.vertexStrideBytes, 24u);
    uint v0Off  = meta.vertexByteOffset + idx.x * stride;
    uint v1Off  = meta.vertexByteOffset + idx.y * stride;
    uint v2Off  = meta.vertexByteOffset + idx.z * stride;

    float2 uv0 = asfloat(g_ChunkVertices.Load2(v0Off + 12u));
    float2 uv1 = asfloat(g_ChunkVertices.Load2(v1Off + 12u));
    float2 uv2 = asfloat(g_ChunkVertices.Load2(v2Off + 12u));

    float3 n0 = UnpackNormalFrom24Bit(g_ChunkVertices.Load(v0Off + 20u));
    float3 n1 = UnpackNormalFrom24Bit(g_ChunkVertices.Load(v1Off + 20u));
    float3 n2 = UnpackNormalFrom24Bit(g_ChunkVertices.Load(v2Off + 20u));

    float w0 = 1.0 - bary.x - bary.y;
    outUv     = uv0 * w0 + uv1 * bary.x + uv2 * bary.y;
    float3 n  = n0 * w0 + n1 * bary.x + n2 * bary.y;
    outNormal = (dot(n, n) > 1e-6) ? normalize(n) : float3(0.0, 1.0, 0.0);
}

float2 FetchHitUV(uint instanceId, uint primIndex, float2 bary) {
    InstanceMetadata meta = g_InstanceMetadata[instanceId];
    if (meta.vertexStrideBytes == 0u) {
        return float2(-1.0, -1.0);
    }
    uint3 idx   = g_ChunkIndices.Load3(meta.indexByteOffset + primIndex * 12u);
    uint stride = max(meta.vertexStrideBytes, 24u);
    float2 uv0  = asfloat(g_ChunkVertices.Load2(meta.vertexByteOffset + idx.x * stride + 12u));
    float2 uv1  = asfloat(g_ChunkVertices.Load2(meta.vertexByteOffset + idx.y * stride + 12u));
    float2 uv2  = asfloat(g_ChunkVertices.Load2(meta.vertexByteOffset + idx.z * stride + 12u));
    float w0    = 1.0 - bary.x - bary.y;
    return uv0 * w0 + uv1 * bary.x + uv2 * bary.y;
}

uint FetchHitMaterialId(uint instanceId, uint primIndex) {
    InstanceMetadata meta = g_InstanceMetadata[instanceId];
    if (meta.vertexStrideBytes == 0u) {
        return 0u;
    }
    uint idx0   = g_ChunkIndices.Load(meta.indexByteOffset + primIndex * 12u);
    uint stride = max(meta.vertexStrideBytes, 24u);
    uint v0Off  = meta.vertexByteOffset + idx0 * stride;
    return (g_ChunkVertices.Load(v0Off + 20u) >> 24u) & 0xFFu;
}

#endif // VIBRANTPT_CONTRACT_ABI_HLSLI
