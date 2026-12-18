// Fullscreen-triangle HDR blit: VanillaRT mHdrTarget (RGBA16F) -> RenderDragon deferredHdr (R11G11B10F).
Texture2D<float4> g_SrcHdr : register(t0);
Texture2D<float4> g_PreBlitHdr : register(t1);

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
    int2 p = int2(inp.pos.xy);
    float3 prev = g_PreBlitHdr.Load(int3(p, 0)).rgb;
    if (prev.r > 120.0 && prev.g > 120.0 && prev.b > 120.0) {
        return float4(220.0, 220.0, 220.0, 1.0);
    }
    float3 c = g_SrcHdr.Load(int3(p, 0)).rgb;
    c = clamp(c, float3(0.0, 0.0, 0.0), float3(65000.0, 65000.0, 65000.0));
    return float4(c, 1.0);
}
