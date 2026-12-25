#pragma once

#include "interop/BedrockHostApiV1.h"

#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

namespace vibrantpt::dxr {

/// Automatically extracts 16x16 1-bit alpha cutout masks from retail Bedrock's
/// installed PNG textures via Windows WIC (windowscodecs.dll) and uploads them
/// to a single DEFAULT-heap StructuredBuffer<uint> (t17) for DXR ray-query cutout tests.
class CutoutAlphaAtlas {
public:
    static constexpr uint32_t kMaxMasks      = 2048u;
    static constexpr uint32_t kWordsPerMask  = 8u; // 256 bits = 16x16

    static CutoutAlphaAtlas& Instance() noexcept;

    using LogFn = void(*)(const char* msg);

    /// Scans <bedrock_dir>\data\resource_packs\vanilla*\textures\blocks\*.png on CPU.
    /// Safe to call once at startup before chunk streaming begins.
    void InitializeFromHostExe(LogFn logFn = nullptr) noexcept;

    /// Returns 1-based maskId if the block texture has real transparent cutout pixels
    /// (at least one 0-bit and one 1-bit); returns 0 if opaque or not found.
    [[nodiscard]] uint32_t LookupMaskId(std::string_view shortName) const noexcept;

    /// Uploads packed masks once into a DEFAULT-heap StructuredBuffer<uint> (NON_PIXEL_SHADER_RESOURCE).
    void EnsureGpuBuffer(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList) noexcept;
    void Shutdown() noexcept;

    [[nodiscard]] ID3D12Resource* Buffer() const noexcept { return mGpuBuffer.Get(); }
    [[nodiscard]] uint32_t        WordCount() const noexcept { return mUploadedWordCount; }
    [[nodiscard]] uint32_t        MaskCount() const noexcept { return mMaskCount; }
    [[nodiscard]] const std::vector<uint32_t>& PackedMasks() const noexcept { return mPackedMasks; }

private:
    CutoutAlphaAtlas() = default;

    mutable std::mutex                      mMutex;
    bool                                    mCpuInitialized    = false;
    const BedrockHostApiV2*                 mHostApiV2         = nullptr;
    uint32_t                                mMaskCount         = 0u;
    std::unordered_map<std::string, uint32_t> mNameToMaskId;
    std::vector<uint32_t>                   mPackedMasks; // index 0 = all-ones dummy mask

    Microsoft::WRL::ComPtr<ID3D12Resource>  mGpuBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>  mUploadBuffer;
    uint32_t                                mUploadedWordCount = 0u;
    std::atomic<bool>                       mGpuUploaded{ false };
};

} // namespace vibrantpt::dxr
