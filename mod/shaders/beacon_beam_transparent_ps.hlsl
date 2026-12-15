// VanillaRT Companion PS for retail BeaconBeam Transparent pass (ps_6_3)
// Verified via BeaconBeam.material.bin DXIL: ignores COLOR1/COLOR2 rain/distance fog attenuation
// and normalizes peak channel so white & colored outer halos stay luminous at any altitude/weather.
Texture2D<float4> s_BeaconTextureTexture : register(t0);
SamplerState      s_BeaconTextureSampler : register(s0);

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
    float4 tex     = s_BeaconTextureTexture.Sample(s_BeaconTextureSampler, input.uv0);
    float3 rawTint = lerp(tex.rgb, OverlayColor.rgb, saturate(OverlayColor.a)) * input.color0.rgb;
    float  peakC   = max(rawTint.r, max(rawTint.g, rawTint.b));
    float3 vivid   = (peakC > 0.02) ? (rawTint * rcp(max(peakC, 0.20))) : float3(1.0, 1.0, 1.0);
    float3 haloCol = lerp(vivid, float3(1.0, 1.0, 1.0), 0.12);
    float  outA    = saturate(tex.a * input.color0.a);
    return float4(haloCol * 14.0, outA);
}
