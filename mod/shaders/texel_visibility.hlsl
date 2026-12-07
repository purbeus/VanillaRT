// VanillaRT Stage B1: CSVisibility (cs_6_5) - Fixed LOD=2 Secondary SHaRC
#include "texel_key.hlsli"

[numthreads(8, 8, 1)]
void CSVisibility(uint3 dtid : SV_DispatchThreadID) {
    uint2 px = dtid.xy;
    if (px.x >= g_RenderSize.x 
||
 px.y >= g_RenderSize.y) return;
    float4 c1 = g_Colortex1.Load(int3(px, 0));
    float4 c3 = g_Colortex3.Load(int3(px, 0));
    float  depth = g_DepthTex0.Load(int3(px, 0));
    uint matFlags = uint(round(c1.a * 255.0));
    bool skipCache = IsSkyPixel(matFlags, depth) 
||
 (c3.a > 0.5) 
||
 ((matFlags & (MAT_FLAG_FIRST_PERSON_HAND 
|
 MAT_FLAG_WATER_TRANSMISSIVE)) != 0u);
    if (WaveActiveAllTrue(skipCache)) { g_OutTexelSlot[px] = TEXEL_SLOT_INVALID; return; }
    if (skipCache) { g_OutTexelSlot[px] = TEXEL_SLOT_INVALID; return; }
    float3 N = (dot(c3.rgb, c3.rgb) > 1e-6) ? normalize(c3.rgb) : float3(0.0, 1.0, 0.0);
    float3 worldPos = g_CameraPos.xyz + ReconstructRelPosTexel(px, depth);
    uint lod = 2u;
    TexelKey key = BuildTexelKeyFromWorld(worldPos, N, lod);
    uint slot = TexelCacheInsert(g_TexelCache, key, g_TableMask, g_MaxProbes, g_FrameIndex, g_EvictFrames);
    g_OutTexelSlot[px] = PackSlotLod(slot, lod);
}
