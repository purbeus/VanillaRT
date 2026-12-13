#ifndef VANILLART_COMMON_GLSL
#define VANILLART_COMMON_GLSL

// --- Performance & Upscaling (Upfront Menu) ---
#define ENABLE_DLSS_RR 1 // [0 1]
#define DLSS_MODE 0 // [0 1 2 3 4]
#define DLSS_RR_PRESET 2 // [0 1 2]
#define DIRECT_LIGHT_SAMPLES 1 // [0 1 2]
#define VOLUMETRIC_QUALITY 1 // [0 1 2]
#define REFLECTION_QUALITY 1 // [0 1 2]
#define SHARC_UPDATE_RATE 1 // [0 1 2]
#define BLOOM_QUALITY 1 // [0 1 2]
#define ENTITY_MOTION_VECTORS 1 // [0 1]
#define DEBUG_VIEW 0 // [0 1 2 3 4 5]

// --- Direct & Indirect Lighting ---
#define SUN_BRIGHTNESS 100 // [50 75 100 125 150 200]
#define MOON_BRIGHTNESS 35 // [15 25 35 45 60 80 100]
#define GI_BOUNCE_STRENGTH 100 // [0 50 75 100 125 150 200]
#define TINTED_SHADOWS 1 // [0 1]
#define SHADOW_SOFTNESS 100 // [0 50 100 150 200]
#define BAYER_CRUSH 1 // [0 1]
#define BAYER_LEVELS 32 // [3 4 6 8 16 32]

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
#define BL_FIREFLY_SUBTLE 10 // [10 20 35 50 75 100 150]

// --- Sky, Sunset & Clouds ---
#define SKY_BIT_CRUSH 32 // [0 4 8 12 16 24 32 48 64]
#define SKY_DITHER_SIZE 560 // [96 128 160 200 240 320 420 560]
#define SUNSET_WARMTH 160 // [50 75 100 115 135 160]
#define CLOUD_SSS_STRENGTH 100 // [0 50 75 100 125 150 200]

// --- Atmosphere & Fog ---
#define ENABLE_DISTANCE_FOG 1 // [0 1]
#define DIST_FOG_START 96 // [48 64 80 96 128 160 200]
#define DIST_FOG_DENSITY 125 // [25 50 75 85 100 125]
#define ENABLE_GROUND_FOG 1 // [0 1]
#define GROUND_FOG_START 32 // [16 24 32 48 64 96]
#define GROUND_FOG_DENSITY 15 // [15 30 45 60 80 100]

// --- Water, Glass & Underwater FX ---
#define WATER_CLARITY 100 // [25 50 75 100 125 150 200]
#define WATER_REFLECTIVITY 100 // [25 50 75 100 125 150]
#define GLASS_OPACITY 100 // [25 50 75 100 125 150]
#define ENABLE_UNDERWATER_FX 1 // [0 1]
#define UNDERWATER_FOG_DENSITY 100 // [25 50 75 100 125 150 200]
#define UNDERWATER_DISTORTION 50 // [0 50 100 150 200]

// --- Post-Processing ---
#define ENABLE_BLOOM 1 // [0 1]
#define BLOOM_STRENGTH 125 // [25 50 75 100 125 150 200]
#define EXPOSURE_PCT 100 // [60 75 90 100 110 125 150]
#define SATURATION_PCT 115 // [70 85 100 108 115 125 140]

// --- IntegratedPBR+ Materials (Revox-translated; no Coated Textures) ---
#define USE_LABPBR_TEXTURES 0 // [0 1]
#define GENERATED_NORMALS 1 // [0 1]
#define GENERATED_NORMAL_MULT 100 // [25 50 75 100 125 150 200 250]
#define ENTITY_GENERATED_NORMALS 1 // [0 1]
#define IPBR_MATERIAL_REFLECTIONS 1 // [0 1]

// Glowing Ores (0=Off, 1=Custom Per-Ore, 2=All On)
#define GLOWING_ORE_MASTER 2 // [0 1 2]
#define GLOWING_ORE_MULT 100 // [50 75 100 125 150 200]
#define GLOWING_ORE_IRON 1 // [0 1]
#define GLOWING_ORE_GOLD 1 // [0 1]
#define GLOWING_ORE_COPPER 1 // [0 1]
#define GLOWING_ORE_REDSTONE 1 // [0 1]
#define GLOWING_ORE_LAPIS 1 // [0 1]
#define GLOWING_ORE_EMERALD 1 // [0 1]
#define GLOWING_ORE_DIAMOND 1 // [0 1]
#define GLOWING_ORE_NETHERQUARTZ 1 // [0 1]
#define GLOWING_ORE_NETHERGOLD 1 // [0 1]
#define GLOWING_ORE_GILDEDBLACKSTONE 1 // [0 1]
#define GLOWING_ORE_ANCIENTDEBRIS 1 // [0 1]

// Glowing Stuff (Amethyst: 0=Off, 1=Clusters, 2=All Amethyst)
#define GLOWING_AMETHYST 1 // [0 1 2]
#define GLOWING_LICHEN 1 // [0 1]
#define EMISSIVE_REDSTONE_BLOCK 1 // [0 1]
#define EMISSIVE_LAPIS_BLOCK 0 // [0 1]
#define EMISSIVE_EMERALD_BLOCK 0 // [0 1]

// ============================================================================
// CONTRACT.md §2.3 Material & Emissive Bitfield (colortex1.a, 8-bit UNORM)
// ============================================================================
const uint MAT_EMISSIVE_TIER_MASK      = 0x0Fu;
const uint MAT_FLAG_FOLIAGE_CUTOUT     = 0x10u;
const uint MAT_FLAG_WATER_TRANSMISSIVE = 0x20u;
const uint MAT_FLAG_FIRST_PERSON_HAND  = 0x40u;
const uint MAT_FLAG_SKY_UNLIT          = 0x80u;

// Block IDs mapped in block.properties (10011..10025 -> emissive tiers 1..15)
const int BLOCK_ID_FOLIAGE_CUTOUT       = 10001;
const int BLOCK_ID_WATER                = 10002;
const int BLOCK_ID_GLASS_ICE            = 10003;
const int BLOCK_ID_NETHER_PORTAL        = 10004;
const int BLOCK_ID_GEL_TRANSLUCENT      = 10005;
const int BLOCK_ID_EMISSIVE_MIN         = 10011;
const int BLOCK_ID_EMISSIVE_MAX         = 10025;
const int BLOCK_ID_REDSTONE_RAIL        = 10029;
const int BLOCK_ID_METALLIC             = 10030;
const int BLOCK_ID_GEM_CRYSTAL          = 10031;
const int BLOCK_ID_POLISHED_GLAZED      = 10032;
const int BLOCK_ID_REDSTONE_BLOCK       = 10033;
const int BLOCK_ID_LAPIS_BLOCK          = 10034;
const int BLOCK_ID_EMERALD_BLOCK        = 10035;
const int BLOCK_ID_AMETHYST_CLUSTER     = 10036;
const int BLOCK_ID_GLOW_LICHEN          = 10037;
const int BLOCK_ID_WOOD_MATTE           = 10038;
const int BLOCK_ID_ROUGH_MATTE          = 10039;
const int BLOCK_ID_ORE_IRON             = 10040;
const int BLOCK_ID_ORE_GOLD             = 10041;
const int BLOCK_ID_ORE_COPPER           = 10042;
const int BLOCK_ID_ORE_REDSTONE         = 10043;
const int BLOCK_ID_ORE_LAPIS            = 10044;
const int BLOCK_ID_ORE_EMERALD          = 10045;
const int BLOCK_ID_ORE_DIAMOND          = 10046;
const int BLOCK_ID_ORE_NETHERQUARTZ     = 10047;
const int BLOCK_ID_ORE_NETHERGOLD       = 10048;
const int BLOCK_ID_ORE_GILDEDBLACKSTONE = 10049;
const int BLOCK_ID_ORE_ANCIENTDEBRIS    = 10050;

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
