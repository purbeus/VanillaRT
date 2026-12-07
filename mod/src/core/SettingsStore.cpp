#include "core/SettingsStore.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace vanillart::core {

namespace {

std::string TrimStr(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

void ClampSettings(VanillaRTSettings& s) noexcept {
    s.dlssMode             = std::clamp(s.dlssMode, 0, 4);
    s.dlssRrPreset         = std::clamp(s.dlssRrPreset, 0, 2);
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
    s.debugView            = std::clamp(s.debugView, 0, 5);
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

void ApplyQualityPreset(VanillaRTSettings& s, int presetIndex) noexcept {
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

int MatchQualityPreset(const VanillaRTSettings& s) noexcept {
    for (int p = 0; p < 4; ++p) {
        VanillaRTSettings ref = s;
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
    std::lock_guard<std::mutex> lock(mMutex);
    if (mInitialized) {
        return;
    }
    mJsonPath = modDirectory / L"vanillart_settings.json";
    VanillaRTSettings loaded{};

    std::error_code ec;
    const bool jsonExists = std::filesystem::exists(mJsonPath, ec);
    mFirstRun.store(!jsonExists, std::memory_order_release);
    if (jsonExists) {
        LoadFromJsonFile(mJsonPath, loaded);
    } else {
        // First boot migration: import any existing overrides from Arke's shaderpack.txt once.
        const std::filesystem::path legacyTxt = modDirectory.parent_path() / L"arke" / L"shaderpacks" / L"shaderpack.txt";
        if (std::filesystem::exists(legacyTxt, ec)) {
            ImportLegacyShaderpackTxt(legacyTxt, loaded);
        }
    }

    ClampSettings(loaded);
    mSettings    = loaded;
    mInitialized = true;
    mRevision.fetch_add(1ull, std::memory_order_release);

    if (!jsonExists) {
        // Persist initial vanillart_settings.json so users immediately have a clean standalone config.
        std::ofstream out(mJsonPath, std::ios::trunc);
        if (out.is_open()) {
            const auto& s = mSettings;
            auto bStr = [](bool v) { return v ? "true" : "false"; };
            out << "{\n";
            out << "  \"enableDlssRr\": " << bStr(s.enableDlssRr) << ",\n";
            out << "  \"dlssMode\": " << s.dlssMode << ",\n";
            out << "  \"dlssRrPreset\": " << s.dlssRrPreset << ",\n";
            out << "  \"directLightSamples\": " << s.directLightSamples << ",\n";
            out << "  \"volumetricQuality\": " << s.volumetricQuality << ",\n";
            out << "  \"reflectionQuality\": " << s.reflectionQuality << ",\n";
            out << "  \"sharcUpdateRate\": " << s.sharcUpdateRate << ",\n";
            out << "  \"bloomQuality\": " << s.bloomQuality << ",\n";
            out << "  \"entityMotionVectors\": " << bStr(s.entityMotionVectors) << ",\n";
            out << "  \"sunBrightness\": " << s.sunBrightness << ",\n";
            out << "  \"moonBrightness\": " << s.moonBrightness << ",\n";
            out << "  \"giBounceStrength\": " << s.giBounceStrength << ",\n";
            out << "  \"tintedShadows\": " << bStr(s.tintedShadows) << ",\n";
            out << "  \"shadowSoftness\": " << s.shadowSoftness << ",\n";
            out << "  \"bayerCrush\": " << bStr(s.bayerCrush) << ",\n";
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
            out << "  \"debugView\": " << s.debugView << "\n";
            out << "}\n";
        }
    }
}

VanillaRTSettings SettingsStore::Snapshot() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mSettings;
}

void SettingsStore::Update(const VanillaRTSettings& next, bool persistToDisk) {
    VanillaRTSettings clamped = next;
    ClampSettings(clamped);
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mSettings = clamped;
    }
    mRevision.fetch_add(1ull, std::memory_order_release);
    if (persistToDisk) {
        Save();
    }
}

void SettingsStore::ResetDefaults(bool persistToDisk) {
    Update(VanillaRTSettings{}, persistToDisk);
}

bool SettingsStore::Save() const {
    VanillaRTSettings s{};
    std::filesystem::path path;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mJsonPath.empty()) {
            return false;
        }
        s    = mSettings;
        path = mJsonPath;
    }
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    auto bStr = [](bool v) { return v ? "true" : "false"; };
    out << "{\n";
    out << "  \"enableDlssRr\": " << bStr(s.enableDlssRr) << ",\n";
    out << "  \"dlssMode\": " << s.dlssMode << ",\n";
    out << "  \"dlssRrPreset\": " << s.dlssRrPreset << ",\n";
    out << "  \"directLightSamples\": " << s.directLightSamples << ",\n";
    out << "  \"volumetricQuality\": " << s.volumetricQuality << ",\n";
    out << "  \"reflectionQuality\": " << s.reflectionQuality << ",\n";
    out << "  \"sharcUpdateRate\": " << s.sharcUpdateRate << ",\n";
    out << "  \"bloomQuality\": " << s.bloomQuality << ",\n";
    out << "  \"entityMotionVectors\": " << bStr(s.entityMotionVectors) << ",\n";
    out << "  \"sunBrightness\": " << s.sunBrightness << ",\n";
    out << "  \"moonBrightness\": " << s.moonBrightness << ",\n";
    out << "  \"giBounceStrength\": " << s.giBounceStrength << ",\n";
    out << "  \"tintedShadows\": " << bStr(s.tintedShadows) << ",\n";
    out << "  \"shadowSoftness\": " << s.shadowSoftness << ",\n";
    out << "  \"bayerCrush\": " << bStr(s.bayerCrush) << ",\n";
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
    out << "  \"debugView\": " << s.debugView << "\n";
    out << "}\n";
    return out.good();
}

std::string SettingsStore::SettingsPathUtf8() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mJsonPath.string();
}

void SettingsStore::UpdateTelemetry(const TelemetrySnapshot& snap) noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    mTelemetry = snap;
}

TelemetrySnapshot SettingsStore::Telemetry() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mTelemetry;
}

bool SettingsStore::LoadFromJsonFile(const std::filesystem::path& path, VanillaRTSettings& out) const {
    std::ifstream in(path);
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
        if (it != kv.end()) dst = std::atoi(it->second.c_str());
    };
    auto getFloat = [&](const char* k, float& dst) {
        auto it = kv.find(k);
        if (it != kv.end()) dst = static_cast<float>(std::atof(it->second.c_str()));
    };

    getBool("enableDlssRr", out.enableDlssRr);
    getInt("dlssMode", out.dlssMode);
    getInt("dlssRrPreset", out.dlssRrPreset);
    getInt("directLightSamples", out.directLightSamples);
    getInt("volumetricQuality", out.volumetricQuality);
    getInt("reflectionQuality", out.reflectionQuality);
    getInt("sharcUpdateRate", out.sharcUpdateRate);
    getInt("bloomQuality", out.bloomQuality);
    getBool("entityMotionVectors", out.entityMotionVectors);
    getFloat("sunBrightness", out.sunBrightness);
    getFloat("moonBrightness", out.moonBrightness);
    getFloat("giBounceStrength", out.giBounceStrength);
    getBool("tintedShadows", out.tintedShadows);
    getFloat("shadowSoftness", out.shadowSoftness);
    getBool("bayerCrush", out.bayerCrush);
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
    return true;
}

bool SettingsStore::ImportLegacyShaderpackTxt(const std::filesystem::path& path, VanillaRTSettings& out) const {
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
    VanillaRTSettings next{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        next = mSettings;
        ApplyQualityPreset(next, 0); // RTX 3050 60fps
        ClampSettings(next);
        mSettings = next;
    }
    mFirstRun.store(false, std::memory_order_release);
    mRevision.fetch_add(1ull, std::memory_order_release);
    Save();
}

} // namespace vanillart::core
