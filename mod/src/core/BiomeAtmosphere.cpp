#include "core/BiomeAtmosphere.h"
#include "core/ShippingDefaults.inl"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace vanillart::core {

namespace {

std::string ToLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string TrimAscii(std::string_view s) {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::vector<std::string> SplitTokens(std::string_view csv) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= csv.size()) {
        size_t comma = csv.find(',', start);
        if (comma == std::string_view::npos) comma = csv.size();
        std::string tok = ToLowerAscii(TrimAscii(csv.substr(start, comma - start)));
        if (!tok.empty()) out.push_back(std::move(tok));
        if (comma == csv.size()) break;
        start = comma + 1;
    }
    return out;
}

std::string JoinTokens(const std::vector<std::string>& toks) {
    std::string out;
    for (size_t i = 0; i < toks.size(); ++i) {
        if (i > 0) out += ", ";
        out += toks[i];
    }
    return out;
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

BiomeAtmosphereProfile MakeProfile(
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
}

std::vector<BiomeAtmosphereProfile> BuildDefaultProfiles() {
    std::vector<BiomeAtmosphereProfile> v;
    v.reserve(19);
    v.push_back(MakeProfile("Temperate (Default)", "plains, meadow", 0, 0, 0.38f, 0.68f, 1.12f, 0.72f, 0.90f, 1.12f, 0.42f, 6.0f, 192.0f, 0.25f, 1.00f, 1.00f, 1.00f, 0.64f, 0.86f, 1.14f, 1.00f, 0.45f, 12.0f, 0.92f, 0.98f, 1.05f, 1.00f, 0.02f, 1.00f));
    v.push_back(MakeProfile("Warm Cozy Forest", "dappled, autumn, birch, flower_forest, forest, dark_forest, wooded", 0, 0, 0.48f, 0.72f, 1.06f, 1.12f, 0.96f, 0.80f, 0.42f, 6.0f, 192.0f, 0.25f, 1.05f, 0.99f, 0.92f, 1.06f, 0.92f, 0.76f, 1.05f, 0.65f, 12.0f, 0.92f, 0.98f, 1.02f, 1.00f, 0.06f, 1.01f));
    v.push_back(MakeProfile("Arid / Desert", "desert, badlands, mesa", 0, 4, 0.48f, 0.74f, 1.12f, 1.32f, 0.90f, 0.50f, 0.18f, 4.0f, 210.0f, 0.10f, 1.10f, 1.00f, 0.86f, 1.28f, 0.84f, 0.44f, 1.20f, 0.35f, 8.0f, 0.88f, 1.02f, 0.94f, 1.15f, 0.08f, 1.02f));
    v.push_back(MakeProfile("Savanna", "savanna", 0, 4, 0.46f, 0.74f, 1.08f, 1.28f, 0.88f, 0.46f, 0.28f, 5.0f, 204.0f, 0.16f, 1.08f, 0.98f, 0.86f, 1.22f, 0.82f, 0.42f, 1.10f, 0.30f, 9.0f, 0.90f, 1.00f, 0.94f, 1.05f, 0.07f, 1.02f));
    v.push_back(MakeProfile("Lush / Jungle", "jungle, bamboo", 0, 2, 0.20f, 0.82f, 0.96f, 0.40f, 1.08f, 0.92f, 0.54f, 7.5f, 190.0f, 0.32f, 0.96f, 1.04f, 0.96f, 0.28f, 1.02f, 0.78f, 1.40f, 1.35f, 16.0f, 0.76f, 1.04f, 0.90f, 0.95f, 0.02f, 1.04f));
    v.push_back(MakeProfile("Swamp / Mangrove", "swamp, mangrove", 0, 3, 0.48f, 0.68f, 0.56f, 0.62f, 0.84f, 0.48f, 0.60f, 7.0f, 184.0f, 0.34f, 0.82f, 0.90f, 0.76f, 0.48f, 0.82f, 0.36f, 1.70f, 1.80f, 18.0f, 0.72f, 0.84f, 0.55f, 0.45f, -0.02f, 0.94f));
    v.push_back(MakeProfile("Cold / Snowy", "snow, ice, frozen, grove, peaks", 0, 1, 0.46f, 0.72f, 1.18f, 0.76f, 0.90f, 1.24f, 0.52f, 6.5f, 186.0f, 0.30f, 0.96f, 0.98f, 1.04f, 0.62f, 0.86f, 1.22f, 1.20f, 0.70f, 14.0f, 0.68f, 0.86f, 1.08f, 1.05f, -0.06f, 0.98f));
    v.push_back(MakeProfile("Taiga / Pine", "taiga, windswept, spruce", 0, 1, 0.36f, 0.60f, 0.98f, 0.56f, 0.78f, 1.04f, 0.50f, 6.5f, 188.0f, 0.28f, 0.95f, 0.98f, 1.02f, 0.44f, 0.70f, 1.02f, 1.25f, 0.85f, 14.0f, 0.74f, 0.92f, 1.04f, 0.95f, -0.04f, 0.98f));
    v.push_back(MakeProfile("Cherry Grove", "cherry", 0, 0, 0.88f, 0.66f, 1.04f, 1.36f, 0.78f, 1.02f, 0.40f, 6.0f, 194.0f, 0.28f, 1.14f, 0.92f, 1.02f, 1.30f, 0.70f, 0.96f, 1.15f, 0.65f, 12.0f, 0.88f, 1.00f, 1.06f, 1.15f, 0.05f, 1.03f));
    v.push_back(MakeProfile("Pale Garden", "pale_garden, pale", 0, 3, 0.54f, 0.58f, 0.66f, 0.64f, 0.68f, 0.74f, 0.68f, 7.5f, 182.0f, 0.36f, 0.72f, 0.74f, 0.76f, 0.60f, 0.64f, 0.70f, 1.90f, 2.00f, 20.0f, 0.74f, 0.80f, 0.82f, 0.65f, -0.04f, 0.86f));
    v.push_back(MakeProfile("Ocean / Coastal", "ocean, beach, river", 0, 2, 0.20f, 0.62f, 1.18f, 0.48f, 0.92f, 1.18f, 0.38f, 5.5f, 198.0f, 0.24f, 1.00f, 1.02f, 1.04f, 0.36f, 0.84f, 1.18f, 0.95f, 0.40f, 8.0f, 0.75f, 1.08f, 1.05f, 1.25f, 0.00f, 1.03f));
    v.push_back(MakeProfile("Mushroom Fields", "mushroom", 0, 0, 0.74f, 0.46f, 1.18f, 1.08f, 0.68f, 1.26f, 0.46f, 6.5f, 192.0f, 0.28f, 1.04f, 0.90f, 1.14f, 0.94f, 0.52f, 1.24f, 1.20f, 0.70f, 14.0f, 0.90f, 0.84f, 1.10f, 1.05f, 0.02f, 1.03f));
    v.push_back(MakeProfile("Nether Wastes (hell)", "hell, nether_wastes", 1, 0, 0.95f, 0.14f, 0.08f, 0.95f, 0.14f, 0.08f, 0.0f, 3.0f, 192.0f, 0.0f, 0.95f, 0.22f, 0.14f, 0.95f, 0.14f, 0.08f, 1.45f, 0.80f, 18.0f, 0.82f, 0.42f, 0.28f, 0.60f, 0.06f, 1.02f));
    v.push_back(MakeProfile("Soul Sand Valley", "soulsand_valley, soul_sand", 1, 0, 0.14f, 0.52f, 0.68f, 0.14f, 0.52f, 0.68f, 0.0f, 3.0f, 192.0f, 0.0f, 0.22f, 0.56f, 0.70f, 0.20f, 0.50f, 0.66f, 1.45f, 1.00f, 24.0f, 0.36f, 0.68f, 0.78f, 0.50f, -0.06f, 1.02f));
    v.push_back(MakeProfile("Crimson Forest", "crimson", 1, 0, 0.90f, 0.10f, 0.18f, 0.90f, 0.10f, 0.18f, 0.0f, 3.0f, 192.0f, 0.0f, 0.90f, 0.16f, 0.22f, 0.90f, 0.10f, 0.18f, 1.65f, 1.00f, 20.0f, 0.85f, 0.35f, 0.25f, 0.60f, 0.05f, 1.03f));
    v.push_back(MakeProfile("Warped Forest", "warped", 1, 0, 0.08f, 0.64f, 0.68f, 0.08f, 0.64f, 0.68f, 0.0f, 3.0f, 192.0f, 0.0f, 0.16f, 0.68f, 0.72f, 0.08f, 0.64f, 0.68f, 1.55f, 1.00f, 18.0f, 0.30f, 0.82f, 0.86f, 0.70f, -0.05f, 1.03f));
    v.push_back(MakeProfile("Basalt Deltas", "basalt", 1, 0, 0.42f, 0.36f, 0.46f, 0.42f, 0.36f, 0.46f, 0.0f, 3.0f, 192.0f, 0.0f, 0.48f, 0.42f, 0.50f, 0.42f, 0.36f, 0.46f, 1.75f, 1.10f, 22.0f, 0.60f, 0.55f, 0.58f, 0.50f, -0.02f, 0.92f));
    v.push_back(MakeProfile("The End", "the_end", 2, 0, 0.05f, 0.02f, 0.11f, 0.14f, 0.05f, 0.24f, 0.0f, 3.0f, 192.0f, 0.0f, 0.40f, 0.22f, 0.62f, 0.032f, 0.014f, 0.062f, 1.15f, 0.40f, 16.0f, 0.52f, 0.36f, 0.78f, 0.80f, -0.03f, 1.02f));
    v.push_back(MakeProfile("Deep Dark / Caves", "deep_dark, lush_caves, dripstone", 0, 0, 0.16f, 0.34f, 0.42f, 0.16f, 0.34f, 0.42f, 0.35f, 5.5f, 192.0f, 0.20f, 0.82f, 0.92f, 0.96f, 0.16f, 0.38f, 0.46f, 1.10f, 0.60f, 16.0f, 0.68f, 0.88f, 0.94f, 0.85f, -0.03f, 0.98f));
    return v;
}

void ClampProfile(BiomeAtmosphereProfile& p) noexcept {
    if (p.name.empty()) p.name = "Unnamed Archetype";
    p.dimensionFilter    = std::clamp(p.dimensionFilter, -1, 2);
    p.cloudNoiseType     = std::clamp(p.cloudNoiseType, 0, kCloudNoiseTypeCount - 1);
    p.cloudCoverage      = std::clamp(p.cloudCoverage, 0.0f, 1.0f);
    p.cloudThickness     = std::clamp(p.cloudThickness, 1.0f, 14.0f);
    p.cloudAltitude      = std::clamp(p.cloudAltitude, 140.0f, 250.0f);
    p.cloudUpperCoverage = std::clamp(p.cloudUpperCoverage, 0.0f, 0.8f);
    p.fogDensityScale    = std::clamp(p.fogDensityScale, 0.0f, 3.0f);
    p.groundMistDensity  = std::clamp(p.groundMistDensity, 0.0f, 3.0f);
    p.groundMistHeight   = std::clamp(p.groundMistHeight, 2.0f, 40.0f);
    p.waterClarityScale  = std::clamp(p.waterClarityScale, 0.2f, 2.0f);
    p.colorGradeTemp     = std::clamp(p.colorGradeTemp, -0.25f, 0.25f);
    p.colorGradeSat      = std::clamp(p.colorGradeSat, 0.6f, 1.25f);
    for (float& c : p.ambientTint) c = std::clamp(c, 0.1f, 3.0f);
    p.ambientFloor       = std::clamp(p.ambientFloor, 0.0f, 3.0f);
    for (auto& kf : p.todKeyframes) {
        for (float& c : kf.skyTint) c = std::clamp(c, 0.1f, 3.0f);
        for (float& c : kf.fogTint) c = std::clamp(c, 0.1f, 3.0f);
        for (float& c : kf.sunTint) c = std::clamp(c, 0.1f, 3.0f);
        kf.fogDensityMult   = std::clamp(kf.fogDensityMult, 0.1f, 3.0f);
        kf.sunIntensityMult = std::clamp(kf.sunIntensityMult, 0.0f, 3.0f);
    }
}

bool ParseObjectArray(const std::string& json, std::vector<BiomeAtmosphereProfile>& out) {
    out.clear();
    size_t pos = 0;
    while (true) {
        const size_t objStart = json.find('{', pos);
        if (objStart == std::string::npos) break;
        const size_t objEnd = json.find('}', objStart);
        if (objEnd == std::string::npos) break;
        const std::string body = json.substr(objStart + 1, objEnd - objStart - 1);
        pos = objEnd + 1;

        BiomeAtmosphereProfile p{};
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
                if      (key == "name")               { p.name = val; hasName = true; }
                else if (key == "matchTokens")        p.matchTokens = val;
                else if (key == "dimensionFilter")    p.dimensionFilter = std::stoi(val);
                else if (key == "cloudNoiseType")     p.cloudNoiseType = std::stoi(val);
                else if (key == "skyZenithR")         p.skyZenithTint[0] = std::stof(val);
                else if (key == "skyZenithG")         p.skyZenithTint[1] = std::stof(val);
                else if (key == "skyZenithB")         p.skyZenithTint[2] = std::stof(val);
                else if (key == "skyHorizonR")        p.skyHorizonTint[0] = std::stof(val);
                else if (key == "skyHorizonG")        p.skyHorizonTint[1] = std::stof(val);
                else if (key == "skyHorizonB")        p.skyHorizonTint[2] = std::stof(val);
                else if (key == "cloudCoverage")      p.cloudCoverage = std::stof(val);
                else if (key == "cloudThickness")     p.cloudThickness = std::stof(val);
                else if (key == "cloudAltitude")      p.cloudAltitude = std::stof(val);
                else if (key == "cloudUpperCoverage") p.cloudUpperCoverage = std::stof(val);
                else if (key == "cloudTintR")         p.cloudTint[0] = std::stof(val);
                else if (key == "cloudTintG")         p.cloudTint[1] = std::stof(val);
                else if (key == "cloudTintB")         p.cloudTint[2] = std::stof(val);
                else if (key == "fogColorR")          p.fogColor[0] = std::stof(val);
                else if (key == "fogColorG")          p.fogColor[1] = std::stof(val);
                else if (key == "fogColorB")          p.fogColor[2] = std::stof(val);
                else if (key == "fogDensityScale")    p.fogDensityScale = std::stof(val);
                else if (key == "groundMistDensity")  p.groundMistDensity = std::stof(val);
                else if (key == "groundMistHeight")   p.groundMistHeight = std::stof(val);
                else if (key == "waterTintR")         p.waterTint[0] = std::stof(val);
                else if (key == "waterTintG")         p.waterTint[1] = std::stof(val);
                else if (key == "waterTintB")         p.waterTint[2] = std::stof(val);
                else if (key == "waterClarityScale")  p.waterClarityScale = std::stof(val);
                else if (key == "colorGradeTemp")     p.colorGradeTemp = std::stof(val);
                else if (key == "colorGradeSat")      p.colorGradeSat = std::stof(val);
                else if (key == "ambientTintR")       p.ambientTint[0] = std::stof(val);
                else if (key == "ambientTintG")       p.ambientTint[1] = std::stof(val);
                else if (key == "ambientTintB")       p.ambientTint[2] = std::stof(val);
                else if (key == "ambientFloor")       p.ambientFloor = std::stof(val);
                else if (key.rfind("tod", 0) == 0 && key.size() > 5 && key[3] >= '0' && key[3] <= '3' && key[4] == '_') {
                    const int k = key[3] - '0';
                    const std::string_view sub(key.data() + 5, key.size() - 5);
                    if      (sub == "skyR")     p.todKeyframes[k].skyTint[0] = std::stof(val);
                    else if (sub == "skyG")     p.todKeyframes[k].skyTint[1] = std::stof(val);
                    else if (sub == "skyB")     p.todKeyframes[k].skyTint[2] = std::stof(val);
                    else if (sub == "fogR")     p.todKeyframes[k].fogTint[0] = std::stof(val);
                    else if (sub == "fogG")     p.todKeyframes[k].fogTint[1] = std::stof(val);
                    else if (sub == "fogB")     p.todKeyframes[k].fogTint[2] = std::stof(val);
                    else if (sub == "sunR")     p.todKeyframes[k].sunTint[0] = std::stof(val);
                    else if (sub == "sunG")     p.todKeyframes[k].sunTint[1] = std::stof(val);
                    else if (sub == "sunB")     p.todKeyframes[k].sunTint[2] = std::stof(val);
                    else if (sub == "fogMult")  p.todKeyframes[k].fogDensityMult = std::stof(val);
                    else if (sub == "sunMult")  p.todKeyframes[k].sunIntensityMult = std::stof(val);
                }
            } catch (...) {
            }
        }
        if (hasName) {
            ClampProfile(p);
            out.push_back(std::move(p));
        }
    }
    return !out.empty();
}

} // namespace

BiomeArchetypeStore::BiomeArchetypeStore() : mProfiles(MakeDefaultBiomeProfiles()) {}

BiomeArchetypeStore& BiomeArchetypeStore::Instance() noexcept {
    static BiomeArchetypeStore* inst = new BiomeArchetypeStore();
    return *inst;
}

void BiomeArchetypeStore::Initialize(const std::filesystem::path& modDirectory) {
    std::lock_guard<std::mutex> lock(mMutex);
    if (mInitialized) return;
    mJsonPath = modDirectory / L"vanillart_biomes.json";
    std::error_code ec;
    if (std::filesystem::exists(mJsonPath, ec)) {
        std::ifstream in(mJsonPath);
        if (in.is_open()) {
            std::ostringstream ss;
            ss << in.rdbuf();
            std::vector<BiomeAtmosphereProfile> loaded;
            if (ParseObjectArray(ss.str(), loaded)) {
                mProfiles = std::move(loaded);
            }
        }
    }
    if (mProfiles.empty()) mProfiles = MakeDefaultBiomeProfiles();
    mInitialized = true;
    mVersion.fetch_add(1ull, std::memory_order_release);
}

bool BiomeArchetypeStore::Load(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in.is_open()) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    std::vector<BiomeAtmosphereProfile> loaded;
    if (!ParseObjectArray(ss.str(), loaded)) return false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mProfiles = std::move(loaded);
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
    return true;
}

bool BiomeArchetypeStore::Save(const std::filesystem::path& path) const {
    std::vector<BiomeAtmosphereProfile> copy;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        copy = mProfiles;
    }
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) return false;
    out << "[\n";
    for (size_t i = 0; i < copy.size(); ++i) {
        const auto& p = copy[i];
        out << "  {\n";
        out << "    \"name\": \"" << EscapeJson(p.name) << "\",\n";
        out << "    \"matchTokens\": \"" << EscapeJson(p.matchTokens) << "\",\n";
        out << "    \"dimensionFilter\": " << p.dimensionFilter << ",\n";
        out << "    \"cloudNoiseType\": " << p.cloudNoiseType << ",\n";
        out << "    \"skyZenithR\": " << p.skyZenithTint[0] << ", \"skyZenithG\": " << p.skyZenithTint[1] << ", \"skyZenithB\": " << p.skyZenithTint[2] << ",\n";
        out << "    \"skyHorizonR\": " << p.skyHorizonTint[0] << ", \"skyHorizonG\": " << p.skyHorizonTint[1] << ", \"skyHorizonB\": " << p.skyHorizonTint[2] << ",\n";
        out << "    \"cloudCoverage\": " << p.cloudCoverage << ", \"cloudThickness\": " << p.cloudThickness << ", \"cloudAltitude\": " << p.cloudAltitude << ", \"cloudUpperCoverage\": " << p.cloudUpperCoverage << ",\n";
        out << "    \"cloudTintR\": " << p.cloudTint[0] << ", \"cloudTintG\": " << p.cloudTint[1] << ", \"cloudTintB\": " << p.cloudTint[2] << ",\n";
        out << "    \"fogColorR\": " << p.fogColor[0] << ", \"fogColorG\": " << p.fogColor[1] << ", \"fogColorB\": " << p.fogColor[2] << ",\n";
        out << "    \"fogDensityScale\": " << p.fogDensityScale << ", \"groundMistDensity\": " << p.groundMistDensity << ", \"groundMistHeight\": " << p.groundMistHeight << ",\n";
        out << "    \"waterTintR\": " << p.waterTint[0] << ", \"waterTintG\": " << p.waterTint[1] << ", \"waterTintB\": " << p.waterTint[2] << ", \"waterClarityScale\": " << p.waterClarityScale << ",\n";
        out << "    \"colorGradeTemp\": " << p.colorGradeTemp << ", \"colorGradeSat\": " << p.colorGradeSat << ",\n";
        out << "    \"ambientTintR\": " << p.ambientTint[0] << ", \"ambientTintG\": " << p.ambientTint[1] << ", \"ambientTintB\": " << p.ambientTint[2] << ", \"ambientFloor\": " << p.ambientFloor;
        for (int k = 0; k < 4; ++k) {
            const auto& kf = p.todKeyframes[k];
            out << ",\n    \"tod" << k << "_skyR\": " << kf.skyTint[0] << ", \"tod" << k << "_skyG\": " << kf.skyTint[1] << ", \"tod" << k << "_skyB\": " << kf.skyTint[2]
                << ", \"tod" << k << "_fogR\": " << kf.fogTint[0] << ", \"tod" << k << "_fogG\": " << kf.fogTint[1] << ", \"tod" << k << "_fogB\": " << kf.fogTint[2]
                << ", \"tod" << k << "_sunR\": " << kf.sunTint[0] << ", \"tod" << k << "_sunG\": " << kf.sunTint[1] << ", \"tod" << k << "_sunB\": " << kf.sunTint[2]
                << ", \"tod" << k << "_fogMult\": " << kf.fogDensityMult << ", \"tod" << k << "_sunMult\": " << kf.sunIntensityMult;
        }
        out << "\n";
        out << "  }" << (i + 1 < copy.size() ? "," : "") << "\n";
    }
    out << "]\n";
    return out.good();
}

bool BiomeArchetypeStore::Save() const {
    std::filesystem::path p;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        p = mJsonPath;
    }
    return !p.empty() && Save(p);
}

void BiomeArchetypeStore::ResetDefaults(bool persist) {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mProfiles = MakeDefaultBiomeProfiles();
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
    if (persist) Save();
}

std::vector<BiomeAtmosphereProfile> BiomeArchetypeStore::Snapshot() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mProfiles;
}

int BiomeArchetypeStore::Count() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return static_cast<int>(mProfiles.size());
}

BiomeAtmosphereProfile BiomeArchetypeStore::GetProfile(int idx) const {
    std::lock_guard<std::mutex> lock(mMutex);
    if (mProfiles.empty()) return BiomeAtmosphereProfile{};
    const int safe = (idx >= 0 && idx < static_cast<int>(mProfiles.size())) ? idx : 0;
    return mProfiles[safe];
}

void BiomeArchetypeStore::UpdateProfile(int idx, const BiomeAtmosphereProfile& profile) {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (idx < 0 || idx >= static_cast<int>(mProfiles.size())) return;
        BiomeAtmosphereProfile clamped = profile;
        ClampProfile(clamped);
        mProfiles[idx] = std::move(clamped);
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
}

int BiomeArchetypeStore::AddArchetype(int cloneFromIdx) {
    int newIdx = 0;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        BiomeAtmosphereProfile p = (cloneFromIdx >= 0 && cloneFromIdx < static_cast<int>(mProfiles.size()))
            ? mProfiles[cloneFromIdx]
            : BiomeAtmosphereProfile{};
        p.name = "Custom Archetype " + std::to_string(mProfiles.size() + 1);
        p.matchTokens.clear();
        mProfiles.push_back(std::move(p));
        newIdx = static_cast<int>(mProfiles.size()) - 1;
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
    return newIdx;
}

bool BiomeArchetypeStore::RemoveArchetype(int idx) {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (idx <= 0 || idx >= static_cast<int>(mProfiles.size())) return false;
        mProfiles.erase(mProfiles.begin() + idx);
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
    return true;
}

bool BiomeArchetypeStore::AssignBiomeToArchetype(std::string_view biomeName, int targetIdx) {
    const std::string tok = ToLowerAscii(TrimAscii(biomeName));
    if (tok.empty() || tok == "unknown") return false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (targetIdx < 0 || targetIdx >= static_cast<int>(mProfiles.size())) return false;
        for (size_t i = 0; i < mProfiles.size(); ++i) {
            std::vector<std::string> toks = SplitTokens(mProfiles[i].matchTokens);
            toks.erase(std::remove(toks.begin(), toks.end(), tok), toks.end());
            if (static_cast<int>(i) == targetIdx) {
                toks.insert(toks.begin(), tok);
            }
            mProfiles[i].matchTokens = JoinTokens(toks);
        }
    }
    mVersion.fetch_add(1ull, std::memory_order_release);
    return true;
}

BiomeAtmosphereProfile BiomeArchetypeStore::ResolveProfile(std::string_view rawName, int dimId) const {
    const std::string name = ToLowerAscii(TrimAscii(rawName));
    std::lock_guard<std::mutex> lock(mMutex);
    if (mProfiles.empty()) return BiomeAtmosphereProfile{};

    // 1. Exact token match (respecting dimensionFilter)
    if (!name.empty()) {
        for (const auto& p : mProfiles) {
            if (p.dimensionFilter != -1 && p.dimensionFilter != dimId) continue;
            for (const std::string& tok : SplitTokens(p.matchTokens)) {
                if (name == tok) return p;
            }
        }
        // 2. Substring match (skip index 0 fallback so specific archetypes win first)
        for (size_t i = 1; i < mProfiles.size(); ++i) {
            const auto& p = mProfiles[i];
            if (p.dimensionFilter != -1 && p.dimensionFilter != dimId) continue;
            for (const std::string& tok : SplitTokens(p.matchTokens)) {
                if (name.find(tok) != std::string::npos) return p;
            }
        }
    }

    // 3. Dimension fallback
    for (const auto& p : mProfiles) {
        if (p.dimensionFilter == dimId) return p;
    }
    return mProfiles[0];
}

bool BiomeArchetypeStore::ExportCppDefaults(const std::filesystem::path& outPath, std::string* outActualPath) const {
    std::vector<BiomeAtmosphereProfile> copy;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        copy = mProfiles;
    }
    std::filesystem::path target = outPath;
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    std::ofstream out(target, std::ios::trunc);
    if (!out.is_open()) {
        char* tmpEnv = nullptr;
        size_t tmpLen = 0;
        if (_dupenv_s(&tmpEnv, &tmpLen, "TEMP") == 0 && tmpEnv != nullptr) {
            target = std::filesystem::path(tmpEnv) / L"vanillart_biome_defaults.h";
            std::free(tmpEnv);
            out.open(target, std::ios::trunc);
        }
    }
    if (!out.is_open()) return false;
    if (outActualPath) *outActualPath = target.string();

    out << std::fixed << std::setprecision(2);
    out << "// Auto-generated by VanillaRT F8 Biome Editor\n";
    out << "// Total archetypes: " << copy.size() << "\n";
    for (const auto& p : copy) {
        out << "v.push_back(MakeProfile(\"" << EscapeJson(p.name) << "\", \"" << EscapeJson(p.matchTokens) << "\", "
            << p.dimensionFilter << ", " << p.cloudNoiseType << ", "
            << p.skyZenithTint[0] << "f, " << p.skyZenithTint[1] << "f, " << p.skyZenithTint[2] << "f, "
            << p.skyHorizonTint[0] << "f, " << p.skyHorizonTint[1] << "f, " << p.skyHorizonTint[2] << "f, "
            << p.cloudCoverage << "f, " << p.cloudThickness << "f, " << p.cloudAltitude << "f, " << p.cloudUpperCoverage << "f, "
            << p.cloudTint[0] << "f, " << p.cloudTint[1] << "f, " << p.cloudTint[2] << "f, "
            << p.fogColor[0] << "f, " << p.fogColor[1] << "f, " << p.fogColor[2] << "f, "
            << p.fogDensityScale << "f, " << p.groundMistDensity << "f, " << p.groundMistHeight << "f, "
            << p.waterTint[0] << "f, " << p.waterTint[1] << "f, " << p.waterTint[2] << "f, " << p.waterClarityScale << "f, "
            << p.colorGradeTemp << "f, " << p.colorGradeSat << "f));\n";
    }
    return out.good();
}

std::string BiomeArchetypeStore::JsonPathUtf8() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mJsonPath.string();
}

} // namespace vanillart::core
