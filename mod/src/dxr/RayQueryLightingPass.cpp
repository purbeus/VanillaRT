#include "dxr/RayQueryLightingPass.h"
#include "interop/InteropHost.h"
#include "core/SettingsStore.h"
#include "hook/D3D12Runtime.h"
#include "hook/RenderDragonFrontend.h"
#include "dxr/EmitterMortonDXIL.h"
#include "dxr/EmitterSortDXIL.h"
#include "dxr/EmitterSortLocalDXIL.h"
#include "dxr/LightTreeInitDXIL.h"
#include "dxr/LightTreeReduceDXIL.h"
#include "dxr/LightTreeTop4DXIL.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace vibrantpt::dxr {

bool RayQueryLightingPass::Initialize(ID3D12Device* device) {
    if (device == nullptr) {
        return false;
    }

    Shutdown();
    mDevice = device;

    // Upload CBV ring + dummy fallback SRV resources (legacy RayQueryLighting PSO & 16 MB IrradianceCache removed)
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

    // G-05: 4-slot compacted near-emitter slot index upload buffer (4 * 16384 * 4B = 256 KB)
    D3D12_RESOURCE_DESC nearSlotDesc = cbDesc;
    nearSlotDesc.Width               = static_cast<uint64_t>(kFrameSlots) * kNearEmitterSlotBytes;
    if (FAILED(mDevice->CreateCommittedResource(
            &uploadHeap, D3D12_HEAP_FLAG_NONE, &nearSlotDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mNearEmitterSlotsUpload))) ||
        FAILED(mNearEmitterSlotsUpload->Map(0, &emptyRead, reinterpret_cast<void**>(&mMappedNearEmitterSlots)))) {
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
        Shutdown();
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
        Shutdown();
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC initPsoDesc{};
    initPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    initPsoDesc.CS             = { kLightTreeInitDXIL, sizeof(kLightTreeInitDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&initPsoDesc, IID_PPV_ARGS(&mTreeInitPSO)))) {
        Shutdown();
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC redPsoDesc{};
    redPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    redPsoDesc.CS             = { kLightTreeReduceDXIL, sizeof(kLightTreeReduceDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&redPsoDesc, IID_PPV_ARGS(&mTreeReducePSO)))) {
        Shutdown();
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC top4PsoDesc{};
    top4PsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    top4PsoDesc.CS             = { kLightTreeTop4DXIL, sizeof(kLightTreeTop4DXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&top4PsoDesc, IID_PPV_ARGS(&mTop4GridPSO)))) {
        Shutdown();
        return false;
    }

    D3D12_RESOURCE_DESC top4Desc = treeDesc;
    top4Desc.Width = 32768ull * 1024ull;
    if (FAILED(mDevice->CreateCommittedResource(
            &treeHeap, D3D12_HEAP_FLAG_NONE, &top4Desc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
            IID_PPV_ARGS(&mTop4GridBuffer)))) {
        Shutdown();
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
        Shutdown();
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC mortonPsoDesc{};
    mortonPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    mortonPsoDesc.CS             = { kEmitterMortonDXIL, sizeof(kEmitterMortonDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&mortonPsoDesc, IID_PPV_ARGS(&mEmitterMortonPSO)))) {
        Shutdown();
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC sortPsoDesc{};
    sortPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    sortPsoDesc.CS             = { kEmitterSortDXIL, sizeof(kEmitterSortDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&sortPsoDesc, IID_PPV_ARGS(&mEmitterSortPSO)))) {
        Shutdown();
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC sortLocalPsoDesc{};
    sortLocalPsoDesc.pRootSignature = mTreeBuildRootSig.Get();
    sortLocalPsoDesc.CS             = { kEmitterSortLocalDXIL, sizeof(kEmitterSortLocalDXIL) };
    if (FAILED(mDevice->CreateComputePipelineState(&sortLocalPsoDesc, IID_PPV_ARGS(&mEmitterSortLocalPSO)))) {
        Shutdown();
        return false;
    }

    if (!mTexelCache.Initialize(mDevice.Get())) {
        Shutdown();
        return false;
    }
    mLastSortedEmissiveGen = UINT64_MAX;
    mLastSortedLightCount  = 0u;
    mLastGridEmissiveGen   = UINT64_MAX;
    mLastGridTlasGeoGen    = UINT64_MAX;
    mLastGridFrame         = 0u;
    mLastTreeFrame         = 0u;
    mLastSortCamCell[0] = mLastSortCamCell[1] = mLastSortCamCell[2] = INT32_MIN;

    mInitialized = true;
    return true;
}

void RayQueryLightingPass::Shutdown() noexcept {
    if (mFrameConstantsUpload && mMappedFrameConstants != nullptr) {
        mFrameConstantsUpload->Unmap(0, nullptr);
        mMappedFrameConstants = nullptr;
    }
    if (mNearEmitterSlotsUpload && mMappedNearEmitterSlots != nullptr) {
        mNearEmitterSlotsUpload->Unmap(0, nullptr);
        mMappedNearEmitterSlots = nullptr;
    }
    mFallbackAtlas.Reset();
    mTexelCache.Shutdown();
    mLastSortedLightCount   = 0u;
    mLastSortedEmissiveGen  = UINT64_MAX;
    mLastGridEmissiveGen    = UINT64_MAX;
    mLastGridTlasGeoGen     = UINT64_MAX;
    mLastGridFrame          = 0u;
    mLastTreeFrame          = 0u;
    mLastSortCamCell[0]     = INT32_MIN;
    mLastSortCamCell[1]     = INT32_MIN;
    mLastSortCamCell[2]     = INT32_MIN;
    mTop4GridOrigin[0]      = 0;
    mTop4GridOrigin[1]      = 0;
    mTop4GridOrigin[2]      = 0;
    mHasPrevSunDir          = false;
    mPrevSunLum             = -1.0f;
    mPrevSunEl              = 0.0f;
    mPrevRtPipe             = -1;
    mPrevRtRes              = -1;
    mCachedSettingsRev      = 0ull;
    mCachedTcSettingsBase   = {};
    mCachedTcBaseFlags      = 0u;
    mCachedLightingPipeline = 0;
    mCachedWorldTexelRes    = 1;
    mCachedAuroraStrength   = 1.0f;
    mEmitterSortLocalPSO.Reset();
    mEmitterSortPSO.Reset();
    mEmitterMortonPSO.Reset();
    mEmitterSortKeysBuffer.Reset();
    mTop4GridPSO.Reset();
    mTreeReducePSO.Reset();
    mTreeInitPSO.Reset();
    mTreeBuildRootSig.Reset();
    mTop4GridBuffer.Reset();
    mTop4GridValid = false;
    mLightTreeBuffer.Reset();
    mDummyBuffer.Reset();
    mNearEmitterSlotsUpload.Reset();
    mFrameConstantsUpload.Reset();
    mDevice.Reset();
    mBlockAtlasOverride      = nullptr;
    mLastAsManager           = nullptr;
    mLastFrameConstantsGpuVa = 0ull;
    mLastCurrVolumetric      = nullptr;
    mDescriptorSize          = 0u;
    mSlotCursor              = 0u;
    mPrevRenderWidth         = 0u;
    mPrevRenderHeight        = 0u;
    mInitialized             = false;
}

void RayQueryLightingPass::Dispatch(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::VibrantPtFrameResources&      frameRes,
    const hook::ResourceStateTracker&   stateTracker,
    const AccelerationStructureManager& asManager,
    const camera::CameraHistoryTracker& camera,
    const camera::JitterSample&         jitter,
    uint32_t                            frameIndex,
    ID3D12QueryHeap*                    tsHeap,
    uint32_t                            tsBase
) {
    if (!mInitialized || cmdList == nullptr || !frameRes.IsComplete() || !asManager.IsDXRSupported()) {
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
        frameRes.renderWidth, frameRes.renderHeight,
        frameRes.outputWidth, frameRes.outputHeight,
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
    const bool  teleported       = (cdx * cdx + cdy * cdy + cdz * cdz) > 256.0f;
    const bool  resizeDimChanged = (frameRes.renderWidth != mPrevRenderWidth || frameRes.renderHeight != mPrevRenderHeight);
    const uint32_t resizeFramesLeft = hook::D3D12Runtime::ResizeResetFramesRemaining();
    if (frameIndex == 0u || resizeDimChanged || teleported || (resizeFramesLeft > 0u)) {
        fc.flags |= abi::kFeatureFlagResetReservoirs;
    }
    if (resizeDimChanged && mLastSortedEmissiveGen != UINT64_MAX) {
        // w78: Force one clean Stage B0 LightTree + Top4Grid rebuild after resize without wiping SHaRC.
        mLastSortedEmissiveGen = 0u;
        mTop4GridValid         = false;
    }
    mPrevRenderWidth  = frameRes.renderWidth;
    mPrevRenderHeight = frameRes.renderHeight;

    const uint64_t cbOffset = static_cast<uint64_t>(slot) * kCbSlotBytes;
    std::memcpy(mMappedFrameConstants + cbOffset, &fc, sizeof(fc));

    ID3D12Resource* emitters = asManager.EmissiveLightsResource() ? asManager.EmissiveLightsResource() : mDummyBuffer.Get();
    ID3D12Resource* prevRes  = stateTracker.PrevReservoirBuffer() ? stateTracker.PrevReservoirBuffer() : mDummyBuffer.Get();
    ID3D12Resource* currRes  = stateTracker.CurrReservoirBuffer() ? stateTracker.CurrReservoirBuffer() : mDummyBuffer.Get();
    ID3D12Resource* atlas    = mBlockAtlasOverride ? mBlockAtlasOverride : mFallbackAtlas.Get();

    // 2.5. Stage B0: GPU Emitter Morton Codes + Bitonic Sort (2^8..2^14) + Implicit Binary Light Tree
    // Runs ONLY when the emitter set or 32-block camera cell changed.
    if (mLightTreeBuffer && mEmitterSortKeysBuffer && mNearEmitterSlotsUpload && mMappedNearEmitterSlots != nullptr &&
        mEmitterMortonPSO && mEmitterSortPSO && mEmitterSortLocalPSO &&
        mTreeInitPSO && mTreeReducePSO && emitters != mDummyBuffer.Get()) {
        const float*   camPos    = camera.CameraPos();
        const int32_t  camCell[3] = {
            std::isfinite(camPos[0]) ? static_cast<int32_t>(std::floor(camPos[0] / 32.0f)) : 0,
            std::isfinite(camPos[1]) ? static_cast<int32_t>(std::floor(camPos[1] / 32.0f)) : 0,
            std::isfinite(camPos[2]) ? static_cast<int32_t>(std::floor(camPos[2] / 32.0f)) : 0
        };
        if (mLastSortedEmissiveGen == UINT64_MAX) {
            mLastGridEmissiveGen = UINT64_MAX;
            mLastGridTlasGeoGen  = UINT64_MAX;
            mLastGridFrame       = frameIndex;
            mLastTreeFrame       = frameIndex;
        }
        const uint64_t emGen      = asManager.EmissiveGeneration();
        const uint64_t tlasGeoGen = asManager.TlasGeometryGeneration();
        auto cellDist = [](int32_t a, int32_t b) noexcept { return (a >= b) ? (a - b) : (b - a); };
        const bool camCellMoved = (mLastSortCamCell[0] == INT32_MIN) || (cellDist(camCell[0], mLastSortCamCell[0]) >= 1) || (cellDist(camCell[1], mLastSortCamCell[1]) >= 1) || (cellDist(camCell[2], mLastSortCamCell[2]) >= 1);
        if (camCellMoved) {
            mLastSortCamCell[0] = camCell[0];
            mLastSortCamCell[1] = camCell[1];
            mLastSortCamCell[2] = camCell[2];
            mTop4GridOrigin[0]  = camCell[0] * 32 - 128;
            mTop4GridOrigin[1]  = camCell[1] * 32 - 128;
            mTop4GridOrigin[2]  = camCell[2] * 32 - 128;
        }
        const bool gridGeoCooldownOk = (mLastGridTlasGeoGen == UINT64_MAX) || (frameIndex < mLastGridFrame) || ((frameIndex - mLastGridFrame) >= 15u);
        const uint32_t maxLights    = std::max(asManager.ActiveEmissiveLightCount(), asManager.EmissiveSlotHighWater());
        const int64_t  lightDelta   = std::abs(static_cast<int64_t>(maxLights) - static_cast<int64_t>(mLastSortedLightCount));
        const bool     urgentEdit   = asManager.ConsumeUrgentEmissiveChange();
        const uint32_t treeAge      = (frameIndex >= mLastTreeFrame) ? (frameIndex - mLastTreeFrame) : 30u;
        const bool     initialSort  = (mLastSortedEmissiveGen == UINT64_MAX) || (mLastSortedEmissiveGen == 0u);
        const bool     needGrid     = (emGen != mLastGridEmissiveGen) || camCellMoved || !mTop4GridValid || (tlasGeoGen != mLastGridTlasGeoGen && gridGeoCooldownOk);
        const bool     needTree     = initialSort || camCellMoved || urgentEdit ||
                                      (lightDelta >= 96) ||
                                      ((emGen != mLastSortedEmissiveGen) && (treeAge >= 30u));
        uint32_t sortedCount        = abi::kEmitterSortCapacity;

        if (needTree) {
            mLastSortedEmissiveGen = emGen;
            mLastSortedLightCount  = maxLights;
            mLastTreeFrame         = frameIndex;
            auto floatBits = [](float f) noexcept -> uint32_t {
                uint32_t u = 0u;
                std::memcpy(&u, &f, sizeof(u));
                return u;
            };

            // G-05: Compact nearest <=16,384 active emitters from all 65,536 slots around camera.
            uint32_t* const nearSlotDst = mMappedNearEmitterSlots + static_cast<size_t>(slot) * abi::kEmitterSortCapacity;
            const uint32_t selectedCount = asManager.SelectNearestActiveEmitters(camPos, nearSlotDst, abi::kEmitterSortCapacity);
            // P-02: Size bitonic sort to smallest power-of-two covering selectedCount in [256..16384].
            uint32_t sortN = 256u;
            while (sortN < selectedCount && sortN < abi::kEmitterSortCapacity) {
                sortN <<= 1u;
            }
            sortedCount = sortN;
            const uint32_t mortonGroups = (sortN + 255u) / 256u;
            const uint32_t sortGroups   = std::max(1u, sortN / 512u);

            const D3D12_GPU_VIRTUAL_ADDRESS nearSlotVa =
                mNearEmitterSlotsUpload->GetGPUVirtualAddress() + static_cast<uint64_t>(slot) * kNearEmitterSlotBytes;

            cmdList->SetComputeRootSignature(mTreeBuildRootSig.Get());
            cmdList->SetComputeRootShaderResourceView(1, emitters->GetGPUVirtualAddress());
            cmdList->SetComputeRootShaderResourceView(2, nearSlotVa);
            cmdList->SetComputeRootUnorderedAccessView(3, mEmitterSortKeysBuffer->GetGPUVirtualAddress());

            uint32_t sortCB[8] = {
                selectedCount, 0u, 0u, sortN,
                floatBits(static_cast<float>(mLastSortCamCell[0] * 32)),
                floatBits(static_cast<float>(mLastSortCamCell[1] * 32)),
                floatBits(static_cast<float>(mLastSortCamCell[2] * 32)),
                floatBits(256.0f)
            };
            cmdList->SetPipelineState(mEmitterMortonPSO.Get());
            cmdList->SetComputeRoot32BitConstants(0, 8, sortCB, 0);
            cmdList->Dispatch(mortonGroups, 1u, 1u);

            D3D12_RESOURCE_BARRIER uavSort{};
            uavSort.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uavSort.UAV.pResource = mEmitterSortKeysBuffer.Get();
            cmdList->ResourceBarrier(1, &uavSort);

            // Groupshared local bitonic sort collapses k = 2..512 into 1 dispatch
            cmdList->SetPipelineState(mEmitterSortLocalPSO.Get());
            sortCB[1] = 0u;
            sortCB[2] = 0u;
            cmdList->SetComputeRoot32BitConstants(0, 8, sortCB, 0);
            cmdList->Dispatch(sortGroups, 1u, 1u);
            cmdList->ResourceBarrier(1, &uavSort);

            for (uint32_t k = 1024u; k <= sortN; k <<= 1u) {
                cmdList->SetPipelineState(mEmitterSortPSO.Get());
                for (uint32_t j = k >> 1u; j >= 512u; j >>= 1u) {
                    sortCB[1] = k;
                    sortCB[2] = j;
                    cmdList->SetComputeRoot32BitConstants(0, 8, sortCB, 0);
                    cmdList->Dispatch(sortGroups, 1u, 1u);
                    cmdList->ResourceBarrier(1, &uavSort);
                }
                cmdList->SetPipelineState(mEmitterSortLocalPSO.Get());
                sortCB[1] = k;
                sortCB[2] = 256u;
                cmdList->SetComputeRoot32BitConstants(0, 8, sortCB, 0);
                cmdList->Dispatch(sortGroups, 1u, 1u);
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
            mLastGridEmissiveGen = emGen;
            mLastGridTlasGeoGen  = tlasGeoGen;
            mLastGridFrame       = frameIndex;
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
                cmdList->ResourceBarrier(1, &uavGrid);
                top4CB[1] = 9u;
                cmdList->SetComputeRoot32BitConstants(0, 12, top4CB, 0);
                cmdList->Dispatch(32768u / 64u, 1u, 1u);
            }

            std::swap(bTop4.Transition.StateBefore, bTop4.Transition.StateAfter);
            cmdList->ResourceBarrier(1, &bTop4);
            mTop4GridValid = true;
        }
    }
    if (tsHeap != nullptr) cmdList->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 3u);

    // 2.75. Stage B1-B4: World-Space Texel Irradiance Cache + Per-Pixel Path Tracer
    if (mUseTexelCache && mTexelCache.IsReady()) {
        // P-01: Cache settings-derived portion of TexelCacheParams by SettingsStore::Revision()
        const uint64_t curSettingsRev = core::SettingsStore::Instance().Revision();
        if (curSettingsRev != mCachedSettingsRev) {
            const core::VibrantPtSettings vs = core::SettingsStore::Instance().Snapshot();
            abi::TexelCacheParams base{};
            const bool preDlssSnap = vs.preDlssShadowSnap && (vs.debugView != 2);
            uint32_t baseFlags =
                abi::kTexelCacheFlagLodEnabled |
                (vs.bayerCrush             ? abi::kTexelCacheFlagBayerBlend        : 0u) |
                (vs.distanceFog            ? abi::kTexelCacheFlagDistFog           : 0u) |
                (vs.groundFog              ? abi::kTexelCacheFlagGroundFog         : 0u) |
                (vs.tintedShadows          ? abi::kTexelCacheFlagTintedShadows     : 0u) |
                ((vs.skySteps >= 2.0f)     ? abi::kTexelCacheFlagSteppedSky        : 0u) |
                (preDlssSnap               ? abi::kTexelCacheFlagPreDlssShadowSnap : 0u) |
                ((vs.halfRateGi && vs.enableDlssRr) ? abi::kTexelCacheFlagHalfRateGi : 0u) |
                (vs.entitySelfShadow       ? abi::kTexelCacheFlagEntitySelfShadow  : 0u) |
                (vs.enablePhysicalAtmosphere ? abi::kTexelCacheFlagPhysicalAtmo    : 0u) |
                (vs.enableValleyMist       ? abi::kTexelCacheFlagValleyMist        : 0u) |
                (vs.enableAlpenglow        ? abi::kTexelCacheFlagAlpenglow         : 0u) |
                (vs.enableCloudShadows     ? abi::kTexelCacheFlagCloudShadows      : 0u) |
                (vs.enableLodWaterReflections ? abi::kTexelCacheFlagLodWaterRefl   : 0u) |
                (vs.enableDistantTerrainShadowsOnNative ? abi::kTexelCacheFlagDistantTerrainShd : 0u) |
                (vs.lodEdgeDecontaminate   ? abi::kTexelCacheFlagPreDlssSkyPad     : 0u);
            if (vs.renderType == 1) {
                baseFlags |= abi::kTexelCacheFlagSmoothPt;
                baseFlags &= ~abi::kTexelCacheFlagBayerBlend;
                baseFlags &= ~abi::kTexelCacheFlagSteppedSky;
                baseFlags &= ~abi::kTexelCacheFlagPreDlssShadowSnap;
            }
            base.evictFrames = (vs.lightingPipeline == 1) ? 75u : 120u;
            base.perfFlags =
                ((static_cast<uint32_t>(std::clamp(vs.directLightSamples, 0, 2)) & 3u) << 0u) |
                ((static_cast<uint32_t>(std::clamp(vs.volumetricQuality,  0, 2)) & 3u) << 2u) |
                ((static_cast<uint32_t>(std::clamp(vs.reflectionQuality,  0, 2)) & 3u) << 4u) |
                ((static_cast<uint32_t>(std::clamp(vs.sharcUpdateRate,    0, 2)) & 3u) << 6u) |
                (vs.entityMotionVectors ? (1u << 8u) : 0u) |
                ((vs.lightingPipeline == 1) ? (1u << 9u) : 0u) |
                ((static_cast<uint32_t>(std::clamp(vs.worldTexelRes, 0, 2)) & 3u) << 10u) |
                (vs.worldTexelSmooth ? (1u << 12u) : 0u);
            base.bayerLevels       = vs.bayerLevels;
            base.shadowSoftness    = vs.shadowSoftness;
            base.blocklightTint[0] = vs.blocklightR;
            base.blocklightTint[1] = vs.blocklightG;
            base.blocklightTint[2] = vs.blocklightB;
            base.blocklightTint[3] = vs.blocklightBrightness;
            for (uint32_t g = 0u; g < 6u; ++g) base.blocklightGroupScale[g] = vs.groupScale[g];
            base.blocklightGroupScale[6] = vs.sunBrightness;
            base.blocklightGroupScale[7] = vs.moonBrightness;
            base.skyCloudParams[0] = vs.skySteps;
            base.skyCloudParams[1] = vs.sunsetWarmth;
            base.skyCloudParams[2] = vs.skyDitherSize;
            base.skyCloudParams[3] = vs.cloudSss;
            base.fogParams[0]      = vs.distFogStart;
            base.fogParams[1]      = vs.distFogDensity;
            base.fogParams[2]      = vs.groundFogStart;
            base.fogParams[3]      = vs.groundFogDensity;
            base.materialParams[0] = vs.waterClarity;
            base.materialParams[1] = vs.waterReflectivity;
            base.materialParams[2] = vs.glassOpacity;
            base.materialParams[3] = vs.giBounceStrength;
            base.lightingTuningA[0] = vs.foliageSssStrength;
            base.lightingTuningA[1] = vs.emissiveCoreDesat;
            base.lightingTuningA[2] = vs.volumetricSunStrength;
            base.lightingTuningA[3] = vs.volumetricBlockMist;
            base.waterTuningA[0]    = vs.causticIntensity;
            base.waterTuningA[1]    = vs.waveSpeed;
            base.waterTuningA[2]    = vs.waveHeight;
            base.waterTuningA[3]    = vs.snellsWindowStrength;
            base.waterTuningB[0]    = vs.waterScatterStrength;
            base.waterTuningB[1]    = vs.underwaterCausticGain;
            base.waterTuningB[2]    = vs.rainWetnessStrength;
            base.waterTuningB[3]    = vs.ambientFloorScale;
            base.skyTuningA[0]      = vs.starBrightness;
            base.skyTuningA[1]      = vs.moonGlowScale;
            base.skyTuningA[2]      = vs.sunDiskScale;
            base.vvParityParamsA[0] = vs.enableCloudShadows ? vs.cloudShadowStrength : 0.0f;
            base.vvParityParamsA[1] = vs.mersSssStrength;
            base.vvParityParamsA[2] = vs.underwaterShaftStrength;
            base.vvParityParamsA[3] = vs.aboveWaterCausticBounce;
            base.lodAtmoParams[0]   = vs.valleyMistStrength;
            base.skyOpticsA[0]      = vs.rainbowStrength;
            base.skyOpticsA[1]      = vs.beltOfVenusStrength;
            base.skyOpticsA[2]      = vs.iceHaloStrength;
            base.skyOpticsA[3]      = vs.cloudLightningStrength;
            base.weatherOpticsA[0]  = vs.rainPuddleCoverage;
            base.weatherOpticsA[1]  = vs.rainRippleStrength;
            base.weatherOpticsA[2]  = vs.rainRippleSpeed;
            base.weatherOpticsA[3]  = vs.snowSandSparkleStrength;
            base.waterOpticsA[0]    = vs.shorelineFoamStrength;
            base.waterOpticsA[1]    = vs.shorelineFoamWidth;
            base.waterOpticsA[2]    = vs.waterDispersionStrength;
            base.waterOpticsA[3]    = vs.iridescenceStrength;
            base.pbrOpticsA[0]      = vs.packPbrBlend;
            base.pbrOpticsA[1]      = vs.metalReflectivityBoost;
            base.pbrOpticsA[2]      = vs.dielectricGlossBoost;
            base.pbrOpticsA[3]      = vs.sparkleDensity;
            const bool artOn = (vs.renderType == 0);
            base.artColorA[0]       = (artOn && vs.enableHyperChromaGi)  ? vs.giBounceChroma      : 1.00f;
            base.artColorA[1]       = (artOn && vs.enableCompShadowTint) ? vs.compShadowTintStr   : 0.00f;
            base.artColorA[2]       = (artOn && vs.enableShadowTerm)     ? vs.shadowTermChroma    : 0.00f;
            base.artColorA[3]       = 0.00f;
            base.artColorB[0]       = 0.00f;
            base.artColorB[1]       = (artOn && vs.enableDualToneSpec)   ? vs.dualToneSpecStr     : 0.00f;
            base.artColorB[2]       = 0.00f;
            base.artColorB[3]       = (artOn && vs.enableAerialPersp)    ? vs.aerialColorPerspStr : 0.00f;
            base.artStyleD[0]       = (artOn && vs.enableRainDripSheen)  ? vs.rainDripSheenStr    : 0.00f;
            base.artStyleD[1]       = (artOn && vs.enableFlipbookRipples)? vs.flipbookRippleStr   : 0.00f;
            base.artStyleD[2]       = (artOn && vs.enableCausticLattice) ? vs.causticLatticeStr   : 0.00f;
            base.artStyleD[3]       = (artOn && vs.enableCrystalArtStyle)? vs.crystalArtStyleStr  : 0.00f;
            base.srMode             = static_cast<uint32_t>(abi::SrMode::Dlaa);

            mCachedTcSettingsBase   = base;
            mCachedTcBaseFlags      = baseFlags;
            mCachedLightingPipeline = vs.lightingPipeline;
            mCachedWorldTexelRes    = vs.worldTexelRes;
            mCachedAuroraStrength   = vs.auroraStrength;
            mCachedSettingsRev      = curSettingsRev;
        }

        abi::TexelCacheParams tcParams = mCachedTcSettingsBase;
        tcParams.flags =
            mCachedTcBaseFlags |
            (((fc.flags & abi::kFeatureFlagResetReservoirs) != 0u || stateTracker.ConsumeVolumetricReset()) ? abi::kTexelCacheFlagResetVolumetric : 0u) |
            ((core::SettingsStore::Instance().EyeMedium() == 1) ? abi::kTexelCacheFlagEyeInWater : 0u) |
            (hook::RenderDragonFrontend::Instance().IsRenderDragonPrimary() ? abi::kTexelCacheFlagD3D12YDown : 0u) |
            (hook::RenderDragonFrontend::Instance().CurrentFrameHasForwardSplice() ? abi::kTexelCacheFlagHasForwardHdr : 0u) |
            ((resizeFramesLeft >= 3u) ? abi::kTexelCacheFlagFreezeSharcWrites : 0u);
        if (mPrevRtPipe != mCachedLightingPipeline || mPrevRtRes != mCachedWorldTexelRes) {
            mPrevRtPipe = mCachedLightingPipeline;
            mPrevRtRes  = mCachedWorldTexelRes;
            tcParams.flags |= abi::kTexelCacheFlagForceReset;
        }
        {
            float ba[28]{};
            hook::D3D12Runtime::GetLiveBiomeAtmosphere(ba);
            std::memcpy(tcParams.biomeSkyZenithTint,   ba + 0,  16);
            std::memcpy(tcParams.biomeSkyHorizonTint,  ba + 4,  16);
            std::memcpy(tcParams.biomeCloudParams,     ba + 8,  16);
            std::memcpy(tcParams.biomeCloudTint,       ba + 12, 16);
            std::memcpy(tcParams.biomeFogParams,       ba + 16, 16);
            std::memcpy(tcParams.biomeWaterMistParams, ba + 20, 16);
            std::memcpy(tcParams.biomeMistGradeParams, ba + 24, 16);
            hook::D3D12Runtime::GetLiveCloudNoiseParams(tcParams.biomeMistGradeParams[2], tcParams.biomeMistGradeParams[3]);

            float cs[16]{};
            hook::D3D12Runtime::GetLiveCloudShape(cs);
            std::memcpy(tcParams.cloudShapeLowerA, cs + 0,  16);
            std::memcpy(tcParams.cloudShapeLowerB, cs + 4,  16);
            std::memcpy(tcParams.cloudShapeUpperA, cs + 8,  16);
            std::memcpy(tcParams.cloudShapeMotion, cs + 12, 16);
            tcParams.cloudShapeMotion[3] = mCachedAuroraStrength;
            tcParams.skyTuningA[3]       = hook::D3D12Runtime::GetLiveMoonPhaseNorm();

            float vvEnv[12]{};
            hook::D3D12Runtime::GetLiveVibrantVisualsEnv(vvEnv);
            std::memcpy(tcParams.endFlashDirAndIntensity, vvEnv + 0, 16);
            std::memcpy(tcParams.endFlashColorAndPhase,   vvEnv + 4, 16);
            std::memcpy(tcParams.biomeAmbientParams,      vvEnv + 8, 16);

            const bool  lodActive       = interop::InteropHost::Instance().HasActiveLod();
            const float lodRain         = std::clamp(fc.skyZenith[3], 0.0f, 1.0f);
            const float lodRainFogBoost = 1.0f + lodRain * 0.85f;
            const float lodDetNatBlks   = std::clamp(interop::InteropHost::Instance().DetectedNativeDistBlocks(), 96.0f, 1024.0f);
            const float lodUnifiedStart = std::max(48.0f, lodDetNatBlks * 0.40f);
            if (!lodActive) {
                tcParams.flags &= ~abi::kTexelCacheFlagPreDlssSkyPad;
            }
            tcParams.artStyleC[0]       = lodActive ? std::max(interop::InteropHost::Instance().ActiveLodMaxDistBlocks(), 256.0f) : 0.00f;
            tcParams.artStyleC[1]       = lodActive ? (std::max(interop::InteropHost::Instance().ActiveLodFogDensity(), 0.0f) * lodRainFogBoost) : 0.00f;
            tcParams.artStyleC[2]       = lodActive ? lodUnifiedStart : 0.00f;
            tcParams.artStyleC[3]       = lodActive ? std::max(interop::InteropHost::Instance().ActiveLodFadeStartBlocks(), 32.0f) : 0.00f;
            tcParams.lodAtmoParams[1]   = std::clamp(ba[24] * 0.5f, 0.0f, 1.0f);
            BedrockLodOutputsV1 lodOutSnap{};
            if (lodActive &&
                interop::InteropHost::Instance().CopyLastLodOutputs(lodOutSnap) &&
                lodOutSnap.structSize >= sizeof(BedrockLodOutputsV1)) {
                tcParams.lodClipParams[0] = lodOutSnap.clipOriginX;
                tcParams.lodClipParams[1] = lodOutSnap.clipOriginZ;
                tcParams.lodClipParams[2] = lodOutSnap.clipSizeBlocks;
                tcParams.lodClipParams[3] = lodOutSnap.shadowRadiusBlocks;
                tcParams.lodAtmoParams[2] = (lodOutSnap.heightClipmapTex != nullptr && lodOutSnap.colorClipmapTex != nullptr && lodOutSnap.clipSizeBlocks > 1.0f) ? 1.0f : 0.0f;
                tcParams.lodAtmoParams[3] = (lodOutSnap.distantShadowMapTex != nullptr && lodOutSnap.shadowRadiusBlocks > 1.0f) ? 1.0f : 0.0f;
                std::memcpy(tcParams.lodSunViewProj, lodOutSnap.sunViewProj, sizeof(tcParams.lodSunViewProj));
                tcParams.lodShadowOrigin[0] = lodOutSnap.shadowOrigin[0];
                tcParams.lodShadowOrigin[1] = lodOutSnap.shadowOrigin[1];
                tcParams.lodShadowOrigin[2] = lodOutSnap.shadowOrigin[2];
                tcParams.lodShadowOrigin[3] = 0.0f;
            } else {
                tcParams.lodAtmoParams[2] = 0.0f;
                tcParams.lodAtmoParams[3] = 0.0f;
                tcParams.lodShadowOrigin[0] = fc.cameraPos[0];
                tcParams.lodShadowOrigin[1] = fc.cameraPos[1];
                tcParams.lodShadowOrigin[2] = fc.cameraPos[2];
                tcParams.lodShadowOrigin[3] = 0.0f;
            }
        }

        const float* curSun = fc.sunDir;
        const float curSunLum = fc.sunRadiance[0] * 0.2126f + fc.sunRadiance[1] * 0.7152f + fc.sunRadiance[2] * 0.0722f;
        const float curSunEl  = fc.sunRadiance[3];
        if (mHasPrevSunDir) {
            const float d = mPrevSunDir[0] * curSun[0] + mPrevSunDir[1] * curSun[1] + mPrevSunDir[2] * curSun[2];
            const float lumDiff = (curSunLum > mPrevSunLum) ? (curSunLum - mPrevSunLum) : (mPrevSunLum - curSunLum);
            const float lumThr  = (0.10f * mPrevSunLum > 0.08f) ? (0.10f * mPrevSunLum) : 0.08f;
            const bool  elFlip  = (mPrevSunLum >= 0.0f) && ((mPrevSunEl < 0.0f) != (curSunEl < 0.0f));
            const bool  lumJump = (mPrevSunLum >= 0.0f) && (lumDiff > lumThr);
            if (d < 0.9996f || elFlip || lumJump) tcParams.flags |= abi::kTexelCacheFlagSunChanged;
        }
        mPrevSunDir[0] = curSun[0]; mPrevSunDir[1] = curSun[1]; mPrevSunDir[2] = curSun[2]; mHasPrevSunDir = true;
        mPrevSunLum = curSunLum; mPrevSunEl = curSunEl;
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
            cmdList, frameRes, asManager,
            mLightTreeBuffer.Get(), mTop4GridValid ? mTop4GridBuffer.Get() : nullptr, atlas, mDummyBuffer.Get(),
            stateTracker.RoughnessResource(), stateTracker.SpecHitDistResource(), stateTracker.SpecAlbedoResource(),
            prevRes, currRes,
            stateTracker.PrevVolumetricResource(), stateTracker.CurrVolumetricResource(),
            mFrameConstantsUpload->GetGPUVirtualAddress() + cbOffset,
            tcParams,
            tsHeap,
            tsBase
        );
        mLastCurrVolumetric = stateTracker.CurrVolumetricResource();
        return;
    }
}

void RayQueryLightingPass::DispatchTranslucent(ID3D12GraphicsCommandList* cmdList, const abi::VibrantPtFrameResources& frameRes, ID3D12Resource* opaqueDepth) {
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
    mTexelCache.DispatchTranslucent(cmdList, frameRes, opaqueDepth, *mLastAsManager, mLightTreeBuffer.Get(), mTop4GridValid ? mTop4GridBuffer.Get() : nullptr, atlas, mDummyBuffer.Get(), mLastFrameConstantsGpuVa, mLastCurrVolumetric);
}

void RayQueryLightingPass::DispatchGlassComposite(ID3D12GraphicsCommandList* cmdList, const abi::VibrantPtFrameResources& glassRes, ID3D12Resource* deferredHdr, ID3D12Resource* opaqueDepth, ID3D12Resource* handDepth) {
    if (!mInitialized || !mUseTexelCache || !mTexelCache.IsReady() || mLastAsManager == nullptr || mLastFrameConstantsGpuVa == 0ull) return;
    ID3D12Resource* atlas = mBlockAtlasOverride ? mBlockAtlasOverride : mFallbackAtlas.Get();
    mTexelCache.DispatchGlassComposite(cmdList, glassRes, deferredHdr, opaqueDepth, handDepth, *mLastAsManager, mLightTreeBuffer.Get(), mTop4GridValid ? mTop4GridBuffer.Get() : nullptr, atlas, mDummyBuffer.Get(), mLastFrameConstantsGpuVa);
}
} // namespace vibrantpt::dxr
