#include "dxr/CutoutAlphaAtlas.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <wincodec.h>
#include <windows.h>

namespace vanillart::dxr {

namespace {

bool DecodePngTo16x16AlphaMask(IWICImagingFactory* factory, const std::wstring& path, uint32_t outWords[8], bool& outHasTransparency) noexcept {
    outHasTransparency = false;
    if (factory == nullptr) return false;

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return false;
    }
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0u, &frame))) {
        return false;
    }
    UINT w = 0u, h = 0u;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0u || h == 0u || w > 1024u || h > 8192u) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv))) {
        return false;
    }
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }

    // For animated vertical strips (h > w), sample strictly from the top w x w square frame
    const UINT sampleH = (h > w) ? w : h;
    const UINT stride  = w * 4u;
    std::vector<uint8_t> pixels(static_cast<size_t>(stride) * sampleH);
    WICRect rc{ 0, 0, static_cast<INT>(w), static_cast<INT>(sampleH) };
    if (FAILED(conv->CopyPixels(&rc, stride, static_cast<UINT>(pixels.size()), pixels.data()))) {
        return false;
    }

    std::memset(outWords, 0, sizeof(uint32_t) * 8u);
    uint32_t solidCount = 0u;
    for (uint32_t iy = 0u; iy < 16u; ++iy) {
        // Row iy=0 is bottom of PNG (v=0), iy=15 is top of PNG (v=1)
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
    std::sort(packs.begin(), packs.end());

    // Collect latest PNG path per block texture stem across packs (newer packs override older)
    std::unordered_map<std::string, std::wstring> stemToPng;
    for (const auto& pack : packs) {
        const std::filesystem::path blkDir = pack / L"textures" / L"blocks";
        if (!std::filesystem::is_directory(blkDir, ec)) continue;
        for (const auto& f : std::filesystem::directory_iterator(blkDir, ec)) {
            if (!f.is_regular_file(ec)) continue;
            if (f.path().extension() != L".png") continue;
            std::string stem = f.path().stem().string();
            stemToPng[stem] = f.path().wstring();
        }
    }

    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didInitCom = SUCCEEDED(hrCom);

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
        for (const auto& [stem, pngPath] : stemToPng) {
            if (mMaskCount >= kMaxMasks) break;
            uint32_t words[kWordsPerMask]{};
            bool hasTrans = false;
            if (DecodePngTo16x16AlphaMask(factory.Get(), pngPath, words, hasTrans) && hasTrans) {
                const uint32_t id = mMaskCount++;
                mNameToMaskId[stem] = id;
                mPackedMasks.insert(mPackedMasks.end(), words, words + kWordsPerMask);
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
        char buf[320]{};
        std::snprintf(
            buf, sizeof(buf),
            "[CUTOUT_ATLAS] Loaded %u masks (%u KB) from %zu packs: grass=%u poppy=%u wheat7=%u oak_leaves=%u mangrove_trapdoor=%u copper_door_top=%u copper_grate=%u",
            mMaskCount > 0u ? (mMaskCount - 1u) : 0u,
            static_cast<uint32_t>((mPackedMasks.size() * sizeof(uint32_t) + 1023u) / 1024u),
            packs.size(),
            LookupMaskId("short_grass"),
            LookupMaskId("poppy"),
            LookupMaskId("wheat_stage_7"),
            LookupMaskId("oak_leaves"),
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
