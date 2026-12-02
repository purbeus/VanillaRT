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

float TraceShadowVisibility(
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

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_SceneTLAS, RAY_FLAG_NONE, instanceMask, ray);

    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            float2 uv;
            float3 n;
            FetchHitTriangle(
                q.CandidateInstanceID(),
                q.CandidatePrimitiveIndex(),
                q.CandidateTriangleBarycentrics(),
                uv,
                n
            );
            float alpha = g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).a;
            if (alpha >= 0.5) {
                q.CommitNonOpaqueTriangleHit();
                return 0.0;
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
    out HitInfo outHit
) {
    outHit = (HitInfo)0;

    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_SceneTLAS, RAY_FLAG_NONE, instanceMask, ray);

    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            float2 uv;
            float3 n;
            FetchHitTriangle(
                q.CandidateInstanceID(),
                q.CandidatePrimitiveIndex(),
                q.CandidateTriangleBarycentrics(),
                uv,
                n
            );
            float alpha = g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).a;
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

    outHit.valid         = true;
    outHit.t             = q.CommittedRayT();
    outHit.worldPos      = origin + dir * outHit.t;
    outHit.worldNormal   = worldNormal;
    outHit.albedo        = clamp(SrgbToLinear(g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).rgb), 0.02, 0.99);
    outHit.instanceFlags = g_InstanceMetadata[instId].instanceFlags;
    return true;
}

#endif // VANILLART_RAY_HELPERS_HLSLI
