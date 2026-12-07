#include "dxr/FinalPostPass.h"
#include "dxr/FinalPostDXIL.h"

#include <algorithm>
#include <cstring>

namespace vanillart::dxr {

namespace {

struct alignas(16) FinalPostCBData {
    float    viewProj[16];
    float    invViewProj[16];
    float    camPos[4];
    float    camRight[4];
    float    camUp[4];
    uint32_t outSize[2];
    uint32_t gbufSize[2];
    uint32_t depthInverted;
    uint32_t flags;
    uint32_t bloomQuality;
    uint32_t debugView;
    uint32_t eyeMedium;
    uint32_t dlssMode;
    float    genNormalMult;
    float    bloomStrength;
    float    exposure;
    float    saturation;
    float    underwaterFogDens;
    float    underwaterDistort;
};
static_assert(sizeof(FinalPostCBData) <= 256u, "FinalPostCBData must fit within 256-byte CB slice");

DXGI_FORMAT ResolveDepthSrvFmt(DXGI_FORMAT fmt) noexcept {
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

void CreateTexSRV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format                        = fmt;
    d.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping       = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels           = 1u;
    d.Texture2D.MostDetailedMip     = 0u;
    dev->CreateShaderResourceView(res, &d, dst);
}

void CreateTexUAV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format             = fmt;
    d.ViewDimension      = D3D12_UAV_DIMENSION_TEXTURE2D;
    d.Texture2D.MipSlice = 0u;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

} // namespace

bool FinalPostPass::Initialize(ID3D12Device* device) {
    if (mInitialized && mDevice.Get() == device) {
        return true;
    }
    Shutdown();
    if (device == nullptr) {
        return false;
    }
    mDevice = device;

    D3D12_DESCRIPTOR_RANGE srvRange{};
    srvRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors                    = 9u; // t0..t8
    srvRange.BaseShaderRegister                = 0u;
    srvRange.RegisterSpace                     = 0u;
    srvRange.OffsetInDescriptorsFromTableStart = 0u;

    D3D12_DESCRIPTOR_RANGE uavRange{};
    uavRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors                    = 1u; // u0
    uavRange.BaseShaderRegister                = 0u;
    uavRange.RegisterSpace                     = 0u;
    uavRange.OffsetInDescriptorsFromTableStart = 0u;

    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0u; // b0
    params[0].Descriptor.RegisterSpace  = 0u;
    params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1u;
    params[1].DescriptorTable.pDescriptorRanges   = &srvRange;
    params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 1u;
    params[2].DescriptorTable.pDescriptorRanges   = &uavRange;
    params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    samplers[0].Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[0].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].ShaderRegister   = 0u; // s0
    samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    samplers[1].Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samplers[1].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].ShaderRegister   = 1u; // s1
    samplers[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters     = 3u;
    rsDesc.pParameters       = params;
    rsDesc.NumStaticSamplers = 2u;
    rsDesc.pStaticSamplers   = samplers;
    rsDesc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    Microsoft::WRL::ComPtr<ID3DBlob> serialized, errors;
    if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)) ||
        FAILED(mDevice->CreateRootSignature(0u, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&mRootSignature)))) {
        Shutdown();
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature     = mRootSignature.Get();
    psoDesc.CS.pShaderBytecode = kFinalPostDXIL;
    psoDesc.CS.BytecodeLength  = sizeof(kFinalPostDXIL);
    if (FAILED(mDevice->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&mPipelineState)))) {
        Shutdown();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = kFrameSlots * kDescriptorsPerSlot;
    heapDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(mDevice->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mDescriptorHeap)))) {
        Shutdown();
        return false;
    }

    D3D12_HEAP_PROPERTIES upHeap{};
    upHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC cbDesc{};
    cbDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    cbDesc.Width            = static_cast<uint64_t>(kFrameSlots) * kCbSlotBytes;
    cbDesc.Height           = 1u;
    cbDesc.DepthOrArraySize = 1u;
    cbDesc.MipLevels        = 1u;
    cbDesc.SampleDesc.Count = 1u;
    cbDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(mDevice->CreateCommittedResource(
            &upHeap, D3D12_HEAP_FLAG_NONE, &cbDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mCbUpload)))) {
        Shutdown();
        return false;
    }
    const D3D12_RANGE emptyRead{ 0u, 0u };
    if (FAILED(mCbUpload->Map(0u, &emptyRead, reinterpret_cast<void**>(&mMappedCb)))) {
        Shutdown();
        return false;
    }

    // 1x1 zero dummy RGBA8 texture for optional null colortex6/colortex7 bindings
    D3D12_HEAP_PROPERTIES defHeap{};
    defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC dummyDesc{};
    dummyDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    dummyDesc.Width            = 1u;
    dummyDesc.Height           = 1u;
    dummyDesc.DepthOrArraySize = 1u;
    dummyDesc.MipLevels        = 1u;
    dummyDesc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    dummyDesc.SampleDesc.Count = 1u;
    if (FAILED(mDevice->CreateCommittedResource(
            &defHeap, D3D12_HEAP_FLAG_NONE, &dummyDesc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&mDummyTex)))) {
        Shutdown();
        return false;
    }

    mDescriptorSize = mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    mSlotCursor     = 0u;
    mInitialized    = true;
    return true;
}

void FinalPostPass::Shutdown() noexcept {
    if (mCbUpload && mMappedCb != nullptr) {
        mCbUpload->Unmap(0u, nullptr);
        mMappedCb = nullptr;
    }
    mSrcColor5Copy.Reset();
    mDummyTex.Reset();
    mCbUpload.Reset();
    mDescriptorHeap.Reset();
    mPipelineState.Reset();
    mRootSignature.Reset();
    mDevice.Reset();
    mScratchW       = 0u;
    mScratchH       = 0u;
    mDescriptorSize = 0u;
    mSlotCursor     = 0u;
    mInitialized    = false;
}

void FinalPostPass::DeferReleaseSizedResources() noexcept {
    mSrcColor5Copy.Reset();
    mScratchW = 0u;
    mScratchH = 0u;
}

bool FinalPostPass::EnsureScratchTexture(uint32_t width, uint32_t height) {
    if (mSrcColor5Copy && mScratchW == width && mScratchH == height) {
        return true;
    }
    mSrcColor5Copy.Reset();
    mScratchW = 0u;
    mScratchH = 0u;

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width            = width;
    desc.Height           = height;
    desc.DepthOrArraySize = 1u;
    desc.MipLevels        = 1u;
    desc.Format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1u;
    if (FAILED(mDevice->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&mSrcColor5Copy)))) {
        return false;
    }
    mScratchW = width;
    mScratchH = height;
    return true;
}

void FinalPostPass::Dispatch(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::ArkeFrameResources&      nativeRes,
    ID3D12Resource*                     rawHdrColor0,
    const camera::CameraHistoryTracker& camera,
    const core::VanillaRTSettings&      settings,
    int                                 eyeMedium,
    float                               frameTimeSec
) {
    if (!mInitialized || cmdList == nullptr || !nativeRes.IsComplete()) {
        return;
    }
    const uint32_t outW = nativeRes.outputWidth;
    const uint32_t outH = nativeRes.outputHeight;
    if (outW == 0u || outH == 0u || !EnsureScratchTexture(outW, outH)) {
        return;
    }

    // 1. Copy finished HDR colortex5 (currently UNORDERED_ACCESS) -> scratch SRV
    D3D12_RESOURCE_BARRIER preCopy[2]{};
    preCopy[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    preCopy[0].Transition.pResource   = nativeRes.colortex5;
    preCopy[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    preCopy[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    preCopy[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
    preCopy[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    preCopy[1].Transition.pResource   = mSrcColor5Copy.Get();
    preCopy[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    preCopy[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    preCopy[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
    cmdList->ResourceBarrier(2u, preCopy);

    cmdList->CopyResource(mSrcColor5Copy.Get(), nativeRes.colortex5);

    D3D12_RESOURCE_BARRIER postCopy[2]{};
    postCopy[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    postCopy[0].Transition.pResource   = nativeRes.colortex5;
    postCopy[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    postCopy[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    postCopy[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    postCopy[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    postCopy[1].Transition.pResource   = mSrcColor5Copy.Get();
    postCopy[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    postCopy[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    postCopy[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmdList->ResourceBarrier(2u, postCopy);

    // 2. Populate CB
    const uint32_t slot      = mSlotCursor % kFrameSlots;
    mSlotCursor              = (mSlotCursor + 1u) % kFrameSlots;
    const uint32_t baseIndex = slot * kDescriptorsPerSlot;

    abi::FrameConstants fc{};
    camera.FillFrameConstants(fc, camera::JitterSample{}, 0u, outW, outH, outW, outH, 0u);

    FinalPostCBData cb{};
    std::memcpy(cb.viewProj,    fc.viewProj,    sizeof(cb.viewProj));
    std::memcpy(cb.invViewProj, fc.invViewProj, sizeof(cb.invViewProj));
    cb.camPos[0]    = fc.cameraPos[0];
    cb.camPos[1]    = fc.cameraPos[1];
    cb.camPos[2]    = fc.cameraPos[2];
    cb.camPos[3]    = camera.NearPlane();
    cb.camRight[0]  = camera.CameraRight()[0];
    cb.camRight[1]  = camera.CameraRight()[1];
    cb.camRight[2]  = camera.CameraRight()[2];
    cb.camRight[3]  = camera.FarPlane();
    cb.camUp[0]     = camera.CameraUp()[0];
    cb.camUp[1]     = camera.CameraUp()[1];
    cb.camUp[2]     = camera.CameraUp()[2];
    cb.camUp[3]     = frameTimeSec;
    cb.outSize[0]   = outW;
    cb.outSize[1]   = outH;
    cb.gbufSize[0]  = nativeRes.renderWidth;
    cb.gbufSize[1]  = nativeRes.renderHeight;
    cb.depthInverted = fc.depthInverted;
    cb.flags =
        (settings.enablePostDlssSnap     ? (1u << 0) : 0u) |
        (settings.enableGeneratedNormals ? (1u << 1) : 0u) |
        (settings.enableBloom            ? (1u << 2) : 0u) |
        (settings.enableUnderwaterFx     ? (1u << 3) : 0u) |
        (settings.showVersionBadge       ? (1u << 4) : 0u);
    cb.bloomQuality      = static_cast<uint32_t>(std::clamp(settings.bloomQuality, 0, 2));
    cb.debugView         = static_cast<uint32_t>(std::clamp(settings.debugView, 0, 5));
    cb.eyeMedium         = static_cast<uint32_t>(std::clamp(eyeMedium, 0, 2));
    cb.dlssMode          = static_cast<uint32_t>(std::clamp(settings.dlssMode, 0, 4));
    cb.genNormalMult     = settings.generatedNormalMult;
    cb.bloomStrength     = settings.bloomStrength;
    cb.exposure          = settings.exposurePct;
    cb.saturation        = settings.saturationPct;
    cb.underwaterFogDens = settings.underwaterFogDensity;
    cb.underwaterDistort = settings.underwaterDistortion;

    const uint64_t cbOffset = static_cast<uint64_t>(slot) * kCbSlotBytes;
    std::memcpy(mMappedCb + cbOffset, &cb, sizeof(cb));

    // 3. Bind descriptors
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

    ID3D12Resource* c0Res = rawHdrColor0 ? rawHdrColor0 : mSrcColor5Copy.Get();
    ID3D12Resource* c6Res = nativeRes.colortex6 ? nativeRes.colortex6 : mDummyTex.Get();
    ID3D12Resource* c7Res = nativeRes.colortex7 ? nativeRes.colortex7 : mDummyTex.Get();

    CreateTexSRV(mDevice.Get(), mSrcColor5Copy.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(0u));
    CreateTexSRV(mDevice.Get(), c0Res,                DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(1u));
    CreateTexSRV(mDevice.Get(), nativeRes.colortex1,  DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(2u));
    CreateTexSRV(mDevice.Get(), nativeRes.colortex2,  DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(3u));
    CreateTexSRV(mDevice.Get(), nativeRes.colortex3,  DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(4u));
    CreateTexSRV(mDevice.Get(), nativeRes.colortex4,  DXGI_FORMAT_R16G16_FLOAT,       cpuAt(5u));
    CreateTexSRV(mDevice.Get(), c6Res,                DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(6u));
    CreateTexSRV(mDevice.Get(), c7Res,                DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(7u));
    CreateTexSRV(mDevice.Get(), nativeRes.depthtex0,  ResolveDepthSrvFmt(nativeRes.depthtex0->GetDesc().Format), cpuAt(8u));
    CreateTexUAV(mDevice.Get(), nativeRes.colortex5,  DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(9u));

    ID3D12DescriptorHeap* heaps[] = { mDescriptorHeap.Get() };
    cmdList->SetDescriptorHeaps(1u, heaps);
    cmdList->SetComputeRootSignature(mRootSignature.Get());
    cmdList->SetPipelineState(mPipelineState.Get());
    cmdList->SetComputeRootConstantBufferView(0u, mCbUpload->GetGPUVirtualAddress() + cbOffset);
    cmdList->SetComputeRootDescriptorTable(1u, gpuAt(0u));
    cmdList->SetComputeRootDescriptorTable(2u, gpuAt(9u));

    cmdList->Dispatch((outW + 7u) / 8u, (outH + 7u) / 8u, 1u);
}

} // namespace vanillart::dxr
