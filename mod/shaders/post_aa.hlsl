// VibrantPT w89: Lightweight Native-Res Post-Tonemap Anti-Aliasing (CSPostAA, cs_6_5)
// Mode 1 (Silhouette / DitherTracer): Depth/normal-silhouette + strong high-contrast FXAA 3.11
//   so diagonal block edges, copper grates, glass frames & glints smooth cleanly while flat
//   interior 16x16 pixel-art textures stay sharp.
// Mode 2 (Full FXAA / VibrantPT): Full FXAA 3.11 Quality across all edges.

cbuffer FinalPostCB : register(b0) {
    row_major float4x4 g_ViewProj;
    row_major float4x4 g_InvViewProj;
    float4             g_CamPos;
    float4             g_CamRight;
    float4             g_CamUp;
    uint2              g_OutSize;
    uint2              g_GbufSize;
    uint               g_DepthInverted;
    uint               g_Flags;
    uint               g_BloomQuality;
    uint               g_DebugView;
    uint               g_EyeMedium;
    uint               g_DlssMode;
    float              g_GenNormalMult;
    float              g_BloomStrength;
    float              g_Exposure;
    float              g_Saturation;
    float              g_UnderwaterFogDens;
    float              g_UnderwaterDistort;
    uint2              g_BloomQtrSize;
    uint2              g_BloomEighthSize;
    float4             g_BiomeGradeParams; // z = postAaMode (0=Off, 1=Silhouette, 2=Full FXAA), w = selectionOutlineMode
    float4             g_PostGradeA;
    float4             g_PostGradeB;
    float4             g_PostOpticsA;
    float4             g_PostOpticsB;
    float4             g_PostGradeC;
    float4             g_PostGradeD;
    float4             g_PostArtA;
    float4             g_PostArtB;
    float4             g_PostArtC;
    float4             g_LodParams;
    float4             g_LodFogColor;
    float4             g_SunDirAndRain;
    float4             g_SunRadAndMist;
    float4             g_SkyZenithAndHum;
    float4             g_LodClipParams;
    float4             g_LodShadowParams;
};

Texture2D<float4> g_SrcLdr    : register(t0);
Texture2D<float4> g_Color3    : register(t4);
Texture2D<float>  g_Depth0    : register(t8);
Texture2D<float>  g_HandDepth : register(t11);
Texture2D<float>  g_NativeDepth : register(t14);

RWTexture2D<float4> g_OutLdr : register(u0);

SamplerState g_LinearClamp : register(s0);
SamplerState g_PointClamp  : register(s1);

float FxaaLuma(float3 rgb) {
    return dot(rgb, float3(0.299, 0.587, 0.114));
}

float LinearizeDepthAA(float depth) {
    float n = max(g_CamPos.w, 0.01);
    float f = max(g_CamRight.w, n + 1.0);
    if (g_DepthInverted != 0u) {
        return clamp((n * f) / max(n + depth * (f - n), 1e-4), 0.0, 240.0);
    }
    return clamp((n * f) / max(f - depth * (f - n), 1e-4), 0.0, 240.0);
}

[numthreads(8, 8, 1)]
void CSPostAA(uint3 tid : SV_DispatchThreadID) {
    uint2 px = tid.xy;
    if (px.x >= g_OutSize.x || px.y >= g_OutSize.y) {
        return;
    }

    float4 cM = g_SrcLdr.Load(int3(px, 0));
    uint aaMode = (g_Flags >> 9u) & 3u;
    if (aaMode == 0u || g_DebugView != 0u) {
        g_OutLdr[px] = cM;
        return;
    }

    // Preserve crisp top-right version badge text
    if (px.x + 230u >= g_OutSize.x && px.y < 38u) {
        g_OutLdr[px] = cM;
        return;
    }

    float2 invOut = rcp(max(float2(g_OutSize), float2(1.0, 1.0)));
    float2 uv     = (float2(px) + 0.5) * invOut;

    float scaleF   = clamp(float(g_OutSize.x) / max(float(g_GbufSize.x), 1.0), 1.0, 3.0);
    float tapMul   = (aaMode == 2u) ? lerp(1.0, 1.75, saturate((scaleF - 1.0) * 0.5)) : lerp(1.0, 1.45, saturate((scaleF - 1.0) * 0.5));
    float2 tapStep = invOut * tapMul;
    float3 rgbN = g_SrcLdr.SampleLevel(g_LinearClamp, clamp(uv + float2(0.0, -tapStep.y), 0.0, 1.0), 0).rgb;
    float3 rgbS = g_SrcLdr.SampleLevel(g_LinearClamp, clamp(uv + float2(0.0,  tapStep.y), 0.0, 1.0), 0).rgb;
    float3 rgbW = g_SrcLdr.SampleLevel(g_LinearClamp, clamp(uv + float2(-tapStep.x, 0.0), 0.0, 1.0), 0).rgb;
    float3 rgbE = g_SrcLdr.SampleLevel(g_LinearClamp, clamp(uv + float2( tapStep.x, 0.0), 0.0, 1.0), 0).rgb;

    float lM = FxaaLuma(cM.rgb);
    float lN = FxaaLuma(rgbN);
    float lS = FxaaLuma(rgbS);
    float lW = FxaaLuma(rgbW);
    float lE = FxaaLuma(rgbE);

    float lMin  = min(lM, min(min(lN, lS), min(lW, lE)));
    float lMax  = max(lM, max(max(lN, lS), max(lW, lE)));
    float range = lMax - lMin;

    float edgeThresh    = (aaMode == 1u) ? 0.0625 : 0.0450;
    float edgeThreshMin = (aaMode == 1u) ? 0.0220 : 0.0156;
    if (range < max(edgeThreshMin, lMax * edgeThresh)) {
        g_OutLdr[px] = cM;
        return;
    }

    // Mode 1 (Silhouette / DitherTracer): gate subtle interior pixel-art texture edges off,
    // while keeping geometric depth/normal silhouettes, grates, glass frames & bright glints anti-aliased.
    float aaStrength = 1.0;
    if (aaMode == 1u && g_GbufSize.x > 1u && g_GbufSize.y > 1u) {
        int2 gMax = int2(g_GbufSize) - 1;
        int2 gPx  = clamp(int2(floor(uv * float2(g_GbufSize) + g_BiomeGradeParams.zw)), int2(0, 0), gMax);
        float dM, dN, dS, dW, dE;
        if ((g_Flags & (1u << 22)) != 0u) {
            int2 oMax = int2(g_OutSize) - 1; int2 oPx = int2(px);
            dM = LinearizeDepthAA(g_NativeDepth.Load(int3(oPx, 0)));
            dN = LinearizeDepthAA(g_NativeDepth.Load(int3(clamp(oPx + int2( 0, -1), 0, oMax), 0)));
            dS = LinearizeDepthAA(g_NativeDepth.Load(int3(clamp(oPx + int2( 0,  1), 0, oMax), 0)));
            dW = LinearizeDepthAA(g_NativeDepth.Load(int3(clamp(oPx + int2(-1,  0), 0, oMax), 0)));
            dE = LinearizeDepthAA(g_NativeDepth.Load(int3(clamp(oPx + int2( 1,  0), 0, oMax), 0)));
        } else {
            dM = LinearizeDepthAA(g_Depth0.Load(int3(gPx, 0)));
            dN = LinearizeDepthAA(g_Depth0.Load(int3(clamp(gPx + int2( 0, -1), int2(0, 0), gMax), 0)));
            dS = LinearizeDepthAA(g_Depth0.Load(int3(clamp(gPx + int2( 0,  1), int2(0, 0), gMax), 0)));
            dW = LinearizeDepthAA(g_Depth0.Load(int3(clamp(gPx + int2(-1,  0), int2(0, 0), gMax), 0)));
            dE = LinearizeDepthAA(g_Depth0.Load(int3(clamp(gPx + int2( 1,  0), int2(0, 0), gMax), 0)));
        }
        float dDiff = max(max(abs(dM - dN), abs(dM - dS)), max(abs(dM - dW), abs(dM - dE)));
        float depthSil = smoothstep(max(dM * 0.025, 0.05), max(dM * 0.07, 0.16), dDiff);
        // Prevent FXAA from accentuating bright silhouette fringe across native-to-LOD sky depth discontinuities
        if ((g_Flags & (1u << 23)) != 0u && dDiff > 40.0) {
            depthSil *= 0.25;
        }

        float3 nM = g_Color3.Load(int3(gPx, 0)).rgb;
        float3 nN = g_Color3.Load(int3(clamp(gPx + int2( 0, -1), int2(0, 0), gMax), 0)).rgb;
        float3 nS = g_Color3.Load(int3(clamp(gPx + int2( 0,  1), int2(0, 0), gMax), 0)).rgb;
        float3 nW = g_Color3.Load(int3(clamp(gPx + int2(-1,  0), int2(0, 0), gMax), 0)).rgb;
        float3 nE = g_Color3.Load(int3(clamp(gPx + int2( 1,  0), int2(0, 0), gMax), 0)).rgb;
        float minDot = min(min(dot(nM, nN), dot(nM, nS)), min(dot(nM, nW), dot(nM, nE)));
        float normSil = smoothstep(0.95, 0.78, minDot);

        float hiContrastSil = smoothstep(0.18, 0.36, range);
        aaStrength = saturate(max(max(depthSil, normSil), hiContrastSil));
        if (aaStrength < 0.02) {
            g_OutLdr[px] = cM;
            return;
        }
    }

    float lNW = FxaaLuma(g_SrcLdr.SampleLevel(g_LinearClamp, clamp(uv + float2(-tapStep.x, -tapStep.y), 0.0, 1.0), 0).rgb);
    float lNE = FxaaLuma(g_SrcLdr.SampleLevel(g_LinearClamp, clamp(uv + float2( tapStep.x, -tapStep.y), 0.0, 1.0), 0).rgb);
    float lSW = FxaaLuma(g_SrcLdr.SampleLevel(g_LinearClamp, clamp(uv + float2(-tapStep.x,  tapStep.y), 0.0, 1.0), 0).rgb);
    float lSE = FxaaLuma(g_SrcLdr.SampleLevel(g_LinearClamp, clamp(uv + float2( tapStep.x,  tapStep.y), 0.0, 1.0), 0).rgb);

    float lNS = lN + lS;
    float lWE = lW + lE;
    float lNWSW = lNW + lSW;
    float lNESE = lNE + lSE;
    float lNWNE = lNW + lNE;
    float lSWSE = lSW + lSE;

    float edgeH = abs(-2.0 * lW + lNWSW) + abs(-2.0 * lM + lNS) * 2.0 + abs(-2.0 * lE + lNESE);
    float edgeV = abs(-2.0 * lN + lNWNE) + abs(-2.0 * lM + lWE) * 2.0 + abs(-2.0 * lS + lSWSE);
    bool  isHorz = (edgeH >= edgeV);

    float l1 = isHorz ? lN : lW;
    float l2 = isHorz ? lS : lE;
    float grad1 = abs(l1 - lM);
    float grad2 = abs(l2 - lM);
    bool  is1Steepest = (grad1 >= grad2);
    float gradScaled  = 0.25 * max(grad1, grad2);

    float stepLen = isHorz ? tapStep.y : tapStep.x;
    float lLocalAvg;
    if (is1Steepest) {
        stepLen   = -stepLen;
        lLocalAvg = 0.5 * (l1 + lM);
    } else {
        lLocalAvg = 0.5 * (l2 + lM);
    }

    float2 curUv = uv;
    if (isHorz) curUv.y += stepLen * 0.5;
    else        curUv.x += stepLen * 0.5;

    float2 stepOff = isHorz ? float2(tapStep.x, 0.0) : float2(0.0, tapStep.y);
    float2 uv1 = curUv - stepOff;
    float2 uv2 = curUv + stepOff;

    float lEnd1 = FxaaLuma(g_SrcLdr.SampleLevel(g_LinearClamp, uv1, 0).rgb) - lLocalAvg;
    float lEnd2 = FxaaLuma(g_SrcLdr.SampleLevel(g_LinearClamp, uv2, 0).rgb) - lLocalAvg;
    bool  done1 = abs(lEnd1) >= gradScaled;
    bool  done2 = abs(lEnd2) >= gradScaled;
    if (!done1) uv1 -= stepOff;
    if (!done2) uv2 += stepOff;

    static const float kSteps[5] = { 1.0, 1.5, 2.0, 2.0, 4.0 };
    [unroll]
    for (uint s = 0u; s < 5u; ++s) {
        if (done1 && done2) break;
        if (!done1) {
            lEnd1 = FxaaLuma(g_SrcLdr.SampleLevel(g_LinearClamp, uv1, 0).rgb) - lLocalAvg;
            done1 = abs(lEnd1) >= gradScaled;
            if (!done1) uv1 -= stepOff * kSteps[s];
        }
        if (!done2) {
            lEnd2 = FxaaLuma(g_SrcLdr.SampleLevel(g_LinearClamp, uv2, 0).rgb) - lLocalAvg;
            done2 = abs(lEnd2) >= gradScaled;
            if (!done2) uv2 += stepOff * kSteps[s];
        }
    }

    float dist1 = isHorz ? (uv.x - uv1.x) : (uv.y - uv1.y);
    float dist2 = isHorz ? (uv2.x - uv.x) : (uv2.y - uv.y);
    bool  isDir1 = (dist1 < dist2);
    float distFinal = min(dist1, dist2);
    float spanLen   = max(dist1 + dist2, 1e-5);
    float pxOffset  = -distFinal / spanLen + 0.5;

    bool isMSmaller = (lM < lLocalAvg);
    bool goodSpan   = ((isDir1 ? lEnd1 : lEnd2) < 0.0) != isMSmaller;
    float finalOff  = goodSpan ? pxOffset : 0.0;

    float lAvg = (1.0 / 12.0) * (2.0 * (lNS + lWE) + lNWSW + lNESE);
    float subPx1 = saturate(abs(lAvg - lM) / max(range, 1e-4));
    float subPx2 = (-2.0 * subPx1 + 3.0) * subPx1 * subPx1;
    float subPxCap = (aaMode == 1u) ? 0.50 : 0.85;
    float subPxOff = subPx2 * subPx2 * subPxCap;
    finalOff = max(finalOff, subPxOff) * aaStrength;

    float2 finalUv = uv;
    if (isHorz) finalUv.y += finalOff * stepLen;
    else        finalUv.x += finalOff * stepLen;

    float3 outRgb = g_SrcLdr.SampleLevel(g_LinearClamp, clamp(finalUv, 0.0, 1.0), 0).rgb;
    g_OutLdr[px] = float4(outRgb, cM.a);
}
