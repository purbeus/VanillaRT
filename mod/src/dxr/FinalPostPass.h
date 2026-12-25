#pragma once

#include "ContractABI.h"
#include "camera/HaltonJitter.h"
#include "core/SettingsStore.h"
#include "interop/BedrockModInteropV1.h"

#include <cstdint>
#include <d3d12.h>
#include <wrl/client.h>

namespace vibrantpt::dxr {

/// Phase 1 Native HLSL Stage D Post-Processing Pass (replaces RenderDragon's final.fsh).
/// Owns a frontend-agnostic HDR target (mHdrTarget) that DLSS-RR + CSTranslucent render into
/// directly (zero CopyResource), runs a 1/4-res R11G11B10_FLOAT Dual-Kawase bloom pyramid,
/// and executes CSFinalPost (16x16 texel snap, motion-invariant 1/8-texel normal relief,
/// underwater FX, AgX tonemapping, dither, debug views & version badge) into colortex5.
class FinalPostPass {
public:
    bool Initialize(ID3D12Device* device);
    void Shutdown() noexcept;
    void DeferReleaseSizedResources() noexcept;

    /// Ensures the zero-copy HDR target (and 1/4-res bloom pyramid) matches native output size.
    /// Returns mHdrTarget (invariant state: UNORDERED_ACCESS) for DLSS-RR + CSTranslucent output.
    [[nodiscard]] ID3D12Resource* PrepareHdrTarget(ID3D12Device* device, uint32_t width, uint32_t height);

    /// Blits mHdrTarget (R16G16B16A16_FLOAT, invariant state UNORDERED_ACCESS) onto a RenderDragon
    /// R11G11B10_FLOAT render target via fullscreen triangle draw, restoring both states afterward.
    bool BlitHdrToRenderTarget(
        ID3D12GraphicsCommandList* cmdList,
        ID3D12Resource*            dstRt,
        D3D12_RESOURCE_STATES      dstRtInitialState,
        uint32_t                   width,
        uint32_t                   height
    );

    void Dispatch(
        ID3D12GraphicsCommandList*          cmdList,
        const abi::VibrantPtFrameResources&      nativeRes,
        ID3D12Resource*                     rawHdrColor0,
        bool                                hdrAlreadyInInternalTarget,
        const camera::CameraHistoryTracker& camera,
        const core::VibrantPtSettings&      settings,
        int                                 eyeMedium,
        float                               frameTimeSec,
        float                               biomeGradeTemp   = 0.0f,
        float                               biomeGradeSat    = 1.0f,
        ID3D12Resource*                     specAlbedoRes    = nullptr,
        ID3D12Resource*                     externalHdrInput = nullptr,
        ID3D12Resource*                     handDepthInput   = nullptr,
        const camera::JitterSample&         gbufJitter       = camera::JitterSample{},
        ID3D12Resource*                     nativeAlbedoInput = nullptr,
        ID3D12Resource*                     nativeDepthInput  = nullptr,
        const BedrockLodOutputsV1*          lodOutputs        = nullptr
    );

    [[nodiscard]] bool IsInitialized() const noexcept { return mInitialized; }
    [[nodiscard]] ID3D12RootSignature* RootSignature() const noexcept { return mRootSignature.Get(); }
    void SetStyleOverridePso(ID3D12PipelineState* customPso) noexcept { mStyleOverridePso = customPso; }
    void ClearPreBlitSnapFlag() noexcept { mHasValidPreBlitSnap = false; }

private:
    static constexpr uint32_t kFrameSlots         = 4u;
    static constexpr uint32_t kSubTablesPerSlot   = 5u;  // Prefilter, Downsample, Upsample, FinalPost, PostAA
    static constexpr uint32_t kSrvCountPerSub     = 19u; // t0..t18
    static constexpr uint32_t kDescriptorsPerSub  = 20u; // 19 SRVs (t0..t18) + 1 UAV (u0 at slot 19)
    static constexpr uint32_t kDescriptorsPerSlot = kSubTablesPerSlot * kDescriptorsPerSub;
    static constexpr uint64_t kCbSlotBytes        = 768ull; // >= sizeof(FinalPostCBData) (528B), 256B aligned

    bool EnsureSizedResources(uint32_t width, uint32_t height);

    Microsoft::WRL::ComPtr<ID3D12Device>         mDevice;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  mRootSignature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mPipelineState;
    ID3D12PipelineState*                         mStyleOverridePso = nullptr;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mBloomPrefilterPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mBloomDownsamplePSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mBloomUpsamplePSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mPostAaPSO;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  mBlitRootSignature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mBlitPSO;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mDescriptorHeap;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mBlitSrvHeap;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mBlitRtvHeap;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mCbUpload;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mHdrTarget;     // Invariant state: UNORDERED_ACCESS
    Microsoft::WRL::ComPtr<ID3D12Resource>       mDeferredHdrSnap; // 1.3 W1: R11G11B10F pre-blit snapshot preserving SelectionOutline sentinel
    Microsoft::WRL::ComPtr<ID3D12Resource>       mBloomQtrA;     // Invariant state: NON_PIXEL_SHADER_RESOURCE
    Microsoft::WRL::ComPtr<ID3D12Resource>       mBloomEighth;   // Invariant state: NON_PIXEL_SHADER_RESOURCE
    Microsoft::WRL::ComPtr<ID3D12Resource>       mBloomQtrB;     // Invariant state: NON_PIXEL_SHADER_RESOURCE
    Microsoft::WRL::ComPtr<ID3D12Resource>       mPostAaScratch; // Lazy RGBA8 intermediate when postAaMode > 0 (UNORDERED_ACCESS)
    Microsoft::WRL::ComPtr<ID3D12Resource>       mDummyTex;
    uint8_t*                                     mMappedCb = nullptr;
    uint32_t                                     mScratchW = 0u;
    uint32_t                                     mScratchH = 0u;
    uint32_t                                     mBloomQtrW = 0u;
    uint32_t                                     mBloomQtrH = 0u;
    uint32_t                                     mBloomEighthW = 0u;
    uint32_t                                     mBloomEighthH = 0u;
    uint32_t                                     mDescriptorSize = 0u;
    uint32_t                                     mSlotCursor = 0u;
    uint32_t                                     mBlitSlotCursor = 0u;
    ID3D12Resource*                              mPrebakedBloomA = nullptr;
    uint32_t                                     mPrebakedW = 0u;
    uint32_t                                     mPrebakedH = 0u;
    bool                                         mHasValidPreBlitSnap = false;
    bool                                         mInitialized = false;
};

} // namespace vibrantpt::dxr