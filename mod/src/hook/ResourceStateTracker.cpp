#include "hook/ResourceStateTracker.h"

#include <vector>

namespace vanillart::hook {

namespace {

void PushTransition(
    std::vector<D3D12_RESOURCE_BARRIER>& barriers,
    ID3D12Resource*                      resource,
    D3D12_RESOURCE_STATES                beforeState,
    D3D12_RESOURCE_STATES                afterState
) {
    if (resource == nullptr || beforeState == afterState) {
        return;
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource   = resource;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = beforeState;
    b.Transition.StateAfter  = afterState;
    barriers.push_back(b);
}

void PushUAV(std::vector<D3D12_RESOURCE_BARRIER>& barriers, ID3D12Resource* resource) {
    if (resource == nullptr) {
        return;
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.Flags         = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.UAV.pResource = resource;
    barriers.push_back(b);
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

    ReleaseResources();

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
    ID3D12Resource*                tlasResource
) {
    if (cmdList == nullptr) {
        return;
    }

    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    barriers.reserve(12);

    // Arke G-buffer outputs -> RayQuery CS inputs/outputs
    PushTransition(barriers, arkeRes.colortex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, arkeRes.colortex1, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, arkeRes.colortex2, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, arkeRes.colortex3, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    PushTransition(barriers, arkeRes.colortex4, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, arkeRes.depthtex0, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // Mod-owned auxiliary buffers
    PushTransition(barriers, mRoughnessTex.Get(), mRoughnessState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mRoughnessState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    PushTransition(barriers, mSpecHitDistTex.Get(), mSpecHitDistState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mSpecHitDistState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    const uint32_t curr = mCurrReservoirIdx;
    const uint32_t prev = 1u - curr;
    PushTransition(barriers, mReservoirs[curr].Get(), mReservoirState[curr], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    mReservoirState[curr] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    PushTransition(barriers, mReservoirs[prev].Get(), mReservoirState[prev], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mReservoirState[prev] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    PushUAV(barriers, tlasResource);

    if (!barriers.empty()) {
        cmdList->ResourceBarrier(static_cast<uint32_t>(barriers.size()), barriers.data());
    }
}

void ResourceStateTracker::TransitionPreDLSSRR(
    ID3D12GraphicsCommandList*     cmdList,
    const abi::ArkeFrameResources& arkeRes
) {
    if (cmdList == nullptr) {
        return;
    }

    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    barriers.reserve(6);

    PushTransition(barriers, arkeRes.colortex0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    PushTransition(barriers, arkeRes.colortex3, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    PushTransition(barriers, mRoughnessTex.Get(), mRoughnessState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mRoughnessState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    PushTransition(barriers, mSpecHitDistTex.Get(), mSpecHitDistState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    mSpecHitDistState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    PushTransition(barriers, arkeRes.colortex5, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    if (!barriers.empty()) {
        cmdList->ResourceBarrier(static_cast<uint32_t>(barriers.size()), barriers.data());
    }
}

void ResourceStateTracker::TransitionPreFinal(
    ID3D12GraphicsCommandList*     cmdList,
    const abi::ArkeFrameResources& arkeRes
) {
    if (cmdList == nullptr) {
        return;
    }

    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    barriers.reserve(6);

    // Native DLSS-RR output -> Pixel Shader Resource for final.fsh
    PushTransition(barriers, arkeRes.colortex5, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    // Restore Arke G-buffers to expected next-frame RenderTarget / DepthWrite states
    PushTransition(barriers, arkeRes.colortex1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    PushTransition(barriers, arkeRes.colortex2, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    PushTransition(barriers, arkeRes.colortex3, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    PushTransition(barriers, arkeRes.colortex4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    PushTransition(barriers, arkeRes.depthtex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);

    if (!barriers.empty()) {
        cmdList->ResourceBarrier(static_cast<uint32_t>(barriers.size()), barriers.data());
    }

    mCurrReservoirIdx = 1u - mCurrReservoirIdx;
}

void ResourceStateTracker::ReleaseResources() noexcept {
    mRoughnessTex.Reset();
    mSpecHitDistTex.Reset();
    mReservoirs[0].Reset();
    mReservoirs[1].Reset();
    mRenderWidth  = 0u;
    mRenderHeight = 0u;
}

} // namespace vanillart::hook
