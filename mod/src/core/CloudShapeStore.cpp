#include "core/CloudShapeStore.h"
#include "core/ShippingDefaults.inl"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace vanillart::core {

namespace {

std::string TrimAscii(std::string_view s) {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::string EscapeJson(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

void ClampCloudPreset(CloudShapePreset& c) noexcept {
    if (c.name.empty()) c.name = "Unnamed Cloud Preset";
    c.coverage            = std::clamp(c.coverage, 0.0f, 1.0f);
    c.altitude            = std::clamp(c.altitude, 140.0f, 250.0f);
    c.thickness           = std::clamp(c.thickness, 1.0f, 14.0f);
    c.macroCumulusWeight  = std::clamp(c.macroCumulusWeight, 0.0f, 1.5f);
    c.midClumpWeight      = std::clamp(c.midClumpWeight, 0.0f, 1.5f);
    c.fineBreakupWeight   = std::clamp(c.fineBreakupWeight, 0.0f, 1.5f);
    c.streakAnisotropy    = std::clamp(c.streakAnisotropy, 0.0f, 1.0f);
    c.verticalTaper       = std::clamp(c.verticalTaper, 0.0f, 0.6f);
    c.edgeBevel           = std::clamp(c.edgeBevel, 0.0f, 1.5f);
    c.selfShadowDepth     = std::clamp(c.selfShadowDepth, 0.2f, 2.0f);
    c.silverLiningSss     = std::clamp(c.silverLiningSss, 0.0f, 2.5f);
    c.frontContrast       = std::clamp(c.frontContrast, 0.0f, 0.45f);
    c.windSpeed           = std::clamp(c.windSpeed, 0.0f, 4.0f);
    for (float& t : c.cloudTint) {
        t = std::clamp(t, 0.1f, 2.0f);
    }
    c.upperCoverage       = std::clamp(c.upperCoverage, 0.0f, 0.9f);
    c.upperAltitudeOffset = std::clamp(c.upperAltitudeOffset, 12.0f, 96.0f);
    c.upperThickness      = std::clamp(c.upperThickness, 2.0f, 24.0f);
    c.upperStreakWeight   = std::clamp(c.upperStreakWeight, 0.0f, 1.0f);
    c.upperOpacity        = std::clamp(c.upperOpacity, 0.0f, 1.0f);
}

bool ParseCloudArray(const std::string& json, std::vector<CloudShapePreset>& out) {
    out.clear();
    size_t pos = 0;
    while (true) {
        const size_t objStart = json.find('{', pos);
        if (objStart == std::string::npos) break;
        const size_t objEnd = json.find('}', objStart);
        if (objEnd == std::string::npos) break;
        const std::string body = json.substr(objStart + 1, objEnd - objStart - 1);
        pos = objEnd + 1;

        CloudShapePreset c{};
        bool hasName = false;
        size_t i = 0;
        const size_t n = body.size();
        while (i < n) {
            while (i < n && body[i] != '"') ++i;
            if (i >= n) break;
            const size_t ks = ++i;
            while (i < n && body[i] != '"') ++i;
            if (i >= n) break;
            const std::string key = body.substr(ks, i - ks);
            ++i;
            while (i < n && (std::isspace(static_cast<unsigned char>(body[i])) || body[i] == ':')) ++i;
            if (i >= n) break;

            std::string val;
            if (body[i] == '"') {
                ++i;
                while (i < n && body[i] != '"') {
                    if (body[i] == '\\' && i + 1 < n) ++i;
                    val.push_back(body[i++]);
                }
                if (i < n) ++i;
            } else {
                const size_t vs = i;
                while (i < n && body[i] != ',' && body[i] != '\r' && body[i] != '\n') ++i;
                val = TrimAscii(body.substr(vs, i - vs));
            }

            try {
                if      (key == "name")                { c.name = val; hasName = true; }
                else if (key == "coverage")            c.coverage = std::stof(val);
                else if (key == "altitude")            c.altitude = std::stof(val);
                else if (key == "thickness")           c.thickness = std::stof(val);
                else if (key == "macroCumulusWeight")  c.macroCumulusWeight = std::stof(val);
                else if (key == "midClumpWeight")      c.midClumpWeight = std::stof(val);
                else if (key == "fineBreakupWeight")   c.fineBreakupWeight = std::stof(val);
                else if (key == "streakAnisotropy")    c.streakAnisotropy = std::stof(val);
                else if (key == "verticalTaper")       c.verticalTaper = std::stof(val);
                else if (key == "edgeBevel")           c.edgeBevel = std::stof(val);
                else if (key == "selfShadowDepth")     c.selfShadowDepth = std::stof(val);
                else if (key == "silverLiningSss")     c.silverLiningSss = std::stof(val);
                else if (key == "frontContrast")       c.frontContrast = std::stof(val);
                else if (key == "windSpeed")           c.windSpeed = std::stof(val);
                else if (key == "cloudTintR")          c.cloudTint[0] = std::stof(val);
                else if (key == "cloudTintG")          c.cloudTint[1] = std::stof(val);
                else if (key == "cloudTintB")          c.cloudTint[2] = std::stof(val);
                else if (key == "upperCoverage")       c.upperCoverage = std::stof(val);
                else if (key == "upperAltitudeOffset") c.upperAltitudeOffset = std::stof(val);
                else if (key == "upperThickness")      c.upperThickness = std::stof(val);
                else if (key == "upperStreakWeight")   c.upperStreakWeight = std::stof(val);
                else if (key == "upperOpacity")        c.upperOpacity = std::stof(val);
            } catch (...) {
            }
        }
        if (hasName) {
            ClampCloudPreset(c);
            out.push_back(std::move(c));
        }
    }
    return !out.empty();
}

} // namespace

CloudShapeStore::CloudShapeStore() : mPresets(MakeDefaultCloudPresets()) {}

CloudShapeStore& CloudShapeStore::Instance() noexcept {
    static CloudShapeStore* inst = new CloudShapeStore();
    return *inst;
}

void CloudShapeStore::Initialize(const std::filesystem::path& configDir) {
    std::lock_guard<std::mutex> lock(mMutex);
    if (mInitialized) return;
    mJsonPath = configDir / L"vanillart_clouds.json";
    std::error_code ec;
    const bool exists = std::filesystem::exists(mJsonPath, ec);
    if (exists) {
        std::ifstream in(mJsonPath);
        if (in.is_open()) {
            std::ostringstream ss;
            ss << in.rdbuf();
            std::vector<CloudShapePreset> loaded;
            if (ParseCloudArray(ss.str(), loaded)) {
                mPresets = std::move(loaded);
            }
        }
    }
    if (mPresets.empty()) mPresets = MakeDefaultCloudPresets();
    mInitialized = true;
    mVersion.fetch_add(1ull, std::memory_order_release);
    if (!exists) {
        std::ofstream out(mJsonPath, std::ios::trunc);
        if (out.is_open()) {
            out << "[\n";
            for (size_t i = 0; i < mPresets.size(); ++i) {
                const auto& c = mPresets[i];
                out << "  {\n";
                out << "    \"name\": \"" << EscapeJson(c.name) << "\",\n";
                out << "    \"coverage\": " << c.coverage << ", \"altitude\": " << c.altitude << ", \"thickness\": " << c.thickness << ",\n";
                out << "    \"macroCumulusWeight\": " << c.macroCumulusWeight << ", \"midClumpWeight\": " << c.midClumpWeight << ", \"fineBreakupWeight\": " << c.fineBreakupWeight << ", \"streakAnisotropy\": " << c.streakAnisotropy << ",\n";
                out << "    \"verticalTaper\": " << c.verticalTaper << ", \"edgeBevel\": " << c.edgeBevel << ", \"selfShadowDepth\": " << c.selfShadowDepth << ", \"silverLiningSss\": " << c.silverLiningSss << ",\n";
                out << "    \"frontContrast\": " << c.frontContrast << ", \"windSpeed\": " << c.windSpeed << ",\n";
                out << "    \"cloudTintR\": " << c.cloudTint[0] << ", \"cloudTintG\": " << c.cloudTint[1] << ", \"cloudTintB\": " << c.cloudTint[2] << ",\n";
                out << "    \"upperCoverage\": " << c.upperCoverage << ", \"upperAltitudeOffset\": " << c.upperAltitudeOffset << ", \"upperThickness\": " << c.upperThickness << ", \"upperStreakWeight\": " << c.upperStreakWeight << ", \"upperOpacity\": " << c.upperOpacity << "\n";
                out << "  }" << (i + 1 < mPresets.size() ? "," : "") << "\n";
            }
            out << "]\n";
        }
    }
}

bool CloudShapeStore::Load(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in.is_open()) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    std::vector<CloudShapePreset> loaded;
    if (!ParseCloudArray(ss.str(), loaded)) return false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mPresets = std::move(loaded);
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
    return true;
}

bool CloudShapeStore::Save(const std::filesystem::path& path) const {
    std::vector<CloudShapePreset> copy;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        copy = mPresets;
    }
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) return false;
    out << "[\n";
    for (size_t i = 0; i < copy.size(); ++i) {
        const auto& c = copy[i];
        out << "  {\n";
        out << "    \"name\": \"" << EscapeJson(c.name) << "\",\n";
        out << "    \"coverage\": " << c.coverage << ", \"altitude\": " << c.altitude << ", \"thickness\": " << c.thickness << ",\n";
        out << "    \"macroCumulusWeight\": " << c.macroCumulusWeight << ", \"midClumpWeight\": " << c.midClumpWeight << ", \"fineBreakupWeight\": " << c.fineBreakupWeight << ", \"streakAnisotropy\": " << c.streakAnisotropy << ",\n";
        out << "    \"verticalTaper\": " << c.verticalTaper << ", \"edgeBevel\": " << c.edgeBevel << ", \"selfShadowDepth\": " << c.selfShadowDepth << ", \"silverLiningSss\": " << c.silverLiningSss << ",\n";
        out << "    \"frontContrast\": " << c.frontContrast << ", \"windSpeed\": " << c.windSpeed << ",\n";
        out << "    \"cloudTintR\": " << c.cloudTint[0] << ", \"cloudTintG\": " << c.cloudTint[1] << ", \"cloudTintB\": " << c.cloudTint[2] << ",\n";
        out << "    \"upperCoverage\": " << c.upperCoverage << ", \"upperAltitudeOffset\": " << c.upperAltitudeOffset << ", \"upperThickness\": " << c.upperThickness << ", \"upperStreakWeight\": " << c.upperStreakWeight << ", \"upperOpacity\": " << c.upperOpacity << "\n";
        out << "  }" << (i + 1 < copy.size() ? "," : "") << "\n";
    }
    out << "]\n";
    return out.good();
}

bool CloudShapeStore::Save() const {
    std::filesystem::path p;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        p = mJsonPath;
    }
    return !p.empty() && Save(p);
}

void CloudShapeStore::ResetToDefaults(bool persist) {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mPresets = MakeDefaultCloudPresets();
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
    if (persist) Save();
}

std::vector<CloudShapePreset> CloudShapeStore::Snapshot() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mPresets;
}

int CloudShapeStore::Count() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return static_cast<int>(mPresets.size());
}

CloudShapePreset CloudShapeStore::GetClamped(int index) const {
    std::lock_guard<std::mutex> lock(mMutex);
    if (mPresets.empty()) return CloudShapePreset{};
    const int safe = std::clamp(index, 0, static_cast<int>(mPresets.size()) - 1);
    return mPresets[safe];
}

int CloudShapeStore::AddPreset(const CloudShapePreset& preset) {
    int newIdx = 0;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        CloudShapePreset c = preset;
        ClampCloudPreset(c);
        mPresets.push_back(std::move(c));
        newIdx = static_cast<int>(mPresets.size()) - 1;
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
    return newIdx;
}

int CloudShapeStore::ClonePreset(int index) {
    int newIdx = 0;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        CloudShapePreset c = (index >= 0 && index < static_cast<int>(mPresets.size()))
            ? mPresets[index]
            : CloudShapePreset{};
        c.name += " Copy";
        ClampCloudPreset(c);
        mPresets.push_back(std::move(c));
        newIdx = static_cast<int>(mPresets.size()) - 1;
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
    return newIdx;
}

void CloudShapeStore::UpdatePreset(int index, const CloudShapePreset& preset) {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (index < 0 || index >= static_cast<int>(mPresets.size())) return;
        CloudShapePreset clamped = preset;
        ClampCloudPreset(clamped);
        mPresets[index] = std::move(clamped);
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
}

bool CloudShapeStore::DeletePreset(int index) {
    int newCount = 0;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mPresets.size() <= 1u || index < 0 || index >= static_cast<int>(mPresets.size())) return false;
        mPresets.erase(mPresets.begin() + index);
        newCount = static_cast<int>(mPresets.size());
    }
    mVersion.fetch_add(1ull, std::memory_order_release);

    auto& biomeStore = BiomeArchetypeStore::Instance();
    const auto profiles = biomeStore.Snapshot();
    for (int i = 0; i < static_cast<int>(profiles.size()); ++i) {
        auto p = profiles[i];
        if (p.cloudNoiseType == index) {
            p.cloudNoiseType = 0;
            biomeStore.UpdateProfile(i, p);
        } else if (p.cloudNoiseType > index) {
            p.cloudNoiseType = std::clamp(p.cloudNoiseType - 1, 0, newCount - 1);
            biomeStore.UpdateProfile(i, p);
        }
    }
    return true;
}

std::string CloudShapeStore::JsonPathUtf8() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mJsonPath.string();
}

bool ExportShippingDefaultsInl(
    const std::filesystem::path&                outPath,
    const VanillaRTSettings&                    s,
    const std::vector<BiomeAtmosphereProfile>&  biomes,
    const std::vector<CloudShapePreset>&        clouds,
    std::string*                                outActualPath
) {
    std::filesystem::path target = outPath;
    std::error_code ec;
    if (!target.parent_path().empty()) {
        std::filesystem::create_directories(target.parent_path(), ec);
    }
    std::ofstream out(target, std::ios::trunc);
    if (!out.is_open()) {
        char* tmpEnv = nullptr;
        size_t tmpLen = 0;
        if (_dupenv_s(&tmpEnv, &tmpLen, "TEMP") == 0 && tmpEnv != nullptr) {
            target = std::filesystem::path(tmpEnv) / L"ShippingDefaults.inl";
            std::free(tmpEnv);
            out.open(target, std::ios::trunc);
        }
    }
    if (!out.is_open()) return false;
    if (outActualPath) *outActualPath = target.string();

    auto bStr = [](bool v) { return v ? "true" : "false"; };
    out << std::fixed << std::setprecision(4);
    out << "#pragma once\n\n";
    out << "#include \"core/BiomeAtmosphere.h\"\n";
    out << "#include \"core/CloudShapeStore.h\"\n";
    out << "#include \"core/SettingsStore.h\"\n\n";
    out << "#include <vector>\n\n";
    out << "namespace vanillart::core {\n\n";
    out << "inline VanillaRTSettings MakeDefaultVanillaRTSettings() {\n";
    out << "    VanillaRTSettings s{};\n";
    out << "    s.enableDlssRr = " << bStr(s.enableDlssRr) << ";\n";
    out << "    s.dlssMode = " << s.dlssMode << ";\n";
    out << "    s.dlssRrPreset = " << s.dlssRrPreset << ";\n";
    out << "    s.directLightSamples = " << s.directLightSamples << ";\n";
    out << "    s.volumetricQuality = " << s.volumetricQuality << ";\n";
    out << "    s.reflectionQuality = " << s.reflectionQuality << ";\n";
    out << "    s.sharcUpdateRate = " << s.sharcUpdateRate << ";\n";
    out << "    s.bloomQuality = " << s.bloomQuality << ";\n";
    out << "    s.entityMotionVectors = " << bStr(s.entityMotionVectors) << ";\n";
    out << "    s.sunBrightness = " << s.sunBrightness << "f;\n";
    out << "    s.moonBrightness = " << s.moonBrightness << "f;\n";
    out << "    s.giBounceStrength = " << s.giBounceStrength << "f;\n";
    out << "    s.tintedShadows = " << bStr(s.tintedShadows) << ";\n";
    out << "    s.shadowSoftness = " << s.shadowSoftness << "f;\n";
    out << "    s.bayerCrush = " << bStr(s.bayerCrush) << ";\n";
    out << "    s.preDlssShadowSnap = " << bStr(s.preDlssShadowSnap) << ";\n";
    out << "    s.bayerLevels = " << s.bayerLevels << "f;\n";
    out << "    s.blocklightBrightness = " << s.blocklightBrightness << "f;\n";
    out << "    s.blocklightR = " << s.blocklightR << "f;\n";
    out << "    s.blocklightG = " << s.blocklightG << "f;\n";
    out << "    s.blocklightB = " << s.blocklightB << "f;\n";
    for (int i = 0; i < 6; ++i) {
        out << "    s.groupScale[" << i << "] = " << s.groupScale[i] << "f;\n";
    }
    out << "    s.skySteps = " << s.skySteps << "f;\n";
    out << "    s.skyDitherSize = " << s.skyDitherSize << "f;\n";
    out << "    s.sunsetWarmth = " << s.sunsetWarmth << "f;\n";
    out << "    s.cloudSss = " << s.cloudSss << "f;\n";
    out << "    s.distanceFog = " << bStr(s.distanceFog) << ";\n";
    out << "    s.distFogStart = " << s.distFogStart << "f;\n";
    out << "    s.distFogDensity = " << s.distFogDensity << "f;\n";
    out << "    s.groundFog = " << bStr(s.groundFog) << ";\n";
    out << "    s.groundFogStart = " << s.groundFogStart << "f;\n";
    out << "    s.groundFogDensity = " << s.groundFogDensity << "f;\n";
    out << "    s.waterClarity = " << s.waterClarity << "f;\n";
    out << "    s.waterReflectivity = " << s.waterReflectivity << "f;\n";
    out << "    s.glassOpacity = " << s.glassOpacity << "f;\n";
    out << "    s.enableUnderwaterFx = " << bStr(s.enableUnderwaterFx) << ";\n";
    out << "    s.underwaterFogDensity = " << s.underwaterFogDensity << "f;\n";
    out << "    s.underwaterDistortion = " << s.underwaterDistortion << "f;\n";
    out << "    s.enablePostDlssSnap = " << bStr(s.enablePostDlssSnap) << ";\n";
    out << "    s.enableGeneratedNormals = " << bStr(s.enableGeneratedNormals) << ";\n";
    out << "    s.generatedNormalMult = " << s.generatedNormalMult << "f;\n";
    out << "    s.enableBloom = " << bStr(s.enableBloom) << ";\n";
    out << "    s.bloomStrength = " << s.bloomStrength << "f;\n";
    out << "    s.exposurePct = " << s.exposurePct << "f;\n";
    out << "    s.saturationPct = " << s.saturationPct << "f;\n";
    out << "    s.showVersionBadge = " << bStr(s.showVersionBadge) << ";\n";
    out << "    s.debugView = " << s.debugView << ";\n";
    out << "    s.foliageSssStrength = " << s.foliageSssStrength << "f;\n";
    out << "    s.emissiveCoreDesat = " << s.emissiveCoreDesat << "f;\n";
    out << "    s.ambientFloorScale = " << s.ambientFloorScale << "f;\n";
    out << "    s.volumetricSunStrength = " << s.volumetricSunStrength << "f;\n";
    out << "    s.volumetricBlockMist = " << s.volumetricBlockMist << "f;\n";
    out << "    s.starBrightness = " << s.starBrightness << "f;\n";
    out << "    s.moonGlowScale = " << s.moonGlowScale << "f;\n";
    out << "    s.sunDiskScale = " << s.sunDiskScale << "f;\n";
    out << "    s.cloudHorizonFade = " << s.cloudHorizonFade << "f;\n";
    out << "    s.causticIntensity = " << s.causticIntensity << "f;\n";
    out << "    s.underwaterCausticGain = " << s.underwaterCausticGain << "f;\n";
    out << "    s.waveSpeed = " << s.waveSpeed << "f;\n";
    out << "    s.waveHeight = " << s.waveHeight << "f;\n";
    out << "    s.snellsWindowStrength = " << s.snellsWindowStrength << "f;\n";
    out << "    s.waterScatterStrength = " << s.waterScatterStrength << "f;\n";
    out << "    s.rainWetnessStrength = " << s.rainWetnessStrength << "f;\n";
    out << "    s.underwaterTintStrength = " << s.underwaterTintStrength << "f;\n";
    out << "    s.contrastPct = " << s.contrastPct << "f;\n";
    out << "    s.agxPunch = " << s.agxPunch << "f;\n";
    out << "    s.bloomThreshold = " << s.bloomThreshold << "f;\n";
    out << "    s.shadowLift = " << s.shadowLift << "f;\n";
    out << "    s.highlightRolloff = " << s.highlightRolloff << "f;\n";
    out << "    s.vignetteStrength = " << s.vignetteStrength << "f;\n";
    out << "    s.enableEndLightFlash = " << bStr(s.enableEndLightFlash) << ";\n";
    out << "    s.cloudShadowStrength = " << s.cloudShadowStrength << "f;\n";
    out << "    s.mersSssStrength = " << s.mersSssStrength << "f;\n";
    out << "    s.underwaterShaftStrength = " << s.underwaterShaftStrength << "f;\n";
    out << "    s.aboveWaterCausticBounce = " << s.aboveWaterCausticBounce << "f;\n";
    out << "    s.enableTodBiomeKeyframes = " << bStr(s.enableTodBiomeKeyframes) << ";\n";
    out << "    s.auroraStrength = " << s.auroraStrength << "f;\n";
    out << "    s.packPbrBlend = " << s.packPbrBlend << "f;\n";
    out << "    s.metalReflectivityBoost = " << s.metalReflectivityBoost << "f;\n";
    out << "    s.dielectricGlossBoost = " << s.dielectricGlossBoost << "f;\n";
    out << "    s.generatedNormalSharpness = " << s.generatedNormalSharpness << "f;\n";
    out << "    s.generatedNormalCrevice = " << s.generatedNormalCrevice << "f;\n";
    out << "    s.rainbowStrength = " << s.rainbowStrength << "f;\n";
    out << "    s.beltOfVenusStrength = " << s.beltOfVenusStrength << "f;\n";
    out << "    s.iceHaloStrength = " << s.iceHaloStrength << "f;\n";
    out << "    s.cloudLightningStrength = " << s.cloudLightningStrength << "f;\n";
    out << "    s.rainPuddleCoverage = " << s.rainPuddleCoverage << "f;\n";
    out << "    s.rainRippleStrength = " << s.rainRippleStrength << "f;\n";
    out << "    s.rainRippleSpeed = " << s.rainRippleSpeed << "f;\n";
    out << "    s.snowSandSparkleStrength = " << s.snowSandSparkleStrength << "f;\n";
    out << "    s.sparkleDensity = " << s.sparkleDensity << "f;\n";
    out << "    s.shorelineFoamStrength = " << s.shorelineFoamStrength << "f;\n";
    out << "    s.shorelineFoamWidth = " << s.shorelineFoamWidth << "f;\n";
    out << "    s.waterDispersionStrength = " << s.waterDispersionStrength << "f;\n";
    out << "    s.iridescenceStrength = " << s.iridescenceStrength << "f;\n";
    out << "    s.purkinjeStrength = " << s.purkinjeStrength << "f;\n";
    out << "    s.purkinjeThreshold = " << s.purkinjeThreshold << "f;\n";
    out << "    s.heatShimmerStrength = " << s.heatShimmerStrength << "f;\n";
    out << "    s.heatShimmerSpeed = " << s.heatShimmerSpeed << "f;\n";
    out << "    s.starGlareStrength = " << s.starGlareStrength << "f;\n";
    out << "    s.starGlareThreshold = " << s.starGlareThreshold << "f;\n";
    out << "    return s;\n";
    out << "}\n\n";

    out << "inline std::vector<BiomeAtmosphereProfile> MakeDefaultBiomeProfiles() {\n";
    out << "    auto make = [](\n"
           "        const char* name, const char* tokens, int dimFilter, int cloudNoise,\n"
           "        float sz0, float sz1, float sz2,\n"
           "        float sh0, float sh1, float sh2,\n"
           "        float cov, float thick, float alt, float upperCov,\n"
           "        float ct0, float ct1, float ct2,\n"
           "        float fc0, float fc1, float fc2,\n"
           "        float fogDens, float mistDens, float mistH,\n"
           "        float wt0, float wt1, float wt2, float waterClar,\n"
           "        float temp, float sat\n"
           "    ) {\n"
           "        BiomeAtmosphereProfile p{};\n"
           "        p.name = name;\n"
           "        p.matchTokens = tokens;\n"
           "        p.dimensionFilter = dimFilter;\n"
           "        p.cloudNoiseType = cloudNoise;\n"
           "        p.skyZenithTint[0] = sz0; p.skyZenithTint[1] = sz1; p.skyZenithTint[2] = sz2;\n"
           "        p.skyHorizonTint[0] = sh0; p.skyHorizonTint[1] = sh1; p.skyHorizonTint[2] = sh2;\n"
           "        p.cloudCoverage = cov;\n"
           "        p.cloudThickness = thick;\n"
           "        p.cloudAltitude = alt;\n"
           "        p.cloudUpperCoverage = upperCov;\n"
           "        p.cloudTint[0] = ct0; p.cloudTint[1] = ct1; p.cloudTint[2] = ct2;\n"
           "        p.fogColor[0] = fc0; p.fogColor[1] = fc1; p.fogColor[2] = fc2;\n"
           "        p.fogDensityScale = fogDens;\n"
           "        p.groundMistDensity = mistDens;\n"
           "        p.groundMistHeight = mistH;\n"
           "        p.waterTint[0] = wt0; p.waterTint[1] = wt1; p.waterTint[2] = wt2;\n"
           "        p.waterClarityScale = waterClar;\n"
           "        p.colorGradeTemp = temp;\n"
           "        p.colorGradeSat = sat;\n"
           "        return p;\n"
           "    };\n";
    out << "    std::vector<BiomeAtmosphereProfile> v;\n";
    out << "    v.reserve(" << biomes.size() << ");\n";
    for (size_t idx = 0; idx < biomes.size(); ++idx) {
        const auto& p = biomes[idx];
        out << "    {\n";
        out << "        BiomeAtmosphereProfile bp = make(\"" << EscapeJson(p.name) << "\", \"" << EscapeJson(p.matchTokens) << "\", "
            << p.dimensionFilter << ", " << p.cloudNoiseType << ", "
            << p.skyZenithTint[0] << "f, " << p.skyZenithTint[1] << "f, " << p.skyZenithTint[2] << "f, "
            << p.skyHorizonTint[0] << "f, " << p.skyHorizonTint[1] << "f, " << p.skyHorizonTint[2] << "f, "
            << p.cloudCoverage << "f, " << p.cloudThickness << "f, " << p.cloudAltitude << "f, " << p.cloudUpperCoverage << "f, "
            << p.cloudTint[0] << "f, " << p.cloudTint[1] << "f, " << p.cloudTint[2] << "f, "
            << p.fogColor[0] << "f, " << p.fogColor[1] << "f, " << p.fogColor[2] << "f, "
            << p.fogDensityScale << "f, " << p.groundMistDensity << "f, " << p.groundMistHeight << "f, "
            << p.waterTint[0] << "f, " << p.waterTint[1] << "f, " << p.waterTint[2] << "f, " << p.waterClarityScale << "f, "
            << p.colorGradeTemp << "f, " << p.colorGradeSat << "f);\n";
        out << "        bp.ambientTint[0] = " << p.ambientTint[0] << "f; bp.ambientTint[1] = " << p.ambientTint[1] << "f; bp.ambientTint[2] = " << p.ambientTint[2] << "f; bp.ambientFloor = " << p.ambientFloor << "f;\n";
        for (int k = 0; k < 4; ++k) {
            const auto& kf = p.todKeyframes[k];
            out << "        bp.todKeyframes[" << k << "] = { { " << kf.skyTint[0] << "f, " << kf.skyTint[1] << "f, " << kf.skyTint[2] << "f }, { "
                << kf.fogTint[0] << "f, " << kf.fogTint[1] << "f, " << kf.fogTint[2] << "f }, { "
                << kf.sunTint[0] << "f, " << kf.sunTint[1] << "f, " << kf.sunTint[2] << "f }, "
                << kf.fogDensityMult << "f, " << kf.sunIntensityMult << "f };\n";
        }
        out << "        v.push_back(std::move(bp));\n";
        out << "    }\n";
    }
    out << "    return v;\n";
    out << "}\n\n";

    out << "inline std::vector<CloudShapePreset> MakeDefaultCloudPresets() {\n";
    out << "    auto make = [](\n"
           "        const char* name,\n"
           "        float cov, float alt, float thick,\n"
           "        float macroW, float midW, float fineW, float streak,\n"
           "        float taper, float bevel, float shadow, float sss,\n"
           "        float frontContrast, float wind,\n"
           "        float tR, float tG, float tB,\n"
           "        float upCov, float upAltOff, float upThick, float upStreak, float upOpac\n"
           "    ) {\n"
           "        CloudShapePreset c{};\n"
           "        c.name = name;\n"
           "        c.coverage = cov;\n"
           "        c.altitude = alt;\n"
           "        c.thickness = thick;\n"
           "        c.macroCumulusWeight = macroW;\n"
           "        c.midClumpWeight = midW;\n"
           "        c.fineBreakupWeight = fineW;\n"
           "        c.streakAnisotropy = streak;\n"
           "        c.verticalTaper = taper;\n"
           "        c.edgeBevel = bevel;\n"
           "        c.selfShadowDepth = shadow;\n"
           "        c.silverLiningSss = sss;\n"
           "        c.frontContrast = frontContrast;\n"
           "        c.windSpeed = wind;\n"
           "        c.cloudTint[0] = tR; c.cloudTint[1] = tG; c.cloudTint[2] = tB;\n"
           "        c.upperCoverage = upCov;\n"
           "        c.upperAltitudeOffset = upAltOff;\n"
           "        c.upperThickness = upThick;\n"
           "        c.upperStreakWeight = upStreak;\n"
           "        c.upperOpacity = upOpac;\n"
           "        return c;\n"
           "    };\n";
    out << "    std::vector<CloudShapePreset> v;\n";
    out << "    v.reserve(" << clouds.size() << ");\n";
    for (const auto& c : clouds) {
        out << "    v.push_back(make(\"" << EscapeJson(c.name) << "\", "
            << c.coverage << "f, " << c.altitude << "f, " << c.thickness << "f, "
            << c.macroCumulusWeight << "f, " << c.midClumpWeight << "f, " << c.fineBreakupWeight << "f, " << c.streakAnisotropy << "f, "
            << c.verticalTaper << "f, " << c.edgeBevel << "f, " << c.selfShadowDepth << "f, " << c.silverLiningSss << "f, "
            << c.frontContrast << "f, " << c.windSpeed << "f, "
            << c.cloudTint[0] << "f, " << c.cloudTint[1] << "f, " << c.cloudTint[2] << "f, "
            << c.upperCoverage << "f, " << c.upperAltitudeOffset << "f, " << c.upperThickness << "f, " << c.upperStreakWeight << "f, " << c.upperOpacity << "f));\n";
    }
    out << "    return v;\n";
    out << "}\n\n";
    out << "} // namespace vanillart::core\n";
    return out.good();
}

} // namespace vanillart::core
