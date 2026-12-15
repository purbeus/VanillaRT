// VanillaRT Companion PS for retail BeaconBeam Opaque pass (ps_6_3)
// Verified via BeaconBeam.material.bin DXIL: avoids Mojang TileLightColor night dimming & LDR FogColor washout
// and outputs un-pre-exposed vivid HDR beam core radiance directly into deferredHdr.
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
    float3 tint = max(lerp(input.color0.rgb, OverlayColor.rgb, OverlayColor.a), 0.0);
    float3 lin  = tint * sqrt(max(tint, 1e-6));
    return float4(lin * 12.0, input.color0.a);
}
