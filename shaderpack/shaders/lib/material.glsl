#ifndef VANILLART_MATERIAL_GLSL
#define VANILLART_MATERIAL_GLSL

#include "common.glsl"

struct SurfaceMaterial {
    vec3  specularF0;
    float linearRoughness;
    uint  extraEmissiveTier;
    float albedoBoost;
};

bool isOreGlowActive(int perOreToggle) {
#if GLOWING_ORE_MASTER == 0
    return false;
#elif GLOWING_ORE_MASTER == 2
    return true;
#else
    return perOreToggle != 0;
#endif
}

float generatedNormalDif(float lCenter, vec3 neighborRgb) {
    float dif = lCenter - length(neighborRgb);
    const float kThreshold = 0.052;
    const float kClamp     = 0.20;
    if (dif > 0.0) {
        dif = max(dif - kThreshold, 0.0);
    } else {
        dif = min(dif + kThreshold, 0.0);
    }
    return clamp(dif, -kClamp, kClamp);
}

// Revox-Matched 1/8-Texel (128x128/block) Generated Normals:
// Leaves the central ~70% of every 16x16 Minecraft texel completely flat (harmonizing cleanly with 16x16 texel snap)
// while carving crisp 1/8-texel 3D bevels along every pixel edge where neighboring pixels differ in brightness.
// Tilt is capped <= 35.8 deg (gLen <= 0.72 -> cos >= 0.811 > 0.78) so DominantFaceIndex(N) recovers exact geoN 100%.
vec3 computeGeneratedNormalTerrain(
    sampler2D texSampler,
    vec2      uv,
    vec3      geoN,
    vec3      vTan,
    vec3      vBit,
    vec2      midCoord,
    vec2      absMidCoord,
    vec3      feetPos,
    float     strengthScale
) {
    vec3 dp1  = dFdx(feetPos);
    vec3 dp2  = dFdy(feetPos);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);

#if GENERATED_NORMALS == 0
    return geoN;
#else
    if (strengthScale <= 0.001) {
        return geoN;
    }

    float dist     = length(feetPos);
    float distFade = 1.0 - smoothstep(14.0, 38.0, dist);
    if (distFade <= 0.01) {
        return geoN;
    }

    // Prefer exact fragment UV Jacobian (guaranteed world-space +u / +v sign regardless of at_tangent handedness)
    vec3 T = vec3(0.0);
    vec3 B = vec3(0.0);
    float det = duv1.x * duv2.y - duv1.y * duv2.x;
    if (abs(det) > 1e-12) {
        float invDet = 1.0 / det;
        T = (dp1 * duv2.y - dp2 * duv1.y) * invDet;
        B = (dp2 * duv1.x - dp1 * duv2.x) * invDet;
    } else {
        T = vTan;
        B = vBit;
    }
    T = T - geoN * dot(T, geoN);
    B = B - geoN * dot(B, geoN);
    float tLenSq = dot(T, T);
    float bLenSq = dot(B, B);
    if (tLenSq < 1e-6 || bLenSq < 1e-6) {
        return geoN;
    }
    T *= inversesqrt(tLenSq);
    B *= inversesqrt(bLenSq);

    vec2 texSize = vec2(textureSize(texSampler, 0));
    vec2 invTex  = 1.0 / max(texSize, vec2(1.0));
    vec2 tileMin;
    vec2 tileMax;
    vec2 texelStep;
    // Strict upper bound (< 0.065) guards against unpopulated mc_midTexCoord == (0,0) sampling across the whole atlas
    if (absMidCoord.x > 1e-5 && absMidCoord.x < 0.065 && absMidCoord.y > 1e-5 && absMidCoord.y < 0.065) {
        tileMin   = midCoord - absMidCoord + invTex * 0.01;
        tileMax   = midCoord + absMidCoord - invTex * 0.01;
        texelStep = (absMidCoord * 2.0) * (1.0 / 16.0);
    } else {
        vec2 uvPx       = uv * texSize;
        vec2 tileOrigin = floor(uvPx / 16.0) * 16.0;
        tileMin   = (tileOrigin + 0.01) * invTex;
        tileMax   = (tileOrigin + 15.99) * invTex;
        texelStep = invTex;
    }

    // Revox packSizeGN = 128 (~1/7..1/8 of a 16x16 Minecraft texel) crisp micro-bevel along pixel borders only.
    // Use invTex directly (like Revox's (16/128)/atlasSize) so slabs/stairs keep exact 1:1 bevel width!
    vec2  cUv    = clamp(uv, tileMin, tileMax);
    vec2  bevOff = invTex * 0.145;
    float l0     = length(textureLod(texSampler, cUv, 0.0).rgb);
    float gx     = 0.0;
    float gy     = 0.0;
    float dLumX  = 0.0; // raw (un-thresholded) signed luminance differences for the noise-floor deadzone
    float dLumY  = 0.0;
    if (cUv.x + bevOff.x < tileMax.x) { vec3 n = textureLod(texSampler, cUv + vec2(bevOff.x, 0.0), 0.0).rgb; gx += generatedNormalDif(l0, n); dLumX = max(dLumX, abs(l0 - length(n))); }
    if (cUv.x - bevOff.x > tileMin.x) { vec3 n = textureLod(texSampler, cUv - vec2(bevOff.x, 0.0), 0.0).rgb; gx -= generatedNormalDif(l0, n); dLumX = max(dLumX, abs(l0 - length(n))); }
    if (cUv.y + bevOff.y < tileMax.y) { vec3 n = textureLod(texSampler, cUv + vec2(0.0, bevOff.y), 0.0).rgb; gy += generatedNormalDif(l0, n); dLumY = max(dLumY, abs(l0 - length(n))); }
    if (cUv.y - bevOff.y > tileMin.y) { vec3 n = textureLod(texSampler, cUv - vec2(0.0, bevOff.y), 0.0).rgb; gy -= generatedNormalDif(l0, n); dLumY = max(dLumY, abs(l0 - length(n))); }
    // Luminance-gradient noise-floor deadzone: low-contrast matte concrete/wool/snow stays perfectly flat (0 stipple),
    // real high-contrast seams (bricks, planks, cobble) keep crisp bevels.
    float gradMag    = length(vec2(dLumX, dLumY));
    float reliefMask = smoothstep(0.038, 0.110, gradMag);

    // Smooth mip/footprint fade so distant bricks never shimmer once 1 screen pixel spans > 0.5 Minecraft texel
    vec2  pxFoot  = max(abs(duv1), abs(duv2)) / max(invTex, vec2(1e-6));
    float mipFade = 1.0 - smoothstep(0.32, 0.95, max(pxFoot.x, pxFoot.y));

    float mult = (float(GENERATED_NORMAL_MULT) * 0.0175) * strengthScale * distFade * mipFade * reliefMask;
    vec2  g    = vec2(gx, gy) * mult;
    float gLen = length(g);
    if (gLen <= 1e-4) {
        return geoN;
    }
    if (gLen > 0.55) {
        g *= (0.55 / gLen);
    }
    return normalize(geoN + T * g.x + B * g.y);
#endif
}

// Entity fallback (no mc_midTexCoord / at_tangent)
vec3 computeTexelLockedGeneratedNormal(
    sampler2D texSampler,
    vec2      uv,
    vec3      geoN,
    vec3      feetPos,
    float     strengthScale
) {
    return computeGeneratedNormalTerrain(
        texSampler, uv, geoN, vec3(0.0), vec3(0.0), vec2(0.0), vec2(0.0), feetPos, strengthScale
    );
}

// Decodes LabPBR 1.3 specular textures when present, or applies Revox-inspired IntegratedPBR+
// (Safe Alt #3: crisp DXR reflections on metals, gems, polished/glazed blocks, ice/water/glass;
// matte terrain stays roughness >= 0.54 to preserve 32-level Bayer crush and GPU reflection perf).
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
    mat.albedoBoost       = 1.0;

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

    vec3  s       = linearToSrgb(linearAlbedo);
    float sPeak   = max(s.r, max(s.g, s.b));
    float albLum  = dot(linearAlbedo, vec3(0.2126, 0.7152, 0.0722));
    bool  allowRefl = (IPBR_MATERIAL_REFLECTIONS != 0);
    float oreMult = clamp(float(GLOWING_ORE_MULT) * 0.01, 0.45, 1.65);

    if (blockId == BLOCK_ID_FOLIAGE_CUTOUT) {
        mat.specularF0      = vec3(0.035);
        mat.linearRoughness = clamp(0.66 - albLum * 0.12, 0.54, 0.76);
        return mat;
    }

    // 10029: Redstone-accented rails ONLY (manually isolated from copper/iron/gold metals!)
    if (blockId == BLOCK_ID_REDSTONE_RAIL) {
        if (s.r > 0.58 && s.g < 0.20 && s.b < 0.16 && s.r > s.g * 3.0) {
            mat.specularF0        = vec3(0.06);
            mat.linearRoughness   = 0.34;
            mat.extraEmissiveTier = 7u;
            return mat;
        }
        mat.specularF0      = allowRefl ? clamp(linearAlbedo * 0.92, vec3(0.22), vec3(0.90)) : vec3(0.05);
        mat.linearRoughness = allowRefl ? clamp(0.28 - albLum * 0.12, 0.14, 0.38) : 0.64;
        return mat;
    }

    // 10030: Pure non-emissive metals (iron, gold, netherite, copper, anvil, chains, iron bars, lightning rods)
    // Zero color-heuristic emissive detection here so fresh orange copper can NEVER accidentally glow!
    if (blockId == BLOCK_ID_METALLIC) {
        // Continuous physical copper oxidation patina factor (0 = bare metallic copper, 1 = full matte verdigris carbonate)
        float patina = smoothstep(0.02, 0.14, s.g - s.r) * smoothstep(0.01, 0.08, s.g - s.b * 0.90);
        // Dark carved rivets/grooves on cut copper & iron blocks stay slightly rougher than smooth metal plates
        float seamRough = (1.0 - smoothstep(0.04, 0.20, albLum)) * 0.14;
        if (allowRefl) {
            // Physically bounded metallic F0 (<= 0.92, no >1.0 multiplier) paired with energy-conserving kD in composite.hlsl
            vec3  metalF0    = clamp(mix(vec3(0.22), linearAlbedo * 0.95, 0.88), vec3(0.22), vec3(0.92));
            vec3  patinaF0   = vec3(0.05);
            mat.specularF0   = mix(metalF0, patinaF0, patina);
            float metalRough = clamp(0.28 - albLum * 0.12 + seamRough, 0.14, 0.38);
            float patRough   = clamp(0.62 - albLum * 0.10, 0.48, 0.68);
            mat.linearRoughness = mix(metalRough, patRough, patina);
        } else {
            mat.specularF0      = vec3(0.05);
            mat.linearRoughness = clamp(0.64 - albLum * 0.10, 0.54, 0.72);
        }
        return mat;
    }

    // 10031: Gem, crystal, quartz & prismarine blocks
    if (blockId == BLOCK_ID_GEM_CRYSTAL) {
        if (allowRefl) {
            // Diamond (IOR 2.42 -> F0 ~ 0.17), Amethyst/Quartz/Prismarine (IOR 1.54-1.7 -> F0 ~ 0.06-0.11)
            bool isDiamond = (s.b > 0.62 && s.g > 0.62 && (s.b - s.r) > 0.12);
            mat.specularF0      = isDiamond ? vec3(0.16, 0.18, 0.19)
                                            : mix(vec3(0.065), clamp(linearAlbedo * 0.55, vec3(0.065), vec3(0.14)), 0.45);
            mat.linearRoughness = isDiamond ? clamp(0.14 - albLum * 0.06, 0.08, 0.18)
                                            : clamp(0.24 - albLum * 0.10, 0.12, 0.28);
        } else {
            mat.specularF0      = vec3(0.045);
            mat.linearRoughness = clamp(0.62 - albLum * 0.08, 0.54, 0.70);
        }
        // Amethyst block / budding amethyst optional full-block glow
        if (GLOWING_AMETHYST >= 2 && s.b > s.g * 1.15 && s.r > s.g * 1.08 && sPeak > 0.60) {
            mat.extraEmissiveTier = 2u;
        }
        return mat;
    }

    // 10032: Polished stone, deepslate bricks/tiles, blackstone, obsidian & glazed terracotta
    if (blockId == BLOCK_ID_POLISHED_GLAZED) {
        if (allowRefl) {
            // Physically grounded dielectric F0 (0.075..0.12) with matte mortar joints & glossy tile centers
            float tileSmooth = smoothstep(0.018, 0.10, albLum);
            mat.specularF0      = vec3(mix(0.065, 0.115, smoothstep(0.02, 0.45, albLum)));
            mat.linearRoughness = mix(0.36, clamp(0.22 - albLum * 0.08, 0.13, 0.24), tileSmooth);
        } else {
            mat.specularF0      = vec3(0.04);
            mat.linearRoughness = clamp(0.64 - albLum * 0.08, 0.54, 0.72);
        }
        return mat;
    }

    // 10033..10037: IntegratedPBR+ Toggleable Glowing Stuff
    if (blockId == BLOCK_ID_REDSTONE_BLOCK) {
        mat.specularF0      = allowRefl ? vec3(0.09, 0.05, 0.05) : vec3(0.04);
        mat.linearRoughness = allowRefl ? clamp(0.26 - albLum * 0.10, 0.15, 0.32) : 0.60;
        if (EMISSIVE_REDSTONE_BLOCK != 0 && s.r > 0.42) {
            mat.extraEmissiveTier = 7u;
        }
        return mat;
    }
    if (blockId == BLOCK_ID_LAPIS_BLOCK) {
        mat.specularF0      = allowRefl ? vec3(0.05, 0.06, 0.10) : vec3(0.04);
        mat.linearRoughness = allowRefl ? clamp(0.28 - albLum * 0.10, 0.16, 0.34) : 0.60;
        if (EMISSIVE_LAPIS_BLOCK != 0 && s.b > 0.45) {
            mat.extraEmissiveTier = 5u;
        }
        return mat;
    }
    if (blockId == BLOCK_ID_EMERALD_BLOCK) {
        mat.specularF0      = allowRefl ? vec3(0.06, 0.14, 0.08) : vec3(0.04);
        mat.linearRoughness = allowRefl ? clamp(0.22 - albLum * 0.10, 0.12, 0.28) : 0.58;
        if (EMISSIVE_EMERALD_BLOCK != 0 && s.g > 0.42) {
            mat.extraEmissiveTier = 3u;
        }
        return mat;
    }
    if (blockId == BLOCK_ID_AMETHYST_CLUSTER) {
        mat.specularF0      = allowRefl ? vec3(0.11, 0.08, 0.16) : vec3(0.04);
        mat.linearRoughness = allowRefl ? 0.16 : 0.58;
        if (GLOWING_AMETHYST >= 1 && sPeak > 0.32) {
            // Vivid crystal-tip emission directly from amethyst bud/cluster texture
            if (sPeak > 0.62) {
                mat.extraEmissiveTier = 5u;
                mat.albedoBoost       = 1.45;
            } else {
                mat.extraEmissiveTier = 2u;
                mat.albedoBoost       = 1.25;
            }
        }
        return mat;
    }
    if (blockId == BLOCK_ID_GLOW_LICHEN) {
        mat.specularF0      = vec3(0.04);
        mat.linearRoughness = 0.68;
        if (GLOWING_LICHEN != 0 && sPeak > 0.52 && s.g >= s.r * 0.90) {
            mat.extraEmissiveTier = 3u;
        }
        return mat;
    }

    // 10040..10050: IntegratedPBR+ Glowing Ores (host rock stays matte >= 0.58; isolated flecks shine & glow)
    if (blockId >= BLOCK_ID_ORE_IRON && blockId <= BLOCK_ID_ORE_ANCIENTDEBRIS) {
        // Default host stone/deepslate/netherrack stays strictly matte
        mat.specularF0      = vec3(0.04);
        mat.linearRoughness = clamp(0.74 - albLum * 0.16, 0.58, 0.84);

        bool isFleck    = false;
        bool isMetallic = false;
        bool glowOn     = false;
        uint oreTier    = 0u;

        if (blockId == BLOCK_ID_ORE_IRON) {
            isFleck    = ((s.r - s.b) > 0.085 && s.r > 0.44);
            isMetallic = true;
            glowOn     = isOreGlowActive(GLOWING_ORE_IRON);
            oreTier    = (GLOWING_ORE_MULT >= 150) ? 4u : 1u;
        } else if (blockId == BLOCK_ID_ORE_GOLD || blockId == BLOCK_ID_ORE_NETHERGOLD || blockId == BLOCK_ID_ORE_GILDEDBLACKSTONE) {
            isFleck    = (s.r > 0.52 && s.g > 0.36 && (s.r - s.b) > 0.22 && (s.g - s.b) > 0.12);
            isMetallic = true;
            glowOn     = (blockId == BLOCK_ID_ORE_GOLD) ? isOreGlowActive(GLOWING_ORE_GOLD)
                       : (blockId == BLOCK_ID_ORE_NETHERGOLD ? isOreGlowActive(GLOWING_ORE_NETHERGOLD)
                                                             : isOreGlowActive(GLOWING_ORE_GILDEDBLACKSTONE));
            oreTier    = (GLOWING_ORE_MULT >= 150) ? 6u : 4u;
        } else if (blockId == BLOCK_ID_ORE_COPPER) {
            bool isOrange = (s.r > 0.48 && (s.r - s.b) > 0.16);
            bool isTeal   = ((s.g - s.r) > 0.085 && s.g > 0.40);
            isFleck    = isOrange || isTeal;
            isMetallic = isOrange;
            glowOn     = isOreGlowActive(GLOWING_ORE_COPPER);
            oreTier    = isOrange ? 4u : 3u;
        } else if (blockId == BLOCK_ID_ORE_REDSTONE) {
            isFleck = (s.r > 0.40 && s.r > s.g * 1.42 && s.r > s.b * 1.42);
            glowOn  = isOreGlowActive(GLOWING_ORE_REDSTONE);
            oreTier = (GLOWING_ORE_MULT <= 75) ? 1u : 7u;
        } else if (blockId == BLOCK_ID_ORE_LAPIS) {
            isFleck = (s.b > 0.36 && s.b > s.r * 1.32 && s.b > s.g * 1.12);
            glowOn  = isOreGlowActive(GLOWING_ORE_LAPIS);
            oreTier = 5u;
        } else if (blockId == BLOCK_ID_ORE_EMERALD) {
            isFleck = (s.g > 0.40 && s.g > s.r * 1.32 && s.g > s.b * 1.22);
            glowOn  = isOreGlowActive(GLOWING_ORE_EMERALD);
            oreTier = 3u;
        } else if (blockId == BLOCK_ID_ORE_DIAMOND) {
            isFleck = (s.g > 0.50 && s.b > 0.50 && (s.b - s.r) > 0.11);
            glowOn  = isOreGlowActive(GLOWING_ORE_DIAMOND);
            oreTier = (GLOWING_ORE_MULT <= 75) ? 3u : 9u;
        } else if (blockId == BLOCK_ID_ORE_NETHERQUARTZ) {
            isFleck = (s.r > 0.60 && s.g > 0.54 && s.b > 0.46);
            glowOn  = isOreGlowActive(GLOWING_ORE_NETHERQUARTZ);
            oreTier = (GLOWING_ORE_MULT >= 150) ? 4u : 1u;
        } else if (blockId == BLOCK_ID_ORE_ANCIENTDEBRIS) {
            isFleck    = (s.r > 0.42 && s.g > 0.28 && (s.r - s.b) > 0.11);
            isMetallic = true;
            glowOn     = isOreGlowActive(GLOWING_ORE_ANCIENTDEBRIS);
            oreTier    = (GLOWING_ORE_MULT >= 150) ? 6u : 4u;
        }

        if (isFleck) {
            if (allowRefl) {
                mat.specularF0      = isMetallic ? mix(vec3(0.08), clamp(linearAlbedo * 1.15, vec3(0.08), vec3(0.95)), 0.84)
                                                 : mix(vec3(0.07), clamp(linearAlbedo * 0.90, vec3(0.07), vec3(0.32)), 0.50);
                mat.linearRoughness = isMetallic ? 0.18 : 0.16;
            }
            if (glowOn) {
                mat.extraEmissiveTier = oreTier;
                mat.albedoBoost       = oreMult;
            }
        }
        return mat;
    }

    // Standard emissive blocks: keep wood/wax/stone composite emitters (candles, redstone torches, soul/standard torches, campfires)
    // strictly matte dielectric so torch wooden sticks NEVER reflect like metal; crystalline/glass lamps stay subtly glossy.
    uint baseEmTier = emissiveTierFromBlockId(blockId);
    if (baseEmTier > 0u) {
        if (baseEmTier == 4u || baseEmTier == 7u || baseEmTier == 9u || baseEmTier == 10u) {
            mat.specularF0      = vec3(0.04);
            mat.linearRoughness = 0.74;
        } else {
            mat.specularF0      = vec3(0.055);
            mat.linearRoughness = allowRefl ? clamp(0.38 - albLum * 0.12, 0.22, 0.46) : 0.60;
        }
        return mat;
    }

    // 10038: Wood planks, logs, barrels, bookshelves (natural satin-matte organic dielectric)
    if (blockId == BLOCK_ID_WOOD_MATTE) {
        mat.specularF0      = vec3(0.04);
        mat.linearRoughness = clamp(0.70 - (albLum - 0.22) * 0.20, 0.58, 0.78);
        return mat;
    }

    // 10039: Ultra-rough matte dielectrics (wool, carpet, concrete, terracotta, sand, dirt, grass, snow, hay)
    if (blockId == BLOCK_ID_ROUGH_MATTE) {
        mat.specularF0      = vec3(0.032);
        mat.linearRoughness = clamp(0.90 - albLum * 0.10, 0.80, 0.95);
        return mat;
    }

    // Safe Alternative #3: Default matte masonry (stone, cobble, stone bricks, tuff, granite, diorite, andesite)
    // Strictly roughness >= 0.56 so 32-level Bayer crush and post-DLSS 16x16 texel snap stay 100% crisp
    // and GPU reflection rays stay reserved for true reflective materials.
    mat.specularF0      = vec3(0.04);
    mat.linearRoughness = clamp(0.72 - (albLum - 0.26) * 0.22, 0.56, 0.84);
    return mat;
}

#endif // VANILLART_MATERIAL_GLSL
