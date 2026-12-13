#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"
#include "lib/motion.glsl"

uniform sampler2D gtexture;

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
    vec2 mvec = computeStaticWorldMotion(
        vFeetPos,
        gbufferProjection,
        gbufferPreviousProjection,
        gbufferModelView,
        gbufferPreviousModelView,
        cameraPosition,
        previousCameraPosition
    );

    outColortex1 = vec4(linearAlbedo, packMaterialFlags(14u, 0u));
    outColortex2 = vec4(0.04, 0.04, 0.04, 0.85);
    outColortex3 = vec4(normalize(vWorldNormal), 0.0);
    outColortex4 = mvec;
}
