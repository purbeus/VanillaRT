#ifndef VANILLART_EMISSIVE_PALETTE_HLSLI
#define VANILLART_EMISSIVE_PALETTE_HLSLI

// Exact 15-tier ../Revox emissive palette in linear Rec.709 (converted from Revox sRGB
// constants via pow(c, 2.2)) paired with brightness intensities matching
// ../Revox/shaders/lib/materials/lightColorSettings.glsl & colors/blocklightColors.glsl.
//
// kRevoxEmissiveTintIntensity[tier] = (linearR, linearG, linearB, intensity)
// kRevoxEmissiveTintWeight[tier]    = blend weight toward Revox palette tint over surface albedo
static const float4 kRevoxEmissiveTintIntensity[16] = {
    float4(0.000, 0.000, 0.000,  0.00), // 0:  Non-emissive
    float4(0.620, 0.250, 0.080,  0.90), // 1:  Enchanting table / Sculk / Unlit redstone ore (B=8)
    float4(0.531, 0.173, 1.000,  2.85), // 2:  Amethyst / Dragon egg / Chorus (B=12)
    float4(0.612, 1.000, 0.699,  2.00), // 3:  Glow lichen / End portal frame / Ender chest (B=12)
    float4(1.000, 0.388, 0.173,  1.80), // 4:  Candles / Lit candle cake (B=10)
    float4(0.268, 0.015, 1.000,  3.40), // 5:  Crying obsidian / Nether portal / Respawn anchor (B=16)
    float4(0.793, 0.133, 0.002,  3.50), // 6:  Magma / Brewing stand / Glow berries (B=16)
    float4(1.000, 0.002, 0.002,  4.20), // 7:  Redstone torch / Lit redstone ore / Redstone block (B=18)
    float4(0.893, 0.218, 0.029,  4.20), // 8:  Lit furnace / Smoker / Blast furnace (B=17)
    float4(0.016, 0.699, 0.699,  6.80), // 9:  Soul torch / Soul lantern / Soul fire / Soul campfire (B=21)
    float4(1.000, 0.325, 0.002,  7.00), // 10: Torch / Fire / Campfire / Jack o'Lantern (B=21)
    float4(1.000, 0.325, 0.006,  7.80), // 11: Lantern / Ochre froglight / Copper bulb / Creaking heart (B=22)
    float4(1.000, 0.325, 0.133,  8.20), // 12: Glowstone / Redstone lamp / Shroomlight (B=22)
    float4(1.000, 1.000, 1.000,  8.80), // 13: Verdant & Pearlescent froglights (B=23, albedo carries hue)
    float4(0.699, 0.893, 0.893,  8.60), // 14: Sea lantern / End rod / Conduit / Sea pickle (B=22)
    float4(1.000, 1.000, 1.000, 10.50)  // 15: Lava / Beacon (B=24, albedo carries hue)
};

static const float kRevoxEmissiveTintWeight[16] = {
    0.00, // 0
    0.30, // 1
    0.55, // 2
    0.50, // 3
    0.35, // 4
    0.60, // 5
    0.55, // 6
    0.70, // 7
    0.55, // 8
    0.65, // 9
    0.55, // 10
    0.55, // 11
    0.45, // 12
    0.00, // 13
    0.45, // 14
    0.00  // 15
};

float3 EvalEmissiveSurfaceRadiance(uint tier, float3 linearAlbedo) {
    uint t = min(tier, 15u);
    if (t == 0u) {
        return 0.0;
    }
    float4 entry      = kRevoxEmissiveTintIntensity[t];
    float  tintWeight = kRevoxEmissiveTintWeight[t];
    float3 tint       = lerp(float3(1.0, 1.0, 1.0), entry.rgb, tintWeight);
    float3 e = linearAlbedo * tint * entry.a;
    if (t == 15u) {
        float lumE = dot(e, float3(0.2126, 0.7152, 0.0722));
        if (lumE > 1.4) {
            e *= (1.4 + 0.8 * tanh((lumE - 1.4) * 0.40)) * rcp(lumE);
        }
    }
    return e;
}

#endif // VANILLART_EMISSIVE_PALETTE_HLSLI
