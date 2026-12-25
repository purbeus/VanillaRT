#include "style/StylePackManager.h"
#include "core/AsyncLogger.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>

namespace vibrantpt::style {

namespace {

bool ExtractJsonString(const std::string& text, const std::string& key, std::string& out) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    pos = text.find('"', pos + 1);
    if (pos == std::string::npos) return false;
    ++pos;
    std::string val;
    while (pos < text.size() && text[pos] != '"') {
        if (text[pos] == '\\' && pos + 1 < text.size()) {
            ++pos;
        }
        val.push_back(text[pos++]);
    }
    out = std::move(val);
    return true;
}

bool ExtractJsonBool(const std::string& text, const std::string& key, bool& out) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
    if (text.compare(pos, 4, "true") == 0) { out = true; return true; }
    if (text.compare(pos, 5, "false") == 0) { out = false; return true; }
    return false;
}

bool ExtractJsonFloat(const std::string& text, const std::string& key, float& out) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
    char* endPtr = nullptr;
    const float v = std::strtof(text.c_str() + pos, &endPtr);
    if (endPtr == text.c_str() + pos || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool ExtractJsonObject(const std::string& text, const std::string& key, std::string& outBody) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find('{', pos + needle.size());
    if (pos == std::string::npos) return false;
    int depth = 0;
    size_t start = pos;
    for (size_t i = pos; i < text.size(); ++i) {
        if (text[i] == '{') ++depth;
        else if (text[i] == '}') {
            --depth;
            if (depth == 0) {
                outBody = text.substr(start, i - start + 1);
                return true;
            }
        }
    }
    return false;
}

void ParseFlatFloatMap(const std::string& objBody, std::unordered_map<std::string, float>& outMap) {
    size_t pos = 0;
    while (pos < objBody.size()) {
        size_t q1 = objBody.find('"', pos);
        if (q1 == std::string::npos) break;
        size_t q2 = objBody.find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        std::string k = objBody.substr(q1 + 1, q2 - q1 - 1);
        size_t colon = objBody.find(':', q2 + 1);
        if (colon == std::string::npos) break;
        size_t vPos = colon + 1;
        while (vPos < objBody.size() && std::isspace(static_cast<unsigned char>(objBody[vPos]))) ++vPos;
        char* endPtr = nullptr;
        const float v = std::strtof(objBody.c_str() + vPos, &endPtr);
        if (endPtr != objBody.c_str() + vPos) {
            if (std::isfinite(v)) {
                outMap[k] = v;
            }
            pos = static_cast<size_t>(endPtr - objBody.c_str());
        } else {
            pos = vPos + 1;
        }
    }
}

bool IsSafeRelativePath(const std::string& rel) noexcept {
    if (rel.empty()) return false;
    if (rel.find("..") != std::string::npos) return false;
    if (rel[0] == '/' || rel[0] == '\\' || (rel.size() >= 2 && rel[1] == ':')) return false;
    return true;
}

bool IsValidPackId(const std::string& id) noexcept {
    if (id.empty() || id.size() > 48u) return false;
    for (unsigned char c : id) {
        if (!std::isalnum(c) && c != '_' && c != '-') return false;
    }
    return true;
}

std::string ToLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

} // namespace

StylePackManager& StylePackManager::Instance() noexcept {
    static StylePackManager* sInstance = new StylePackManager();
    return *sInstance;
}

void StylePackManager::ResolveDirectoriesLocked() noexcept {
    if (mDirsResolved) return;
    mDirsResolved = true;
    HMODULE hSelf = nullptr;
    if (::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&StylePackManager::Instance),
            &hSelf) && hSelf != nullptr) {
        wchar_t modPath[MAX_PATH]{};
        const DWORD len = ::GetModuleFileNameW(hSelf, modPath, MAX_PATH);
        if (len > 0u && len < MAX_PATH) {
            mDllDir   = std::filesystem::path(modPath).parent_path();
            mPacksDir = mDllDir / L"packs";
            mSdkDir   = mDllDir / L"sdk";
        }
    }
}

std::filesystem::path StylePackManager::PacksDirectory() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mPacksDir;
}

std::filesystem::path StylePackManager::SdkDirectory() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mSdkDir;
}

bool StylePackManager::ParsePackJson(const std::filesystem::path& jsonPath, StylePackInfo& outInfo, std::string& outErr) const noexcept {
    try {
        std::error_code szEc;
        const auto fSz = std::filesystem::file_size(jsonPath, szEc);
        if (szEc || fSz == 0u || fSz > 262144u) {
            outErr = "Invalid or oversized pack.json (>256KB): " + jsonPath.string();
            return false;
        }
        std::ifstream ifs(jsonPath, std::ios::in | std::ios::binary);
        if (!ifs.is_open()) {
            outErr = "Failed to open " + jsonPath.string();
            return false;
        }
        std::ostringstream ss;
        ss << ifs.rdbuf();
        const std::string text = ss.str();

        float schemaVer = 0.0f;
        if (!ExtractJsonFloat(text, "schemaVersion", schemaVer) || static_cast<int>(schemaVer) != 1) {
            outErr = "Unsupported or missing schemaVersion (expected 1) in " + jsonPath.string();
            return false;
        }

        outInfo = StylePackInfo{};
        outInfo.folderPath = jsonPath.parent_path();
        if (!ExtractJsonString(text, "id", outInfo.id) || outInfo.id.empty()) {
            outInfo.id = outInfo.folderPath.filename().string();
        }
        if (!IsValidPackId(outInfo.id)) {
            outErr = "Rejected invalid or overlong pack id (>48 chars or illegal chars): " + outInfo.id;
            return false;
        }
        if (!ExtractJsonString(text, "name", outInfo.name) || outInfo.name.empty()) {
            outInfo.name = outInfo.id;
        }
        ExtractJsonString(text, "version", outInfo.version);
        ExtractJsonString(text, "author", outInfo.author);
        ExtractJsonString(text, "description", outInfo.description);

        std::string stylObj;
        if (ExtractJsonObject(text, "stylization", stylObj)) {
            auto& st = outInfo.stylization;
            ExtractJsonBool(stylObj, "texelLocked", st.texelLocked);
            ExtractJsonBool(stylObj, "preDlssShadowSnap", st.preDlssShadowSnap);
            ExtractJsonBool(stylObj, "postDlssTexelSnap", st.postDlssTexelSnap);
            ExtractJsonBool(stylObj, "generatedNormals", st.generatedNormals);
            ExtractJsonFloat(stylObj, "generatedNormalMult", st.generatedNormalMult);
            ExtractJsonFloat(stylObj, "generatedNormalSharpness", st.generatedNormalSharpness);
            ExtractJsonFloat(stylObj, "generatedNormalCrevice", st.generatedNormalCrevice);
            ExtractJsonBool(stylObj, "bayerCrush", st.bayerCrush);
            ExtractJsonFloat(stylObj, "bayerLevels", st.bayerLevels);
            ExtractJsonFloat(stylObj, "skySteps", st.skySteps);
            ExtractJsonFloat(stylObj, "skyDitherSize", st.skyDitherSize);
        }

        std::string ovObj;
        if (ExtractJsonObject(text, "overrides", ovObj)) {
            ParseFlatFloatMap(ovObj, outInfo.overrides);
        }

        bool hasShaders = false;
        std::string shObj;
        if (ExtractJsonObject(text, "shaders", shObj)) {
            static const char* kSlotKeys[4] = { "finalPost", "glassComposite", "translucent", "composite" };
            for (size_t i = 0; i < 4u; ++i) {
                std::string rel;
                if (ExtractJsonString(shObj, kSlotKeys[i], rel) && !rel.empty()) {
                    outInfo.shaderRelPaths[i] = rel;
                    hasShaders = true;
                }
            }
        }
        outInfo.tier = hasShaders ? StylePackTier::ShaderPack : StylePackTier::DataPack;
        return true;
    } catch (...) {
        outErr = "Exception parsing " + jsonPath.string();
        return false;
    }
}

void StylePackManager::ScanPacks() noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    ResolveDirectoriesLocked();
    mPacks.clear();
    mLastError.clear();

    // Index 0: Built-in VibrantPT Core (Pure PT — No Style Pack)
    StylePackInfo corePack{};
    corePack.id            = "vibrantpt_core";
    corePack.name          = "VibrantPT (Pure PT — No Style Pack)";
    corePack.version       = "1.0.0";
    corePack.author        = "VibrantPT";
    corePack.description   = "Pure physically based DXR 1.1 path tracing with smooth lighting, water, and glass.";
    corePack.tier          = StylePackTier::Core;
    corePack.isBuiltinCore = true;
    mPacks.push_back(std::move(corePack));

    std::error_code ec;
    if (!mPacksDir.empty() && std::filesystem::exists(mPacksDir, ec) && std::filesystem::is_directory(mPacksDir, ec)) {
        std::vector<StylePackInfo> discovered;
        std::unordered_map<std::string, bool> seenIds;
        seenIds["vibrantpt_core"] = true;
        for (const auto& entry : std::filesystem::directory_iterator(mPacksDir, ec)) {
            if (!entry.is_directory(ec)) continue;
            const auto jsonPath = entry.path() / L"pack.json";
            if (!std::filesystem::is_regular_file(jsonPath, ec)) continue;
            StylePackInfo info{};
            std::string err;
            if (ParsePackJson(jsonPath, info, err)) {
                const std::string lowerId = ToLowerAscii(info.id);
                if (seenIds.find(lowerId) != seenIds.end()) {
                    const std::string dupErr = "Rejected duplicate pack id: " + info.id;
                    mLastError = dupErr;
                    core::AsyncLogger::Instance().LogCalibration(("[STYLE_PACK] WARN: " + dupErr).c_str());
                    continue;
                }
                seenIds[lowerId] = true;
                discovered.push_back(std::move(info));
            } else {
                mLastError = err;
                core::AsyncLogger::Instance().LogCalibration(("[STYLE_PACK] WARN: " + err).c_str());
            }
        }
        std::sort(discovered.begin(), discovered.end(), [](const StylePackInfo& a, const StylePackInfo& b) {
            if (a.id == "dithertracer" && b.id != "dithertracer") return true;
            if (b.id == "dithertracer" && a.id != "dithertracer") return false;
            return a.name < b.name;
        });
        for (auto& d : discovered) {
            mPacks.push_back(std::move(d));
        }
    }
    mPackGeneration.fetch_add(1ull, std::memory_order_release);
}

bool StylePackManager::LoadSlotShader(
    const StylePackInfo&  pack,
    StyleShaderSlot       slot,
    std::vector<uint8_t>& outBytes,
    std::string&          outErr
) const noexcept {
    outBytes.clear();
    const std::string& rel = pack.shaderRelPaths[static_cast<size_t>(slot)];
    if (rel.empty()) return true;
    if (!IsSafeRelativePath(rel)) {
        outErr = "Rejected unsafe shader path: " + rel;
        return false;
    }
    const auto fullPath = pack.folderPath / std::filesystem::path(rel);
    std::error_code ec;
    const auto canonBase = std::filesystem::weakly_canonical(pack.folderPath, ec);
    const auto canonFile = std::filesystem::weakly_canonical(fullPath, ec);
    const auto relCheck  = std::filesystem::relative(canonFile, canonBase, ec);
    if (ec || relCheck.empty() || relCheck.wstring().rfind(L"..", 0) == 0u || !std::filesystem::is_regular_file(canonFile, ec)) {
        outErr = "Rejected missing or escaped shader file: " + rel;
        return false;
    }
    // S-10: Always inspect and open the canonicalized path canonFile (never the uncanonicalized fullPath)
    const std::string ext = canonFile.extension().string();
    if (_stricmp(ext.c_str(), ".cso") == 0 || _stricmp(ext.c_str(), ".dxil") == 0) {
        std::ifstream ifs(canonFile, std::ios::binary | std::ios::ate);
        if (!ifs.is_open()) { outErr = "Cannot open " + rel; return false; }
        const std::streamsize sz = ifs.tellg();
        if (sz < 64 || sz > (4 * 1024 * 1024)) { outErr = "Invalid DXIL/CSO size (64B..4MB): " + rel; return false; }
        ifs.seekg(0, std::ios::beg);
        outBytes.resize(static_cast<size_t>(sz));
        ifs.read(reinterpret_cast<char*>(outBytes.data()), sz);
        if (!ifs || std::memcmp(outBytes.data(), "DXBC", 4u) != 0) {
            outBytes.clear();
            outErr = "Invalid DXBC header in " + rel;
            return false;
        }
        return true;
    }
    outErr = "HLSL runtime compilation requires precompiled .cso or dxcompiler.dll alongside DLL (" + rel + ")";
    return false;
}

bool StylePackManager::ActivatePack(const std::string& packId, core::VibrantPtSettings& settings) noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    if (mPacks.empty()) {
        // Ensure core pack exists
        ResolveDirectoriesLocked();
    }
    const StylePackInfo* target = nullptr;
    for (const auto& p : mPacks) {
        if (p.id == packId) { target = &p; break; }
    }
    if (target == nullptr && !mPacks.empty()) {
        target = &mPacks[0]; // Graceful fallback to vibrantpt_core
    }
    if (target == nullptr) return false;

    mLastError.clear();
    mActivePackId = target->id;
    std::strncpy(settings.activeStylePack, target->id.c_str(), sizeof(settings.activeStylePack) - 1u);
    settings.activeStylePack[sizeof(settings.activeStylePack) - 1u] = '\0';

    // Step 1: Reset stylization knobs to Pure VibrantPT Core baseline
    settings.renderType             = 1; // Smooth PT
    settings.bayerCrush             = false;
    settings.preDlssShadowSnap      = false;
    settings.enablePostDlssSnap     = false;
    settings.enableGeneratedNormals = false;
    settings.skySteps               = 0.0f;
    settings.skyDitherSize          = 0.0f;

    // Step 2: Apply pack stylization if not builtin core
    if (!target->isBuiltinCore) {
        const auto& st = target->stylization;
        settings.renderType               = st.texelLocked ? 0 : 1;
        settings.preDlssShadowSnap        = st.preDlssShadowSnap;
        settings.enablePostDlssSnap       = st.postDlssTexelSnap;
        settings.enableGeneratedNormals   = st.generatedNormals;
        settings.generatedNormalMult      = st.generatedNormalMult;
        settings.generatedNormalSharpness = st.generatedNormalSharpness;
        settings.generatedNormalCrevice   = st.generatedNormalCrevice;
        settings.bayerCrush               = st.bayerCrush;
        settings.bayerLevels              = st.bayerLevels;
        settings.skySteps                 = st.skySteps;
        settings.skyDitherSize            = st.skyDitherSize;

        // Step 3: Apply optional overrides map
        for (const auto& [k, rawV] : target->overrides) {
            if (!std::isfinite(rawV)) continue;
            const float v = std::clamp(rawV, -4.0f, 16.0f);
            if (k == "sunIntensity" || k == "sunBrightness") settings.sunBrightness = std::clamp(v, 0.0f, 4.0f);
            else if (k == "ambientScale" || k == "ambientFloorScale") settings.ambientFloorScale = v;
            else if (k == "giBounceStrength") settings.giBounceStrength = v;
            else if (k == "fogDensity" || k == "distFogDensity") settings.distFogDensity = v;
            else if (k == "waterClarity") settings.waterClarity = v;
            else if (k == "waterReflectivity") settings.waterReflectivity = v;
            else if (k == "glassOpacity") settings.glassOpacity = v;
            else if (k == "bloomStrength") settings.bloomStrength = v;
            else if (k == "exposure" || k == "exposurePct") settings.exposurePct = v;
            else if (k == "saturation" || k == "saturationPct") settings.saturationPct = v;
            else if (k == "contrast" || k == "contrastPct") settings.contrastPct = v;
            else if (k == "vibrance") settings.vibrance = v;
            else if (k == "lowerCurve") settings.lowerCurve = v;
            else if (k == "upperCurve") settings.upperCurve = v;
            else if (k == "shadowLift") settings.shadowLift = v;
            else if (k == "highlightDesat") settings.highlightDesat = v;
            else if (k == "colorTemp") settings.colorTemp = v;
            else if (k == "colorTint") settings.colorTint = v;
            else if (k == "vignetteStrength") settings.vignetteStrength = v;
            else if (k == "toneMapMode") settings.toneMapMode = std::clamp(static_cast<int>(v), 0, 2);
            else if (k == "purkinjeStrength") settings.purkinjeStrength = v;
            else if (k == "starGlareStrength") settings.starGlareStrength = v;
            else if (k == "blocklightWarmth" || k == "blocklightR") settings.blocklightR = v;
            else if (k == "sunsetWarmth") settings.sunsetWarmth = v;
        }
    }

    // Step 4: Load any Tier 2 shader hook bytecodes
    for (uint32_t i = 0u; i < static_cast<uint32_t>(StyleShaderSlot::Count); ++i) {
        mSlotBytecodes[i].clear();
        if (!target->isBuiltinCore) {
            std::string err;
            if (!LoadSlotShader(*target, static_cast<StyleShaderSlot>(i), mSlotBytecodes[i], err)) {
                mLastError = err;
                core::AsyncLogger::Instance().LogCalibration(("[STYLE_PACK] WARN: " + err).c_str());
            }
        }
    }

    mPackGeneration.fetch_add(1ull, std::memory_order_release);
    mShaderGeneration.fetch_add(1ull, std::memory_order_release);
    return true;
}

bool StylePackManager::ReloadActivePack(core::VibrantPtSettings& settings) noexcept {
    const std::string curId = ActivePackId();
    ScanPacks();
    return ActivatePack(curId, settings);
}

std::vector<StylePackInfo> StylePackManager::Packs() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mPacks;
}

std::string StylePackManager::ActivePackId() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mActivePackId;
}

std::string StylePackManager::LastError() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mLastError;
}

void StylePackManager::SetSlotError(const std::string& err) noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    mLastError = err;
}

std::vector<uint8_t> StylePackManager::GetShaderBytecode(StyleShaderSlot slot) const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mSlotBytecodes[static_cast<size_t>(slot)];
}

} // namespace vibrantpt::style
