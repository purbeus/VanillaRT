#include "core/SettingsStore.h"
#include "dxr/RenderDragonUnpackPass.h"
#include "dxr/RenderDragonUnpackDXIL.h"
#include "dxr/RenderDragonTranslucentUnpackDXIL.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>

namespace vibrantpt::dxr {

namespace {

DXGI_FORMAT ResolveRdDepthSrvFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_UNORM:
        return DXGI_FORMAT_R16_UNORM;
    default:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    }
}

void CreateRdTex2DSRV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format                  = fmt;
    d.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels     = 1u;
    dev->CreateShaderResourceView(res, &d, dst);
}

void CreateRdStructBufSRV(
    ID3D12Device*               dev,
    ID3D12Resource*             res,
    uint32_t                    firstElem,
    uint32_t                    numElems,
    uint32_t                    stride,
    D3D12_CPU_DESCRIPTOR_HANDLE dst
) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format                     = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension              = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping    = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.FirstElement        = firstElem;
    d.Buffer.NumElements         = numElems;
    d.Buffer.StructureByteStride = stride;
    dev->CreateShaderResourceView(res, &d, dst);
}

void CreateRdTex2DUAV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format        = fmt;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

bool CreateRdUploadBuf(
    ID3D12Device*                           dev,
    uint64_t                                bytes,
    Microsoft::WRL::ComPtr<ID3D12Resource>& outRes
) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width            = bytes;
    desc.Height           = 1u;
    desc.DepthOrArraySize = 1u;
    desc.MipLevels        = 1u;
    desc.SampleDesc.Count = 1u;
    desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return SUCCEEDED(dev->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&outRes)
    ));
}

void CreateRdTex3DSRV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{}; d.Format = fmt; d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; d.Texture3D.MipLevels = 1u;
    dev->CreateShaderResourceView(res, 
&
d, dst);
}
void CreateRdRawBufUAV(ID3D12Device* dev, ID3D12Resource* res, uint32_t numUint32, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format              = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension       = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement = 0u;
    d.Buffer.NumElements  = numUint32;
    d.Buffer.Flags        = D3D12_BUFFER_UAV_FLAG_RAW;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

struct PendingVoxelBlockIds { int32_t cx = 0, cy = 0, cz = 0; uint8_t data[4096]{}; };
std::mutex                       g_VoxelIdMutex;
std::deque<PendingVoxelBlockIds> g_VoxelIdQueue;
std::atomic<bool>                g_VoxelGpuClearPending{ false };
std::atomic<ID3D12Resource*>     g_ActiveVoxelBlockIdTexPtr{ nullptr };
std::atomic<uint32_t>            g_LivePackGrassRgb24{ 0u };
std::atomic<uint32_t>            g_LivePackFoliageRgb24{ 0u };
} // namespace
void RenderDragonUnpackPass::SubmitVoxelBlockIdSubchunk(int32_t cx, int32_t cy, int32_t cz, const uint8_t ids4096[4096]) noexcept {
    if (ids4096 == nullptr) return;
    std::lock_guard<std::mutex> lk(g_VoxelIdMutex);
    if (g_VoxelIdQueue.size() >= 8192u) g_VoxelIdQueue.pop_front();
    PendingVoxelBlockIds item{}; item.cx = cx; item.cy = cy; item.cz = cz; std::memcpy(item.data, ids4096, 4096u);
    g_VoxelIdQueue.push_back(item);
}
void RenderDragonUnpackPass::ClearVoxelBlockIdVolume() noexcept {
    std::lock_guard<std::mutex> lk(g_VoxelIdMutex);
    g_VoxelIdQueue.clear();
    g_VoxelGpuClearPending.store(true, std::memory_order_release);
    g_LivePackGrassRgb24.store(0u, std::memory_order_release);
    g_LivePackFoliageRgb24.store(0u, std::memory_order_release);
}
bool RenderDragonUnpackPass::TryGetLivePackColors(uint32_t& outGrassRgb24, uint32_t& outFoliageRgb24) noexcept {
    outGrassRgb24   = g_LivePackGrassRgb24.load(std::memory_order_acquire);
    outFoliageRgb24 = g_LivePackFoliageRgb24.load(std::memory_order_acquire);
    return (outGrassRgb24 != 0u) || (outFoliageRgb24 != 0u);
}

bool RenderDragonUnpackPass::Initialize(ID3D12Device* device) {
    if (mInitialized && mDevice.Get() == device) {
        return true;
    }
    if (device == nullptr) {
        return false;
    }

    Shutdown();
    mDevice = device;

    D3D12_DESCRIPTOR_RANGE srvRange{};
    srvRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors                    = 7u; // t0..t6
    srvRange.BaseShaderRegister                = 0u;
    srvRange.RegisterSpace                     = 0u;
    srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_DESCRIPTOR_RANGE uavRange{};
    uavRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors                    = 6u; // u0..u5
    uavRange.BaseShaderRegister                = 0u;
    uavRange.RegisterSpace                     = 0u;
    uavRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_ROOT_PARAMETER params[4]{};
    params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0u; // b0
    params[0].Constants.RegisterSpace  = 0u;
    params[0].Constants.Num32BitValues = 4u;
    params[0].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor.ShaderRegister = 1u; // b1
    params[1].Descriptor.RegisterSpace  = 0u;
    params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 1u;
    params[2].DescriptorTable.pDescriptorRanges   = &srvRange;
    params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    params[3].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[3].DescriptorTable.NumDescriptorRanges = 1u;
    params[3].DescriptorTable.pDescriptorRanges   = &uavRange;
    params[3].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters = 4u;
    rsDesc.pParameters   = params;
    rsDesc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    Microsoft::WRL::ComPtr<ID3DBlob> serialized;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors))) {
        Shutdown();
        return false;
    }
    if (FAILED(mDevice->CreateRootSignature(
            0u, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&mRootSignature)))) {
        Shutdown();
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature     = mRootSignature.Get();
    psoDesc.CS.pShaderBytecode = kRenderDragonUnpackDXIL;
    psoDesc.CS.BytecodeLength  = sizeof(kRenderDragonUnpackDXIL);
    if (FAILED(mDevice->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&mPipelineState)))) {
        Shutdown();
        return false;
    }

    psoDesc.CS.pShaderBytecode = kRenderDragonTranslucentUnpackDXIL;
    psoDesc.CS.BytecodeLength  = sizeof(kRenderDragonTranslucentUnpackDXIL);
    if (FAILED(mDevice->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&mTransPipelineState)))) {
        Shutdown();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = kFrameSlots * kDescriptorsPerFrame;
    heapDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(mDevice->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mDescriptorHeap)))) {
        Shutdown();
        return false;
    }

    if (!CreateRdUploadBuf(mDevice.Get(), static_cast<uint64_t>(kFrameSlots) * kCbSlotBytes, mCameraCbUpload) ||
        !CreateRdUploadBuf(mDevice.Get(), static_cast<uint64_t>(kFrameSlots) * kEntitySlotBytes, mEntityBoxUpload)) {
        Shutdown();
        return false;
    }

    D3D12_HEAP_PROPERTIES defHp{}; defHp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC vDesc{}; vDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D; vDesc.Width = 256u; vDesc.Height = 256u;
    vDesc.DepthOrArraySize = 256u; vDesc.MipLevels = 1u; vDesc.Format = DXGI_FORMAT_R8_UINT; vDesc.SampleDesc.Count = 1u; vDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    const uint64_t voxelUpTotal = static_cast<uint64_t>(kFrameSlots) * kMaxVoxelCopiesPerFrame * kVoxelSubchunkUploadB;
    if (FAILED(mDevice->CreateCommittedResource(&defHp, D3D12_HEAP_FLAG_NONE, &vDesc, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&mVoxelBlockIdTex))) ||
        !CreateRdUploadBuf(mDevice.Get(), voxelUpTotal, mVoxelUploadBuf)) { Shutdown(); return false; }

    // 32-byte GPU live pack albedo accumulator + 192-byte zero-stall ring readback (0 extra render targets)
    {
        D3D12_RESOURCE_DESC psDesc{};
        psDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        psDesc.Width            = kPackStatsBytes;
        psDesc.Height           = 1u;
        psDesc.DepthOrArraySize = 1u;
        psDesc.MipLevels        = 1u;
        psDesc.SampleDesc.Count = 1u;
        psDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        psDesc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_HEAP_PROPERTIES rbHp{}; rbHp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rbDesc = psDesc;
        rbDesc.Width = static_cast<uint64_t>(kFrameSlots) * kPackStatsBytes;
        rbDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(mDevice->CreateCommittedResource(&defHp, D3D12_HEAP_FLAG_NONE, &psDesc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&mPackStatsGpu))) ||
            !CreateRdUploadBuf(mDevice.Get(), kPackStatsBytes, mPackStatsZeroUpload) ||
            FAILED(mDevice->CreateCommittedResource(&rbHp, D3D12_HEAP_FLAG_NONE, &rbDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&mPackStatsReadback)))) {
            Shutdown();
            return false;
        }
        void* zPtr = nullptr;
        const D3D12_RANGE zEmpty{ 0u, 0u };
        if (SUCCEEDED(mPackStatsZeroUpload->Map(0u, &zEmpty, &zPtr)) && zPtr != nullptr) {
            std::memset(zPtr, 0, kPackStatsBytes);
            mPackStatsZeroUpload->Unmap(0u, nullptr);
        }
        const D3D12_RANGE rbFull{ 0u, static_cast<SIZE_T>(kFrameSlots) * kPackStatsBytes };
        void* rbPtr = nullptr;
        if (FAILED(mPackStatsReadback->Map(0u, &rbFull, &rbPtr))) {
            Shutdown();
            return false;
        }
        mMappedPackReadback = static_cast<const uint32_t*>(rbPtr);
    }

    const D3D12_RANGE emptyRead{ 0u, 0u };
    if (FAILED(mCameraCbUpload->Map(0u, &emptyRead, reinterpret_cast<void**>(&mMappedCameraCb))) ||
        FAILED(mEntityBoxUpload->Map(0u, &emptyRead, reinterpret_cast<void**>(&mMappedEntityBox))) ||
        FAILED(mVoxelUploadBuf->Map(0u, &emptyRead, reinterpret_cast<void**>(&mMappedVoxelUp)))) {
        Shutdown();
        return false;
    }

    mDescriptorSize = mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    mSlotCursor     = 0u;
    mPackSampleTick = 0u;
    mPackReadSlot   = 0u;
    mPackHasPending = false;
    mInitialized    = true;
    g_ActiveVoxelBlockIdTexPtr.store(mVoxelBlockIdTex.Get(), std::memory_order_release);
    return true;
}

ID3D12Resource* RenderDragonUnpackPass::ActiveVoxelBlockIdResource() noexcept {
    return g_ActiveVoxelBlockIdTexPtr.load(std::memory_order_acquire);
}

void RenderDragonUnpackPass::Shutdown() noexcept {
    if (mCameraCbUpload && mMappedCameraCb != nullptr) {
        mCameraCbUpload->Unmap(0u, nullptr);
        mMappedCameraCb = nullptr;
    }
    if (mEntityBoxUpload && mMappedEntityBox != nullptr) {
        mEntityBoxUpload->Unmap(0u, nullptr);
        mMappedEntityBox = nullptr;
    }
    if (mPackStatsReadback && mMappedPackReadback != nullptr) {
        mPackStatsReadback->Unmap(0u, nullptr);
        mMappedPackReadback = nullptr;
    }
    mPackStatsReadback.Reset();
    mPackStatsZeroUpload.Reset();
    mPackStatsGpu.Reset();
    mPackSampleTick = 0u;
    mPackReadSlot   = 0u;
    mPackHasPending = false;
    if (mVoxelUploadBuf && mMappedVoxelUp != nullptr) { mVoxelUploadBuf->Unmap(0u, nullptr); mMappedVoxelUp = nullptr; }     g_ActiveVoxelBlockIdTexPtr.store(nullptr, std::memory_order_release); mVoxelUploadBuf.Reset(); mVoxelBlockIdTex.Reset();     mEntityBoxUpload.Reset();
    mCameraCbUpload.Reset();
    mDescriptorHeap.Reset();
    mTransPipelineState.Reset();
    mPipelineState.Reset();
    mRootSignature.Reset();
    mDevice.Reset();
    mDescriptorSize = 0u;
    mSlotCursor     = 0u;
    mInitialized    = false;
}

void RenderDragonUnpackPass::Dispatch(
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
    ID3D12Resource*                     preActorDepth,
    bool                                useExactSubPx,
    uint32_t                            subOx,
    uint32_t                            subOy
) {
    if (!mInitialized || cmdList == nullptr ||
        rdColorMetalSss == nullptr || rdEmissiveAmbRough == nullptr ||
        rdNormal == nullptr || rdDepth == nullptr ||
        srcWidth == 0u || srcHeight == 0u || dstWidth == 0u || dstHeight == 0u) {
        return;
    }

    const uint32_t slot      = mSlotCursor % kFrameSlots;
    mSlotCursor              = (mSlotCursor + 1u) % kFrameSlots;
    const uint32_t baseIndex = slot * kDescriptorsPerFrame;

    abi::FrameConstants fc{};
    camera.FillFrameConstants(fc, camera::JitterSample{}, 0u, dstWidth, dstHeight, srcWidth, srcHeight, 0u);
    const uint32_t clampedCount = (enableEntityMv && entityBoxes != nullptr && camera.HasPrevFrame())
        ? std::min(entityCount, abi::kMaxEntityMotionBoxes)
        : 0u;

    RdCameraCBData cb{};
    std::memcpy(cb.viewProj,      fc.viewProj,      sizeof(cb.viewProj));
    std::memcpy(cb.invViewProj,   fc.invViewProj,   sizeof(cb.invViewProj));
    std::memcpy(cb.prevViewProj,  fc.prevViewProj,  sizeof(cb.prevViewProj));
    std::memcpy(cb.invView,       camera.InvView(), sizeof(cb.invView));
    std::memcpy(cb.cameraPos,     fc.cameraPos,     sizeof(cb.cameraPos));
    std::memcpy(cb.prevCameraPos, fc.prevCameraPos, sizeof(cb.prevCameraPos));
    cb.entityCount    = clampedCount;
    cb.depthInverted  = fc.depthInverted;
    cb.enableEntityMv = enableEntityMv ? 1u : 0u;
    {
        const auto vs = core::SettingsStore::Instance().Snapshot();
        const uint32_t b0 = static_cast<uint32_t>(std::clamp(vs.packPbrBlend * 255.0f + 0.5f, 0.0f, 255.0f));
        const uint32_t b1 = static_cast<uint32_t>(std::clamp((vs.metalReflectivityBoost - 0.5f) * 255.0f + 0.5f, 0.0f, 255.0f));
        const uint32_t b2 = static_cast<uint32_t>(std::clamp((vs.dielectricGlossBoost - 0.5f) * 255.0f + 0.5f, 0.0f, 255.0f));
        const uint32_t b3 = vs.enableGeneratedNormals ? 1u : 0u;
        const uint32_t b4 = (preActorDepth != nullptr) ? 1u : 0u;
        const bool isNether = (core::SettingsStore::Instance().Telemetry().activeDimensionId == 1);
        cb.pad0 = b0 | (b1 << 8u) | (b2 << 16u) | (b3 << 24u) | (b4 << 25u) |
                  ((subOx & 3u) << 26u) | ((subOy & 3u) << 28u) | (useExactSubPx ? (1u << 30u) : 0u) |
                  (isNether ? (1u << 31u) : 0u);
    }

    const uint64_t cbOffset  = static_cast<uint64_t>(slot) * kCbSlotBytes;
    const uint64_t boxOffset = static_cast<uint64_t>(slot) * kEntitySlotBytes;
    std::memcpy(mMappedCameraCb + cbOffset, &cb, sizeof(cb));
    if (clampedCount > 0u) {
        std::memcpy(mMappedEntityBox + boxOffset, entityBoxes, static_cast<size_t>(clampedCount) * sizeof(abi::EntityMotionBox));
    }

    const D3D12_CPU_DESCRIPTOR_HANDLE cpuStart = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_GPU_DESCRIPTOR_HANDLE gpuStart = mDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
    auto cpuAt = [&](uint32_t idx) noexcept {
        D3D12_CPU_DESCRIPTOR_HANDLE h = cpuStart;
        h.ptr += static_cast<SIZE_T>(baseIndex + idx) * mDescriptorSize;
        return h;
    };
    auto gpuAt = [&](uint32_t idx) noexcept {
        D3D12_GPU_DESCRIPTOR_HANDLE h = gpuStart;
        h.ptr += static_cast<UINT64>(baseIndex + idx) * mDescriptorSize;
        return h;
    };

    const DXGI_FORMAT depthSrvFmt = ResolveRdDepthSrvFormat(rdDepth->GetDesc().Format);

    CreateRdTex2DSRV(mDevice.Get(), rdColorMetalSss,    DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(0u));
    CreateRdTex2DSRV(mDevice.Get(), rdEmissiveAmbRough, DXGI_FORMAT_R16G16B16A16_UINT,  cpuAt(1u));
    CreateRdTex2DSRV(mDevice.Get(), rdNormal,           DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(2u));
    CreateRdTex2DSRV(mDevice.Get(), rdDepth,            depthSrvFmt,                    cpuAt(3u));
    CreateRdStructBufSRV(
        mDevice.Get(), mEntityBoxUpload.Get(),
        slot * abi::kMaxEntityMotionBoxes, abi::kMaxEntityMotionBoxes,
        sizeof(abi::EntityMotionBox), cpuAt(4u)
    );

    if (mVoxelBlockIdTex && mVoxelUploadBuf && mMappedVoxelUp != nullptr) {
        const bool doClearGpu = g_VoxelGpuClearPending.exchange(false, std::memory_order_acq_rel);
        const uint32_t maxBatch = doClearGpu ? (kMaxVoxelCopiesPerFrame - 16u) : kMaxVoxelCopiesPerFrame;
        PendingVoxelBlockIds batch[kMaxVoxelCopiesPerFrame];
        uint32_t batchCount = 0u;
        {
            std::lock_guard<std::mutex> lk(g_VoxelIdMutex);
            while (batchCount < maxBatch && !g_VoxelIdQueue.empty()) {
                batch[batchCount++] = g_VoxelIdQueue.front();
                g_VoxelIdQueue.pop_front();
            }
        }
        if (doClearGpu || batchCount > 0u) {
            D3D12_RESOURCE_BARRIER bToCopy{};
            bToCopy.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bToCopy.Transition.pResource   = mVoxelBlockIdTex.Get();
            bToCopy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            bToCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            bToCopy.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
            cmdList->ResourceBarrier(1u, &bToCopy);

            const uint64_t slotBaseOff = static_cast<uint64_t>(slot) * kMaxVoxelCopiesPerFrame * kVoxelSubchunkUploadB;
            uint64_t       batchBase   = slotBaseOff;
            if (doClearGpu) {
                // Wipe full 256x256x256 GPU voxel ID volume cleanly on world switch (16 slices of 256x256x16 = 1 MiB).
                constexpr uint64_t kClearSliceBytes = 256ull * 256ull * 16ull;
                std::memset(mMappedVoxelUp + slotBaseOff, 0, kClearSliceBytes);
                batchBase += kClearSliceBytes;
                for (uint32_t dz = 0u; dz < 256u; dz += 16u) {
                    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                    dstLoc.pResource        = mVoxelBlockIdTex.Get();
                    dstLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    dstLoc.SubresourceIndex = 0u;
                    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                    srcLoc.pResource                          = mVoxelUploadBuf.Get();
                    srcLoc.Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    srcLoc.PlacedFootprint.Offset             = slotBaseOff;
                    srcLoc.PlacedFootprint.Footprint.Format   = DXGI_FORMAT_R8_UINT;
                    srcLoc.PlacedFootprint.Footprint.Width    = 256u;
                    srcLoc.PlacedFootprint.Footprint.Height   = 256u;
                    srcLoc.PlacedFootprint.Footprint.Depth    = 16u;
                    srcLoc.PlacedFootprint.Footprint.RowPitch = 256u;
                    cmdList->CopyTextureRegion(&dstLoc, 0u, 0u, dz, &srcLoc, nullptr);
                }
            }
            for (uint32_t bi = 0u; bi < batchCount; ++bi) {
                const uint64_t copyOff = batchBase + static_cast<uint64_t>(bi) * kVoxelSubchunkUploadB;
                uint8_t*       dstPtr  = mMappedVoxelUp + copyOff;
                for (uint32_t z = 0u; z < 16u; ++z) {
                    for (uint32_t y = 0u; y < 16u; ++y) {
                        std::memcpy(dstPtr + (z * 4096u) + (y * 256u), batch[bi].data + (z * 256u) + (y * 16u), 16u);
                    }
                }
                D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                dstLoc.pResource        = mVoxelBlockIdTex.Get();
                dstLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                dstLoc.SubresourceIndex = 0u;
                D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                srcLoc.pResource                          = mVoxelUploadBuf.Get();
                srcLoc.Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                srcLoc.PlacedFootprint.Offset             = copyOff;
                srcLoc.PlacedFootprint.Footprint.Format   = DXGI_FORMAT_R8_UINT;
                srcLoc.PlacedFootprint.Footprint.Width    = 16u;
                srcLoc.PlacedFootprint.Footprint.Height   = 16u;
                srcLoc.PlacedFootprint.Footprint.Depth    = 16u;
                srcLoc.PlacedFootprint.Footprint.RowPitch = 256u;
                const uint32_t tx = (static_cast<uint32_t>(batch[bi].cx) & 15u) * 16u;
                const uint32_t ty = (static_cast<uint32_t>(batch[bi].cy) & 15u) * 16u;
                const uint32_t tz = (static_cast<uint32_t>(batch[bi].cz) & 15u) * 16u;
                cmdList->CopyTextureRegion(&dstLoc, tx, ty, tz, &srcLoc, nullptr);
            }
            std::swap(bToCopy.Transition.StateBefore, bToCopy.Transition.StateAfter);
            cmdList->ResourceBarrier(1u, &bToCopy);
        }
    }     CreateRdTex3DSRV(mDevice.Get(), mVoxelBlockIdTex.Get(),      DXGI_FORMAT_R8_UINT,            cpuAt(5u));
    CreateRdTex2DSRV(mDevice.Get(), (preActorDepth != nullptr) ? preActorDepth : rdDepth, depthSrvFmt, cpuAt(6u));
    CreateRdTex2DUAV(mDevice.Get(), stateTracker.ScaledColor1(), DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(7u));
    CreateRdTex2DUAV(mDevice.Get(), stateTracker.ScaledColor2(), DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(8u));
    CreateRdTex2DUAV(mDevice.Get(), stateTracker.ScaledColor3(), DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(9u));
    CreateRdTex2DUAV(mDevice.Get(), stateTracker.ScaledColor4(), DXGI_FORMAT_R16G16_FLOAT,       cpuAt(10u));
    CreateRdTex2DUAV(mDevice.Get(), stateTracker.ScaledDepth(),  DXGI_FORMAT_R32_FLOAT,          cpuAt(11u));
    CreateRdRawBufUAV(mDevice.Get(), mPackStatsGpu.Get(),        8u,                             cpuAt(12u));

    const bool doPackSample = (mPackStatsGpu && mPackStatsZeroUpload && mPackStatsReadback && mMappedPackReadback != nullptr) &&
                              ((mPackSampleTick++ % 30u) == 0u);
    if (doPackSample) {
        // Harvest previous sample (>= 30 frames old -> guaranteed GPU-finished, 0.00ms stall!)
        if (mPackHasPending) {
            const uint32_t* d = mMappedPackReadback + static_cast<size_t>(mPackReadSlot) * 8u;
            auto updateEma = [](std::atomic<uint32_t>& dst, uint32_t sumR, uint32_t sumG, uint32_t sumB, uint32_t cnt) noexcept {
                if (cnt < 24u) return;
                const uint32_t nr = std::min(sumR / cnt, 255u);
                const uint32_t ng = std::min(sumG / cnt, 255u);
                const uint32_t nb = std::min(sumB / cnt, 255u);
                const uint32_t prev = dst.load(std::memory_order_relaxed);
                if (prev == 0u) {
                    dst.store((nr << 16u) | (ng << 8u) | nb, std::memory_order_release);
                } else {
                    const uint32_t pr = (prev >> 16u) & 255u;
                    const uint32_t pg = (prev >> 8u)  & 255u;
                    const uint32_t pb =  prev         & 255u;
                    const uint32_t mr = (pr * 3u + nr + 2u) >> 2u;
                    const uint32_t mg = (pg * 3u + ng + 2u) >> 2u;
                    const uint32_t mb = (pb * 3u + nb + 2u) >> 2u;
                    dst.store((mr << 16u) | (mg << 8u) | mb, std::memory_order_release);
                }
            };
            updateEma(g_LivePackGrassRgb24,   d[0], d[1], d[2], d[3]);
            updateEma(g_LivePackFoliageRgb24, d[4], d[5], d[6], d[7]);
        }
        // Zero 32-byte accumulator before this frame's unpack dispatch
        D3D12_RESOURCE_BARRIER zPre{};
        zPre.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        zPre.Transition.pResource   = mPackStatsGpu.Get();
        zPre.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        zPre.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        zPre.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
        cmdList->ResourceBarrier(1u, &zPre);
        cmdList->CopyBufferRegion(mPackStatsGpu.Get(), 0ull, mPackStatsZeroUpload.Get(), 0ull, kPackStatsBytes);
        std::swap(zPre.Transition.StateBefore, zPre.Transition.StateAfter);
        cmdList->ResourceBarrier(1u, &zPre);
    }

    ID3D12DescriptorHeap* heaps[] = { mDescriptorHeap.Get() }; cmdList->SetDescriptorHeaps(1u, heaps);
    cmdList->SetComputeRootSignature(mRootSignature.Get()); cmdList->SetPipelineState(mPipelineState.Get());
    const uint32_t dims[4] = { srcWidth, srcHeight, dstWidth, dstHeight };
    cmdList->SetComputeRoot32BitConstants(0u, 4u, dims, 0u); cmdList->SetComputeRootConstantBufferView(1u, mCameraCbUpload->GetGPUVirtualAddress() + cbOffset);
    cmdList->SetComputeRootDescriptorTable(2u, gpuAt(0u)); cmdList->SetComputeRootDescriptorTable(3u, gpuAt(7u));

    cmdList->Dispatch((dstWidth + 7u) / 8u, (dstHeight + 7u) / 8u, 1u);

    if (doPackSample) {
        D3D12_RESOURCE_BARRIER rbPre{};
        rbPre.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        rbPre.Transition.pResource   = mPackStatsGpu.Get();
        rbPre.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        rbPre.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        rbPre.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
        cmdList->ResourceBarrier(1u, &rbPre);
        cmdList->CopyBufferRegion(
            mPackStatsReadback.Get(),
            static_cast<uint64_t>(slot) * kPackStatsBytes,
            mPackStatsGpu.Get(), 0ull, kPackStatsBytes
        );
        std::swap(rbPre.Transition.StateBefore, rbPre.Transition.StateAfter);
        cmdList->ResourceBarrier(1u, &rbPre);
        mPackReadSlot   = slot;
        mPackHasPending = true;
    }
}

void RenderDragonUnpackPass::DispatchTranslucent(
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
) {
    if (!mInitialized || cmdList == nullptr ||
        rdColorMetalSss == nullptr || rdEmissiveAmbRough == nullptr ||
        rdNormal == nullptr || rdTransDepth == nullptr || opaqueDepthCopy == nullptr ||
        outC6 == nullptr || outC7 == nullptr || width == 0u || height == 0u) {
        return;
    }

    const uint32_t slot      = mSlotCursor % kFrameSlots;
    mSlotCursor              = (mSlotCursor + 1u) % kFrameSlots;
    const uint32_t baseIndex = slot * kDescriptorsPerFrame;

    abi::FrameConstants fc{};
    camera.FillFrameConstants(fc, camera::JitterSample{}, 0u, width, height, width, height, 0u);

    RdCameraCBData cb{};
    std::memcpy(cb.viewProj,      fc.viewProj,      sizeof(cb.viewProj));
    std::memcpy(cb.invViewProj,   fc.invViewProj,   sizeof(cb.invViewProj));
    std::memcpy(cb.prevViewProj,  fc.prevViewProj,  sizeof(cb.prevViewProj));
    std::memcpy(cb.invView,       camera.InvView(), sizeof(cb.invView));
    std::memcpy(cb.cameraPos,     fc.cameraPos,     sizeof(cb.cameraPos));
    std::memcpy(cb.prevCameraPos, fc.prevCameraPos, sizeof(cb.prevCameraPos));
    cb.depthInverted = fc.depthInverted;

    const uint64_t cbOffset = static_cast<uint64_t>(slot) * kCbSlotBytes;
    std::memcpy(mMappedCameraCb + cbOffset, &cb, sizeof(cb));

    const D3D12_CPU_DESCRIPTOR_HANDLE cpuStart = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_GPU_DESCRIPTOR_HANDLE gpuStart = mDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
    auto cpuAt = [&](uint32_t idx) noexcept {
        D3D12_CPU_DESCRIPTOR_HANDLE h = cpuStart;
        h.ptr += static_cast<SIZE_T>(baseIndex + idx) * mDescriptorSize;
        return h;
    };
    auto gpuAt = [&](uint32_t idx) noexcept {
        D3D12_GPU_DESCRIPTOR_HANDLE h = gpuStart;
        h.ptr += static_cast<UINT64>(baseIndex + idx) * mDescriptorSize;
        return h;
    };

    const DXGI_FORMAT transSrvFmt = ResolveRdDepthSrvFormat(rdTransDepth->GetDesc().Format);
    const DXGI_FORMAT opqSrvFmt   = ResolveRdDepthSrvFormat(opaqueDepthCopy->GetDesc().Format);
    CreateRdTex2DSRV(mDevice.Get(), rdColorMetalSss,       DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(0u));
    CreateRdTex2DSRV(mDevice.Get(), rdEmissiveAmbRough,    DXGI_FORMAT_R16G16B16A16_UINT,  cpuAt(1u));
    CreateRdTex2DSRV(mDevice.Get(), rdNormal,              DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(2u));
    CreateRdTex2DSRV(mDevice.Get(), rdTransDepth,          transSrvFmt,                    cpuAt(3u));
    CreateRdTex2DSRV(mDevice.Get(), opaqueDepthCopy,       opqSrvFmt,                      cpuAt(4u));
    CreateRdTex3DSRV(mDevice.Get(), mVoxelBlockIdTex.Get(), DXGI_FORMAT_R8_UINT,           cpuAt(5u));
    CreateRdTex2DSRV(mDevice.Get(), opaqueDepthCopy,       opqSrvFmt,                      cpuAt(6u));
    CreateRdTex2DUAV(mDevice.Get(), outC6,                 outC6->GetDesc().Format,        cpuAt(7u));
    CreateRdTex2DUAV(mDevice.Get(), outC7,                 outC7->GetDesc().Format,        cpuAt(8u));
    if (mPackStatsGpu) {
        CreateRdRawBufUAV(mDevice.Get(), mPackStatsGpu.Get(), 8u, cpuAt(12u));
    }
    ID3D12DescriptorHeap* heaps[] = { mDescriptorHeap.Get() }; cmdList->SetDescriptorHeaps(1u, heaps);
    cmdList->SetComputeRootSignature(mRootSignature.Get()); cmdList->SetPipelineState(mTransPipelineState.Get());
    const uint32_t dims[4] = { width, height, width, height };
    cmdList->SetComputeRoot32BitConstants(0u, 4u, dims, 0u); cmdList->SetComputeRootConstantBufferView(1u, mCameraCbUpload->GetGPUVirtualAddress() + cbOffset);
    cmdList->SetComputeRootDescriptorTable(2u, gpuAt(0u)); cmdList->SetComputeRootDescriptorTable(3u, gpuAt(7u));
    cmdList->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
}

} // namespace vibrantpt::dxr
