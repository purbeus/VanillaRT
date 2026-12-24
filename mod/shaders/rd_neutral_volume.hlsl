// VibrantPT Companion Neutral PSO for VolumeScattering.material.bin (cs_6_5)
// Writes identity atmospheric scattering + transmittance (0, 0, 0, 1) across all slices of s_ScatteringBufferOutTexture (u1).
RWTexture2DArray<float4> g_ScatteringOut : register(u1, space0);

[numthreads(8, 8, 1)]
void CSNeutralVolume(uint3 dtid : SV_DispatchThreadID) {
    uint3 dims = uint3(0u, 0u, 0u);
    g_ScatteringOut.GetDimensions(dims.x, dims.y, dims.z);
    if (dtid.x >= dims.x || dtid.y >= dims.y || dtid.z > 0u) {
        return;
    }
    for (uint z = 0u; z < dims.z; ++z) {
        g_ScatteringOut[uint3(dtid.xy, z)] = float4(0.0, 0.0, 0.0, 1.0);
    }
}
