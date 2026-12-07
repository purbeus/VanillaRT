#ifndef VANILLART_RAY_HELPERS_HLSLI
#define VANILLART_RAY_HELPERS_HLSLI

#include "contract_abi.hlsli"

struct HitInfo {
    bool   valid;
    float  t;
    float3 worldPos;
    float3 worldNormal;
    float3 albedo;
    uint   instanceFlags;
};

bool HasRealBlockAtlas() {
    uint atlasW = 0u;
    uint atlasH = 0u;
    g_BlockAtlas.GetDimensions(atlasW, atlasH);
    return (atlasW > 1u && atlasH > 1u);
}

// Hardware-only opaque shadow ray (RAY_FLAG_FORCE_OPAQUE, zero alpha-test Proceed loop)
float TraceOpaqueShadowVisibility(
    float3 origin,
    float3 dir,
    float  tMin,
    float  tMax,
    uint   instanceMask
) {
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    const uint flags = RAY_FLAG_FORCE_OPAQUE |
                       RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
                       RAY_FLAG_CULL_BACK_FACING_TRIANGLES |
                       RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_SceneTLAS, flags, instanceMask, ray);
    q.Proceed();
    return (q.CommittedStatus() == COMMITTED_NOTHING) ? 1.0 : 0.0;
}

float TraceShadowVisibility(
    float3 origin,
    float3 dir,
    float  tMin,
    float  tMax,
    uint   instanceMask,
    bool   hasRealAtlas
) {
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    const uint flags = RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
                       RAY_FLAG_CULL_BACK_FACING_TRIANGLES |
                       RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_SceneTLAS, flags, instanceMask, ray);

    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            float alpha = 1.0;
            if (hasRealAtlas) {
                float2 uv;
                float3 n;
                FetchHitTriangle(
                    q.CandidateInstanceID(),
                    q.CandidatePrimitiveIndex(),
                    q.CandidateTriangleBarycentrics(),
                    uv,
                    n
                );
                if (uv.x >= 0.0 && uv.y >= 0.0) {
                    alpha = g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).a;
                }
            }
            if (alpha >= 0.5) {
                q.CommitNonOpaqueTriangleHit();
                break;
            }
        }
    }

    return (q.CommittedStatus() == COMMITTED_NOTHING) ? 1.0 : 0.0;
}

// Milestone 4: Two-query sequential first-hit tinted shadow traversal (CONTRACT.md �4.7: single live RayQuery)
float3 DecodeTransmissiveTint(uint tintId) {
    static const float3 kTintPalette[20] = {
        float3(0.46, 0.82, 0.96), // 0: Water (crystal aqua light transmission)
        float3(0.92, 0.93, 0.95), // 1: White stained glass
        float3(0.98, 0.34, 0.04), // 2: Orange
        float3(0.92, 0.06, 0.84), // 3: Magenta
        float3(0.16, 0.64, 0.98), // 4: Light blue
        float3(0.98, 0.84, 0.05), // 5: Yellow
        float3(0.32, 0.90, 0.06), // 6: Lime
        float3(0.98, 0.36, 0.58), // 7: Pink
        float3(0.36, 0.38, 0.42), // 8: Gray
        float3(0.66, 0.68, 0.72), // 9: Light gray
        float3(0.04, 0.66, 0.82), // 10: Cyan
        float3(0.56, 0.05, 1.00), // 11: Purple (deep saturated violet)
        float3(0.06, 0.16, 0.98), // 12: Blue
        float3(0.48, 0.22, 0.06), // 13: Brown
        float3(0.08, 0.68, 0.08), // 14: Green
        float3(0.96, 0.06, 0.05), // 15: Red
        float3(0.14, 0.14, 0.18), // 16: Black
        float3(0.92, 0.96, 0.98), // 17: Clear glass / ice
        float3(0.42, 0.88, 0.34), // 18: Slime block (translucent emerald-lime gel)
        float3(0.96, 0.72, 0.16)  // 19: Honey block (translucent golden amber gel)
    };
    return kTintPalette[min(tintId, 19u)];
}

float3 TraceTintedShadowVisibility(
    float3 origin,
    float3 dir,
    float  tMin,
    float  tMax,
    uint   opaqueMask,
    bool   hasRealAtlas
) {
    float opaqueVis = TraceShadowVisibility(origin, dir, tMin, tMax, opaqueMask, hasRealAtlas);
    if (opaqueVis <= 0.0) {
        return 0.0;
    }

    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    const uint flags = RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
                       RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> qTrans;
    qTrans.TraceRayInline(g_SceneTLAS, flags, RAY_MASK_WATER, ray);
    while (qTrans.Proceed()) {
        if (qTrans.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            qTrans.CommitNonOpaqueTriangleHit();
            break;
        }
    }

    if (qTrans.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        float2 uv;
        float3 n;
        FetchHitTriangle(
            qTrans.CommittedInstanceID(),
            qTrans.CommittedPrimitiveIndex(),
            qTrans.CommittedTriangleBarycentrics(),
            uv,
            n
        );
        uint tintId = (uv.x < -0.5) ? (uint)round(-uv.x) : 0u;
        return DecodeTransmissiveTint(tintId);
    }
    return 1.0;
}

bool TraceClosestHit(
    float3      origin,
    float3      dir,
    float       tMin,
    float       tMax,
    uint        instanceMask,
    bool        hasRealAtlas,
    out HitInfo outHit
) {
    outHit = (HitInfo)0;

    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_SceneTLAS, RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, instanceMask, ray);

    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            float alpha = 1.0;
            if (hasRealAtlas) {
                float2 uv;
                float3 n;
                FetchHitTriangle(
                    q.CandidateInstanceID(),
                    q.CandidatePrimitiveIndex(),
                    q.CandidateTriangleBarycentrics(),
                    uv,
                    n
                );
                if (uv.x >= 0.0 && uv.y >= 0.0) {
                    alpha = g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).a;
                }
            }
            if (alpha >= 0.5) {
                q.CommitNonOpaqueTriangleHit();
            }
        }
    }

    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        return false;
    }

    uint instId = q.CommittedInstanceID();
    float2 uv;
    float3 worldNormal;
    FetchHitTriangle(
        instId,
        q.CommittedPrimitiveIndex(),
        q.CommittedTriangleBarycentrics(),
        uv,
        worldNormal
    );

    if (dot(worldNormal, dir) > 0.0) {
        worldNormal = -worldNormal;
    }

    uint instFlags = g_InstanceMetadata[instId].instanceFlags;
    uint matId     = FetchHitMaterialId(instId, q.CommittedPrimitiveIndex());
    uint2 tPx      = uint2(floor(frac(uv) * 16.0));
    uint  th       = (tPx.x * 374761393u + tPx.y * 668265263u + matId * 1442695041u);
    th             = (th ^ (th >> 13u)) * 1274126177u;
    float tNoise   = float((th ^ (th >> 16u)) & 0xFFu) * (1.0 / 255.0);

    float3 fallbackAlbedo = float3(0.32, 0.30, 0.28);
    if ((instFlags & 1u) != 0u || matId == 1u) {
        fallbackAlbedo = float3(0.11, 0.26, 0.06) * (0.78 + 0.44 * tNoise); // Foliage / leaves
    } else if ((instFlags & 2u) != 0u || matId == 2u) {
        fallbackAlbedo = float3(0.03, 0.15, 0.22); // Water
    } else if (matId == 3u) {
        fallbackAlbedo = float3(0.18, 0.30, 0.11) * (0.85 + 0.30 * tNoise); // Grass top / moss
    } else if (matId == 4u) {
        fallbackAlbedo = float3(0.24, 0.14, 0.07) * (0.82 + 0.36 * tNoise); // Dirt / mud
    } else if (matId == 5u) {
        float border   = (tPx.x == 0u || tPx.y == 0u) ? 0.92 : 1.0;
        fallbackAlbedo = float3(0.74, 0.72, 0.68) * border * (0.95 + 0.08 * tNoise); // Quartz / white concrete
    } else if (matId == 6u) {
        float mortar   = ((tPx.y & 3u) == 0u) ? 0.72 : 1.0;
        fallbackAlbedo = float3(0.11, 0.11, 0.13) * mortar * (0.84 + 0.32 * tNoise); // Deepslate / blackstone
    } else if (matId == 7u) {
        bool  isMortar = ((tPx.y & 7u) == 0u) || (((tPx.x + ((tPx.y >> 3u) * 8u)) & 15u) == 0u);
        fallbackAlbedo = float3(0.30, 0.30, 0.29) * (isMortar ? 0.68 : (0.88 + 0.24 * tNoise)); // Stone bricks
    } else if (matId == 8u) {
        fallbackAlbedo = float3(0.30, 0.30, 0.30) * (0.84 + 0.32 * tNoise); // Stone / cobble
    } else if (matId == 9u) {
        float plankSeam = ((tPx.y & 3u) == 0u) ? 0.76 : 1.0;
        fallbackAlbedo  = float3(0.36, 0.22, 0.10) * plankSeam * (0.88 + 0.22 * tNoise); // Wood planks / chests
    } else if (matId == 10u) {
        float barkLine = ((tPx.x & 1u) == 0u) ? 0.85 : 1.0;
        fallbackAlbedo = float3(0.20, 0.13, 0.07) * barkLine * (0.85 + 0.28 * tNoise); // Logs / bark
    } else if (matId == 11u) {
        fallbackAlbedo = float3(0.64, 0.20, 0.07) * (0.88 + 0.24 * tNoise); // Unoxidized copper (rich warm orange bounce)
    } else if (matId == 12u) {
        fallbackAlbedo = float3(0.68, 0.62, 0.40) * (0.90 + 0.20 * tNoise); // Sand
    } else if (matId == 13u) {
        fallbackAlbedo = float3(0.46, 0.20, 0.12) * (0.88 + 0.22 * tNoise); // Terracotta / granite / brick
    } else if (matId == 14u) {
        fallbackAlbedo = float3(0.38, 0.14, 0.50) * (0.84 + 0.32 * tNoise); // Purple / amethyst
    } else if (matId == 15u) {
        fallbackAlbedo = float3(0.55, 0.78, 0.74) * (0.90 + 0.18 * tNoise); // Sea lantern / prismarine / end rod
    } else if (matId == 16u) {
        fallbackAlbedo = float3(0.75, 0.52, 0.22) * (0.88 + 0.24 * tNoise); // Glowstone / lamp / torch
    } else if (matId == 17u) {
        fallbackAlbedo = float3(0.95, 0.42, 0.08); // Brewing stand blaze / lava / magma
    } else if (matId == 18u) {
        fallbackAlbedo = float3(0.14, 0.76, 0.78); // Soul lantern / soul fire
    } else if (matId == 19u) {
        fallbackAlbedo = float3(0.58, 0.12, 0.85); // Nether portal / crying obsidian
    } else if (matId == 20u) {
        fallbackAlbedo = float3(0.85, 0.08, 0.06); // Redstone block / redstone torch
    } else if (matId == 21u) {
        fallbackAlbedo = float3(0.14, 0.44, 0.34) * (0.88 + 0.22 * tNoise); // Weathered / oxidized copper patina
    } else if (matId == 22u) {
        fallbackAlbedo = float3(0.62, 0.11, 0.08) * (0.90 + 0.18 * tNoise); // Red / orange wool, concrete, glazed
    } else if (matId == 23u) {
        fallbackAlbedo = float3(0.10, 0.26, 0.56) * (0.90 + 0.18 * tNoise); // Blue / cyan / lapis blocks
    } else if (matId == 24u) {
        fallbackAlbedo = float3(0.86, 0.62, 0.10) * (0.90 + 0.18 * tNoise); // Gold / yellow blocks
    } else if (matId == 25u) {
        fallbackAlbedo = float3(0.54, 0.54, 0.55) * (0.94 + 0.10 * tNoise); // Light gray concrete / iron
    }

    outHit.valid         = true;
    outHit.t             = q.CommittedRayT();
    outHit.worldPos      = origin + dir * outHit.t;
    outHit.worldNormal   = worldNormal;
    outHit.albedo        = hasRealAtlas
        ? clamp(SrgbToLinear(g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).rgb), 0.02, 0.99)
        : fallbackAlbedo;
    outHit.instanceFlags = (instFlags & 0xFFu) | ((matId & 0xFFu) << 8u);
    return true;
}

#endif // VANILLART_RAY_HELPERS_HLSLI
