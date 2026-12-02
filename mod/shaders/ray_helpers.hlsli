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
                alpha = g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).a;
            }
            if (alpha >= 0.5) {
                q.CommitNonOpaqueTriangleHit();
                break;
            }
        }
    }

    return (q.CommittedStatus() == COMMITTED_NOTHING) ? 1.0 : 0.0;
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
                alpha = g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).a;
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
    float3 fallbackAlbedo = float3(0.32, 0.30, 0.26);
    if ((instFlags & 1u) != 0u) {
        fallbackAlbedo = float3(0.14, 0.28, 0.08);
    } else if ((instFlags & 2u) != 0u) {
        fallbackAlbedo = float3(0.03, 0.15, 0.22);
    }

    outHit.valid         = true;
    outHit.t             = q.CommittedRayT();
    outHit.worldPos      = origin + dir * outHit.t;
    outHit.worldNormal   = worldNormal;
    outHit.albedo        = hasRealAtlas
        ? clamp(SrgbToLinear(g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).rgb), 0.02, 0.99)
        : fallbackAlbedo;
    outHit.instanceFlags = instFlags;
    return true;
}

#endif // VANILLART_RAY_HELPERS_HLSLI
