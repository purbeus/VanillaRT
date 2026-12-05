#ifndef VANILLART_COMMON_GLSL
#define VANILLART_COMMON_GLSL

// --- Upscaling & Denoising ---
#define ENABLE_DLSS_RR 1 // [0 1]
#define DLSS_MODE 4 // [0 1 2 3 4]
#define DEBUG_VIEW 0 // [0 1 2 3 4 5]

// --- Direct & Indirect Lighting ---
#define SUN_BRIGHTNESS 100 // [50 75 100 125 150 200]
#define MOON_BRIGHTNESS 35 // [15 25 35 45 60 80 100]
#define GI_BOUNCE_STRENGTH 100 // [0 50 75 100 125 150 200]
#define TINTED_SHADOWS 1 // [0 1]
#define SHADOW_SOFTNESS 100 // [0 50 100 150 200]
#define BAYER_CRUSH 0 // [0 1]
#define BAYER_LEVELS 32 // [8 12 16 24 32 48 64]

// --- Blocklights ---
#define BLOCKLIGHT_BRIGHTNESS 100 // [50 75 100 125 150 200 250 300]
#define BLOCKLIGHT_R 100 // [50 75 90 100 110 125 150]
#define BLOCKLIGHT_G 100 // [50 75 90 100 110 125 150]
#define BLOCKLIGHT_B 100 // [50 75 90 100 110 125 150]
#define BL_TORCH_LANTERN 100 // [25 50 75 100 125 150 200]
#define BL_SEA_GLOWSTONE 100 // [25 50 75 100 125 150 200]
#define BL_SOUL 100 // [25 50 75 100 125 150 200]
#define BL_LAVA_MAGMA 100 // [25 50 75 100 125 150 200]
#define BL_REDSTONE 100 // [25 50 75 100 125 150 200]
#define BL_FIREFLY_SUBTLE 35 // [10 20 35 50 75 100 150]

// --- Sky, Sunset & Clouds ---
#define SKY_GRADIENT_STEPS 16 // [0 8 12 16 24 32]
#define SUNSET_WARMTH 115 // [50 75 100 115 135 160]
#define CLOUD_SSS_STRENGTH 100 // [0 50 75 100 125 150 200]

// --- Atmosphere & Fog ---
#define ENABLE_DISTANCE_FOG 1 // [0 1]
#define DIST_FOG_START 96 // [48 64 80 96 128 160 200]
#define DIST_FOG_DENSITY 85 // [25 50 75 85 100 125]
#define ENABLE_GROUND_FOG 1 // [0 1]
#define GROUND_FOG_START 32 // [16 24 32 48 64 96]
#define GROUND_FOG_DENSITY 45 // [15 30 45 60 80 100]

// --- Water, Glass & Underwater FX ---
#define WATER_CLARITY 100 // [25 50 75 100 125 150 200]
#define WATER_REFLECTIVITY 100 // [25 50 75 100 125 150]
#define GLASS_OPACITY 100 // [25 50 75 100 125 150]
#define ENABLE_UNDERWATER_FX 1 // [0 1]
#define UNDERWATER_FOG_DENSITY 100 // [25 50 75 100 125 150 200]
#define UNDERWATER_DISTORTION 100 // [0 50 100 150 200]

// --- Post-Processing ---
#define ENABLE_BLOOM 1 // [0 1]
#define BLOOM_STRENGTH 100 // [25 50 75 100 125 150 200]
#define EXPOSURE_PCT 100 // [60 75 90 100 110 125 150]
#define SATURATION_PCT 108 // [70 85 100 108 115 125 140]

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
