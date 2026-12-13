#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"

uniform sampler2D gtexture;

in vec2 vTexCoord;
in vec4 vColor;

/* RENDERTARGETS: 6 */
layout(location = 0) out vec4 outColortex6;

void main() {
    vec4 texColor = texture(gtexture, vTexCoord);
    if (texColor.a < 0.08) {
        discard;
    }

    vec3 linearAlbedo = clampLinearAlbedo(srgbToLinear(texColor.rgb * vColor.rgb));
    vec3 rainRgb      = mix(linearAlbedo, vec3(0.58, 0.72, 0.88), 0.65);
    float rainAlpha   = clamp(texColor.a * 0.30, 0.0, 0.36);

    outColortex6 = vec4(rainRgb, rainAlpha);
}
