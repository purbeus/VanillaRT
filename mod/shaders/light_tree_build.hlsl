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
    uint idx0;
    uint idx1;
    uint idx2;
    uint idx3;
    uint idx4;
    uint idx5;
    uint idx6;
    uint idx7;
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

struct EmitterSortKey {
    uint mortonKey;
    uint emitterSlot;
};

StructuredBuffer<EmissiveLight>   g_EmissiveLights : register(t0, space0);
StructuredBuffer<EmitterSortKey>  g_SortedKeys     : register(t1, space0);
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
        EmitterSortKey sk = g_SortedKeys[i];
        if (sk.mortonKey != 0xFFFFFFFFu && sk.emitterSlot < g_MaxLights) {
            EmissiveLight l = g_EmissiveLights[sk.emitterSlot];
            if (l.radius > 0.0) {
                float lum       = dot(l.radiance, float3(0.2126, 0.7152, 0.0722));
                node.bboxMin    = l.position - 0.5;
                node.bboxMax    = l.position + 0.5;
                node.totalFlux  = max(lum * l.radius * l.radius, 0.0);
                node.lightIndex = sk.emitterSlot;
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

void EvalNodeBoundAndPrio(LightTreeNode node, float3 cMin, float3 cMax, float3 cMid, out float outUb, out float outPrio) {
    outUb = 0.0; outPrio = 0.0;
    if (node.totalFlux <= 0.0) return;
    float3 d = max(max(node.bboxMin - cMax, cMin - node.bboxMax), 0.0);
    float d2 = dot(d, d);
    if (d2 >= 1024.0) return;
    outUb = min(node.totalFlux, 256.0) * rcp(d2 + 0.35);
    float3 nMid = 0.5 * (node.bboxMin + node.bboxMax);
    float3 dc = nMid - cMid;
    outPrio = rcp(d2 + 0.02 * dot(dc, dc) + 0.1);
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

    uint  topIdx[8]   = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    float topScore[8] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
    float3 cMid = cMin + 4.0;

    if (g_TreeNodes[1u].totalFlux > 0.0) {
        uint stack[32];
        int  sp = 0;
        stack[sp++] = 1u;

        uint iters = 0u;
        while (sp > 0 && iters < 512u) {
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
                        float3 dc   = l.position - cMid;
                        float lum   = dot(l.radiance, float3(0.2126, 0.7152, 0.0722));
                        float score = lum * rcp(d2 + 0.05 * dot(dc, dc) + 0.35);
                        if (score > topScore[7]) {
                            topScore[7] = score;
                            topIdx[7]   = lSlot;
                            [unroll] for (int k = 6; k >= 0; --k) {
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
            float ubL, pL, ubR, pR;
            EvalNodeBoundAndPrio(g_TreeNodes[lChild], cMin, cMax, cMid, ubL, pL);
            EvalNodeBoundAndPrio(g_TreeNodes[rChild], cMin, cMax, cMid, ubR, pR);
            float minKeep = topScore[7];

            if (ubL > minKeep && ubR > minKeep) {
                if (sp + 2 <= 32) {
                    if (pL >= pR) {
                        stack[sp++] = rChild;
                        stack[sp++] = lChild;
                    } else {
                        stack[sp++] = lChild;
                        stack[sp++] = rChild;
                    }
                }
            } else if (ubL > minKeep && sp < 32) {
                stack[sp++] = lChild;
            } else if (ubR > minKeep && sp < 32) {
                stack[sp++] = rChild;
            }
        }
    }

    Top4CellEntry outE;
    outE.idx0  = topIdx[0];
    outE.idx1  = topIdx[1];
    outE.idx2  = topIdx[2];
    outE.idx3  = topIdx[3];
    outE.idx4  = topIdx[4];
    outE.idx5  = topIdx[5];
    outE.idx6  = topIdx[6];
    outE.idx7  = topIdx[7];
    g_Top4Grid[cellIdx] = outE;
}