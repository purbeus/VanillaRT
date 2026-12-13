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

    vec3 s = texSample.rgb * vColor.rgb;
    vec3 linearAlbedo = clampLinearAlbedo(srgbToLinear(s));

    // Preserve only genuine full-bright glowing particles (blocklight >= 0.96 & bright core); leaves/dust stay non-emissive
    uint partEmit = 0u;
    float maxLin = max(linearAlbedo.r, max(linearAlbedo.g, linearAlbedo.b));
    if (vLmCoord.x >= 0.96 && maxLin > 0.45) {
        if (s.b > 0.45 && s.r > 0.30 && s.b > s.g * 1.45 && s.r > s.g * 1.25) {
            partEmit = 5u; // Purple portal / ender chest particle
        } else if (s.r > 0.72 && s.g > 0.32 && s.b < 0.35 && s.r > s.b * 2.0) {
            partEmit = 10u; // Flame / torch / lava ember
        } else if (s.g > 0.65 && s.b > 0.65 && s.r < 0.40) {
            partEmit = 9u; // Soul flame / glow squid particle
        } else if (s.r > 0.65 && s.g < 0.22 && s.b < 0.22) {
            partEmit = 7u; // Redstone spark
        }
    }

    // Particles are moving view-aligned quads: computeStaticWorldMotion would write false static-world
    // motion (red/green streaks in Debug View 3) and poison DLSS-RR history. Write explicit zero motion.
    vec2 mvec = vec2(0.0);

    outColortex1 = vec4(linearAlbedo, packMaterialFlags(partEmit, 0u));
    outColortex2 = vec4(0.04, 0.04, 0.04, 0.85);
    outColortex3 = vec4(normalize(vWorldNormal), 0.0);
    outColortex4 = mvec;
}
