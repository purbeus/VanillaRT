#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"
#include "lib/motion.glsl"

uniform mat4 gbufferModelView;
uniform mat4 gbufferPreviousModelView;
uniform mat4 gbufferProjection;
uniform mat4 gbufferPreviousProjection;

in vec4 vColor;
in vec3 vFeetDir;

/* RENDERTARGETS: 1,2,3,4 */
layout(location = 0) out vec4 outColortex1;
layout(location = 1) out vec4 outColortex2;
layout(location = 2) out vec4 outColortex3;
layout(location = 3) out vec2 outColortex4;

void main() {
    // Procedural cubemap-grid skybox in DXR CS owns 100% of sky, sunset, sun/moon, and stars;
    // keep colortex1.rgb zeroed so vanilla Bedrock's flat sunset band & giant star quads never leak.
    vec4 currView = gbufferModelView * vec4(vFeetDir, 1.0);
    vec4 prevView = gbufferPreviousModelView * vec4(vFeetDir, 1.0);
#ifdef IS_ARKE
    vec4 currClip = unjitterClipPos(gbufferProjection * currView, arkeJitterNdc);
#else
    vec4 currClip = gbufferProjection * currView;
#endif
    vec4 prevClip = gbufferPreviousProjection * prevView;

    outColortex1 = vec4(0.0, 0.0, 0.0, packMaterialFlags(0u, MAT_FLAG_SKY_UNLIT));
    outColortex2 = vec4(0.04, 0.04, 0.04, 1.0);
    outColortex3 = vec4(0.0, 1.0, 0.0, 0.0);
    outColortex4 = computeMotionVectorFromClips(currClip, prevClip);
}
