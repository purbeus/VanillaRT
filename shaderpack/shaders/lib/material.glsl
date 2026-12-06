#ifndef VANILLART_MATERIAL_GLSL
#define VANILLART_MATERIAL_GLSL

#include "common.glsl"

struct SurfaceMaterial {
    vec3 specularF0;
    float linearRoughness;
    uint extraEmissiveTier;
};

// Decodes LabPBR 1.3 specular/normal textures when present, or applies clean
// vanilla-PBR material defaults tailored for DLSS-RR and DXR RayQuery.
SurfaceMaterial evaluateSurfaceMaterial(
    vec3 linearAlbedo,
    vec4 labPbrSpecular,
    int  blockId,
    bool hasLabPbr
) {
    SurfaceMaterial mat;
    mat.specularF0        = vec3(0.04);
    mat.linearRoughness   = 0.78;
    mat.extraEmissiveTier = 0u;

    if (blockId == BLOCK_ID_WATER) {
        mat.specularF0      = vec3(0.03);
        mat.linearRoughness = 0.05;
        return mat;
    }
    if (blockId == BLOCK_ID_GLASS_ICE) {
        mat.specularF0      = vec3(0.035);
        mat.linearRoughness = 0.06;
        return mat;
    }

    if (hasLabPbr) {
        // LabPBR 1.3: R = perceptual smoothness, G = F0 / metalness, A = emission
        // Store linear perceptual roughness r in [0.02, 1.0]; brdf.hlsli and DLSS-RR square to r^2.
        float smoothness    = clamp(labPbrSpecular.r, 0.0, 1.0);
        float perceptualR   = 1.0 - smoothness;
        mat.linearRoughness = clamp(perceptualR, 0.02, 1.0);

        float metalOrF0 = labPbrSpecular.g;
        if (metalOrF0 >= (229.5 / 255.0)) {
            mat.specularF0 = clamp(linearAlbedo, vec3(0.04), vec3(0.98));
        } else {
            mat.specularF0 = vec3(clamp(metalOrF0, 0.02, 0.25));
        }

        if (labPbrSpecular.a < (254.5 / 255.0) && labPbrSpecular.a > (1.0 / 255.0)) {
            mat.extraEmissiveTier = uint(clamp(round(labPbrSpecular.a * 15.0), 1.0, 15.0));
        }
        return mat;
    }

    // IntegratedPBR+ procedural roughness & F0 modulation for vanilla textures
    float albLum = dot(linearAlbedo, vec3(0.2126, 0.7152, 0.0722));
    float albSat = max(linearAlbedo.r, max(linearAlbedo.g, linearAlbedo.b)) - min(linearAlbedo.r, min(linearAlbedo.g, linearAlbedo.b));
    if (blockId == BLOCK_ID_FOLIAGE_CUTOUT) {
        mat.specularF0      = vec3(0.035);
        mat.linearRoughness = clamp(0.62 - albLum * 0.14, 0.44, 0.72);
    } else if (blockId == BLOCK_ID_METALLIC) {
        mat.specularF0      = mix(vec3(0.06), linearAlbedo, 0.88);
        mat.linearRoughness = clamp(0.26 - albLum * 0.14, 0.10, 0.34);
    } else if (emissiveTierFromBlockId(blockId) > 0u) {
        mat.specularF0      = vec3(0.055);
        mat.linearRoughness = clamp(0.36 - albLum * 0.12, 0.18, 0.46);
    } else {
        float isNeutralStone = 1.0 - smoothstep(0.03, 0.14, albSat);
        float baseR = mix(0.66, 0.50, isNeutralStone);
        mat.linearRoughness = clamp(baseR - (albLum - 0.30) * 0.32, 0.28, 0.80);
        mat.specularF0      = vec3(mix(0.04, 0.065, isNeutralStone * smoothstep(0.18, 0.65, albLum)));
    }

    return mat;
}

#endif // VANILLART_MATERIAL_GLSL
