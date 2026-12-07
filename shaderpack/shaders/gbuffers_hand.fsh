#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"
#include "lib/material.glsl"

uniform sampler2D gtexture;
uniform sampler2D specular;

in vec2 vTexCoord;
in vec4 vColor;
in vec3 vWorldNormal;

/* RENDERTARGETS: 1,2,3,4 */
layout(location = 0) out vec4 outColortex1;
layout(location = 1) out vec4 outColortex2;
layout(location = 2) out vec4 outColortex3;
layout(location = 3) out vec2 outColortex4;

void main() {
    vec4 texSample = texture(gtexture, vTexCoord);
    if (texSample.a < 0.1) {
        discard;
    }

    vec3 linearAlbedo = clampLinearAlbedo(srgbToLinear(texSample.rgb * vColor.rgb));
    vec4 labSpec      = texture(specular, vTexCoord);
    bool hasLabPbr    = (USE_LABPBR_TEXTURES != 0) && (dot(labSpec.rgb, vec3(1.0)) > 0.001);

    SurfaceMaterial mat = evaluateSurfaceMaterial(linearAlbedo, labSpec, 0, hasLabPbr);

    outColortex1 = vec4(linearAlbedo, packMaterialFlags(mat.extraEmissiveTier, MAT_FLAG_FIRST_PERSON_HAND));
    outColortex2 = vec4(mat.specularF0, mat.linearRoughness);
    outColortex3 = vec4(normalize(vWorldNormal), 0.0);
    // Camera-locked view-model: zero screen-space velocity prevents DLSS-RR hand ghosting
    outColortex4 = vec2(0.0);
}
