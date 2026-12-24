#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace vibrantpt {

struct RevoxEmitterSpec {
    float srgb[3]{};
    float brightness   = 20.0f;
    bool  smallEmitter = false;
};

/// Exact emissive palette & brightness table ported from sibling pack
/// `../Revox/shaders/lib/materials/lightColorSettings.glsl` and `colors/blocklightColors.glsl`.
/// Substring rules are ordered specific-before-general for Bedrock `minecraft:*` type names.
inline RevoxEmitterSpec LookupRevoxEmitter(
    std::string_view typeName,
    uint8_t          vanillaEmission,
    bool             isSolidOrLiquid
) noexcept {
    auto has = [typeName](std::string_view needle) noexcept {
        return typeName.find(needle) != std::string_view::npos;
    };

    // Soul emitters BEFORE generic torch/lantern/fire/campfire (Revox soul fire is moodier than full sea lanterns/torches)
    if (has("soul_lantern"))  return { { 0.15f, 0.85f, 0.85f }, 16.5f, true  };
    if (has("soul_torch"))    return { { 0.15f, 0.85f, 0.85f }, 15.5f, true  };
    if (has("soul_fire"))     return { { 0.15f, 0.85f, 0.85f }, 18.0f, true  };
    if (has("soul_campfire")) return { { 0.15f, 0.85f, 0.85f }, 16.0f, true  };

    // Froglights (w55: balanced 17.5 brightness so pastel faces keep rich detail without blinding bloom)
    if (has("ochre_froglight"))       return { { 1.00f, 0.60f, 0.10f }, 17.5f, false };
    if (has("verdant_froglight"))     return { { 0.65f, 1.00f, 0.15f }, 17.5f, false };
    if (has("pearlescent_froglight")) return { { 0.90f, 0.25f, 1.00f }, 17.5f, false };

    // Redstone BEFORE generic lamp/torch
    if (has("redstone_lamp"))  return { { 1.00f, 0.70f, 0.40f }, 22.0f, false };
    if (has("redstone_torch")) return { { 1.00f, 0.05f, 0.05f }, 18.0f, true  };
    if (has("redstone_block")) return { { 1.00f, 0.05f, 0.05f }, 20.0f, false };
    if (has("redstone_ore"))   return { { 1.00f, 0.05f, 0.05f }, 16.0f, false };
    if (has("redstone_wire") || has("repeater") || has("comparator")) {
        return { { 1.00f, 0.05f, 0.05f }, 13.0f, true };
    }

    // Lantern / Torch / Fire / Campfire / Jack o'Lantern
    if (has("sea_lantern"))                            return { { 0.85f, 0.95f, 0.95f }, 22.0f, false };
    if (has("jack_o_lantern") || has("lit_pumpkin"))   return { { 0.95f, 0.60f, 0.30f }, 20.0f, false };
    if (has("lantern"))                                return { { 1.00f, 0.60f, 0.05f }, 22.0f, true  };
    if (has("torch"))                                  return { { 1.00f, 0.60f, 0.05f }, 20.0f, true  };
    if (has("campfire"))                               return { { 1.00f, 0.55f, 0.10f }, 20.0f, true  };
    if (has("fire"))                                   return { { 1.00f, 0.58f, 0.10f }, 24.0f, true  };

    // Lava / Magma / Glowstone / Shroomlight / Furnaces / Copper Bulb
    if (has("lava_cauldron"))          return { { 1.00f, 0.49f, 0.08f }, 21.0f, false };
    if (has("lava"))                   return { { 1.00f, 0.49f, 0.08f }, 24.0f, false };
    if (has("magma"))                  return { { 0.90f, 0.40f, 0.05f }, 17.0f, false };
    if (has("glowstone"))              return { { 1.00f, 0.60f, 0.40f }, 22.0f, false };
    if (has("shroomlight"))            return { { 1.00f, 0.50f, 0.20f }, 22.0f, false };
    if (has("furnace") || has("smoker")) return { { 0.95f, 0.50f, 0.20f }, 17.0f, false };
    // w86: Copper bulbs (all 8 waxed/unwaxed oxidation tiers scaled proportionally to vanilla 15/12/8/4 light levels)
    if (has("oxidized_copper_bulb"))     return { { 1.00f, 0.62f, 0.24f },  7.5f, false };
    if (has("weathered_copper_bulb"))    return { { 1.00f, 0.62f, 0.24f }, 10.5f, false };
    if (has("exposed_copper_bulb"))      return { { 1.00f, 0.62f, 0.24f }, 14.0f, false };
    if (has("copper_bulb"))              return { { 1.00f, 0.62f, 0.24f }, 18.0f, false };

    // End / Beacon / Conduit / Portal / Amethyst / Nether
    if (has("beacon"))         return { { 0.35f, 1.00f, 0.95f }, 24.0f, false };
    if (has("conduit"))        return { { 0.60f, 0.95f, 1.00f }, 16.0f, true  };
    if (has("end_rod"))        return { { 0.96f, 0.90f, 1.00f }, 16.5f, true  };
    if (has("end_gateway"))    return { { 0.62f, 0.92f, 1.00f }, 14.0f, false };
    if (has("end_portal"))     return { { 0.68f, 1.00f, 0.86f }, 14.0f, false };
    if (has("ender_chest"))    return { { 0.70f, 1.00f, 0.80f }, 10.5f, false };
    if (has("dragon_egg"))     return { { 0.68f, 0.12f, 0.95f }, 16.0f, true  };
    if (has("chorus_flower"))  return { { 0.92f, 0.55f, 1.00f }, 14.0f, true  };
    if (has("respawn_anchor") || has("portal")) return { { 0.55f, 0.15f, 1.00f }, 16.0f, false };
    if (has("crying_obsidian")) return { { 0.55f, 0.15f, 1.00f }, 12.0f, false };
    if (has("amethyst"))       return { { 0.75f, 0.45f, 1.00f }, 10.0f, true  };

    // Nature / Caves / Misc
    if (has("sea_pickle"))                         return { { 0.65f, 1.00f, 1.00f }, 12.0f, true  };
    if (has("glow_lichen"))                        return { { 0.72f, 0.92f, 0.78f },  2.2f, true  };
    if (has("cave_vines") || has("glow_berries"))  return { { 0.95f, 0.55f, 0.15f }, 18.0f, true  };
    if (has("sculk_shrieker"))                     return { { 0.05f, 1.00f, 1.00f },  5.0f, false };
    if (has("sculk_vein"))                         return { { 0.05f, 1.00f, 1.00f },  2.5f, false };
    if (has("sculk"))                              return { { 0.05f, 1.00f, 1.00f }, 11.0f, false };
    if (has("spawner"))                            return { { 0.85f, 0.05f, 0.80f }, 11.0f, false };
    if (has("brewing_stand"))                      return { { 0.90f, 0.40f, 0.10f }, 14.0f, true  };
    if (has("enchanting_table"))                   return { { 0.80f, 0.40f, 0.10f },  4.0f, false };
    if (has("creaking_heart"))                     return { { 1.00f, 0.60f, 0.05f }, 14.0f, false };
    if (has("eyeblossom"))                         return { { 1.00f, 0.60f, 0.05f },  5.0f, true  };
    if (has("firefly_bush"))                       return { { 1.00f, 0.88f, 0.35f },  2.0f, true  };

    // Candles (colored prefixes from blocklightColors.glsl)
    if (has("candle")) {
        if (has("light_blue_")) return { { 0.50f, 0.65f, 1.00f }, 10.0f, true };
        if (has("red_"))        return { { 1.00f, 0.10f, 0.10f }, 10.0f, true };
        if (has("orange_"))     return { { 1.00f, 0.40f, 0.10f }, 10.0f, true };
        if (has("yellow_"))     return { { 1.00f, 1.00f, 0.10f }, 10.0f, true };
        if (has("lime_"))       return { { 0.10f, 1.00f, 0.10f }, 10.0f, true };
        if (has("green_"))      return { { 0.30f, 1.00f, 0.30f }, 10.0f, true };
        if (has("cyan_"))       return { { 0.30f, 0.80f, 1.00f }, 10.0f, true };
        if (has("blue_"))       return { { 0.10f, 0.15f, 1.00f }, 10.0f, true };
        if (has("purple_"))     return { { 0.70f, 0.30f, 1.00f }, 10.0f, true };
        if (has("magenta_"))    return { { 1.00f, 0.10f, 1.00f }, 10.0f, true };
        if (has("pink_"))       return { { 1.00f, 0.40f, 1.00f }, 10.0f, true };
        return { { 1.00f, 0.65f, 0.45f }, 10.0f, true };
    }

    // Default fallback: normalized Revox blocklightCol (0.1775, 0.108, 0.0775)
    return {
        { 1.000f, 0.608f, 0.437f },
        std::clamp(static_cast<float>(vanillaEmission) * 1.45f, 4.0f, 22.0f),
        !isSolidOrLiquid
    };
}

} // namespace vibrantpt
