cbuffer DownsampleConstants : register(b0) {
    uint2 g_SrcSize;
    uint2 g_DstSize;
};

Texture2D<float4> g_SrcC1    : register(t0);
Texture2D<float4> g_SrcC2    : register(t1);
Texture2D<float4> g_SrcC3    : register(t2);
Texture2D<float2> g_SrcC4    : register(t3);
Texture2D<float>  g_SrcDepth : register(t4);

RWTexture2D<unorm float4> g_DstC1    : register(u0);
RWTexture2D<unorm float4> g_DstC2    : register(u1);
RWTexture2D<float4>       g_DstC3    : register(u2);
RWTexture2D<float2>       g_DstC4    : register(u3);
RWTexture2D<float>        g_DstDepth : register(u4);

[numthreads(8, 8, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID) {
    uint2 dstPx = tid.xy;
    if (dstPx.x >= g_DstSize.x || dstPx.y >= g_DstSize.y) {
        return;
    }

    uint2 srcPx = min(
        uint2((float2(dstPx) + 0.5) * (float2(g_SrcSize) / float2(g_DstSize))),
        g_SrcSize - 1u
    );

    g_DstC1[dstPx]    = g_SrcC1.Load(int3(srcPx, 0));
    g_DstC2[dstPx]    = g_SrcC2.Load(int3(srcPx, 0));
    g_DstC3[dstPx]    = g_SrcC3.Load(int3(srcPx, 0));
    g_DstC4[dstPx]    = g_SrcC4.Load(int3(srcPx, 0));
    g_DstDepth[dstPx] = g_SrcDepth.Load(int3(srcPx, 0));
}