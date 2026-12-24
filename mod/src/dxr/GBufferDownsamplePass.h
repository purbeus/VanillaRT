#pragma once

#include "ContractABI.h"
#include "camera/HaltonJitter.h"
#include "hook/ResourceStateTracker.h"

#include <cstdint>
#include <d3d12.h>
#include <wrl/client.h>

namespace vibrantpt::dxr {

/// Point-samples RenderDragon's native G-buffers (colortex1..4, depthtex0) into mod-owned
/// internal-resolution textures when DLSS-RR upscaling is active, preserving thin
/// distant entities and patching exact per-frame dynamic entity motion vectors.
class GBufferDownsamplePass {
public:
    GBufferDownsamplePass() = default;
    ~GBufferDownsamplePass() { Shutdown(); }

    GBufferDownsamplePass(const GBufferDownsamplePass&)            = delete;
    GBufferDownsamplePass& operator=(const GBufferDownsamplePass&) = delete;

    bool Initialize(ID3D12Device* device);
    void Shutdown() noexcept;

    void Dispatch(
        ID3D12GraphicsCommandList*          cmdList,
        const abi::VibrantPtFrameResources&      nativeRes,
        const hook::ResourceStateTracker&   stateTracker,
        const camera::CameraHistoryTracker& camera,
        const abi::EntityMotionBox*         entityBoxes,
        uint32_t                            entityCount,
        bool                                enableEntityMv,
        uint32_t                            srcWidth,
        uint32_t                            srcHeight,
        uint32_t                            dstWidth,
        uint32_t                            dstHeight
    );

    [[nodiscard]] bool IsReady() const noexcept { return mInitialized; }

private:
    static constexpr uint32_t kFrameSlots          = 3u;
    static constexpr uint32_t kDescriptorsPerFrame = 11u; // 6 SRVs (t0..t5) + 5 UAVs (u0..u4)
    static constexpr uint32_t kCbSlotBytes         = 256u;
    static constexpr uint32_t kEntitySlotBytes     = abi::kMaxEntityMotionBoxes * sizeof(abi::EntityMotionBox);

    struct alignas(16) EntityMotionCBData {
        float    viewProj[16];
        float    invViewProj[16];
        float    prevViewProj[16];
        float    cameraPos[4];
        float    prevCameraPos[4];
        uint32_t entityCount;
        uint32_t depthInverted;
        uint32_t enableEntityMv;
        uint32_t pad0;
    };
    static_assert(sizeof(EntityMotionCBData) == 240u, "EntityMotionCBData must fit within 256B CB slot");

    Microsoft::WRL::ComPtr<ID3D12Device>         mDevice;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  mRootSignature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mPipelineState;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mDescriptorHeap;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mEntityCbUpload;
    Microsoft::WRL::ComPtr<ID3D12Resource>       mEntityBoxUpload;

    uint8_t* mMappedEntityCb  = nullptr;
    uint8_t* mMappedEntityBox = nullptr;
    uint32_t mDescriptorSize  = 0u;
    uint32_t mSlotCursor      = 0u;
    bool     mInitialized     = false;
};

} // namespace vibrantpt::dxr
