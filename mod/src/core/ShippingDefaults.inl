#pragma once

#include "core/BiomeAtmosphere.h"
#include "core/CloudShapeStore.h"
#include "core/SettingsStore.h"

#include <vector>

namespace vanillart::core {

inline VanillaRTSettings MakeDefaultVanillaRTSettings() {
    VanillaRTSettings s{};
    s.enableDlssRr = true;
    s.dlssMode = 1;
    s.dlssRrPreset = 1;
    s.reflexMode = 1;
    s.postAaMode = 1;
    s.subpixelUnpackJitter = false;
    s.selectionOutlineMode = 0;
    s.directLightSamples = 1;
    s.volumetricQuality = 1;
    s.reflectionQuality = 1;
    s.sharcUpdateRate = 1;
    s.bloomQuality = 1;
    s.entityMotionVectors = true;
    s.sunBrightness = 1.0000f;
    s.moonBrightness = 0.3500f;
    s.giBounceStrength = 1.0000f;
    s.tintedShadows = true;
    s.shadowSoftness = 1.0000f;
    s.bayerCrush = true;
    s.preDlssShadowSnap = false;
    s.bayerLevels = 31.0000f;
    s.blocklightBrightness = 1.0000f;
    s.blocklightR = 1.0000f;
    s.blocklightG = 1.0000f;
    s.blocklightB = 1.0000f;
    s.groupScale[0] = 1.0000f;
    s.groupScale[1] = 1.0000f;
    s.groupScale[2] = 1.0000f;
    s.groupScale[3] = 1.0000f;
    s.groupScale[4] = 1.0000f;
    s.groupScale[5] = 0.1000f;
    s.skySteps = 32.0000f;
    s.skyDitherSize = 560.0000f;
    s.sunsetWarmth = 1.6000f;
    s.cloudSss = 1.0000f;
    s.distanceFog = true;
    s.distFogStart = 96.0000f;
    s.distFogDensity = 1.2500f;
    s.groundFog = true;
    s.groundFogStart = 32.0000f;
    s.groundFogDensity = 0.1500f;
    s.waterClarity = 1.0000f;
    s.waterReflectivity = 1.0000f;
    s.glassOpacity = 1.0000f;
    s.enableUnderwaterFx = true;
    s.underwaterFogDensity = 1.0000f;
    s.underwaterDistortion = 0.5000f;
    s.enablePostDlssSnap = true;
    s.enableGeneratedNormals = true;
    s.generatedNormalMult = 0.9000f;
    s.enableBloom = true;
    s.bloomStrength = 1.2500f;
    s.exposurePct = 1.0500f;
    s.saturationPct = 1.1500f;
    s.showVersionBadge = true;
    s.debugView = 0;
    s.foliageSssStrength = 1.0000f;
    s.emissiveCoreDesat = 0.0000f;
    s.ambientFloorScale = 1.0000f;
    s.volumetricSunStrength = 1.0000f;
    s.volumetricBlockMist = 1.0000f;
    s.starBrightness = 1.0000f;
    s.moonGlowScale = 1.0000f;
    s.sunDiskScale = 1.0000f;
    s.cloudHorizonFade = 1.0000f;
    s.causticIntensity = 1.0000f;
    s.underwaterCausticGain = 1.0000f;
    s.waveSpeed = 1.0000f;
    s.waveHeight = 1.0000f;
    s.snellsWindowStrength = 1.0000f;
    s.waterScatterStrength = 1.0000f;
    s.rainWetnessStrength = 1.0000f;
    s.underwaterTintStrength = 1.0000f;
    s.contrastPct = 1.0000f;
    s.agxPunch = 1.0000f;
    s.bloomThreshold = 1.0000f;
    s.shadowLift = 0.0000f;
    s.highlightRolloff = 1.0000f;
    s.vignetteStrength = 0.0000f;
    s.enableEndLightFlash = true;
    s.cloudShadowStrength = 0.6500f;
    s.mersSssStrength = 1.0000f;
    s.underwaterShaftStrength = 1.1500f;
    s.aboveWaterCausticBounce = 1.0000f;
    s.enableTodBiomeKeyframes = true;
    s.auroraStrength = 1.0000f;
    s.packPbrBlend = 0.0000f;
    s.metalReflectivityBoost = 1.0000f;
    s.dielectricGlossBoost = 1.0000f;
    s.generatedNormalSharpness = 0.9000f;
    s.generatedNormalCrevice = 0.4000f;
    s.rainbowStrength = 1.0000f;
    s.beltOfVenusStrength = 1.0000f;
    s.iceHaloStrength = 1.0000f;
    s.cloudLightningStrength = 1.0000f;
    s.rainPuddleCoverage = 0.5500f;
    s.rainRippleStrength = 1.0000f;
    s.rainRippleSpeed = 1.0000f;
    s.snowSandSparkleStrength = 1.0000f;
    s.sparkleDensity = 1.0000f;
    s.shorelineFoamStrength = 1.0000f;
    s.shorelineFoamWidth = 0.3000f;
    s.waterDispersionStrength = 1.0000f;
    s.iridescenceStrength = 0.6500f;
    s.purkinjeStrength = 0.7500f;
    s.purkinjeThreshold = 0.0600f;
    s.heatShimmerStrength = 0.8000f;
    s.heatShimmerSpeed = 1.0000f;
    s.starGlareStrength = 0.6500f;
    s.starGlareThreshold = 3.5000f;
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
    {
        BiomeAtmosphereProfile bp = make("Temperate (Default)", "plains, meadow", 0, 0, 0.3800f, 0.6800f, 1.1200f, 0.7200f, 0.9000f, 1.1200f, 0.4200f, 6.0000f, 192.0000f, 0.2500f, 1.0000f, 1.0000f, 1.0000f, 0.6400f, 0.8600f, 1.1400f, 1.0000f, 0.4500f, 12.0000f, 0.9200f, 0.9800f, 1.0500f, 1.0000f, 0.0200f, 1.0000f);
        bp.ambientTint[0] = 1.0000f; bp.ambientTint[1] = 1.0000f; bp.ambientTint[2] = 1.0000f; bp.ambientFloor = 1.0000f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Warm Cozy Forest", "dappled, autumn, birch, flower_forest, forest, dark_forest, wooded", 0, 0, 0.4800f, 0.7200f, 1.0600f, 1.1200f, 0.9600f, 0.8000f, 0.4200f, 6.0000f, 192.0000f, 0.2500f, 1.0500f, 0.9900f, 0.9200f, 1.0600f, 0.9200f, 0.7600f, 1.0500f, 0.6500f, 12.0000f, 0.9200f, 0.9800f, 1.0200f, 1.0000f, 0.0600f, 1.0100f);
        bp.ambientTint[0] = 1.0000f; bp.ambientTint[1] = 1.0000f; bp.ambientTint[2] = 1.0000f; bp.ambientFloor = 1.0000f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Arid / Desert", "desert, badlands, mesa", 0, 4, 0.4800f, 0.7400f, 1.1200f, 1.3200f, 0.9000f, 0.5000f, 0.1800f, 4.0000f, 210.0000f, 0.1000f, 1.1000f, 1.0000f, 0.8600f, 1.2800f, 0.8400f, 0.4400f, 1.2000f, 0.3500f, 8.0000f, 0.8800f, 1.0200f, 0.9400f, 1.1500f, 0.0800f, 1.0200f);
        bp.ambientTint[0] = 1.1000f; bp.ambientTint[1] = 0.9600f; bp.ambientTint[2] = 0.8200f; bp.ambientFloor = 1.0500f;
        bp.todKeyframes[0] = { { 1.2200f, 0.9400f, 0.7400f }, { 1.2600f, 0.9000f, 0.7000f }, { 1.2000f, 0.8600f, 0.6400f }, 1.1000f, 1.0000f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.2800f, 0.8400f, 0.6400f }, { 1.3200f, 0.8000f, 0.6000f }, { 1.2500f, 0.7800f, 0.5600f }, 1.1500f, 1.0000f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Savanna", "savanna", 0, 4, 0.4600f, 0.7400f, 1.0800f, 1.2800f, 0.8800f, 0.4600f, 0.2800f, 5.0000f, 204.0000f, 0.1600f, 1.0800f, 0.9800f, 0.8600f, 1.2200f, 0.8200f, 0.4200f, 1.1000f, 0.3000f, 9.0000f, 0.9000f, 1.0000f, 0.9400f, 1.0500f, 0.0700f, 1.0200f);
        bp.ambientTint[0] = 1.0800f; bp.ambientTint[1] = 0.9600f; bp.ambientTint[2] = 0.8400f; bp.ambientFloor = 1.0500f;
        bp.todKeyframes[0] = { { 1.2000f, 0.9400f, 0.7600f }, { 1.2400f, 0.9000f, 0.7200f }, { 1.1800f, 0.8600f, 0.6600f }, 1.1000f, 1.0000f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.2600f, 0.8600f, 0.6600f }, { 1.3000f, 0.8200f, 0.6200f }, { 1.2400f, 0.8000f, 0.5800f }, 1.1500f, 1.0000f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Lush / Jungle", "jungle, bamboo", 0, 2, 0.2000f, 0.8200f, 0.9600f, 0.4000f, 1.0800f, 0.9200f, 0.5400f, 7.5000f, 190.0000f, 0.3200f, 0.9600f, 1.0400f, 0.9600f, 0.2800f, 1.0200f, 0.7800f, 1.4000f, 1.3500f, 16.0000f, 0.7600f, 1.0400f, 0.9000f, 0.9500f, 0.0200f, 1.0400f);
        bp.ambientTint[0] = 0.9000f; bp.ambientTint[1] = 1.0800f; bp.ambientTint[2] = 0.9200f; bp.ambientFloor = 1.0800f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Swamp / Mangrove", "swamp, mangrove", 0, 3, 0.4800f, 0.6800f, 0.5600f, 0.6200f, 0.8400f, 0.4800f, 0.6000f, 7.0000f, 184.0000f, 0.3400f, 0.8200f, 0.9000f, 0.7600f, 0.4800f, 0.8200f, 0.3600f, 1.7000f, 1.8000f, 18.0000f, 0.7200f, 0.8400f, 0.5500f, 0.4500f, -0.0200f, 0.9400f);
        bp.ambientTint[0] = 0.8600f; bp.ambientTint[1] = 0.9600f; bp.ambientTint[2] = 0.7800f; bp.ambientFloor = 1.1000f;
        bp.todKeyframes[0] = { { 0.9600f, 1.0200f, 0.9200f }, { 1.0400f, 1.0600f, 0.9000f }, { 1.0500f, 0.9400f, 0.8200f }, 1.3500f, 0.9000f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 0.9400f, 0.9200f, 0.9800f }, { 0.9800f, 0.9400f, 0.9600f }, { 1.0200f, 0.8600f, 0.7800f }, 1.4000f, 0.9000f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Cold / Snowy", "snow, ice, frozen, grove, peaks", 0, 1, 0.4600f, 0.7200f, 1.1800f, 0.7600f, 0.9000f, 1.2400f, 0.5200f, 6.5000f, 186.0000f, 0.3000f, 0.9600f, 0.9800f, 1.0400f, 0.6200f, 0.8600f, 1.2200f, 1.2000f, 0.7000f, 14.0000f, 0.6800f, 0.8600f, 1.0800f, 1.0500f, -0.0600f, 0.9800f);
        bp.ambientTint[0] = 0.8800f; bp.ambientTint[1] = 0.9800f; bp.ambientTint[2] = 1.1500f; bp.ambientFloor = 1.1200f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8000f, 0.9600f, 1.2600f }, { 0.7800f, 0.9400f, 1.2800f }, { 0.8200f, 0.9800f, 1.2400f }, 1.1500f, 1.1000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Taiga / Pine", "taiga, windswept, spruce", 0, 1, 0.3600f, 0.6000f, 0.9800f, 0.5600f, 0.7800f, 1.0400f, 0.5000f, 6.5000f, 188.0000f, 0.2800f, 0.9500f, 0.9800f, 1.0200f, 0.4400f, 0.7000f, 1.0200f, 1.2500f, 0.8500f, 14.0000f, 0.7400f, 0.9200f, 1.0400f, 0.9500f, -0.0400f, 0.9800f);
        bp.ambientTint[0] = 0.8800f; bp.ambientTint[1] = 0.9600f; bp.ambientTint[2] = 1.1000f; bp.ambientFloor = 1.0500f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8200f, 0.9400f, 1.2200f }, { 0.8000f, 0.9200f, 1.2400f }, { 0.8400f, 0.9600f, 1.2000f }, 1.1500f, 1.0500f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Cherry Grove", "cherry", 0, 0, 0.8800f, 0.6600f, 1.0400f, 1.3600f, 0.7800f, 1.0200f, 0.4000f, 6.0000f, 194.0000f, 0.2800f, 1.1400f, 0.9200f, 1.0200f, 1.3000f, 0.7000f, 0.9600f, 1.1500f, 0.6500f, 12.0000f, 0.8800f, 1.0000f, 1.0600f, 1.1500f, 0.0500f, 1.0300f);
        bp.ambientTint[0] = 1.1200f; bp.ambientTint[1] = 0.9600f; bp.ambientTint[2] = 1.0600f; bp.ambientFloor = 1.0500f;
        bp.todKeyframes[0] = { { 1.2400f, 0.9400f, 1.0200f }, { 1.2800f, 0.9200f, 0.9800f }, { 1.1800f, 0.9200f, 0.9400f }, 1.1500f, 0.9800f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.2800f, 0.8800f, 0.9800f }, { 1.3000f, 0.8600f, 0.9400f }, { 1.2000f, 0.8600f, 0.8800f }, 1.1800f, 0.9800f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Pale Garden", "pale_garden, pale", 0, 3, 0.5400f, 0.5800f, 0.6600f, 0.6400f, 0.6800f, 0.7400f, 0.6800f, 7.5000f, 182.0000f, 0.3600f, 0.7200f, 0.7400f, 0.7600f, 0.6000f, 0.6400f, 0.7000f, 1.9000f, 2.0000f, 20.0000f, 0.7400f, 0.8000f, 0.8200f, 0.6500f, -0.0400f, 0.8600f);
        bp.ambientTint[0] = 0.8200f; bp.ambientTint[1] = 0.8400f; bp.ambientTint[2] = 0.9200f; bp.ambientFloor = 1.1000f;
        bp.todKeyframes[0] = { { 0.8800f, 0.9000f, 0.9600f }, { 0.9000f, 0.9200f, 0.9800f }, { 0.9400f, 0.9200f, 0.9600f }, 1.4500f, 0.8500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 0.8400f, 0.8600f, 0.9600f }, { 0.8800f, 0.9000f, 1.0000f }, { 0.9000f, 0.8800f, 0.9600f }, 1.5000f, 0.8500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Ocean / Coastal", "ocean, beach, river", 0, 2, 0.2000f, 0.6200f, 1.1800f, 0.4800f, 0.9200f, 1.1800f, 0.3800f, 5.5000f, 198.0000f, 0.2400f, 1.0000f, 1.0200f, 1.0400f, 0.3600f, 0.8400f, 1.1800f, 0.9500f, 0.4000f, 8.0000f, 0.7500f, 1.0800f, 1.0500f, 1.2500f, 0.0000f, 1.0300f);
        bp.ambientTint[0] = 1.0000f; bp.ambientTint[1] = 1.0000f; bp.ambientTint[2] = 1.0000f; bp.ambientFloor = 1.0000f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Mushroom Fields", "mushroom", 0, 0, 0.7400f, 0.4600f, 1.1800f, 1.0800f, 0.6800f, 1.2600f, 0.4600f, 6.5000f, 192.0000f, 0.2800f, 1.0400f, 0.9000f, 1.1400f, 0.9400f, 0.5200f, 1.2400f, 1.2000f, 0.7000f, 14.0000f, 0.9000f, 0.8400f, 1.1000f, 1.0500f, 0.0200f, 1.0300f);
        bp.ambientTint[0] = 1.0000f; bp.ambientTint[1] = 1.0000f; bp.ambientTint[2] = 1.0000f; bp.ambientFloor = 1.0000f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Nether Wastes (hell)", "hell, nether_wastes", 1, 0, 0.9500f, 0.1400f, 0.0800f, 0.9500f, 0.1400f, 0.0800f, 0.0000f, 3.0000f, 192.0000f, 0.0000f, 0.9500f, 0.2200f, 0.1400f, 0.9500f, 0.1400f, 0.0800f, 1.4500f, 0.8000f, 18.0000f, 0.8200f, 0.4200f, 0.2800f, 0.6000f, 0.0600f, 1.0200f);
        bp.ambientTint[0] = 1.2200f; bp.ambientTint[1] = 0.6200f; bp.ambientTint[2] = 0.4800f; bp.ambientFloor = 1.0500f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Soul Sand Valley", "soulsand_valley, soul_sand", 1, 0, 0.1400f, 0.5200f, 0.6800f, 0.1400f, 0.5200f, 0.6800f, 0.0000f, 3.0000f, 192.0000f, 0.0000f, 0.2200f, 0.5600f, 0.7000f, 0.2000f, 0.5000f, 0.6600f, 1.4500f, 1.0000f, 24.0000f, 0.3600f, 0.6800f, 0.7800f, 0.5000f, -0.0600f, 1.0200f);
        bp.ambientTint[0] = 0.5600f; bp.ambientTint[1] = 0.9200f; bp.ambientTint[2] = 1.1000f; bp.ambientFloor = 1.0500f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Crimson Forest", "crimson", 1, 0, 0.9000f, 0.1000f, 0.1800f, 0.9000f, 0.1000f, 0.1800f, 0.0000f, 3.0000f, 192.0000f, 0.0000f, 0.9000f, 0.1600f, 0.2200f, 0.9000f, 0.1000f, 0.1800f, 1.6500f, 1.0000f, 20.0000f, 0.8500f, 0.3500f, 0.2500f, 0.6000f, 0.0500f, 1.0300f);
        bp.ambientTint[0] = 1.2500f; bp.ambientTint[1] = 0.5200f; bp.ambientTint[2] = 0.5800f; bp.ambientFloor = 1.0500f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Warped Forest", "warped", 1, 0, 0.0800f, 0.6400f, 0.6800f, 0.0800f, 0.6400f, 0.6800f, 0.0000f, 3.0000f, 192.0000f, 0.0000f, 0.1600f, 0.6800f, 0.7200f, 0.0800f, 0.6400f, 0.6800f, 1.5500f, 1.0000f, 18.0000f, 0.3000f, 0.8200f, 0.8600f, 0.7000f, -0.0500f, 1.0300f);
        bp.ambientTint[0] = 0.5200f; bp.ambientTint[1] = 1.1200f; bp.ambientTint[2] = 1.1400f; bp.ambientFloor = 1.0500f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Basalt Deltas", "basalt", 1, 0, 0.4200f, 0.3600f, 0.4600f, 0.4200f, 0.3600f, 0.4600f, 0.0000f, 3.0000f, 192.0000f, 0.0000f, 0.4800f, 0.4200f, 0.5000f, 0.4200f, 0.3600f, 0.4600f, 1.7500f, 1.1000f, 22.0000f, 0.6000f, 0.5500f, 0.5800f, 0.5000f, -0.0200f, 0.9200f);
        bp.ambientTint[0] = 0.8800f; bp.ambientTint[1] = 0.8400f; bp.ambientTint[2] = 0.9600f; bp.ambientFloor = 1.0500f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("The End", "the_end", 2, 0, 0.0500f, 0.0200f, 0.1100f, 0.1400f, 0.0500f, 0.2400f, 0.0000f, 3.0000f, 192.0000f, 0.0000f, 0.4000f, 0.2200f, 0.6200f, 0.0320f, 0.0140f, 0.0620f, 1.1500f, 0.4000f, 16.0000f, 0.5200f, 0.3600f, 0.7800f, 0.8000f, -0.0300f, 1.0200f);
        bp.ambientTint[0] = 0.2200f; bp.ambientTint[1] = 0.1100f; bp.ambientTint[2] = 0.3400f; bp.ambientFloor = 0.0050f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
    {
        BiomeAtmosphereProfile bp = make("Deep Dark / Caves", "deep_dark, lush_caves, dripstone", 0, 0, 0.1600f, 0.3400f, 0.4200f, 0.1600f, 0.3400f, 0.4200f, 0.3500f, 5.5000f, 192.0000f, 0.2000f, 0.8200f, 0.9200f, 0.9600f, 0.1600f, 0.3800f, 0.4600f, 1.1000f, 0.6000f, 16.0000f, 0.6800f, 0.8800f, 0.9400f, 0.8500f, -0.0300f, 0.9800f);
        bp.ambientTint[0] = 0.7600f; bp.ambientTint[1] = 0.8800f; bp.ambientTint[2] = 1.0400f; bp.ambientFloor = 0.9500f;
        bp.todKeyframes[0] = { { 1.1200f, 0.9500f, 0.8600f }, { 1.1800f, 0.9200f, 0.8000f }, { 1.1400f, 0.8800f, 0.7400f }, 1.1500f, 0.9500f };
        bp.todKeyframes[1] = { { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, { 1.0000f, 1.0000f, 1.0000f }, 1.0000f, 1.0000f };
        bp.todKeyframes[2] = { { 1.1600f, 0.8800f, 0.7800f }, { 1.2200f, 0.8400f, 0.7200f }, { 1.1800f, 0.8200f, 0.6600f }, 1.1800f, 0.9500f };
        bp.todKeyframes[3] = { { 0.8600f, 0.9400f, 1.1400f }, { 0.8400f, 0.9200f, 1.1600f }, { 0.8800f, 0.9600f, 1.1500f }, 1.1000f, 1.0000f };
        v.push_back(std::move(bp));
    }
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
    v.push_back(make("Classic Cumulus", 0.4200f, 192.0000f, 6.0000f, 0.7800f, 0.2200f, 0.1400f, 0.0000f, 0.1800f, 0.5500f, 0.9500f, 1.0000f, 0.1800f, 1.0000f, 1.0000f, 1.0000f, 1.0000f, 0.2500f, 48.0000f, 8.0000f, 0.6500f, 0.7200f));
    v.push_back(make("Wispy Stratus", 0.3800f, 196.0000f, 5.0000f, 0.4500f, 0.2800f, 0.2400f, 0.8500f, 0.0600f, 0.3500f, 0.7000f, 1.1500f, 0.1600f, 1.3500f, 1.0000f, 1.0000f, 1.0000f, 0.3000f, 36.0000f, 6.0000f, 0.9000f, 0.8200f));
    v.push_back(make("Tall Puffy Tropical", 0.5200f, 190.0000f, 8.0000f, 0.8600f, 0.3200f, 0.2200f, 0.1200f, 0.3400f, 0.7500f, 1.2000f, 1.2500f, 0.2200f, 0.8500f, 1.0000f, 1.0000f, 1.0000f, 0.3200f, 56.0000f, 10.0000f, 0.4500f, 0.6800f));
    v.push_back(make("Heavy Overcast", 0.6600f, 184.0000f, 7.5000f, 0.9200f, 0.3600f, 0.1600f, 0.5500f, 0.0800f, 0.3000f, 1.3500f, 0.5500f, 0.1400f, 0.7000f, 0.9200f, 0.9400f, 0.9600f, 0.3800f, 28.0000f, 12.0000f, 0.7500f, 0.8800f));
    v.push_back(make("Sparse Desert Wisps", 0.2000f, 208.0000f, 4.0000f, 0.3200f, 0.2000f, 0.3400f, 0.9500f, 0.0500f, 0.2500f, 0.5500f, 1.3000f, 0.1500f, 1.6000f, 1.0600f, 1.0000f, 0.9200f, 0.1200f, 60.0000f, 5.0000f, 0.9500f, 0.6200f));
    return v;
}

} // namespace vanillart::core
