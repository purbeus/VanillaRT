// VanillaRT Companion PS for retail BeaconBeam Transparent pass (ps_6_3)
// Verified via BeaconBeam.material.bin DXIL: outputs vivid HDR beacon beam/halo color with original alpha
// so SourceAlpha / OneMinusSrcAlpha blending stays bright across day/night sky and terrain.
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
    float4 tex = s_BeaconTextureTexture.Sample(s_BeaconTextureSampler, input.uv0);
    float3 col = max(lerp(tex.rgb, OverlayColor.rgb, OverlayColor.a) * input.color0.rgb, 0.0);
    float3 lin = col * sqrt(max(col, 1e-6));
    return float4(lin * 10.0, tex.a * input.color0.a);
}
