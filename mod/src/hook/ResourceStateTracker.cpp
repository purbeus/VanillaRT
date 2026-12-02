#include "hook/ResourceStateTracker.h"

#include <vector>

namespace vanillart::hook {

namespace {

void PushTransition(
    D3D12_RESOURCE_BARRIER* barriers,
    uint32_t&               barrierCount,
    uint32_t                maxBarriers,
    ID3D12Resource*         resource,
    D3D12_RESOURCE_STATES   beforeState,
    D3D12_RESOURCE_STATES   afterState
) noexcept {
    if (resource == nullptr || beforeState == afterState || barrierCount >= maxBarriers) {
        return;
    }
    D3D12_RESOURCE_BARRIER& b = barriers[barrierCount++];
    b                        = {};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource   = resource;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = beforeState;
    b.Transition.StateAfter  = afterState;
}

void PushUAV(
    D3D12_RESOURCE_BARRIER* barriers,
    uint32_t&               barrierCount,
    uint32_t                maxBarriers,
    ID3D12Resource*         resource
) noexcept {
    if (resource == nullptr || barrierCount >= maxBarriers) {
        return;
    }
    D3D12_RESOURCE_BARRIER& b = barriers[barrierCount++];
    b                        = {};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.UAV.pResource          = resource;
}

bool CreateCommittedTexture2D(
    ID3D12Device*                            device,
    uint32_t                                 width,
    uint32_t                                 height,
    DXGI_FORMAT                              format,
    D3D12_RESOURCE_STATES                    initialState,
    Microsoft::WRL::ComPtr<ID3D12Resource>&  outResource
) {
    D3D12_HEAP_PROPERTIES heapProps{};
    heapProps.Type                 = D3D12_HEAP_TYPE_DEFAULT;
    heapProps.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Alignment          = 0;
    desc.Width              = width;
    desc.Height             = height;
    desc.DepthOrArraySize   = 1;
    desc.MipLevels          = 1;
    desc.Format             = format;
    desc.SampleDesc.Count   = 1;
    desc.SampleDesc.Quality = 0;
    desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags              = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    return SUCCEEDED(device->CreateCommittedResource(
        &heapProps,
        D3D12_HEAP_FLAG_NONE,
        &desc,
        initialState,
        nullptr,
        IID_PPV_ARGS(outResource.ReleaseAndGetAddressOf())
    ));
}

bool CreateCommittedBuffer(
    ID3D12Device*                            device,
    uint64_t                                 byteSize,
    D3D12_RESOURCE_STATES                    initialState,
    Microsoft::WRL::ComPtr<ID3D12Resource>&  outResource
) {
    D3D12_HEAP_PROPERTIES heapProps{};
    heapProps.Type                 = D3D12_HEAP_TYPE_DEFAULT;
    heapProps.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Alignment          = 0;
    desc.Width              = byteSize;
    desc.Height             = 1;
    desc.DepthOrArraySize   = 1;
    desc.MipLevels          = 1;
    desc.Format             = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count   = 1;
    desc.SampleDesc.Quality = 0;
    desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags              = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    return SUCCEEDED(device->CreateCommittedResource(
        &heapProps,
        D3D12_HEAP_FLAG_NONE,
        &desc,
        initialState,
        nullptr,
        IID_PPV_ARGS(outResource.ReleaseAndGetAddressOf())
    ));
}

} // namespace

bool ResourceStateTracker::EnsureAuxiliaryResources(
    ID3D12Device* device,
    uint32_t      renderWidth,
    uint32_t      renderHeight
) {
    if (device == nullptr || renderWidth == 0u || renderHeight == 0u) {
        return false;
    }
    if (mRenderWidth == renderWidth && mRenderHeight == renderHeight &&
        mRoughnessTex && mSpecHitDistTex && mReservoirs[0] && mReservoirs[1]) {
        return true;
    }

    DeferReleaseResources();

    const uint64_t pixelCount = static_cast<uint64_t>(renderWidth) * static_cast<uint64_t>(renderHeight);
    const uint64_t reservoirBytes = pixelCount * sizeof(abi::DIReservoir);

    const bool ok =
        CreateCommittedTexture2D(
            device, renderWidth, renderHeight, DXGI_FORMAT_R8_UNORM,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mRoughnessTex
        ) &&
        CreateCommittedTexture2D(
            device, renderWidth, renderHeight, DXGI_FORMAT_R16_FLOAT,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSpecHitDistTex
        ) &&
        CreateCommittedBuffer(
            device, reservoirBytes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mReservoirs[0]
        ) &&
        CreateCommittedBuffer(
            device, reservoirBytes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mReservoirs[1]
        );

    if (!ok) {
        ReleaseResources();
        return false;
    }

    mRoughnessState    = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mSpecHitDistState  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mReservoirState[0] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mReservoirState[1] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mCurrReservoirIdx  = 0u;
    mRenderWidth       = renderWidth;
    mRenderHeight      = renderHeight;
    return true;
}

void ResourceStateTracker::TransitionPreDXR(
    ID3D12GraphicsCommandList*     cmdList,
    const abi::ArkeFrameResources& arkeRes,
    const TrackedArkeStates&       trackedStates,
    ID3D12Resource*                tlasResource
) {
    if (cmdList == nullptr) {
        return;
    }

    mSavedArkeStates = trackedStates;

    constexpr uint32_t     kMaxBarriers = 16u;
    D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
    uint32_t               barrierCount = 0u;

    // Arke G-buffer outputs -> RayQuery CS inputs/outputs
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex0, trackedStates.colortex0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex1, trackedStates.colortex1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex2, trackedStates.colortex2, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex3, trackedStates.colortex3, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex4, trackedStates.colortex4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.depthtex0, trackedStates.depthtex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // Mod-owned auxiliary buffers
    PushTransition(barriers, barrierCount, kMaxBarriers, mRoughnessTex.Get(), mRoughnessState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mRoughnessState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecHitDistTex.Get(), mSpecHitDistState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mSpecHitDistState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    const uint32_t curr = mCurrReservoirIdx;
    const uint32_t prev = 1u - curr;
    PushTransition(barriers, barrierCount, kMaxBarriers, mReservoirs[curr].Get(), mReservoirState[curr], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mReservoirState[curr] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    PushTransition(barriers, barrierCount, kMaxBarriers, mReservoirs[prev].Get(), mReservoirState[prev], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mReservoirState[prev] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    PushUAV(barriers, barrierCount, kMaxBarriers, tlasResource);

    if (barrierCount > 0u) {
        cmdList->ResourceBarrier(barrierCount, barriers);
    }
}

void ResourceStateTracker::TransitionPreDLSSRR(
    ID3D12GraphicsCommandList*     cmdList,
    const abi::ArkeFrameResources& arkeRes
) {
    if (cmdList == nullptr) {
        return;
    }

    constexpr uint32_t     kMaxBarriers = 16u;
    D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
    uint32_t               barrierCount = 0u;

    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    PushTransition(barriers, barrierCount, kMaxBarriers, mRoughnessTex.Get(), mRoughnessState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mRoughnessState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecHitDistTex.Get(), mSpecHitDistState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mSpecHitDistState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex5, mSavedArkeStates.colortex5, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    if (barrierCount > 0u) {
        cmdList->ResourceBarrier(barrierCount, barriers);
    }
}

void ResourceStateTracker::TransitionPreFinal(
    ID3D12GraphicsCommandList*     cmdList,
    const abi::ArkeFrameResources& arkeRes
) {
    if (cmdList == nullptr) {
        return;
    }

    constexpr uint32_t     kMaxBarriers = 16u;
    D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
    uint32_t               barrierCount = 0u;

    // Native DLSS-RR output -> Pixel Shader Resource (or saved SRV state) for final.fsh
    const D3D12_RESOURCE_STATES srvMask =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const D3D12_RESOURCE_STATES colortex5After =
        ((mSavedArkeStates.colortex5 & srvMask) != 0)
            ? mSavedArkeStates.colortex5
            : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex5, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, colortex5After);

    // Restore Arke G-buffers to their saved states prior to Stage B
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedArkeStates.colortex0);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedArkeStates.colortex1);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex2, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedArkeStates.colortex2);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex3, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedArkeStates.colortex3);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.colortex4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedArkeStates.colortex4);
    PushTransition(barriers, barrierCount, kMaxBarriers, arkeRes.depthtex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedArkeStates.depthtex0);

    if (barrierCount > 0u) {
        cmdList->ResourceBarrier(barrierCount, barriers);
    }

    mCurrReservoirIdx = 1u - mCurrReservoirIdx;
}

void ResourceStateTracker::DeferReleaseResources() noexcept {
    constexpr uint32_t kDeferFrames = 4u;
    if (mRoughnessTex) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mRoughnessTex), kDeferFrames });
    }
    if (mSpecHitDistTex) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mSpecHitDistTex), kDeferFrames });
    }
    if (mReservoirs[0]) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mReservoirs[0]), kDeferFrames });
    }
    if (mReservoirs[1]) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mReservoirs[1]), kDeferFrames });
    }
    mRenderWidth  = 0u;
    mRenderHeight = 0u;
}

void ResourceStateTracker::TickDeferredReleases() noexcept {
    for (auto it = mDeferredReleases.begin(); it != mDeferredReleases.end();) {
        if (it->framesLeft > 1u) {
            --it->framesLeft;
            ++it;
        } else {
            it = mDeferredReleases.erase(it);
        }
    }
}

void ResourceStateTracker::ReleaseResources() noexcept {
    mRoughnessTex.Reset();
    mSpecHitDistTex.Reset();
    mReservoirs[0].Reset();
    mReservoirs[1].Reset();
    mDeferredReleases.clear();
    mRenderWidth  = 0u;
    mRenderHeight = 0u;
}

} // namespace vanillart::hook
