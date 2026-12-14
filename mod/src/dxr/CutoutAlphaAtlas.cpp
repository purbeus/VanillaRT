#include "dxr/CutoutAlphaAtlas.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <wincodec.h>
#include <windows.h>

namespace vanillart::dxr {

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
        const uint32_t py = std::min(sampleH - 1u, ((15u - iy) * sampleH) / 16u);
        for (uint32_t ix = 0u; ix < 16u; ++ix) {
            const uint32_t px = std::min(w - 1u, (ix * w) / 16u);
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

    // Collect latest PNG bytes per block texture stem across packs:
    // Bedrock 1.26 stores block PNGs in <pack>/__brarchive/textures/blocks.brarchive + subdirectories (huge_fungus.brarchive, etc.).
    std::unordered_map<std::string, std::vector<uint8_t>> stemToPngBytes;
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
                    if (!fname.ends_with(".png")) continue;
                    uint32_t relOff = 0u, sz = 0u;
                    std::memcpy(&relOff, ent + 248u, sizeof(uint32_t));
                    std::memcpy(&sz, ent + 252u, sizeof(uint32_t));
                    const uint64_t absOff = dataBase + relOff;
                    if (sz < 8u || absOff + sz > ar.size()) continue;
                    std::string stem = fname.substr(0, fname.size() - 4u);
                    if (const size_t slash = stem.find_last_of("/\\"); slash != std::string::npos) {
                        stem.erase(0, slash + 1u);
                    }
                    stemToPngBytes[stem].assign(ar.data() + absOff, ar.data() + absOff + sz);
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
        // 2. Also read any loose PNGs under textures/blocks/
        const std::filesystem::path blkDir = pack / L"textures" / L"blocks";
        if (std::filesystem::is_directory(blkDir, ec)) {
            for (const auto& f : std::filesystem::recursive_directory_iterator(blkDir, ec)) {
                if (!f.is_regular_file(ec) || f.path().extension() != L".png") continue;
                std::vector<uint8_t> bytes;
                HRESULT fHr = S_OK;
                if (ReadFileBytes(f.path().wstring(), bytes, fHr)) {
                    stemToPngBytes[f.path().stem().string()] = std::move(bytes);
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
    if (SUCCEEDED(hrFactory) && factory) {
        for (const auto& [stem, pngBytes] : stemToPngBytes) {
            if (mMaskCount >= kMaxMasks) break;
            uint32_t words[kWordsPerMask]{};
            bool hasTrans = false;
            HRESULT errHr = S_OK;
            if (DecodePngBytesTo16x16AlphaMask(factory.Get(), pngBytes.data(), static_cast<uint32_t>(pngBytes.size()), words, hasTrans, errHr)) {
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
    }

    if (didInitCom) {
        CoUninitialize();
    }

    if (logFn != nullptr) {
        auto idOf = [&](const char* k) noexcept -> uint32_t {
            auto it = mNameToMaskId.find(k);
            return (it != mNameToMaskId.end()) ? it->second : 0u;
        };
        char buf[384]{};
        std::snprintf(
            buf, sizeof(buf),
            "[CUTOUT_ATLAS] Loaded %u masks (%u KB) from %zu packs (pngs=%zu opaque=%u facHr=0x%08X errHr=0x%08X): grass=%u poppy=%u wheat7=%u warped_trapdoor=%u mangrove_trapdoor=%u copper_door_top=%u copper_grate=%u",
            mMaskCount > 0u ? (mMaskCount - 1u) : 0u,
            static_cast<uint32_t>((mPackedMasks.size() * sizeof(uint32_t) + 1023u) / 1024u),
            packs.size(),
            stemToPngBytes.size(),
            opaqueSkipped,
            static_cast<unsigned>(hrFactory),
            static_cast<unsigned>(firstErrHr),
            LookupMaskId("short_grass"),
            LookupMaskId("poppy"),
            LookupMaskId("wheat_stage_7"),
            LookupMaskId("warped_trapdoor"),
            idOf("mangrove_trapdoor"),
            idOf("copper_door_top"),
            idOf("copper_grate")
        );
        logFn(buf);
    }
}

uint32_t CutoutAlphaAtlas::LookupMaskId(std::string_view shortName) const noexcept {
    if (shortName.empty() || mNameToMaskId.empty()) return 0u;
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
    if (mGpuUploaded || device == nullptr || cmdList == nullptr) return;
    std::lock_guard<std::mutex> lk(mMutex);
    if (mGpuUploaded) return;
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

    if (FAILED(device->CreateCommittedResource(&hpDef, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&mGpuBuffer)))) {
        return;
    }
    if (FAILED(device->CreateCommittedResource(&hpUp, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mUploadBuffer)))) {
        mGpuBuffer.Reset();
        return;
    }

    void* mapped = nullptr;
    D3D12_RANGE rr{ 0u, 0u };
    if (SUCCEEDED(mUploadBuffer->Map(0u, &rr, &mapped)) && mapped != nullptr) {
        std::memcpy(mapped, mPackedMasks.data(), static_cast<size_t>(byteSize));
        mUploadBuffer->Unmap(0u, nullptr);
    }

    cmdList->CopyBufferRegion(mGpuBuffer.Get(), 0ull, mUploadBuffer.Get(), 0ull, byteSize);
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource   = mGpuBuffer.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmdList->ResourceBarrier(1u, &b);

    mUploadedWordCount = static_cast<uint32_t>(mPackedMasks.size());
    mGpuUploaded       = true;
}

void CutoutAlphaAtlas::Shutdown() noexcept {
    std::lock_guard<std::mutex> lk(mMutex);
    mGpuBuffer.Reset();
    mUploadBuffer.Reset();
    mUploadedWordCount = 0u;
    mGpuUploaded       = false;
}

} // namespace vanillart::dxr
