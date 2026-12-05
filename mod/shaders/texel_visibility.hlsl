// VanillaRT Stage B1: CSVisibility (cs_6_5) — P2 LOD + stale reclamation
#include "texel_key.hlsli"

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
    if (skipCache) {
        g_OutTexelSlot[px] = TEXEL_SLOT_INVALID;
        return;
    }

    float3 N         = (dot(c3.rgb, c3.rgb) > 1e-6) ? normalize(c3.rgb) : float3(0.0, 1.0, 0.0);
    float3 relPos    = ReconstructRelPosTexel(px, depth);
    float  distToCam = length(relPos);
    float3 worldPos  = g_CameraPos.xyz + relPos;

    float texelPx = ComputeTexelFootprintPx(distToCam);
    uint  lod     = SelectTexelLod(texelPx);

    TexelKey key = BuildTexelKeyFromWorld(worldPos, N, lod);
    uint slot = TexelCacheInsert(g_TexelCache, key, g_TableMask, g_MaxProbes, g_FrameIndex, g_EvictFrames);
    if (slot != TEXEL_SLOT_INVALID && (g_CacheFlags & (TEXEL_CACHE_FLAG_SUN_CHANGED | TEXEL_CACHE_FLAG_FORCE_RESET)) == 0u) {
        uint curMeta = g_TexelCache[slot].age16_lastFrame16;
        if (UnpackAge(curMeta) == 0u && UnpackLastFrame(curMeta) == (g_FrameIndex & 0xFFFFu)) {
            uint face = DominantFaceIndex(N);
            float3 snapped = SnapToTexelCenter(worldPos, face, lod);
            uint srcSlot = TEXEL_SLOT_INVALID;
            if (lod < 4u) {
                uint cand = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(snapped, N, lod + 1u), g_TableMask, 8u);
                if (cand != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[cand].age16_lastFrame16) > 0u) srcSlot = cand;
            }
            if (srcSlot == TEXEL_SLOT_INVALID && lod > 0u) {
                uint cand = TexelCacheLookup(g_TexelCache, BuildTexelKeyFromWorld(snapped, N, lod - 1u), g_TableMask, 8u);
                if (cand != TEXEL_SLOT_INVALID && UnpackAge(g_TexelCache[cand].age16_lastFrame16) > 0u) srcSlot = cand;
            }
            if (srcSlot != TEXEL_SLOT_INVALID) {
                uint srcMeta = g_TexelCache[srcSlot].age16_lastFrame16;
                uint seedAge = min(UnpackAge(srcMeta), 4u);
                uint seedSky = (srcMeta >> 8u) & 0xFFu;
                uint newMeta = PackAgeSkyLastFrame(seedAge, seedSky, g_FrameIndex);
                uint prevMeta = 0u;
                InterlockedCompareExchange(g_TexelCache[slot].age16_lastFrame16, curMeta, newMeta, prevMeta);
                if (prevMeta == curMeta) {
                    g_TexelCache[slot].historyRGB9E5 = g_TexelCache[srcSlot].historyRGB9E5;
                }
            }
        }
    }
    g_OutTexelSlot[px] = PackSlotLod(slot, lod);
}