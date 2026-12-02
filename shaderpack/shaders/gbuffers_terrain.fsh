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
in vec3 vFeetPos;
flat in int vBlockId;

/* RENDERTARGETS: 1,2,3,4 */
layout(location = 0) out vec4 outColortex1;
layout(location = 1) out vec4 outColortex2;
layout(location = 2) out vec4 outColortex3;
layout(location = 3) out vec2 outColortex4;

void main() {
    vec4 texSample = texture(gtexture, vTexCoord);
    if (texSample.a < 0.5) {
        discard;
    }

    // Unlit linear diffuse albedo (no vanilla lightmap bake)
    vec3 linearAlbedo = clampLinearAlbedo(srgbToLinear(texSample.rgb * vColor.rgb));

    // LabPBR specular optional sample (zero/empty if pack has no _s texture)
    vec4 labSpec  = texture(specular, vTexCoord);
    bool hasLabPbr = dot(labSpec.rgb, vec3(1.0)) > 0.001;

    SurfaceMaterial mat = evaluateSurfaceMaterial(linearAlbedo, labSpec, vBlockId, hasLabPbr);
    uint emissiveTier   = max(emissiveTierFromBlockId(vBlockId), mat.extraEmissiveTier);
    uint matFlags       = matFlagsFromBlockId(vBlockId);

    vec3 worldNormal = normalize(vWorldNormal);
    if (!gl_FrontFacing && (matFlags & MAT_FLAG_FOLIAGE_CUTOUT) != 0u) {
        worldNormal = -worldNormal;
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

    outColortex1 = vec4(linearAlbedo, packMaterialFlags(emissiveTier, matFlags));
    outColortex2 = vec4(mat.specularF0, mat.linearRoughness);
    outColortex3 = vec4(worldNormal, 0.0); // .a overwritten by DXR RayQuery CS
    outColortex4 = mvec;
}
