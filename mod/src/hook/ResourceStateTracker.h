#pragma once

#include "ContractABI.h"

#include <cstdint>
#include <d3d12.h>
#include <wrl/client.h>

namespace vanillart::hook {

/// Allocates mod-owned internal-resolution auxiliary UAVs and executes the exact
/// CONTRACT.md §3.1 D3D12_RESOURCE_BARRIER transitions across Stage A -> B -> C -> D.
class ResourceStateTracker {
public:
    ResourceStateTracker() = default;
    ~ResourceStateTracker() { ReleaseResources(); }

    ResourceStateTracker(const ResourceStateTracker&)            = delete;
    ResourceStateTracker& operator=(const ResourceStateTracker&) = delete;

    /// Ensures auxiliary textures and ping-pong ReSTIR reservoir buffers match internal render resolution.
    bool EnsureAuxiliaryResources(ID3D12Device* device, uint32_t renderWidth, uint32_t renderHeight);

    /// Barrier Set 1: Pre-DXR RayQuery compute pass transitions + optional TLAS UAV barrier.
    void TransitionPreDXR(
        ID3D12GraphicsCommandList*     cmdList,
        const abi::ArkeFrameResources& arkeRes,
        ID3D12Resource*                tlasResource
    );

    /// Barrier Set 2: Pre-DLSS-RR transitions (UAVs -> NON_PIXEL_SHADER_RESOURCE, colortex5 -> UAV).
    void TransitionPreDLSSRR(
        ID3D12GraphicsCommandList*     cmdList,
        const abi::ArkeFrameResources& arkeRes
    );

    /// Barrier Set 3: Pre-final.fsh transitions (colortex5 -> PIXEL_SHADER_RESOURCE) and reservoir swap.
    void TransitionPreFinal(
        ID3D12GraphicsCommandList*     cmdList,
        const abi::ArkeFrameResources& arkeRes
    );

    /// Releases all D3D12 auxiliary buffers cleanly.
    void ReleaseResources() noexcept;

    [[nodiscard]] ID3D12Resource* RoughnessResource() const noexcept { return mRoughnessTex.Get(); }
    [[nodiscard]] ID3D12Resource* SpecHitDistResource() const noexcept { return mSpecHitDistTex.Get(); }
    [[nodiscard]] ID3D12Resource* CurrReservoirBuffer() const noexcept { return mReservoirs[mCurrReservoirIdx].Get(); }
    [[nodiscard]] ID3D12Resource* PrevReservoirBuffer() const noexcept { return mReservoirs[1u - mCurrReservoirIdx].Get(); }

    [[nodiscard]] uint32_t RenderWidth() const noexcept { return mRenderWidth; }
    [[nodiscard]] uint32_t RenderHeight() const noexcept { return mRenderHeight; }

private:
    Microsoft::WRL::ComPtr<ID3D12Resource> mRoughnessTex;
    Microsoft::WRL::ComPtr<ID3D12Resource> mSpecHitDistTex;
    Microsoft::WRL::ComPtr<ID3D12Resource> mReservoirs[2];

    D3D12_RESOURCE_STATES mRoughnessState   = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES mSpecHitDistState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES mReservoirState[2] = {
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
    };

    uint32_t mCurrReservoirIdx = 0u;
    uint32_t mRenderWidth      = 0u;
    uint32_t mRenderHeight     = 0u;
};

} // namespace vanillart::hook
