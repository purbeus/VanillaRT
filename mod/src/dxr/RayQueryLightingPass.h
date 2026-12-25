#pragma once

#include "ContractABI.h"
#include "camera/HaltonJitter.h"
#include "dxr/AccelerationStructureManager.h"
#include "dxr/TexelCache.h"
#include "hook/ResourceStateTracker.h"

#include <cstdint>
#include <d3d12.h>
#include <wrl/client.h>

namespace vibrantpt::dxr {

/// Owns the D3D12 compute root signature, cs_6_5 RayQuery PSO, shader-visible
/// descriptor ring, and FrameConstants CBV ring for Stage B lighting dispatch.
class RayQueryLightingPass {
public:
    RayQueryLightingPass() = default;
    ~RayQueryLightingPass() { Shutdown(); }

    RayQueryLightingPass(const RayQueryLightingPass&)            = delete;
    RayQueryLightingPass& operator=(const RayQueryLightingPass&) = delete;

    bool Initialize(ID3D12Device* device);
    void Shutdown() noexcept;

    /// Optionally binds the active terrain block atlas texture (t10).
    void SetBlockAtlasResource(ID3D12Resource* atlas) noexcept { mBlockAtlasOverride = atlas; }

    /// Binds CONTRACT.md §4.1 resources and dispatches rayquery_lighting.hlsl ([numthreads(8,8,1)]).
    void Dispatch(
        ID3D12GraphicsCommandList*          cmdList,
        const abi::VibrantPtFrameResources&      frameRes,
        const hook::ResourceStateTracker&   stateTracker,
        const AccelerationStructureManager& asManager,
        const camera::CameraHistoryTracker& camera,
        const camera::JitterSample&         jitter,
        uint32_t                            frameIndex,
        ID3D12QueryHeap*                    tsHeap = nullptr,
        uint32_t                            tsBase = 0u
    );

    void DispatchTranslucent(ID3D12GraphicsCommandList* cmdList, const abi::VibrantPtFrameResources& frameRes, ID3D12Resource* opaqueDepth);
    void DispatchGlassComposite(ID3D12GraphicsCommandList* cmdList, const abi::VibrantPtFrameResources& glassRes, ID3D12Resource* deferredHdr, ID3D12Resource* opaqueDepth, ID3D12Resource* handDepth);

    [[nodiscard]] bool IsReady() const noexcept { return mInitialized; }
    void RequestFullWorldReset() noexcept {
        mLastSortedEmissiveGen = UINT64_MAX;
        mLastSortedLightCount  = 0u;
        mLastGridEmissiveGen   = UINT64_MAX;
        mLastGridTlasGeoGen    = UINT64_MAX;
        mLastGridFrame         = 0u;
        mLastTreeFrame         = 0u;
        mLastSortCamCell[0]    = INT32_MIN;
        mLastSortCamCell[1]    = INT32_MIN;
        mLastSortCamCell[2]    = INT32_MIN;
        mTop4GridValid         = false;
        mHasPrevSunDir         = false;
        mPrevSunLum            = -1.0f;
        mPrevSunEl             = 0.0f;
        mTexelCache.RequestFullReset();
    }

private:
    static constexpr uint32_t kFrameSlots          = 4u;
    static constexpr uint32_t kSrvCount            = 13u; // t1..t13
    static constexpr uint32_t kUavCount            = 5u;  // u0..u4
    static constexpr uint32_t kDescriptorsPerFrame = 20u; // 13 SRVs + 4 UAVs + 3 pad
    static constexpr uint32_t kCbSlotBytes         = 512u; // >= sizeof(abi::FrameConstants) (368B), 256B aligned
    static_assert(sizeof(abi::FrameConstants) <= kCbSlotBytes, "FrameConstants exceeds kCbSlotBytes");
    static constexpr uint32_t kNearEmitterSlotBytes = abi::kEmitterSortCapacity * sizeof(uint32_t);

    Microsoft::WRL::ComPtr<ID3D12Device>         mDevice;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mFrameConstantsUpload;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mNearEmitterSlotsUpload;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mDummyBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mFallbackAtlas;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mLightTreeBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mTop4GridBuffer;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  mTreeBuildRootSig;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mEmitterSortKeysBuffer;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mEmitterMortonPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mEmitterSortPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mEmitterSortLocalPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mTreeInitPSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mTreeReducePSO;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mTop4GridPSO;

    TexelCache mTexelCache;
    uint64_t   mLastSortedEmissiveGen = UINT64_MAX;
    uint32_t   mLastSortedLightCount  = 0u;
    uint64_t   mLastGridEmissiveGen   = UINT64_MAX;
    uint64_t   mLastGridTlasGeoGen    = UINT64_MAX;
    uint32_t   mLastGridFrame         = 0u;
    uint32_t   mLastTreeFrame         = 0u;
    int32_t    mLastSortCamCell[3]{ INT32_MIN, INT32_MIN, INT32_MIN };
    int32_t    mTop4GridOrigin[3]{ 0, 0, 0 };
    bool       mTop4GridValid         = false;
    bool       mUseTexelCache         = true; // A/B flag: true = M3a TexelCache, false = legacy ReSTIR
    float      mPrevSunDir[3]{ 0.0f, 1.0f, 0.0f };
    bool       mHasPrevSunDir         = false;
    float      mPrevSunLum            = -1.0f;
    float      mPrevSunEl             = 0.0f;
    int        mPrevRtPipe            = -1;
    int        mPrevRtRes             = -1;

    // Settings-revision-cached static portion of TexelCacheParams (P-01)
    uint64_t              mCachedSettingsRev      = 0ull;
    abi::TexelCacheParams mCachedTcSettingsBase{};
    uint32_t              mCachedTcBaseFlags      = 0u;
    int                   mCachedLightingPipeline = 0;
    int                   mCachedWorldTexelRes    = 1;
    float                 mCachedAuroraStrength   = 1.0f;

    ID3D12Resource*                     mBlockAtlasOverride      = nullptr;
    const AccelerationStructureManager* mLastAsManager           = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS           mLastFrameConstantsGpuVa = 0ull;
    ID3D12Resource* mLastCurrVolumetric     = nullptr;
    uint8_t*        mMappedFrameConstants   = nullptr;
    uint32_t*       mMappedNearEmitterSlots = nullptr;
    uint32_t        mDescriptorSize         = 0u;
    uint32_t        mSlotCursor             = 0u;
    uint32_t        mPrevRenderWidth        = 0u;
    uint32_t        mPrevRenderHeight       = 0u;
    bool            mInitialized            = false;
};

} // namespace vibrantpt::dxr
