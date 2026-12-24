// VibrantPT Companion Neutral PSO for LuminanceHistogram.material.bin output pass (cs_6_5)
// Writes calibrated baseline adaptation (0.90 -> 0.2001x pre-exposure) into s_AdaptedFrameAverageLuminanceTexture (u2).
RWTexture2D<float> g_AdaptedLum : register(u2, space0);

[numthreads(1, 1, 1)]
void CSNeutralExposure(uint3 dtid : SV_DispatchThreadID) {
    uint2 dims = uint2(0u, 0u);
    g_AdaptedLum.GetDimensions(dims.x, dims.y);
    if (dtid.x >= dims.x || dtid.y >= dims.y || dtid.z > 0u) {
        return;
    }
    g_AdaptedLum[dtid.xy] = 0.90;
}
