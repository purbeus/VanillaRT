// VibrantPT Stage B0: GPU Emitter Morton Codes & In-Place Bitonic Sort (2^14 = 16,384)
// CONTRACT.md §10.2 (cs_6_5)

struct EmissiveLight {
    float3 position;
    float  radius;
    float3 radiance;
    uint   blockTypeId;
};

struct EmitterSortKey {
    uint mortonKey;
    uint emitterSlot;
};

cbuffer EmitterSortCB : register(b0, space0) {
    uint   g_SelectedCount; // Number of valid compacted slot indices in g_SelectedSlots (<= 16384)
    uint   g_StageK;
    uint   g_StageJ;
    uint   g_SortCount;     // Power-of-two sort size in [256..16384]
    float3 g_CamCellOrigin; // World-aligned 32-block cell origin near camera
    float  g_MaxRadius;     // Gather radius (256.0 blocks)
};

StructuredBuffer<EmissiveLight>    g_EmissiveLights : register(t0, space0);
StructuredBuffer<uint>             g_SelectedSlots  : register(t1, space0);
RWStructuredBuffer<EmitterSortKey> g_SortKeys       : register(u0, space0);

uint ExpandBits10(uint v) {
    v &= 0x3FFu;
    v = (v | (v << 16u)) & 0x030000FFu;
    v = (v | (v <<  8u)) & 0x0300F00Fu;
    v = (v | (v <<  4u)) & 0x030C30C3u;
    v = (v | (v <<  2u)) & 0x09249249u;
    return v;
}

[numthreads(256, 1, 1)]
void CSMortonCodes(uint3 dtid : SV_DispatchThreadID) {
    uint i     = dtid.x;
    uint sortN = clamp(g_SortCount, 256u, 16384u);
    if (i >= sortN) return;

    EmitterSortKey outKey;
    outKey.mortonKey   = 0xFFFFFFFFu;
    outKey.emitterSlot = 0xFFFFFFFFu;

    if (i < g_SelectedCount) {
        uint slotIdx = g_SelectedSlots[i];
        if (slotIdx < 65536u) {
            EmissiveLight l = g_EmissiveLights[slotIdx];
            if (l.radius > 0.0) {
                float3 rel = l.position - g_CamCellOrigin;
                if (all(abs(rel) <= g_MaxRadius)) {
                    int3 q = clamp(int3(floor(rel)) + 512, int3(0, 0, 0), int3(1023, 1023, 1023));
                    uint code = (ExpandBits10(uint(q.x)) << 2u) |
                                (ExpandBits10(uint(q.y)) << 1u) |
                                 ExpandBits10(uint(q.z));
                    // Keep < 0xFFFFFFFFu so dead/culled emitters strictly sort last
                    outKey.mortonKey   = min(code, 0xFFFFFFFEu);
                    outKey.emitterSlot = slotIdx;
                }
            }
        }
    }

    g_SortKeys[i] = outKey;
}

[numthreads(256, 1, 1)]
void CSBitonicSort(uint3 dtid : SV_DispatchThreadID) {
    uint i     = dtid.x;
    uint sortN = clamp(g_SortCount, 256u, 16384u);
    if (i >= (sortN >> 1u)) return;

    uint j       = g_StageJ;
    uint k       = g_StageK;
    uint lowMask = j - 1u;
    uint idxA    = ((i & ~lowMask) << 1u) | (i & lowMask);
    uint idxB    = idxA | j;

    EmitterSortKey a = g_SortKeys[idxA];
    EmitterSortKey b = g_SortKeys[idxB];

    bool ascending = ((idxA & k) == 0u);
    bool aGreater  = (a.mortonKey > b.mortonKey) ||
                     (a.mortonKey == b.mortonKey && a.emitterSlot > b.emitterSlot);

    if (ascending == aGreater) {
        g_SortKeys[idxA] = b;
        g_SortKeys[idxB] = a;
    }
}

groupshared EmitterSortKey s_LocalKeys[512];

[numthreads(256, 1, 1)]
void CSBitonicSortLocal(uint3 gid : SV_GroupID, uint gtid : SV_GroupIndex) {
    uint sortN   = clamp(g_SortCount, 256u, 16384u);
    uint baseIdx = gid.x * 512u;

    EmitterSortKey sentinel;
    sentinel.mortonKey   = 0xFFFFFFFFu;
    sentinel.emitterSlot = 0xFFFFFFFFu;

    if (baseIdx + gtid < sortN) { s_LocalKeys[gtid] = g_SortKeys[baseIdx + gtid]; } else { s_LocalKeys[gtid] = sentinel; }
    if (baseIdx + gtid + 256u < sortN) { s_LocalKeys[gtid + 256u] = g_SortKeys[baseIdx + gtid + 256u]; } else { s_LocalKeys[gtid + 256u] = sentinel; }
    GroupMemoryBarrierWithGroupSync();

    if (g_StageK == 0u) {
        // Initial local sort for all k = 2..512 (collapses 45 global dispatches into 1)
        [loop] for (uint k = 2u; k <= 512u; k <<= 1u) {
            [loop] for (uint j = k >> 1u; j >= 1u; j >>= 1u) {
                uint lowMask = j - 1u;
                uint idxA    = ((gtid & ~lowMask) << 1u) | (gtid & lowMask);
                uint idxB    = idxA | j;
                EmitterSortKey a = s_LocalKeys[idxA];
                EmitterSortKey b = s_LocalKeys[idxB];
                bool ascending = (((baseIdx + idxA) & k) == 0u);
                bool aGreater  = (a.mortonKey > b.mortonKey) ||
                                 (a.mortonKey == b.mortonKey && a.emitterSlot > b.emitterSlot);
                if (ascending == aGreater) {
                    s_LocalKeys[idxA] = b;
                    s_LocalKeys[idxB] = a;
                }
                GroupMemoryBarrierWithGroupSync();
            }
        }
    } else {
        // Tail local merge for j = 256..1 under global outer stage k >= 1024
        bool ascending = ((baseIdx & g_StageK) == 0u);
        [loop] for (uint j = 256u; j >= 1u; j >>= 1u) {
            uint lowMask = j - 1u;
            uint idxA    = ((gtid & ~lowMask) << 1u) | (gtid & lowMask);
            uint idxB    = idxA | j;
            EmitterSortKey a = s_LocalKeys[idxA];
            EmitterSortKey b = s_LocalKeys[idxB];
            bool aGreater  = (a.mortonKey > b.mortonKey) ||
                             (a.mortonKey == b.mortonKey && a.emitterSlot > b.emitterSlot);
            if (ascending == aGreater) {
                s_LocalKeys[idxA] = b;
                s_LocalKeys[idxB] = a;
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }

    if (baseIdx + gtid < sortN) {
        g_SortKeys[baseIdx + gtid] = s_LocalKeys[gtid];
    }
    if (baseIdx + gtid + 256u < sortN) {
        g_SortKeys[baseIdx + gtid + 256u] = s_LocalKeys[gtid + 256u];
    }
}