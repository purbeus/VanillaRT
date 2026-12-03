#ifndef VANILLART_COMMON_GLSL
#define VANILLART_COMMON_GLSL

// DLSS Ray Reconstruction Mode: 0=Ultra Performance, 1=Performance, 2=Balanced, 3=Quality, 4=DLAA
#define DLSS_MODE 2 // [0 1 2 3 4]
// Diagnostic view: 0=Final, 1=Raw colortex0, 2=Raw colortex5, 3=Motion Vectors, 4=Normals, 5=Albedo
#define DEBUG_VIEW 0 // [0 1 2 3 4 5]

// ============================================================================
// CONTRACT.md §2.3 Material & Emissive Bitfield (colortex1.a, 8-bit UNORM)
// ============================================================================
const uint MAT_EMISSIVE_TIER_MASK      = 0x0Fu;
const uint MAT_FLAG_FOLIAGE_CUTOUT     = 0x10u;
const uint MAT_FLAG_WATER_TRANSMISSIVE = 0x20u;
const uint MAT_FLAG_FIRST_PERSON_HAND  = 0x40u;
const uint MAT_FLAG_SKY_UNLIT          = 0x80u;

// Block IDs mapped in block.properties (10011..10025 -> emissive tiers 1..15)
const int BLOCK_ID_FOLIAGE_CUTOUT  = 10001;
const int BLOCK_ID_WATER           = 10002;
const int BLOCK_ID_GLASS_ICE       = 10003;
const int BLOCK_ID_EMISSIVE_MIN    = 10011;
const int BLOCK_ID_EMISSIVE_MAX    = 10025;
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
    if (blockId >= BLOCK_ID_EMISSIVE_MIN && blockId <= BLOCK_ID_EMISSIVE_MAX) {
        return uint(blockId - 10010);
    }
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
