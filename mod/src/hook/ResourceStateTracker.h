#pragma once

#include "ContractABI.h"

#include <cstdint>
#include <d3d12.h>
#include <vector>
#include <wrl/client.h>

namespace vibrantpt::hook {

struct TrackedFrameStates {
    D3D12_RESOURCE_STATES colortex0 = D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_RESOURCE_STATES colortex1 = D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_RESOURCE_STATES colortex2 = D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_RESOURCE_STATES colortex3 = D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_RESOURCE_STATES colortex4 = D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_RESOURCE_STATES colortex5 = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES colortex6 = D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_RESOURCE_STATES colortex7 = D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_RESOURCE_STATES depthtex0 = D3D12_RESOURCE_STATE_DEPTH_WRITE;
};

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

    /// Ensures internal-resolution downsampled G-buffer and noisy radiance textures for DLSS upscaling.
    bool EnsureScaledResources(ID3D12Device* device, uint32_t scaledWidth, uint32_t scaledHeight);

    /// Barrier Set 1: Pre-DXR RayQuery compute pass transitions + optional TLAS UAV barrier.
    void TransitionPreDXR(
        ID3D12GraphicsCommandList*     cmdList,
        const abi::VibrantPtFrameResources& frameRes,
        const TrackedFrameStates&       trackedStates,
        ID3D12Resource*                tlasResource,
        bool                           useScaledInternal = false
    );

    /// Transitions downsampled internal G-buffers from UAV -> NON_PIXEL_SHADER_RESOURCE before RayQuery.
    void TransitionPostDownsample(ID3D12GraphicsCommandList* cmdList);

    /// RenderDragon native splice barrier helpers (w29):
    void TransitionPreRenderDragonUnpack(
        ID3D12GraphicsCommandList* cmdList,
        ID3D12Resource*            opaqueDepth,
        ID3D12Resource*            tlasResource
    );
    void TransitionPostRenderDragonUnpack(
        ID3D12GraphicsCommandList* cmdList,
        ID3D12Resource*            opaqueDepth
    );
    void TransitionRenderDragonPreDLSSRR(ID3D12GraphicsCommandList* cmdList);
    void AdvanceRenderDragonPingPong() noexcept {
        mCurrReservoirIdx = 1u - mCurrReservoirIdx;
        mVolPingPong     ^= 1u;
    }

    /// Defers releasing scaled internal G-buffer resources safely.
    void DeferReleaseScaledResources(uint64_t retireFence = 0ull) noexcept;

    /// Barrier Set 2: Pre-DLSS-RR transitions (UAVs -> NON_PIXEL_SHADER_RESOURCE, colortex5 -> UAV).
    void TransitionPreDLSSRR(
        ID3D12GraphicsCommandList*     cmdList,
        const abi::VibrantPtFrameResources& frameRes
    );

    /// Barrier Set 3: Pre-final.fsh transitions (colortex5 -> PIXEL_SHADER_RESOURCE) and reservoir swap.
    void TransitionPreFinal(
        ID3D12GraphicsCommandList*     cmdList,
        const abi::VibrantPtFrameResources& frameRes
    );

    /// Defers releasing GPU resources until retireFence completes (or 4 frames fallback) so in-flight command lists don't fault.
    void DeferReleaseResources(uint64_t retireFence = 0ull) noexcept;

    /// Steps deferred release lifetimes once per SwapChain::Present (retires by GPU fence when completedFence > 0).
    void TickDeferredReleases(uint64_t completedFence = 0ull) noexcept;

    /// Releases all D3D12 auxiliary buffers cleanly (device shutdown only).
    void ReleaseResources() noexcept;

    [[nodiscard]] ID3D12Resource* RoughnessResource() const noexcept { return mRoughnessTex.Get(); }
    [[nodiscard]] ID3D12Resource* SpecHitDistResource() const noexcept { return mSpecHitDistTex.Get(); }
    [[nodiscard]] ID3D12Resource* SpecAlbedoResource() const noexcept { return mSpecAlbedoTex.Get(); }
    [[nodiscard]] ID3D12Resource* CurrReservoirBuffer() const noexcept { return mReservoirs[mCurrReservoirIdx].Get(); }
    [[nodiscard]] ID3D12Resource* PrevReservoirBuffer() const noexcept { return mReservoirs[1u - mCurrReservoirIdx].Get(); }
    [[nodiscard]] ID3D12Resource* CurrVolumetricResource() const noexcept { return mVolumetricTex[mVolPingPong & 1u].Get(); }
    [[nodiscard]] ID3D12Resource* PrevVolumetricResource() const noexcept { return mVolumetricTex[1u - (mVolPingPong & 1u)].Get(); }
    [[nodiscard]] bool ConsumeVolumetricReset() const noexcept {
        const bool was = mVolumetricHistoryInvalid;
        mVolumetricHistoryInvalid = false;
        return was;
    }
    void RequestVolumetricReset() noexcept { mVolumetricHistoryInvalid = true; }

    [[nodiscard]] ID3D12Resource* ScaledColor0() const noexcept { return mScaledC0.Get(); }
    [[nodiscard]] ID3D12Resource* ScaledColor1() const noexcept { return mScaledC1.Get(); }
    [[nodiscard]] ID3D12Resource* ScaledColor2() const noexcept { return mScaledC2.Get(); }
    [[nodiscard]] ID3D12Resource* ScaledColor3() const noexcept { return mScaledC3.Get(); }
    [[nodiscard]] ID3D12Resource* ScaledColor4() const noexcept { return mScaledC4.Get(); }
    [[nodiscard]] ID3D12Resource* ScaledDepth() const noexcept { return mScaledDepth.Get(); }

    [[nodiscard]] uint32_t RenderWidth() const noexcept { return mRenderWidth; }
    [[nodiscard]] uint32_t RenderHeight() const noexcept { return mRenderHeight; }

private:
    Microsoft::WRL::ComPtr<ID3D12Resource> mRoughnessTex;
    Microsoft::WRL::ComPtr<ID3D12Resource> mSpecHitDistTex;
    Microsoft::WRL::ComPtr<ID3D12Resource> mSpecAlbedoTex;
    Microsoft::WRL::ComPtr<ID3D12Resource> mReservoirs[2];
    Microsoft::WRL::ComPtr<ID3D12Resource> mVolumetricTex[2];

    Microsoft::WRL::ComPtr<ID3D12Resource> mScaledC0;
    Microsoft::WRL::ComPtr<ID3D12Resource> mScaledC1;
    Microsoft::WRL::ComPtr<ID3D12Resource> mScaledC2;
    Microsoft::WRL::ComPtr<ID3D12Resource> mScaledC3;
    Microsoft::WRL::ComPtr<ID3D12Resource> mScaledC4;
    Microsoft::WRL::ComPtr<ID3D12Resource> mScaledDepth;
    D3D12_RESOURCE_STATES                  mScaledC0State   = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES                  mScaledGbufState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    uint32_t                               mScaledWidth     = 0u;
    uint32_t                               mScaledHeight    = 0u;

    D3D12_RESOURCE_STATES mRoughnessState   = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES mSpecHitDistState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES mSpecAlbedoState  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES mReservoirState[2] = {
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
    };

    TrackedFrameStates mSavedFrameStates{};

    struct DeferredAuxResource {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource;
        uint32_t                               framesLeft  = 0u;
        uint64_t                               retireFence = 0ull;
    };
    std::vector<DeferredAuxResource> mDeferredReleases;

    uint32_t mCurrReservoirIdx = 0u;
    uint32_t mVolPingPong = 0u;
    mutable bool mVolumetricHistoryInvalid = true;
    uint32_t mRenderWidth      = 0u;
    uint32_t mRenderHeight     = 0u;
};

} // namespace vibrantpt::hook
