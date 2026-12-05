// VanillaRT GPU Light Tree Builder & 126-Light (63 Near + 63 Far) Direct-Scatter Grid (cs_6_5)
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
    if (g_LevelStart == 0u) {
        uint cellIdx = dtid.x;
        if (cellIdx < 32768u) {
            uint cBase = cellIdx * 128u;
            g_Top4Grid[cBase] = 0u;
            g_Top4Grid[cBase + 64u] = 0u;
        }
        return;
    }
    uint lSlot = dtid.x;
    if (lSlot >= g_MaxLights 
||
 lSlot >= 16384u) return;
    EmissiveLight l = g_EmissiveLights[lSlot];
    if (l.radius <= 0.0) return;
    float3 gMin = float3(float(g_GridMinX), float(g_GridMinY), float(g_GridMinZ));
    int3 lo = max(int3(floor((l.position - l.radius - gMin) * 0.125)), int3(0, 0, 0));
    int3 hi = min(int3(floor((l.position + l.radius - gMin) * 0.125)), int3(31, 31, 31));
    if (any(lo > hi)) return;
    float r2 = l.radius * l.radius;
    [loop] for (int z = lo.z; z <= hi.z; ++z) {
        [loop] for (int y = lo.y; y <= hi.y; ++y) {
            [loop] for (int x = lo.x; x <= hi.x; ++x) {
                float3 cMin = gMin + float3(float(x), float(y), float(z)) * 8.0;
                float3 d = max(max(cMin - l.position, l.position - (cMin + 8.0)), 0.0);
                float d2 = dot(d, d);
                if (d2 < r2) {
                    uint cBase = (uint(z) * 1024u + uint(y) * 32u + uint(x)) * 128u;
                    uint bOff = (d2 <= 64.0) ? 0u : 64u;
                    uint dst = 0u;
                    InterlockedAdd(g_Top4Grid[cBase + bOff], 1u, dst);
                    if (dst < 63u) g_Top4Grid[cBase + bOff + 1u + dst] = lSlot;
                }
            }
        }
    }
}
