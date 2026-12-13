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
uniform int  blockEntityId;

in vec2 vTexCoord;
in vec2 vLmCoord;
in vec4 vColor;
in vec3 vWorldNormal;
in vec3 vFeetPos;
flat in int vBlockId;

/* RENDERTARGETS: 1,2,3,4 */
layout(location = 0) out vec4 outColortex1;
layout(location = 1) out vec4 outColortex2;
layout(location = 2) out vec4 outColortex3;
layout(location = 3) out vec2 outColortex4;

// Strips Bedrock's smooth baked vertex shading from grayscale vColor (>= 0.50) while preserving
// dark sign ink (black/charcoal vColor < 0.50) and colored dye/biome tints verbatim!
vec3 stripBakedVertexAOBlock(vec3 vc) {
    float maxC   = max(vc.r, max(vc.g, vc.b));
    float minC   = min(vc.r, min(vc.g, vc.b));
    if (maxC < 0.50) {
        return vc;
    }
    if ((maxC - minC) < 0.025) {
        return vec3(1.0);
    }
    float targetPeak = max(maxC, 0.72);
    return clamp(vc * (targetPeak / max(maxC, 1e-4)), vec3(0.0), vec3(1.0));
}

void main() {
    vec4 texSample = texture(gtexture, vTexCoord);
    float vcMax    = max(vColor.r, max(vColor.g, vColor.b));
    // Crisp cutout for sign font glyphs (prevents dark box halos when hardware alpha blend is off)
    bool  isSignInk = (vcMax < 0.48) || (vLmCoord.x > 0.96 && texSample.r > 0.85 && texSample.g > 0.85 && texSample.b > 0.85);
    if (texSample.a < (isSignInk ? 0.25 : 0.10)) {
        discard;
    }

    vec3 vertexTint   = stripBakedVertexAOBlock(vColor.rgb);
    vec3 linearAlbedo = srgbToLinear(texSample.rgb * vertexTint);
    // Preserve deep crisp black for sign ink instead of lifting to 0.02 gray
    linearAlbedo = (vcMax < 0.15) ? clamp(linearAlbedo, vec3(0.004), vec3(0.99)) : clampLinearAlbedo(linearAlbedo);
    vec4 labSpec      = texture(specular, vTexCoord);
    bool hasLabPbr    = (USE_LABPBR_TEXTURES != 0) && (dot(labSpec.rgb, vec3(1.0)) > 0.001);

    int effId = (vBlockId > 0) ? vBlockId : blockEntityId;
    SurfaceMaterial mat = evaluateSurfaceMaterial(linearAlbedo, labSpec, effId, hasLabPbr);
    uint emissiveTier   = max(emissiveTierFromBlockId(effId), mat.extraEmissiveTier);
    if (vLmCoord.x > 0.96 && vcMax >= 0.15 && texSample.r > 0.85 && texSample.g > 0.85 && texSample.b > 0.85) {
        emissiveTier = max(emissiveTier, 3u); // Glowing ink sac sign text
    }

    // Isolate Ender Chest glowing emerald eye & cyan trim (works even if blockEntityId == 0)
    vec3 s = texSample.rgb;
    bool isEnderEye   = (s.g > 0.48 && s.g > s.r * 1.35 && s.b > 0.25 && s.b < s.g * 1.15);
    bool isEnderObsid = (s.b > s.r * 1.15 && max(s.r, max(s.g, s.b)) < 0.22);
    if (effId == 10013 || (effId == 0 && (isEnderEye || isEnderObsid))) {
        if (isEnderEye) {
            emissiveTier = 3u;
            mat.linearRoughness = 0.22;
            mat.specularF0 = vec3(0.08, 0.16, 0.12);
        } else {
            if (effId == 10013) emissiveTier = 0u;
            if (isEnderObsid && IPBR_MATERIAL_REFLECTIONS != 0) {
                mat.linearRoughness = 0.24;
                mat.specularF0 = vec3(0.08);
            }
        }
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

    outColortex1 = vec4(linearAlbedo, packMaterialFlags(emissiveTier, 0u));
    outColortex2 = vec4(mat.specularF0, mat.linearRoughness);
    // alpha=1.0 marks non-grid-aligned block entities (chests, signs, shulker boxes, beds) so integer-block
    // texel snap never displaces shading across inset 14/16 chest faces or lid seams.
    outColortex3 = vec4(normalize(vWorldNormal), 1.0);
    outColortex4 = mvec;
}
