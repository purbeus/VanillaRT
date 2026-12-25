#ifndef VIBRANTPT_RAY_HELPERS_HLSLI
#define VIBRANTPT_RAY_HELPERS_HLSLI

#include "contract_abi.hlsli"

struct HitInfo {
    bool   valid;
    float  t;
    float3 worldPos;
    float3 worldNormal;
    float3 albedo;
    uint   instanceFlags;
};

static const float3 kMatFallbackAlbedo[64] = {
    float3(0.32, 0.30, 0.28), // 0: Default / generic
    float3(0.11, 0.34, 0.06), // 1: Oak / jungle / acacia / moss / azalea leaves
    float3(0.03, 0.15, 0.22), // 2: Water
    float3(0.18, 0.32, 0.10), // 3: Grass top / moss block
    float3(0.24, 0.14, 0.07), // 4: Dirt / mud / podzol
    float3(0.74, 0.72, 0.68), // 5: Quartz / calcite / snow / iron
    float3(0.09, 0.09, 0.11), // 6: Deepslate / blackstone / obsidian / basalt
    float3(0.30, 0.30, 0.29), // 7: Stone bricks
    float3(0.26, 0.26, 0.26), // 8: Stone / cobble / andesite / tuff
    float3(0.36, 0.22, 0.10), // 9: Oak planks / chests / barrels
    float3(0.20, 0.13, 0.07), // 10: Logs / bark
    float3(0.68, 0.22, 0.10), // 11: Raw / fresh copper
    float3(0.66, 0.58, 0.34), // 12: Sand / sandstone / end_stone
    float3(0.42, 0.18, 0.12), // 13: Terracotta / granite / bricks
    float3(0.42, 0.16, 0.54), // 14: Purpur / amethyst
    float3(0.55, 0.78, 0.74), // 15: Emissive: Sea lantern / prismarine / end rod
    float3(0.75, 0.52, 0.22), // 16: Emissive: Glowstone / lamp / torch / lantern
    float3(0.95, 0.42, 0.08), // 17: Emissive: Lava / magma / shroomlight / brewing
    float3(0.14, 0.76, 0.78), // 18: Emissive: Soul lantern / soul fire
    float3(0.58, 0.12, 0.85), // 19: Emissive: Nether portal / crying obsidian / respawn anchor
    float3(0.85, 0.08, 0.06), // 20: Emissive: Redstone block / redstone torch
    float3(0.16, 0.44, 0.30), // 21: Weathered copper
    float3(0.62, 0.11, 0.08), // 22: Generic red / orange
    float3(0.07, 0.16, 0.56), // 23: Lapis / generic blue
    float3(0.86, 0.62, 0.10), // 24: Gold / generic yellow
    float3(0.54, 0.54, 0.55), // 25: Iron / light gray generic
    // 26..41: All 16 Minecraft dye colors
    float3(0.78, 0.78, 0.78), // 26: White
    float3(0.42, 0.42, 0.40), // 27: Light gray
    float3(0.14, 0.15, 0.16), // 28: Gray
    float3(0.03, 0.03, 0.04), // 29: Black
    float3(0.22, 0.12, 0.06), // 30: Brown
    float3(0.58, 0.06, 0.05), // 31: Red
    float3(0.82, 0.24, 0.03), // 32: Orange
    float3(0.84, 0.64, 0.05), // 33: Yellow
    float3(0.24, 0.64, 0.06), // 34: Lime
    float3(0.12, 0.30, 0.06), // 35: Green
    float3(0.04, 0.34, 0.38), // 36: Cyan
    float3(0.14, 0.46, 0.76), // 37: Light blue
    float3(0.06, 0.12, 0.56), // 38: Blue
    float3(0.34, 0.06, 0.58), // 39: Purple
    float3(0.64, 0.10, 0.54), // 40: Magenta
    float3(0.82, 0.34, 0.54), // 41: Pink
    // 42..46: Distinct foliage & leaf variants
    float3(0.07, 0.20, 0.07), // 42: Spruce / dark_oak leaves
    float3(0.18, 0.36, 0.10), // 43: Birch leaves
    float3(0.84, 0.44, 0.62), // 44: Cherry leaves
    float3(0.36, 0.38, 0.36), // 45: Pale oak leaves
    float3(0.14, 0.30, 0.06), // 46: Mangrove leaves
    // 47..53: Distinct wood families
    float3(0.18, 0.10, 0.05), // 47: Spruce / dark_oak wood
    float3(0.48, 0.24, 0.10), // 48: Jungle / acacia wood
    float3(0.34, 0.10, 0.07), // 49: Mangrove wood
    float3(0.66, 0.38, 0.40), // 50: Cherry wood
    float3(0.36, 0.08, 0.14), // 51: Crimson wood
    float3(0.08, 0.34, 0.32), // 52: Warped wood
    float3(0.68, 0.64, 0.58), // 53: Pale oak wood
    // 54..57: Copper oxidation & minerals
    float3(0.46, 0.26, 0.20), // 54: Exposed copper
    float3(0.10, 0.52, 0.42), // 55: Oxidized copper
    float3(0.14, 0.56, 0.52), // 56: Diamond / prismarine
    float3(0.08, 0.64, 0.20), // 57: Emerald
    // 58..59: Nether / red sand
    float3(0.58, 0.20, 0.07), // 58: Red sand / red sandstone
    float3(0.26, 0.07, 0.07), // 59: Netherrack / nether bricks
    // 60..63: Bamboo wood, Birch wood, Mud bricks/packed mud, Dark prismarine/sculk
    float3(0.66, 0.56, 0.16), // 60: Bamboo wood (planks, mosaic, stripped bamboo, hay)
    float3(0.60, 0.52, 0.32), // 61: Birch wood (pale tan planks/stairs/slabs)
    float3(0.46, 0.34, 0.24), // 62: Packed mud / mud bricks
    float3(0.10, 0.28, 0.28)  // 63: Dark prismarine / sculk
};

float3 GetMaterialFallbackAlbedo(uint matId, uint instFlags) {
    if (matId == 0u) {
        if ((instFlags & 1u) != 0u) return kMatFallbackAlbedo[1];
        if ((instFlags & 2u) != 0u) return kMatFallbackAlbedo[2];
    }
    return kMatFallbackAlbedo[min(matId, 63u)];
}

// Decodes active resource-pack + biome-tinted RGB15 packed in uv.y (>= 3.5) by StandaloneChunkStreamer (zero ABI change).
float3 DecodePackVertexAlbedo(float2 uv, float3 fallbackAlbedo) {
    if (uv.y >= 3.5) {
        uint pk = uint(floor(uv.y)) - 4u;
        float3 srgb = float3(
            float((pk >> 10u) & 31u) * (1.0 / 31.0),
            float((pk >> 5u)  & 31u) * (1.0 / 31.0),
            float( pk         & 31u) * (1.0 / 31.0)
        );
        return clamp(SrgbToLinear(srgb), 0.02, 0.99);
    }
    return fallbackAlbedo;
}

bool IsFoliageMaterial(uint hitInstanceFlags) {
    uint matId = (hitInstanceFlags >> 8u) & 0xFFu;
    return ((hitInstanceFlags & 1u) != 0u) || (matId == 1u) || (matId >= 42u && matId <= 46u);
}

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

// Unified 4-band 16x16 WIC texture alpha cutout (g_CutoutAlphaMasks, t17):
//   uv.x >= 6143.5 -> Band 4 Copper Grates (6144 + id): solid metal cutout grates (never skipped)
//   uv.x >= 4095.5 -> Band 3 Structural    (4096 + id): doors, trapdoors (never skipped)
//   uv.x >= 2099.5 -> Band 2 Canopy        (2100 + id): leaves, vines (commit solid > 44 m)
//   uv.x >=   99.5 -> Band 1 Flora         ( 100 + id): grass, flowers, crops, saplings (skip > 26 m)
// Compact fallbacks when maskId == 0: uv.x >= 1.5 generic grass, uv.x <= -2.5 porous leaves.
float EvalProceduralCutoutAlpha(float2 uv, float3 hitWorldPos, bool hasRealAtlas) {
    if (uv.x >= 99.5) {
        uint uInt   = uint(floor(uv.x));
        uint maskId = (uInt >= 6144u) ? (uInt - 6144u)
                    : (uInt >= 4096u) ? (uInt - 4096u)
                    : (uInt >= 2100u) ? (uInt - 2100u)
                                      : (uInt - 100u);
        uint wordCount = 0u, stride = 0u;
        g_CutoutAlphaMasks.GetDimensions(wordCount, stride);
        uint maxMasks = wordCount >> 3u;
        if (maskId > 0u && maskId < maxMasks) {
            float  luvV = (uv.y >= 3.5) ? frac(uv.y) : uv.y;
            float2 luv  = saturate(float2(frac(uv.x), luvV));
            uint   ix   = min(uint(floor(luv.x * 16.0)), 15u);
            uint   iy   = min(uint(floor(luv.y * 16.0)), 15u);
            uint   w   = g_CutoutAlphaMasks[maskId * 8u + (iy >> 1u)];
            uint   bit = ((iy & 1u) * 16u) + ix;
            return ((w >> bit) & 1u) != 0u ? 1.0 : 0.0;
        }
        return 1.0;
    }
    if (uv.x >= 1.5) {
        float  luvV = (uv.y >= 3.5) ? frac(uv.y) : uv.y;
        float2 luv  = saturate(float2(uv.x - 2.0, luvV));
        uint   ix  = min(uint(floor(luv.x * 16.0)), 15u);
        uint   iy  = min(uint(floor(luv.y * 16.0)), 15u);
        int3   blk = int3(floor(hitWorldPos));
        uint   sh  = uint(blk.x * 374761393 + blk.y * 668265263 + blk.z * 2147483647);
        sh         = (sh ^ (sh >> 13u)) * 1274126177u;
        uint s0    = 2u + (sh & 3u);
        uint s1    = 6u + ((sh >> 3u) & 2u);
        uint s2    = 9u + ((sh >> 5u) & 2u);
        uint s3    = 12u + ((sh >> 7u) & 2u);
        uint h0    = 7u + ((sh >> 9u) & 7u);
        uint h1    = 9u + ((sh >> 12u) & 7u);
        uint h2    = 8u + ((sh >> 15u) & 7u);
        uint h3    = 6u + ((sh >> 18u) & 7u);
        uint sway  = (iy >= 6u) ? 1u : 0u;
        bool b0    = (iy <= h0) && (abs(int(ix) - int(s0 - sway)) <= ((iy < 6u) ? 1 : 0));
        bool b1    = (iy <= h1) && (abs(int(ix) - int(s1))        <= ((iy < 6u) ? 1 : 0));
        bool b2    = (iy <= h2) && (abs(int(ix) - int(s2))        <= ((iy < 6u) ? 1 : 0));
        bool b3    = (iy <= h3) && (abs(int(ix) - int(s3 + sway)) <= ((iy < 6u) ? 1 : 0));
        return (b0 || b1 || b2 || b3) ? 1.0 : 0.0;
    }
    if (uv.x <= -2.5) {
        int3 t3 = int3(floor(hitWorldPos * 16.0));
        uint h  = uint(t3.x * 374761393 + t3.y * 668265263 + t3.z * 1442695041);
        h       = (h ^ (h >> 13u)) * 1274126177u;
        return (((h ^ (h >> 16u)) & 0xFFu) >= 36u) ? 1.0 : 0.0;
    }
    if (hasRealAtlas && uv.x >= 0.0 && uv.y >= 0.0) {
        return g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).a;
    }
    return 1.0;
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

    uint cutoutSteps = 0u;
    while (cutoutSteps < 64u && q.Proceed()) {
        ++cutoutSteps;
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            float  candT = q.CandidateTriangleRayT();
            float2 uv    = FetchHitUV(
                q.CandidateInstanceID(),
                q.CandidatePrimitiveIndex(),
                q.CandidateTriangleBarycentrics()
            );
            // w59: Distant upright cross-quad flora (>26m) is sub-pixel: skip without committing to keep meadows fast & clean
            if (uv.x >= 1.5 && uv.x < 2099.5 && candT > 26.0) {
                continue;
            }
            // Far porous canopy leaves (>44m) are sub-pixel: commit immediately to avoid forest Proceed() stalls
            if (((uv.x >= 2099.5 && uv.x < 4095.5) || uv.x <= -2.5) && candT > 44.0) {
                q.CommitNonOpaqueTriangleHit();
                break;
            }
            float3 candW = g_CameraPos.xyz + origin + dir * candT;
            if (EvalProceduralCutoutAlpha(uv, candW, hasRealAtlas) >= 0.5) {
                q.CommitNonOpaqueTriangleHit();
                break;
            }
        }
    }

    return (q.CommittedStatus() == COMMITTED_NOTHING) ? 1.0 : 0.0;
}

// w66: Local emitter shadow ray WITHOUT RAY_FLAG_CULL_BACK_FACING_TRIANGLES
// Eliminates 1-texel diagonal blocklight leaks through 90-degree interior block corners.
float TraceLocalShadowVisibility(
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
                       RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_SceneTLAS, flags, instanceMask, ray);

    uint cutoutSteps = 0u;
    while (cutoutSteps < 64u && q.Proceed()) {
        ++cutoutSteps;
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            float  candT = q.CandidateTriangleRayT();
            float2 uv    = FetchHitUV(
                q.CandidateInstanceID(),
                q.CandidatePrimitiveIndex(),
                q.CandidateTriangleBarycentrics()
            );
            if (uv.x >= 1.5 && uv.x < 2099.5 && candT > 26.0) {
                continue;
            }
            if (((uv.x >= 2099.5 && uv.x < 4095.5) || uv.x <= -2.5) && candT > 44.0) {
                q.CommitNonOpaqueTriangleHit();
                break;
            }
            float3 candW = g_CameraPos.xyz + origin + dir * candT;
            if (EvalProceduralCutoutAlpha(uv, candW, hasRealAtlas) >= 0.5) {
                q.CommitNonOpaqueTriangleHit();
                break;
            }
        }
    }

    return (q.CommittedStatus() == COMMITTED_NOTHING) ? 1.0 : 0.0;
}

// Milestone 4: Two-query sequential first-hit tinted shadow traversal (CONTRACT.md §4.7: single live RayQuery)
float3 DecodeTransmissiveTint(uint tintId) {
    static const float3 kTintPalette[20] = {
        float3(0.68, 0.90, 0.98), // 0: Water (crystal aqua light transmission >= 0.85 luma)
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
        float3(0.08, 0.08, 0.10), // 16: Black / tinted glass
        float3(0.92, 0.96, 0.98), // 17: Clear glass / ice
        float3(0.42, 0.88, 0.34), // 18: Slime block (translucent emerald-lime gel)
        float3(0.96, 0.72, 0.16)  // 19: Honey block (translucent golden amber gel)
    };
    return kTintPalette[min(tintId, 19u)];
}

// Soft physical sun shadow ray with translucent grass/foliage transmission (~0.18..0.26 tinted transmission
// through grass blades & leaves; solid walls, terrain & structural cutouts still cast 100% opaque shadows!).
float3 TraceSoftFoliageShadowVisibility(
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

    const uint flags = RAY_FLAG_CULL_BACK_FACING_TRIANGLES |
                       RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
    RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_SceneTLAS, flags, instanceMask, ray);

    float3 foliageTrans = float3(1.0, 1.0, 1.0);
    uint   foliageHits  = 0u;
    uint   cutoutSteps  = 0u;
    while (cutoutSteps < 64u && q.Proceed()) {
        ++cutoutSteps;
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            float  candT  = q.CandidateTriangleRayT();
            uint   instId = q.CandidateInstanceID();
            uint   primId = q.CandidatePrimitiveIndex();
            float2 uv     = FetchHitUV(instId, primId, q.CandidateTriangleBarycentrics());
            // Distant upright cross-quad flora (>26m) is sub-pixel: skip cleanly
            if (uv.x >= 1.5 && uv.x < 2099.5 && candT > 26.0) {
                continue;
            }
            const bool isStructuralCutout = (uv.x >= 4095.5);
            if (!isStructuralCutout && ((uv.x >= 2099.5 && uv.x < 4095.5) || uv.x <= -2.5) && candT > 44.0) {
                // Far porous canopy leaves: partial soft shadow transmission (solid shadow after 3 layers)
                foliageTrans *= float3(0.20, 0.25, 0.16);
                ++foliageHits;
                if (foliageHits >= 3u) {
                    q.CommitNonOpaqueTriangleHit();
                    break;
                }
                continue;
            }
            float3 candW = g_CameraPos.xyz + origin + dir * candT;
            if (EvalProceduralCutoutAlpha(uv, candW, hasRealAtlas) >= 0.5) {
                if (isStructuralCutout) {
                    // Doors, trapdoors, copper grates: 100% solid opaque shadow
                    q.CommitNonOpaqueTriangleHit();
                    break;
                }
                // Grass, ferns, flowers & leaves: physically plausible foliage-tinted translucent transmission (~0.18..0.26)
                uint instFlags = g_InstanceMetadata[instId].instanceFlags;
                uint matId     = FetchHitMaterialId(instId, primId);
                float3 fAlb    = DecodePackVertexAlbedo(uv, GetMaterialFallbackAlbedo(matId, instFlags));
                float3 layerT  = lerp(float3(0.18, 0.24, 0.14), clamp(fAlb * 0.55, 0.10, 0.36), 0.55);
                foliageTrans  *= layerT;
                ++foliageHits;
                if (foliageHits >= 3u) {
                    q.CommitNonOpaqueTriangleHit();
                    break;
                }
            }
        }
    }

    if (q.CommittedStatus() != COMMITTED_NOTHING) {
        return float3(0.0, 0.0, 0.0);
    }
    return foliageTrans;
}

float3 TraceTintedShadowVisibility(
    float3 origin,
    float3 dir,
    float  tMin,
    float  tMax,
    uint   opaqueMask,
    bool   hasRealAtlas
) {
    float3 baseVis = TraceSoftFoliageShadowVisibility(origin, dir, tMin, tMax, opaqueMask, hasRealAtlas);
    if (max(baseVis.r, max(baseVis.g, baseVis.b)) <= 1e-4) {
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
    uint transSteps = 0u;
    while (transSteps < 64u && qTrans.Proceed()) {
        ++transSteps;
        if (qTrans.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            qTrans.CommitNonOpaqueTriangleHit();
            break;
        }
    }

    if (qTrans.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        float2 uv = FetchHitUV(
            qTrans.CommittedInstanceID(),
            qTrans.CommittedPrimitiveIndex(),
            qTrans.CommittedTriangleBarycentrics()
        );
        uint tintId = (uv.x < -0.5) ? (uint)round(-uv.x) : 0u;
        return baseVis * DecodeTransmissiveTint(tintId);
    }
    return baseVis;
}

bool TraceClosestHitOpaque(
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

    const uint flags = RAY_FLAG_FORCE_OPAQUE |
                       RAY_FLAG_CULL_BACK_FACING_TRIANGLES |
                       RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_SceneTLAS, flags, instanceMask, ray);
    q.Proceed();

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
    float3 fallbackAlbedo = DecodePackVertexAlbedo(uv, GetMaterialFallbackAlbedo(matId, instFlags));

    outHit.valid         = true;
    outHit.t             = q.CommittedRayT();
    outHit.worldPos      = origin + dir * outHit.t;
    outHit.worldNormal   = worldNormal;
    outHit.albedo        = (hasRealAtlas && uv.x >= 0.0 && uv.x < 1.5 && uv.y >= 0.0 && uv.y < 3.5)
        ? clamp(SrgbToLinear(g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).rgb), 0.02, 0.99)
        : fallbackAlbedo;
    outHit.instanceFlags = (instFlags & 0xFFu) | ((matId & 0xFFu) << 8u);
    return true;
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

    uint cutoutSteps = 0u;
    while (cutoutSteps < 64u && q.Proceed()) {
        ++cutoutSteps;
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            float  candT = q.CandidateTriangleRayT();
            float2 uv    = FetchHitUV(
                q.CandidateInstanceID(),
                q.CandidatePrimitiveIndex(),
                q.CandidateTriangleBarycentrics()
            );
            if (uv.x >= 1.5 && uv.x < 2099.5 && candT > 26.0) {
                continue;
            }
            if (((uv.x >= 2099.5 && uv.x < 4095.5) || uv.x <= -2.5) && candT > 44.0) {
                q.CommitNonOpaqueTriangleHit();
            } else {
                float3 candW = g_CameraPos.xyz + origin + dir * candT;
                if (EvalProceduralCutoutAlpha(uv, candW, hasRealAtlas) >= 0.5) {
                    q.CommitNonOpaqueTriangleHit();
                }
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

    float3 fallbackAlbedo = DecodePackVertexAlbedo(uv, GetMaterialFallbackAlbedo(matId, instFlags));
    if (matId != 2u && (matId < 15u || matId > 20u)) {
        fallbackAlbedo *= (0.90 + 0.20 * tNoise);
    }

    outHit.valid         = true;
    outHit.t             = q.CommittedRayT();
    outHit.worldPos      = origin + dir * outHit.t;
    outHit.worldNormal   = worldNormal;
    outHit.albedo        = (hasRealAtlas && uv.x >= 0.0 && uv.x < 1.5 && uv.y >= 0.0 && uv.y < 3.5)
        ? clamp(SrgbToLinear(g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).rgb), 0.02, 0.99)
        : fallbackAlbedo;
    outHit.instanceFlags = (instFlags & 0xFFu) | ((matId & 0xFFu) << 8u);
    return true;
}

// w69: Shared solid-cube emitter helpers (eliminates diagonal corner blocklight leaks cleanly across PT + TexelCache + Glass/Water).
float3 SampleJitteredEmitterTarget(EmissiveLight l, float3 originWorld, float3 geoN, float3 xi01) {
    bool isSolidEm = ((l.blockTypeId & EMITTER_FLAG_SOLID_CUBE) != 0u);
    float3 toL     = l.position - originWorld;
    float  dist    = length(toL);
    float3 L       = (dist > 1e-5) ? (toL * rcp(dist)) : float3(0.0, 1.0, 0.0);
    float  area    = (isSolidEm ? 0.14 : 0.09) * max(g_ShadowSoftness, 0.0) * saturate(dot(geoN, L) * 3.0);
    float3 jOff    = (xi01 - 0.5) * area;
    jOff          -= geoN * min(dot(jOff, geoN), 0.0);
    float3 bMin    = floor(l.position);
    return clamp(l.position + jOff, bMin + 0.08, bMin + 0.92);
}

bool ResolveSolidEmitterSlabTMax(EmissiveLight l, float3 originRel, float3 L, out float outTMax, out bool outInsideExposed) {
    outTMax          = 0.0;
    outInsideExposed = false;
    float3 bMinRel = floor(l.position) - g_CameraPos.xyz;
    float3 bMaxRel = bMinRel + 1.0;
    float3 invD    = rcp(select(abs(L) < 1e-6, select(L >= 0.0, 1e-6, -1e-6), L));
    float3 t0      = (bMinRel - originRel) * invD;
    float3 t1      = (bMaxRel - originRel) * invD;
    float3 tmn     = min(t0, t1);
    float  tEnter;
    uint   faceBit;
    if (tmn.x >= tmn.y && tmn.x >= tmn.z) {
        tEnter  = tmn.x;
        faceBit = (L.x > 0.0) ? 3u : 2u; // ray enters -X (3) or +X (2)
    } else if (tmn.y >= tmn.z) {
        tEnter  = tmn.y;
        faceBit = (L.y > 0.0) ? 1u : 0u; // ray enters -Y (1) or +Y (0)
    } else {
        tEnter  = tmn.z;
        faceBit = (L.z > 0.0) ? 5u : 4u; // ray enters -Z (5) or +Z (4)
    }
    uint openMask = l.blockTypeId & EMITTER_OPEN_FACE_MASK;
    if (openMask == 0u || ((openMask >> faceBit) & 1u) == 0u) {
        return false; // Sealed face or completely encased solid block: zero light leak!
    }
    if (tEnter <= 0.004) {
        outInsideExposed = true;
        return true;
    }
    outTMax = max(tEnter - 0.004, 0.005);
    return true;
}

float3 TraceEmitterBlockVis(EmissiveLight l, float3 originRel, float3 L, float dist, uint instanceMask, bool hasRealAtlas, bool allowTinted) {
    bool isSolidEm = ((l.blockTypeId & EMITTER_FLAG_SOLID_CUBE) != 0u);
    float tMax = max(dist - 0.08, 0.01);
    if (isSolidEm) {
        bool insideExposed = false;
        if (!ResolveSolidEmitterSlabTMax(l, originRel, L, tMax, insideExposed)) {
            return float3(0.0, 0.0, 0.0);
        }
        if (insideExposed) return float3(1.0, 1.0, 1.0);
    } else if (dist <= 0.08) {
        return float3(1.0, 1.0, 1.0);
    }
    if (allowTinted && (g_CacheFlags & TEXEL_CACHE_FLAG_TINTED_SHADOWS) != 0u) {
        return TraceTintedShadowVisibility(originRel, L, 0.01, tMax, instanceMask, hasRealAtlas);
    }
    return TraceLocalShadowVisibility(originRel, L, 0.01, tMax, instanceMask, hasRealAtlas).xxx;
}

float TraceEmitterBlockOpaqueVis(EmissiveLight l, float3 originRel, float3 L, float dist, uint instanceMask) {
    bool isSolidEm = ((l.blockTypeId & EMITTER_FLAG_SOLID_CUBE) != 0u);
    float tMax = max(dist - 0.14, 0.015);
    if (isSolidEm) {
        bool insideExposed = false;
        if (!ResolveSolidEmitterSlabTMax(l, originRel, L, tMax, insideExposed)) {
            return 0.0;
        }
        if (insideExposed) return 1.0;
    } else if (dist <= 0.14) {
        return 1.0;
    }
    return TraceOpaqueShadowVisibility(originRel, L, 0.01, tMax, instanceMask);
}

#endif // VIBRANTPT_RAY_HELPERS_HLSLI
