#include "core/SettingsStore.h"
#include "core/ShippingDefaults.inl"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace vibrantpt::core {

namespace {

std::string EscapeJsonString(const char* s) {
    std::string out;
    if (s == nullptr) return out;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p != 0u; ++p) {
        const char c = static_cast<char>(*p);
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (*p >= 0x20u) out.push_back(c);
    }
    return out;
}

std::string TrimStr(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

void ClampSettings(VibrantPtSettings& s) noexcept {
    s.dlssMode             = std::clamp(s.dlssMode, 0, 4);
    s.rtChunkDistance      = (s.rtChunkDistance == 0) ? 0 : std::clamp(s.rtChunkDistance, 8, 32);
    s.lightingPipeline     = std::clamp(s.lightingPipeline, 0, 1);
    s.worldTexelRes        = std::clamp(s.worldTexelRes, 0, 2);
    s.dlssRrPreset         = std::clamp(s.dlssRrPreset, 0, 3);
    s.reflexMode           = std::clamp(s.reflexMode, 0, 2);
    s.postAaMode           = std::clamp(s.postAaMode, 0, 2);
    s.selectionOutlineMode = std::clamp(s.selectionOutlineMode, 0, 3);
    s.skyDitherMode        = std::clamp(s.skyDitherMode, 0, 2);
    s.moonPhaseOverride    = std::clamp(s.moonPhaseOverride, -1, 7);
    s.auroraMode           = std::clamp(s.auroraMode, 0, 2);
    s.hueShiftStrength     = std::clamp(s.hueShiftStrength, 0.0f, 2.0f);
    s.giBounceChroma       = std::clamp(s.giBounceChroma, 1.0f, 2.2f);
    s.compShadowTintStr    = std::clamp(s.compShadowTintStr, 0.0f, 2.0f);
    s.shadowTermChroma     = std::clamp(s.shadowTermChroma, 0.0f, 2.0f);
    s.dualToneSpecStr      = std::clamp(s.dualToneSpecStr, 0.0f, 2.0f);
    s.todColorScriptStr    = std::clamp(s.todColorScriptStr, 0.0f, 1.5f);
    s.biomeSplitToneStr    = std::clamp(s.biomeSplitToneStr, 0.0f, 2.0f);
    s.shadowHueRampStr     = std::clamp(s.shadowHueRampStr, 0.0f, 2.0f);
    s.aerialColorPerspStr  = std::clamp(s.aerialColorPerspStr, 0.0f, 2.0f);
    s.rainDripSheenStr     = std::clamp(s.rainDripSheenStr, 0.0f, 2.0f);
    s.flipbookRippleStr    = std::clamp(s.flipbookRippleStr, 0.0f, 2.0f);
    s.causticLatticeStr    = std::clamp(s.causticLatticeStr, 0.0f, 2.0f);
    s.crystalArtStyleStr   = std::clamp(s.crystalArtStyleStr, 0.0f, 2.0f);
    s.matAwareBevelStr     = std::clamp(s.matAwareBevelStr, 0.0f, 2.0f);
    s.pixelHeatShimmerStr  = std::clamp(s.pixelHeatShimmerStr, 0.0f, 2.0f);
    s.hybridBloomCoreStr   = std::clamp(s.hybridBloomCoreStr, 0.0f, 2.0f);
    s.directLightSamples   = std::clamp(s.directLightSamples, 0, 2);
    s.volumetricQuality    = std::clamp(s.volumetricQuality, 0, 2);
    s.reflectionQuality    = std::clamp(s.reflectionQuality, 0, 2);
    s.sharcUpdateRate      = std::clamp(s.sharcUpdateRate, 0, 2);
    s.bloomQuality         = std::clamp(s.bloomQuality, 0, 2);
    s.sunBrightness        = std::clamp(s.sunBrightness, 0.25f, 2.50f);
    s.moonBrightness       = std::clamp(s.moonBrightness, 0.05f, 1.50f);
    s.giBounceStrength     = std::clamp(s.giBounceStrength, 0.0f, 2.50f);
    s.shadowSoftness       = std::clamp(s.shadowSoftness, 0.0f, 2.50f);
    s.bayerLevels          = std::clamp(s.bayerLevels, 2.0f, 63.0f);
    s.blocklightBrightness = std::clamp(s.blocklightBrightness, 0.25f, 3.00f);
    s.blocklightR          = std::clamp(s.blocklightR, 0.25f, 2.00f);
    s.blocklightG          = std::clamp(s.blocklightG, 0.25f, 2.00f);
    s.blocklightB          = std::clamp(s.blocklightB, 0.25f, 2.00f);
    for (float& g : s.groupScale) {
        g = std::clamp(g, 0.05f, 2.50f);
    }
    s.skySteps             = std::clamp(s.skySteps, 0.0f, 64.0f);
    s.skyDitherSize        = std::clamp(s.skyDitherSize, 64.0f, 640.0f);
    s.sunsetWarmth         = std::clamp(s.sunsetWarmth, 0.25f, 2.00f);
    s.cloudSss             = std::clamp(s.cloudSss, 0.0f, 2.00f);
    s.distFogStart         = std::clamp(s.distFogStart, 24.0f, 256.0f);
    s.distFogDensity       = std::clamp(s.distFogDensity, 0.0f, 2.00f);
    s.groundFogStart       = std::clamp(s.groundFogStart, 8.0f, 128.0f);
    s.groundFogDensity     = std::clamp(s.groundFogDensity, 0.0f, 1.50f);
    s.waterClarity         = std::clamp(s.waterClarity, 0.25f, 2.50f);
    s.waterReflectivity    = std::clamp(s.waterReflectivity, 0.10f, 2.00f);
    s.glassOpacity         = std::clamp(s.glassOpacity, 0.15f, 1.80f);
    s.underwaterFogDensity = std::clamp(s.underwaterFogDensity, 0.15f, 2.50f);
    s.underwaterDistortion = std::clamp(s.underwaterDistortion, 0.0f, 2.00f);
    s.generatedNormalMult  = std::clamp(s.generatedNormalMult, 0.25f, 2.50f);
    s.bloomStrength        = std::clamp(s.bloomStrength, 0.0f, 2.50f);
    s.exposurePct          = std::clamp(s.exposurePct, 0.40f, 2.00f);
    s.saturationPct        = std::clamp(s.saturationPct, 0.50f, 1.60f);
    s.debugView            = std::clamp(s.debugView, 0, 7);
    s.foliageSssStrength   = std::clamp(s.foliageSssStrength, 0.0f, 2.5f);
    s.emissiveCoreDesat    = std::clamp(s.emissiveCoreDesat, 0.0f, 1.0f);
    s.ambientFloorScale    = std::clamp(s.ambientFloorScale, 0.0f, 2.5f);
    s.volumetricSunStrength= std::clamp(s.volumetricSunStrength, 0.0f, 3.0f);
    s.volumetricBlockMist  = std::clamp(s.volumetricBlockMist, 0.0f, 2.5f);
    s.starBrightness       = std::clamp(s.starBrightness, 0.0f, 3.0f);
    s.moonGlowScale        = std::clamp(s.moonGlowScale, 0.0f, 3.0f);
    s.sunDiskScale         = std::clamp(s.sunDiskScale, 0.25f, 2.5f);
    s.cloudHorizonFade     = std::clamp(s.cloudHorizonFade, 0.25f, 2.0f);
    s.causticIntensity     = std::clamp(s.causticIntensity, 0.0f, 3.0f);
    s.underwaterCausticGain= std::clamp(s.underwaterCausticGain, 0.0f, 3.0f);
    s.waveSpeed            = std::clamp(s.waveSpeed, 0.0f, 3.0f);
    s.waveHeight           = std::clamp(s.waveHeight, 0.0f, 2.5f);
    s.snellsWindowStrength = std::clamp(s.snellsWindowStrength, 0.0f, 2.0f);
    s.waterScatterStrength = std::clamp(s.waterScatterStrength, 0.0f, 2.5f);
    s.rainWetnessStrength  = std::clamp(s.rainWetnessStrength, 0.0f, 2.5f);
    s.underwaterTintStrength=std::clamp(s.underwaterTintStrength, 0.0f, 2.0f);
    s.contrastPct          = std::clamp(s.contrastPct, 0.70f, 1.40f);
    s.agxPunch             = std::clamp(s.agxPunch, 0.50f, 1.60f);
    s.bloomThreshold       = std::clamp(s.bloomThreshold, 0.20f, 3.00f);
    s.shadowLift           = std::clamp(s.shadowLift, -0.08f, 0.08f);
    s.highlightRolloff     = std::clamp(s.highlightRolloff, 0.50f, 2.00f);
    s.vignetteStrength     = std::clamp(s.vignetteStrength, 0.00f, 0.60f);
    s.vibrance             = std::clamp(s.vibrance, -0.50f, 0.80f);
    s.lowerCurve           = std::clamp(s.lowerCurve, 0.60f, 1.50f);
    s.upperCurve           = std::clamp(s.upperCurve, 0.60f, 1.50f);
    s.colorTint            = std::clamp(s.colorTint, -0.30f, 0.30f);
    s.colorTemp            = std::clamp(s.colorTemp, -0.30f, 0.30f);
    s.highlightDesat       = std::clamp(s.highlightDesat, 0.00f, 0.80f);
    s.toneMapMode          = std::clamp(s.toneMapMode, 0, 2);
    s.cloudShadowStrength     = std::clamp(s.cloudShadowStrength, 0.0f, 1.0f);
    s.mersSssStrength         = std::clamp(s.mersSssStrength, 0.0f, 2.0f);
    s.underwaterShaftStrength = std::clamp(s.underwaterShaftStrength, 0.0f, 2.5f);
    s.aboveWaterCausticBounce = std::clamp(s.aboveWaterCausticBounce, 0.0f, 2.0f);
    s.auroraStrength          = std::clamp(s.auroraStrength, 0.0f, 2.5f);
    s.packPbrBlend             = std::clamp(s.packPbrBlend, 0.0f, 1.0f);
    s.metalReflectivityBoost   = std::clamp(s.metalReflectivityBoost, 0.5f, 1.5f);
    s.dielectricGlossBoost     = std::clamp(s.dielectricGlossBoost, 0.5f, 1.5f);
    s.generatedNormalSharpness = std::clamp(s.generatedNormalSharpness, 0.0f, 1.0f);
    s.generatedNormalCrevice   = std::clamp(s.generatedNormalCrevice, 0.0f, 1.0f);
    s.rainbowStrength          = std::clamp(s.rainbowStrength, 0.0f, 2.0f);
    s.beltOfVenusStrength      = std::clamp(s.beltOfVenusStrength, 0.0f, 2.0f);
    s.iceHaloStrength          = std::clamp(s.iceHaloStrength, 0.0f, 2.0f);
    s.cloudLightningStrength   = std::clamp(s.cloudLightningStrength, 0.0f, 2.0f);
    s.rainPuddleCoverage       = std::clamp(s.rainPuddleCoverage, 0.0f, 1.0f);
    s.rainRippleStrength       = std::clamp(s.rainRippleStrength, 0.0f, 2.0f);
    s.rainRippleSpeed          = std::clamp(s.rainRippleSpeed, 0.0f, 3.0f);
    s.snowSandSparkleStrength  = std::clamp(s.snowSandSparkleStrength, 0.0f, 2.0f);
    s.sparkleDensity           = std::clamp(s.sparkleDensity, 0.25f, 2.0f);
    s.shorelineFoamStrength    = std::clamp(s.shorelineFoamStrength, 0.0f, 2.0f);
    s.shorelineFoamWidth       = std::clamp(s.shorelineFoamWidth, 0.05f, 0.80f);
    s.waterDispersionStrength  = std::clamp(s.waterDispersionStrength, 0.0f, 2.0f);
    s.iridescenceStrength      = std::clamp(s.iridescenceStrength, 0.0f, 2.0f);
    s.purkinjeStrength         = std::clamp(s.purkinjeStrength, 0.0f, 2.0f);
    s.purkinjeThreshold        = std::clamp(s.purkinjeThreshold, 0.01f, 0.25f);
    s.heatShimmerStrength      = std::clamp(s.heatShimmerStrength, 0.0f, 2.0f);
    s.heatShimmerSpeed         = std::clamp(s.heatShimmerSpeed, 0.0f, 3.0f);
    s.starGlareStrength        = std::clamp(s.starGlareStrength, 0.0f, 2.0f);
    s.starGlareThreshold       = std::clamp(s.starGlareThreshold, 1.0f, 12.0f);
    s.valleyMistStrength       = std::isfinite(s.valleyMistStrength) ? std::clamp(s.valleyMistStrength, 0.0f, 2.5f) : 1.0f;
    s.biomePreviewOverride = std::clamp(s.biomePreviewOverride, -1, 128);
    s.cloudPreviewOverride = std::clamp(s.cloudPreviewOverride, -1, 128);
}

// Flat JSON parser for simple {"key": value, ...} objects (zero external dependencies).
bool ParseFlatJson(const std::string& content, std::unordered_map<std::string, std::string>& out) {
    size_t i = 0;
    const size_t n = content.size();
    while (i < n) {
        while (i < n && content[i] != '"') ++i;
        if (i >= n) break;
        const size_t kStart = ++i;
        while (i < n && content[i] != '"') ++i;
        if (i >= n) break;
        const std::string key = content.substr(kStart, i - kStart);
        ++i;
        while (i < n && (std::isspace(static_cast<unsigned char>(content[i])) || content[i] == ':')) ++i;
        if (i >= n) break;
        const size_t vStart = i;
        while (i < n && content[i] != ',' && content[i] != '}' && content[i] != '\r' && content[i] != '\n') ++i;
        out[key] = TrimStr(content.substr(vStart, i - vStart));
    }
    return !out.empty();
}

} // namespace

void ApplyQualityPreset(VibrantPtSettings& s, int presetIndex) noexcept {
    switch (presetIndex) {
    case 0: // RTX 3050 60fps
        s.dlssMode           = 1; // Performance
        s.dlssRrPreset       = 1; // Preset E
        s.directLightSamples = 0; // Fast (2+1)
        s.volumetricQuality  = 1; // Performance
        s.reflectionQuality  = 1; // Performance
        s.sharcUpdateRate    = 0; // 1/8
        s.bloomQuality       = 1; // Fast Dual
        break;
    case 2: // Quality
        s.dlssMode           = 2; // Balanced
        s.dlssRrPreset       = 2; // Preset F
        s.directLightSamples = 1; // Balanced (4+2)
        s.volumetricQuality  = 2; // High
        s.reflectionQuality  = 2; // High
        s.sharcUpdateRate    = 1; // 1/4
        s.bloomQuality       = 2; // Full
        break;
    case 3: // Ultra
        s.dlssMode           = 3; // Quality
        s.dlssRrPreset       = 2; // Preset F
        s.directLightSamples = 2; // Ultra (6+3)
        s.volumetricQuality  = 2; // High
        s.reflectionQuality  = 2; // High
        s.sharcUpdateRate    = 2; // 1/2
        s.bloomQuality       = 2; // Full
        break;
    default: // 1 = Balanced (Default)
        s.dlssMode           = 1; // Performance
        s.dlssRrPreset       = 1; // Preset E
        s.directLightSamples = 1; // Balanced (4+2)
        s.volumetricQuality  = 1; // Performance
        s.reflectionQuality  = 1; // Performance
        s.sharcUpdateRate    = 1; // 1/4
        s.bloomQuality       = 1; // Fast Dual
        break;
    }
}

int MatchQualityPreset(const VibrantPtSettings& s) noexcept {
    for (int p = 0; p < 4; ++p) {
        VibrantPtSettings ref = s;
        ApplyQualityPreset(ref, p);
        if (s.dlssMode == ref.dlssMode &&
            s.dlssRrPreset == ref.dlssRrPreset &&
            s.directLightSamples == ref.directLightSamples &&
            s.volumetricQuality == ref.volumetricQuality &&
            s.reflectionQuality == ref.reflectionQuality &&
            s.sharcUpdateRate == ref.sharcUpdateRate &&
            s.bloomQuality == ref.bloomQuality) {
            return p;
        }
    }
    return -1;
}

SettingsStore& SettingsStore::Instance() noexcept {
    // Immortal singleton: never runs destructor under Loader Lock on Alt-F4.
    static SettingsStore* inst = new SettingsStore();
    return *inst;
}

void SettingsStore::Initialize(const std::filesystem::path& modDirectory) {
    bool needSave = false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mInitialized) {
            return;
        }
        std::error_code ecLog;
        std::filesystem::create_directories(modDirectory / L"logs", ecLog);
        mJsonPath = modDirectory / L"logs" / L"vibrantpt_settings.json";
        if (!std::filesystem::exists(mJsonPath, ecLog) &&
            std::filesystem::exists(modDirectory / L"vibrantpt_settings.json", ecLog)) {
            std::filesystem::copy_file(modDirectory / L"vibrantpt_settings.json", mJsonPath, ecLog);
        }
        VibrantPtSettings loaded = MakeDefaultVibrantPtSettings();

        std::error_code ec;
        const bool jsonExists = std::filesystem::exists(mJsonPath, ec);
        mFirstRun.store(!jsonExists, std::memory_order_release);
        if (jsonExists) {
            LoadFromJsonFile(mJsonPath, loaded);
        } else {
            // First boot migration: import any existing overrides from RenderDragon's shaderpack.txt once.
            const std::filesystem::path legacyTxt = modDirectory.parent_path() / L"renderdragon" / L"shaderpacks" / L"shaderpack.txt";
            if (std::filesystem::exists(legacyTxt, ec)) {
                ImportLegacyShaderpackTxt(legacyTxt, loaded);
            }
        }

        ClampSettings(loaded);
        mSettings    = loaded;
        mInitialized = true;
        mRevision.fetch_add(1ull, std::memory_order_release);
        needSave = !jsonExists;
    }
    if (needSave) {
        Save();
    }
}

VibrantPtSettings SettingsStore::Snapshot() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mSettings;
}

void SettingsStore::Update(const VibrantPtSettings& next, bool persistToDisk) {
    VibrantPtSettings clamped = next;
    ClampSettings(clamped);
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mSettings = clamped;
        mStripVanillaVertexAO.store(mSettings.stripVanillaVertexAO, std::memory_order_relaxed);
    }
    mRevision.fetch_add(1ull, std::memory_order_release);
    if (persistToDisk) {
        Save();
    }
}

void SettingsStore::ResetDefaults(bool persistToDisk) {
    Update(MakeDefaultVibrantPtSettings(), persistToDisk);
}

bool SettingsStore::Save() const {
    VibrantPtSettings s{};
    std::filesystem::path path;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mJsonPath.empty()) {
            return false;
        }
        s    = mSettings;
        path = mJsonPath;
    }
    std::error_code ec;
    const std::filesystem::path tmp = path.wstring() + L".tmp." + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream out(tmp, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!out.is_open()) {
            return false;
        }
        auto bStr = [](bool v) { return v ? "true" : "false"; };
        out << "{\n";
        out << "  \"enableDlssRr\": " << bStr(s.enableDlssRr) << ",\n";
        out << "  \"lightingPipeline\": " << s.lightingPipeline << ",\n";
        out << "  \"worldTexelRes\": " << s.worldTexelRes << ",\n";
        out << "  \"enableRtDlssSr\": " << bStr(s.enableRtDlssSr) << ",\n";
        out << "  \"worldTexelSmooth\": " << bStr(s.worldTexelSmooth) << ",\n";
        out << "  \"dlssMode\": " << s.dlssMode << ",\n";
        out << "  \"dlssRrPreset\": " << s.dlssRrPreset << ",\n";
        out << "  \"reflexMode\": " << s.reflexMode << ",\n";
        out << "  \"postAaMode\": " << s.postAaMode << ",\n";
        out << "  \"subpixelUnpackJitter\": " << bStr(s.subpixelUnpackJitter) << ",\n";
        out << "  \"selectionOutlineMode\": " << s.selectionOutlineMode << ",\n";
        out << "  \"skyDitherMode\": " << s.skyDitherMode << ",\n";
        out << "  \"moonPhaseOverride\": " << s.moonPhaseOverride << ",\n";
        out << "  \"auroraMode\": " << s.auroraMode << ",\n";
        out << "  \"enableHueShift\": " << bStr(s.enableHueShift) << ",\n";
        out << "  \"hueShiftStrength\": " << s.hueShiftStrength << ",\n";
        out << "  \"enableHyperChromaGi\": " << bStr(s.enableHyperChromaGi) << ",\n";
        out << "  \"giBounceChroma\": " << s.giBounceChroma << ",\n";
        out << "  \"enableCompShadowTint\": " << bStr(s.enableCompShadowTint) << ",\n";
        out << "  \"compShadowTintStr\": " << s.compShadowTintStr << ",\n";
        out << "  \"enableShadowTerm\": " << bStr(s.enableShadowTerm) << ",\n";
        out << "  \"shadowTermChroma\": " << s.shadowTermChroma << ",\n";
        out << "  \"enableDualToneSpec\": " << bStr(s.enableDualToneSpec) << ",\n";
        out << "  \"dualToneSpecStr\": " << s.dualToneSpecStr << ",\n";
        out << "  \"enableTodColorScript\": " << bStr(s.enableTodColorScript) << ",\n";
        out << "  \"todColorScriptStr\": " << s.todColorScriptStr << ",\n";
        out << "  \"enableBiomeSplitTone\": " << bStr(s.enableBiomeSplitTone) << ",\n";
        out << "  \"biomeSplitToneStr\": " << s.biomeSplitToneStr << ",\n";
        out << "  \"enableShadowHueRamp\": " << bStr(s.enableShadowHueRamp) << ",\n";
        out << "  \"shadowHueRampStr\": " << s.shadowHueRampStr << ",\n";
        out << "  \"enableAerialPersp\": " << bStr(s.enableAerialPersp) << ",\n";
        out << "  \"aerialColorPerspStr\": " << s.aerialColorPerspStr << ",\n";
        out << "  \"enableRainDripSheen\": " << bStr(s.enableRainDripSheen) << ",\n";
        out << "  \"rainDripSheenStr\": " << s.rainDripSheenStr << ",\n";
        out << "  \"enableFlipbookRipples\": " << bStr(s.enableFlipbookRipples) << ",\n";
        out << "  \"flipbookRippleStr\": " << s.flipbookRippleStr << ",\n";
        out << "  \"enableCausticLattice\": " << bStr(s.enableCausticLattice) << ",\n";
        out << "  \"causticLatticeStr\": " << s.causticLatticeStr << ",\n";
        out << "  \"enableCrystalArtStyle\": " << bStr(s.enableCrystalArtStyle) << ",\n";
        out << "  \"crystalArtStyleStr\": " << s.crystalArtStyleStr << ",\n";
        out << "  \"enableMatAwareBevels\": " << bStr(s.enableMatAwareBevels) << ",\n";
        out << "  \"matAwareBevelStr\": " << s.matAwareBevelStr << ",\n";
        out << "  \"enablePixelHeatShimmer\": " << bStr(s.enablePixelHeatShimmer) << ",\n";
        out << "  \"pixelHeatShimmerStr\": " << s.pixelHeatShimmerStr << ",\n";
        out << "  \"enableHybridBloom\": " << bStr(s.enableHybridBloom) << ",\n";
        out << "  \"hybridBloomCoreStr\": " << s.hybridBloomCoreStr << ",\n";
        out << "  \"halfRateGi\": " << bStr(s.halfRateGi) << ",\n";
        out << "  \"directLightSamples\": " << s.directLightSamples << ",\n";
        out << "  \"volumetricQuality\": " << s.volumetricQuality << ",\n";
        out << "  \"reflectionQuality\": " << s.reflectionQuality << ",\n";
        out << "  \"sharcUpdateRate\": " << s.sharcUpdateRate << ",\n";
        out << "  \"bloomQuality\": " << s.bloomQuality << ",\n";
        out << "  \"entityMotionVectors\": " << bStr(s.entityMotionVectors) << ",\n";
        out << "  \"gpuActorShadows\": " << bStr(s.gpuActorShadows) << ",\n";
        out << "  \"entitySelfShadow\": " << bStr(s.entitySelfShadow) << ",\n";
        out << "  \"skipNativeVolumetrics\": " << bStr(s.skipNativeVolumetrics) << ",\n";
        out << "  \"skipDuplicateWaterPrepass\": " << bStr(s.skipDuplicateWaterPrepass) << ",\n";
        out << "  \"stripVanillaVertexAO\": " << bStr(s.stripVanillaVertexAO) << ",\n";
        out << "  \"skipNativeShadows\": " << bStr(s.skipNativeShadows) << ",\n";
        out << "  \"unlockVsync\": " << bStr(s.unlockVsync) << ",\n";
        out << "  \"maxFrameLatency\": " << s.maxFrameLatency << ",\n";
        out << "  \"rtChunkDistance\": " << s.rtChunkDistance << ",\n";
        out << "  \"simulate4GbVram\": " << bStr(s.simulate4GbVram) << ",\n";
        out << "  \"sunBrightness\": " << s.sunBrightness << ",\n";
        out << "  \"moonBrightness\": " << s.moonBrightness << ",\n";
        out << "  \"giBounceStrength\": " << s.giBounceStrength << ",\n";
        out << "  \"tintedShadows\": " << bStr(s.tintedShadows) << ",\n";
        out << "  \"shadowSoftness\": " << s.shadowSoftness << ",\n";
        out << "  \"bayerCrush\": " << bStr(s.bayerCrush) << ",\n";
        out << "  \"preDlssShadowSnap\": " << bStr(s.preDlssShadowSnap) << ",\n";
        out << "  \"bayerLevels\": " << s.bayerLevels << ",\n";
        out << "  \"blocklightBrightness\": " << s.blocklightBrightness << ",\n";
        out << "  \"blocklightR\": " << s.blocklightR << ",\n";
        out << "  \"blocklightG\": " << s.blocklightG << ",\n";
        out << "  \"blocklightB\": " << s.blocklightB << ",\n";
        out << "  \"groupScale0\": " << s.groupScale[0] << ",\n";
        out << "  \"groupScale1\": " << s.groupScale[1] << ",\n";
        out << "  \"groupScale2\": " << s.groupScale[2] << ",\n";
        out << "  \"groupScale3\": " << s.groupScale[3] << ",\n";
        out << "  \"groupScale4\": " << s.groupScale[4] << ",\n";
        out << "  \"groupScale5\": " << s.groupScale[5] << ",\n";
        out << "  \"skySteps\": " << s.skySteps << ",\n";
        out << "  \"skyDitherSize\": " << s.skyDitherSize << ",\n";
        out << "  \"sunsetWarmth\": " << s.sunsetWarmth << ",\n";
        out << "  \"cloudSss\": " << s.cloudSss << ",\n";
        out << "  \"distanceFog\": " << bStr(s.distanceFog) << ",\n";
        out << "  \"distFogStart\": " << s.distFogStart << ",\n";
        out << "  \"distFogDensity\": " << s.distFogDensity << ",\n";
        out << "  \"groundFog\": " << bStr(s.groundFog) << ",\n";
        out << "  \"groundFogStart\": " << s.groundFogStart << ",\n";
        out << "  \"groundFogDensity\": " << s.groundFogDensity << ",\n";
        out << "  \"waterClarity\": " << s.waterClarity << ",\n";
        out << "  \"waterReflectivity\": " << s.waterReflectivity << ",\n";
        out << "  \"glassOpacity\": " << s.glassOpacity << ",\n";
        out << "  \"enableUnderwaterFx\": " << bStr(s.enableUnderwaterFx) << ",\n";
        out << "  \"underwaterFogDensity\": " << s.underwaterFogDensity << ",\n";
        out << "  \"underwaterDistortion\": " << s.underwaterDistortion << ",\n";
        out << "  \"enablePostDlssSnap\": " << bStr(s.enablePostDlssSnap) << ",\n";
        out << "  \"enableGeneratedNormals\": " << bStr(s.enableGeneratedNormals) << ",\n";
        out << "  \"generatedNormalMult\": " << s.generatedNormalMult << ",\n";
        out << "  \"enableBloom\": " << bStr(s.enableBloom) << ",\n";
        out << "  \"bloomStrength\": " << s.bloomStrength << ",\n";
        out << "  \"exposurePct\": " << s.exposurePct << ",\n";
        out << "  \"saturationPct\": " << s.saturationPct << ",\n";
        out << "  \"showVersionBadge\": " << bStr(s.showVersionBadge) << ",\n";
        out << "  \"renderType\": " << s.renderType << ",\n";
        out << "  \"activeStylePack\": \"" << EscapeJsonString(s.activeStylePack) << "\",\n";
        out << "  \"debugView\": " << s.debugView << ",\n";
        out << "  \"foliageSssStrength\": " << s.foliageSssStrength << ",\n";
        out << "  \"emissiveCoreDesat\": " << s.emissiveCoreDesat << ",\n";
        out << "  \"ambientFloorScale\": " << s.ambientFloorScale << ",\n";
        out << "  \"volumetricSunStrength\": " << s.volumetricSunStrength << ",\n";
        out << "  \"volumetricBlockMist\": " << s.volumetricBlockMist << ",\n";
        out << "  \"starBrightness\": " << s.starBrightness << ",\n";
        out << "  \"moonGlowScale\": " << s.moonGlowScale << ",\n";
        out << "  \"sunDiskScale\": " << s.sunDiskScale << ",\n";
        out << "  \"cloudHorizonFade\": " << s.cloudHorizonFade << ",\n";
        out << "  \"causticIntensity\": " << s.causticIntensity << ",\n";
        out << "  \"underwaterCausticGain\": " << s.underwaterCausticGain << ",\n";
        out << "  \"waveSpeed\": " << s.waveSpeed << ",\n";
        out << "  \"waveHeight\": " << s.waveHeight << ",\n";
        out << "  \"snellsWindowStrength\": " << s.snellsWindowStrength << ",\n";
        out << "  \"waterScatterStrength\": " << s.waterScatterStrength << ",\n";
        out << "  \"rainWetnessStrength\": " << s.rainWetnessStrength << ",\n";
        out << "  \"underwaterTintStrength\": " << s.underwaterTintStrength << ",\n";
        out << "  \"contrastPct\": " << s.contrastPct << ",\n";
        out << "  \"agxPunch\": " << s.agxPunch << ",\n";
        out << "  \"bloomThreshold\": " << s.bloomThreshold << ",\n";
        out << "  \"shadowLift\": " << s.shadowLift << ",\n";
        out << "  \"highlightRolloff\": " << s.highlightRolloff << ",\n";
        out << "  \"vignetteStrength\": " << s.vignetteStrength << ",\n";
        out << "  \"vibrance\": " << s.vibrance << ",\n";
        out << "  \"lowerCurve\": " << s.lowerCurve << ",\n";
        out << "  \"upperCurve\": " << s.upperCurve << ",\n";
        out << "  \"colorTint\": " << s.colorTint << ",\n";
        out << "  \"colorTemp\": " << s.colorTemp << ",\n";
        out << "  \"highlightDesat\": " << s.highlightDesat << ",\n";
        out << "  \"toneMapMode\": " << s.toneMapMode << ",\n";
        out << "  \"enableEndLightFlash\": " << bStr(s.enableEndLightFlash) << ",\n";
        out << "  \"cloudShadowStrength\": " << s.cloudShadowStrength << ",\n";
        out << "  \"mersSssStrength\": " << s.mersSssStrength << ",\n";
        out << "  \"underwaterShaftStrength\": " << s.underwaterShaftStrength << ",\n";
        out << "  \"aboveWaterCausticBounce\": " << s.aboveWaterCausticBounce << ",\n";
        out << "  \"enableTodBiomeKeyframes\": " << bStr(s.enableTodBiomeKeyframes) << ",\n";
        out << "  \"auroraStrength\": " << s.auroraStrength << ",\n";
        out << "  \"packPbrBlend\": " << s.packPbrBlend << ",\n";
        out << "  \"metalReflectivityBoost\": " << s.metalReflectivityBoost << ",\n";
        out << "  \"dielectricGlossBoost\": " << s.dielectricGlossBoost << ",\n";
        out << "  \"generatedNormalSharpness\": " << s.generatedNormalSharpness << ",\n";
        out << "  \"generatedNormalCrevice\": " << s.generatedNormalCrevice << ",\n";
        out << "  \"rainbowStrength\": " << s.rainbowStrength << ",\n";
        out << "  \"beltOfVenusStrength\": " << s.beltOfVenusStrength << ",\n";
        out << "  \"iceHaloStrength\": " << s.iceHaloStrength << ",\n";
        out << "  \"cloudLightningStrength\": " << s.cloudLightningStrength << ",\n";
        out << "  \"rainPuddleCoverage\": " << s.rainPuddleCoverage << ",\n";
        out << "  \"rainRippleStrength\": " << s.rainRippleStrength << ",\n";
        out << "  \"rainRippleSpeed\": " << s.rainRippleSpeed << ",\n";
        out << "  \"snowSandSparkleStrength\": " << s.snowSandSparkleStrength << ",\n";
        out << "  \"sparkleDensity\": " << s.sparkleDensity << ",\n";
        out << "  \"shorelineFoamStrength\": " << s.shorelineFoamStrength << ",\n";
        out << "  \"shorelineFoamWidth\": " << s.shorelineFoamWidth << ",\n";
        out << "  \"waterDispersionStrength\": " << s.waterDispersionStrength << ",\n";
        out << "  \"iridescenceStrength\": " << s.iridescenceStrength << ",\n";
        out << "  \"purkinjeStrength\": " << s.purkinjeStrength << ",\n";
        out << "  \"purkinjeThreshold\": " << s.purkinjeThreshold << ",\n";
        out << "  \"heatShimmerStrength\": " << s.heatShimmerStrength << ",\n";
        out << "  \"heatShimmerSpeed\": " << s.heatShimmerSpeed << ",\n";
        out << "  \"starGlareStrength\": " << s.starGlareStrength << ",\n";
        out << "  \"starGlareThreshold\": " << s.starGlareThreshold << ",\n";
        out << "  \"lodEdgeDecontaminate\": " << bStr(s.lodEdgeDecontaminate) << ",\n";
        out << "  \"enablePhysicalAtmosphere\": " << bStr(s.enablePhysicalAtmosphere) << ",\n";
        out << "  \"enableValleyMist\": " << bStr(s.enableValleyMist) << ",\n";
        out << "  \"valleyMistStrength\": " << s.valleyMistStrength << ",\n";
        out << "  \"enableAlpenglow\": " << bStr(s.enableAlpenglow) << ",\n";
        out << "  \"enableCloudShadows\": " << bStr(s.enableCloudShadows) << ",\n";
        out << "  \"enableLodGodrays\": " << bStr(s.enableLodGodrays) << ",\n";
        out << "  \"enableLodWaterReflections\": " << bStr(s.enableLodWaterReflections) << ",\n";
        out << "  \"enableDistantTerrainShadowsOnNative\": " << bStr(s.enableDistantTerrainShadowsOnNative) << "\n";
        out << "}\n";
        out.flush();
        if (!out.good()) {
            out.close();
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

std::string SettingsStore::SettingsPathUtf8() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mJsonPath.string();
}

void SettingsStore::UpdateTelemetry(const TelemetrySnapshot& snap) noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    mTelemetry = snap;
}

void SettingsStore::SetBiomeTelemetry(std::string_view biomeName, int dimId, float rain, float thunder) noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    const std::string_view src = biomeName.empty() ? std::string_view("unknown") : biomeName;
    const size_t n = std::min<size_t>(src.size(), sizeof(mBiomeName) - 1u);
    std::memcpy(mBiomeName, src.data(), n);
    mBiomeName[n] = '\0';
    mDimensionId  = dimId;
    mRainLevel    = rain;
    mThunderLevel = thunder;
}

TelemetrySnapshot SettingsStore::Telemetry() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    TelemetrySnapshot out = mTelemetry;
    std::memcpy(out.activeBiomeName, mBiomeName, sizeof(out.activeBiomeName));
    out.activeDimensionId  = mDimensionId;
    out.activeRainLevel    = mRainLevel;
    out.activeThunderLevel = mThunderLevel;
    return out;
}

bool SettingsStore::LoadFromJsonFile(const std::filesystem::path& path, VibrantPtSettings& out) const {
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::unordered_map<std::string, std::string> kv;
    if (!ParseFlatJson(ss.str(), kv)) {
        return false;
    }
    auto getBool = [&](const char* k, bool& dst) {
        auto it = kv.find(k);
        if (it != kv.end()) dst = (it->second == "true" || it->second == "1");
    };
    auto getInt = [&](const char* k, int& dst) {
        auto it = kv.find(k);
        if (it != kv.end()) {
            char* endP = nullptr;
            const long v = std::strtol(it->second.c_str(), &endP, 10);
            if (endP != it->second.c_str()) dst = static_cast<int>(v);
        }
    };
    auto getFloat = [&](const char* k, float& dst) {
        auto it = kv.find(k);
        if (it != kv.end()) {
            char* endP = nullptr;
            const float v = std::strtof(it->second.c_str(), &endP);
            if (endP != it->second.c_str() && std::isfinite(v)) {
                dst = v;
            }
        }
    };

    getBool("enableDlssRr", out.enableDlssRr);
    getInt("lightingPipeline", out.lightingPipeline);
    getInt("worldTexelRes", out.worldTexelRes);
    getBool("enableRtDlssSr", out.enableRtDlssSr);
    getBool("worldTexelSmooth", out.worldTexelSmooth);
    getInt("dlssMode", out.dlssMode);
    getInt("dlssRrPreset", out.dlssRrPreset);
    getInt("reflexMode", out.reflexMode);
    getInt("postAaMode", out.postAaMode);
    getBool("subpixelUnpackJitter", out.subpixelUnpackJitter);
    getInt("selectionOutlineMode", out.selectionOutlineMode);
    getInt("skyDitherMode", out.skyDitherMode);
    getInt("moonPhaseOverride", out.moonPhaseOverride);
    getInt("auroraMode", out.auroraMode);
    getBool("enableHueShift", out.enableHueShift);
    getFloat("hueShiftStrength", out.hueShiftStrength);
    getBool("enableHyperChromaGi", out.enableHyperChromaGi); getFloat("giBounceChroma", out.giBounceChroma);
    getBool("enableCompShadowTint", out.enableCompShadowTint); getFloat("compShadowTintStr", out.compShadowTintStr);
    getBool("enableShadowTerm", out.enableShadowTerm); getFloat("shadowTermChroma", out.shadowTermChroma);
    getBool("enableDualToneSpec", out.enableDualToneSpec); getFloat("dualToneSpecStr", out.dualToneSpecStr);
    getBool("enableTodColorScript", out.enableTodColorScript); getFloat("todColorScriptStr", out.todColorScriptStr);
    getBool("enableBiomeSplitTone", out.enableBiomeSplitTone); getFloat("biomeSplitToneStr", out.biomeSplitToneStr);
    getBool("enableShadowHueRamp", out.enableShadowHueRamp); getFloat("shadowHueRampStr", out.shadowHueRampStr);
    getBool("enableAerialPersp", out.enableAerialPersp); getFloat("aerialColorPerspStr", out.aerialColorPerspStr);
    getBool("enableRainDripSheen", out.enableRainDripSheen); getFloat("rainDripSheenStr", out.rainDripSheenStr);
    getBool("enableFlipbookRipples", out.enableFlipbookRipples); getFloat("flipbookRippleStr", out.flipbookRippleStr);
    getBool("enableCausticLattice", out.enableCausticLattice); getFloat("causticLatticeStr", out.causticLatticeStr);
    getBool("enableCrystalArtStyle", out.enableCrystalArtStyle); getFloat("crystalArtStyleStr", out.crystalArtStyleStr);
    getBool("enableMatAwareBevels", out.enableMatAwareBevels); getFloat("matAwareBevelStr", out.matAwareBevelStr);
    getBool("enablePixelHeatShimmer", out.enablePixelHeatShimmer); getFloat("pixelHeatShimmerStr", out.pixelHeatShimmerStr);
    getBool("enableHybridBloom", out.enableHybridBloom); getFloat("hybridBloomCoreStr", out.hybridBloomCoreStr);
    getBool("halfRateGi", out.halfRateGi);
    getInt("directLightSamples", out.directLightSamples);
    getInt("volumetricQuality", out.volumetricQuality);
    getInt("reflectionQuality", out.reflectionQuality);
    getInt("sharcUpdateRate", out.sharcUpdateRate);
    getInt("bloomQuality", out.bloomQuality);
    getBool("entityMotionVectors", out.entityMotionVectors);
    getBool("gpuActorShadows", out.gpuActorShadows);
    getBool("entitySelfShadow", out.entitySelfShadow);
    getBool("skipNativeVolumetrics", out.skipNativeVolumetrics);
    getBool("skipDuplicateWaterPrepass", out.skipDuplicateWaterPrepass);
    getBool("stripVanillaVertexAO", out.stripVanillaVertexAO);
    getBool("skipNativeShadows", out.skipNativeShadows);
    getBool("unlockVsync", out.unlockVsync);
    getInt("maxFrameLatency", out.maxFrameLatency); out.maxFrameLatency = std::clamp(out.maxFrameLatency, 1, 3);
    getInt("rtChunkDistance", out.rtChunkDistance);
    getBool("simulate4GbVram", out.simulate4GbVram);
    getFloat("sunBrightness", out.sunBrightness);
    getFloat("moonBrightness", out.moonBrightness);
    getFloat("giBounceStrength", out.giBounceStrength);
    getBool("tintedShadows", out.tintedShadows);
    getFloat("shadowSoftness", out.shadowSoftness);
    getBool("bayerCrush", out.bayerCrush);
    getBool("preDlssShadowSnap", out.preDlssShadowSnap);
    getFloat("bayerLevels", out.bayerLevels);
    getFloat("blocklightBrightness", out.blocklightBrightness);
    getFloat("blocklightR", out.blocklightR);
    getFloat("blocklightG", out.blocklightG);
    getFloat("blocklightB", out.blocklightB);
    getFloat("groupScale0", out.groupScale[0]);
    getFloat("groupScale1", out.groupScale[1]);
    getFloat("groupScale2", out.groupScale[2]);
    getFloat("groupScale3", out.groupScale[3]);
    getFloat("groupScale4", out.groupScale[4]);
    getFloat("groupScale5", out.groupScale[5]);
    getFloat("skySteps", out.skySteps);
    getFloat("skyDitherSize", out.skyDitherSize);
    getFloat("sunsetWarmth", out.sunsetWarmth);
    getFloat("cloudSss", out.cloudSss);
    getBool("distanceFog", out.distanceFog);
    getFloat("distFogStart", out.distFogStart);
    getFloat("distFogDensity", out.distFogDensity);
    getBool("groundFog", out.groundFog);
    getFloat("groundFogStart", out.groundFogStart);
    getFloat("groundFogDensity", out.groundFogDensity);
    getFloat("waterClarity", out.waterClarity);
    getFloat("waterReflectivity", out.waterReflectivity);
    getFloat("glassOpacity", out.glassOpacity);
    getBool("enableUnderwaterFx", out.enableUnderwaterFx);
    getFloat("underwaterFogDensity", out.underwaterFogDensity);
    getFloat("underwaterDistortion", out.underwaterDistortion);
    getBool("enablePostDlssSnap", out.enablePostDlssSnap);
    getBool("enableGeneratedNormals", out.enableGeneratedNormals);
    getFloat("generatedNormalMult", out.generatedNormalMult);
    getBool("enableBloom", out.enableBloom);
    getFloat("bloomStrength", out.bloomStrength);
    getFloat("exposurePct", out.exposurePct);
    getFloat("saturationPct", out.saturationPct);
    getBool("showVersionBadge", out.showVersionBadge);
    getInt("debugView", out.debugView);
    getInt("renderType", out.renderType);
    if (auto it = kv.find("activeStylePack"); it != kv.end() && !it->second.empty()) {
        std::snprintf(out.activeStylePack, sizeof(out.activeStylePack), "%s", it->second.c_str());
    } else {
        std::snprintf(out.activeStylePack, sizeof(out.activeStylePack), "%s", (out.renderType == 0) ? "dithertracer" : "vibrantpt_core");
    }
    getFloat("foliageSssStrength", out.foliageSssStrength);
    getFloat("emissiveCoreDesat", out.emissiveCoreDesat);
    getFloat("ambientFloorScale", out.ambientFloorScale);
    getFloat("volumetricSunStrength", out.volumetricSunStrength);
    getFloat("volumetricBlockMist", out.volumetricBlockMist);
    getFloat("starBrightness", out.starBrightness);
    getFloat("moonGlowScale", out.moonGlowScale);
    getFloat("sunDiskScale", out.sunDiskScale);
    getFloat("cloudHorizonFade", out.cloudHorizonFade);
    getFloat("causticIntensity", out.causticIntensity);
    getFloat("underwaterCausticGain", out.underwaterCausticGain);
    getFloat("waveSpeed", out.waveSpeed);
    getFloat("waveHeight", out.waveHeight);
    getFloat("snellsWindowStrength", out.snellsWindowStrength);
    getFloat("waterScatterStrength", out.waterScatterStrength);
    getFloat("rainWetnessStrength", out.rainWetnessStrength);
    getFloat("underwaterTintStrength", out.underwaterTintStrength);
    getFloat("contrastPct", out.contrastPct);
    getFloat("agxPunch", out.agxPunch);
    getFloat("bloomThreshold", out.bloomThreshold);
    getFloat("shadowLift", out.shadowLift);
    getFloat("highlightRolloff", out.highlightRolloff);
    getFloat("vignetteStrength", out.vignetteStrength);
    getFloat("vibrance", out.vibrance);
    getFloat("lowerCurve", out.lowerCurve);
    getFloat("upperCurve", out.upperCurve);
    getFloat("colorTint", out.colorTint);
    getFloat("colorTemp", out.colorTemp);
    getFloat("highlightDesat", out.highlightDesat);
    getInt("toneMapMode", out.toneMapMode);
    getBool("enableEndLightFlash", out.enableEndLightFlash);
    getFloat("cloudShadowStrength", out.cloudShadowStrength);
    getFloat("mersSssStrength", out.mersSssStrength);
    getFloat("underwaterShaftStrength", out.underwaterShaftStrength);
    getFloat("aboveWaterCausticBounce", out.aboveWaterCausticBounce);
    getBool("enableTodBiomeKeyframes", out.enableTodBiomeKeyframes);
    getFloat("auroraStrength", out.auroraStrength);
    getFloat("packPbrBlend", out.packPbrBlend);
    getFloat("metalReflectivityBoost", out.metalReflectivityBoost);
    getFloat("dielectricGlossBoost", out.dielectricGlossBoost);
    getFloat("generatedNormalSharpness", out.generatedNormalSharpness);
    getFloat("generatedNormalCrevice", out.generatedNormalCrevice);
    getFloat("rainbowStrength", out.rainbowStrength);
    getFloat("beltOfVenusStrength", out.beltOfVenusStrength);
    getFloat("iceHaloStrength", out.iceHaloStrength);
    getFloat("cloudLightningStrength", out.cloudLightningStrength);
    getFloat("rainPuddleCoverage", out.rainPuddleCoverage);
    getFloat("rainRippleStrength", out.rainRippleStrength);
    getFloat("rainRippleSpeed", out.rainRippleSpeed);
    getFloat("snowSandSparkleStrength", out.snowSandSparkleStrength);
    getFloat("sparkleDensity", out.sparkleDensity);
    getFloat("shorelineFoamStrength", out.shorelineFoamStrength);
    getFloat("shorelineFoamWidth", out.shorelineFoamWidth);
    getFloat("waterDispersionStrength", out.waterDispersionStrength);
    getFloat("iridescenceStrength", out.iridescenceStrength);
    getFloat("purkinjeStrength", out.purkinjeStrength);
    getFloat("purkinjeThreshold", out.purkinjeThreshold);
    getFloat("heatShimmerStrength", out.heatShimmerStrength);
    getFloat("heatShimmerSpeed", out.heatShimmerSpeed);
    getFloat("starGlareStrength", out.starGlareStrength);
    getFloat("starGlareThreshold", out.starGlareThreshold);
    getBool("lodEdgeDecontaminate", out.lodEdgeDecontaminate);
    getBool("enablePhysicalAtmosphere", out.enablePhysicalAtmosphere);
    getBool("enableValleyMist", out.enableValleyMist);
    getFloat("valleyMistStrength", out.valleyMistStrength);
    getBool("enableAlpenglow", out.enableAlpenglow);
    getBool("enableCloudShadows", out.enableCloudShadows);
    getBool("enableLodGodrays", out.enableLodGodrays);
    getBool("enableLodWaterReflections", out.enableLodWaterReflections);
    getBool("enableDistantTerrainShadowsOnNative", out.enableDistantTerrainShadowsOnNative);
    return true;
}

bool SettingsStore::ImportLegacyShaderpackTxt(const std::filesystem::path& path, VibrantPtSettings& out) const {
    std::ifstream in(path);
    if (!in.is_open()) {
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = TrimStr(line.substr(0, eq));
        const int v         = std::atoi(TrimStr(line.substr(eq + 1)).c_str());
        if (k == "DLSS_MODE")                  out.dlssMode = v;
        else if (k == "ENABLE_DLSS_RR")        out.enableDlssRr = (v != 0);
        else if (k == "DLSS_RR_PRESET")        out.dlssRrPreset = v;
        else if (k == "REFLEX_MODE")           out.reflexMode = v;
        else if (k == "HALF_RATE_GI")          out.halfRateGi = (v != 0);
        else if (k == "UNLOCK_VSYNC")          out.unlockVsync = (v != 0);
        else if (k == "DIRECT_LIGHT_SAMPLES")  out.directLightSamples = v;
        else if (k == "VOLUMETRIC_QUALITY")    out.volumetricQuality = v;
        else if (k == "REFLECTION_QUALITY")    out.reflectionQuality = v;
        else if (k == "SHARC_UPDATE_RATE")     out.sharcUpdateRate = v;
        else if (k == "BLOOM_QUALITY")         out.bloomQuality = v;
        else if (k == "ENTITY_MOTION_VECTORS") out.entityMotionVectors = (v != 0);
        else if (k == "BAYER_CRUSH")           out.bayerCrush = (v != 0);
        else if (k == "BAYER_LEVELS")          out.bayerLevels = static_cast<float>(std::max(v - 1, 2));
        else if (k == "TINTED_SHADOWS")        out.tintedShadows = (v != 0);
        else if (k == "SHADOW_SOFTNESS")       out.shadowSoftness = v * 0.01f;
        else if (k == "SUN_BRIGHTNESS")        out.sunBrightness = v * 0.01f;
        else if (k == "MOON_BRIGHTNESS")       out.moonBrightness = v * 0.01f;
        else if (k == "GI_BOUNCE_STRENGTH")    out.giBounceStrength = v * 0.01f;
        else if (k == "BLOCKLIGHT_BRIGHTNESS") out.blocklightBrightness = v * 0.01f;
        else if (k == "BLOCKLIGHT_R")          out.blocklightR = v * 0.01f;
        else if (k == "BLOCKLIGHT_G")          out.blocklightG = v * 0.01f;
        else if (k == "BLOCKLIGHT_B")          out.blocklightB = v * 0.01f;
        else if (k == "BL_TORCH_LANTERN")      out.groupScale[0] = v * 0.01f;
        else if (k == "BL_SEA_GLOWSTONE")      out.groupScale[1] = v * 0.01f;
        else if (k == "BL_SOUL")               out.groupScale[2] = v * 0.01f;
        else if (k == "BL_LAVA_MAGMA")         out.groupScale[3] = v * 0.01f;
        else if (k == "BL_REDSTONE")           out.groupScale[4] = v * 0.01f;
        else if (k == "BL_FIREFLY_SUBTLE")     out.groupScale[5] = v * 0.01f;
        else if (k == "SKY_BIT_CRUSH")         out.skySteps = static_cast<float>(v);
        else if (k == "SKY_DITHER_SIZE")       out.skyDitherSize = static_cast<float>(v);
        else if (k == "SUNSET_WARMTH")         out.sunsetWarmth = v * 0.01f;
        else if (k == "CLOUD_SSS_STRENGTH")    out.cloudSss = v * 0.01f;
        else if (k == "ENABLE_DISTANCE_FOG")   out.distanceFog = (v != 0);
        else if (k == "DIST_FOG_START")        out.distFogStart = static_cast<float>(v);
        else if (k == "DIST_FOG_DENSITY")      out.distFogDensity = v * 0.01f;
        else if (k == "ENABLE_GROUND_FOG")     out.groundFog = (v != 0);
        else if (k == "GROUND_FOG_START")      out.groundFogStart = static_cast<float>(v);
        else if (k == "GROUND_FOG_DENSITY")    out.groundFogDensity = v * 0.01f;
        else if (k == "WATER_CLARITY")         out.waterClarity = v * 0.01f;
        else if (k == "WATER_REFLECTIVITY")    out.waterReflectivity = v * 0.01f;
        else if (k == "GLASS_OPACITY")         out.glassOpacity = v * 0.01f;
        else if (k == "ENABLE_UNDERWATER_FX")  out.enableUnderwaterFx = (v != 0);
        else if (k == "UNDERWATER_FOG_DENSITY")out.underwaterFogDensity = v * 0.01f;
        else if (k == "UNDERWATER_DISTORTION") out.underwaterDistortion = v * 0.01f;
        else if (k == "GENERATED_NORMALS")     out.enableGeneratedNormals = (v != 0);
        else if (k == "GENERATED_NORMAL_MULT") out.generatedNormalMult = v * 0.01f;
        else if (k == "ENABLE_BLOOM")          out.enableBloom = (v != 0);
        else if (k == "BLOOM_STRENGTH")        out.bloomStrength = v * 0.01f;
        else if (k == "EXPOSURE_PCT")          out.exposurePct = v * 0.01f;
        else if (k == "SATURATION_PCT")        out.saturationPct = v * 0.01f;
        else if (k == "DEBUG_VIEW")            out.debugView = v;
    }
    return true;
}

void SettingsStore::ApplyLowVramDefaultsIfFirstRun(uint32_t vramBudgetMb) {
    if (vramBudgetMb == 0u || mLowVramChecked.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (!mFirstRun.load(std::memory_order_acquire) || vramBudgetMb > 5120u) {
        return;
    }
    VibrantPtSettings next{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        next = mSettings;
        ApplyQualityPreset(next, 0); // RTX 3050 60fps
        ClampSettings(next);
        mSettings = next;
        mStripVanillaVertexAO.store(mSettings.stripVanillaVertexAO, std::memory_order_relaxed);
    }
    mFirstRun.store(false, std::memory_order_release);
    mRevision.fetch_add(1ull, std::memory_order_release);
    Save();
}

} // namespace vibrantpt::core
