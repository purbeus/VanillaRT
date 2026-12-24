// VibrantPT GPU Light Tree Builder & Visibility-Pruned Concentric Direct-Scatter Local Grid (191 Primary + 63 Secondary, cs_6_5)
struct EmissiveLight { float3 position; float radius; float3 radiance; uint blockTypeId; };
struct LightTreeNode { float3 bboxMin; float totalFlux; float3 bboxMax; uint lightIndex; };
struct EmitterSortKey { uint mortonKey; uint emitterSlot; };
cbuffer TreeBuildCB : register(b0, space0) {
    uint g_SortedCount; uint g_LevelStart; uint g_LevelCount; uint g_MaxLights;
    int g_GridMinX; int g_GridMinY; int g_GridMinZ; uint g_HasTlas;
    float3 g_CamPos; uint g_Pad1;
};
StructuredBuffer<EmissiveLight>   g_EmissiveLights : register(t0, space0);
StructuredBuffer<EmitterSortKey>  g_SortedKeys     : register(t1, space0);
RaytracingAccelerationStructure   g_SceneTLAS      : register(t2, space0);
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
// 8-probe stratified TLAS visibility test from emitter to an 8x8x8 grid cell (opaque walls only: RAY_MASK_OPAQUE=0x01).
// Returns true if ANY of the 8 probes reaches the cell unobstructed; false if wall-occluded across all 8 corners.
bool IsLightVisibleToCell(EmissiveLight l, float3 cellMin) {
    if (g_HasTlas == 0u) return true;
    static const float3 kCellProbes[8] = {
        float3(1.4, 1.4, 1.4), float3(6.6, 1.4, 1.4),
        float3(1.4, 6.6, 1.4), float3(6.6, 6.6, 1.4),
        float3(1.4, 1.4, 6.6), float3(6.6, 1.4, 6.6),
        float3(1.4, 6.6, 6.6), float3(6.6, 6.6, 6.6)
    };
    float3 origRel = l.position - g_CamPos;
    bool   isSolid = (l.blockTypeId & 0x80000000u) != 0u;
    [loop] for (uint p = 0u; p < 8u; ++p) {
        float3 targetW = cellMin + kCellProbes[p];
        float3 toP     = targetW - l.position;
        float  dist    = length(toP);
        if (dist <= 0.65) return true;
        float3 dir     = toP * rcp(dist);
        float  tMin    = 0.16;
        if (isSolid) {
            // Exact exit distance out of emitter's own 1x1x1 solid cube so flush ceiling/wall lanterns never self-occlude
            float3 invD = rcp(select(abs(dir) > 1e-6, dir, float3(1e-6, 1e-6, 1e-6)));
            float3 tB   = max(-0.52 * invD, 0.52 * invD);
            tMin        = min(tB.x, min(tB.y, tB.z)) + 0.03;
        }
        float tMax = dist - 0.12;
        if (tMax <= tMin + 0.02) return true;
        RayDesc ray;
        ray.Origin    = origRel;
        ray.Direction = dir;
        ray.TMin      = tMin;
        ray.TMax      = tMax;
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
        q.TraceRayInline(g_SceneTLAS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, 0x01u, ray);
        q.Proceed();
        if (q.CommittedStatus() == COMMITTED_NOTHING) {
            return true;
        }
    }
    return false;
}

[numthreads(64, 1, 1)]
void CSBuildTop4Grid(uint3 dtid : SV_DispatchThreadID) {
    if (g_LevelStart == 0u) {
        uint cellIdx = dtid.x;
        if (cellIdx >= 32768u) return;
        uint cBase = cellIdx * 256u;
        g_Top4Grid[cBase] = 0u;
        g_Top4Grid[cBase + 192u] = 0u;
        return;
    }
    if (g_LevelStart == 9u) {
        uint cellIdx = dtid.x;
        if (cellIdx >= 32768u) return;
        uint cBase  = cellIdx * 256u;
        uint nCell0 = min(g_Top4Grid[cBase], 191u);
        if (nCell0 <= 1u) return;
        uint cz = cellIdx >> 10u;
        uint cy = (cellIdx >> 5u) & 31u;
        uint cx = cellIdx & 31u;
        float3 cellMin = float3(float(g_GridMinX), float(g_GridMinY), float(g_GridMinZ)) + float3(float(cx), float(cy), float(cz)) * 8.0;
        float3 cellMax = cellMin + 8.0;
        uint kSort = min(nCell0, 96u);
        [loop] for (uint s = 0u; s < kSort; ++s) {
            uint   bestJ     = s;
            uint   bestSlot  = g_Top4Grid[cBase + 1u + s];
            float  bestScore = -1.0;
            [loop] for (uint j = s; j < nCell0; ++j) {
                uint lSlot = g_Top4Grid[cBase + 1u + j];
                EmissiveLight cl = g_EmissiveLights[lSlot];
                float3 clPos = cl.position;
                if (((cl.blockTypeId & 0x08000000u) != 0u) && cellMax.y > cl.position.y) {
                    clPos.y = clamp(cellMin.y + 4.0, cl.position.y, 320.0);
                }
                float3 clamped = clamp(clPos, cellMin, cellMax);
                float3 delta   = clPos - clamped;
                float  d2Box   = dot(delta, delta);
                float  lLum    = dot(max(cl.radiance, 0.0), float3(0.2126, 0.7152, 0.0722));
                float  lPeak   = max(cl.radiance.r, max(cl.radiance.g, cl.radiance.b));
                float  score   = max(lLum, lPeak * 0.45) * rcp(d2Box + 1.5);
                if (score > bestScore || (score == bestScore && lSlot < bestSlot)) {
                    bestScore = score;
                    bestJ     = j;
                    bestSlot  = lSlot;
                }
            }
            if (bestJ != s) {
                uint tmp = g_Top4Grid[cBase + 1u + s];
                g_Top4Grid[cBase + 1u + s]     = bestSlot;
                g_Top4Grid[cBase + 1u + bestJ] = tmp;
            }
        }
        return;
    }
    uint i = dtid.x;
    if (i >= g_MaxLights || i >= 65536u) return;
    EmissiveLight l = g_EmissiveLights[i];
    if (l.radius <= 0.0) return;
    uint grp = (l.blockTypeId >> 24u) & 7u;
    bool isPrimary = (grp <= 2u);
    if (g_LevelStart <= 4u && !isPrimary) return;
    if ((g_LevelStart == 5u || g_LevelStart == 7u) && grp != 3u) return;
    if ((g_LevelStart == 6u || g_LevelStart == 8u) && grp < 4u) return;
    bool  isBeaconSrc = ((l.blockTypeId & 0x08000000u) != 0u);
    float r = min(l.radius, 20.0);
    float rScan = isBeaconSrc ? min(r, 8.0) : r;
    if (g_LevelStart == 1u)      rScan = 0.05;
    else if (g_LevelStart == 2u) rScan = min(rScan, 4.0);
    else if (g_LevelStart == 3u) rScan = min(rScan, 10.0);
    else if (g_LevelStart == 5u || g_LevelStart == 6u) rScan = min(rScan, 6.0);
    float r2Max = r * r;
    float3 gMin = float3(float(g_GridMinX), float(g_GridMinY), float(g_GridMinZ));
    int3 c0 = max(int3(floor((l.position - rScan - gMin) * 0.125)), int3(0, 0, 0));
    int3 c1 = min(int3(floor((l.position + rScan - gMin) * 0.125)), int3(31, 31, 31));
    if (isBeaconSrc) {
        c1.y = min(int(floor((320.0 - gMin.y) * 0.125)), 31);
    }
    if (any(c0 > c1)) return;
    [loop] for (int cz = c0.z; cz <= c1.z; ++cz) {
        [loop] for (int cy = c0.y; cy <= c1.y; ++cy) {
            [loop] for (int cx = c0.x; cx <= c1.x; ++cx) {
                float3 cellMin = gMin + float3(float(cx), float(cy), float(cz)) * 8.0;
                float3 lEffPos = l.position;
                if (isBeaconSrc && (cellMin.y + 8.0) > l.position.y) {
                    lEffPos.y = clamp(cellMin.y + 4.0, l.position.y, 320.0);
                }
                float3 d = max(max(cellMin - lEffPos, lEffPos - (cellMin + 8.0)), 0.0);
                float d2 = dot(d, d);
                if (d2 >= r2Max) continue;
                if (g_LevelStart == 1u && d2 > 0.0001) continue;
                if (g_LevelStart == 2u && (d2 <= 0.0001 || d2 > 16.0)) continue;
                if (g_LevelStart == 3u && (d2 <= 16.0 || d2 > 100.0)) continue;
                if (g_LevelStart == 4u && d2 <= 100.0) continue;
                if ((g_LevelStart == 5u || g_LevelStart == 6u) && d2 > 36.0) continue;
                if ((g_LevelStart == 7u || g_LevelStart == 8u) && d2 <= 36.0) continue;
                // Lossless concentric insertion: keep all primary lights in Primary (up to 191 slots) so recessed ceiling
                // sea lanterns and hillside ground torches are NEVER falsely pruned at 8x8x8 cell boundaries.
                uint cBase = (uint(cz) * 1024u + uint(cy) * 32u + uint(cx)) * 256u;
                if (isPrimary) {
                    uint slot;
                    InterlockedAdd(g_Top4Grid[cBase], 1u, slot);
                    if (slot < 191u) {
                        g_Top4Grid[cBase + 1u + slot] = i;
                    } else {
                        uint fSlot;
                        InterlockedAdd(g_Top4Grid[cBase + 192u], 1u, fSlot);
                        if (fSlot < 63u) g_Top4Grid[cBase + 193u + fSlot] = i;
                    }
                } else {
                    uint fSlot;
                    InterlockedAdd(g_Top4Grid[cBase + 192u], 1u, fSlot);
                    if (fSlot < 63u) g_Top4Grid[cBase + 193u + fSlot] = i;
                }
            }
        }
    }
}