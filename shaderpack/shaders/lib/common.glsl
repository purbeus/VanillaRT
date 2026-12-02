#ifndef VANILLART_COMMON_GLSL
#define VANILLART_COMMON_GLSL

// ============================================================================
// CONTRACT.md §2.3 Material & Emissive Bitfield (colortex1.a, 8-bit UNORM)
// ============================================================================
const uint MAT_EMISSIVE_TIER_MASK      = 0x0Fu;
const uint MAT_FLAG_FOLIAGE_CUTOUT     = 0x10u;
const uint MAT_FLAG_WATER_TRANSMISSIVE = 0x20u;
const uint MAT_FLAG_FIRST_PERSON_HAND  = 0x40u;
const uint MAT_FLAG_SKY_UNLIT          = 0x80u;

// Block IDs mapped in block.properties
const int BLOCK_ID_FOLIAGE_CUTOUT  = 10001;
const int BLOCK_ID_WATER           = 10002;
const int BLOCK_ID_GLASS_ICE       = 10003;
const int BLOCK_ID_EMISSIVE_TIER6  = 10016;
const int BLOCK_ID_EMISSIVE_TIER9  = 10019;
const int BLOCK_ID_EMISSIVE_TIER11 = 10021;
const int BLOCK_ID_EMISSIVE_TIER13 = 10023;
const int BLOCK_ID_EMISSIVE_TIER15 = 10025;
const int BLOCK_ID_METALLIC        = 10030;

// Exact IEC 61966-2-1 sRGB EOTF (sRGB -> Linear Rec.709)
vec3 srgbToLinear(vec3 c) {
    vec3 safeC = max(c, vec3(0.0));
    vec3 low   = safeC / 12.92;
    vec3 high  = pow((safeC + 0.055) / 1.055, vec3(2.4));
    return mix(high, low, lessThanEqual(safeC, vec3(0.04045)));
}

// Exact IEC 61966-2-1 sRGB OETF (Linear Rec.709 -> sRGB)
vec3 linearToSrgb(vec3 c) {
    vec3 safeC = max(c, vec3(0.0));
    vec3 low   = safeC * 12.92;
    vec3 high  = 1.055 * pow(safeC, vec3(1.0 / 2.4)) - 0.055;
    return clamp(mix(high, low, lessThanEqual(safeC, vec3(0.0031308))), 0.0, 1.0);
}

// CONTRACT.md §2.2: Linear diffuse albedo clamped to [0.02, 0.99]
vec3 clampLinearAlbedo(vec3 linearAlbedo) {
    return clamp(linearAlbedo, vec3(0.02), vec3(0.99));
}

float packMaterialFlags(uint emissiveTier, uint matFlags) {
    uint packed = (emissiveTier & MAT_EMISSIVE_TIER_MASK) | (matFlags & ~MAT_EMISSIVE_TIER_MASK);
    return float(packed) / 255.0;
}

uint emissiveTierFromBlockId(int blockId) {
    if (blockId == BLOCK_ID_EMISSIVE_TIER6)  return 6u;
    if (blockId == BLOCK_ID_EMISSIVE_TIER9)  return 9u;
    if (blockId == BLOCK_ID_EMISSIVE_TIER11) return 11u;
    if (blockId == BLOCK_ID_EMISSIVE_TIER13) return 13u;
    if (blockId == BLOCK_ID_EMISSIVE_TIER15) return 15u;
    return 0u;
}

uint matFlagsFromBlockId(int blockId) {
    if (blockId == BLOCK_ID_FOLIAGE_CUTOUT) {
        return MAT_FLAG_FOLIAGE_CUTOUT;
    }
    if (blockId == BLOCK_ID_WATER || blockId == BLOCK_ID_GLASS_ICE) {
        return MAT_FLAG_WATER_TRANSMISSIVE;
    }
    return 0u;
}

#endif // VANILLART_COMMON_GLSL
