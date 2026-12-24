#include "texel_key.hlsli"

[numthreads(256, 1, 1)]
void CSResolve(uint3 dtid : SV_DispatchThreadID) {
    uint slot = dtid.x;
    if (slot >= TEXEL_CACHE_CAPACITY) return;
    // Fast 4-byte keyLo early-out avoids loading the full 32B entry on ~98% empty slots
    if (g_TexelCache[slot].keyLo == 0u) return;
    TexelCacheEntry e = g_TexelCache[slot];

    uint oldAge = UnpackAge(e.age16_lastFrame16), lastF = UnpackLastFrame(e.age16_lastFrame16);
    float oldSky = UnpackSkyVis(e.age16_lastFrame16);
    bool inv = (g_CacheFlags & (TEXEL_CACHE_FLAG_SUN_CHANGED | TEXEL_CACHE_FLAG_FORCE_RESET)) != 0u;
    if (!inv && g_DirtyAabbCount > 0u) {
        uint n = min(g_DirtyAabbCount, 16u);
        [loop] for (uint i = 0u; i < n; ++i)
            if (IsPosKeyInsideAabb(e.keyHi, g_DirtyAabbs[i * 2u].xyz, g_DirtyAabbs[i * 2u + 1u].xyz)) { inv = true; break; }
    }

    uint count = e.sampleCount & 0xFFFFu, skyHits = (e.sampleCount >> 16u) & 0x7FFFu;
    if (count > 0u) {
        uint used = min(count, TEXEL_MAX_SAMPLES_PER_FRAME);
        float3 mean = float3(float(e.accumR), float(e.accumG), float(e.accumB)) * rcp(float(used) * TEXEL_ACCUM_FIXED_SCALE);
        float skyFrac = saturate(float(skyHits) / max(float(count), 1.0));
        if (inv) oldAge = 0u;
        float3 oldH = UnpackRGB9E5(e.historyRGB9E5);
        float lO = dot(oldH, float3(0.2126, 0.7152, 0.0722)), lN = dot(mean, float3(0.2126, 0.7152, 0.0722));
        bool isRtRes = IsWorldTexelRTMode();
        if ((isRtRes ? (oldAge >= 3u) : (oldAge >= 8u)) && used == 1u) { float hi = isRtRes ? max(lO * 2.4 + 0.75, 2.0) : max(lO * 4.5 + 1.50, 3.0); if (lN > hi) { mean *= hi * rcp(max(lN, 1e-4)); lN = hi; } }
        float sampleScale = (used <= 4u && oldAge >= 6u) ? clamp(float(used) * 0.30, 0.60, 1.0) : 1.0;
        float aFloor = isRtRes ? ((oldAge >= 12u) ? 0.025 : 0.075) : (min(max(g_AlphaMin, 0.08), 0.11) * sampleScale);
        bool darkToLit = !isRtRes && (lO < 0.08 && lN > 0.30);
        if (oldAge > 0u && (used >= 2u || darkToLit) && abs(lN - lO) > max(0.55 * lO, 0.22)) {
            aFloor = max(aFloor, (used >= 3u) ? 0.40 : 0.28);
            oldAge = min(oldAge, (used >= 3u) ? 3u : 4u);
        }
        uint newAge = min(oldAge + 1u, min(max(g_AgeMax, 1u), 255u));
        float alpha = max(rcp(float(newAge)), aFloor);
        g_TexelCache[slot].historyRGB9E5     = PackRGB9E5((oldAge == 0u) ? mean : lerp(oldH, mean, alpha));
        g_TexelCache[slot].age16_lastFrame16 = PackAgeSkyLastFrame(newAge, uint(round(saturate((oldAge == 0u) ? skyFrac : lerp(oldSky, skyFrac, max(alpha, 0.05))) * 255.0)), g_FrameIndex);
        g_TexelCache[slot].accumR = 0u; g_TexelCache[slot].accumG = 0u; g_TexelCache[slot].accumB = 0u; g_TexelCache[slot].sampleCount = 0u;
    } else {
        if (inv && oldAge > 0u) {
            g_TexelCache[slot].historyRGB9E5     = 0u;
            g_TexelCache[slot].age16_lastFrame16 = PackAgeSkyLastFrame(0u, uint(round(oldSky * 255.0)), lastF);
        }
        if ((e.sampleCount & 0x80000000u) != 0u) {
            g_TexelCache[slot].sampleCount = 0u;
        }
    }
}