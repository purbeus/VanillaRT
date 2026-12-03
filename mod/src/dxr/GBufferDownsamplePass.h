#pragma once

#include "ContractABI.h"
#include "hook/ResourceStateTracker.h"

#include <cstdint>
#include <d3d12.h>
#include <wrl/client.h>

namespace vanillart::dxr {

/// Point-samples Arke's native G-buffers (colortex1..4, depthtex0) into mod-owned
/// internal-resolution textures when DLSS-RR upscaling (Quality..Ultra Performance) is active.
class GBufferDownsamplePass {
public:
    GBufferDownsamplePass() = default;
    ~GBufferDownsamplePass() { Shutdown(); }

    GBufferDownsamplePass(const GBufferDownsamplePass&)            = delete;
    GBufferDownsamplePass& operator=(const GBufferDownsamplePass&) = delete;

    bool Initialize(ID3D12Device* device);
    void Shutdown() noexcept;

    void Dispatch(
        ID3D12GraphicsCommandList*        cmdList,
        const abi::ArkeFrameResources&    nativeRes,
        const hook::ResourceStateTracker& stateTracker,
        uint32_t                          srcWidth,
        uint32_t                          srcHeight,
        uint32_t                          dstWidth,
        uint32_t                          dstHeight
    );

    [[nodiscard]] bool IsReady() const noexcept { return mInitialized; }

private:
    static constexpr uint32_t kFrameSlots          = 3u;
    static constexpr uint32_t kDescriptorsPerFrame = 10u; // 5 SRVs + 5 UAVs

    Microsoft::WRL::ComPtr<ID3D12Device>         mDevice;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  mRootSignature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  mPipelineState;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> mDescriptorHeap;

    uint32_t mDescriptorSize = 0u;
    uint32_t mSlotCursor     = 0u;
    bool     mInitialized    = false;
};

} // namespace vanillart::dxr