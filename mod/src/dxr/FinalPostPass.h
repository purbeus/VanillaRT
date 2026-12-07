#pragma once

#include "ContractABI.h"
#include "camera/HaltonJitter.h"
#include "core/SettingsStore.h"

#include <cstdint>
#include <d3d12.h>
#include <wrl/client.h>

namespace vanillart::dxr {

/// Phase 1 Native HLSL Stage D Post-Processing Pass (replaces Arke's final.fsh).
/// Copies colortex5 HDR -> internal scratch SRV, runs CSFinalPost (16x16 texel snap,
/// motion-invariant 1/8-texel generated normal relief, underwater FX, dual-radius Karis bloom,
/// AgX tonemapping, dither, debug views & version badge), and writes finished sRGB back to colortex5.
class FinalPostPass {
public:
    bool Initialize(ID3D12Device* device);
    void Shutdown() noexcept;
    void DeferReleaseSizedResources() noexcept;

    void Dispatch(
        ID3D12GraphicsCommandList*          cmdList,
        const abi::ArkeFrameResources&      nativeRes,
        ID3D12Resource*                     rawHdrColor0,
        const camera::CameraHistoryTracker& camera,
        const core::VanillaRTSettings&      settings,
        int                                 eyeMedium,
        float                               frameTimeSec
    );

    [[nodiscard]] bool IsInitialized() const noexcept { return mInitialized; }

private:
    static constexpr uint32_t kFrameSlots         = 4u;
    static constexpr uint32_t kDescriptorsPerSlot = 10u; // 9 SRVs (t0..t8) + 1 UAV (u0)
    static constexpr uint64_t kCbSlotBytes        = 256ull;

    bool EnsureScratchTexture(uint32_t width, uint32_t height);

    Microsoft::WRL::ComPtr<ID3D12Device>         mDevice;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  mRootSignature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mPipelineState;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mDescriptorHeap;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mCbUpload;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mSrcColor5Copy;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mDummyTex;
    uint8_t*                                     mMappedCb = nullptr;
    uint32_t                                     mScratchW = 0u;
    uint32_t                                     mScratchH = 0u;
    uint32_t                                     mDescriptorSize = 0u;
    uint32_t                                     mSlotCursor = 0u;
    bool                                         mInitialized = false;
};

} // namespace vanillart::dxr
