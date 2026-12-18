// Fullscreen-triangle HDR blit: VanillaRT mHdrTarget (RGBA16F) -> RenderDragon deferredHdr (R11G11B10F).
Texture2D<float4> g_SrcHdr : register(t0);

struct VSOut {
    float4 pos : SV_Position;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

float4 PSMain(VSOut inp) : SV_Target0 {
    float3 c = g_SrcHdr.Load(int3(int2(inp.pos.xy), 0)).rgb;
    c = clamp(c, float3(0.0, 0.0, 0.0), float3(65000.0, 65000.0, 65000.0));
    return float4(c, 1.0);
}
