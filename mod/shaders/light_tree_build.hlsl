// VanillaRT GPU Light Tree Builder & Deterministic Top-64 (32 Near + 32 Far) BVH Cell Grid (cs_6_5)
struct EmissiveLight { float3 position; float radius; float3 radiance; uint blockTypeId; };
struct LightTreeNode { float3 bboxMin; float totalFlux; float3 bboxMax; uint lightIndex; };
struct EmitterSortKey { uint mortonKey; uint emitterSlot; };
cbuffer TreeBuildCB : register(b0, space0) {
    uint g_SortedCount; uint g_LevelStart; uint g_LevelCount; uint g_MaxLights;
    int g_GridMinX; int g_GridMinY; int g_GridMinZ; uint g_Pad0;
};
StructuredBuffer<EmissiveLight>   g_EmissiveLights : register(t0, space0);
StructuredBuffer<EmitterSortKey>  g_SortedKeys     : register(t1, space0);
RWStructuredBuffer<LightTreeNode> g_TreeNodes      : register(u0, space0);
RWStructuredBuffer<uint>          g_Top4Grid       : register(u1, space0);
[numthreads(256, 1, 1)]
void CSInitLeaves(uint3 dtid : SV_DispatchThreadID) {
    uint i = dtid.x; if (i >= 16384u) return;
    LightTreeNode node; node.bboxMin = float3(1e20,1e20,1e20); node.bboxMax = float3(-1e20,-1e20,-1e20); node.totalFlux = 0.0; node.lightIndex = 0xFFFFFFFFu;
    if (i < g_SortedCount) {
        EmitterSortKey sk = g_SortedKeys[i];
        if (sk.mortonKey != 0xFFFFFFFFu && sk.emitterSlot < g_MaxLights) {
            EmissiveLight l = g_EmissiveLights[sk.emitterSlot];
            if (l.radius > 0.0) {
                float lum = dot(l.radiance, float3(0.2126, 0.7152, 0.0722));
                node.bboxMin = l.position - 0.5; node.bboxMax = l.position + 0.5;
                node.totalFlux = max(lum * l.radius * l.radius, 0.0); node.lightIndex = sk.emitterSlot;
            }
        }
    }
    g_TreeNodes[16384u + i] = node;
}
[numthreads(256, 1, 1)]
void CSReduceLevel(uint3 dtid : SV_DispatchThreadID) {
    uint i = dtid.x; if (i >= g_LevelCount) return;
    uint nodeIdx = g_LevelStart + i;
    LightTreeNode L = g_TreeNodes[nodeIdx * 2u], R = g_TreeNodes[nodeIdx * 2u + 1u], P;
    P.totalFlux = L.totalFlux + R.totalFlux; P.lightIndex = 0xFFFFFFFFu;
    if (L.totalFlux > 0.0 && R.totalFlux > 0.0) { P.bboxMin = min(L.bboxMin, R.bboxMin); P.bboxMax = max(L.bboxMax, R.bboxMax); }
    else if (L.totalFlux > 0.0) { P.bboxMin = L.bboxMin; P.bboxMax = L.bboxMax; }
    else if (R.totalFlux > 0.0) { P.bboxMin = R.bboxMin; P.bboxMax = R.bboxMax; }
    else { P.bboxMin = float3(1e20,1e20,1e20); P.bboxMax = float3(-1e20,-1e20,-1e20); }
    g_TreeNodes[nodeIdx] = P;
}
[numthreads(64, 1, 1)]
void CSBuildTop4Grid(uint3 dtid : SV_DispatchThreadID) {
    if (g_LevelStart != 0u) return;
    uint cellIdx = dtid.x;
    if (cellIdx >= 32768u) return;
    uint cx = cellIdx & 31u, cy = (cellIdx >> 5u) & 31u, cz = cellIdx >> 10u;
    float3 cMin = float3(float(g_GridMinX), float(g_GridMinY), float(g_GridMinZ)) + float3(float(cx), float(cy), float(cz)) * 8.0;
    float3 cMax = cMin + 8.0;
    float3 qMin = cMin - 24.0, qMax = cMax + 24.0;
    uint cBase = cellIdx * 128u;
    uint nearIds[32]; float nearSc[32]; uint nNear = 0u, minNearIdx = 0u; float minNearSc = 1e30;
    uint farIds[32];  float farSc[32];  uint nFar  = 0u, minFarIdx  = 0u; float minFarSc  = 1e30;
    if (g_MaxLights > 0u && g_TreeNodes[1u].totalFlux > 0.0) {
        uint stack[24]; int sp = 0; stack[sp++] = 1u;
        [loop] while (sp > 0) {
            uint nIdx = stack[--sp];
            LightTreeNode nd = g_TreeNodes[nIdx];
            if (nd.totalFlux <= 0.0 
||
 any(nd.bboxMax < qMin) 
||
 any(nd.bboxMin > qMax)) continue;
            if (nIdx >= 16384u) {
                uint lSlot = nd.lightIndex;
                if (lSlot >= g_MaxLights) continue;
                EmissiveLight l = g_EmissiveLights[lSlot];
                if (l.radius <= 0.0) continue;
                float3 d = max(max(cMin - l.position, l.position - cMax), 0.0);
                float d2 = dot(d, d);
                if (d2 >= l.radius * l.radius) continue;
                float rn2 = d2 * rcp(max(l.radius * l.radius, 0.25));
                float win = saturate(1.0 - rn2 * rn2);
                float sc = dot(l.radiance, float3(0.2126, 0.7152, 0.0722)) * (win * win) * rcp(d2 + 0.35);
                if (d2 <= 64.0) {
                    if (nNear < 32u) {
                        nearIds[nNear] = lSlot; nearSc[nNear] = sc;
                        if (sc < minNearSc) { minNearSc = sc; minNearIdx = nNear; }
                        ++nNear;
                    } else if (sc > minNearSc) {
                        nearIds[minNearIdx] = lSlot; nearSc[minNearIdx] = sc;
                        minNearSc = nearSc[0]; minNearIdx = 0u;
                        [loop] for (uint k = 1u; k < 32u; ++k) { if (nearSc[k] < minNearSc) { minNearSc = nearSc[k]; minNearIdx = k; } }
                    }
                } else {
                    if (nFar < 32u) {
                        farIds[nFar] = lSlot; farSc[nFar] = sc;
                        if (sc < minFarSc) { minFarSc = sc; minFarIdx = nFar; }
                        ++nFar;
                    } else if (sc > minFarSc) {
                        farIds[minFarIdx] = lSlot; farSc[minFarIdx] = sc;
                        minFarSc = farSc[0]; minFarIdx = 0u;
                        [loop] for (uint k = 1u; k < 32u; ++k) { if (farSc[k] < minFarSc) { minFarSc = farSc[k]; minFarIdx = k; } }
                    }
                }
            } else {
                uint lC = nIdx * 2u, rC = lC + 1u;
                if (sp < 23) { stack[sp++] = rC; stack[sp++] = lC; }
            }
        }
    }
    g_Top4Grid[cBase] = nNear;
    [loop] for (uint a = 0u; a < nNear; ++a) g_Top4Grid[cBase + 1u + a] = nearIds[a];
    g_Top4Grid[cBase + 64u] = nFar;
    [loop] for (uint b = 0u; b < nFar; ++b) g_Top4Grid[cBase + 65u + b] = farIds[b];
}
