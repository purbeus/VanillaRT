#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

#include "lib/common.glsl"
#include "lib/material.glsl"

uniform sampler2D gtexture;
uniform vec3 cameraPosition;
uniform float frameTimeCounter;

in vec2 vTexCoord;
in vec4 vColor;
in vec3 vWorldNormal;
in vec3 vFeetPos;
flat in int vBlockId;

/* RENDERTARGETS: 6,7 */
layout(location = 0) out vec4 outColortex6;
layout(location = 1) out vec4 outColortex7;

float waterTexelHash(vec2 cell) {
    return fract(sin(dot(cell, vec2(127.1, 311.7))) * 43758.5453);
}

vec3 perturbWaterNormal(vec3 worldPos, vec3 baseNormal, float time, float dist) {
    vec2 texelCell = floor(worldPos.xz * 16.0);
    vec2 snappedXZ = (texelCell + 0.5) * 0.0625;
    vec2 p         = mod(snappedXZ, 64.0);
    float distFade = 1.0 / (1.0 + dist * 0.045);
    float breakX = sin(p.y * 1.5708 - time * 0.65) * 0.90;
    float breakZ = sin(p.x * 1.5708 + time * 0.55) * 0.90;
    float rawDx  = cos(p.x * 3.14159 + breakX + time * 1.15) * 0.60 + cos(p.x * 6.28318 - p.y * 1.5708 - time * 1.55) * 0.40;
    float rawDz  = cos(p.y * 3.14159 + breakZ - time * 1.05) * 0.60 + cos(p.y * 6.28318 + p.x * 1.5708 + time * 1.45) * 0.40;
    float stepDx  = floor(rawDx * 2.0 + 0.5) * 0.5;
    float stepDz  = floor(rawDz * 2.0 + 0.5) * 0.5;
    float hPhase  = waterTexelHash(mod(texelCell, 256.0)) * 6.28318;
    float texelFx = sin(hPhase + time * 1.6) * 0.22;
    float texelFz = cos(hPhase - time * 1.4) * 0.22;
    vec3 ripple = vec3(-(stepDx + texelFx) * (0.0238 * distFade), 0.0, -(stepDz + texelFz) * (0.0238 * distFade));
    return normalize(baseNormal + ripple);
}

void main() {
    vec4 texSample = texture(gtexture, vTexCoord);

    // 1. Emissive translucent portals (Nether Portal: c7.a = 1.00)
    bool isPortalColor = (vBlockId != BLOCK_ID_GLASS_ICE && vBlockId != BLOCK_ID_WATER && vBlockId != BLOCK_ID_GEL_TRANSLUCENT) &&
                         (texSample.a > 0.20) &&
                         (texSample.b > 0.42 && texSample.r > 0.22) &&
                         (texSample.b > texSample.g * 1.55) &&
                         (texSample.r > texSample.g * 1.35);
    if (vBlockId == BLOCK_ID_NETHER_PORTAL || isPortalColor) {
        if (texSample.a < 0.05) {
            discard;
        }
        vec3 portalLin = clampLinearAlbedo(srgbToLinear(texSample.rgb));
        outColortex6 = vec4(portalLin, clamp(texSample.a, 0.35, 1.0));
        outColortex7 = vec4(normalize(vWorldNormal) * 0.5 + 0.5, 1.0); // 1.00 = Emissive translucent portal
        return;
    }

    // 2. True Water ONLY (BLOCK_ID_WATER = 10002 -> c7.a = 0.25)
    // Never default unknown translucent blocks (slime, honey, etc.) to water!
    if (vBlockId == BLOCK_ID_WATER) {
        if (texSample.a < 0.02) {
            discard;
        }
        vec3 waterAlbedo = clampLinearAlbedo(srgbToLinear(texSample.rgb * vColor.rgb));
        waterAlbedo = mix(waterAlbedo, vec3(0.02, 0.13, 0.21), 0.78);
        vec3 worldNormal = normalize(vWorldNormal);
        if (abs(worldNormal.y) > 0.5) {
            worldNormal = perturbWaterNormal(vFeetPos + cameraPosition, worldNormal, frameTimeCounter, length(vFeetPos));
        }
        outColortex6 = vec4(waterAlbedo, clamp(texSample.a, 0.15, 1.0));
        outColortex7 = vec4(worldNormal * 0.5 + 0.5, 0.25); // 0.25 = True water
        return;
    }

    // 3. Glass & Ice (BLOCK_ID_GLASS_ICE = 10003 -> c7.a = 0.75)
    if (vBlockId == BLOCK_ID_GLASS_ICE) {
        vec3 glassAlbedo = clampLinearAlbedo(srgbToLinear(texSample.rgb * vColor.rgb));
        outColortex6 = vec4(glassAlbedo, max(texSample.a, 0.06));
        outColortex7 = vec4(normalize(vWorldNormal) * 0.5 + 0.5, 0.75); // 0.75 = Reflective glass / ice
        return;
    }

    // 4. Translucent Gel & All Other Non-Water Translucent Blocks (slime, honey_block, custom translucents -> c7.a = 0.50)
    // Preserves the block's OWN exact texture, vertex color, normal, and opacity with zero water distortion!
    if (texSample.a < 0.04) {
        discard;
    }
    vec3 blockAlbedo = clampLinearAlbedo(srgbToLinear(texSample.rgb * vColor.rgb));
    outColortex6 = vec4(blockAlbedo, clamp(texSample.a, 0.08, 1.0));
    outColortex7 = vec4(normalize(vWorldNormal) * 0.5 + 0.5, 0.50); // 0.50 = Lit translucent gel / block
}
