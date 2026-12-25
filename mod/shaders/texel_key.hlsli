#ifndef VIBRANTPT_TEXEL_KEY_HLSLI
#define VIBRANTPT_TEXEL_KEY_HLSLI
#include "contract_abi.hlsli"

cbuffer TexelCacheParamsCB : register(b1, space0) {
    uint   g_TableMask;
    uint   g_MaxProbes;
    uint   g_AgeMax;
    uint   g_EvictFrames;
    float  g_AlphaMin;
    float  g_LodFootprintPx;
    float  g_BayerLevels;
    float  g_ShadowSoftness;
    uint   g_CacheFlags;
    uint   g_SrMode;
    uint   g_DirtyAabbCount;
    uint   g_PerfFlags;
    float4 g_BlocklightTint;
    float4 g_BlocklightGroupScale0; // x=Torch/Lantern, y=Sea/Glow, z=Soul, w=Lava/Magma
    float4 g_BlocklightGroupScale1; // x=Redstone, y=Firefly/Subtle, z=SunMult, w=MoonMult
    float4 g_SkyCloudParams;        // x=skyBitCrush, y=sunsetWarmth, z=skyDitherSize, w=cloudSSS
    float4 g_FogParams;             // x=distStart, y=distDens, z=gndStart, w=gndDens
    float4 g_MaterialParams;        // x=waterClarity, y=waterRefl, z=glassOpac, w=giBounce
    float4 g_DirtyAabbs[32];
    float4 g_BiomeSkyZenithTint;    // rgb = zenith tint, w = rainWetness
    float4 g_BiomeSkyHorizonTint;   // rgb = horizon tint, w = dimensionId (0/1/2)
    float4 g_BiomeCloudParams;      // x=coverage, y=thickness, z=altitude, w=upperCoverage
    float4 g_BiomeCloudTint;        // rgb = cloud tint, w = thunderLevel
    float4 g_BiomeFogParams;        // rgb = fog color tint, w = fogDensityScale
    float4 g_BiomeWaterMistParams;  // rgb = water tint, w = waterClarityScale
    float4 g_BiomeMistGradeParams;  // x=groundMistDens, y=groundMistH, z=gradeTemp, w=gradeSat
    float4 g_CloudShapeLowerA;
    float4 g_CloudShapeLowerB;
    float4 g_CloudShapeUpperA;
    float4 g_CloudShapeMotion;
    float4 g_LightingTuningA;
    float4 g_WaterTuningA;
    float4 g_WaterTuningB;
    float4 g_SkyTuningA;
    float4 g_EndFlashDirAndIntensity;
    float4 g_EndFlashColorAndPhase;
    float4 g_VvParityParamsA;
    float4 g_BiomeAmbientParams;
    float4 g_SkyOpticsA;
    float4 g_WeatherOpticsA;
    float4 g_WaterOpticsA;
    float4 g_PbrOpticsA;
    float4 g_ArtColorA;
    float4 g_ArtColorB;
    float4 g_ArtStyleC;
    float4 g_ArtStyleD;
    float4 g_LodClipParams;          // x=clipOriginX, y=clipOriginZ, z=clipSizeBlocks, w=shadowRadiusBlocks
    float4 g_LodAtmoParams;          // x=valleyMistStrength, y=biomeHumidity, z=hasClipmaps, w=hasShadowMap
    row_major float4x4 g_LodSunViewProj;
    float4 g_LodShadowOrigin;        // xyz=world shadow origin locked to g_LodSunViewProj, w=0
};

static const uint SHARC_MAX_WORK_ITEMS = 262144u;
static const uint SHARC_WORK_COUNT_IDX = SHARC_MAX_WORK_ITEMS;

Texture2D<uint>                     g_InTexelSlot       : register(t14, space0);
Texture2D<float4>                   g_PrevVolumetric    : register(t15, space0);
Texture2D<float4>                   g_CurrVolumetricSrv : register(t16, space0);
StructuredBuffer<uint>              g_CutoutAlphaMasks  : register(t17, space0);
Texture2D<float>                    g_LodHeightClipmap  : register(t18, space0);
Texture2D<float4>                   g_LodColorClipmap   : register(t19, space0);
Texture2D<float>                    g_LodShadowMap      : register(t20, space0);
RWTexture2D<uint>                   g_OutTexelSlot      : register(u5, space0);
RWStructuredBuffer<TexelCacheEntry> g_TexelCache        : register(u6, space0);
RWStructuredBuffer<uint2>           g_SharcWorkList     : register(u7, space0);
RWTexture2D<float4>                 g_OutVolumetric     : register(u9, space0);
RWTexture2D<unorm float4>           g_OutSpecAlbedo     : register(u10, space0);

uint GetDirectLightQuality() { return (g_PerfFlags >> 0u) & 3u; } // 0=Fast(2+2), 1=Bal(4+2), 2=Ultra(8+4)
uint GetVolumetricQuality()  { return (g_PerfFlags >> 2u) & 3u; } // 0=Off, 1=Perf(2-step), 2=High(4-step)
uint GetReflectionQuality()  { return (g_PerfFlags >> 4u) & 3u; } // 0=SpecOnly, 1=Perf(48m), 2=High(72m)
uint GetSharcUpdateRate()    { return (g_PerfFlags >> 6u) & 3u; } // 0=1/8, 1=1/4, 2=1/2
bool IsWorldTexelRTMode()       { return ((g_PerfFlags >> 9u) & 1u) != 0u; }
uint GetWorldTexelResTier()     { return (g_PerfFlags >> 10u) & 3u; } // 0=8x8, 1=16x16, 2=32x32
bool IsWorldTexelSmoothFilter() { return ((g_PerfFlags >> 12u) & 1u) != 0u; }

float3 SampleVolumetricBilateralUv(float2 uv, float curDist) {
    if (GetVolumetricQuality() == 0u) return float3(0.0, 0.0, 0.0);
    uint2  halfSize = (g_RenderSize + 1u) >> 1u;
    int2   halfMax  = max(int2(halfSize) - 1, int2(0, 0));
    float2 hf       = uv * float2(halfSize) - 0.5;
    int2   b0       = clamp(int2(floor(hf)), int2(0, 0), halfMax);
    float2 f        = saturate(hf - float2(b0));
    bool   curIsSky = (curDist > 100.0);
    float  invDepthScale = rcp(max(curDist * 0.14, 1.0));
    float  maxDiff  = max(curDist * 0.45, 4.0);

    float3 sum  = 0.0;
    float  wSum = 0.0;
    [unroll] for (int dy = 0; dy <= 1; ++dy) {
        [unroll] for (int dx = 0; dx <= 1; ++dx) {
            int2   tc  = clamp(b0 + int2(dx, dy), int2(0, 0), halfMax);
            float4 tap = g_CurrVolumetricSrv.Load(int3(tc, 0));
            bool   tapIsSky = (tap.a > 100.0);
            if (curIsSky != tapIsSky) continue;
            float  dDiff = abs(tap.a - curDist);
            if (!curIsSky && dDiff > maxDiff) continue;
            float  bw  = ((dx == 0) ? (1.0 - f.x) : f.x) * ((dy == 0) ? (1.0 - f.y) : f.y);
            float  dw  = curIsSky ? 1.0 : exp(-dDiff * invDepthScale);
            float  w   = bw * dw;
            sum  += tap.rgb * w;
            wSum += w;
        }
    }
    return (wSum > 0.02) ? (sum * rcp(wSum)) : float3(0.0, 0.0, 0.0);
}

float3 SampleVolumetricBilateral(uint2 px, float curDist) {
    return SampleVolumetricBilateralUv((float2(px) + 0.5) / float2(g_RenderSize), curDist);
}

// w23: Calm, pixel-stylized 8x8 world-texel-locked single-octave Voronoi caustic network.
float2 CausticCellHash2(float2 p) {
    float3 p3 = frac(float3(p.xyx) * float3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.xx + p3.yz) * p3.zy);
}

// Single-octave sparse Voronoi ridge for calm, pixel-stylized water caustics (9 taps total)
float EvalVoronoiCausticSparse(float2 uv, float t) {
    float2 i = floor(uv);
    float2 f = frac(uv);
    float d1 = 8.0;
    float d2 = 8.0;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            float2 g = float2(float(x), float(y));
            float2 o = CausticCellHash2(i + g);
            o = 0.5 + 0.38 * sin(t * float2(0.85, 0.72) + 6.2831853 * o);
            float2 r = g + o - f;
            float d  = dot(r, r);
            if (d < d1) { d2 = d1; d1 = d; }
            else if (d < d2) { d2 = d; }
        }
    }
    // Tight sparse ridge so ~65-70% of seafloor stays calm untouched sand
    float edge = saturate(1.0 - (sqrt(d2) - sqrt(d1)) * 3.15);
    return pow(edge, 3.1);
}

float EvalCausticWebScalar16(float2 pWorldXZ, float t) {
    // Wrap world coords cleanly to avoid float precision drift far from origin
    float2 pWrap = pWorldXZ - floor(pWorldXZ * (1.0 / 64.0)) * 64.0;
    // Gentle slow wave warp synced to water surface drift
    float2 warp = float2(
        sin(pWrap.y * 1.15 - t * 0.42) * 0.18,
        sin(pWrap.x * 1.15 + t * 0.36) * 0.18
    );
    float2 uv = (pWrap + warp) * 0.85;
    float raw = EvalVoronoiCausticSparse(uv, t);
    // Crisp 3-step pixel-art luminance banding (0.0 = untouched, 0.45 = soft shimmer, 1.0 = glint)
    return (raw >= 0.56) ? 1.00 : ((raw >= 0.24) ? 0.45 : 0.00);
}

float3 EvalVibrantCaustic16RGB(float3 relPos, float3 sunDir, float waterDepth, float timeSec) {
    // Chunky 8x8 world-grid quantization (each caustic pixel == exact 2x2 vanilla 16x16 block texels)
    // so caustics read unmistakably as cohesive pixel art rather than a smooth vector overlay.
    float2 camInt   = floor(g_CameraPos.xz);
    float2 camFrac  = g_CameraPos.xz - camInt;
    float  camIntY  = floor(g_CameraPos.y);
    float  camFracY = g_CameraPos.y - camIntY;
    float3 qWorld;
    qWorld.xz = camInt + (floor((camFrac + relPos.xz) * 8.0) + 0.5) * (1.0 / 8.0);
    qWorld.y  = camIntY + (floor((camFracY + relPos.y) * 8.0) + 0.5) * (1.0 / 8.0);

    float  effDepth  = clamp(max(waterDepth, 0.0), 0.0, 14.0);
    float2 projXZ    = qWorld.xz + sunDir.xz * (effDepth * rcp(max(sunDir.y, 0.32)) * 0.42) + float2(0.0, qWorld.y * 0.22);
    float2 pSnap     = (floor(projXZ * 8.0) + 0.5) * (1.0 / 8.0);
    float  wt        = timeSec * 0.55 * max(g_WaterTuningA.y, 0.01);

    float  cWeb      = EvalCausticWebScalar16(pSnap, wt);
    // 1.2 W3: Crisp 16x16 world-texel-locked underwater caustic lattice (crossed wave-grid intersections)
    if (g_ArtStyleD.z > 0.005) {
        float2 p16 = floor((camFrac + relPos.xz + sunDir.xz * (effDepth * rcp(max(sunDir.y, 0.32)) * 0.38)) * 16.0) * (1.0 / 16.0);
        float2 w16 = p16 - floor(p16 * (1.0 / 32.0)) * 32.0;
        float  a1  = abs(sin((w16.x * 3.1 + w16.y * 2.4) + wt * 1.15) * cos((w16.x * 2.3 - w16.y * 3.2) - wt * 0.92));
        float  a2  = abs(sin((w16.x * 4.2 - w16.y * 1.9) - wt * 0.85) + cos((w16.x * 1.7 + w16.y * 4.4) + wt * 1.05)) * 0.5;
        float  lat = saturate(1.0 - min(a1 * 2.6, a2 * 2.2));
        float  qLat = (lat >= 0.72) ? 1.00 : ((lat >= 0.44) ? 0.42 : 0.00);
        cWeb = lerp(cWeb, max(cWeb * 0.45, qLat), saturate(g_ArtStyleD.z * 0.85));
    }
    // Calm shoreline fade-in (no bleached chalk-white ankle-deep beaches) + gentle depth decay
    float  depthFade = smoothstep(0.22, 1.05, effDepth) * exp(-max(effDepth - 1.2, 0.0) * 0.13);
    // Subtle sunlit warm-aqua tint (natural sunlight, never neon mint)
    return float3(0.92, 0.99, 1.00) * (cWeb * depthFade);
}

float GetBlocklightGroupScale(uint blockTypeId) {
    uint g = (blockTypeId >> 24u) & 7u;
    if (g == 0u) return g_BlocklightGroupScale0.x;
    if (g == 1u) return g_BlocklightGroupScale0.y;
    if (g == 2u) return g_BlocklightGroupScale0.z;
    if (g == 3u) return g_BlocklightGroupScale0.w;
    if (g == 4u) return g_BlocklightGroupScale1.x;
    if (g == 5u) return g_BlocklightGroupScale1.y;
    return 1.0;
}

uint PackSlotLod(uint slot, uint lod)   { return (slot == TEXEL_SLOT_INVALID) ? TEXEL_SLOT_INVALID : ((slot & 0x1FFFFFFFu) | ((lod & 7u) << 29u)); }
uint UnpackSlotIndex(uint packed)       { return (packed == TEXEL_SLOT_INVALID) ? TEXEL_SLOT_INVALID : (packed & 0x1FFFFFFFu); }
uint UnpackSlotLod(uint packed)         { return (packed == TEXEL_SLOT_INVALID) ? 0u : ((packed >> 29u) & 7u); }

float2 ScreenUvToNdc(float2 uv) {
    bool yDown = (g_CacheFlags & TEXEL_CACHE_FLAG_D3D12_Y_DOWN) != 0u;
    return float2(uv.x * 2.0 - 1.0, yDown ? (1.0 - uv.y * 2.0) : (uv.y * 2.0 - 1.0));
}

float2 NdcToScreenUv(float2 ndc) {
    bool yDown = (g_CacheFlags & TEXEL_CACHE_FLAG_D3D12_Y_DOWN) != 0u;
    return float2(ndc.x * 0.5 + 0.5, yDown ? (0.5 - ndc.y * 0.5) : (ndc.y * 0.5 + 0.5));
}

float3 ReconstructRelPosTexel(uint2 px, float depth) {
    float2 uv   = (float2(px) + 0.5 - g_JitterPx) / float2(g_RenderSize);
    float2 ndc  = ScreenUvToNdc(uv);
    float4 relH = mul(float4(ndc, depth, 1.0), g_InvViewProj);
    return relH.xyz * ((abs(relH.w) > 1e-6) ? rcp(relH.w) : 1.0);
}

float3 ReconstructUnjitteredDirTexel(uint2 px) {
    float  farZ = (g_DepthInverted != 0u) ? 0.001 : 0.999;
    float2 uv   = (float2(px) + 0.5) / float2(g_RenderSize);
    float2 ndc  = ScreenUvToNdc(uv);
    float4 relH = mul(float4(ndc, farZ, 1.0), g_InvViewProj);
    return normalize(relH.xyz * ((abs(relH.w) > 1e-6) ? rcp(relH.w) : 1.0));
}

bool IsSkyPixel(uint matFlags, float depth) {
    if ((matFlags & MAT_FLAG_SKY_UNLIT) != 0u) return true;
    return (g_DepthInverted != 0u) ? (depth <= 1e-5) : (depth >= 0.99999);
}

float ComputeTexelFootprintPx(float distToCam) {
    float focalPx = float(g_RenderSize.y) * 0.5 * max(abs(g_ViewProj[1][1]), 0.5);
    return (focalPx / max(distToCam, 0.25)) / 16.0;
}

uint SelectTexelLod(float texelPx) {
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_LOD_ENABLED) == 0u) return 0u;
    float thresh = max(g_LodFootprintPx, 0.5);
    if (texelPx >= thresh) return 0u;
    return uint(clamp(ceil(log2(thresh / max(texelPx, 1e-4))), 0.0, 4.0));
}

uint PackRGB9E5(float3 rgb) {
    float3 c = clamp(rgb, 0.0, 65408.0);
    float maxC = max(c.r, max(c.g, c.b));
    if (maxC <= 1e-7) return 0u;
    int expShared = max(-16, int(floor(log2(maxC))) + 1);
    float denom = exp2(float(expShared - 9));
    if (int(floor(maxC / denom + 0.5)) >= 512) { expShared += 1; denom *= 2.0; }
    uint e = uint(clamp(expShared + 15, 0, 31));
    uint r = uint(clamp(int(floor(c.r / denom + 0.5)), 0, 511));
    uint g = uint(clamp(int(floor(c.g / denom + 0.5)), 0, 511));
    uint b = uint(clamp(int(floor(c.b / denom + 0.5)), 0, 511));
    return r | (g << 9u) | (b << 18u) | (e << 27u);
}

float3 UnpackRGB9E5(uint packed) {
    if (packed == 0u) return float3(0.0, 0.0, 0.0);
    float scale = exp2(float(int((packed >> 27u) & 31u) - 24));
    return float3(float(packed & 511u), float((packed >> 9u) & 511u), float((packed >> 18u) & 511u)) * scale;
}

// [0..7]=age, [8..15]=skyVis8, [16..31]=lastFrame
uint  PackAgeSkyLastFrame(uint age, uint skyVis8, uint frameIndex) { return (age & 0xFFu) | ((skyVis8 & 0xFFu) << 8u) | ((frameIndex & 0xFFFFu) << 16u); }
uint  PackAgeLastFrame(uint age, uint frameIndex)                  { return PackAgeSkyLastFrame(age, 0u, frameIndex); }
uint  UnpackAge(uint packed)                                       { return packed & 0xFFu; }
float UnpackSkyVis(uint packed)                                    { return float((packed >> 8u) & 0xFFu) * (1.0 / 255.0); }
uint  UnpackLastFrame(uint packed)                                 { return (packed >> 16u) & 0xFFFFu; }

uint DominantFaceIndex(float3 n) {
    float3 a = abs(n);
    if (a.x >= a.y && a.x >= a.z) return (n.x >= 0.0) ? 0u : 1u;
    if (a.y >= a.x && a.y >= a.z) return (n.y >= 0.0) ? 2u : 3u;
    return (n.z >= 0.0) ? 4u : 5u;
}

float3 FaceNormalFromIndex(uint face) {
    if (face == 0u) return float3( 1,0,0); if (face == 1u) return float3(-1,0,0);
    if (face == 2u) return float3( 0,1,0); if (face == 3u) return float3( 0,-1,0);
    return (face == 4u) ? float3(0,0,1) : float3(0,0,-1);
}

void FacePlaneCoords(float3 worldPos, uint face, out int3 blockPos, out float2 faceUv) {
    float3 p = worldPos - FaceNormalFromIndex(face) * 1e-3;
    blockPos = int3(floor(p));
    float3 fp = p - float3(blockPos);
    faceUv = saturate((face <= 1u) ? fp.zy : ((face <= 3u) ? fp.xz : fp.xy));
}

float3 SnapToTexelCenter(float3 worldPos, uint face, uint lod) {
    int3 blockPos; float2 faceUv;
    FacePlaneCoords(worldPos, face, blockPos, faceUv);
    float fRes = float(max(16u >> lod, 1u));
    float2 cc  = (floor(faceUv * fRes) + 0.5) / fRes;
    float3 s   = float3(blockPos);
    // Preserve exact worldPos along the normal axis so non-integer-Y blocks (dirt_path 0.9375, farmland, slabs, stairs)
    // snap strictly in-plane across tangent texels instead of jumping to blockPos.y + 1.0!
    if (face <= 1u)      { s.x = worldPos.x; s.z += cc.x; s.y += cc.y; }
    else if (face <= 3u) { s.y = worldPos.y; s.x += cc.x; s.z += cc.y; }
    else                 { s.z = worldPos.z; s.x += cc.x; s.y += cc.y; }
    return s;
}

uint HashMix32(uint h) { h ^= h >> 16u; h *= 0x7FEB352Du; h ^= h >> 15u; h *= 0x846CA68Bu; return h ^ (h >> 16u); }
uint PackBlockCoords32(int3 bp) { return (uint(bp.x) & 0x7FFu) | ((uint(bp.y + 128) & 0x3FFu) << 11u) | ((uint(bp.z) & 0x7FFu) << 21u); }

bool IsPosKeyInsideAabb(uint posKey, float3 aabbMin, float3 aabbMax) {
    int bx = int(posKey & 0x7FFu), by = int((posKey >> 11u) & 0x3FFu) - 128, bz = int((posKey >> 21u) & 0x7FFu);
    float3 c = 0.5 * (aabbMin + aabbMax), he = 0.5 * (aabbMax - aabbMin);
    int dx = ((bx - (int(floor(c.x)) & 0x7FF)) << 21) >> 21;
    int dz = ((bz - (int(floor(c.z)) & 0x7FF)) << 21) >> 21;
    return (abs(float(dx)) <= he.x + 1.0) && (abs(float(by) - c.y) <= he.y + 1.0) && (abs(float(dz)) <= he.z + 1.0);
}

struct TexelKey { uint bucket; uint tag; uint posKey; };

TexelKey MakeTexelKey(int3 bp, uint face, uint2 cell, uint lod) {
    uint h0   = HashMix32(uint(bp.x) * 73856093u ^ uint(bp.y) * 19349663u ^ uint(bp.z) * 83492791u);
    uint meta = (face & 7u) | ((lod & 7u) << 3u) | ((cell.x & 15u) << 6u) | ((cell.y & 15u) << 10u);
    TexelKey k;
    k.bucket = HashMix32(h0 ^ (meta * 0x9E3779B9u));
    k.tag    = HashMix32((h0 * 0x85EBCA6Bu) ^ (meta * 0xC2B2AE35u) ^ 0xA5A5A5A5u);
    if (k.tag == 0u) k.tag = 1u;
    k.posKey = PackBlockCoords32(bp);
    return k;
}

TexelKey BuildTexelKeyFromWorld(float3 worldPos, float3 geomNormal, uint lod) {
    uint face = DominantFaceIndex(geomNormal);
    int3 bp; float2 uv; FacePlaneCoords(worldPos, face, bp, uv);
    uint res = max(16u >> lod, 1u);
    return MakeTexelKey(bp, face, min(uint2(floor(uv * float(res))), uint2(res - 1u, res - 1u)), lod);
}
uint RtResFromLod(uint rtLod) { return max(32u >> min(rtLod, 5u), 1u); }
uint SelectRtTexelLod(float distToCam, uint tier, uint2 px) {
    // Distance-stable RT LOD bands (zero 17m walking resets; tier 2 supersamples 32x32 inside 16x16)
    (void)px;
    uint baseLod = (tier >= 1u) ? 1u : 2u;
    if (distToCam < 28.0) return baseLod;
    if (distToCam < 56.0) return min(baseLod + 1u, 3u);
    return 3u;
}
float3 SnapToRtTexelCenter(float3 worldPos, uint face, uint rtLod) {
    int3 blockPos; float2 faceUv;
    FacePlaneCoords(worldPos, face, blockPos, faceUv);
    float fRes = float(RtResFromLod(rtLod));
    float2 cc  = (floor(faceUv * fRes) + 0.5) / fRes;
    float3 s   = float3(blockPos);
    if (face <= 1u)      { s.x = worldPos.x; s.z += cc.x; s.y += cc.y; }
    else if (face <= 3u) { s.y = worldPos.y; s.x += cc.x; s.z += cc.y; }
    else                 { s.z = worldPos.z; s.x += cc.x; s.y += cc.y; }
    return s;
}
TexelKey MakeRtTexelKey(int3 bp, uint face, uint2 cell, uint rtLod) {
    uint h0   = HashMix32(uint(bp.x) * 73856093u ^ uint(bp.y) * 19349663u ^ uint(bp.z) * 83492791u);
    uint meta = (face & 7u) | ((rtLod & 7u) << 3u) | ((cell.x & 31u) << 6u) | ((cell.y & 31u) << 11u) | 0x10000u;
    TexelKey k;
    k.bucket = HashMix32(h0 ^ (meta * 0x9E3779B9u));
    k.tag    = HashMix32((h0 * 0x85EBCA6Bu) ^ (meta * 0xC2B2AE35u) ^ 0x5A5A5A5Au);
    if (k.tag == 0u) k.tag = 1u;
    k.posKey = PackBlockCoords32(bp);
    return k;
}
TexelKey BuildRtTexelKeyFromWorld(float3 worldPos, float3 geomNormal, uint rtLod) {
    uint face = DominantFaceIndex(geomNormal);
    int3 bp; float2 uv; FacePlaneCoords(worldPos, face, bp, uv);
    uint res = RtResFromLod(rtLod);
    return MakeRtTexelKey(bp, face, min(uint2(floor(uv * float(res))), uint2(res - 1u, res - 1u)), rtLod);
}
TexelKey BuildRtCoarseGiKeyFromWorld(float3 worldPos, float3 geomNormal) {
    uint face = DominantFaceIndex(geomNormal);
    int3 bp; float2 uv; FacePlaneCoords(worldPos, face, bp, uv);
    uint2 cell = min(uint2(floor(uv * 4.0)), uint2(3u, 3u));
    uint h0   = HashMix32(uint(bp.x) * 73856093u ^ uint(bp.y) * 19349663u ^ uint(bp.z) * 83492791u);
    uint meta = (face & 7u) | (2u << 3u) | ((cell.x & 15u) << 6u) | ((cell.y & 15u) << 10u) | 0x20000u;
    TexelKey k;
    k.bucket = HashMix32(h0 ^ (meta * 0x9E3779B9u));
    k.tag    = HashMix32((h0 * 0x85EBCA6Bu) ^ (meta * 0xC2B2AE35u) ^ 0x3C3C3C3Cu);
    if (k.tag == 0u) k.tag = 1u;
    k.posKey = PackBlockCoords32(bp);
    return k;
}



uint TexelCacheInsert(RWStructuredBuffer<TexelCacheEntry> table, TexelKey k, uint tableMask, uint maxProbes, uint frameIndex, uint evictFrames) {
    uint base = k.bucket & tableMask, staleSlot = TEXEL_SLOT_INVALID, staleTag = 0u;
    [loop]
    for (uint p = 0u; p < maxProbes; ++p) {
        uint slot = (base + p) & tableMask, curTag = table[slot].keyLo;
        if (curTag == k.tag) return slot;
        if (curTag == 0u) {
            uint prev = 0u; InterlockedCompareExchange(table[slot].keyLo, 0u, k.tag, prev);
            if (prev == 0u) { table[slot].keyHi = k.posKey; table[slot].historyRGB9E5 = 0u; table[slot].age16_lastFrame16 = PackAgeLastFrame(0u, frameIndex); return slot; }
            if (prev == k.tag) return slot;
        } else if (staleSlot == TEXEL_SLOT_INVALID && (((frameIndex - UnpackLastFrame(table[slot].age16_lastFrame16)) & 0xFFFFu) >= evictFrames)) {
            staleSlot = slot; staleTag = curTag;
        }
    }
    if (staleSlot != TEXEL_SLOT_INVALID) {
        uint prev = 0u; InterlockedCompareExchange(table[staleSlot].keyLo, staleTag, k.tag, prev);
        if (prev == staleTag || prev == k.tag) { table[staleSlot].keyHi = k.posKey; table[staleSlot].accumR = 0u; table[staleSlot].accumG = 0u; table[staleSlot].accumB = 0u; table[staleSlot].sampleCount = 0u; table[staleSlot].historyRGB9E5 = 0u; table[staleSlot].age16_lastFrame16 = PackAgeLastFrame(0u, frameIndex); return staleSlot; }
    }
    return TEXEL_SLOT_INVALID;
}

uint TexelCacheLookup(RWStructuredBuffer<TexelCacheEntry> table, TexelKey k, uint tableMask, uint maxProbes) {
    uint base = k.bucket & tableMask;
    [loop]
    for (uint p = 0u; p < maxProbes; ++p) {
        uint slot = (base + p) & tableMask, curTag = table[slot].keyLo;
        if (curTag == k.tag) return slot;
        if (curTag == 0u)    return TEXEL_SLOT_INVALID;
    }
    return TEXEL_SLOT_INVALID;
}
#endif