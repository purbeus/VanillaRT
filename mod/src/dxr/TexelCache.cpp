#include "dxr/TexelCache.h"

#include "dxr/CompositeDXIL.h"
#include "dxr/TranslucentCompositeDXIL.h"
#include "dxr/TexelResolveDXIL.h"
#include "dxr/TexelTraceDXIL.h"
#include "dxr/TexelVisibilityDXIL.h"

#include <algorithm>
#include <cstring>

namespace vanillart::dxr {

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
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTexelVisibilityDXIL, sizeof(kTexelVisibilityDXIL), mVisibilityPSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTexelTraceDXIL, sizeof(kTexelTraceDXIL), mTracePSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTexelResolveDXIL, sizeof(kTexelResolveDXIL), mResolvePSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kCompositeDXIL, sizeof(kCompositeDXIL), mCompositePSO) &&
        CreatePSO(mDevice.Get(), mRootSignature.Get(), kTranslucentCompositeDXIL, sizeof(kTranslucentCompositeDXIL), mTranslucentPSO);
    if (!psosOk) {
        Shutdown();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = kFrameSlots * 2u * kDescriptorsPerFrame;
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
    mCacheTable.Reset();
    mDescriptorHeap.Reset();
    mCompositePSO.Reset();
    mTranslucentPSO.Reset();
    mResolvePSO.Reset();
    mTracePSO.Reset();
    mVisibilityPSO.Reset();
    mRootSignature.Reset();
    mDevice.Reset();
    mDescriptorSize = 0u;
    mSlotCursor     = 0u;
    mSlotTexWidth   = 0u;
    mSlotTexHeight  = 0u;
    mInitialized    = false;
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
    return true;
}

void TexelCache::Dispatch(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::ArkeFrameResources&      arkeRes,
    const AccelerationStructureManager& asManager,
    ID3D12Resource*                     lightTreeBuffer,
    ID3D12Resource*                     top4GridBuffer,
    ID3D12Resource*                     blockAtlas,
    ID3D12Resource*                     dummyBuffer,
    ID3D12Resource*                     roughnessRes,
    ID3D12Resource*                     specHitDistRes,
    ID3D12Resource*                     prevReservoirs,
    ID3D12Resource*                     currReservoirs,
    D3D12_GPU_VIRTUAL_ADDRESS           frameConstantsGpuVa,
    const abi::TexelCacheParams&        params,
    ID3D12QueryHeap*                    tsHeap,
    uint32_t                            tsBase
) {
    if (!mInitialized || cmdList == nullptr || !arkeRes.HasGBuffersReady() || arkeRes.colortex0 == nullptr) {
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
    if (!EnsureSlotTexture(arkeRes.renderWidth, arkeRes.renderHeight)) {
        return;
    }

    const uint32_t slot     = mSlotCursor % kFrameSlots;
    mLastSlot               = slot;
    mSlotCursor             = (mSlotCursor + 1u) % kFrameSlots;
    const uint64_t cbOffset = static_cast<uint64_t>(slot) * kParamsSlotBytes;
    mLastParamsGpuVa        = mParamsUpload->GetGPUVirtualAddress() + cbOffset;
    std::memcpy(mMappedParams + cbOffset, &params, sizeof(abi::TexelCacheParams));

    D3D12_CPU_DESCRIPTOR_HANDLE cpuBase = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    cpuBase.ptr += static_cast<SIZE_T>(slot) * kDescriptorsPerFrame * mDescriptorSize;
    auto cpuAt = [&](uint32_t idx) noexcept {
        D3D12_CPU_DESCRIPTOR_HANDLE h = cpuBase;
        h.ptr += static_cast<SIZE_T>(idx) * mDescriptorSize;
        return h;
    };

    const DXGI_FORMAT depthSrvFmt = ResolveDepthSrvFormat(arkeRes.depthtex0->GetDesc().Format);
    ID3D12Resource* chunkVerts = asManager.ChunkVerticesResource() ? asManager.ChunkVerticesResource() : dummyBuffer;
    ID3D12Resource* chunkIdx   = asManager.ChunkIndicesResource() ? asManager.ChunkIndicesResource() : dummyBuffer;
    ID3D12Resource* instMeta   = asManager.InstanceMetadataResource() ? asManager.InstanceMetadataResource() : dummyBuffer;
    ID3D12Resource* emitters   = asManager.EmissiveLightsResource() ? asManager.EmissiveLightsResource() : dummyBuffer;
    ID3D12Resource* treeBuf    = lightTreeBuffer ? lightTreeBuffer : dummyBuffer;

    // SRVs t1..t14 -> slots 0..13
    CreateTex2DSRV(mDevice.Get(), arkeRes.colortex1, DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(0));
    CreateTex2DSRV(mDevice.Get(), arkeRes.colortex2, DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(1));
    CreateTex2DSRV(mDevice.Get(), arkeRes.colortex3, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(2));
    CreateTex2DSRV(mDevice.Get(), arkeRes.colortex4, DXGI_FORMAT_R16G16_FLOAT, cpuAt(3));
    CreateTex2DSRV(mDevice.Get(), arkeRes.depthtex0, depthSrvFmt, cpuAt(4));
    CreateRawBufSRV(mDevice.Get(), chunkVerts, cpuAt(5));
    CreateRawBufSRV(mDevice.Get(), chunkIdx, cpuAt(6));
    CreateStructBufSRV(mDevice.Get(), instMeta, sizeof(abi::InstanceMetadata), cpuAt(7));
    CreateStructBufSRV(mDevice.Get(), emitters, sizeof(abi::EmissiveLight), cpuAt(8));
    CreateStructBufSRV(mDevice.Get(), prevReservoirs ? prevReservoirs : dummyBuffer, sizeof(abi::DIReservoir), cpuAt(9));
    CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(10));
    CreateStructBufSRV(mDevice.Get(), treeBuf, sizeof(abi::LightTreeNode), cpuAt(11));
    CreateStructBufSRV(mDevice.Get(), top4GridBuffer ? top4GridBuffer : dummyBuffer, sizeof(uint32_t), cpuAt(12));
    CreateTex2DSRV(mDevice.Get(), mTexelSlotTex.Get(), DXGI_FORMAT_R32_UINT, cpuAt(13));

    // UAVs u0..u6 -> slots 14..20 (u1..u4 use legal null UAV descriptors; dummyBuffer lacks ALLOW_UAV)
    CreateTex2DUAV(mDevice.Get(), arkeRes.colortex0, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(14));
    if (roughnessRes) CreateTex2DUAV(mDevice.Get(), roughnessRes, DXGI_FORMAT_R8_UNORM, cpuAt(15)); else CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R8_UNORM, cpuAt(15));
    if (specHitDistRes) CreateTex2DUAV(mDevice.Get(), specHitDistRes, DXGI_FORMAT_R16_FLOAT, cpuAt(16)); else CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R16_FLOAT, cpuAt(16));
    if (currReservoirs) CreateStructBufUAV(mDevice.Get(), currReservoirs, sizeof(abi::DIReservoir), cpuAt(17)); else CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::DIReservoir), cpuAt(17));
    CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::IrradianceCacheEntry), cpuAt(18));
    CreateTex2DUAV(mDevice.Get(), mTexelSlotTex.Get(), DXGI_FORMAT_R32_UINT, cpuAt(19));
    CreateStructBufUAV(mDevice.Get(), mCacheTable.Get(), sizeof(abi::TexelCacheEntry), cpuAt(20));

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

    const uint32_t groupsX = (arkeRes.renderWidth + 7u) / 8u;
    const uint32_t groupsY = (arkeRes.renderHeight + 7u) / 8u;

    // Stage B1: CSVisibility -> writes mod_texel_slot (u5) & inserts keys into g_TexelCache (u6)
    cmdList->SetPipelineState(mVisibilityPSO.Get());
    cmdList->Dispatch(groupsX, groupsY, 1u);
    if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 4u);

    D3D12_RESOURCE_BARRIER b12[2]{};
    b12[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b12[0].UAV.pResource          = mCacheTable.Get();
    b12[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b12[1].Transition.pResource   = mTexelSlotTex.Get();
    b12[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b12[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    b12[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmdList->ResourceBarrier(2u, b12);

    // Stage B2: CSTrace -> 1 sun + local emitters + 1 bounce ray -> fixed-point atomic accum
    cmdList->SetPipelineState(mTracePSO.Get());
    cmdList->Dispatch(groupsX, groupsY, 1u);
    if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 5u);

    D3D12_RESOURCE_BARRIER uavCache{};
    uavCache.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uavCache.UAV.pResource = mCacheTable.Get();
    cmdList->ResourceBarrier(1u, &uavCache);

    // Stage B3: CSResolve -> temporal history blend + accumulator reset
    cmdList->SetPipelineState(mResolvePSO.Get());
    cmdList->Dispatch(abi::kTexelCacheCapacity / 256u, 1u, 1u);
    if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 6u);
    cmdList->ResourceBarrier(1u, &uavCache);

    // Stage B4: CSComposite -> clean linear HDR colortex0
    cmdList->SetPipelineState(mCompositePSO.Get());
    cmdList->Dispatch(groupsX, groupsY, 1u);
    if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 7u);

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
    const abi::ArkeFrameResources&      arkeRes,
    ID3D12Resource*                     opaqueDepth,
    const AccelerationStructureManager& asManager,
    ID3D12Resource*                     lightTreeBuffer,
    ID3D12Resource*                     top4GridBuffer,
    ID3D12Resource*                     blockAtlas,
    ID3D12Resource*                     dummyBuffer,
    D3D12_GPU_VIRTUAL_ADDRESS           frameConstantsGpuVa
) {
    if (!mInitialized 
||
 !mTranslucentPSO 
||
 cmdList == nullptr 
||
 arkeRes.colortex5 == nullptr 
||
 arkeRes.colortex6 == nullptr 
||
 arkeRes.colortex7 == nullptr 
||
 arkeRes.depthtex0 == nullptr 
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
    ID3D12Resource* opqD = opaqueDepth ? opaqueDepth : arkeRes.depthtex0;
    const uint32_t tSlot = kFrameSlots + (mLastSlot % kFrameSlots);
    D3D12_CPU_DESCRIPTOR_HANDLE cpuBase = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    cpuBase.ptr += static_cast<SIZE_T>(tSlot) * kDescriptorsPerFrame * mDescriptorSize;
    auto cpuAt = [&](uint32_t idx) noexcept { D3D12_CPU_DESCRIPTOR_HANDLE h = cpuBase; h.ptr += static_cast<SIZE_T>(idx) * mDescriptorSize; return h; };
    const DXGI_FORMAT transDepthFmt = ResolveDepthSrvFormat(arkeRes.depthtex0->GetDesc().Format);
    const DXGI_FORMAT opqDepthFmt   = ResolveDepthSrvFormat(opqD->GetDesc().Format);
    ID3D12Resource* chunkVerts = asManager.ChunkVerticesResource() ? asManager.ChunkVerticesResource() : dummyBuffer;
    ID3D12Resource* chunkIdx   = asManager.ChunkIndicesResource() ? asManager.ChunkIndicesResource() : dummyBuffer;
    ID3D12Resource* instMeta   = asManager.InstanceMetadataResource() ? asManager.InstanceMetadataResource() : dummyBuffer;
    ID3D12Resource* emitters   = asManager.EmissiveLightsResource() ? asManager.EmissiveLightsResource() : dummyBuffer;
    ID3D12Resource* treeBuf    = lightTreeBuffer ? lightTreeBuffer : dummyBuffer;
    CreateTex2DSRV(mDevice.Get(), arkeRes.colortex6, DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(0));
    CreateTex2DSRV(mDevice.Get(), arkeRes.colortex7, DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(1));
    CreateTex2DSRV(mDevice.Get(), opqD, opqDepthFmt, cpuAt(2));
    CreateTex2DSRV(mDevice.Get(), arkeRes.colortex4, DXGI_FORMAT_R16G16_FLOAT, cpuAt(3));
    CreateTex2DSRV(mDevice.Get(), arkeRes.depthtex0, transDepthFmt, cpuAt(4));
    CreateRawBufSRV(mDevice.Get(), chunkVerts, cpuAt(5));
    CreateRawBufSRV(mDevice.Get(), chunkIdx, cpuAt(6));
    CreateStructBufSRV(mDevice.Get(), instMeta, sizeof(abi::InstanceMetadata), cpuAt(7));
    CreateStructBufSRV(mDevice.Get(), emitters, sizeof(abi::EmissiveLight), cpuAt(8));
    CreateStructBufSRV(mDevice.Get(), dummyBuffer, sizeof(abi::DIReservoir), cpuAt(9));
    CreateTex2DSRV(mDevice.Get(), blockAtlas, blockAtlas->GetDesc().Format, cpuAt(10));
    CreateStructBufSRV(mDevice.Get(), treeBuf, sizeof(abi::LightTreeNode), cpuAt(11));
    CreateStructBufSRV(mDevice.Get(), top4GridBuffer ? top4GridBuffer : dummyBuffer, sizeof(uint32_t), cpuAt(12));
    CreateTex2DSRV(mDevice.Get(), mTexelSlotTex.Get(), DXGI_FORMAT_R32_UINT, cpuAt(13));
    CreateTex2DUAV(mDevice.Get(), arkeRes.colortex5, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(14));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R8_UNORM, cpuAt(15));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R16_FLOAT, cpuAt(16));
    CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::DIReservoir), cpuAt(17));
    CreateNullStructBufUAV(mDevice.Get(), sizeof(abi::IrradianceCacheEntry), cpuAt(18));
    CreateNullTex2DUAV(mDevice.Get(), DXGI_FORMAT_R32_UINT, cpuAt(19));
    CreateStructBufUAV(mDevice.Get(), mCacheTable.Get(), sizeof(abi::TexelCacheEntry), cpuAt(20));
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
    cmdList->Dispatch((arkeRes.outputWidth + 7u) / 8u, (arkeRes.outputHeight + 7u) / 8u, 1u);
}
} // namespace vanillart::dxr