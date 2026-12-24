#include "dxr/GBufferDownsamplePass.h"
#include "dxr/GBufferDownsampleDXIL.h"

#include <algorithm>
#include <cstring>

namespace vibrantpt::dxr {

namespace {

DXGI_FORMAT ResolveDepthSrvFormat(DXGI_FORMAT fmt) noexcept {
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
        return DXGI_FORMAT_R32_FLOAT;
    }
}

void CreateTex2DSRV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format                        = fmt;
    d.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping       = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels           = 1u;
    d.Texture2D.MostDetailedMip     = 0u;
    dev->CreateShaderResourceView(res, &d, dst);
}

void CreateStructBufSliceSRV(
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

void CreateTex2DUAV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format        = fmt;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

bool CreateUploadBuf(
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

} // namespace

bool GBufferDownsamplePass::Initialize(ID3D12Device* device) {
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
    srvRange.NumDescriptors                    = 6u; // t0..t5
    srvRange.BaseShaderRegister                = 0u;
    srvRange.RegisterSpace                     = 0u;
    srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_DESCRIPTOR_RANGE uavRange{};
    uavRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors                    = 5u; // u0..u4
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
    psoDesc.CS.pShaderBytecode = kGBufferDownsampleDXIL;
    psoDesc.CS.BytecodeLength  = sizeof(kGBufferDownsampleDXIL);
    if (FAILED(mDevice->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&mPipelineState)))) {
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

    if (!CreateUploadBuf(mDevice.Get(), static_cast<uint64_t>(kFrameSlots) * kCbSlotBytes, mEntityCbUpload) ||
        !CreateUploadBuf(mDevice.Get(), static_cast<uint64_t>(kFrameSlots) * kEntitySlotBytes, mEntityBoxUpload)) {
        Shutdown();
        return false;
    }

    const D3D12_RANGE emptyRead{ 0u, 0u };
    if (FAILED(mEntityCbUpload->Map(0u, &emptyRead, reinterpret_cast<void**>(&mMappedEntityCb))) ||
        FAILED(mEntityBoxUpload->Map(0u, &emptyRead, reinterpret_cast<void**>(&mMappedEntityBox)))) {
        Shutdown();
        return false;
    }

    mDescriptorSize = mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    mSlotCursor     = 0u;
    mInitialized    = true;
    return true;
}

void GBufferDownsamplePass::Shutdown() noexcept {
    if (mEntityCbUpload && mMappedEntityCb != nullptr) {
        mEntityCbUpload->Unmap(0u, nullptr);
        mMappedEntityCb = nullptr;
    }
    if (mEntityBoxUpload && mMappedEntityBox != nullptr) {
        mEntityBoxUpload->Unmap(0u, nullptr);
        mMappedEntityBox = nullptr;
    }
    mEntityBoxUpload.Reset();
    mEntityCbUpload.Reset();
    mDescriptorHeap.Reset();
    mPipelineState.Reset();
    mRootSignature.Reset();
    mDevice.Reset();
    mDescriptorSize = 0u;
    mSlotCursor     = 0u;
    mInitialized    = false;
}

void GBufferDownsamplePass::Dispatch(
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
) {
    if (!mInitialized || cmdList == nullptr || dstWidth == 0u || dstHeight == 0u) {
        return;
    }

    const uint32_t slot      = mSlotCursor % kFrameSlots;
    mSlotCursor              = (mSlotCursor + 1u) % kFrameSlots;
    const uint32_t baseIndex = slot * kDescriptorsPerFrame;

    // Upload camera & moving entity boxes into current ring slice
    abi::FrameConstants fc{};
    camera.FillFrameConstants(fc, camera::JitterSample{}, 0u, dstWidth, dstHeight, srcWidth, srcHeight, 0u);
    const uint32_t clampedCount = (enableEntityMv && entityBoxes != nullptr && camera.HasPrevFrame())
        ? std::min(entityCount, abi::kMaxEntityMotionBoxes)
        : 0u;

    EntityMotionCBData cb{};
    std::memcpy(cb.viewProj,      fc.viewProj,      sizeof(cb.viewProj));
    std::memcpy(cb.invViewProj,   fc.invViewProj,   sizeof(cb.invViewProj));
    std::memcpy(cb.prevViewProj,  fc.prevViewProj,  sizeof(cb.prevViewProj));
    std::memcpy(cb.cameraPos,     fc.cameraPos,     sizeof(cb.cameraPos));
    std::memcpy(cb.prevCameraPos, fc.prevCameraPos, sizeof(cb.prevCameraPos));
    cb.entityCount    = clampedCount;
    cb.depthInverted  = fc.depthInverted;
    cb.enableEntityMv = enableEntityMv ? 1u : 0u;
    cb.pad0           = 0u;

    const uint64_t cbOffset  = static_cast<uint64_t>(slot) * kCbSlotBytes;
    const uint64_t boxOffset = static_cast<uint64_t>(slot) * kEntitySlotBytes;
    std::memcpy(mMappedEntityCb + cbOffset, &cb, sizeof(cb));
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

    const DXGI_FORMAT depthSrvFmt = ResolveDepthSrvFormat(nativeRes.depthtex0->GetDesc().Format);

    CreateTex2DSRV(mDevice.Get(), nativeRes.colortex1, DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(0u));
    CreateTex2DSRV(mDevice.Get(), nativeRes.colortex2, DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(1u));
    CreateTex2DSRV(mDevice.Get(), nativeRes.colortex3, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(2u));
    CreateTex2DSRV(mDevice.Get(), nativeRes.colortex4, DXGI_FORMAT_R16G16_FLOAT,       cpuAt(3u));
    CreateTex2DSRV(mDevice.Get(), nativeRes.depthtex0, depthSrvFmt,                    cpuAt(4u));
    CreateStructBufSliceSRV(
        mDevice.Get(), mEntityBoxUpload.Get(),
        slot * abi::kMaxEntityMotionBoxes, abi::kMaxEntityMotionBoxes,
        sizeof(abi::EntityMotionBox), cpuAt(5u)
    );

    CreateTex2DUAV(mDevice.Get(), stateTracker.ScaledColor1(), DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(6u));
    CreateTex2DUAV(mDevice.Get(), stateTracker.ScaledColor2(), DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(7u));
    CreateTex2DUAV(mDevice.Get(), stateTracker.ScaledColor3(), DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(8u));
    CreateTex2DUAV(mDevice.Get(), stateTracker.ScaledColor4(), DXGI_FORMAT_R16G16_FLOAT,       cpuAt(9u));
    CreateTex2DUAV(mDevice.Get(), stateTracker.ScaledDepth(),  DXGI_FORMAT_R32_FLOAT,          cpuAt(10u));

    ID3D12DescriptorHeap* heaps[] = { mDescriptorHeap.Get() };
    cmdList->SetDescriptorHeaps(1u, heaps);
    cmdList->SetComputeRootSignature(mRootSignature.Get());
    cmdList->SetPipelineState(mPipelineState.Get());

    const uint32_t dims[4] = { srcWidth, srcHeight, dstWidth, dstHeight };
    cmdList->SetComputeRoot32BitConstants(0u, 4u, dims, 0u);
    cmdList->SetComputeRootConstantBufferView(1u, mEntityCbUpload->GetGPUVirtualAddress() + cbOffset);
    cmdList->SetComputeRootDescriptorTable(2u, gpuAt(0u));
    cmdList->SetComputeRootDescriptorTable(3u, gpuAt(6u));

    cmdList->Dispatch((dstWidth + 7u) / 8u, (dstHeight + 7u) / 8u, 1u);
}

} // namespace vibrantpt::dxr
