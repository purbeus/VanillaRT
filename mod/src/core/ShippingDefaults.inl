#pragma once

#include "core/BiomeAtmosphere.h"
#include "core/CloudShapeStore.h"
#include "core/SettingsStore.h"

#include <vector>

namespace vanillart::core {

inline VanillaRTSettings MakeDefaultVanillaRTSettings() {
    VanillaRTSettings s{};
    return s;
}

inline std::vector<BiomeAtmosphereProfile> MakeDefaultBiomeProfiles() {
    auto make = [](
        const char* name, const char* tokens, int dimFilter, int cloudNoise,
        float sz0, float sz1, float sz2,
        float sh0, float sh1, float sh2,
        float cov, float thick, float alt, float upperCov,
        float ct0, float ct1, float ct2,
        float fc0, float fc1, float fc2,
        float fogDens, float mistDens, float mistH,
        float wt0, float wt1, float wt2, float waterClar,
        float temp, float sat
    ) {
        BiomeAtmosphereProfile p{};
        p.name = name;
        p.matchTokens = tokens;
        p.dimensionFilter = dimFilter;
        p.cloudNoiseType = cloudNoise;
        p.skyZenithTint[0] = sz0; p.skyZenithTint[1] = sz1; p.skyZenithTint[2] = sz2;
        p.skyHorizonTint[0] = sh0; p.skyHorizonTint[1] = sh1; p.skyHorizonTint[2] = sh2;
        p.cloudCoverage = cov;
        p.cloudThickness = thick;
        p.cloudAltitude = alt;
        p.cloudUpperCoverage = upperCov;
        p.cloudTint[0] = ct0; p.cloudTint[1] = ct1; p.cloudTint[2] = ct2;
        p.fogColor[0] = fc0; p.fogColor[1] = fc1; p.fogColor[2] = fc2;
        p.fogDensityScale = fogDens;
        p.groundMistDensity = mistDens;
        p.groundMistHeight = mistH;
        p.waterTint[0] = wt0; p.waterTint[1] = wt1; p.waterTint[2] = wt2;
        p.waterClarityScale = waterClar;
        p.colorGradeTemp = temp;
        p.colorGradeSat = sat;
        return p;
    };

    std::vector<BiomeAtmosphereProfile> v;
    v.reserve(19);
    v.push_back(make("Temperate (Default)", "plains, meadow", 0, 0, 0.38f, 0.68f, 1.12f, 0.72f, 0.90f, 1.12f, 0.42f, 6.0f, 192.0f, 0.25f, 1.00f, 1.00f, 1.00f, 0.64f, 0.86f, 1.14f, 1.00f, 0.45f, 12.0f, 0.92f, 0.98f, 1.05f, 1.00f, 0.02f, 1.00f));
    v.push_back(make("Warm Cozy Forest", "dappled, autumn, birch, flower_forest, forest, dark_forest, wooded", 0, 0, 0.48f, 0.72f, 1.06f, 1.12f, 0.96f, 0.80f, 0.42f, 6.0f, 192.0f, 0.25f, 1.05f, 0.99f, 0.92f, 1.06f, 0.92f, 0.76f, 1.05f, 0.65f, 12.0f, 0.92f, 0.98f, 1.02f, 1.00f, 0.06f, 1.01f));
    v.push_back(make("Arid / Desert", "desert, badlands, mesa", 0, 4, 0.48f, 0.74f, 1.12f, 1.32f, 0.90f, 0.50f, 0.18f, 4.0f, 210.0f, 0.10f, 1.10f, 1.00f, 0.86f, 1.28f, 0.84f, 0.44f, 1.20f, 0.35f, 8.0f, 0.88f, 1.02f, 0.94f, 1.15f, 0.08f, 1.02f));
    v.push_back(make("Savanna", "savanna", 0, 4, 0.46f, 0.74f, 1.08f, 1.28f, 0.88f, 0.46f, 0.28f, 5.0f, 204.0f, 0.16f, 1.08f, 0.98f, 0.86f, 1.22f, 0.82f, 0.42f, 1.10f, 0.30f, 9.0f, 0.90f, 1.00f, 0.94f, 1.05f, 0.07f, 1.02f));
    v.push_back(make("Lush / Jungle", "jungle, bamboo", 0, 2, 0.20f, 0.82f, 0.96f, 0.40f, 1.08f, 0.92f, 0.54f, 7.5f, 190.0f, 0.32f, 0.96f, 1.04f, 0.96f, 0.28f, 1.02f, 0.78f, 1.40f, 1.35f, 16.0f, 0.76f, 1.04f, 0.90f, 0.95f, 0.02f, 1.04f));
    v.push_back(make("Swamp / Mangrove", "swamp, mangrove", 0, 3, 0.48f, 0.68f, 0.56f, 0.62f, 0.84f, 0.48f, 0.60f, 7.0f, 184.0f, 0.34f, 0.82f, 0.90f, 0.76f, 0.48f, 0.82f, 0.36f, 1.70f, 1.80f, 18.0f, 0.72f, 0.84f, 0.55f, 0.45f, -0.02f, 0.94f));
    v.push_back(make("Cold / Snowy", "snow, ice, frozen, grove, peaks", 0, 1, 0.46f, 0.72f, 1.18f, 0.76f, 0.90f, 1.24f, 0.52f, 6.5f, 186.0f, 0.30f, 0.96f, 0.98f, 1.04f, 0.62f, 0.86f, 1.22f, 1.20f, 0.70f, 14.0f, 0.68f, 0.86f, 1.08f, 1.05f, -0.06f, 0.98f));
    v.push_back(make("Taiga / Pine", "taiga, windswept, spruce", 0, 1, 0.36f, 0.60f, 0.98f, 0.56f, 0.78f, 1.04f, 0.50f, 6.5f, 188.0f, 0.28f, 0.95f, 0.98f, 1.02f, 0.44f, 0.70f, 1.02f, 1.25f, 0.85f, 14.0f, 0.74f, 0.92f, 1.04f, 0.95f, -0.04f, 0.98f));
    v.push_back(make("Cherry Grove", "cherry", 0, 0, 0.88f, 0.66f, 1.04f, 1.36f, 0.78f, 1.02f, 0.40f, 6.0f, 194.0f, 0.28f, 1.14f, 0.92f, 1.02f, 1.30f, 0.70f, 0.96f, 1.15f, 0.65f, 12.0f, 0.88f, 1.00f, 1.06f, 1.15f, 0.05f, 1.03f));
    v.push_back(make("Pale Garden", "pale_garden, pale", 0, 3, 0.54f, 0.58f, 0.66f, 0.64f, 0.68f, 0.74f, 0.68f, 7.5f, 182.0f, 0.36f, 0.72f, 0.74f, 0.76f, 0.60f, 0.64f, 0.70f, 1.90f, 2.00f, 20.0f, 0.74f, 0.80f, 0.82f, 0.65f, -0.04f, 0.86f));
    v.push_back(make("Ocean / Coastal", "ocean, beach, river", 0, 2, 0.20f, 0.62f, 1.18f, 0.48f, 0.92f, 1.18f, 0.38f, 5.5f, 198.0f, 0.24f, 1.00f, 1.02f, 1.04f, 0.36f, 0.84f, 1.18f, 0.95f, 0.40f, 8.0f, 0.75f, 1.08f, 1.05f, 1.25f, 0.00f, 1.03f));
    v.push_back(make("Mushroom Fields", "mushroom", 0, 0, 0.74f, 0.46f, 1.18f, 1.08f, 0.68f, 1.26f, 0.46f, 6.5f, 192.0f, 0.28f, 1.04f, 0.90f, 1.14f, 0.94f, 0.52f, 1.24f, 1.20f, 0.70f, 14.0f, 0.90f, 0.84f, 1.10f, 1.05f, 0.02f, 1.03f));
    v.push_back(make("Nether Wastes (hell)", "hell, nether_wastes", 1, 0, 0.95f, 0.14f, 0.08f, 0.95f, 0.14f, 0.08f, 0.0f, 3.0f, 192.0f, 0.0f, 0.95f, 0.22f, 0.14f, 0.95f, 0.14f, 0.08f, 1.45f, 0.80f, 18.0f, 0.82f, 0.42f, 0.28f, 0.60f, 0.06f, 1.02f));
    v.push_back(make("Soul Sand Valley", "soulsand_valley, soul_sand", 1, 0, 0.14f, 0.52f, 0.68f, 0.14f, 0.52f, 0.68f, 0.0f, 3.0f, 192.0f, 0.0f, 0.22f, 0.56f, 0.70f, 0.20f, 0.50f, 0.66f, 1.45f, 1.00f, 24.0f, 0.36f, 0.68f, 0.78f, 0.50f, -0.06f, 1.02f));
    v.push_back(make("Crimson Forest", "crimson", 1, 0, 0.90f, 0.10f, 0.18f, 0.90f, 0.10f, 0.18f, 0.0f, 3.0f, 192.0f, 0.0f, 0.90f, 0.16f, 0.22f, 0.90f, 0.10f, 0.18f, 1.65f, 1.00f, 20.0f, 0.85f, 0.35f, 0.25f, 0.60f, 0.05f, 1.03f));
    v.push_back(make("Warped Forest", "warped", 1, 0, 0.08f, 0.64f, 0.68f, 0.08f, 0.64f, 0.68f, 0.0f, 3.0f, 192.0f, 0.0f, 0.16f, 0.68f, 0.72f, 0.08f, 0.64f, 0.68f, 1.55f, 1.00f, 18.0f, 0.30f, 0.82f, 0.86f, 0.70f, -0.05f, 1.03f));
    v.push_back(make("Basalt Deltas", "basalt", 1, 0, 0.42f, 0.36f, 0.46f, 0.42f, 0.36f, 0.46f, 0.0f, 3.0f, 192.0f, 0.0f, 0.48f, 0.42f, 0.50f, 0.42f, 0.36f, 0.46f, 1.75f, 1.10f, 22.0f, 0.60f, 0.55f, 0.58f, 0.50f, -0.02f, 0.92f));
    v.push_back(make("The End", "the_end", 2, 0, 0.05f, 0.02f, 0.11f, 0.14f, 0.05f, 0.24f, 0.0f, 3.0f, 192.0f, 0.0f, 0.40f, 0.22f, 0.62f, 0.032f, 0.014f, 0.062f, 1.15f, 0.40f, 16.0f, 0.52f, 0.36f, 0.78f, 0.80f, -0.03f, 1.02f));
    v.push_back(make("Deep Dark / Caves", "deep_dark, lush_caves, dripstone", 0, 0, 0.16f, 0.34f, 0.42f, 0.16f, 0.34f, 0.42f, 0.35f, 5.5f, 192.0f, 0.20f, 0.82f, 0.92f, 0.96f, 0.16f, 0.38f, 0.46f, 1.10f, 0.60f, 16.0f, 0.68f, 0.88f, 0.94f, 0.85f, -0.03f, 0.98f));

    // --- WO-021: Curated Per-Biome Ambient Fill & 4-Phase Time-of-Day Keyframes ---
    auto setKf = [](BiomeTodKeyframe& k, float sr, float sg, float sb, float fr, float fg, float fb, float lr, float lg, float lb, float fd, float si) {
        k.skyTint[0] = sr; k.skyTint[1] = sg; k.skyTint[2] = sb;
        k.fogTint[0] = fr; k.fogTint[1] = fg; k.fogTint[2] = fb;
        k.sunTint[0] = lr; k.sunTint[1] = lg; k.sunTint[2] = lb;
        k.fogDensityMult = fd; k.sunIntensityMult = si;
    };
    auto setAmb = [](BiomeAtmosphereProfile& p, float r, float g, float b, float fl) {
        p.ambientTint[0] = r; p.ambientTint[1] = g; p.ambientTint[2] = b; p.ambientFloor = fl;
    };
    for (auto& p : v) {
        setKf(p.todKeyframes[0], 1.12f, 0.95f, 0.86f, 1.18f, 0.92f, 0.80f, 1.14f, 0.88f, 0.74f, 1.15f, 0.95f); // Dawn
        setKf(p.todKeyframes[1], 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f); // Noon
        setKf(p.todKeyframes[2], 1.16f, 0.88f, 0.78f, 1.22f, 0.84f, 0.72f, 1.18f, 0.82f, 0.66f, 1.18f, 0.95f); // Dusk
        setKf(p.todKeyframes[3], 0.86f, 0.94f, 1.14f, 0.84f, 0.92f, 1.16f, 0.88f, 0.96f, 1.15f, 1.10f, 1.00f); // Midnight
    }
    setAmb(v[2], 1.10f, 0.96f, 0.82f, 1.05f); // Arid / Desert
    setKf(v[2].todKeyframes[0], 1.22f, 0.94f, 0.74f, 1.26f, 0.90f, 0.70f, 1.20f, 0.86f, 0.64f, 1.10f, 1.00f);
    setKf(v[2].todKeyframes[2], 1.28f, 0.84f, 0.64f, 1.32f, 0.80f, 0.60f, 1.25f, 0.78f, 0.56f, 1.15f, 1.00f);
    setAmb(v[3], 1.08f, 0.96f, 0.84f, 1.05f); // Savanna
    setKf(v[3].todKeyframes[0], 1.20f, 0.94f, 0.76f, 1.24f, 0.90f, 0.72f, 1.18f, 0.86f, 0.66f, 1.10f, 1.00f);
    setKf(v[3].todKeyframes[2], 1.26f, 0.86f, 0.66f, 1.30f, 0.82f, 0.62f, 1.24f, 0.80f, 0.58f, 1.15f, 1.00f);
    setAmb(v[4], 0.90f, 1.08f, 0.92f, 1.08f); // Lush / Jungle
    setAmb(v[5], 0.86f, 0.96f, 0.78f, 1.10f); // Swamp / Mangrove
    setKf(v[5].todKeyframes[0], 0.96f, 1.02f, 0.92f, 1.04f, 1.06f, 0.90f, 1.05f, 0.94f, 0.82f, 1.35f, 0.90f);
    setKf(v[5].todKeyframes[2], 0.94f, 0.92f, 0.98f, 0.98f, 0.94f, 0.96f, 1.02f, 0.86f, 0.78f, 1.40f, 0.90f);
    setAmb(v[6], 0.88f, 0.98f, 1.15f, 1.12f); // Cold / Snowy
    setKf(v[6].todKeyframes[3], 0.80f, 0.96f, 1.26f, 0.78f, 0.94f, 1.28f, 0.82f, 0.98f, 1.24f, 1.15f, 1.10f);
    setAmb(v[7], 0.88f, 0.96f, 1.10f, 1.05f); // Taiga / Pine
    setKf(v[7].todKeyframes[3], 0.82f, 0.94f, 1.22f, 0.80f, 0.92f, 1.24f, 0.84f, 0.96f, 1.20f, 1.15f, 1.05f);
    setAmb(v[8], 1.12f, 0.96f, 1.06f, 1.05f); // Cherry Grove
    setKf(v[8].todKeyframes[0], 1.24f, 0.94f, 1.02f, 1.28f, 0.92f, 0.98f, 1.18f, 0.92f, 0.94f, 1.15f, 0.98f);
    setKf(v[8].todKeyframes[2], 1.28f, 0.88f, 0.98f, 1.30f, 0.86f, 0.94f, 1.20f, 0.86f, 0.88f, 1.18f, 0.98f);
    setAmb(v[9], 0.82f, 0.84f, 0.92f, 1.10f); // Pale Garden
    setKf(v[9].todKeyframes[0], 0.88f, 0.90f, 0.96f, 0.90f, 0.92f, 0.98f, 0.94f, 0.92f, 0.96f, 1.45f, 0.85f);
    setKf(v[9].todKeyframes[2], 0.84f, 0.86f, 0.96f, 0.88f, 0.90f, 1.00f, 0.90f, 0.88f, 0.96f, 1.50f, 0.85f);
    setAmb(v[12], 1.22f, 0.62f, 0.48f, 1.05f); // Nether Wastes
    setAmb(v[13], 0.56f, 0.92f, 1.10f, 1.05f); // Soul Sand Valley
    setAmb(v[14], 1.25f, 0.52f, 0.58f, 1.05f); // Crimson Forest
    setAmb(v[15], 0.52f, 1.12f, 1.14f, 1.05f); // Warped Forest
    setAmb(v[16], 0.88f, 0.84f, 0.96f, 1.05f); // Basalt Deltas
    setAmb(v[17], 0.22f, 0.11f, 0.34f, 0.005f); // The End (dark brooding purple-violet ambient)
    setAmb(v[18], 0.76f, 0.88f, 1.04f, 0.95f); // Deep Dark / Caves
    return v;
}

inline std::vector<CloudShapePreset> MakeDefaultCloudPresets() {
    auto make = [](
        const char* name,
        float cov, float alt, float thick,
        float macroW, float midW, float fineW, float streak,
        float taper, float bevel, float shadow, float sss,
        float frontContrast, float wind,
        float tR, float tG, float tB,
        float upCov, float upAltOff, float upThick, float upStreak, float upOpac
    ) {
        CloudShapePreset c{};
        c.name = name;
        c.coverage = cov;
        c.altitude = alt;
        c.thickness = thick;
        c.macroCumulusWeight = macroW;
        c.midClumpWeight = midW;
        c.fineBreakupWeight = fineW;
        c.streakAnisotropy = streak;
        c.verticalTaper = taper;
        c.edgeBevel = bevel;
        c.selfShadowDepth = shadow;
        c.silverLiningSss = sss;
        c.frontContrast = frontContrast;
        c.windSpeed = wind;
        c.cloudTint[0] = tR; c.cloudTint[1] = tG; c.cloudTint[2] = tB;
        c.upperCoverage = upCov;
        c.upperAltitudeOffset = upAltOff;
        c.upperThickness = upThick;
        c.upperStreakWeight = upStreak;
        c.upperOpacity = upOpac;
        return c;
    };

    std::vector<CloudShapePreset> v;
    v.reserve(5);
    v.push_back(make("Classic Cumulus",     0.42f, 192.0f, 6.0f, 0.78f, 0.22f, 0.14f, 0.00f, 0.18f, 0.55f, 0.95f, 1.00f, 0.18f, 1.00f, 1.00f, 1.00f, 1.00f, 0.25f, 48.0f,  8.0f, 0.65f, 0.72f));
    v.push_back(make("Wispy Stratus",       0.38f, 196.0f, 5.0f, 0.45f, 0.28f, 0.24f, 0.85f, 0.06f, 0.35f, 0.70f, 1.15f, 0.16f, 1.35f, 1.00f, 1.00f, 1.00f, 0.30f, 36.0f,  6.0f, 0.90f, 0.82f));
    v.push_back(make("Tall Puffy Tropical", 0.52f, 190.0f, 8.0f, 0.86f, 0.32f, 0.22f, 0.12f, 0.34f, 0.75f, 1.20f, 1.25f, 0.22f, 0.85f, 1.00f, 1.00f, 1.00f, 0.32f, 56.0f, 10.0f, 0.45f, 0.68f));
    v.push_back(make("Heavy Overcast",      0.66f, 184.0f, 7.5f, 0.92f, 0.36f, 0.16f, 0.55f, 0.08f, 0.30f, 1.35f, 0.55f, 0.14f, 0.70f, 0.92f, 0.94f, 0.96f, 0.38f, 28.0f, 12.0f, 0.75f, 0.88f));
    v.push_back(make("Sparse Desert Wisps", 0.20f, 208.0f, 4.0f, 0.32f, 0.20f, 0.34f, 0.95f, 0.05f, 0.25f, 0.55f, 1.30f, 0.15f, 1.60f, 1.06f, 1.00f, 0.92f, 0.12f, 60.0f,  5.0f, 0.95f, 0.62f));
    return v;
}

} // namespace vanillart::core
