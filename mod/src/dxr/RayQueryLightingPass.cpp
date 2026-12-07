#include "dxr/RayQueryLightingPass.h"
#include "hook/D3D12ArkeHook.h"
#include "dxr/EmitterMortonDXIL.h"
#include "dxr/EmitterSortDXIL.h"
#include "dxr/EmitterSortLocalDXIL.h"
#include "dxr/RayQueryLightingDXIL.h"
#include "dxr/LightTreeInitDXIL.h"
#include "dxr/LightTreeReduceDXIL.h"
#include "dxr/LightTreeTop4DXIL.h"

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
    default:
        return fmt;
    }
}

void CreateTexture2DSRV(
    ID3D12Device*               device,
    ID3D12Resource*             res,
    DXGI_FORMAT                 format,
    D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle
) {
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format                        = format;
    srv.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping       = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MostDetailedMip     = 0;
    srv.Texture2D.MipLevels           = 1;
    srv.Texture2D.PlaneSlice          = 0;
    srv.Texture2D.ResourceMinLODClamp = 0.0f;
    device->CreateShaderResourceView(res, &srv, cpuHandle);
}

void CreateRawBufferSRV(
    ID3D12Device*               device,
    ID3D12Resource*             res,
    D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle
) {
    const uint64_t byteSize = res->GetDesc().Width;
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format                     = DXGI_FORMAT_R32_TYPELESS;
    srv.ViewDimension              = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping    = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Buffer.FirstElement        = 0;
    srv.Buffer.NumElements         = static_cast<UINT>(std::max<uint64_t>(byteSize / 4ull, 1ull));
    srv.Buffer.StructureByteStride = 0;
    srv.Buffer.Flags               = D3D12_BUFFER_SRV_FLAG_RAW;
    device->CreateShaderResourceView(res, &srv, cpuHandle);
}

void CreateStructuredBufferSRV(
    ID3D12Device*               device,
    ID3D12Resource*             res,
    uint32_t                    strideBytes,
    D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle
) {
    const uint64_t byteSize = res->GetDesc().Width;
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format                     = DXGI_FORMAT_UNKNOWN;
    srv.ViewDimension              = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping    = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Buffer.FirstElement        = 0;
    srv.Buffer.NumElements         = static_cast<UINT>(std::max<uint64_t>(byteSize / strideBytes, 1ull));
    srv.Buffer.StructureByteStride = strideBytes;
    srv.Buffer.Flags               = D3D12_BUFFER_SRV_FLAG_NONE;
    device->CreateShaderResourceView(res, &srv, cpuHandle);
}

void CreateTexture2DUAV(
    ID3D12Device*               device,
    ID3D12Resource*             res,
    DXGI_FORMAT                 format,
    D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle
) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format               = format;
    uav.ViewDimension        = D3D12_UAV_DIMENSION_TEXTURE2D;
    uav.Texture2D.MipSlice   = 0;
    uav.Texture2D.PlaneSlice = 0;
    device->CreateUnorderedAccessView(res, nullptr, &uav, cpuHandle);
}

void CreateStructuredBufferUAV(
    ID3D12Device*               device,
    ID3D12Resource*             res,
    uint32_t                    strideBytes,
    D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle
) {
    const uint64_t byteSize = res->GetDesc().Width;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format                      = DXGI_FORMAT_UNKNOWN;
    uav.ViewDimension               = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.FirstElement         = 0;
    uav.Buffer.NumElements          = static_cast<UINT>(std::max<uint64_t>(byteSize / strideBytes, 1ull));
    uav.Buffer.StructureByteStride  = strideBytes;
    uav.Buffer.CounterOffsetInBytes = 0;
    uav.Buffer.Flags                = D3D12_BUFFER_UAV_FLAG_NONE;
    device->CreateUnorderedAccessView(res, nullptr, &uav, cpuHandle);
}

} // namespace

bool RayQueryLightingPass::Initialize(ID3D12Device* device) {
    if (device == nullptr) {
        return false;
    }

    Shutdown();
    mDevice = device;

    // 1. Root Signature (CONTRACT.md §4.1: b0, t0, t1..t11, u0..u3, static samplers s0..s1)
    D3D12_DESCRIPTOR_RANGE srvRange{};
    srvRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors                    = kSrvCount;
    srvRange.BaseShaderRegister                = 1; // t1..t11
    srvRange.RegisterSpace                     = 0;
    srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_DESCRIPTOR_RANGE uavRange{};
    uavRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors                    = kUavCount;
    uavRange.BaseShaderRegister                = 0; // u0..u3
    uavRange.RegisterSpace                     = 0;
    uavRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_ROOT_PARAMETER params[4]{};
    // Param 0: Root CBV b0
    params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].Descriptor.RegisterSpace  = 0;
    params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    // Param 1: Root SRV t0 (RaytracingAccelerationStructure)
    params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].Descriptor.ShaderRegister = 0;
    params[1].Descriptor.RegisterSpace  = 0;
    params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    // Param 2: SRV table t1..t10
    params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 1;
    params[2].DescriptorTable.pDescriptorRanges   = &srvRange;
    params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    // Param 3: UAV table u0..u4
    params[3].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[3].DescriptorTable.NumDescriptorRanges = 1;
    params[3].DescriptorTable.pDescriptorRanges   = &uavRange;
    params[3].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    // s0: POINT_CLAMP
    samplers[0].Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samplers[0].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].ComparisonFunc   = D3D12_COMPARISON_FUNC_NEVER;
    samplers[0].MaxLOD           = D3D12_FLOAT32_MAX;
    samplers[0].ShaderRegister   = 0;
    samplers[0].RegisterSpace    = 0;
    samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // s1: LINEAR_CLAMP
    samplers[1]                  = samplers[0];
    samplers[1].Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[1].ShaderRegister   = 1;

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters     = static_cast<UINT>(std::size(params));
    rsDesc.pParameters       = params;
    rsDesc.NumStaticSamplers = static_cast<UINT>(std::size(samplers));
    rsDesc.pStaticSamplers   = samplers;
    rsDesc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    Microsoft::WRL::ComPtr<ID3DBlob> rsBlob;
    Microsoft::WRL::ComPtr<ID3DBlob> errBlob;
    if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &rsBlob, &errBlob)) ||
        FAILED(mDevice->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&mRootSignature)))) {
        Shutdown();
        return false;
    }

    // 2. Compute Pipeline State (cs_6_5 DXIL embedded from dxc)
    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature = mRootSignature.Get();
    psoDesc.CS             = D3D12_SHADER_BYTECODE{ kRayQueryLightingDXIL, sizeof(kRayQueryLightingDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&mPipelineState)))) {
        Shutdown();
        return false;
    }

    // 3. Shader-visible descriptor heap ring
    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = kFrameSlots * kDescriptorsPerFrame;
    heapDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(mDevice->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mDescriptorHeap)))) {
        Shutdown();
        return false;
    }
    mDescriptorSize = mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // 4. Upload CBV ring + dummy fallback SRV resources
    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC cbDesc{};
    cbDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    cbDesc.Width            = static_cast<uint64_t>(kFrameSlots) * kCbSlotBytes;
    cbDesc.Height           = 1;
    cbDesc.DepthOrArraySize = 1;
    cbDesc.MipLevels        = 1;
    cbDesc.SampleDesc.Count = 1;
    cbDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    D3D12_RESOURCE_DESC dummyBufDesc = cbDesc;
    dummyBufDesc.Width               = 256;

    D3D12_RESOURCE_DESC atlasDesc{};
    atlasDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    atlasDesc.Width            = 1;
    atlasDesc.Height           = 1;
    atlasDesc.DepthOrArraySize = 1;
    atlasDesc.MipLevels        = 1;
    atlasDesc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    atlasDesc.SampleDesc.Count = 1;
    atlasDesc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    const bool resOk =
        SUCCEEDED(mDevice->CreateCommittedResource(
            &uploadHeap, D3D12_HEAP_FLAG_NONE, &cbDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mFrameConstantsUpload))) &&
        SUCCEEDED(mDevice->CreateCommittedResource(
            &defaultHeap, D3D12_HEAP_FLAG_NONE, &dummyBufDesc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&mDummyBuffer))) &&
        SUCCEEDED(mDevice->CreateCommittedResource(
            &defaultHeap, D3D12_HEAP_FLAG_NONE, &atlasDesc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&mFallbackAtlas)));

    if (!resOk) {
        Shutdown();
        return false;
    }

    const D3D12_RANGE emptyRead{ 0, 0 };
    if (FAILED(mFrameConstantsUpload->Map(0, &emptyRead, reinterpret_cast<void**>(&mMappedFrameConstants)))) {
        Shutdown();
        return false;
    }

    mSlotCursor  = 0u;
    // GPU Light Tree buffer: 32,768 nodes x 32 bytes = 1 MB
    D3D12_RESOURCE_DESC treeDesc{};
    treeDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    treeDesc.Width            = 32768ull * sizeof(abi::LightTreeNode);
    treeDesc.Height           = 1;
    treeDesc.DepthOrArraySize = 1;
    treeDesc.MipLevels        = 1;
    treeDesc.Format           = DXGI_FORMAT_UNKNOWN;
    treeDesc.SampleDesc.Count = 1;
    treeDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    treeDesc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_HEAP_PROPERTIES treeHeap{};
    treeHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(mDevice->CreateCommittedResource(
            &treeHeap, D3D12_HEAP_FLAG_NONE, &treeDesc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
            IID_PPV_ARGS(&mLightTreeBuffer)))) {
        return false;
    }

    D3D12_ROOT_PARAMETER treeParams[6]{};
    treeParams[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    treeParams[0].Constants.ShaderRegister  = 0;
    treeParams[0].Constants.Num32BitValues  = 12;
    treeParams[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
    treeParams[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
    treeParams[1].Descriptor.ShaderRegister = 0;
    treeParams[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
    treeParams[2].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
    treeParams[2].Descriptor.ShaderRegister = 1;
    treeParams[2].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
    treeParams[3].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_UAV;
    treeParams[3].Descriptor.ShaderRegister = 0;
    treeParams[3].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
    treeParams[4].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_UAV;
    treeParams[4].Descriptor.ShaderRegister = 1;
    treeParams[4].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
    treeParams[5].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
    treeParams[5].Descriptor.ShaderRegister = 2; // g_SceneTLAS for visibility-pruned light grid
    treeParams[5].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC treeRsDesc{};
    treeRsDesc.NumParameters = 6;
    treeRsDesc.pParameters   = treeParams;
    Microsoft::WRL::ComPtr<ID3DBlob> treeSigBlob, treeErrBlob;
    if (FAILED(D3D12SerializeRootSignature(&treeRsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &treeSigBlob, &treeErrBlob)) ||
        FAILED(mDevice->CreateRootSignature(0, treeSigBlob->GetBufferPointer(), treeSigBlob->GetBufferSize(), IID_PPV_ARGS(&mTreeBuildRootSig)))) {
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC initPsoDesc{};
    initPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    initPsoDesc.CS             = { kLightTreeInitDXIL, sizeof(kLightTreeInitDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&initPsoDesc, IID_PPV_ARGS(&mTreeInitPSO)))) {
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC redPsoDesc{};
    redPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    redPsoDesc.CS             = { kLightTreeReduceDXIL, sizeof(kLightTreeReduceDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&redPsoDesc, IID_PPV_ARGS(&mTreeReducePSO)))) {
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC top4PsoDesc{};
    top4PsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    top4PsoDesc.CS             = { kLightTreeTop4DXIL, sizeof(kLightTreeTop4DXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&top4PsoDesc, IID_PPV_ARGS(&mTop4GridPSO)))) {
        return false;
    }

    D3D12_RESOURCE_DESC top4Desc = treeDesc;
    top4Desc.Width = 32768ull * 1024ull;
    if (FAILED(mDevice->CreateCommittedResource(
            &treeHeap, D3D12_HEAP_FLAG_NONE, &top4Desc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
            IID_PPV_ARGS(&mTop4GridBuffer)))) {
        return false;
    }
    mTop4GridValid = false;

    // Stage B0: GPU Emitter Morton Codes + Bitonic Sort (2^14 entries, 128 KB)
    D3D12_RESOURCE_DESC sortDesc{};
    sortDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    sortDesc.Width            = static_cast<uint64_t>(abi::kEmitterSortCapacity) * sizeof(abi::EmitterSortKey);
    sortDesc.Height           = 1;
    sortDesc.DepthOrArraySize = 1;
    sortDesc.MipLevels        = 1;
    sortDesc.Format           = DXGI_FORMAT_UNKNOWN;
    sortDesc.SampleDesc.Count = 1;
    sortDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    sortDesc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(mDevice->CreateCommittedResource(
            &treeHeap, D3D12_HEAP_FLAG_NONE, &sortDesc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
            IID_PPV_ARGS(&mEmitterSortKeysBuffer)))) {
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC mortonPsoDesc{};
    mortonPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    mortonPsoDesc.CS             = { kEmitterMortonDXIL, sizeof(kEmitterMortonDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&mortonPsoDesc, IID_PPV_ARGS(&mEmitterMortonPSO)))) {
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC sortPsoDesc{};
    sortPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    sortPsoDesc.CS             = { kEmitterSortDXIL, sizeof(kEmitterSortDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&sortPsoDesc, IID_PPV_ARGS(&mEmitterSortPSO)))) {
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC sortLocalPsoDesc{};
    sortLocalPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    sortLocalPsoDesc.CS             = { kEmitterSortLocalDXIL, sizeof(kEmitterSortLocalDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&sortLocalPsoDesc, IID_PPV_ARGS(&mEmitterSortLocalPSO)))) {
        return false;
    }

    mTexelCache.Initialize(mDevice.Get());
    mLastSortedEmissiveGen = UINT64_MAX;
    mLastSortCamCell[0] = mLastSortCamCell[1] = mLastSortCamCell[2] = INT32_MIN;

    // 16x16 World-Space Texel Irradiance Cache: 524,288 entries x 32 bytes = 16 MB VRAM
    D3D12_RESOURCE_DESC cacheDesc = treeDesc;
    cacheDesc.Width = 524288ull * sizeof(abi::IrradianceCacheEntry);
    if (FAILED(mDevice->CreateCommittedResource(
            &treeHeap, D3D12_HEAP_FLAG_NONE, &cacheDesc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
            IID_PPV_ARGS(&mIrradianceCacheBuffer)))) {
        return false;
    }

    mInitialized = true;
    return true;
}

void RayQueryLightingPass::Shutdown() noexcept {
    if (mFrameConstantsUpload && mMappedFrameConstants != nullptr) {
        mFrameConstantsUpload->Unmap(0, nullptr);
        mMappedFrameConstants = nullptr;
    }
    mFallbackAtlas.Reset();
    mTexelCache.Shutdown();
    mEmitterSortLocalPSO.Reset();
    mEmitterSortPSO.Reset();
    mEmitterMortonPSO.Reset();
    mEmitterSortKeysBuffer.Reset();
    mTop4GridPSO.Reset();
    mTreeReducePSO.Reset();
    mTreeInitPSO.Reset();
    mTreeBuildRootSig.Reset();
    mIrradianceCacheBuffer.Reset();
    mTop4GridBuffer.Reset();
    mTop4GridValid = false;
    mLightTreeBuffer.Reset();
    mDummyBuffer.Reset();
    mFrameConstantsUpload.Reset();
    mDescriptorHeap.Reset();
    mPipelineState.Reset();
    mRootSignature.Reset();
    mDevice.Reset();
    mBlockAtlasOverride = nullptr;
    mDescriptorSize     = 0u;
    mSlotCursor         = 0u;
    mInitialized        = false;
}

void RayQueryLightingPass::Dispatch(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::ArkeFrameResources&      arkeRes,
    const hook::ResourceStateTracker&   stateTracker,
    const AccelerationStructureManager& asManager,
    const camera::CameraHistoryTracker& camera,
    const camera::JitterSample&         jitter,
    uint32_t                            frameIndex
) {
    if (!mInitialized || cmdList == nullptr || !arkeRes.IsComplete() || !asManager.IsDXRSupported()) {
        return;
    }

    ID3D12Resource* tlas = asManager.TLASResource();
    if (tlas == nullptr) {
        return;
    }

    const uint32_t slot = mSlotCursor;
    mSlotCursor         = (mSlotCursor + 1u) % kFrameSlots;

    // 1. Upload FrameConstants (v2.1) into current ring CBV slot
    abi::FrameConstants fc{};
    camera.FillFrameConstants(
        fc, jitter, frameIndex,
        arkeRes.renderWidth, arkeRes.renderHeight,
        arkeRes.outputWidth, arkeRes.outputHeight,
        asManager.ActiveEmissiveLightCount()
    );
    fc.flags               |= abi::kFeatureFlagLightGrid;
    fc.lightGridCellSize    = asManager.LightGridCellSize();
    const int32_t* lgOrg    = asManager.LightGridOrigin();
    fc.lightGridOrigin[0]   = lgOrg ? lgOrg[0] : 0;
    fc.lightGridOrigin[1]   = lgOrg ? lgOrg[1] : 0;
    fc.lightGridOrigin[2]   = lgOrg ? lgOrg[2] : 0;
    fc.lightGridIndexCount  = asManager.LightGridIndexCount();
    fc.lightGridDims[0]     = 16u;
    fc.lightGridDims[1]     = 16u;
    fc.lightGridDims[2]     = 16u;
    fc._pad0                = 0u;

    const float cdx = fc.cameraPos[0] - fc.prevCameraPos[0];
    const float cdy = fc.cameraPos[1] - fc.prevCameraPos[1];
    const float cdz = fc.cameraPos[2] - fc.prevCameraPos[2];
    const bool  teleported = (cdx * cdx + cdy * cdy + cdz * cdz) > 256.0f;
    if (frameIndex == 0u ||
        arkeRes.renderWidth != mPrevRenderWidth ||
        arkeRes.renderHeight != mPrevRenderHeight ||
        teleported) {
        fc.flags |= abi::kFeatureFlagResetReservoirs;
    }
    mPrevRenderWidth  = arkeRes.renderWidth;
    mPrevRenderHeight = arkeRes.renderHeight;

    const uint64_t cbOffset = static_cast<uint64_t>(slot) * kCbSlotBytes;
    std::memcpy(mMappedFrameConstants + cbOffset, &fc, sizeof(fc));

    // 2. Populate SRV (t1..t13) and UAV (u0..u3) descriptors in current ring slice
    D3D12_CPU_DESCRIPTOR_HANDLE cpuBase = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    cpuBase.ptr += static_cast<SIZE_T>(slot) * kDescriptorsPerFrame * mDescriptorSize;

    auto cpuAt = [&](uint32_t idx) noexcept -> D3D12_CPU_DESCRIPTOR_HANDLE {
        D3D12_CPU_DESCRIPTOR_HANDLE h = cpuBase;
        h.ptr += static_cast<SIZE_T>(idx) * mDescriptorSize;
        return h;
    };

    const DXGI_FORMAT depthSrvFmt = ResolveDepthSrvFormat(arkeRes.depthtex0->GetDesc().Format);
    ID3D12Resource* chunkVerts = asManager.ChunkVerticesResource() ? asManager.ChunkVerticesResource() : mDummyBuffer.Get();
    ID3D12Resource* chunkIdx   = asManager.ChunkIndicesResource() ? asManager.ChunkIndicesResource() : mDummyBuffer.Get();
    ID3D12Resource* instMeta   = asManager.InstanceMetadataResource() ? asManager.InstanceMetadataResource() : mDummyBuffer.Get();
    ID3D12Resource* emitters   = asManager.EmissiveLightsResource() ? asManager.EmissiveLightsResource() : mDummyBuffer.Get();
    ID3D12Resource* prevRes    = stateTracker.PrevReservoirBuffer() ? stateTracker.PrevReservoirBuffer() : mDummyBuffer.Get();
    ID3D12Resource* currRes    = stateTracker.CurrReservoirBuffer() ? stateTracker.CurrReservoirBuffer() : mDummyBuffer.Get();
    ID3D12Resource* atlas      = mBlockAtlasOverride ? mBlockAtlasOverride : mFallbackAtlas.Get();
    ID3D12Resource* lgCells    = asManager.LightGridCellsResource() ? asManager.LightGridCellsResource() : mDummyBuffer.Get();
    (void)lgCells;
    ID3D12Resource* lgIndices  = asManager.LightGridIndicesResource() ? asManager.LightGridIndicesResource() : mDummyBuffer.Get();

    // SRVs t1..t13 -> descriptor slots 0..12
    CreateTexture2DSRV(mDevice.Get(), arkeRes.colortex1, DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(0));
    CreateTexture2DSRV(mDevice.Get(), arkeRes.colortex2, DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(1));
    CreateTexture2DSRV(mDevice.Get(), arkeRes.colortex3, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(2));
    CreateTexture2DSRV(mDevice.Get(), arkeRes.colortex4, DXGI_FORMAT_R16G16_FLOAT, cpuAt(3));
    CreateTexture2DSRV(mDevice.Get(), arkeRes.depthtex0, depthSrvFmt, cpuAt(4));
    CreateRawBufferSRV(mDevice.Get(), chunkVerts, cpuAt(5));
    CreateRawBufferSRV(mDevice.Get(), chunkIdx, cpuAt(6));
    CreateStructuredBufferSRV(mDevice.Get(), instMeta, sizeof(abi::InstanceMetadata), cpuAt(7));
    CreateStructuredBufferSRV(mDevice.Get(), emitters, sizeof(abi::EmissiveLight), cpuAt(8));
    CreateStructuredBufferSRV(mDevice.Get(), prevRes, sizeof(abi::DIReservoir), cpuAt(9));
    CreateTexture2DSRV(mDevice.Get(), atlas, atlas->GetDesc().Format, cpuAt(10));
    CreateStructuredBufferSRV(mDevice.Get(), mLightTreeBuffer ? mLightTreeBuffer.Get() : mDummyBuffer.Get(), sizeof(abi::LightTreeNode), cpuAt(11));
    CreateStructuredBufferSRV(mDevice.Get(), lgIndices, sizeof(uint32_t), cpuAt(12));

    // UAVs u0..u3 -> descriptor slots 13..16
    CreateTexture2DUAV(mDevice.Get(), arkeRes.colortex0, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(13));
    CreateTexture2DUAV(mDevice.Get(), stateTracker.RoughnessResource(), DXGI_FORMAT_R8_UNORM, cpuAt(14));
    CreateTexture2DUAV(mDevice.Get(), stateTracker.SpecHitDistResource(), DXGI_FORMAT_R16_FLOAT, cpuAt(15));
    CreateStructuredBufferUAV(mDevice.Get(), currRes, sizeof(abi::DIReservoir), cpuAt(16));
    CreateStructuredBufferUAV(mDevice.Get(), mIrradianceCacheBuffer ? mIrradianceCacheBuffer.Get() : mDummyBuffer.Get(), sizeof(abi::IrradianceCacheEntry), cpuAt(17));

    // 2.5. Stage B0: GPU Emitter Morton Codes + Bitonic Sort (2^14) + Implicit Binary Light Tree
    // Runs ONLY when the emitter set or 16-block camera cell changed.
    if (mLightTreeBuffer && mEmitterSortKeysBuffer && mEmitterMortonPSO && mEmitterSortPSO &&
        mTreeInitPSO && mTreeReducePSO && emitters != mDummyBuffer.Get()) {
        const float*   camPos    = camera.CameraPos();
        const int32_t  camCell[3] = {
            static_cast<int32_t>(std::floor(camPos[0] / 16.0f)),
            static_cast<int32_t>(std::floor(camPos[1] / 16.0f)),
            static_cast<int32_t>(std::floor(camPos[2] / 16.0f))
        };
        static uint64_t sLastGridEmissiveGen = UINT64_MAX;
        static uint64_t sLastGridTlasGeoGen  = UINT64_MAX;
        static uint32_t sLastGridFrame       = 0u;
        static uint32_t sLastTreeFrame       = 0u;
        if (mLastSortedEmissiveGen == UINT64_MAX) {
            sLastGridEmissiveGen = UINT64_MAX;
            sLastGridTlasGeoGen  = UINT64_MAX;
            sLastGridFrame       = frameIndex;
            sLastTreeFrame       = frameIndex;
        }
        const uint64_t emGen      = asManager.EmissiveGeneration();
        const uint64_t tlasGeoGen = asManager.TlasGeometryGeneration();
        auto cellDist = [](int32_t a, int32_t b) noexcept { return (a >= b) ? (a - b) : (b - a); };
        const bool camCellMoved = (mLastSortCamCell[0] == INT32_MIN) || (cellDist(camCell[0], mLastSortCamCell[0]) >= 3) || (cellDist(camCell[1], mLastSortCamCell[1]) >= 3) || (cellDist(camCell[2], mLastSortCamCell[2]) >= 3);
        if (camCellMoved) {
            mLastSortCamCell[0] = camCell[0];
            mLastSortCamCell[1] = camCell[1];
            mLastSortCamCell[2] = camCell[2];
            mTop4GridOrigin[0]  = camCell[0] * 16 - 128;
            mTop4GridOrigin[1]  = camCell[1] * 16 - 128;
            mTop4GridOrigin[2]  = camCell[2] * 16 - 128;
        }
        const bool gridGeoCooldownOk = (sLastGridTlasGeoGen == UINT64_MAX) || (frameIndex < sLastGridFrame) || ((frameIndex - sLastGridFrame) >= 15u);
        const bool needGrid       = (emGen != sLastGridEmissiveGen) || camCellMoved || !mTop4GridValid || (tlasGeoGen != sLastGridTlasGeoGen && gridGeoCooldownOk);
        const bool treeCooldownOk = (mLastSortedEmissiveGen == UINT64_MAX) || (frameIndex < sLastTreeFrame) || ((frameIndex - sLastTreeFrame) >= 8u);
        const bool needTree       = camCellMoved || (emGen != mLastSortedEmissiveGen && treeCooldownOk);
        const uint32_t maxLights  = asManager.ActiveEmissiveLightCount();
        const uint32_t sortedCount = abi::kEmitterSortCapacity;

        if (needTree) {
            mLastSortedEmissiveGen = emGen;
            sLastTreeFrame         = frameIndex;
            auto floatBits = [](float f) noexcept -> uint32_t {
                uint32_t u = 0u;
                std::memcpy(&u, &f, sizeof(u));
                return u;
            };

            cmdList->SetComputeRootSignature(mTreeBuildRootSig.Get());
            cmdList->SetComputeRootShaderResourceView(1, emitters->GetGPUVirtualAddress());
            cmdList->SetComputeRootUnorderedAccessView(3, mEmitterSortKeysBuffer->GetGPUVirtualAddress());

            uint32_t sortCB[8] = {
                maxLights, 0u, 0u, 0u,
                floatBits(static_cast<float>(mLastSortCamCell[0] * 16)),
                floatBits(static_cast<float>(mLastSortCamCell[1] * 16)),
                floatBits(static_cast<float>(mLastSortCamCell[2] * 16)),
                floatBits(256.0f)
            };
            cmdList->SetPipelineState(mEmitterMortonPSO.Get());
            cmdList->SetComputeRoot32BitConstants(0, 8, sortCB, 0);
            cmdList->Dispatch(64u, 1u, 1u);

            D3D12_RESOURCE_BARRIER uavSort{};
            uavSort.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uavSort.UAV.pResource = mEmitterSortKeysBuffer.Get();
            cmdList->ResourceBarrier(1, &uavSort);

            // Groupshared local bitonic sort collapses 105 dispatches + barriers into 21
            cmdList->SetPipelineState(mEmitterSortLocalPSO.Get());
            sortCB[1] = 0u;
            sortCB[2] = 0u;
            cmdList->SetComputeRoot32BitConstants(0, 8, sortCB, 0);
            cmdList->Dispatch(32u, 1u, 1u);
            cmdList->ResourceBarrier(1, &uavSort);

            for (uint32_t k = 1024u; k <= abi::kEmitterSortCapacity; k <<= 1u) {
                cmdList->SetPipelineState(mEmitterSortPSO.Get());
                for (uint32_t j = k >> 1u; j >= 512u; j >>= 1u) {
                    sortCB[1] = k;
                    sortCB[2] = j;
                    cmdList->SetComputeRoot32BitConstants(0, 8, sortCB, 0);
                    cmdList->Dispatch(32u, 1u, 1u);
                    cmdList->ResourceBarrier(1, &uavSort);
                }
                cmdList->SetPipelineState(mEmitterSortLocalPSO.Get());
                sortCB[1] = k;
                sortCB[2] = 256u;
                cmdList->SetComputeRoot32BitConstants(0, 8, sortCB, 0);
                cmdList->Dispatch(32u, 1u, 1u);
                cmdList->ResourceBarrier(1, &uavSort);
            }

            D3D12_RESOURCE_BARRIER bTree[2]{};
            bTree[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bTree[0].Transition.pResource   = mEmitterSortKeysBuffer.Get();
            bTree[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            bTree[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            bTree[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            bTree[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bTree[1].Transition.pResource   = mLightTreeBuffer.Get();
            bTree[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            bTree[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            bTree[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            cmdList->ResourceBarrier(2, bTree);

            cmdList->SetComputeRootShaderResourceView(2, mEmitterSortKeysBuffer->GetGPUVirtualAddress());
            cmdList->SetComputeRootUnorderedAccessView(3, mLightTreeBuffer->GetGPUVirtualAddress());

            uint32_t initCB[8] = { sortedCount, 16384u, 16384u, maxLights, 0u, 0u, 0u, 0u };
            cmdList->SetPipelineState(mTreeInitPSO.Get());
            cmdList->SetComputeRoot32BitConstants(0, 8, initCB, 0);
            cmdList->Dispatch(64u, 1u, 1u);

            D3D12_RESOURCE_BARRIER uavTree{};
            uavTree.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uavTree.UAV.pResource = mLightTreeBuffer.Get();
            cmdList->ResourceBarrier(1, &uavTree);

            cmdList->SetPipelineState(mTreeReducePSO.Get());
            for (uint32_t levelStart = 8192u; levelStart >= 1u; levelStart >>= 1u) {
                uint32_t redCB[8] = { sortedCount, levelStart, levelStart, maxLights, 0u, 0u, 0u, 0u };
                cmdList->SetComputeRoot32BitConstants(0, 8, redCB, 0);
                cmdList->Dispatch((levelStart + 255u) / 256u, 1u, 1u);
                cmdList->ResourceBarrier(1, &uavTree);
            }

            std::swap(bTree[0].Transition.StateBefore, bTree[0].Transition.StateAfter);
            std::swap(bTree[1].Transition.StateBefore, bTree[1].Transition.StateAfter);
            cmdList->ResourceBarrier(2, bTree);
        }

        if (needGrid && mTop4GridBuffer && mTop4GridPSO) {
            sLastGridEmissiveGen = emGen;
            sLastGridTlasGeoGen  = tlasGeoGen;
            sLastGridFrame       = frameIndex;
            auto floatBitsGrid = [](float f) noexcept -> uint32_t {
                uint32_t u = 0u;
                std::memcpy(&u, &f, sizeof(u));
                return u;
            };
            if (!needTree) {
                cmdList->SetComputeRootSignature(mTreeBuildRootSig.Get());
                cmdList->SetComputeRootShaderResourceView(1, emitters->GetGPUVirtualAddress());
            }
            const bool hasRealTlas = (tlas != nullptr && asManager.ActiveTlasInstanceCount() > 0u);
            if (hasRealTlas) {
                cmdList->SetComputeRootShaderResourceView(5, tlas->GetGPUVirtualAddress());
            }
            D3D12_RESOURCE_BARRIER bTop4{};
            bTop4.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bTop4.Transition.pResource   = mTop4GridBuffer.Get();
            bTop4.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            bTop4.Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            bTop4.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            cmdList->ResourceBarrier(1, &bTop4);

            uint32_t top4CB[12] = {
                sortedCount, 0u, 0u, maxLights,
                static_cast<uint32_t>(mTop4GridOrigin[0]),
                static_cast<uint32_t>(mTop4GridOrigin[1]),
                static_cast<uint32_t>(mTop4GridOrigin[2]),
                hasRealTlas ? 1u : 0u,
                floatBitsGrid(camPos[0]),
                floatBitsGrid(camPos[1]),
                floatBitsGrid(camPos[2]),
                0u
            };
            cmdList->SetComputeRootUnorderedAccessView(4, mTop4GridBuffer->GetGPUVirtualAddress());
            cmdList->SetPipelineState(mTop4GridPSO.Get());
            cmdList->SetComputeRoot32BitConstants(0, 12, top4CB, 0);
            cmdList->Dispatch(32768u / 64u, 1u, 1u);

            if (maxLights > 0u) {
                const uint32_t emGroups = (std::min<uint32_t>(maxLights, 65536u) + 63u) / 64u;
                D3D12_RESOURCE_BARRIER uavGrid{};
                uavGrid.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                uavGrid.UAV.pResource = mTop4GridBuffer.Get();
                for (uint32_t pass = 1u; pass <= 8u; ++pass) {
                    cmdList->ResourceBarrier(1, &uavGrid);
                    top4CB[1] = pass;
                    cmdList->SetComputeRoot32BitConstants(0, 12, top4CB, 0);
                    cmdList->Dispatch(emGroups, 1u, 1u);
                }
            }

            std::swap(bTop4.Transition.StateBefore, bTop4.Transition.StateAfter);
            cmdList->ResourceBarrier(1, &bTop4);
            mTop4GridValid = true;
        }
    }

    // 2.75. Stage B1-B4: M3a World-Space Texel Irradiance Cache (flag-gated alongside legacy ReSTIR)
    if (mUseTexelCache && mTexelCache.IsReady()) {
        const auto tuning = hook::D3D12ArkeHook::GetLiveTuning();
        abi::TexelCacheParams tcParams{};
        tcParams.flags = abi::kTexelCacheFlagLodEnabled |
                         (tuning.bayerCrush    ? abi::kTexelCacheFlagBayerBlend    : 0u) |
                         (tuning.distanceFog   ? abi::kTexelCacheFlagDistFog       : 0u) |
                         (tuning.groundFog     ? abi::kTexelCacheFlagGroundFog     : 0u) |
                         (tuning.tintedShadows ? abi::kTexelCacheFlagTintedShadows : 0u) |
                         ((tuning.skySteps >= 2.0f) ? abi::kTexelCacheFlagSteppedSky : 0u);
        tcParams.bayerLevels       = tuning.bayerLevels;
        tcParams.shadowSoftness    = tuning.shadowSoftness;
        tcParams.blocklightTint[0] = tuning.blocklightR;
        tcParams.blocklightTint[1] = tuning.blocklightG;
        tcParams.blocklightTint[2] = tuning.blocklightB;
        tcParams.blocklightTint[3] = tuning.blocklightBrightness;
        for (uint32_t g = 0u; g < 6u; ++g) tcParams.blocklightGroupScale[g] = tuning.groupScale[g];
        tcParams.blocklightGroupScale[6] = tuning.sunBrightness;
        tcParams.blocklightGroupScale[7] = tuning.moonBrightness;
        tcParams.skyCloudParams[0] = tuning.skySteps;
        tcParams.skyCloudParams[1] = tuning.sunsetWarmth;
        tcParams.skyCloudParams[2] = tuning.skyDitherSize;
        tcParams.skyCloudParams[3] = tuning.cloudSss;
        tcParams.fogParams[0]      = tuning.distFogStart;
        tcParams.fogParams[1]      = tuning.distFogDensity;
        tcParams.fogParams[2]      = tuning.groundFogStart;
        tcParams.fogParams[3]      = tuning.groundFogDensity;
        tcParams.materialParams[0] = tuning.waterClarity;
        tcParams.materialParams[1] = tuning.waterReflectivity;
        tcParams.materialParams[2] = tuning.glassOpacity;
        tcParams.materialParams[3] = tuning.giBounceStrength;
        tcParams.srMode            = static_cast<uint32_t>(abi::SrMode::Dlaa);

        const float* curSun = fc.sunDir;
        const float curSunLum = fc.sunRadiance[0] * 0.2126f + fc.sunRadiance[1] * 0.7152f + fc.sunRadiance[2] * 0.0722f;
        const float curSunEl  = fc.sunRadiance[3];
        static float sPrevSunLum = -1.0f;
        static float sPrevSunEl  = 0.0f;
        if (mHasPrevSunDir) {
            const float d = mPrevSunDir[0] * curSun[0] + mPrevSunDir[1] * curSun[1] + mPrevSunDir[2] * curSun[2];
            const float lumDiff = (curSunLum > sPrevSunLum) ? (curSunLum - sPrevSunLum) : (sPrevSunLum - curSunLum);
            const float lumThr  = (0.10f * sPrevSunLum > 0.08f) ? (0.10f * sPrevSunLum) : 0.08f;
            const bool  elFlip  = (sPrevSunLum >= 0.0f) && ((sPrevSunEl < 0.0f) != (curSunEl < 0.0f));
            const bool  lumJump = (sPrevSunLum >= 0.0f) && (lumDiff > lumThr);
            if (d < 0.9996f || elFlip || lumJump) tcParams.flags |= abi::kTexelCacheFlagSunChanged;
        }
        mPrevSunDir[0] = curSun[0]; mPrevSunDir[1] = curSun[1]; mPrevSunDir[2] = curSun[2]; mHasPrevSunDir = true;
        sPrevSunLum = curSunLum; sPrevSunEl = curSunEl;
        tcParams.dirtyAabbCount = const_cast<AccelerationStructureManager&>(asManager).DrainDirtyAabbs(tcParams.dirtyAabbs, 16u);

        if (mTop4GridValid && mTop4GridBuffer) {
            fc.lightGridCellSize   = 8u;
            fc.lightGridOrigin[0]  = mTop4GridOrigin[0];
            fc.lightGridOrigin[1]  = mTop4GridOrigin[1];
            fc.lightGridOrigin[2]  = mTop4GridOrigin[2];
            fc.lightGridDims[0]    = 32u;
            fc.lightGridDims[1]    = 32u;
            fc.lightGridDims[2]    = 32u;
            fc.lightGridIndexCount = 32768u;
            std::memcpy(mMappedFrameConstants + cbOffset, &fc, sizeof(fc));
        } else {
            fc.lightGridIndexCount = 0u;
            std::memcpy(mMappedFrameConstants + cbOffset, &fc, sizeof(fc));
        }
        mLastAsManager           = &asManager;
        mLastFrameConstantsGpuVa = mFrameConstantsUpload->GetGPUVirtualAddress() + cbOffset;
        mTexelCache.Dispatch(
            cmdList, arkeRes, asManager,
            mLightTreeBuffer.Get(), mTop4GridValid ? mTop4GridBuffer.Get() : nullptr, atlas, mDummyBuffer.Get(),
            stateTracker.RoughnessResource(), stateTracker.SpecHitDistResource(),
            prevRes, currRes,
            mFrameConstantsUpload->GetGPUVirtualAddress() + cbOffset,
            tcParams
        );
        return;
    }

    // 3. Legacy ReSTIR/RR A/B path (kept behind mUseTexelCache until P5)
    ID3D12DescriptorHeap* heaps[] = { mDescriptorHeap.Get() };
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(mRootSignature.Get());
    cmdList->SetPipelineState(mPipelineState.Get());

    D3D12_GPU_DESCRIPTOR_HANDLE gpuBase = mDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
    gpuBase.ptr += static_cast<UINT64>(slot) * kDescriptorsPerFrame * mDescriptorSize;

    D3D12_GPU_DESCRIPTOR_HANDLE gpuUav = gpuBase;
    gpuUav.ptr += static_cast<UINT64>(kSrvCount) * mDescriptorSize;

    cmdList->SetComputeRootConstantBufferView(0, mFrameConstantsUpload->GetGPUVirtualAddress() + cbOffset);
    cmdList->SetComputeRootShaderResourceView(1, tlas->GetGPUVirtualAddress());
    cmdList->SetComputeRootDescriptorTable(2, gpuBase);
    cmdList->SetComputeRootDescriptorTable(3, gpuUav);

    const uint32_t groupsX = (arkeRes.renderWidth + 7u) / 8u;
    const uint32_t groupsY = (arkeRes.renderHeight + 7u) / 8u;
    cmdList->Dispatch(groupsX, groupsY, 1u);
}

void RayQueryLightingPass::DispatchTranslucent(ID3D12GraphicsCommandList* cmdList, const abi::ArkeFrameResources& arkeRes, ID3D12Resource* opaqueDepth) {
    if (!mInitialized 
||
 !mUseTexelCache 
||
 !mTexelCache.IsReady() 
||
 mLastAsManager == nullptr 
||
 mLastFrameConstantsGpuVa == 0ull) return;
    ID3D12Resource* atlas = mBlockAtlasOverride ? mBlockAtlasOverride : mFallbackAtlas.Get();
    mTexelCache.DispatchTranslucent(cmdList, arkeRes, opaqueDepth, *mLastAsManager, mLightTreeBuffer.Get(), mTop4GridValid ? mTop4GridBuffer.Get() : nullptr, atlas, mDummyBuffer.Get(), mLastFrameConstantsGpuVa);
}
} // namespace vanillart::dxr
