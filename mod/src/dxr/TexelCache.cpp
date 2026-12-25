#include "dxr/TexelCache.h"
#include "dxr/CutoutAlphaAtlas.h"
#include "interop/InteropHost.h"

#include "dxr/CompositeDXIL.h"
#include "dxr/IndirectSpecDXIL.h"
#include "dxr/PreDlssSkyPadDXIL.h"
#include "dxr/VolumetricsDXIL.h"
#include "dxr/TranslucentCompositeDXIL.h"
#include "dxr/GlassCompositeDXIL.h"
#include "dxr/TexelResolveDXIL.h"
#include "dxr/TexelTraceDXIL.h"
#include "dxr/TexelClearMetaDXIL.h"
#include "dxr/TexelBuildArgsDXIL.h"
#include "dxr/TexelVisibilityDXIL.h"

#include <algorithm>
#include <cstring>

namespace vibrantpt::dxr {

namespace {

DXGI_FORMAT ResolveDepthSrvFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_D16_UNORM:
        return DXGI_FORMAT_R16_UNORM;
    default:
        return fmt;
    }
}

void CreateTex2DSRV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE h) noexcept {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format                  = fmt;
    d.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels     = 1;
    dev->CreateShaderResourceView(res, &d, h);
}

void CreateTex2DUAV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE h) noexcept {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format        = fmt;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(res, nullptr, &d, h);
}

void CreateRawBufSRV(ID3D12Device* dev, ID3D12Resource* res, D3D12_CPU_DESCRIPTOR_HANDLE h) noexcept {
    const uint64_t bytes = res ? res->GetDesc().Width : 4ull;
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format                  = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension           = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.FirstElement     = 0;
    d.Buffer.NumElements      = static_cast<UINT>(std::max<uint64_t>(bytes / 4ull, 1ull));
    d.Buffer.Flags            = D3D12_BUFFER_SRV_FLAG_RAW;
    dev->CreateShaderResourceView(res, &d, h);
}

void CreateStructBufSRV(ID3D12Device* dev, ID3D12Resource* res, uint32_t stride, D3D12_CPU_DESCRIPTOR_HANDLE h) noexcept {
    const uint64_t bytes = res ? res->GetDesc().Width : stride;
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format                     = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension              = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping    = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.FirstElement        = 0;
    d.Buffer.NumElements         = static_cast<UINT>(std::max<uint64_t>(bytes / stride, 1ull));
    d.Buffer.StructureByteStride = stride;
    dev->CreateShaderResourceView(res, &d, h);
}

void CreateStructBufUAV(ID3D12Device* dev, ID3D12Resource* res, uint32_t stride, D3D12_CPU_DESCRIPTOR_HANDLE h) noexcept {
    const uint64_t bytes = res ? res->GetDesc().Width : stride;
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format                     = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension              = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement        = 0;
    d.Buffer.NumElements         = static_cast<UINT>(std::max<uint64_t>(bytes / stride, 1ull));
    d.Buffer.StructureByteStride = stride;
    dev->CreateUnorderedAccessView(res, nullptr, &d, h);
}

void CreateNullTex2DUAV(ID3D12Device* dev, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE h) noexcept {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format        = fmt;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &d, h);
}

void CreateRawBufUAV(ID3D12Device* dev, ID3D12Resource* res, D3D12_CPU_DESCRIPTOR_HANDLE h) noexcept {
    const uint64_t bytes = res ? res->GetDesc().Width : 16ull;
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format              = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension       = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements  = static_cast<UINT>(std::max<uint64_t>(bytes / 4ull, 1ull));
    d.Buffer.Flags        = D3D12_BUFFER_UAV_FLAG_RAW;
    dev->CreateUnorderedAccessView(res, nullptr, &d, h);
}

void CreateNullRawBufUAV(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE h) noexcept {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format              = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension       = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements  = 4;
    d.Buffer.Flags        = D3D12_BUFFER_UAV_FLAG_RAW;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &d, h);
}

void CreateNullStructBufUAV(ID3D12Device* dev, uint32_t stride, D3D12_CPU_DESCRIPTOR_HANDLE h) noexcept {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format                     = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension              = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement        = 0;
    d.Buffer.NumElements         = 1;
    d.Buffer.StructureByteStride = stride;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &d, h);
}

bool CreatePSO(
    ID3D12Device*                              dev,
    ID3D12RootSignature*                       rs,
    const void*                                bytecode,
    size_t                                     byteLength,
    Microsoft::WRL::ComPtr<ID3D12PipelineState>& outPso
) noexcept {
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = rs;
    desc.CS             = { bytecode, byteLength };
    return SUCCEEDED(dev->CreateComputePipelineState(&desc, IID_PPV_ARGS(&outPso)));
}

} // namespace

bool TexelCache::Initialize(ID3D12Device* device) {
    if (device == nullptr) {
        return false;
    }

    Shutdown();
    mDevice = device;

    // Root Signature (CONTRACT.md §10.2):
    // Param 0: Root CBV b0 (FrameConstants)
    // Param 1: Root CBV b1 (TexelCacheParams)
    // Param 2: Root SRV t0 (RaytracingAccelerationStructure)
    // Param 3: SRV table t1..t14
    // Param 4: UAV table u0..u6
    D3D12_DESCRIPTOR_RANGE srvRange{};
    srvRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors                    = kSrvCount;
    srvRange.BaseShaderRegister                = 1;
    srvRange.RegisterSpace                     = 0;
    srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_DESCRIPTOR_RANGE uavRange{};
    uavRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors                    = kUavCount;
    uavRange.BaseShaderRegister                = 0;
    uavRange.RegisterSpace                     = 0;
    uavRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_ROOT_PARAMETER params[5]{};
    params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor.ShaderRegister = 1;
    params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    params[2].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[2].Descriptor.ShaderRegister = 0;
    params[2].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    params[3].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[3].DescriptorTable.NumDescriptorRanges = 1;
    params[3].DescriptorTable.pDescriptorRanges   = &srvRange;
    params[3].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    params[4].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[4].DescriptorTable.NumDescriptorRanges = 1;
    params[4].DescriptorTable.pDescriptorRanges   = &uavRange;
    params[4].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    samplers[0].Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samplers[0].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].MaxLOD           = D3D12_FLOAT32_MAX;
    samplers[0].ShaderRegister   = 0;
    samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    samplers[1]                  = samplers[0];
    samplers[1].Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[1].ShaderRegister   = 1;

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters     = 5;
    rsDesc.pParameters       = params;
    rsDesc.NumStaticSamplers = 2;
    rsDesc.pStaticSamplers   = samplers;

    Microsoft::WRL::ComPtr<ID3DBlob> sigBlob, errBlob;
    if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob)) ||
        FAILED(mDevice->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&mRootSignature)))) {
        Shutdown();
        return false;
    }

    const bool psosOk =
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTexelClearMetaDXIL, sizeof(kTexelClearMetaDXIL), mClearMetaPSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTexelVisibilityDXIL, sizeof(kTexelVisibilityDXIL), mVisibilityPSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTexelBuildArgsDXIL, sizeof(kTexelBuildArgsDXIL), mBuildArgsPSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTexelTraceDXIL, sizeof(kTexelTraceDXIL), mTracePSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTexelResolveDXIL, sizeof(kTexelResolveDXIL), mResolvePSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kVolumetricsDXIL, sizeof(kVolumetricsDXIL), mVolumetricsPSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kCompositeDXIL, sizeof(kCompositeDXIL), mCompositePSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kIndirectSpecDXIL, sizeof(kIndirectSpecDXIL), mIndirectSpecPSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kPreDlssSkyPadDXIL, sizeof(kPreDlssSkyPadDXIL), mPreDlssSkyPadPSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTranslucentCompositeDXIL, sizeof(kTranslucentCompositeDXIL), mTranslucentPSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kGlassCompositeDXIL, sizeof(kGlassCompositeDXIL), mGlassCompositePSO);
    if (!psosOk) {
        Shutdown();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = kFrameSlots * 3u * kDescriptorsPerFrame;
    heapDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(mDevice->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mDescriptorHeap)))) {
        Shutdown();
        return false;
    }
    mDescriptorSize = mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // 64 MB Texel Cache Table (2^21 entries x 32 B; D3D12 default heap is zero-initialized)
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC tableDesc{};
    tableDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    tableDesc.Width            = static_cast<uint64_t>(abi::kTexelCacheCapacity) * sizeof(abi::TexelCacheEntry);
    tableDesc.Height           = 1;
    tableDesc.DepthOrArraySize = 1;
    tableDesc.MipLevels        = 1;
    tableDesc.Format           = DXGI_FORMAT_UNKNOWN;
    tableDesc.SampleDesc.Count = 1;
    tableDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    tableDesc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    if (FAILED(mDevice->CreateCommittedResource(
            &defaultHeap, D3D12_HEAP_FLAG_NONE, &tableDesc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&mCacheTable)))) {
        Shutdown();
        return false;
    }

    // Compact unique-cell SHaRC work list ((131072 + 1) x 8 B = ~1 MB) + 16 B DispatchIndirect args
    D3D12_RESOURCE_DESC wlDesc = tableDesc;
    wlDesc.Width = static_cast<uint64_t>(kMaxSharcWorkItems + 1u) * 8ull;
    if (FAILED(mDevice->CreateCommittedResource(
            &defaultHeap, D3D12_HEAP_FLAG_NONE, &wlDesc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&mWorkListBuffer)))) {
        Shutdown();
        return false;
    }

    D3D12_RESOURCE_DESC argBufDesc = tableDesc;
    argBufDesc.Width = 16ull;
    if (FAILED(mDevice->CreateCommittedResource(
            &defaultHeap, D3D12_HEAP_FLAG_NONE, &argBufDesc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&mIndirectArgsBuffer)))) {
        Shutdown();
        return false;
    }

    D3D12_INDIRECT_ARGUMENT_DESC indArg{};
    indArg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    D3D12_COMMAND_SIGNATURE_DESC cmdSigDesc{};
    cmdSigDesc.ByteStride       = sizeof(D3D12_DISPATCH_ARGUMENTS);
    cmdSigDesc.NumArgumentDescs = 1u;
    cmdSigDesc.pArgumentDescs   = &indArg;
    if (FAILED(mDevice->CreateCommandSignature(&cmdSigDesc, nullptr, IID_PPV_ARGS(&mDispatchCmdSig)))) {
        Shutdown();
        return false;
    }

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC cbDesc{};
    cbDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    cbDesc.Width            = static_cast<uint64_t>(kFrameSlots) * kParamsSlotBytes;
    cbDesc.Height           = 1;
    cbDesc.DepthOrArraySize = 1;
    cbDesc.MipLevels        = 1;
    cbDesc.Format           = DXGI_FORMAT_UNKNOWN;
    cbDesc.SampleDesc.Count = 1;
    cbDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    if (FAILED(mDevice->CreateCommittedResource(
            &uploadHeap, D3D12_HEAP_FLAG_NONE, &cbDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mParamsUpload)))) {
        Shutdown();
        return false;
    }

    const D3D12_RANGE emptyRead{ 0, 0 };
    if (FAILED(mParamsUpload->Map(0, &emptyRead, reinterpret_cast<void**>(&mMappedParams)))) {
        Shutdown();
        return false;
    }

    mSlotCursor    = 0u;
    mSlotTexWidth  = 0u;
    mSlotTexHeight = 0u;
    mInitialized   = true;
    return true;
}

void TexelCache::Shutdown() noexcept {
    if (mParamsUpload && mMappedParams != nullptr) {
        mParamsUpload->Unmap(0, nullptr);
        mMappedParams = nullptr;
    }
    mParamsUpload.Reset();
    mTexelSlotTex.Reset();
    mDeferredSlotTex.clear();
    mIndirectArgsBuffer.Reset();
    mWorkListBuffer.Reset();
    mCacheTable.Reset();
    mDispatchCmdSig.Reset();
    mDescriptorHeap.Reset();
    mPreDlssSkyPadPSO.Reset();
    mIndirectSpecPSO.Reset();
    mCompositePSO.Reset();
    mVolumetricsPSO.Reset();
    mGlassCompositePSO.Reset();
    mTranslucentPSO.Reset();
    mResolvePSO.Reset();
    mTracePSO.Reset();
    mBuildArgsPSO.Reset();
    mVisibilityPSO.Reset();
    mClearMetaPSO.Reset();
    mRootSignature.Reset();
    mDevice.Reset();
    mDescriptorSize = 0u;
    mSlotCursor     = 0u;
    mSlotTexWidth   = 0u;
    mSlotTexHeight  = 0u;
    mInitialized    = false;
}

void TexelCache::PrepopulateStaticDescriptors() noexcept {
    if (!mDevice || !mDescriptorHeap || !mTexelSlotTex || !mCacheTable || !mWorkListBuffer || !mIndirectArgsBuffer) return;
    const D3D12_CPU_DESCRIPTOR_HANDLE heapStart = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t sl = 0u; sl < kFrameSlots; ++sl) {
        auto at = [&](uint32_t idx) noexcept {
            D3D12_CPU_DESCRIPTOR_HANDLE h = heapStart;
            h.ptr += static_cast<SIZE_T>(sl * kDescriptorsPerFrame + idx) * mDescriptorSize;
            return h;
        };
        CreateTex2DSRV(mDevice.Get(), mTexelSlotTex.Get(), DXGI_FORMAT_R32_UINT, at(13));
        CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::IrradianceCacheEntry), at(kSrvCount + 4u));
        CreateTex2DUAV(mDevice.Get(), mTexelSlotTex.Get(), DXGI_FORMAT_R32_UINT, at(kSrvCount + 5u));
        CreateStructBufUAV(mDevice.Get(), mCacheTable.Get(), sizeof(abi::TexelCacheEntry), at(kSrvCount + 6u));
        CreateStructBufUAV(mDevice.Get(), mWorkListBuffer.Get(), 8u, at(kSrvCount + 7u));
        CreateRawBufUAV(mDevice.Get(), mIndirectArgsBuffer.Get(), at(kSrvCount + 8u));
    }
}

bool TexelCache::EnsureSlotTexture(uint32_t width, uint32_t height) {
    if (!mDevice || width == 0u || height == 0u) {
        return false;
    }
    if (mTexelSlotTex && mSlotTexWidth == width && mSlotTexHeight == height) {
        return true;
    }

    if (mTexelSlotTex) {
        mDeferredSlotTex.push_back(DeferredTex{ std::move(mTexelSlotTex), 4u });
    }
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width            = width;
    desc.Height           = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels        = 1;
    desc.Format           = DXGI_FORMAT_R32_UINT;
    desc.SampleDesc.Count = 1;
    desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    if (FAILED(mDevice->CreateCommittedResource(
            &defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&mTexelSlotTex)))) {
        mSlotTexWidth  = 0u;
        mSlotTexHeight = 0u;
        return false;
    }

    mSlotTexWidth  = width;
    mSlotTexHeight = height;
    PrepopulateStaticDescriptors();
    return true;
}

void TexelCache::Dispatch(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::VibrantPtFrameResources&      frameRes,
    const AccelerationStructureManager& asManager,
    ID3D12Resource*                     lightTreeBuffer,
    ID3D12Resource*                     top4GridBuffer,
    ID3D12Resource*                     blockAtlas,
    ID3D12Resource*                     dummyBuffer,
    ID3D12Resource*                     roughnessRes,
    ID3D12Resource*                     specHitDistRes,
    ID3D12Resource*                     specAlbedoRes,
    ID3D12Resource*                     prevReservoirs,
    ID3D12Resource*                     currReservoirs,
    ID3D12Resource*                     prevVolumetric,
    ID3D12Resource*                     currVolumetric,
    D3D12_GPU_VIRTUAL_ADDRESS           frameConstantsGpuVa,
    const abi::TexelCacheParams&        params,
    ID3D12QueryHeap*                    tsHeap,
    uint32_t                            tsBase
) {
    if (!mInitialized || cmdList == nullptr || !frameRes.HasGBuffersReady() || frameRes.colortex0 == nullptr) {
        return;
    }
    ID3D12Resource* tlas = asManager.TLASResource();
    if (tlas == nullptr || dummyBuffer == nullptr) {
        return;
    }
    for (auto it = mDeferredSlotTex.begin(); it != mDeferredSlotTex.end();) {
        if (it->framesLeft > 1u) {
            --it->framesLeft;
            ++it;
        } else {
            it = mDeferredSlotTex.erase(it);
        }
    }
    if (!EnsureSlotTexture(frameRes.renderWidth, frameRes.renderHeight)) {
        return;
    }

    const uint32_t slot     = mSlotCursor % kFrameSlots;
    mLastSlot               = slot;
    mSlotCursor             = (mSlotCursor + 1u) % kFrameSlots;
    const uint64_t cbOffset = static_cast<uint64_t>(slot) * kParamsSlotBytes;
    mLastParamsGpuVa        = mParamsUpload->GetGPUVirtualAddress() + cbOffset;
    abi::TexelCacheParams effectiveParams = params;
    if (mForceResetNextDispatch.exchange(false, std::memory_order_acq_rel)) {
        effectiveParams.flags |= abi::kTexelCacheFlagForceReset | abi::kTexelCacheFlagResetVolumetric;
    }
    std::memcpy(mMappedParams + cbOffset, &effectiveParams, sizeof(abi::TexelCacheParams));

    D3D12_CPU_DESCRIPTOR_HANDLE cpuBase = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    cpuBase.ptr += static_cast<SIZE_T>(slot) * kDescriptorsPerFrame * mDescriptorSize;
    auto cpuAt = [&](uint32_t idx) noexcept {
        D3D12_CPU_DESCRIPTOR_HANDLE h = cpuBase;
        h.ptr += static_cast<SIZE_T>(idx) * mDescriptorSize;
        return h;
    };

    const DXGI_FORMAT depthSrvFmt = ResolveDepthSrvFormat(frameRes.depthtex0->GetDesc().Format);
    ID3D12Resource* chunkVerts = asManager.ChunkVerticesResource() ? asManager.ChunkVerticesResource() : dummyBuffer;
    ID3D12Resource* chunkIdx   = asManager.ChunkIndicesResource() ? asManager.ChunkIndicesResource() : dummyBuffer;
    ID3D12Resource* instMeta   = asManager.InstanceMetadataResource() ? asManager.InstanceMetadataResource() : dummyBuffer;
    ID3D12Resource* emitters   = asManager.EmissiveLightsResource() ? asManager.EmissiveLightsResource() : dummyBuffer;
    ID3D12Resource* treeBuf    = lightTreeBuffer ? lightTreeBuffer : dummyBuffer;

    // SRVs t1..t16 -> slots 0..15
    CreateTex2DSRV(mDevice.Get(), frameRes.colortex1, DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(0));
    CreateTex2DSRV(mDevice.Get(), frameRes.colortex2, DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(1));
    CreateTex2DSRV(mDevice.Get(), frameRes.colortex3, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(2));
    CreateTex2DSRV(mDevice.Get(), frameRes.colortex4, DXGI_FORMAT_R16G16_FLOAT, cpuAt(3));
    CreateTex2DSRV(mDevice.Get(), frameRes.depthtex0, depthSrvFmt, cpuAt(4));
    CreateRawBufSRV(mDevice.Get(), chunkVerts, cpuAt(5));
    CreateRawBufSRV(mDevice.Get(), chunkIdx, cpuAt(6));
    CreateStructBufSRV(mDevice.Get(), instMeta, sizeof(abi::InstanceMetadata), cpuAt(7));
    CreateStructBufSRV(mDevice.Get(), emitters, sizeof(abi::EmissiveLight), cpuAt(8));
    CreateStructBufSRV(mDevice.Get(), prevReservoirs ? prevReservoirs : dummyBuffer, sizeof(abi::DIReservoir), cpuAt(9));
    CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(10));
    CreateStructBufSRV(mDevice.Get(), treeBuf, sizeof(abi::LightTreeNode), cpuAt(11));
    CreateStructBufSRV(mDevice.Get(), top4GridBuffer ? top4GridBuffer : dummyBuffer, sizeof(uint32_t), cpuAt(12));
    // slot 13 (mTexelSlotTex SRV) pre-baked in PrepopulateStaticDescriptors()
    ID3D12Resource* prevVolSrv = prevVolumetric ? prevVolumetric : blockAtlas;
    ID3D12Resource* currVolSrv = currVolumetric ? currVolumetric : blockAtlas;
    CreateTex2DSRV(mDevice.Get(), prevVolSrv, prevVolSrv->GetDesc().Format, cpuAt(14));
    CreateTex2DSRV(mDevice.Get(), currVolSrv, currVolSrv->GetDesc().Format, cpuAt(15));
    CutoutAlphaAtlas::Instance().EnsureGpuBuffer(mDevice.Get(), cmdList);
    CreateStructBufSRV(mDevice.Get(), CutoutAlphaAtlas::Instance().Buffer(), sizeof(uint32_t), cpuAt(16));
    {
        BedrockLodOutputsV1 lodOut{};
        const bool hasLodOut = interop::InteropHost::Instance().CopyLastLodOutputs(lodOut) &&
                               (lodOut.structSize >= sizeof(BedrockLodOutputsV1));
        ID3D12Resource* lodH = (hasLodOut && lodOut.heightClipmapTex) ? lodOut.heightClipmapTex : blockAtlas;
        ID3D12Resource* lodC = (hasLodOut && lodOut.colorClipmapTex) ? lodOut.colorClipmapTex : blockAtlas;
        ID3D12Resource* lodS = (hasLodOut && lodOut.distantShadowMapTex) ? lodOut.distantShadowMapTex : blockAtlas;
        CreateTex2DSRV(mDevice.Get(), lodH, (lodH == blockAtlas) ? blockAtlas->GetDesc().Format : DXGI_FORMAT_R16_UNORM, cpuAt(17));
        CreateTex2DSRV(mDevice.Get(), lodC, (lodC == blockAtlas) ? blockAtlas->GetDesc().Format : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(18));
        CreateTex2DSRV(mDevice.Get(), lodS, (lodS == blockAtlas) ? blockAtlas->GetDesc().Format : DXGI_FORMAT_R16_UNORM, cpuAt(19));
    }

    // UAVs u0..u10 -> slots kSrvCount..kSrvCount+10 (slots 20..30 after 20 SRVs t1..t20)
    CreateTex2DUAV(mDevice.Get(), frameRes.colortex0, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(kSrvCount + 0u));
    if (roughnessRes) CreateTex2DUAV(mDevice.Get(), roughnessRes, DXGI_FORMAT_R8_UNORM, cpuAt(kSrvCount + 1u)); else CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R8_UNORM, cpuAt(kSrvCount + 1u));
    if (specHitDistRes) CreateTex2DUAV(mDevice.Get(), specHitDistRes, DXGI_FORMAT_R16_FLOAT, cpuAt(kSrvCount + 2u)); else CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R16_FLOAT, cpuAt(kSrvCount + 2u));
    if (currReservoirs) CreateStructBufUAV(mDevice.Get(), currReservoirs, sizeof(abi::DIReservoir), cpuAt(kSrvCount + 3u)); else CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::DIReservoir), cpuAt(kSrvCount + 3u));
    // slots kSrvCount+4..kSrvCount+8 (null/slotTex/cacheTable/workList/indirectArgs UAVs) pre-baked in PrepopulateStaticDescriptors()
    if (currVolumetric) CreateTex2DUAV(mDevice.Get(), currVolumetric, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(kSrvCount + 9u)); else CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(kSrvCount + 9u));
    if (specAlbedoRes) CreateTex2DUAV(mDevice.Get(), specAlbedoRes, DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(kSrvCount + 10u)); else CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(kSrvCount + 10u));

    ID3D12DescriptorHeap* heaps[] = { mDescriptorHeap.Get() };
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(mRootSignature.Get());

    D3D12_GPU_DESCRIPTOR_HANDLE gpuSrv = mDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
    gpuSrv.ptr += static_cast<UINT64>(slot) * kDescriptorsPerFrame * mDescriptorSize;
    D3D12_GPU_DESCRIPTOR_HANDLE gpuUav = gpuSrv;
    gpuUav.ptr += static_cast<UINT64>(kSrvCount) * mDescriptorSize;

    cmdList->SetComputeRootConstantBufferView(0, frameConstantsGpuVa);
    cmdList->SetComputeRootConstantBufferView(1, mParamsUpload->GetGPUVirtualAddress() + cbOffset);
    cmdList->SetComputeRootShaderResourceView(2, tlas->GetGPUVirtualAddress());
    cmdList->SetComputeRootDescriptorTable(3, gpuSrv);
    cmdList->SetComputeRootDescriptorTable(4, gpuUav);

    const uint32_t groupsX = (frameRes.renderWidth + 7u) / 8u;
    const uint32_t groupsY = (frameRes.renderHeight + 7u) / 8u;

    const bool freezeSharcWrites = (effectiveParams.flags & abi::kTexelCacheFlagFreezeSharcWrites) != 0u;

    // Stage B1a: Reset unique-cell work count
    cmdList->SetPipelineState(mClearMetaPSO.Get());
    cmdList->Dispatch(1u, 1u, 1u);
    D3D12_RESOURCE_BARRIER uavWorkList{};
    uavWorkList.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uavWorkList.UAV.pResource = mWorkListBuffer.Get();
    cmdList->ResourceBarrier(1u, &uavWorkList);

    // Stage B1b: CSVisibility -> writes mod_texel_slot (u5) (read-only lookup when FREEZE_SHARC_WRITES is active)
    cmdList->SetPipelineState(mVisibilityPSO.Get());
    cmdList->Dispatch(groupsX, groupsY, 1u);

    D3D12_RESOURCE_BARRIER bVis[3]{};
    bVis[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    bVis[0].UAV.pResource          = mCacheTable.Get();
    bVis[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    bVis[1].UAV.pResource          = mWorkListBuffer.Get();
    bVis[2].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bVis[2].Transition.pResource   = mTexelSlotTex.Get();
    bVis[2].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    bVis[2].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    bVis[2].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmdList->ResourceBarrier(3u, bVis);

    if (!freezeSharcWrites) {
        // Stage B1c: Build DispatchIndirect args from unique cell count
        cmdList->SetPipelineState(mBuildArgsPSO.Get());
        cmdList->Dispatch(1u, 1u, 1u);

        D3D12_RESOURCE_BARRIER bPreTrace[2]{};
        bPreTrace[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        bPreTrace[0].UAV.pResource          = mWorkListBuffer.Get();
        bPreTrace[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bPreTrace[1].Transition.pResource   = mIndirectArgsBuffer.Get();
        bPreTrace[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        bPreTrace[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        bPreTrace[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
        cmdList->ResourceBarrier(2u, bPreTrace);
        if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 4u);

        // Stage B2: CSTrace -> 1 thread per unique visible world cell via ExecuteIndirect (zero atomic contention)
        cmdList->SetPipelineState(mTracePSO.Get());
        cmdList->ExecuteIndirect(mDispatchCmdSig.Get(), 1u, mIndirectArgsBuffer.Get(), 0ull, nullptr, 0ull);
        if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 5u);

        D3D12_RESOURCE_BARRIER bPostTrace[2]{};
        bPostTrace[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        bPostTrace[0].UAV.pResource          = mCacheTable.Get();
        bPostTrace[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bPostTrace[1].Transition.pResource   = mIndirectArgsBuffer.Get();
        bPostTrace[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        bPostTrace[1].Transition.StateBefore = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
        bPostTrace[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        cmdList->ResourceBarrier(2u, bPostTrace);

        D3D12_RESOURCE_BARRIER uavCache{};
        uavCache.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uavCache.UAV.pResource = mCacheTable.Get();

        // Stage B3: CSResolve -> temporal history blend + accumulator reset
        cmdList->SetPipelineState(mResolvePSO.Get());
        cmdList->Dispatch(abi::kTexelCacheCapacity / 256u, 1u, 1u);
        if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 6u);
        cmdList->ResourceBarrier(1u, &uavCache);
    } else if (tsHeap != nullptr) {
        cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 4u);
        cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 5u);
        cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 6u);
    }

    // Stage B4v: CSVolumetrics -> half-res temporal volumetric buffer (u9)
    if (currVolumetric != nullptr && mVolumetricsPSO) {
        D3D12_RESOURCE_BARRIER volToUav{};
        volToUav.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        volToUav.Transition.pResource   = currVolumetric;
        volToUav.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        volToUav.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        volToUav.Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        cmdList->ResourceBarrier(1u, &volToUav);

        const uint32_t halfW      = (frameRes.renderWidth + 1u) / 2u;
        const uint32_t halfH      = (frameRes.renderHeight + 1u) / 2u;
        const uint32_t volGroupsX = (halfW + 7u) / 8u;
        const uint32_t volGroupsY = (halfH + 7u) / 8u;
        cmdList->SetPipelineState(mVolumetricsPSO.Get());
        cmdList->Dispatch(volGroupsX, volGroupsY, 1u);

        D3D12_RESOURCE_BARRIER volToSrv = volToUav;
        volToSrv.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        volToSrv.Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        cmdList->ResourceBarrier(1u, &volToSrv);
    }
    if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 7u);

    // Stage B4a: CSDirectLighting -> direct sun/blocklight/ReSTIR DI into colortex0 (u0)
    cmdList->SetPipelineState(mCompositePSO.Get());
    cmdList->Dispatch(groupsX, groupsY, 1u);
    if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 8u);

    D3D12_RESOURCE_BARRIER uavComp[4]{};
    uint32_t uavCompCount = 0u;
    uavComp[uavCompCount].Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uavComp[uavCompCount].UAV.pResource = frameRes.colortex0;
    ++uavCompCount;
    if (roughnessRes != nullptr) {
        uavComp[uavCompCount].Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uavComp[uavCompCount].UAV.pResource = roughnessRes;
        ++uavCompCount;
    }
    if (specHitDistRes != nullptr) {
        uavComp[uavCompCount].Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uavComp[uavCompCount].UAV.pResource = specHitDistRes;
        ++uavCompCount;
    }
    if (currReservoirs != nullptr) {
        uavComp[uavCompCount].Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uavComp[uavCompCount].UAV.pResource = currReservoirs;
        ++uavCompCount;
    }
    cmdList->ResourceBarrier(uavCompCount, uavComp);

    // Stage B4b: CSIndirectAndSpec -> 1-bounce diffuse GI + glossy reflections + fog/volumetric combine into colortex0
    cmdList->SetPipelineState(mIndirectSpecPSO.Get());
    cmdList->Dispatch(groupsX, groupsY, 1u);

    // Stage B4c: Pre-DLSS-RR Sky Edge Padding (eliminates white/pink sky halo baked by DLSS-RR onto LOD-backed silhouettes)
    if ((effectiveParams.flags & abi::kTexelCacheFlagPreDlssSkyPad) != 0u && mPreDlssSkyPadPSO) {
        D3D12_RESOURCE_BARRIER uavC0{};
        uavC0.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uavC0.UAV.pResource = frameRes.colortex0;
        cmdList->ResourceBarrier(1u, &uavC0);
        cmdList->SetPipelineState(mPreDlssSkyPadPSO.Get());
        cmdList->Dispatch(groupsX, groupsY, 1u);
    }
    if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 9u);

    // Restore mod_texel_slot to UAV for next frame's CSVisibility
    D3D12_RESOURCE_BARRIER slotToUav{};
    slotToUav.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    slotToUav.Transition.pResource   = mTexelSlotTex.Get();
    slotToUav.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    slotToUav.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    slotToUav.Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    cmdList->ResourceBarrier(1u, &slotToUav);
}

void TexelCache::DispatchTranslucent(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::VibrantPtFrameResources&      frameRes,
    ID3D12Resource*                     opaqueDepth,
    const AccelerationStructureManager& asManager,
    ID3D12Resource*                     lightTreeBuffer,
    ID3D12Resource*                     top4GridBuffer,
    ID3D12Resource*                     blockAtlas,
    ID3D12Resource*                     dummyBuffer,
    D3D12_GPU_VIRTUAL_ADDRESS           frameConstantsGpuVa,
    ID3D12Resource*                     currVolumetric
) {
    if (!mInitialized 
||
 !mTranslucentPSO 
||
 cmdList == nullptr 
||
 frameRes.colortex5 == nullptr 
||
 frameRes.colortex6 == nullptr 
||
 frameRes.colortex7 == nullptr 
||
 frameRes.depthtex0 == nullptr 
||
 mLastParamsGpuVa == 0ull 
||
 frameConstantsGpuVa == 0ull) return;
    ID3D12Resource* tlas = asManager.TLASResource();
    if (tlas == nullptr 
||
 dummyBuffer == nullptr 
||
 blockAtlas == nullptr) return;
    ID3D12Resource* opqD = opaqueDepth ? opaqueDepth : frameRes.depthtex0;
    const uint32_t tSlot = kFrameSlots + (mLastSlot % kFrameSlots);
    D3D12_CPU_DESCRIPTOR_HANDLE cpuBase = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    cpuBase.ptr += static_cast<SIZE_T>(tSlot) * kDescriptorsPerFrame * mDescriptorSize;
    auto cpuAt = [&](uint32_t idx) noexcept { D3D12_CPU_DESCRIPTOR_HANDLE h = cpuBase; h.ptr += static_cast<SIZE_T>(idx) * mDescriptorSize; return h; };
    const DXGI_FORMAT transDepthFmt = ResolveDepthSrvFormat(frameRes.depthtex0->GetDesc().Format);
    const DXGI_FORMAT opqDepthFmt   = ResolveDepthSrvFormat(opqD->GetDesc().Format);
    ID3D12Resource* chunkVerts = asManager.ChunkVerticesResource() ? asManager.ChunkVerticesResource() : dummyBuffer;
    ID3D12Resource* chunkIdx   = asManager.ChunkIndicesResource() ? asManager.ChunkIndicesResource() : dummyBuffer;
    ID3D12Resource* instMeta   = asManager.InstanceMetadataResource() ? asManager.InstanceMetadataResource() : dummyBuffer;
    ID3D12Resource* emitters   = asManager.EmissiveLightsResource() ? asManager.EmissiveLightsResource() : dummyBuffer;
    ID3D12Resource* treeBuf    = lightTreeBuffer ? lightTreeBuffer : dummyBuffer;
    // SRV formats MUST match the underlying resource (mod-owned mRdC7 is R16G16B16A16_FLOAT; RenderDragon's c7 is RGBA8).
    CreateTex2DSRV(mDevice.Get(), frameRes.colortex6, frameRes.colortex6->GetDesc().Format, cpuAt(0));
    CreateTex2DSRV(mDevice.Get(), frameRes.colortex7, frameRes.colortex7->GetDesc().Format, cpuAt(1));
    CreateTex2DSRV(mDevice.Get(), opqD, opqDepthFmt, cpuAt(2));
    CreateTex2DSRV(mDevice.Get(), frameRes.colortex4, DXGI_FORMAT_R16G16_FLOAT, cpuAt(3));
    CreateTex2DSRV(mDevice.Get(), frameRes.depthtex0, transDepthFmt, cpuAt(4));
    CreateRawBufSRV(mDevice.Get(), chunkVerts, cpuAt(5));
    CreateRawBufSRV(mDevice.Get(), chunkIdx, cpuAt(6));
    CreateStructBufSRV(mDevice.Get(), instMeta, sizeof(abi::InstanceMetadata), cpuAt(7));
    CreateStructBufSRV(mDevice.Get(), emitters, sizeof(abi::EmissiveLight), cpuAt(8));
    CreateStructBufSRV(mDevice.Get(), dummyBuffer, sizeof(abi::DIReservoir), cpuAt(9));
    CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(10));
    CreateStructBufSRV(mDevice.Get(), treeBuf, sizeof(abi::LightTreeNode), cpuAt(11));
    CreateStructBufSRV(mDevice.Get(), top4GridBuffer ? top4GridBuffer : dummyBuffer, sizeof(uint32_t), cpuAt(12));
    CreateTex2DSRV(mDevice.Get(), mTexelSlotTex.Get(), DXGI_FORMAT_R32_UINT, cpuAt(13));
    CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(14));
    if (currVolumetric != nullptr) {
        CreateTex2DSRV(mDevice.Get(), currVolumetric, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(15));
    } else {
        CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(15));
    }
    CutoutAlphaAtlas::Instance().EnsureGpuBuffer(mDevice.Get(), cmdList);
    CreateStructBufSRV(mDevice.Get(), CutoutAlphaAtlas::Instance().Buffer(), sizeof(uint32_t), cpuAt(16));
    {
        BedrockLodOutputsV1 lodOut{};
        const bool hasLodOut = interop::InteropHost::Instance().CopyLastLodOutputs(lodOut) &&
                               (lodOut.structSize >= sizeof(BedrockLodOutputsV1));
        ID3D12Resource* lodH = (hasLodOut && lodOut.heightClipmapTex) ? lodOut.heightClipmapTex : blockAtlas;
        ID3D12Resource* lodC = (hasLodOut && lodOut.colorClipmapTex) ? lodOut.colorClipmapTex : blockAtlas;
        ID3D12Resource* lodS = (hasLodOut && lodOut.distantShadowMapTex) ? lodOut.distantShadowMapTex : blockAtlas;
        CreateTex2DSRV(mDevice.Get(), lodH, (lodH == blockAtlas) ? blockAtlas->GetDesc().Format : DXGI_FORMAT_R16_UNORM, cpuAt(17));
        CreateTex2DSRV(mDevice.Get(), lodC, (lodC == blockAtlas) ? blockAtlas->GetDesc().Format : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(18));
        CreateTex2DSRV(mDevice.Get(), lodS, (lodS == blockAtlas) ? blockAtlas->GetDesc().Format : DXGI_FORMAT_R16_UNORM, cpuAt(19));
    }
    CreateTex2DUAV(mDevice.Get(), frameRes.colortex5, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(kSrvCount + 0u));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R8_UNORM, cpuAt(kSrvCount + 1u));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R16_FLOAT, cpuAt(kSrvCount + 2u));
    CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::DIReservoir), cpuAt(kSrvCount + 3u));
    CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::IrradianceCacheEntry), cpuAt(kSrvCount + 4u));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R32_UINT, cpuAt(kSrvCount + 5u));
    CreateStructBufUAV(mDevice.Get(), mCacheTable.Get(), sizeof(abi::TexelCacheEntry), cpuAt(kSrvCount + 6u));
    CreateNullStructBufUAV(mDevice.Get(), 8u, cpuAt(kSrvCount + 7u));
    CreateNullRawBufUAV(mDevice.Get(), cpuAt(kSrvCount + 8u));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(kSrvCount + 9u));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(kSrvCount + 10u));
    ID3D12DescriptorHeap* heaps[] = { mDescriptorHeap.Get() };
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(mRootSignature.Get());
    D3D12_GPU_DESCRIPTOR_HANDLE gpuSrv = mDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
    gpuSrv.ptr += static_cast<UINT64>(tSlot) * kDescriptorsPerFrame * mDescriptorSize;
    D3D12_GPU_DESCRIPTOR_HANDLE gpuUav = gpuSrv;
    gpuUav.ptr += static_cast<UINT64>(kSrvCount) * mDescriptorSize;
    cmdList->SetComputeRootConstantBufferView(0, frameConstantsGpuVa);
    cmdList->SetComputeRootConstantBufferView(1, mLastParamsGpuVa);
    cmdList->SetComputeRootShaderResourceView(2, tlas->GetGPUVirtualAddress());
    cmdList->SetComputeRootDescriptorTable(3, gpuSrv);
    cmdList->SetComputeRootDescriptorTable(4, gpuUav);
    cmdList->SetPipelineState(mTranslucentPSO.Get());
    cmdList->Dispatch((frameRes.outputWidth + 7u) / 8u, (frameRes.outputHeight + 7u) / 8u, 1u);
}

void TexelCache::DispatchGlassComposite(
    ID3D12GraphicsCommandList* cmdList, const abi::VibrantPtFrameResources& glassRes,
    ID3D12Resource* deferredHdr, ID3D12Resource* opaqueDepth, ID3D12Resource* handDepth,
    const AccelerationStructureManager& asManager, ID3D12Resource* lightTreeBuffer,
    ID3D12Resource* top4GridBuffer, ID3D12Resource* blockAtlas, ID3D12Resource* dummyBuffer,
    D3D12_GPU_VIRTUAL_ADDRESS frameConstantsGpuVa
) {
    if (!mInitialized || !mGlassCompositePSO || !cmdList || !glassRes.colortex5 || !glassRes.colortex7 ||
        !deferredHdr || !opaqueDepth || mLastParamsGpuVa == 0ull || frameConstantsGpuVa == 0ull) return;
    ID3D12Resource* tlas = asManager.TLASResource();
    if (!tlas || !dummyBuffer || !blockAtlas) return;
    ID3D12Resource* transD = glassRes.depthtex0 ? glassRes.depthtex0 : opaqueDepth;
    const uint32_t gSlot = kFrameSlots * 2u + (mLastSlot % kFrameSlots);
    D3D12_CPU_DESCRIPTOR_HANDLE cpuBase = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    cpuBase.ptr += static_cast<SIZE_T>(gSlot) * kDescriptorsPerFrame * mDescriptorSize;
    auto cpuAt = [&](uint32_t idx) noexcept { D3D12_CPU_DESCRIPTOR_HANDLE h = cpuBase; h.ptr += static_cast<SIZE_T>(idx) * mDescriptorSize; return h; };
    ID3D12Resource* chunkVerts = asManager.ChunkVerticesResource() ? asManager.ChunkVerticesResource() : dummyBuffer;
    ID3D12Resource* chunkIdx   = asManager.ChunkIndicesResource() ? asManager.ChunkIndicesResource() : dummyBuffer;
    ID3D12Resource* instMeta   = asManager.InstanceMetadataResource() ? asManager.InstanceMetadataResource() : dummyBuffer;
    ID3D12Resource* emitters   = asManager.EmissiveLightsResource() ? asManager.EmissiveLightsResource() : dummyBuffer;
    ID3D12Resource* treeBuf    = lightTreeBuffer ? lightTreeBuffer : dummyBuffer;
    CreateTex2DSRV(mDevice.Get(), deferredHdr, deferredHdr->GetDesc().Format, cpuAt(0));
    CreateTex2DSRV(mDevice.Get(), opaqueDepth, ResolveDepthSrvFormat(opaqueDepth->GetDesc().Format), cpuAt(1));
    if (handDepth) CreateTex2DSRV(mDevice.Get(), handDepth, ResolveDepthSrvFormat(handDepth->GetDesc().Format), cpuAt(2));
    else CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(2));
    CreateTex2DSRV(mDevice.Get(), glassRes.colortex4, DXGI_FORMAT_R16G16_FLOAT, cpuAt(3));
    CreateTex2DSRV(mDevice.Get(), transD, ResolveDepthSrvFormat(transD->GetDesc().Format), cpuAt(4));
    CreateRawBufSRV(mDevice.Get(), chunkVerts, cpuAt(5));
    CreateRawBufSRV(mDevice.Get(), chunkIdx, cpuAt(6));
    CreateStructBufSRV(mDevice.Get(), instMeta, sizeof(abi::InstanceMetadata), cpuAt(7));
    CreateStructBufSRV(mDevice.Get(), emitters, sizeof(abi::EmissiveLight), cpuAt(8));
    CreateStructBufSRV(mDevice.Get(), dummyBuffer, sizeof(abi::DIReservoir), cpuAt(9));
    CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(10));
    CreateStructBufSRV(mDevice.Get(), treeBuf, sizeof(abi::LightTreeNode), cpuAt(11));
    CreateStructBufSRV(mDevice.Get(), top4GridBuffer ? top4GridBuffer : dummyBuffer, sizeof(uint32_t), cpuAt(12));
    CreateTex2DSRV(mDevice.Get(), mTexelSlotTex.Get(), DXGI_FORMAT_R32_UINT, cpuAt(13));
    CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(14));
    CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(15));
    CutoutAlphaAtlas::Instance().EnsureGpuBuffer(mDevice.Get(), cmdList);
    CreateStructBufSRV(mDevice.Get(), CutoutAlphaAtlas::Instance().Buffer(), sizeof(uint32_t), cpuAt(16));
    {
        BedrockLodOutputsV1 lodOut{};
        const bool hasLodOut = interop::InteropHost::Instance().CopyLastLodOutputs(lodOut) &&
                               (lodOut.structSize >= sizeof(BedrockLodOutputsV1));
        ID3D12Resource* lodH = (hasLodOut && lodOut.heightClipmapTex) ? lodOut.heightClipmapTex : blockAtlas;
        ID3D12Resource* lodC = (hasLodOut && lodOut.colorClipmapTex) ? lodOut.colorClipmapTex : blockAtlas;
        ID3D12Resource* lodS = (hasLodOut && lodOut.distantShadowMapTex) ? lodOut.distantShadowMapTex : blockAtlas;
        CreateTex2DSRV(mDevice.Get(), lodH, (lodH == blockAtlas) ? blockAtlas->GetDesc().Format : DXGI_FORMAT_R16_UNORM, cpuAt(17));
        CreateTex2DSRV(mDevice.Get(), lodC, (lodC == blockAtlas) ? blockAtlas->GetDesc().Format : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(18));
        CreateTex2DSRV(mDevice.Get(), lodS, (lodS == blockAtlas) ? blockAtlas->GetDesc().Format : DXGI_FORMAT_R16_UNORM, cpuAt(19));
    }
    CreateTex2DUAV(mDevice.Get(), glassRes.colortex5, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(kSrvCount + 0u));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R8_UNORM, cpuAt(kSrvCount + 1u));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R16_FLOAT, cpuAt(kSrvCount + 2u));
    CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::DIReservoir), cpuAt(kSrvCount + 3u));
    CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::IrradianceCacheEntry), cpuAt(kSrvCount + 4u));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R32_UINT, cpuAt(kSrvCount + 5u));
    CreateStructBufUAV(mDevice.Get(), mCacheTable.Get(), sizeof(abi::TexelCacheEntry), cpuAt(kSrvCount + 6u));
    CreateNullStructBufUAV(mDevice.Get(), 8u, cpuAt(kSrvCount + 7u));
    CreateNullRawBufUAV(mDevice.Get(), cpuAt(kSrvCount + 8u));
    CreateTex2DUAV(mDevice.Get(), glassRes.colortex7, glassRes.colortex7->GetDesc().Format, cpuAt(kSrvCount + 9u));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(kSrvCount + 10u));
    ID3D12DescriptorHeap* heaps[] = { mDescriptorHeap.Get() };
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(mRootSignature.Get());
    D3D12_GPU_DESCRIPTOR_HANDLE gpuSrv = mDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
    gpuSrv.ptr += static_cast<UINT64>(gSlot) * kDescriptorsPerFrame * mDescriptorSize;
    D3D12_GPU_DESCRIPTOR_HANDLE gpuUav = gpuSrv;
    gpuUav.ptr += static_cast<UINT64>(kSrvCount) * mDescriptorSize;
    cmdList->SetComputeRootConstantBufferView(0, frameConstantsGpuVa);
    cmdList->SetComputeRootConstantBufferView(1, mLastParamsGpuVa);
    cmdList->SetComputeRootShaderResourceView(2, tlas->GetGPUVirtualAddress());
    cmdList->SetComputeRootDescriptorTable(3, gpuSrv);
    cmdList->SetComputeRootDescriptorTable(4, gpuUav);
    cmdList->SetPipelineState(mGlassCompositePSO.Get());
    cmdList->Dispatch((glassRes.outputWidth + 7u) / 8u, (glassRes.outputHeight + 7u) / 8u, 1u);
}
} // namespace vibrantpt::dxr