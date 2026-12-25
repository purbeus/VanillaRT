#pragma once

#include "ContractABI.h"
#include "camera/HaltonJitter.h"
#include "hook/ResourceStateTracker.h"

#include <cstdint>
#include <d3d12.h>
#include <wrl/client.h>

namespace vibrantpt::dxr {

/// Fused cs_6_5 compute pass that unpacks RenderDragon Vibrant Visuals MRTs
/// (R8G8B8A8_UNORM albedo/metal/sss, R16G16B16A16_UINT emissive/amb/rough,
/// R16G16B16A16_FLOAT view-space octahedral normal, R24G8_TYPELESS depth)
/// directly into VibrantPT's internal-resolution DLSS-RR G-buffer layout.
class RenderDragonUnpackPass {
public:
    RenderDragonUnpackPass() = default;
    ~RenderDragonUnpackPass() { Shutdown(); }

    RenderDragonUnpackPass(const RenderDragonUnpackPass&)            = delete;
    RenderDragonUnpackPass& operator=(const RenderDragonUnpackPass&) = delete;

    bool Initialize(ID3D12Device* device);
    void Shutdown() noexcept;

    void Dispatch(
        ID3D12GraphicsCommandList*          cmdList,
        ID3D12Resource*                     rdColorMetalSss,
        ID3D12Resource*                     rdEmissiveAmbRough,
        ID3D12Resource*                     rdNormal,
        ID3D12Resource*                     rdDepth,
        const hook::ResourceStateTracker&   stateTracker,
        const camera::CameraHistoryTracker& camera,
        const abi::EntityMotionBox*         entityBoxes,
        uint32_t                            entityCount,
        bool                                enableEntityMv,
        uint32_t                            srcWidth,
        uint32_t                            srcHeight,
        uint32_t                            dstWidth,
        uint32_t                            dstHeight,
        ID3D12Resource*                     preActorDepth = nullptr,
        bool                                useExactSubPx = false,
        uint32_t                            subOx         = 0u,
        uint32_t                            subOy         = 0u
    );

    void DispatchTranslucent(
        ID3D12GraphicsCommandList*          cmdList,
        ID3D12Resource*                     rdColorMetalSss,
        ID3D12Resource*                     rdEmissiveAmbRough,
        ID3D12Resource*                     rdNormal,
        ID3D12Resource*                     rdTransDepth,
        ID3D12Resource*                     opaqueDepthCopy,
        ID3D12Resource*                     outC6,
        ID3D12Resource*                     outC7,
        const camera::CameraHistoryTracker& camera,
        uint32_t                            width,
        uint32_t                            height
    );

    [[nodiscard]] bool IsReady() const noexcept { return mInitialized; }
    static void SubmitVoxelBlockIdSubchunk(int32_t cx, int32_t cy, int32_t cz, const uint8_t ids4096[4096]) noexcept;
    static void ClearVoxelBlockIdVolume() noexcept;
    static ID3D12Resource* ActiveVoxelBlockIdResource() noexcept;
    static bool TryGetLivePackColors(uint32_t& outGrassRgb24, uint32_t& outFoliageRgb24) noexcept;

private:
    static constexpr uint32_t kFrameSlots          = 6u;
    static constexpr uint32_t kDescriptorsPerFrame = 13u; // 7 SRVs (t0..t6) + 6 UAVs (u0..u5)
    static constexpr uint32_t kPackStatsBytes      = 32u; // 8 x uint32 (grass sumRGB+cnt, foliage sumRGB+cnt)
    static constexpr uint32_t kMaxVoxelCopiesPerFrame = 64u;
    static constexpr uint32_t kVoxelSubchunkUploadB   = 65536u;
    static constexpr uint32_t kCbSlotBytes         = 512u; // >= sizeof(RdCameraCBData) = 304B, 256B-aligned
    static constexpr uint32_t kEntitySlotBytes     = abi::kMaxEntityMotionBoxes * sizeof(abi::EntityMotionBox);

    struct alignas(16) RdCameraCBData {
        float    viewProj[16];
        float    invViewProj[16];
        float    prevViewProj[16];
        float    invView[16];
        float    cameraPos[4];
        float    prevCameraPos[4];
        uint32_t entityCount;
        uint32_t depthInverted;
        uint32_t enableEntityMv;
        uint32_t pad0;
    };
    static_assert(sizeof(RdCameraCBData) == 304u, "RdCameraCBData must match b1 layout (304B <= 320B)");

    Microsoft::WRL::ComPtr<ID3D12Device>         mDevice;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  mRootSignature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mPipelineState;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mTransPipelineState;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mDescriptorHeap;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mCameraCbUpload;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mEntityBoxUpload;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mVoxelBlockIdTex;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mVoxelUploadBuf;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mPackStatsGpu;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mPackStatsZeroUpload;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mPackStatsReadback;
    uint8_t*                                     mMappedVoxelUp      = nullptr;
    const uint32_t*                              mMappedPackReadback = nullptr;

    uint8_t* mMappedCameraCb  = nullptr;
    uint8_t* mMappedEntityBox = nullptr;
    uint32_t mDescriptorSize  = 0u;
    uint32_t mSlotCursor      = 0u;
    uint32_t mPackSampleTick  = 0u;
    uint32_t mPackReadSlot    = 0u;
    bool     mPackHasPending  = false;
    bool     mInitialized     = false;
};

} // namespace vibrantpt::dxr
