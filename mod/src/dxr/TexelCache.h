#pragma once

#include "ContractABI.h"
#include "dxr/AccelerationStructureManager.h"

#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <vector>
#include <wrl/client.h>

namespace vibrantpt::dxr {

/// Owns the M3a world-space texel irradiance cache (2^21 x 32 B = 64 MB),
/// per-pixel mod_texel_slot (R32_UINT), TexelCacheParams CBV ring (b1),
/// and Stage B1-B4 compute pipelines (CSVisibility, CSTrace, CSResolve, CSComposite).
class TexelCache {
public:
    TexelCache() = default;
    ~TexelCache() { Shutdown(); }

    TexelCache(const TexelCache&)            = delete;
    TexelCache& operator=(const TexelCache&) = delete;

    bool Initialize(ID3D12Device* device);
    void Shutdown() noexcept;

    bool EnsureSlotTexture(uint32_t width, uint32_t height);

    void Dispatch(
        ID3D12GraphicsCommandList*          cmdList,
        const abi::VibrantPtFrameResources&      frameRes,
        const AccelerationStructureManager& asManager,
        ID3D12Resource*                     lightTreeBuffer,
        ID3D12Resource*                     top4GridBuffer,
        ID3D12Resource*                     blockAtlas,
        ID3D12Resource*                     dummyBuffer,
        ID3D12Resource*                     roughnessRes,
        ID3D12Resource*                     specHitDistRes,
        ID3D12Resource*                     specAlbedoRes,
        ID3D12Resource*                     prevReservoirs,
        ID3D12Resource*                     currReservoirs,
        ID3D12Resource*                     prevVolumetric,
        ID3D12Resource*                     currVolumetric,
        D3D12_GPU_VIRTUAL_ADDRESS           frameConstantsGpuVa,
        const abi::TexelCacheParams&        params,
        ID3D12QueryHeap*                    tsHeap = nullptr,
        uint32_t                            tsBase = 0u
    );

    void DispatchTranslucent(
        ID3D12GraphicsCommandList*          cmdList,
        const abi::VibrantPtFrameResources&      frameRes,
        ID3D12Resource*                     opaqueDepth,
        const AccelerationStructureManager& asManager,
        ID3D12Resource*                     lightTreeBuffer,
        ID3D12Resource*                     top4GridBuffer,
        ID3D12Resource*                     blockAtlas,
        ID3D12Resource*                     dummyBuffer,
        D3D12_GPU_VIRTUAL_ADDRESS           frameConstantsGpuVa,
        ID3D12Resource*                     currVolumetric = nullptr
    );

    void DispatchGlassComposite(
        ID3D12GraphicsCommandList*          cmdList,
        const abi::VibrantPtFrameResources&      glassRes,
        ID3D12Resource*                     deferredHdr,
        ID3D12Resource*                     opaqueDepth,
        ID3D12Resource*                     handDepth,
        const AccelerationStructureManager& asManager,
        ID3D12Resource*                     lightTreeBuffer,
        ID3D12Resource*                     top4GridBuffer,
        ID3D12Resource*                     blockAtlas,
        ID3D12Resource*                     dummyBuffer,
        D3D12_GPU_VIRTUAL_ADDRESS           frameConstantsGpuVa
    );

    [[nodiscard]] bool            IsReady() const noexcept { return mInitialized; }
    [[nodiscard]] ID3D12Resource* CacheBuffer() const noexcept { return mCacheTable.Get(); }
    [[nodiscard]] ID3D12Resource* SlotTexture() const noexcept { return mTexelSlotTex.Get(); }
    void RequestFullReset() noexcept { mForceResetNextDispatch.store(true, std::memory_order_release); }

private:
    static constexpr uint32_t kFrameSlots          = 4u;
    static constexpr uint32_t kSrvCount            = 20u; // t1..t20 (incl. t18..t20 BedrockLOD clipmaps/shadow)
    static constexpr uint32_t kUavCount            = 11u; // u0..u10
    static constexpr uint32_t kDescriptorsPerFrame = 36u; // 20 SRVs + 11 UAVs + 5 pad
    static constexpr uint32_t kMaxSharcWorkItems   = 262144u;
    static constexpr uint32_t kParamsSlotBytes     = 1280u; // >= sizeof(TexelCacheParams) (1184B), 256B aligned
    static_assert(sizeof(abi::TexelCacheParams) <= kParamsSlotBytes, "TexelCacheParams exceeds kParamsSlotBytes");

    Microsoft::WRL::ComPtr<ID3D12Device>         mDevice;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  mRootSignature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mClearMetaPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mVisibilityPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mBuildArgsPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mTracePSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mResolvePSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mVolumetricsPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mCompositePSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mIndirectSpecPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mPreDlssSkyPadPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mTranslucentPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>   mGlassCompositePSO;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> mDispatchCmdSig;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>  mDescriptorHeap;
    Microsoft::WRL::ComPtr<ID3D12Resource>        mCacheTable;
    Microsoft::WRL::ComPtr<ID3D12Resource>        mWorkListBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>        mIndirectArgsBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>        mTexelSlotTex;
    Microsoft::WRL::ComPtr<ID3D12Resource>        mParamsUpload;

    struct DeferredTex {
        Microsoft::WRL::ComPtr<ID3D12Resource> res;
        uint32_t                               framesLeft = 0u;
    };
    std::vector<DeferredTex>                     mDeferredSlotTex;

    uint8_t* mMappedParams   = nullptr;
    uint32_t mDescriptorSize = 0u;
    uint32_t mSlotCursor     = 0u;
    uint32_t mLastSlot       = 0u;
    D3D12_GPU_VIRTUAL_ADDRESS mLastParamsGpuVa = 0ull;
    uint32_t mSlotTexWidth   = 0u;
    uint32_t mSlotTexHeight  = 0u;
    bool     mInitialized    = false;
    void PrepopulateStaticDescriptors() noexcept;
    std::atomic<bool> mForceResetNextDispatch{ false };
};

} // namespace vibrantpt::dxr