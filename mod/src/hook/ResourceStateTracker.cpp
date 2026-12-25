#include "hook/ResourceStateTracker.h"

#include <vector>

namespace vibrantpt::hook {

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
        mRoughnessTex && mSpecHitDistTex && mSpecAlbedoTex && mReservoirs[0] && mReservoirs[1] &&
        mVolumetricTex[0] && mVolumetricTex[1]) {
        return true;
    }

    DeferReleaseResources();

    const uint64_t reservoirBytes = std::max<uint64_t>(256ull, static_cast<uint64_t>(renderWidth) * static_cast<uint64_t>(renderHeight) * sizeof(abi::DIReservoir));
    const uint32_t halfW = std::max(1u, (renderWidth + 1u) / 2u);
    const uint32_t halfH = std::max(1u, (renderHeight + 1u) / 2u);

    const bool ok =
        CreateCommittedTexture2D(
            device, renderWidth, renderHeight, DXGI_FORMAT_R8_UNORM,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mRoughnessTex
        ) &&
        CreateCommittedTexture2D(
            device, renderWidth, renderHeight, DXGI_FORMAT_R16_FLOAT,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSpecHitDistTex
        ) &&
        CreateCommittedTexture2D(
            device, renderWidth, renderHeight, DXGI_FORMAT_R8G8B8A8_UNORM,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSpecAlbedoTex
        ) &&
        CreateCommittedBuffer(
            device, reservoirBytes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mReservoirs[0]
        ) &&
        CreateCommittedBuffer(
            device, reservoirBytes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mReservoirs[1]
        ) &&
        CreateCommittedTexture2D(
            device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mVolumetricTex[0]
        ) &&
        CreateCommittedTexture2D(
            device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mVolumetricTex[1]
        );

    if (!ok) {
        // G-01: Never call ReleaseResources() here — clearing mDeferredReleases frees in-flight GPU buffers!
        DeferReleaseResources();
        return false;
    }

    mRoughnessState    = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mSpecHitDistState  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mSpecAlbedoState   = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mReservoirState[0] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mReservoirState[1] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mCurrReservoirIdx  = 0u;
    mVolPingPong       = 0u;
    mVolumetricHistoryInvalid = true;
    mRenderWidth       = renderWidth;
    mRenderHeight      = renderHeight;
    return true;
}

bool ResourceStateTracker::EnsureScaledResources(
    ID3D12Device* device,
    uint32_t      scaledWidth,
    uint32_t      scaledHeight
) {
    if (device == nullptr || scaledWidth == 0u || scaledHeight == 0u) {
        return false;
    }
    if (mScaledWidth == scaledWidth && mScaledHeight == scaledHeight &&
        mScaledC0 && mScaledC1 && mScaledC2 && mScaledC3 && mScaledC4 && mScaledDepth) {
        return true;
    }

    DeferReleaseScaledResources();

    const bool ok =
        CreateCommittedTexture2D(device, scaledWidth, scaledHeight, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mScaledC0) &&
        CreateCommittedTexture2D(device, scaledWidth, scaledHeight, DXGI_FORMAT_R8G8B8A8_UNORM,     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mScaledC1) &&
        CreateCommittedTexture2D(device, scaledWidth, scaledHeight, DXGI_FORMAT_R8G8B8A8_UNORM,     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mScaledC2) &&
        CreateCommittedTexture2D(device, scaledWidth, scaledHeight, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mScaledC3) &&
        CreateCommittedTexture2D(device, scaledWidth, scaledHeight, DXGI_FORMAT_R16G16_FLOAT,       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mScaledC4) &&
        CreateCommittedTexture2D(device, scaledWidth, scaledHeight, DXGI_FORMAT_R32_FLOAT,          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mScaledDepth);

    if (!ok) {
        DeferReleaseScaledResources();
        return false;
    }

    mScaledC0State   = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mScaledGbufState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mScaledWidth     = scaledWidth;
    mScaledHeight    = scaledHeight;
    return true;
}

void ResourceStateTracker::DeferReleaseScaledResources(uint64_t retireFence) noexcept {
    constexpr uint32_t kDeferFrames = 4u;
    auto deferOne = [&](Microsoft::WRL::ComPtr<ID3D12Resource>& r) {
        if (r) {
            mDeferredReleases.push_back(DeferredAuxResource{ std::move(r), kDeferFrames, retireFence });
        }
    };
    deferOne(mScaledC0);
    deferOne(mScaledC1);
    deferOne(mScaledC2);
    deferOne(mScaledC3);
    deferOne(mScaledC4);
    deferOne(mScaledDepth);
    mScaledC0State   = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mScaledGbufState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mScaledWidth     = 0u;
    mScaledHeight    = 0u;
}

void ResourceStateTracker::TransitionPreDXR(
    ID3D12GraphicsCommandList*     cmdList,
    const abi::VibrantPtFrameResources& frameRes,
    const TrackedFrameStates&       trackedStates,
    ID3D12Resource*                tlasResource,
    bool                           useScaledInternal
) {
    if (cmdList == nullptr) {
        return;
    }

    mSavedFrameStates = trackedStates;

    constexpr uint32_t     kMaxBarriers = 24u;
    D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
    uint32_t               barrierCount = 0u;

    // RenderDragon G-buffer outputs -> RayQuery / Downsample CS inputs
    PushTransition(
        barriers, barrierCount, kMaxBarriers, frameRes.colortex0, trackedStates.colortex0,
        useScaledInternal ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_UNORDERED_ACCESS
    );
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex1, trackedStates.colortex1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex2, trackedStates.colortex2, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex3, trackedStates.colortex3, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex4, trackedStates.colortex4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (frameRes.colortex6) PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex6, trackedStates.colortex6, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (frameRes.colortex7) PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex7, trackedStates.colortex7, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.depthtex0, trackedStates.depthtex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    if (useScaledInternal) {
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC0.Get(),    mScaledC0State,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC1.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC2.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC3.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC4.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledDepth.Get(), mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        mScaledC0State   = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        mScaledGbufState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }

    // Mod-owned auxiliary buffers
    PushTransition(barriers, barrierCount, kMaxBarriers, mRoughnessTex.Get(), mRoughnessState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mRoughnessState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecHitDistTex.Get(), mSpecHitDistState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mSpecHitDistState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecAlbedoTex.Get(), mSpecAlbedoState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mSpecAlbedoState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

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

void ResourceStateTracker::TransitionPostDownsample(ID3D12GraphicsCommandList* cmdList) {
    if (cmdList == nullptr || mScaledGbufState == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
        return;
    }
    constexpr uint32_t     kMaxBarriers = 8u;
    D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
    uint32_t               barrierCount = 0u;
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC1.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC2.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC3.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC4.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledDepth.Get(), mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mScaledGbufState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (barrierCount > 0u) {
        cmdList->ResourceBarrier(barrierCount, barriers);
    }
}

void ResourceStateTracker::TransitionPreDLSSRR(
    ID3D12GraphicsCommandList*     cmdList,
    const abi::VibrantPtFrameResources& frameRes
) {
    if (cmdList == nullptr) {
        return;
    }

    constexpr uint32_t     kMaxBarriers = 16u;
    D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
    uint32_t               barrierCount = 0u;

    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    PushTransition(barriers, barrierCount, kMaxBarriers, mRoughnessTex.Get(), mRoughnessState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mRoughnessState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecHitDistTex.Get(), mSpecHitDistState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mSpecHitDistState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecAlbedoTex.Get(), mSpecAlbedoState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mSpecAlbedoState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    if (mScaledC0 && frameRes.colortex0 == mScaledC0.Get()) {
        mScaledC0State = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex5, mSavedFrameStates.colortex5, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    if (barrierCount > 0u) {
        cmdList->ResourceBarrier(barrierCount, barriers);
    }
}

void ResourceStateTracker::TransitionPreFinal(
    ID3D12GraphicsCommandList*     cmdList,
    const abi::VibrantPtFrameResources& frameRes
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
        ((mSavedFrameStates.colortex5 & srvMask) != 0)
            ? mSavedFrameStates.colortex5
            : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex5, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, colortex5After);

    // Restore RenderDragon G-buffers to their saved states prior to Stage B
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedFrameStates.colortex0);
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedFrameStates.colortex1);
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex2, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedFrameStates.colortex2);
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex3, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedFrameStates.colortex3);
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedFrameStates.colortex4);
    if (frameRes.colortex6) PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex6, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedFrameStates.colortex6);
    if (frameRes.colortex7) PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.colortex7, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedFrameStates.colortex7);
    PushTransition(barriers, barrierCount, kMaxBarriers, frameRes.depthtex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSavedFrameStates.depthtex0);

    if (barrierCount > 0u) {
        cmdList->ResourceBarrier(barrierCount, barriers);
    }

    mCurrReservoirIdx = 1u - mCurrReservoirIdx;
    mVolPingPong     ^= 1u;
}

void ResourceStateTracker::TransitionPreRenderDragonUnpack(
    ID3D12GraphicsCommandList* cmdList,
    ID3D12Resource*            opaqueDepth,
    ID3D12Resource*            tlasResource
) {
    if (cmdList == nullptr) return;
    constexpr uint32_t     kMaxBarriers = 16u;
    D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
    uint32_t               barrierCount = 0u;

    PushTransition(barriers, barrierCount, kMaxBarriers, opaqueDepth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC0.Get(),    mScaledC0State,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC1.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC2.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC3.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC4.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledDepth.Get(), mScaledGbufState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mScaledC0State   = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    mScaledGbufState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    PushTransition(barriers, barrierCount, kMaxBarriers, mRoughnessTex.Get(),   mRoughnessState,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecHitDistTex.Get(), mSpecHitDistState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecAlbedoTex.Get(),  mSpecAlbedoState,  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mRoughnessState   = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    mSpecHitDistState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    mSpecAlbedoState  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    const uint32_t curr = mCurrReservoirIdx;
    const uint32_t prev = 1u - curr;
    PushTransition(barriers, barrierCount, kMaxBarriers, mReservoirs[curr].Get(), mReservoirState[curr], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, barrierCount, kMaxBarriers, mReservoirs[prev].Get(), mReservoirState[prev], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mReservoirState[curr] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    mReservoirState[prev] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    PushUAV(barriers, barrierCount, kMaxBarriers, tlasResource);
    if (barrierCount > 0u) cmdList->ResourceBarrier(barrierCount, barriers);
}

void ResourceStateTracker::TransitionPostRenderDragonUnpack(
    ID3D12GraphicsCommandList* cmdList,
    ID3D12Resource*            opaqueDepth
) {
    if (cmdList == nullptr) return;
    constexpr uint32_t     kMaxBarriers = 8u;
    D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
    uint32_t               barrierCount = 0u;
    PushTransition(barriers, barrierCount, kMaxBarriers, opaqueDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    if (mScaledGbufState != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC1.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC2.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC3.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC4.Get(),    mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        PushTransition(barriers, barrierCount, kMaxBarriers, mScaledDepth.Get(), mScaledGbufState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        mScaledGbufState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }
    if (barrierCount > 0u) cmdList->ResourceBarrier(barrierCount, barriers);
}

void ResourceStateTracker::TransitionRenderDragonPreDLSSRR(ID3D12GraphicsCommandList* cmdList) {
    if (cmdList == nullptr) return;
    constexpr uint32_t     kMaxBarriers = 8u;
    D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
    uint32_t               barrierCount = 0u;
    PushTransition(barriers, barrierCount, kMaxBarriers, mScaledC0.Get(),       mScaledC0State,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, mRoughnessTex.Get(),   mRoughnessState,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecHitDistTex.Get(), mSpecHitDistState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, barrierCount, kMaxBarriers, mSpecAlbedoTex.Get(),  mSpecAlbedoState,  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mScaledC0State    = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mRoughnessState   = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mSpecHitDistState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    mSpecAlbedoState  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (barrierCount > 0u) cmdList->ResourceBarrier(barrierCount, barriers);
}

void ResourceStateTracker::DeferReleaseResources(uint64_t retireFence) noexcept {
    constexpr uint32_t kDeferFrames = 4u;
    if (mRoughnessTex) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mRoughnessTex), kDeferFrames, retireFence });
    }
    if (mSpecHitDistTex) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mSpecHitDistTex), kDeferFrames, retireFence });
    }
    if (mSpecAlbedoTex) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mSpecAlbedoTex), kDeferFrames, retireFence });
    }
    if (mReservoirs[0]) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mReservoirs[0]), kDeferFrames, retireFence });
    }
    if (mReservoirs[1]) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mReservoirs[1]), kDeferFrames, retireFence });
    }
    if (mVolumetricTex[0]) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mVolumetricTex[0]), kDeferFrames, retireFence });
    }
    if (mVolumetricTex[1]) {
        mDeferredReleases.push_back(DeferredAuxResource{ std::move(mVolumetricTex[1]), kDeferFrames, retireFence });
    }
    mVolumetricHistoryInvalid = true;
    mRenderWidth  = 0u;
    mRenderHeight = 0u;
}

void ResourceStateTracker::TickDeferredReleases(uint64_t completedFence) noexcept {
    for (auto it = mDeferredReleases.begin(); it != mDeferredReleases.end();) {
        if (it->retireFence > 0ull && completedFence > 0ull) {
            if (completedFence >= it->retireFence) {
                it = mDeferredReleases.erase(it);
            } else {
                ++it;
            }
        } else if (it->framesLeft > 1u) {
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
    mSpecAlbedoTex.Reset();
    mReservoirs[0].Reset();
    mReservoirs[1].Reset();
    mVolumetricTex[0].Reset();
    mVolumetricTex[1].Reset();
    mScaledC0.Reset();
    mScaledC1.Reset();
    mScaledC2.Reset();
    mScaledC3.Reset();
    mScaledC4.Reset();
    mScaledDepth.Reset();
    mVolumetricHistoryInvalid = true;
    mDeferredReleases.clear();
    mRenderWidth  = 0u;
    mRenderHeight = 0u;
    mScaledWidth  = 0u;
    mScaledHeight = 0u;
}

} // namespace vibrantpt::hook
