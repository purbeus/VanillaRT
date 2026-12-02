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

vec3 perturbWaterNormal(vec3 worldPos, vec3 baseNormal, float time, float dist) {
    vec2 p = mod(worldPos.xz, 64.0);
    float distFade = 1.0 / (1.0 + dist * 0.045);
    float dwDx = (2.3 * cos(p.x * 2.3 + time * 1.8) * cos(p.y * 2.1 - time * 1.4)) +
                 (2.35 * cos((p.x + p.y) * 4.7 - time * 2.6));
    float dwDz = (-2.1 * sin(p.x * 2.3 + time * 1.8) * sin(p.y * 2.1 - time * 1.4)) +
                 (2.35 * cos((p.x + p.y) * 4.7 - time * 2.6));
    vec3 ripple = vec3(-dwDx * (0.045 * distFade), 0.0, -dwDz * (0.045 * distFade));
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
    outColortex3 = vec4(worldNormal, 0.0);
    outColortex4 = mvec;
}
