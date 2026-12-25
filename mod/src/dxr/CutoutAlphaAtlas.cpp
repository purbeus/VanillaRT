#include "dxr/CutoutAlphaAtlas.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <wincodec.h>
#include <windows.h>

namespace vibrantpt::dxr {

namespace {

bool DecodePngBytesTo16x16AlphaMask(
    IWICImagingFactory* factory,
    const uint8_t*      pngData,
    uint32_t            pngSize,
    uint32_t            outWords[8],
    bool&               outHasTransparency,
    HRESULT&            outErrHr
) noexcept {
    outHasTransparency = false;
    outErrHr           = S_OK;
    if (factory == nullptr || pngData == nullptr || pngSize < 8u) return false;

    Microsoft::WRL::ComPtr<IWICStream> stream;
    HRESULT hr = factory->CreateStream(&stream);
    if (FAILED(hr)) { outErrHr = hr; return false; }
    hr = stream->InitializeFromMemory(const_cast<BYTE*>(pngData), pngSize);
    if (FAILED(hr)) { outErrHr = hr; return false; }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr)) { outErrHr = hr; return false; }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0u, &frame);
    if (FAILED(hr)) { outErrHr = hr; return false; }

    UINT w = 0u, h = 0u;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0u || h == 0u || w > 1024u || h > 8192u) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> conv;
    hr = factory->CreateFormatConverter(&conv);
    if (FAILED(hr)) { outErrHr = hr; return false; }
    hr = conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) { outErrHr = hr; return false; }

    const UINT sampleH = (h > w) ? w : h;
    const UINT stride  = w * 4u;
    std::vector<uint8_t> pixels(static_cast<size_t>(stride) * sampleH);
    WICRect rc{ 0, 0, static_cast<INT>(w), static_cast<INT>(sampleH) };
    hr = conv->CopyPixels(&rc, stride, static_cast<UINT>(pixels.size()), pixels.data());
    if (FAILED(hr)) { outErrHr = hr; return false; }

    std::memset(outWords, 0, sizeof(uint32_t) * 8u);
    uint32_t solidCount = 0u;
    for (uint32_t iy = 0u; iy < 16u; ++iy) {
        const uint32_t py = (std::min)(sampleH - 1u, ((15u - iy) * sampleH) / 16u);
        for (uint32_t ix = 0u; ix < 16u; ++ix) {
            const uint32_t px = (std::min)(w - 1u, (ix * w) / 16u);
            const uint8_t alpha = pixels[static_cast<size_t>(py) * stride + static_cast<size_t>(px) * 4u + 3u];
            if (alpha >= 128u) {
                ++solidCount;
                const uint32_t wordIdx = iy >> 1u;
                const uint32_t bitIdx  = ((iy & 1u) * 16u) + ix;
                outWords[wordIdx] |= (1u << bitIdx);
            }
        }
    }
    outHasTransparency = (solidCount > 0u && solidCount < 256u);
    return true;
}

bool DecodeTgaBytesTo16x16AlphaMask(
    const uint8_t* tgaData,
    uint32_t       tgaSize,
    uint32_t       outWords[8],
    bool&          outHasTransparency
) noexcept {
    outHasTransparency = false;
    if (tgaData == nullptr || tgaSize < 18u) return false;
    const uint8_t idLen        = tgaData[0];
    const uint8_t colorMapType = tgaData[1];
    const uint8_t imgType      = tgaData[2];
    const uint32_t w           = static_cast<uint32_t>(tgaData[12]) | (static_cast<uint32_t>(tgaData[13]) << 8u);
    const uint32_t h           = static_cast<uint32_t>(tgaData[14]) | (static_cast<uint32_t>(tgaData[15]) << 8u);
    const uint8_t  bpp         = tgaData[16];
    const bool     topDown     = (tgaData[17] & 0x20u) != 0u;
    if (colorMapType != 0u || (imgType != 2u && imgType != 10u) || w == 0u || h == 0u || w > 1024u || h > 8192u) {
        return false;
    }
    if (bpp == 24u) {
        return true; // 24-bit TGA has no alpha channel -> solid
    }
    if (bpp != 32u) return false;

    const size_t totalPx = static_cast<size_t>(w) * static_cast<size_t>(h);
    size_t cursor = 18u + static_cast<size_t>(idLen);
    if (cursor > tgaSize) return false;
    std::vector<uint8_t> alphaBuf(totalPx, 255u);
    if (imgType == 2u) {
        if (cursor + totalPx * 4u > tgaSize) return false;
        for (size_t p = 0u; p < totalPx; ++p) {
            alphaBuf[p] = tgaData[cursor + p * 4u + 3u];
        }
    } else {
        size_t pxIdx = 0u;
        while (pxIdx < totalPx && cursor < tgaSize) {
            const uint8_t hdr = tgaData[cursor++];
            const uint32_t cnt = static_cast<uint32_t>(hdr & 0x7Fu) + 1u;
            if ((hdr & 0x80u) != 0u) {
                if (cursor + 4u > tgaSize) return false;
                const uint8_t a = tgaData[cursor + 3u];
                cursor += 4u;
                for (uint32_t k = 0u; k < cnt && pxIdx < totalPx; ++k) alphaBuf[pxIdx++] = a;
            } else {
                if (cursor + static_cast<size_t>(cnt) * 4u > tgaSize) return false;
                for (uint32_t k = 0u; k < cnt && pxIdx < totalPx; ++k) {
                    alphaBuf[pxIdx++] = tgaData[cursor + static_cast<size_t>(k) * 4u + 3u];
                }
                cursor += static_cast<size_t>(cnt) * 4u;
            }
        }
        if (pxIdx < totalPx) return false;
    }

    std::memset(outWords, 0, sizeof(uint32_t) * 8u);
    const uint32_t sampleH = (h > w) ? w : h;
    uint32_t solidCount = 0u;
    for (uint32_t iy = 0u; iy < 16u; ++iy) {
        const uint32_t pyTop = (std::min)(sampleH - 1u, ((15u - iy) * sampleH) / 16u);
        const uint32_t row   = topDown ? pyTop : (h - 1u - pyTop);
        for (uint32_t ix = 0u; ix < 16u; ++ix) {
            const uint32_t px = (std::min)(w - 1u, (ix * w) / 16u);
            if (alphaBuf[static_cast<size_t>(row) * w + px] >= 128u) {
                ++solidCount;
                outWords[iy >> 1u] |= (1u << (((iy & 1u) * 16u) + ix));
            }
        }
    }
    outHasTransparency = (solidCount > 0u && solidCount < 256u);
    return true;
}

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& outBytes, HRESULT& outErrHr) noexcept {
    outBytes.clear();
    outErrHr = S_OK;
    HANDLE hFile = CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        outErrHr = HRESULT_FROM_WIN32(GetLastError());
        return false;
    }
    LARGE_INTEGER fsz{};
    if (!GetFileSizeEx(hFile, &fsz) || fsz.QuadPart <= 0 || fsz.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(hFile);
        return false;
    }
    outBytes.resize(static_cast<size_t>(fsz.QuadPart));
    DWORD bytesRead = 0u;
    const BOOL ok = ReadFile(hFile, outBytes.data(), static_cast<DWORD>(outBytes.size()), &bytesRead, nullptr);
    CloseHandle(hFile);
    if (!ok || bytesRead == 0u) {
        outErrHr = HRESULT_FROM_WIN32(GetLastError());
        outBytes.clear();
        return false;
    }
    outBytes.resize(bytesRead);
    return true;
}

std::filesystem::path FindResourcePacksDir() noexcept {
    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0u) {
        std::filesystem::path p = std::filesystem::path(exePath).parent_path() / L"data" / L"resource_packs";
        std::error_code ec;
        if (std::filesystem::is_directory(p, ec)) return p;
    }
    std::filesystem::path fallback = L"C:\\XboxGames\\Minecraft for Windows\\Content\\data\\resource_packs";
    std::error_code ec;
    if (std::filesystem::is_directory(fallback, ec)) return fallback;
    return {};
}

} // namespace

CutoutAlphaAtlas& CutoutAlphaAtlas::Instance() noexcept {
    static CutoutAlphaAtlas s;
    return s;
}

void CutoutAlphaAtlas::InitializeFromHostExe(LogFn logFn) noexcept {
    std::lock_guard<std::mutex> lk(mMutex);
    if (mCpuInitialized) return;
    mCpuInitialized = true;

    // Mask 0 = all-ones dummy mask (solid fallback)
    mPackedMasks.assign(kWordsPerMask, 0xFFFFFFFFu);
    mMaskCount = 1u;

    // Prefer shared active-pack cutout masks from priority-5 BedrockInjector.dll (BedrockHostApiV2)
    // to eliminate duplicate .brarchive + WIC decoding and include active user resource packs!
    if (HMODULE hHost = ::GetModuleHandleW(L"BedrockInjector.dll")) {
        if (auto fn = reinterpret_cast<PFN_BedrockInjector_QueryHostApiV2>(::GetProcAddress(hHost, "BedrockInjector_QueryHostApiV2"))) {
            if (const BedrockHostApiV2* apiV2 = fn(BEDROCK_HOST_API_ABI_V2);
                apiV2 != nullptr && apiV2->GetCutoutMaskBuffer != nullptr && apiV2->LookupCutoutMaskId != nullptr) {
                const uint32_t* words = nullptr;
                uint32_t wordCount = 0u, maskCount = 0u;
                if (apiV2->GetCutoutMaskBuffer(&words, &wordCount, &maskCount) != 0 &&
                    words != nullptr && wordCount >= kWordsPerMask && maskCount > 1u) {
                    mPackedMasks.assign(words, words + wordCount);
                    mMaskCount = maskCount;
                    mHostApiV2 = apiV2;
                    if (logFn != nullptr) {
                        char buf[256]{};
                        std::snprintf(buf, sizeof(buf),
                                      "[CUTOUT_ATLAS] Adopted %u shared active-pack cutout masks (%u KB) from BedrockInjector.dll (zero duplicate decode)",
                                      mMaskCount - 1u,
                                      static_cast<uint32_t>((mPackedMasks.size() * sizeof(uint32_t) + 1023u) / 1024u));
                        logFn(buf);
                    }
                    return;
                }
            }
        }
    }

    const std::filesystem::path rpDir = FindResourcePacksDir();
    if (rpDir.empty()) return;

    std::vector<std::filesystem::path> packs;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(rpDir, ec)) {
        if (!entry.is_directory(ec)) continue;
        const std::string fname = entry.path().filename().string();
        if (fname.rfind("vanilla", 0) == 0 || fname.rfind("experimental", 0) == 0) {
            packs.push_back(entry.path());
        }
    }
    // Natural version-aware pack ordering: vanilla < vanilla_1.16 < vanilla_1.21.50 < vanilla_1.21.110 < vanilla_1.26.50
    auto parseVer = [](const std::filesystem::path& p) noexcept {
        std::vector<int> segs;
        const std::string s = p.filename().string();
        size_t i = 0;
        if (s.rfind("experimental", 0) == 0) segs.push_back(1);
        else segs.push_back(0);
        while (i < s.size()) {
            if (s[i] >= '0' && s[i] <= '9') {
                int v = 0;
                while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
                    v = v * 10 + (s[i] - '0');
                    ++i;
                }
                segs.push_back(v);
            } else {
                ++i;
            }
        }
        return std::pair<std::vector<int>, std::string>{ std::move(segs), s };
    };
    std::sort(packs.begin(), packs.end(), [&](const auto& a, const auto& b) {
        return parseVer(a) < parseVer(b);
    });

    // Collect latest PNG/TGA bytes per block texture stem across packs:
    // Bedrock 1.26 stores block PNGs/TGAs in <pack>/__brarchive/textures/blocks.brarchive + subdirectories.
    struct RawTexBytes {
        std::vector<uint8_t> bytes;
        bool                 isTga = false;
    };
    auto isIgnoredStem = [](std::string_view s) noexcept {
        return s.ends_with("_mer") || s.ends_with("_mers") || s.ends_with("_normal") ||
               s.ends_with("_heightmap") || s.ends_with("_carried") || s.ends_with("_colormap");
    };
    std::unordered_map<std::string, RawTexBytes> stemToTexBytes;
    auto loadBrarchive = [&](const std::filesystem::path& brPath) {
        std::vector<uint8_t> ar;
        HRESULT arHr = S_OK;
        if (ReadFileBytes(brPath.wstring(), ar, arHr) && ar.size() >= 16u) {
            uint32_t entryCount = 0u, version = 0u;
            std::memcpy(&entryCount, ar.data() + 8u, sizeof(uint32_t));
            std::memcpy(&version, ar.data() + 12u, sizeof(uint32_t));
            const uint64_t dataBase = 16ull + static_cast<uint64_t>(entryCount) * 256ull;
            if (version == 1u && entryCount > 0u && entryCount <= 32768u && dataBase <= ar.size()) {
                for (uint32_t ei = 0u; ei < entryCount; ++ei) {
                    const uint8_t* ent = ar.data() + 16u + static_cast<size_t>(ei) * 256u;
                    const uint8_t nameLen = ent[0];
                    if (nameLen < 5u || nameLen > 240u) continue;
                    std::string fname(reinterpret_cast<const char*>(ent + 1u), nameLen);
                    const bool isPng = fname.ends_with(".png");
                    const bool isTga = !isPng && fname.ends_with(".tga");
                    if (!isPng && !isTga) continue;
                    uint32_t relOff = 0u, sz = 0u;
                    std::memcpy(&relOff, ent + 248u, sizeof(uint32_t));
                    std::memcpy(&sz, ent + 252u, sizeof(uint32_t));
                    const uint64_t absOff = dataBase + relOff;
                    if (sz < 8u || absOff + sz > ar.size()) continue;
                    std::string stem = fname.substr(0, fname.size() - 4u);
                    if (const size_t slash = stem.find_last_of("/\\"); slash != std::string::npos) {
                        stem.erase(0, slash + 1u);
                    }
                    if (isIgnoredStem(stem)) continue;
                    auto& dst = stemToTexBytes[stem];
                    dst.bytes.assign(ar.data() + absOff, ar.data() + absOff + sz);
                    dst.isTga = isTga;
                }
            }
        }
    };
    for (const auto& pack : packs) {
        const std::filesystem::path brPath = pack / L"__brarchive" / L"textures" / L"blocks.brarchive";
        if (std::filesystem::is_regular_file(brPath, ec)) {
            loadBrarchive(brPath);
        }
        const std::filesystem::path brSubDir = pack / L"__brarchive" / L"textures" / L"blocks";
        if (std::filesystem::is_directory(brSubDir, ec)) {
            for (const auto& f : std::filesystem::recursive_directory_iterator(brSubDir, ec)) {
                if (f.is_regular_file(ec) && f.path().extension() == L".brarchive") {
                    loadBrarchive(f.path());
                }
            }
        }
        // 2. Also read any loose PNGs/TGAs under textures/blocks/
        const std::filesystem::path blkDir = pack / L"textures" / L"blocks";
        if (std::filesystem::is_directory(blkDir, ec)) {
            for (const auto& f : std::filesystem::recursive_directory_iterator(blkDir, ec)) {
                if (!f.is_regular_file(ec)) continue;
                const auto ext = f.path().extension();
                const bool isPng = (ext == L".png");
                const bool isTga = !isPng && (ext == L".tga");
                if (!isPng && !isTga) continue;
                const std::string stem = f.path().stem().string();
                if (isIgnoredStem(stem)) continue;
                std::vector<uint8_t> bytes;
                HRESULT fHr = S_OK;
                if (ReadFileBytes(f.path().wstring(), bytes, fHr)) {
                    stemToTexBytes[stem] = RawTexBytes{ std::move(bytes), isTga };
                }
            }
        }
    }

    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didInitCom = SUCCEEDED(hrCom);

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    HRESULT hrFactory = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hrFactory)) {
        hrFactory = CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    }
    HRESULT firstErrHr = S_OK;
    uint32_t opaqueSkipped = 0u;
    for (const auto& [stem, tex] : stemToTexBytes) {
        if (mMaskCount >= kMaxMasks) break;
        uint32_t words[kWordsPerMask]{};
        bool hasTrans = false;
        HRESULT errHr = S_OK;
        bool ok = false;
        if (tex.isTga) {
            ok = DecodeTgaBytesTo16x16AlphaMask(tex.bytes.data(), static_cast<uint32_t>(tex.bytes.size()), words, hasTrans);
        } else if (SUCCEEDED(hrFactory) && factory) {
            ok = DecodePngBytesTo16x16AlphaMask(factory.Get(), tex.bytes.data(), static_cast<uint32_t>(tex.bytes.size()), words, hasTrans, errHr);
        }
        if (ok) {
            if (hasTrans) {
                const uint32_t id = mMaskCount++;
                mNameToMaskId[stem] = id;
                mPackedMasks.insert(mPackedMasks.end(), words, words + kWordsPerMask);
            } else {
                ++opaqueSkipped;
            }
        } else if (firstErrHr == S_OK && FAILED(errHr)) {
            firstErrHr = errHr;
        }
    }

    if (didInitCom) {
        CoUninitialize();
    }

    if (logFn != nullptr) {
        auto idOf = [&](const char* k) noexcept -> uint32_t {
            auto it = mNameToMaskId.find(k);
            return (it != mNameToMaskId.end()) ? it->second : 0u;
        };
        char buf[448]{};
        std::snprintf(
            buf, sizeof(buf),
            "[CUTOUT_ATLAS] Loaded %u masks (%u KB) from %zu packs (tex=%zu opaque=%u facHr=0x%08X errHr=0x%08X): grass=%u tallB=%u tallT=%u fernT=%u poppy=%u warped_trap=%u mangrove_trap=%u copper_doorT=%u grate=%u",
            mMaskCount > 0u ? (mMaskCount - 1u) : 0u,
            static_cast<uint32_t>((mPackedMasks.size() * sizeof(uint32_t) + 1023u) / 1024u),
            packs.size(),
            stemToTexBytes.size(),
            opaqueSkipped,
            static_cast<unsigned>(hrFactory),
            static_cast<unsigned>(firstErrHr),
            LookupMaskId("short_grass"),
            LookupMaskId("tall_grass_bottom"),
            LookupMaskId("tall_grass_top"),
            LookupMaskId("large_fern_top"),
            LookupMaskId("poppy"),
            LookupMaskId("warped_trapdoor"),
            idOf("mangrove_trapdoor"),
            idOf("copper_door_top"),
            idOf("copper_grate")
        );
        logFn(buf);
    }
}

uint32_t CutoutAlphaAtlas::LookupMaskId(std::string_view shortName) const noexcept {
    if (shortName.empty()) return 0u;
    if (mHostApiV2 != nullptr && mHostApiV2->LookupCutoutMaskId != nullptr) {
        std::string tmp(shortName);
        return mHostApiV2->LookupCutoutMaskId(tmp.c_str());
    }
    if (mNameToMaskId.empty()) return 0u;
    std::string key(shortName);
    if (key.rfind("minecraft:", 0) == 0) key.erase(0, 10);
    if (key.rfind("waxed_", 0) == 0)     key.erase(0, 6);

    auto findKey = [&](const std::string& k) noexcept -> uint32_t {
        auto it = mNameToMaskId.find(k);
        return (it != mNameToMaskId.end()) ? it->second : 0u;
    };
    if (uint32_t id = findKey(key)) return id;

    // Common Bedrock texture stem aliases across flora, tall plants, saplings, crops, and leaves
    static const std::pair<const char*, const char*> kAliases[] = {
        { "oak_door_top",       "door_wood_upper" },
        { "oak_door_bottom",    "door_wood_lower" },
        { "wooden_door_top",    "door_wood_upper" },
        { "wooden_door_bottom", "door_wood_lower" },
        { "oak_trapdoor",       "trapdoor" },
        { "short_grass",        "tallgrass" },
        { "poppy",              "flower_rose" },
        { "dandelion",          "flower_dandelion" },
        { "blue_orchid",        "flower_blue_orchid" },
        { "allium",             "flower_allium" },
        { "azure_bluet",        "flower_houstonia" },
        { "oxeye_daisy",        "flower_oxeye_daisy" },
        { "cornflower",         "flower_cornflower" },
        { "lily_of_the_valley", "flower_lily_of_the_valley" },
        { "wither_rose",        "flower_wither_rose" },
        { "sugar_cane",         "reeds" },
        { "tall_grass_top",     "double_plant_grass_top" },
        { "tall_grass_bottom",  "double_plant_grass_bottom" },
        { "large_fern_top",     "double_plant_fern_top" },
        { "large_fern_bottom",  "double_plant_fern_bottom" },
        { "sunflower_top",      "double_plant_sunflower_top" },
        { "sunflower_bottom",   "double_plant_sunflower_bottom" },
        { "lilac_top",          "double_plant_syringa_top" },
        { "lilac_bottom",       "double_plant_syringa_bottom" },
        { "rose_bush_top",      "double_plant_rose_top" },
        { "rose_bush_bottom",   "double_plant_rose_bottom" },
        { "peony_top",          "double_plant_paeonia_top" },
        { "peony_bottom",       "double_plant_paeonia_bottom" },
    };
    for (const auto& [src, dst] : kAliases) {
        if (key == src) {
            if (uint32_t id = findKey(dst)) return id;
        }
    }
    if (key.size() > 6 && key.ends_with("_tulip")) {
        if (uint32_t id = findKey("flower_tulip_" + key.substr(0, key.size() - 6))) return id;
    }
    if (key.size() > 8 && key.ends_with("_sapling")) {
        if (uint32_t id = findKey("sapling_" + key.substr(0, key.size() - 8))) return id;
    }
    if (key.size() > 7 && key.ends_with("_leaves")) {
        if (uint32_t id = findKey("leaves_" + key.substr(0, key.size() - 7))) return id;
    }
    if (key.size() > 9 && key.ends_with("_door_top")) {
        if (uint32_t id = findKey("door_" + key.substr(0, key.size() - 9) + "_upper")) return id;
    }
    if (key.size() > 12 && key.ends_with("_door_bottom")) {
        std::string w = key.substr(0, key.size() - 12);
        if (uint32_t id = findKey("door_" + w + "_lower")) return id;
        if (uint32_t id = findKey(w + "_door_lower")) return id;
    }
    return 0u;
}

void CutoutAlphaAtlas::EnsureGpuBuffer(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList) noexcept {
    if (mGpuUploaded.load(std::memory_order_acquire) || device == nullptr || cmdList == nullptr) return;
    std::lock_guard<std::mutex> lk(mMutex);
    if (mGpuUploaded.load(std::memory_order_relaxed) && mUploadedWordCount == static_cast<uint32_t>(mPackedMasks.size())) return;
    if (mPackedMasks.empty()) {
        mPackedMasks.assign(kWordsPerMask, 0xFFFFFFFFu);
        mMaskCount = 1u;
    }

    const uint64_t byteSize = static_cast<uint64_t>(mPackedMasks.size()) * sizeof(uint32_t);
    D3D12_HEAP_PROPERTIES hpDef{};
    hpDef.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES hpUp{};
    hpUp.Type = D3D12_HEAP_TYPE_UPLOAD;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width            = byteSize;
    desc.Height           = 1u;
    desc.DepthOrArraySize = 1u;
    desc.MipLevels        = 1u;
    desc.SampleDesc.Count = 1u;
    desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    Microsoft::WRL::ComPtr<ID3D12Resource> newGpu;
    Microsoft::WRL::ComPtr<ID3D12Resource> newUpload;
    if (FAILED(device->CreateCommittedResource(&hpDef, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&newGpu)))) {
        return;
    }
    if (FAILED(device->CreateCommittedResource(&hpUp, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&newUpload)))) {
        return;
    }

    void* mapped = nullptr;
    D3D12_RANGE rr{ 0u, 0u };
    if (FAILED(newUpload->Map(0u, &rr, &mapped)) || mapped == nullptr) {
        return; // G-07: Abort upload if Map() fails — never copy uninitialized memory or mark uploaded
    }
    std::memcpy(mapped, mPackedMasks.data(), static_cast<size_t>(byteSize));
    newUpload->Unmap(0u, nullptr);

    mGpuBuffer    = std::move(newGpu);
    mUploadBuffer = std::move(newUpload);

    cmdList->CopyBufferRegion(mGpuBuffer.Get(), 0ull, mUploadBuffer.Get(), 0ull, byteSize);
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource   = mGpuBuffer.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmdList->ResourceBarrier(1u, &b);

    mUploadedWordCount = static_cast<uint32_t>(mPackedMasks.size());
    mGpuUploaded.store(true, std::memory_order_release);
}

void CutoutAlphaAtlas::Shutdown() noexcept {
    std::lock_guard<std::mutex> lk(mMutex);
    mGpuBuffer.Reset();
    mUploadBuffer.Reset();
    mUploadedWordCount = 0u;
    mGpuUploaded.store(false, std::memory_order_release);
}

} // namespace vibrantpt::dxr
