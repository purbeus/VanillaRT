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
    float3 relPos   = ReconstructRelPosTexel(px, depth);
    float3 worldPos = g_CameraPos.xyz + relPos;
    if (IsWorldTexelRTMode()) {
        float  distToCam = length(relPos);
        uint   rtLod     = SelectRtTexelLod(distToCam, GetWorldTexelResTier(), px);
        bool   isFoliage = ((matFlags & MAT_FLAG_FOLIAGE_CUTOUT) != 0u);
        TexelKey pKey    = BuildTexelKeyFromWorld(worldPos, N, 2u);
        if ((g_CacheFlags & TEXEL_CACHE_FLAG_FREEZE_SHARC_WRITES) != 0u) {
            uint fSlot = isFoliage ? TexelCacheLookup(g_TexelCache, pKey, g_TableMask, g_MaxProbes) : TexelCacheLookup(g_TexelCache, BuildRtTexelKeyFromWorld(worldPos, N, rtLod), g_TableMask, g_MaxProbes);
            g_OutTexelSlot[px] = (fSlot != TEXEL_SLOT_INVALID) ? PackSlotLod(fSlot, isFoliage ? 2u : rtLod) : TEXEL_SLOT_INVALID;
            return;
        }
        uint pSlot = TexelCacheInsert(g_TexelCache, pKey, g_TableMask, g_MaxProbes, g_FrameIndex, g_EvictFrames);
        if (pSlot != TEXEL_SLOT_INVALID) {
            uint pAge = UnpackAge(g_TexelCache[pSlot].age16_lastFrame16);
            if (pAge < 4u || ((pSlot & 7u) == (g_FrameIndex & 7u))) {
                if (g_SharcWorkList[SHARC_WORK_COUNT_IDX].x < (SHARC_MAX_WORK_ITEMS - 2048u)) {
                uint prevP = 0u;
                InterlockedOr(g_TexelCache[pSlot].sampleCount, 0x80000000u, prevP);
                if ((prevP & 0x80000000u) == 0u) {
                    uint wIdx = 0u;
                    InterlockedAdd(g_SharcWorkList[SHARC_WORK_COUNT_IDX].x, 1u, wIdx);
                    if (wIdx < SHARC_MAX_WORK_ITEMS) {
                        g_SharcWorkList[wIdx] = uint2(PackSlotLod(pSlot, 7u), (px.x & 0xFFFFu) | ((px.y & 0xFFFFu) << 16u));
                    }
                }
                }
            }
        }
        if (isFoliage) { g_OutTexelSlot[px] = (pSlot != TEXEL_SLOT_INVALID) ? PackSlotLod(pSlot, 2u) : TEXEL_SLOT_INVALID; return; }
        TexelKey giKey = BuildRtCoarseGiKeyFromWorld(worldPos, N);
        uint giSlot = TexelCacheInsert(g_TexelCache, giKey, g_TableMask, g_MaxProbes, g_FrameIndex, g_EvictFrames);
        if (giSlot != TEXEL_SLOT_INVALID) {
            uint giAge = UnpackAge(g_TexelCache[giSlot].age16_lastFrame16);
            if (giAge < 6u || ((giSlot & 1u) == (g_FrameIndex & 1u))) {
                if (g_SharcWorkList[SHARC_WORK_COUNT_IDX].x < (SHARC_MAX_WORK_ITEMS - 1536u)) {
                    uint prevG = 0u;
                    InterlockedOr(g_TexelCache[giSlot].sampleCount, 0x80000000u, prevG);
                    if ((prevG & 0x80000000u) == 0u) {
                        uint wIdxG = 0u;
                        InterlockedAdd(g_SharcWorkList[SHARC_WORK_COUNT_IDX].x, 1u, wIdxG);
                        if (wIdxG < SHARC_MAX_WORK_ITEMS) {
                            g_SharcWorkList[wIdxG] = uint2(PackSlotLod(giSlot, 6u), (px.x & 0xFFFFu) | ((px.y & 0xFFFFu) << 16u));
                        }
                    }
                }
            }
        }
        TexelKey fKey = BuildRtTexelKeyFromWorld(worldPos, N, rtLod);
        uint fSlot = TexelCacheInsert(g_TexelCache, fKey, g_TableMask, g_MaxProbes, g_FrameIndex, g_EvictFrames);
        uint packedF = PackSlotLod(fSlot, rtLod);
        g_OutTexelSlot[px] = packedF;
        if (fSlot == TEXEL_SLOT_INVALID) return;
        uint fAge = UnpackAge(g_TexelCache[fSlot].age16_lastFrame16);
        uint settleAge = (GetWorldTexelResTier() >= 2u && rtLod == 1u) ? 4u : 1u;
        if (fAge >= settleAge) {
            uint shRate = GetSharcUpdateRate();
            uint mask = (shRate == 0u) ? 7u : ((shRate == 1u) ? 3u : 1u);
            if ((fSlot & mask) != (g_FrameIndex & mask)) return;
        }
        if (g_SharcWorkList[SHARC_WORK_COUNT_IDX].x >= (SHARC_MAX_WORK_ITEMS - 1024u)) return;
        uint prevF = 0u;
        InterlockedOr(g_TexelCache[fSlot].sampleCount, 0x80000000u, prevF);
        if ((prevF & 0x80000000u) == 0u) {
            uint wIdx = 0u;
            InterlockedAdd(g_SharcWorkList[SHARC_WORK_COUNT_IDX].x, 1u, wIdx);
            if (wIdx < SHARC_MAX_WORK_ITEMS) {
                g_SharcWorkList[wIdx] = uint2(packedF, (px.x & 0xFFFFu) | ((px.y & 0xFFFFu) << 16u));
            }
        }
        return;
    }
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