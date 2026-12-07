#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"
#include "lib/material.glsl"
#include "lib/motion.glsl"

uniform sampler2D gtexture;
uniform sampler2D specular;

uniform mat4 gbufferModelView;
uniform mat4 gbufferPreviousModelView;
uniform mat4 gbufferProjection;
uniform mat4 gbufferPreviousProjection;
uniform vec3 cameraPosition;
uniform vec3 previousCameraPosition;

in vec2 vTexCoord;
in vec4 vColor;
in vec3 vWorldNormal;
in vec3 vWorldTangent;
in vec3 vWorldBitangent;
in vec3 vFeetPos;
flat in vec2 vMidCoord;
flat in vec2 vAbsMidCoord;
flat in int  vBlockId;

/* RENDERTARGETS: 1,2,3,4 */
layout(location = 0) out vec4 outColortex1;
layout(location = 1) out vec4 outColortex2;
layout(location = 2) out vec4 outColortex3;
layout(location = 3) out vec2 outColortex4;

// Strips Bedrock's smooth per-vertex AO / directional face shading from vColor.rgb
// while preserving biome tint (grass, leaves, vines) so 16x16 texel-snapped GI handles all AO.
vec3 stripBakedVertexAO(vec3 vc) {
    float maxC   = max(vc.r, max(vc.g, vc.b));
    float minC   = min(vc.r, min(vc.g, vc.b));
    float chroma = maxC - minC;
    if (chroma < 0.025) {
        return vec3(1.0);
    }
    float targetPeak = max(maxC, 0.68);
    return clamp(vc * (targetPeak / max(maxC, 1e-4)), vec3(0.0), vec3(1.0));
}

void main() {
    vec4 texSample = texture(gtexture, vTexCoord);
    if (texSample.a < 0.5) {
        discard;
    }

    // Unlit linear diffuse albedo (no vanilla lightmap or smooth vertex AO bake)
    vec3 vertexTint   = stripBakedVertexAO(vColor.rgb);
    vec3 linearAlbedo = clampLinearAlbedo(srgbToLinear(texSample.rgb * vertexTint));

    // LabPBR specular sample (only active when USE_LABPBR_TEXTURES=1 so Arke's default specular never disables IPBR+ / GN)
    vec4 labSpec   = texture(specular, vTexCoord);
    bool hasLabPbr = (USE_LABPBR_TEXTURES != 0) && (dot(labSpec.rgb, vec3(1.0)) > 0.001);

    SurfaceMaterial mat = evaluateSurfaceMaterial(linearAlbedo, labSpec, vBlockId, hasLabPbr);
    uint emissiveTier   = max(emissiveTierFromBlockId(vBlockId), mat.extraEmissiveTier);
    uint matFlags       = matFlagsFromBlockId(vBlockId);
    if (mat.albedoBoost != 1.0) {
        linearAlbedo = clampLinearAlbedo(linearAlbedo * mat.albedoBoost);
    }

    // Procedural self-shadowing for composite emitters (torches, lanterns, candles, campfires):
    // non-glowing body texels (wood sticks, iron cages) drop to emissiveTier=0 so they receive shadows.
    if (emissiveTier == 4u || emissiveTier == 7u || emissiveTier == 9u ||
        emissiveTier == 10u || emissiveTier == 11u) {
        vec4 mip0Tex = textureLod(gtexture, vTexCoord, 0.0);
        float texPeak = max(mip0Tex.r, max(mip0Tex.g, mip0Tex.b));
        float texLum  = dot(mip0Tex.rgb, vec3(0.2126, 0.7152, 0.0722));
        if (texPeak < 0.62 && texLum < 0.45) {
            emissiveTier = 0u;
        }
    } else if (emissiveTier == 3u) {
        // Keep only bright firefly dots / glowing lichen specks; drop dark green bush leaves to unlit
        float texPeak = max(texSample.r, max(texSample.g, texSample.b));
        float texLum  = dot(texSample.rgb, vec3(0.2126, 0.7152, 0.0722));
        bool  isFireflyDot = (texSample.r > 0.72 && texSample.g > 0.65 && texSample.b < 0.52);
        if (!isFireflyDot && !(texPeak > 0.82 && texLum > 0.68)) {
            emissiveTier = 0u;
        }
    } else if (emissiveTier == 6u) {
        // Isolate warm glowing texels only (blaze rods, glow berries, magma cracks); keep stone/green leaves unlit
        bool isWarmGlow = (texSample.r > texSample.g * 1.08) && (texSample.r > texSample.b * 1.35) && (texSample.r > 0.45);
        if (!isWarmGlow) {
            emissiveTier = 0u;
        }
    }

    vec3 worldNormal = normalize(vWorldNormal);
    if (!gl_FrontFacing && (matFlags & MAT_FLAG_FOLIAGE_CUTOUT) != 0u) {
        worldNormal = -worldNormal;
    }

    // Revox-style carved generated normals using Arke's at_tangent & mc_midTexCoord (with cotangent fallback)
    float gnStrength = ((matFlags & (MAT_FLAG_FOLIAGE_CUTOUT | MAT_FLAG_WATER_TRANSMISSIVE)) != 0u || hasLabPbr)
        ? 0.0
        : 1.0;
    worldNormal = computeGeneratedNormalTerrain(
        gtexture, vTexCoord, worldNormal, vWorldTangent, vWorldBitangent, vMidCoord, vAbsMidCoord, vFeetPos, gnStrength
    );

    vec2 mvec = computeStaticWorldMotion(
        vFeetPos,
        gbufferProjection,
        gbufferPreviousProjection,
        gbufferModelView,
        gbufferPreviousModelView,
        cameraPosition,
        previousCameraPosition
    );

    outColortex1 = vec4(linearAlbedo, packMaterialFlags(emissiveTier, matFlags));
    outColortex2 = vec4(mat.specularF0, mat.linearRoughness);
    outColortex3 = vec4(worldNormal, 0.0); // .a overwritten by DXR RayQuery CS
    outColortex4 = mvec;
}
