#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"
#include "lib/material.glsl"
#include "lib/motion.glsl"

uniform sampler2D gtexture;
uniform sampler2D specular;

uniform vec4 entityColor;
uniform mat4 gbufferModelView;
uniform mat4 gbufferPreviousModelView;
uniform mat4 gbufferProjection;
uniform mat4 gbufferPreviousProjection;
uniform vec3 cameraPosition;
uniform vec3 previousCameraPosition;

#ifdef IS_ARKE
uniform vec3 entityVelocity;
#endif

in vec2 vTexCoord;
in vec2 vLmCoord;
in vec4 vColor;
in vec3 vWorldNormal;
in vec3 vFeetPos;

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

    vec3 baseSrgb = mix(texSample.rgb * vColor.rgb, entityColor.rgb, entityColor.a);
    vec3 linearAlbedo = clampLinearAlbedo(srgbToLinear(baseSrgb));

    vec4 labSpec   = texture(specular, vTexCoord);
    bool hasLabPbr = (USE_LABPBR_TEXTURES != 0) && (dot(labSpec.rgb, vec3(1.0)) > 0.001);
    SurfaceMaterial mat = evaluateSurfaceMaterial(linearAlbedo, labSpec, 0, hasLabPbr);

    vec3 prevOffsetFeet = cameraPosition - previousCameraPosition;
#ifdef IS_ARKE
    prevOffsetFeet -= entityVelocity;
#endif
    vec3 prevFeetPos = vFeetPos + prevOffsetFeet;

    vec4 currView = gbufferModelView * vec4(vFeetPos, 1.0);
    vec4 prevView = gbufferPreviousModelView * vec4(prevFeetPos, 1.0);
#ifdef IS_ARKE
    vec4 currClip = unjitterClipPos(gbufferProjection * currView, arkeJitterNdc);
#else
    vec4 currClip = gbufferProjection * currView;
#endif
    vec4 prevClip = gbufferPreviousProjection * prevView;

    vec3 worldNormal = normalize(vWorldNormal);
#if ENTITY_GENERATED_NORMALS != 0
    worldNormal = computeTexelLockedGeneratedNormal(gtexture, vTexCoord, worldNormal, vFeetPos, hasLabPbr ? 0.0 : 0.65);
#endif

    uint emissiveTier = mat.extraEmissiveTier;
    if (emissiveTier == 0u && vLmCoord.x > 0.97 && max(linearAlbedo.r, max(linearAlbedo.g, linearAlbedo.b)) > 0.15) {
        emissiveTier = 6u;
    }

    outColortex1 = vec4(linearAlbedo, packMaterialFlags(emissiveTier, 0u));
    outColortex2 = vec4(mat.specularF0, mat.linearRoughness);
    // alpha=0.75 signals dynamic moving entity (0.60..0.88 -> per-entity motion vector patching + no block-grid snap;
    // distinct from static block entities at alpha=1.0 in gbuffers_block.fsh)
    outColortex3 = vec4(worldNormal, 0.75);
    outColortex4 = computeMotionVectorFromClips(currClip, prevClip);
}
