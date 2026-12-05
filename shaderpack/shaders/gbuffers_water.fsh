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
uniform float frameTimeCounter;

in vec2 vTexCoord;
in vec4 vColor;
in vec3 vWorldNormal;
in vec3 vFeetPos;
flat in int vBlockId;

/* RENDERTARGETS: 1,2,3,4 */
layout(location = 0) out vec4 outColortex1;
layout(location = 1) out vec4 outColortex2;
layout(location = 2) out vec4 outColortex3;
layout(location = 3) out vec2 outColortex4;

float waterTexelHash(vec2 cell) {
    return fract(sin(dot(cell, vec2(127.1, 311.7))) * 43758.5453);
}

vec3 perturbWaterNormal(vec3 worldPos, vec3 baseNormal, float time, float dist) {
    // Discrete 16x16 world texel cell + traveling broken-up wave patches
    vec2 texelCell = floor(worldPos.xz * 16.0);
    vec2 snappedXZ = (texelCell + 0.5) * 0.0625;
    vec2 p         = mod(snappedXZ, 64.0);
    float distFade = 1.0 / (1.0 + dist * 0.045);

    float breakX = sin(p.y * 1.5708 - time * 0.65) * 0.90;
    float breakZ = sin(p.x * 1.5708 + time * 0.55) * 0.90;
    float rawDx  = cos(p.x * 3.14159 + breakX + time * 1.15) * 0.60 +
                   cos(p.x * 6.28318 - p.y * 1.5708 - time * 1.55) * 0.40;
    float rawDz  = cos(p.y * 3.14159 + breakZ - time * 1.05) * 0.60 +
                   cos(p.y * 6.28318 + p.x * 1.5708 + time * 1.45) * 0.40;

    // 4-step quantized slope + subtle animated per-16x16-texel facet jitter so individual texels catch highlights
    float stepDx  = floor(rawDx * 2.0 + 0.5) * 0.5;
    float stepDz  = floor(rawDz * 2.0 + 0.5) * 0.5;
    float hPhase  = waterTexelHash(mod(texelCell, 256.0)) * 6.28318;
    float texelFx = sin(hPhase + time * 1.6) * 0.22;
    float texelFz = cos(hPhase - time * 1.4) * 0.22;

    vec3 ripple = vec3(-(stepDx + texelFx) * (0.068 * distFade), 0.0, -(stepDz + texelFz) * (0.068 * distFade));
    return normalize(baseNormal + ripple);
}

void main() {
    vec4 texSample = texture(gtexture, vTexCoord);
    if (texSample.a < 0.02) {
        discard;
    }

    int effectiveId = (vBlockId == BLOCK_ID_GLASS_ICE) ? BLOCK_ID_GLASS_ICE : BLOCK_ID_WATER;
    vec3 linearAlbedo = clampLinearAlbedo(srgbToLinear(texSample.rgb * vColor.rgb));
    if (effectiveId == BLOCK_ID_WATER) {
        linearAlbedo = mix(linearAlbedo, vec3(0.02, 0.13, 0.21), 0.78);
    }

    vec4 labSpec      = texture(specular, vTexCoord);
    bool hasLabPbr    = dot(labSpec.rgb, vec3(1.0)) > 0.001 && effectiveId != BLOCK_ID_WATER;
    SurfaceMaterial mat = evaluateSurfaceMaterial(linearAlbedo, labSpec, effectiveId, hasLabPbr);

    vec3 worldNormal = normalize(vWorldNormal);
    if (effectiveId == BLOCK_ID_WATER && abs(worldNormal.y) > 0.5) {
        worldNormal = perturbWaterNormal(vFeetPos + cameraPosition, worldNormal, frameTimeCounter, length(vFeetPos));
    }

    vec2 mvec = computeStaticWorldMotion(
        vFeetPos,
        gbufferProjection,
        gbufferPreviousProjection,
        gbufferModelView,
        gbufferPreviousModelView,
        cameraPosition,
        previousCameraPosition
    );

    outColortex1 = vec4(linearAlbedo, packMaterialFlags(0u, MAT_FLAG_WATER_TRANSMISSIVE));
    outColortex2 = vec4(mat.specularF0, mat.linearRoughness);
    float glassAlphaPack = (effectiveId == BLOCK_ID_GLASS_ICE) ? clamp(texSample.a * 0.45, 0.05, 0.45) : 0.0; outColortex3 = vec4(worldNormal, glassAlphaPack);
    outColortex4 = mvec;
}
