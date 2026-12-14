// VanillaRT Stage B1: CSVisibility + Unique-Cell SHaRC Compaction (cs_6_5)
#include "texel_key.hlsli"

RWByteAddressBuffer g_SharcIndirectArgs : register(u8, space0);

[numthreads(1, 1, 1)]
void CSClearWorkMeta() {
    g_SharcWorkList[SHARC_WORK_COUNT_IDX] = uint2(0u, 0u);
}

[numthreads(8, 8, 1)]
void CSVisibility(uint3 dtid : SV_DispatchThreadID) {
    uint2 px = dtid.xy;
    if (px.x >= g_RenderSize.x || px.y >= g_RenderSize.y) return;

    float4 c1    = g_Colortex1.Load(int3(px, 0));
    float4 c3    = g_Colortex3.Load(int3(px, 0));
    float  depth = g_DepthTex0.Load(int3(px, 0));
    uint matFlags = uint(round(c1.a * 255.0));
    bool skipCache = IsSkyPixel(matFlags, depth) ||
                     (c3.a > 0.5) ||
                     ((matFlags & (MAT_FLAG_FIRST_PERSON_HAND | MAT_FLAG_WATER_TRANSMISSIVE)) != 0u);
    if (WaveActiveAllTrue(skipCache)) { g_OutTexelSlot[px] = TEXEL_SLOT_INVALID; return; }
    if (skipCache)                    { g_OutTexelSlot[px] = TEXEL_SLOT_INVALID; return; }

    float3 N        = (dot(c3.rgb, c3.rgb) > 1e-6) ? normalize(c3.rgb) : float3(0.0, 1.0, 0.0);
    float3 worldPos = g_CameraPos.xyz + ReconstructRelPosTexel(px, depth);
    uint   lod      = 2u;
    TexelKey key    = BuildTexelKeyFromWorld(worldPos, N, lod);
    if ((g_CacheFlags & TEXEL_CACHE_FLAG_FREEZE_SHARC_WRITES) != 0u) {
        uint slot = TexelCacheLookup(g_TexelCache, key, g_TableMask, g_MaxProbes);
        g_OutTexelSlot[px] = (slot != TEXEL_SLOT_INVALID) ? PackSlotLod(slot, lod) : TEXEL_SLOT_INVALID;
        return;
    }
    uint   slot     = TexelCacheInsert(g_TexelCache, key, g_TableMask, g_MaxProbes, g_FrameIndex, g_EvictFrames);
    uint   packed   = PackSlotLod(slot, lod);
    g_OutTexelSlot[px] = packed;
    if (slot == TEXEL_SLOT_INVALID) return;

    // Uniform per-cell temporal update rate once warmed (age >= 4): 0=1/8, 1=1/4 (default), 2=1/2
    uint curAge = UnpackAge(g_TexelCache[slot].age16_lastFrame16);
    if (curAge >= 4u) {
        uint shRate = GetSharcUpdateRate();
        uint mask   = (shRate == 0u) ? 7u : ((shRate == 1u) ? 3u : 1u);
        if ((slot & mask) != (g_FrameIndex & mask)) return;
    }

    // Atomically claim this unique world cell once per frame via bit 31 of sampleCount
    uint prevClaim = 0u;
    InterlockedOr(g_TexelCache[slot].sampleCount, 0x80000000u, prevClaim);
    if ((prevClaim & 0x80000000u) == 0u) {
        uint workIdx = 0u;
        InterlockedAdd(g_SharcWorkList[SHARC_WORK_COUNT_IDX].x, 1u, workIdx);
        if (workIdx < SHARC_MAX_WORK_ITEMS) {
            uint packedPx = (px.x & 0xFFFFu) | ((px.y & 0xFFFFu) << 16u);
            g_SharcWorkList[workIdx] = uint2(packed, packedPx);
        }
    }
}

[numthreads(1, 1, 1)]
void CSBuildTraceArgs() {
    uint count = min(g_SharcWorkList[SHARC_WORK_COUNT_IDX].x, SHARC_MAX_WORK_ITEMS);
    g_SharcWorkList[SHARC_WORK_COUNT_IDX].x = count;
    uint groupsX = (count + 63u) >> 6u;
    g_SharcIndirectArgs.Store3(0u, uint3(groupsX, 1u, 1u));
}