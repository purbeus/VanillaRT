// VibrantPT GPU ActorPrepass Skinning Compute Shader (cs_6_5, w60)
// Transforms captured ActorPrepass VB/IB + VertexUniforms (cb1) into camera-relative
// float3 triangles for per-frame PREFER_FAST_BUILD dynamic entity BLAS.

cbuffer ActorSkinConstants : register(b0, space0) {
    uint  g_TriCount;
    uint  g_StartIndex;
    int   g_BaseVertex;
    uint  g_StartInstance;
    uint  g_IndexCountPerInst;
    uint  g_IsIndexed;
    uint  g_Is16BitIndex;
    uint  g_IsInstanced;
    uint  g_VbStride;
    uint  g_VbSizeBytes;
    uint  g_PosOffset;
    uint  g_PosFmt;       // 0=R32G32B32_FLOAT, 1=R16G16B16A16_FLOAT, 2=R16G16B16A16_SNORM
    uint  g_BoneOffset;
    uint  g_BoneFmt;      // 0=R32_SINT/UINT, 1=R16_SINT/UINT, 2=R8G8B8A8_UINT, 3=R32_FLOAT
    uint  g_HasBone;
    uint  g_IbSizeBytes;
    uint  g_InstStride;
    uint  g_InstSizeBytes;
    uint  g_InstOff0;     // TEXCOORD7 (row 0)
    uint  g_InstOff1;     // TEXCOORD6 (row 1)
    uint  g_InstOff2;     // TEXCOORD5 (row 2)
    uint  g_OutTriOffset;
    uint  g_CoordMode;    // 0=camera-relative (RenderDragon default), 1=world-space
    uint  g_BonesRegOff;  // 24 (928B CB) or 28 (1504B CB with PrevWorld)
    float g_CamPosX;
    float g_CamPosY;
    float g_CamPosZ;
    uint  g_Pad0;
};

cbuffer MojangVertexUniforms : register(b1, space0) {
    float4 g_Regs[96]; // 1536 bytes: u_proj[0..3], u_view[4..7], u_model[8..23], Bones at g_BonesRegOff..
};

ByteAddressBuffer   g_VertexBuf : register(t0, space0);
ByteAddressBuffer   g_IndexBuf  : register(t1, space0);
ByteAddressBuffer   g_InstBuf   : register(t2, space0);
RWByteAddressBuffer g_OutVerts  : register(u0, space0);

uint LoadIndexSafe(uint idxPos) {
    if (g_IsIndexed == 0u) {
        return g_StartIndex + idxPos;
    }
    if (g_Is16BitIndex != 0u) {
        uint byteOff = idxPos * 2u;
        if (byteOff + 2u > g_IbSizeBytes) return 0u;
        uint aligned = byteOff & ~3u;
        uint word = g_IndexBuf.Load(aligned);
        uint val = ((byteOff & 2u) != 0u) ? (word >> 16u) : (word & 0xFFFFu);
        return uint(max(int(val) + g_BaseVertex, 0));
    } else {
        uint byteOff = idxPos * 4u;
        if (byteOff + 4u > g_IbSizeBytes) return 0u;
        uint val = g_IndexBuf.Load(byteOff);
        return uint(max(int(val) + g_BaseVertex, 0));
    }
}

float3 LoadPosSafe(uint vBase) {
    uint off = vBase + g_PosOffset;
    if (g_PosFmt == 0u) {
        if (off + 12u > g_VbSizeBytes) return float3(0.0, 0.0, 0.0);
        uint3 raw = g_VertexBuf.Load3(off);
        return asfloat(raw);
    } else if (g_PosFmt == 1u) {
        if (off + 8u > g_VbSizeBytes) return float3(0.0, 0.0, 0.0);
        uint2 raw = g_VertexBuf.Load2(off);
        return float3(
            f16tof32(raw.x & 0xFFFFu),
            f16tof32(raw.x >> 16u),
            f16tof32(raw.y & 0xFFFFu)
        );
    } else {
        if (off + 8u > g_VbSizeBytes) return float3(0.0, 0.0, 0.0);
        uint2 raw = g_VertexBuf.Load2(off);
        int x = (int(raw.x << 16u)) >> 16;
        int y = (int(raw.x)) >> 16;
        int z = (int(raw.y << 16u)) >> 16;
        return float3(x, y, z) * (1.0 / 32767.0);
    }
}

uint LoadBoneSafe(uint vBase) {
    if (g_HasBone == 0u) return 0u;
    uint off = vBase + g_BoneOffset;
    uint aligned = off & ~3u;
    if (aligned + 4u > g_VbSizeBytes) return 0u;
    uint w = g_VertexBuf.Load(aligned);
    uint rawBone = 0u;
    if (g_BoneFmt == 0u) {
        rawBone = w;
    } else if (g_BoneFmt == 1u) {
        rawBone = ((off & 2u) != 0u) ? (w >> 16u) : (w & 0xFFFFu);
    } else if (g_BoneFmt == 2u) {
        uint shift = (off & 3u) * 8u;
        rawBone = (w >> shift) & 0xFFu;
    } else {
        rawBone = uint(max(asfloat(w), 0.0));
    }
    return min(rawBone, 7u);
}

// Column-major 4x4 * float4(p, 1.0): c0*p.x + c1*p.y + c2*p.z + c3
float4 MulColMajor(float4 c0, float4 c1, float4 c2, float4 c3, float4 v) {
    return c0 * v.x + c1 * v.y + c2 * v.z + c3 * v.w;
}

[numthreads(64, 1, 1)]
void CSActorSkin(uint3 dtid : SV_DispatchThreadID) {
    uint tid = dtid.x;
    if (tid >= g_TriCount) return;

    uint trisPerInst = max(g_IndexCountPerInst / 3u, 1u);
    uint instIdx     = tid / trisPerInst;
    uint localTri    = tid - instIdx * trisPerInst;
    uint baseIdx     = g_StartIndex + localTri * 3u;

    float4 instRow0 = float4(1.0, 0.0, 0.0, 0.0);
    float4 instRow1 = float4(0.0, 1.0, 0.0, 0.0);
    float4 instRow2 = float4(0.0, 0.0, 1.0, 0.0);
    if (g_IsInstanced != 0u && g_InstStride >= 48u) {
        uint ib = (g_StartInstance + instIdx) * g_InstStride;
        if (ib + max(g_InstOff0, max(g_InstOff1, g_InstOff2)) + 16u <= g_InstSizeBytes) {
            instRow0 = asfloat(g_InstBuf.Load4(ib + g_InstOff0));
            instRow1 = asfloat(g_InstBuf.Load4(ib + g_InstOff1));
            instRow2 = asfloat(g_InstBuf.Load4(ib + g_InstOff2));
        }
    }

    float3 outP[3];
    bool valid = true;

    [unroll]
    for (uint k = 0u; k < 3u; ++k) {
        uint vIdx = LoadIndexSafe(baseIdx + k);
        uint vOff = vIdx * g_VbStride;
        float3 localPos = LoadPosSafe(vOff);
        uint boneIdx    = LoadBoneSafe(vOff);

        // Apply Bones[boneIdx] (column_major float4x4 at g_BonesRegOff + boneIdx*4)
        uint bReg = g_BonesRegOff + boneIdx * 4u;
        float4 bc0 = g_Regs[bReg + 0u];
        float4 bc1 = g_Regs[bReg + 1u];
        float4 bc2 = g_Regs[bReg + 2u];
        float4 bc3 = g_Regs[bReg + 3u];
        float  bDiag = dot(bc0.xyz, bc0.xyz) + dot(bc1.xyz, bc1.xyz) + dot(bc2.xyz, bc2.xyz);
        if (any(isnan(localPos)) || any(isinf(localPos)) ||
            any(isnan(bc0)) || any(isnan(bc1)) || any(isnan(bc2)) || any(isnan(bc3)) ||
            any(isinf(bc0)) || any(isinf(bc1)) || any(isinf(bc2)) || any(isinf(bc3)) ||
            bDiag < 1e-5 ||
            dot(bc0.xyz, bc0.xyz) > 256.0 || dot(bc1.xyz, bc1.xyz) > 256.0 || dot(bc2.xyz, bc2.xyz) > 256.0) {
            valid = false;
        }
        float4 skinned = MulColMajor(bc0, bc1, bc2, bc3, float4(localPos, 1.0));

        // Apply model transform (u_model[0] at regs 8..11 for non-instanced, or TEXCOORD7/6/5 rows for instanced)
        float3 relPos;
        if (g_IsInstanced != 0u) {
            relPos = float3(dot(instRow0, skinned), dot(instRow1, skinned), dot(instRow2, skinned));
        } else {
            float mDiag = dot(g_Regs[8].xyz, g_Regs[8].xyz) + dot(g_Regs[9].xyz, g_Regs[9].xyz) + dot(g_Regs[10].xyz, g_Regs[10].xyz);
            if (mDiag < 1e-5) valid = false;
            float4 wp = MulColMajor(g_Regs[8], g_Regs[9], g_Regs[10], g_Regs[11], skinned);
            relPos = wp.xyz;
        }

        if (g_CoordMode == 1u) {
            relPos -= float3(g_CamPosX, g_CamPosY, g_CamPosZ);
        }

        if (any(isnan(relPos)) || any(isinf(relPos)) || any(abs(relPos) > 128.0)) {
            valid = false;
        }
        outP[k] = relPos;
    }

    // w65/w73/w76: Anti-stretch guard — collapse any corrupted/stale-CBV triangle with edge > 6m
    if (valid) {
        float e01 = length(outP[1] - outP[0]);
        float e12 = length(outP[2] - outP[1]);
        float e20 = length(outP[0] - outP[2]);
        if (max(e01, max(e12, e20)) > 6.0) {
            valid = false;
        }
    }

    if (!valid) {
        outP[0] = float3(0.0, 0.0, 0.0);
        outP[1] = float3(0.0, 0.0, 0.0);
        outP[2] = float3(0.0, 0.0, 0.0);
    }

    uint outByte = (g_OutTriOffset + tid) * 36u;
    g_OutVerts.Store3(outByte +  0u, asuint(outP[0]));
    g_OutVerts.Store3(outByte + 12u, asuint(outP[1]));
    g_OutVerts.Store3(outByte + 24u, asuint(outP[2]));
}
