#ifndef VANILLART_DITHERTRACER_HLSLI
#define VANILLART_DITHERTRACER_HLSLI

// DitherTracer Style Pack Texel-Locked Helpers (w59)
// Assumes texel_key.hlsli is already included by the caller.

bool IsDitherTracerTexelSnap() {
    return ((g_CacheFlags & TEXEL_CACHE_FLAG_SMOOTH_PT) == 0u);
}

// Tangent-plane-clamped 16x16 world-texel snap (<= 1 texel = 0.0625m) so thin
// glass panes (0.125m thick) never jump across opposite faces or off the plane.
float3 SnapWorldToFaceTexelTangentDT(float3 worldPos, float3 N) {
    float3 snapW = SnapToTexelCenter(worldPos - N * 0.004, DominantFaceIndex(N), 0u);
    float3 delta = snapW - worldPos;
    delta -= N * dot(delta, N);
    float d2 = dot(delta, delta);
    if (d2 > (0.0625 * 0.0625)) {
        delta *= (0.0625 * rsqrt(d2));
    }
    return worldPos + delta;
}

// Computes glass reflection origin, reflection ray, and Fresnel ndotv.
// In DitherTracer mode, snaps origin, view vector V, reflection ray R, AND ndotv
// onto the 16x16 world-texel grid. In VibrantPT mode, stays 100% smooth/continuous.
void ComputeGlassReflFrameDT(
    float3     worldPos,
    float3     relPos,
    float3     gN,
    float3     V,
    float      normalBias,
    out float3 outReflOriginRel,
    out float3 outReflDir,
    out float  outNdotV
) {
    if (IsDitherTracerTexelSnap()) {
        float3 snapW   = SnapWorldToFaceTexelTangentDT(worldPos, gN);
        float3 snapRel = snapW - g_CameraPos.xyz;
        float3 snapV   = normalize(-snapRel);
        outReflOriginRel = snapRel + gN * normalBias;
        outReflDir       = reflect(-snapV, gN);
        outNdotV         = max(dot(gN, snapV), 0.001);
    } else {
        outReflOriginRel = relPos + gN * normalBias;
        outReflDir       = reflect(-V, gN);
        outNdotV         = max(dot(gN, V), 0.001);
    }
}

float3 SnapHitWorldDT(float3 hitWorld, float3 hitN) {
    return IsDitherTracerTexelSnap() ? SnapWorldToFaceTexelTangentDT(hitWorld, hitN) : hitWorld;
}

#endif // VANILLART_DITHERTRACER_HLSLI
