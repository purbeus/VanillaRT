#include "standalone/BedrockOffsets.h"
#include "core/LogDir.h"
#include "standalone/PatternScanner.h"

#include <Windows.h>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>

namespace vibrantpt::standalone {

namespace {

std::string TempPathOf(const char* filename) {
    char tmp[MAX_PATH]{};
    const DWORD n = vibrantpt::core::GetLogDirA(MAX_PATH, tmp);
    if (n > 0u && n < MAX_PATH - 64u) {
        return std::string(tmp) + filename;
    }
    return std::string(filename);
}

// Minimal, safe JSON string-map / section extractor (no external JSON dependency).
std::string ReadFileText(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::in);
    if (!in.is_open()) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string ExtractBraceBlock(const std::string& json, size_t openBracePos) {
    if (openBracePos >= json.size() || json[openBracePos] != '{') return {};
    int depth = 0;
    bool inStr = false;
    for (size_t i = openBracePos; i < json.size(); ++i) {
        const char c = json[i];
        if (c == '"' && (i == 0u || json[i - 1u] != '\\')) {
            inStr = !inStr;
            continue;
        }
        if (inStr) continue;
        if (c == '{') ++depth;
        else if (c == '}') {
            --depth;
            if (depth == 0) return json.substr(openBracePos, i - openBracePos + 1u);
        }
    }
    return {};
}

std::unordered_map<std::string, std::string> ParseFlatStringObject(const std::string& obj) {
    std::unordered_map<std::string, std::string> out;
    size_t i = 0u;
    auto skipWs = [&]() {
        while (i < obj.size() && std::isspace(static_cast<unsigned char>(obj[i]))) ++i;
    };
    auto readQuoted = [&]() -> std::string {
        skipWs();
        if (i >= obj.size() || obj[i] != '"') return {};
        ++i;
        std::string s;
        while (i < obj.size() && obj[i] != '"') {
            if (obj[i] == '\\' && i + 1u < obj.size()) ++i;
            s.push_back(obj[i++]);
        }
        if (i < obj.size() && obj[i] == '"') ++i;
        return s;
    };
    while (i < obj.size()) {
        skipWs();
        if (i < obj.size() && obj[i] == '"') {
            std::string k = readQuoted();
            skipWs();
            if (i < obj.size() && obj[i] == ':') {
                ++i;
                skipWs();
                if (i < obj.size() && obj[i] == '"') {
                    std::string v = readQuoted();
                    if (!k.empty()) out[k] = v;
                }
            }
        }
        ++i;
    }
    return out;
}

std::unordered_map<std::string, uint32_t> ParseFlatUintObject(const std::string& obj) {
    std::unordered_map<std::string, uint32_t> out;
    size_t i = 0u;
    auto skipWs = [&]() {
        while (i < obj.size() && std::isspace(static_cast<unsigned char>(obj[i]))) ++i;
    };
    auto readQuoted = [&]() -> std::string {
        skipWs();
        if (i >= obj.size() || obj[i] != '"') return {};
        ++i;
        std::string s;
        while (i < obj.size() && obj[i] != '"') {
            if (obj[i] == '\\' && i + 1u < obj.size()) ++i;
            s.push_back(obj[i++]);
        }
        if (i < obj.size() && obj[i] == '"') ++i;
        return s;
    };
    while (i < obj.size()) {
        skipWs();
        if (i < obj.size() && obj[i] == '"') {
            std::string k = readQuoted();
            skipWs();
            if (i < obj.size() && obj[i] == ':') {
                ++i;
                skipWs();
                if (i < obj.size() && std::isdigit(static_cast<unsigned char>(obj[i]))) {
                    char* endPtr = nullptr;
                    const unsigned long val = std::strtoul(obj.c_str() + i, &endPtr, 0);
                    if (endPtr != obj.c_str() + i && !k.empty()) {
                        out[k] = static_cast<uint32_t>(val);
                        i = static_cast<size_t>(endPtr - obj.c_str());
                        continue;
                    }
                }
            }
        }
        ++i;
    }
    return out;
}

} // namespace

bool BedrockOffsets::LoadAndScan(const std::filesystem::path& modDir) noexcept {
    uintptr_t textStart = 0u;
    size_t    textSize  = 0u;
    uint32_t  ts = 0u, soi = 0u;
    if (!PatternScanner::GetHostTextSection(mModuleBase, textStart, textSize, ts, soi)) {
        return false;
    }

    char keyBuf[32]{};
    std::snprintf(keyBuf, sizeof(keyBuf), "%08X_%08X", ts, soi);
    mHostPeKey = keyBuf;

    const std::filesystem::path jsonPath = modDir / "offsets.json";
    const std::string text = ReadFileText(jsonPath);

    std::unordered_map<std::string, std::string> signatures;
    std::unordered_map<std::string, uintptr_t>   preRvas;

    if (!text.empty()) {
        if (const size_t sigPos = text.find("\"signatures\""); sigPos != std::string::npos) {
            const size_t b = text.find('{', sigPos);
            if (b != std::string::npos) {
                signatures = ParseFlatStringObject(ExtractBraceBlock(text, b));
            }
        }
        const std::string quotedKey = "\"" + mHostPeKey + "\"";
        size_t verPos = text.find(quotedKey);
        const bool exactPeMatch = (verPos != std::string::npos);
        if (!exactPeMatch) {
            const size_t lastVer = text.rfind("\"offsetsVerified\": true");
            if (lastVer != std::string::npos) {
                const size_t openB = text.rfind('{', lastVer);
                if (openB != std::string::npos) verPos = openB;
            }
        }
        if (verPos != std::string::npos) {
            const size_t vb = exactPeMatch ? text.find('{', verPos) : verPos;
            const std::string verBlock = (vb != std::string::npos) ? ExtractBraceBlock(text, vb) : std::string{};
            if (exactPeMatch && (verBlock.find("\"offsetsVerified\": true") != std::string::npos ||
                verBlock.find("\"offsetsVerified\":true") != std::string::npos)) {
                mOffsetsVerified = true;
            }
            if (exactPeMatch) if (const size_t rp = verBlock.find("\"rvas\""); rp != std::string::npos) {
                const size_t rb = verBlock.find('{', rp);
                if (rb != std::string::npos) {
                    for (const auto& [k, v] : ParseFlatStringObject(ExtractBraceBlock(verBlock, rb))) {
                        const uintptr_t rva = static_cast<uintptr_t>(std::strtoull(v.c_str(), nullptr, 0));
                        if (rva != 0u) preRvas[k] = rva;
                    }
                }
            }
            if (const size_t sp = verBlock.find("\"structs\""); sp != std::string::npos) {
                const size_t sb = verBlock.find('{', sp);
                if (sb != std::string::npos) {
                    const std::string structsBlock = ExtractBraceBlock(verBlock, sb);
                    auto loadStruct = [&](const char* clsName, auto applyFn) {
                        const std::string q = std::string("\"") + clsName + "\"";
                        const size_t cp = structsBlock.find(q);
                        if (cp == std::string::npos) return;
                        const size_t cb = structsBlock.find('{', cp);
                        if (cb == std::string::npos) return;
                        applyFn(ParseFlatUintObject(ExtractBraceBlock(structsBlock, cb)));
                    };
                    loadStruct("LevelRendererPlayer", [&](const auto& m) {
                        if (auto it = m.find("mCameraPos"); it != m.end()) mStructs.lrpCameraPos = it->second;
                        if (auto it = m.find("mCameraTargetPos"); it != m.end()) mStructs.lrpCameraTargetPos = it->second;
                        if (auto it = m.find("mDimension"); it != m.end()) mStructs.lrpDimension = it->second;
                    });
                    loadStruct("LevelRendererCamera", [&](const auto& m) {
                        if (auto it = m.find("mCameraPos"); it != m.end()) mStructs.lrcCameraPos = it->second;
                        if (auto it = m.find("mWorldSpaceCamera"); it != m.end()) mStructs.lrcWorldSpaceCamera = it->second;
                        if (auto it = m.find("mDimension"); it != m.end()) mStructs.lrcDimension = it->second;
                    });
                    loadStruct("ViewRenderObject", [&](const auto& m) {
                        if (auto it = m.find("mViewData"); it != m.end()) mStructs.vroViewData = it->second;
                    });
                    loadStruct("ViewRenderData", [&](const auto& m) {
                        if (auto it = m.find("mCameraPos"); it != m.end()) mStructs.vrdCameraPos = it->second;
                        if (auto it = m.find("mCameraTargetPos"); it != m.end()) mStructs.vrdCameraTargetPos = it->second;
                        if (auto it = m.find("mIsShadowPass"); it != m.end()) mStructs.vrdIsShadowPass = it->second;
                    });
                    loadStruct("mce::Camera", [&](const auto& m) {
                        if (auto it = m.find("viewMatrixStack"); it != m.end()) mStructs.camViewMatrixStack = it->second;
                        if (auto it = m.find("projectionMatrixStack"); it != m.end()) mStructs.camProjMatrixStack = it->second;
                        if (auto it = m.find("mPosition"); it != m.end()) mStructs.camPosition = it->second;
                        if (auto it = m.find("mAspectRatio"); it != m.end()) mStructs.camAspectRatio = it->second;
                        if (auto it = m.find("mFov"); it != m.end()) mStructs.camFov = it->second;
                        if (auto it = m.find("mZNear"); it != m.end()) mStructs.camZNear = it->second;
                        if (auto it = m.find("mZFar"); it != m.end()) mStructs.camZFar = it->second;
                    });
                    loadStruct("Dimension", [&](const auto& m) {
                        if (auto it = m.find("mLevel"); it != m.end()) mStructs.dimLevel = it->second;
                        if (auto it = m.find("mChunkSource"); it != m.end()) mStructs.dimChunkSource = it->second;
                        if (auto it = m.find("mWeather"); it != m.end()) mStructs.dimWeather = it->second;
                        if (auto it = m.find("getDimensionId_vidx"); it != m.end()) mStructs.dimGetDimIdVidx = it->second;
                    });
                    loadStruct("Weather", [&](const auto& m) {
                        if (auto it = m.find("mRainLevel"); it != m.end()) mStructs.weatherRainLevel = it->second;
                        if (auto it = m.find("mLightningLevel"); it != m.end()) mStructs.weatherLightningLevel = it->second;
                    });
                    loadStruct("ILevel", [&](const auto& m) {
                        if (auto it = m.find("getTime_vidx"); it != m.end()) mStructs.ilevelGetTimeVidx = it->second;
                    });
                    loadStruct("RenderChunkBuilder", [&](const auto& m) {
                        if (auto it = m.find("mLocalSource"); it != m.end()) mStructs.rcbLocalSource = it->second;
                    });
                    loadStruct("RenderChunkGeometry", [&](const auto& m) {
                        if (auto it = m.find("mPosition"); it != m.end()) mStructs.rcgPosition = it->second;
                    });
                    loadStruct("ChunkSource", [&](const auto& m) {
                        if (auto it = m.find("getExistingChunk_vidx"); it != m.end()) mStructs.csGetExistingChunkVidx = it->second;
                    });
                    loadStruct("LevelChunk", [&](const auto& m) {
                        if (auto it = m.find("mMin"); it != m.end()) mStructs.lcMin = it->second;
                        if (auto it = m.find("mMax"); it != m.end()) mStructs.lcMax = it->second;
                        if (auto it = m.find("mSubChunks"); it != m.end()) mStructs.lcSubChunks = it->second;
                        if (auto it = m.find("subChunkSize"); it != m.end()) mStructs.lcSubChunkSize = it->second;
                        if (auto it = m.find("mBiomeSubchunks"); it != m.end()) mStructs.lcBiomeSubchunks = it->second;
                        if (auto it = m.find("m2DBiomes"); it != m.end()) mStructs.lc2dBiomes = it->second;
                    });
                    loadStruct("SubChunk", [&](const auto& m) {
                        if (auto it = m.find("mBlocksReadPtr"); it != m.end()) mStructs.scBlocksReadPtr = it->second;
                    });
                    loadStruct("SubChunkStorage", [&](const auto& m) {
                        if (auto it = m.find("getElement_vidx"); it != m.end()) mStructs.scsGetElementVidx = it->second;
                    });
                    loadStruct("Block", [&](const auto& m) {
                        if (auto it = m.find("mBlockType"); it != m.end()) mStructs.blkBlockType = it->second;
                        if (auto it = m.find("mCachedComponentData"); it != m.end()) mStructs.blkCachedCompData = it->second;
                    });
                    loadStruct("BlockComponentDirectData", [&](const auto& m) {
                        if (auto it = m.find("mIsFullBlock"); it != m.end()) mStructs.bcddIsFullBlock = it->second;
                        if (auto it = m.find("mIsOpaqueFullBlock"); it != m.end()) mStructs.bcddIsOpaqueFullBlock = it->second;
                        if (auto it = m.find("mLightEmission"); it != m.end()) mStructs.bcddLightEmission = it->second;
                    });
                    loadStruct("BlockType", [&](const auto& m) {
                        if (auto it = m.find("mNameInfo"); it != m.end()) mStructs.btNameInfo = it->second;
                        if (auto it = m.find("mFullNameStrOffset"); it != m.end()) mStructs.btFullNameStrOffset = it->second;
                    });
                    loadStruct("Biome", [&](const auto& m) {
                        if (auto it = m.find("mNameDirect"); it != m.end()) mStructs.biomeNameDirect = it->second;
                    });
                }
            }
        }
    }

    // Tier 2: Check logs\offsets_cache.json if HostPeKey was not in offsets.json
    bool loadedFromTier2Cache = false;
    const std::string cachePath = TempPathOf("offsets_cache.json");
    if (!mOffsetsVerified && preRvas.empty()) {
        const std::string cacheText = ReadFileText(cachePath);
        if (!cacheText.empty()) {
            const std::string quotedKey = "\"" + mHostPeKey + "\"";
            if (const size_t cp = cacheText.find(quotedKey); cp != std::string::npos) {
                const size_t cb = cacheText.find('{', cp);
                const std::string cBlock = (cb != std::string::npos) ? ExtractBraceBlock(cacheText, cb) : std::string{};
                if (const size_t rp = cBlock.find("\"rvas\""); rp != std::string::npos) {
                    const size_t rb = cBlock.find('{', rp);
                    if (rb != std::string::npos) {
                        for (const auto& [k, v] : ParseFlatStringObject(ExtractBraceBlock(cBlock, rb))) {
                            const uintptr_t rva = static_cast<uintptr_t>(std::strtoull(v.c_str(), nullptr, 0));
                            if (rva != 0u) {
                                preRvas[k] = rva;
                                mResolvedRvas[k] = rva;
                            }
                        }
                        if (!mResolvedRvas.empty()) {
                            loadedFromTier2Cache = true;
                        }
                    }
                }
            }
        }
    }

    std::ofstream sigLog(TempPathOf("vibrantpt_sigscan.log"), std::ios::out | std::ios::trunc);
    if (sigLog.is_open()) {
        sigLog << "=== VibrantPT Standalone SigScan ===\n";
        sigLog << "HostKey=" << mHostPeKey
               << " Base=0x" << std::hex << mModuleBase
               << " TextStart=0x" << textStart
               << " TextSize=0x" << textSize << std::dec
               << " OffsetsJson=" << (text.empty() ? "MISSING" : "OK")
               << " PreVerified=" << (mOffsetsVerified ? 1 : 0)
               << " Tier2Cache=" << (loadedFromTier2Cache ? 1 : 0) << "\n\n";
    }

    std::unordered_map<std::string, uintptr_t> discoveredRvas = preRvas;

    if (!loadedFromTier2Cache) {
        for (const auto& [sym, pat] : signatures) {
            std::vector<uintptr_t> hits;
            const size_t cnt = PatternScanner::ScanTextUnique(pat.c_str(), hits, 4u);
            uintptr_t funcEntryRva = 0u;
            if (cnt == 1u) {
                funcEntryRva        = PatternScanner::ResolveFunctionStartRva(mModuleBase + hits[0], mModuleBase);
                discoveredRvas[sym] = funcEntryRva;
                mResolvedRvas[sym]  = funcEntryRva;
            } else if (mOffsetsVerified) {
                auto pit = preRvas.find(sym);
                if (pit != preRvas.end()) {
                    mResolvedRvas[sym] = pit->second;
                }
            }

            if (sigLog.is_open()) {
                sigLog << sym << " | matches=" << cnt;
                if (!hits.empty()) {
                    const uintptr_t logEntryRva = (funcEntryRva != 0u)
                        ? funcEntryRva
                        : PatternScanner::ResolveFunctionStartRva(mModuleBase + hits[0], mModuleBase);
                    sigLog << " | hitRva=0x" << std::hex << hits[0]
                           << " | funcEntryRva=0x" << logEntryRva << std::dec;
                }
                sigLog << "\n";
            }
        }

        // Persist Tier-2 automatic AOB results to logs\offsets_cache.json for unseen PE keys
        if (!mOffsetsVerified && !mResolvedRvas.empty()) {
            std::ofstream cacheOut(cachePath, std::ios::out | std::ios::trunc);
            if (cacheOut.is_open()) {
                cacheOut << "{\n  \"" << mHostPeKey << "\": {\n    \"rvas\": {\n";
                size_t idx = 0u;
                for (const auto& [sym, rva] : mResolvedRvas) {
                    cacheOut << "      \"" << sym << "\": \"0x" << std::hex << rva << std::dec << "\"";
                    if (++idx < mResolvedRvas.size()) cacheOut << ",";
                    cacheOut << "\n";
                }
                cacheOut << "    }\n  }\n}\n";
            }
        }
    }

    // Tier-2 automatic arming: if an unseen hotfix uniquely matched all 4 critical hooks via .pdata,
    // auto-verify so path tracing works on first launch without waiting for a manual offsets update.
    if (!mOffsetsVerified &&
        ResolveVA("LevelRendererCamera::$render") != 0u &&
        ResolveVA("LevelRendererCamera::$preRenderUpdate") != 0u &&
        ResolveVA("MouseDevice::feed") != 0u &&
        ResolveVA("RenderChunkBuilder::build") != 0u) {
        mOffsetsVerified = true;
        if (sigLog.is_open()) {
            sigLog << "\n[TIER2_AUTO_ARM] All 4 critical hooks resolved uniquely via .pdata; Stage 1+2 armed.\n";
        }
    }

    // Write logs\vibrantpt_discovered_offsets.json for Orchestrator lookahead
    std::ofstream disc(TempPathOf("vibrantpt_discovered_offsets.json"), std::ios::out | std::ios::trunc);
    if (disc.is_open()) {
        disc << "{\n  \"peKey\": \"" << mHostPeKey << "\",\n  \"rvas\": {\n";
        size_t idx = 0u;
        for (const auto& [sym, rva] : discoveredRvas) {
            disc << "    \"" << sym << "\": \"0x" << std::hex << rva << std::dec << "\"";
            if (++idx < discoveredRvas.size()) disc << ",";
            disc << "\n";
        }
        disc << "  }\n}\n";
    }

    return true;
}

bool BedrockOffsets::HasMinimumRequiredHooks() const noexcept {
    return ResolveVA("LevelRendererCamera::$render") != 0u &&
           ResolveVA("LevelRendererCamera::$preRenderUpdate") != 0u;
}

uintptr_t BedrockOffsets::ResolveVA(const char* symbolName) const noexcept {
    if (symbolName == nullptr || mModuleBase == 0u) return 0u;
    auto it = mResolvedRvas.find(symbolName);
    if (it == mResolvedRvas.end() || it->second == 0u) return 0u;
    return mModuleBase + it->second;
}

} // namespace vibrantpt::standalone
