#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"

/*
const int colortex0Format = RGBA16F;
const int colortex1Format = RGBA8;
const int colortex2Format = RGBA8;
const int colortex3Format = RGBA16F;
const int colortex4Format = RG16F;
const int colortex5Format = RGBA16F;
const int colortex6Format = RGBA8;
const int colortex7Format = RGBA8;
*/

// Phase 1 Decoupling: Stage D post-processing (16x16 texel snap, 1/8-texel normal relief,
// underwater FX, dual-radius Karis bloom, AgX tonemapping, dither, debug views & badge)
// runs natively inside VanillaRT's HLSL CSFinalPost (final_post.hlsl), controlled live
// via the in-game F8 ImGui overlay (vanillart_settings.json). final.fsh is now a 1-tap passthrough.
uniform sampler2D colortex5;

in vec2 vTexCoord;

layout(location = 0) out vec4 outColor;

void main() {
    outColor = vec4(texture(colortex5, vTexCoord).rgb, 1.0);
}
