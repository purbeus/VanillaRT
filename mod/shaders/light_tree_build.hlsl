// VanillaRT GPU Light Tree Builder & Top-4 Local Grid Pre-Pass (cs_6_5)
// Implicit 1-based binary BVH: 16384 leaves at [16384..32767], internal nodes at [1..16383].
struct EmissiveLight {
    float3 position;
    float  radius;
    float3 radiance;
    uint   blockTypeId;
};

struct LightTreeNode {
    float3 bboxMin;
    float  totalFlux;
    float3 bboxMax;
    uint   lightIndex;
};

struct Top4CellEntry {
    uint   idx0;
    uint   idx1;
    uint   idx2;
    uint   idx3;
    float3 _pad0;
    float  _pad1;
};

cbuffer TreeBuildCB : register(b0, space0) {
    uint g_SortedCount;
    uint g_LevelStart;
    uint g_LevelCount;
    uint g_MaxLights;
    int  g_GridMinX;
    int  g_GridMinY;
    int  g_GridMinZ;
    uint g_Pad0;
};

StructuredBuffer<EmissiveLight>   g_EmissiveLights : register(t0, space0);
StructuredBuffer<uint>            g_SortedIndices  : register(t1, space0);
RWStructuredBuffer<LightTreeNode> g_TreeNodes      : register(u0, space0);
RWStructuredBuffer<Top4CellEntry> g_Top4Grid       : register(u1, space0);

[numthreads(256, 1, 1)]
void CSInitLeaves(uint3 dtid : SV_DispatchThreadID) {
    uint i = dtid.x;
    if (i >= 16384u) return;

    LightTreeNode node;
    node.bboxMin    = float3( 1e20,  1e20,  1e20);
    node.bboxMax    = float3(-1e20, -1e20, -1e20);
    node.totalFlux  = 0.0;
    node.lightIndex = 0xFFFFFFFFu;

    if (i < g_SortedCount) {
        uint slot = g_SortedIndices[i];
        if (slot < g_MaxLights) {
            EmissiveLight l = g_EmissiveLights[slot];
            if (l.radius > 0.0) {
                float lum       = dot(l.radiance, float3(0.2126, 0.7152, 0.0722));
                node.bboxMin    = l.position - 0.5;
                node.bboxMax    = l.position + 0.5;
                node.totalFlux  = max(lum * l.radius * l.radius, 0.0);
                node.lightIndex = slot;
            }
        }
    }
    g_TreeNodes[16384u + i] = node;
}

[numthreads(256, 1, 1)]
void CSReduceLevel(uint3 dtid : SV_DispatchThreadID) {
    uint i = dtid.x;
    if (i >= g_LevelCount) return;

    uint nodeIdx  = g_LevelStart + i;
    LightTreeNode L = g_TreeNodes[nodeIdx * 2u];
    LightTreeNode R = g_TreeNodes[nodeIdx * 2u + 1u];

    LightTreeNode P;
    P.totalFlux  = L.totalFlux + R.totalFlux;
    P.lightIndex = 0xFFFFFFFFu;
    if (L.totalFlux > 0.0 && R.totalFlux > 0.0) {
        P.bboxMin = min(L.bboxMin, R.bboxMin);
        P.bboxMax = max(L.bboxMax, R.bboxMax);
    } else if (L.totalFlux > 0.0) {
        P.bboxMin = L.bboxMin;
        P.bboxMax = L.bboxMax;
    } else if (R.totalFlux > 0.0) {
        P.bboxMin = R.bboxMin;
        P.bboxMax = R.bboxMax;
    } else {
        P.bboxMin = float3( 1e20,  1e20,  1e20);
        P.bboxMax = float3(-1e20, -1e20, -1e20);
    }
    g_TreeNodes[nodeIdx] = P;
}

float EvalNodeUpperBound(LightTreeNode node, float3 cMin, float3 cMax) {
    if (node.totalFlux <= 0.0) return 0.0;
    float3 d = max(max(node.bboxMin - cMax, cMin - node.bboxMax), 0.0);
    return node.totalFlux * rcp(dot(d, d) + 1.0);
}

[numthreads(64, 1, 1)]
void CSBuildTop4Grid(uint3 dtid : SV_DispatchThreadID) {
    uint cellIdx = dtid.x;
    if (cellIdx >= 32768u) return;

    uint cx = cellIdx & 31u;
    uint cy = (cellIdx >> 5u) & 31u;
    uint cz = cellIdx >> 10u;

    float3 cMin = float3(g_GridMinX + int(cx * 8u), g_GridMinY + int(cy * 8u), g_GridMinZ + int(cz * 8u));
    float3 cMax = cMin + 8.0;

    uint  topIdx[4]   = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    float topScore[4] = { 0.0, 0.0, 0.0, 0.0 };

    if (g_TreeNodes[1u].totalFlux > 0.0) {
        uint stack[24];
        int  sp = 0;
        stack[sp++] = 1u;

        uint iters = 0u;
        while (sp > 0 && iters < 160u) {
            ++iters;
            uint nIdx = stack[--sp];
            LightTreeNode node = g_TreeNodes[nIdx];
            if (node.totalFlux <= 0.0) continue;

            if (nIdx >= 16384u) {
                uint lSlot = node.lightIndex;
                if (lSlot < g_MaxLights) {
                    EmissiveLight l = g_EmissiveLights[lSlot];
                    float3 d = max(max(cMin - l.position, l.position - cMax), 0.0);
                    float d2 = dot(d, d);
                    float r2 = l.radius * l.radius;
                    if (d2 < r2) {
                        float lum   = dot(l.radiance, float3(0.2126, 0.7152, 0.0722));
                        float score = lum * rcp(d2 + 0.35);
                        if (score > topScore[3]) {
                            topScore[3] = score;
                            topIdx[3]   = lSlot;
                            [unroll] for (int k = 2; k >= 0; --k) {
                                if (topScore[k + 1] > topScore[k]) {
                                    float ts = topScore[k]; topScore[k] = topScore[k + 1]; topScore[k + 1] = ts;
                                    uint  ti = topIdx[k];   topIdx[k]   = topIdx[k + 1];   topIdx[k + 1]   = ti;
                                }
                            }
                        }
                    }
                }
                continue;
            }

            uint lChild = nIdx * 2u;
            uint rChild = lChild + 1u;
            float wL = EvalNodeUpperBound(g_TreeNodes[lChild], cMin, cMax);
            float wR = EvalNodeUpperBound(g_TreeNodes[rChild], cMin, cMax);
            float minKeep = topScore[3];

            if (wL > minKeep && wR > minKeep) {
                if (sp + 2 <= 24) {
                    if (wL >= wR) {
                        stack[sp++] = rChild;
                        stack[sp++] = lChild;
                    } else {
                        stack[sp++] = lChild;
                        stack[sp++] = rChild;
                    }
                }
            } else if (wL > minKeep && sp < 24) {
                stack[sp++] = lChild;
            } else if (wR > minKeep && sp < 24) {
                stack[sp++] = rChild;
            }
        }
    }

    Top4CellEntry outE;
    outE.idx0  = topIdx[0];
    outE.idx1  = topIdx[1];
    outE.idx2  = topIdx[2];
    outE.idx3  = topIdx[3];
    outE._pad0 = 0.0;
    outE._pad1 = 0.0;
    g_Top4Grid[cellIdx] = outE;
}