// VanillaRT Companion PS for retail BeaconBeam Opaque pass (ps_6_3)
// Verified via BeaconBeam.material.bin DXIL: bypasses Mojang TileLightColor (COLOR1) night dimming
// and FogColor (COLOR2) distance/rain washout so beams glow uniformly from Y=0 to Y=320 in clear & rainy weather.
cbuffer FragmentUniforms : register(b1) {
    float4 OverlayColor;
};

struct PSInput {
    float4 pos    : SV_Position;
    float4 color0 : COLOR0;
    float4 color2 : COLOR2;
    float4 color1 : COLOR1;
    float2 uv0    : TEXCOORD0;
};

float4 main(PSInput input) : SV_Target0 {
    float3 rawTint = lerp(input.color0.rgb, OverlayColor.rgb, saturate(OverlayColor.a));
    float  peakC   = max(rawTint.r, max(rawTint.g, rawTint.b));
    float3 vivid   = (peakC > 0.02) ? (rawTint * rcp(max(peakC, 0.20))) : float3(1.0, 1.0, 1.0);
    float3 coreCol = lerp(vivid, float3(1.0, 1.0, 1.0), 0.22);
    return float4(coreCol * 12.0, 1.0);
}
