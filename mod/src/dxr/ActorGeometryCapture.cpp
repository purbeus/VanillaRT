#include "dxr/ActorGeometryCapture.h"
#include "core/AsyncLogger.h"
#include "core/SettingsStore.h"
#include "dxr/ActorSkinDXIL.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace vibrantpt::dxr {

namespace {

struct ActorSkinConstants {
    uint32_t triCount;
    uint32_t startIndex;
    int32_t  baseVertex;
    uint32_t startInstance;
    uint32_t indexCountPerInst;
    uint32_t isIndexed;
    uint32_t is16BitIndex;
    uint32_t isInstanced;
    uint32_t vbStride;
    uint32_t vbSizeBytes;
    uint32_t posOffset;
    uint32_t posFmt;
    uint32_t boneOffset;
    uint32_t boneFmt;
    uint32_t hasBone;
    uint32_t ibSizeBytes;
    uint32_t instStride;
    uint32_t instSizeBytes;
    uint32_t instOff0;
    uint32_t instOff1;
    uint32_t instOff2;
    uint32_t outTriOffset;
    uint32_t coordMode;
    uint32_t bonesRegOff;
    float    camPosX;
    float    camPosY;
    float    camPosZ;
    uint32_t pad0;
};
static_assert(sizeof(ActorSkinConstants) == 28u * 4u, "ActorSkinConstants must be 28 DWORDs");

uint32_t DxgiFormatByteSize(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT: return 16u;
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT:
    case DXGI_FORMAT_R32G32B32_SINT:    return 12u;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:       return 8u;
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SINT:     return 4u;
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R16_FLOAT:         return 2u;
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SINT:           return 1u;
    default:                            return 4u;
    }
}

bool CreateDefaultBuffer(
    ID3D12Device*                           device,
    uint64_t                                sizeBytes,
    D3D12_RESOURCE_FLAGS                    flags,
    D3D12_RESOURCE_STATES                   initState,
    Microsoft::WRL::ComPtr<ID3D12Resource>& outRes
) noexcept {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width            = sizeBytes;
    rd.Height           = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels        = 1u;
    rd.SampleDesc.Count = 1u;
    rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags            = flags;
    return SUCCEEDED(device->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd, initState, nullptr, IID_PPV_ARGS(outRes.ReleaseAndGetAddressOf())
    ));
}

} // namespace

ActorGeometryCapture& ActorGeometryCapture::Instance() noexcept {
    static ActorGeometryCapture* sInstance = new ActorGeometryCapture();
    return *sInstance;
}

bool ActorGeometryCapture::Initialize(ID3D12Device* device) noexcept {
    if (mInitialized) return true;
    if (device == nullptr) return false;

    Microsoft::WRL::ComPtr<ID3D12Device5> dev5;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dev5)))) {
        return false;
    }
    mDevice = device;

    // 6-param root signature: 28 DWORD root constants + 1 Root CBV + 3 Root SRVs + 1 Root UAV
    D3D12_ROOT_PARAMETER params[6]{};
    params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0u;
    params[0].Constants.RegisterSpace  = 0u;
    params[0].Constants.Num32BitValues = 28u;
    params[0].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor.ShaderRegister = 1u;
    params[1].Descriptor.RegisterSpace  = 0u;
    params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    for (UINT i = 0u; i < 3u; ++i) {
        params[2u + i].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[2u + i].Descriptor.ShaderRegister = i;
        params[2u + i].Descriptor.RegisterSpace  = 0u;
        params[2u + i].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
    }

    params[5].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[5].Descriptor.ShaderRegister = 0u;
    params[5].Descriptor.RegisterSpace  = 0u;
    params[5].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters = 6u;
    rsDesc.pParameters   = params;
    rsDesc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    Microsoft::WRL::ComPtr<ID3DBlob> sigBlob, errBlob;
    if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob))) {
        return false;
    }
    if (FAILED(device->CreateRootSignature(0u, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&mRootSig)))) {
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature = mRootSig.Get();
    psoDesc.CS             = { kActorSkinDXIL, sizeof(kActorSkinDXIL) };
    if (FAILED(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&mPso)))) {
        return false;
    }

    const uint64_t vertBytes = static_cast<uint64_t>(kMaxActorTris) * 36ull;
    if (!CreateDefaultBuffer(device, vertBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mSkinnedVertBuffer)) {
        return false;
    }
    if (!CreateDefaultBuffer(device, 256ull, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mDummySrvBuffer)) {
        return false;
    }

    D3D12_RAYTRACING_GEOMETRY_DESC gDesc{};
    gDesc.Type                                 = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    gDesc.Flags                                = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    gDesc.Triangles.VertexFormat               = DXGI_FORMAT_R32G32B32_FLOAT;
    gDesc.Triangles.VertexCount                = kMaxActorTris * 3u;
    gDesc.Triangles.VertexBuffer.StartAddress  = mSkinnedVertBuffer->GetGPUVirtualAddress();
    gDesc.Triangles.VertexBuffer.StrideInBytes = 12u;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    inputs.NumDescs       = 1u;
    inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.pGeometryDescs = &gDesc;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
    dev5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
    if (prebuild.ResultDataMaxSizeInBytes == 0ull || prebuild.ScratchDataSizeInBytes == 0ull) {
        return false;
    }

    mBlasScratchBytes = prebuild.ScratchDataSizeInBytes;
    if (!CreateDefaultBuffer(device, mBlasScratchBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, mActorBlasScratch)) {
        return false;
    }
    for (uint32_t i = 0u; i < kBlasSlots; ++i) {
        if (!CreateDefaultBuffer(device, prebuild.ResultDataMaxSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, mActorBlasBuffer[i])) {
            return false;
        }
    }

    mInitialized = true;
    return true;
}

void ActorGeometryCapture::Shutdown() noexcept {
    mInitialized = false;
    for (auto& b : mActorBlasBuffer) b.Reset();
    mActorBlasScratch.Reset();
    mDummySrvBuffer.Reset();
    mSkinnedVertBuffer.Reset();
    mPso.Reset();
    mRootSig.Reset();
    mDevice.Reset();
    {
        std::unique_lock<std::shared_mutex> lk(mPsoMutex);
        mPsoLayouts.clear();
        mPsoLayoutVersion.fetch_add(1ull, std::memory_order_release);
    }
    ClearCbvDescriptorMap();
    ResetFrameCaptures();
}

void ActorGeometryCapture::RegisterActorPso(
    ID3D12PipelineState*           pso,
    const D3D12_INPUT_LAYOUT_DESC& inputLayout,
    const D3D12_SHADER_BYTECODE&   vsBytecode
) noexcept {
    if (pso == nullptr || inputLayout.pInputElementDescs == nullptr || inputLayout.NumElements == 0u) return;

    ActorPsoLayout layout{};
    // Verified across all ActorPrepass.material.bin VS variants:
    //   - Deferred MV variants (PrevWorld at 384, Bones at 448 -> reg 28): BytecodeLength 8956..9448 (>= 8000 B)
    //   - Non-MV variants (no PrevWorld, Bones at 384 -> reg 24): BytecodeLength 7296..7424 (< 8000 B)
    layout.bonesRegBase = 28u;
    if (vsBytecode.pShaderBytecode != nullptr && vsBytecode.BytecodeLength > 0u) {
        bool hasPrevWorld = false;
        const auto* bytes = static_cast<const uint8_t*>(vsBytecode.pShaderBytecode);
        static constexpr char kNeedle[] = "PrevWorld";
        if (vsBytecode.BytecodeLength >= 9u) {
            for (size_t i = 0u; i + 9u <= vsBytecode.BytecodeLength; ++i) {
                if (std::memcmp(bytes + i, kNeedle, 9u) == 0) { hasPrevWorld = true; break; }
            }
        }
        layout.bonesRegBase = (hasPrevWorld || vsBytecode.BytecodeLength >= 8000u) ? 28u : 24u;
    }
    uint32_t slotRunningOff[16]{};
    bool hasPos = false;
    bool hasT5 = false, hasT6 = false, hasT7 = false;

    for (UINT i = 0u; i < inputLayout.NumElements; ++i) {
        const auto& el = inputLayout.pInputElementDescs[i];
        if (el.SemanticName == nullptr || el.InputSlot >= 16u) continue;
        const uint32_t byteOff = (el.AlignedByteOffset == D3D12_APPEND_ALIGNED_ELEMENT)
            ? slotRunningOff[el.InputSlot]
            : el.AlignedByteOffset;
        slotRunningOff[el.InputSlot] = byteOff + DxgiFormatByteSize(el.Format);

        if (_stricmp(el.SemanticName, "POSITION") == 0 && el.SemanticIndex == 0u) {
            layout.posSlot   = el.InputSlot;
            layout.posOffset = byteOff;
            if (el.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) layout.posFmt = 1u;
            else if (el.Format == DXGI_FORMAT_R16G16B16A16_SNORM) layout.posFmt = 2u;
            else layout.posFmt = 0u;
            hasPos = true;
        } else if (_stricmp(el.SemanticName, "BLENDINDICES") == 0 && el.SemanticIndex == 0u) {
            layout.boneSlot   = el.InputSlot;
            layout.boneOffset = byteOff;
            if (el.Format == DXGI_FORMAT_R16_SINT || el.Format == DXGI_FORMAT_R16_UINT || el.Format == DXGI_FORMAT_R16G16B16A16_UINT) layout.boneFmt = 1u;
            else if (el.Format == DXGI_FORMAT_R8G8B8A8_UINT || el.Format == DXGI_FORMAT_R8_UINT) layout.boneFmt = 2u;
            else if (el.Format == DXGI_FORMAT_R32_FLOAT) layout.boneFmt = 3u;
            else layout.boneFmt = 0u;
            layout.hasBone = true;
        } else if (_stricmp(el.SemanticName, "TEXCOORD") == 0) {
            if (el.SemanticIndex == 7u) { layout.instSlot = el.InputSlot; layout.instOff0 = byteOff; hasT7 = true; }
            else if (el.SemanticIndex == 6u) { layout.instSlot = el.InputSlot; layout.instOff1 = byteOff; hasT6 = true; }
            else if (el.SemanticIndex == 5u) { layout.instSlot = el.InputSlot; layout.instOff2 = byteOff; hasT5 = true; }
        }
    }

    layout.isInstanced = (hasT5 && hasT6 && hasT7);
    layout.valid = hasPos;
    if (layout.valid) {
        std::unique_lock<std::shared_mutex> lk(mPsoMutex);
        mPsoLayouts[pso] = layout;
        mPsoLayoutVersion.fetch_add(1ull, std::memory_order_release);
    }
}

bool ActorGeometryCapture::LookupActorPsoLayout(ID3D12PipelineState* pso, ActorPsoLayout& outLayout) const noexcept {
    if (pso == nullptr) return false;
    struct ActPsoEnt { ID3D12PipelineState* k; ActorPsoLayout v; bool hitValid; };
    static thread_local uint64_t  tl_ActPsoVer = 0ull;
    static thread_local ActPsoEnt tl_ActCache[8]{};
    static thread_local uint32_t  tl_ActCur = 0u;
    const uint64_t curVer = mPsoLayoutVersion.load(std::memory_order_acquire);
    if (tl_ActPsoVer != curVer) { for (auto& e : tl_ActCache) { e.k = nullptr; e.hitValid = false; } tl_ActPsoVer = curVer; tl_ActCur = 0u; }
    for (uint32_t i = 0u; i < 8u; ++i) {
        if (tl_ActCache[i].k == pso) { if (tl_ActCache[i].hitValid) outLayout = tl_ActCache[i].v; return tl_ActCache[i].hitValid; }
    }
    ActorPsoLayout found{};
    bool ok = false;
    {
        std::shared_lock<std::shared_mutex> lk(mPsoMutex);
        auto it = mPsoLayouts.find(pso);
        if (it != mPsoLayouts.end() && it->second.valid) { found = it->second; ok = true; }
    }
    tl_ActCache[tl_ActCur & 7u] = { pso, found, ok };
    ++tl_ActCur;
    if (ok) outLayout = found;
    return ok;
}

void ActorGeometryCapture::RecordCbvDescriptor(SIZE_T cpuDescPtr, D3D12_GPU_VIRTUAL_ADDRESS gpuVa) noexcept {
    if (cpuDescPtr == 0u) return;
    std::unique_lock<std::shared_mutex> lk(mCbvMutex);
    if (mCpuCbvMap.size() > 65536u) mCpuCbvMap.clear();
    mCpuCbvMap[cpuDescPtr] = gpuVa;
}

void ActorGeometryCapture::CopyCbvDescriptors(SIZE_T dstStart, SIZE_T srcStart, uint32_t count, uint32_t incSize) noexcept {
    if (dstStart == 0u || srcStart == 0u || count == 0u || incSize == 0u) return;
    std::unique_lock<std::shared_mutex> lk(mCbvMutex);
    for (uint32_t i = 0u; i < count; ++i) {
        auto it = mCpuCbvMap.find(srcStart + static_cast<SIZE_T>(i) * incSize);
        if (it != mCpuCbvMap.end()) {
            mCpuCbvMap[dstStart + static_cast<SIZE_T>(i) * incSize] = it->second;
        }
    }
}

D3D12_GPU_VIRTUAL_ADDRESS ActorGeometryCapture::LookupCbvDescriptor(SIZE_T cpuDescPtr) const noexcept {
    if (cpuDescPtr == 0u) return 0ull;
    std::shared_lock<std::shared_mutex> lk(mCbvMutex);
    auto it = mCpuCbvMap.find(cpuDescPtr);
    return (it != mCpuCbvMap.end()) ? it->second : 0ull;
}

void ActorGeometryCapture::ClearCbvDescriptorMap() noexcept {
    std::unique_lock<std::shared_mutex> lk(mCbvMutex);
    mCpuCbvMap.clear();
}

void ActorGeometryCapture::OnCmdListReset(ID3D12GraphicsCommandList* cmdList) noexcept {
    if (cmdList == nullptr) return;
    std::lock_guard<std::mutex> lk(mDrawsMutex);
    auto it = mCmdListDraws.find(cmdList);
    if (it != mCmdListDraws.end()) {
        it->second.draws.clear();
    }
}

void ActorGeometryCapture::CaptureDraw(ID3D12GraphicsCommandList* cmdList, const CapturedActorDraw& draw) noexcept {
    if (cmdList == nullptr) return;
    if (draw.indexCountPerInst > 30000u || draw.instanceCount == 0u || draw.instanceCount > 512u ||
        draw.vbStride < 24u || draw.vbStride > 128u) {
        return;
    }
    const uint32_t curEpoch = mFrameEpoch.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lk(mDrawsMutex);
    auto& bucket = mCmdListDraws[cmdList];
    if (bucket.frameEpoch != curEpoch) {
        bucket.draws.clear();
        bucket.frameEpoch = curEpoch;
    }
    if (bucket.draws.capacity() < 32u) {
        bucket.draws.reserve(64u);
    }
    if (bucket.draws.size() < kMaxActorDrawsPerList) {
        bucket.draws.push_back(draw);
    }
}

void ActorGeometryCapture::ResetFrameCaptures() noexcept {
    mFrameEpoch.fetch_add(1u, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> lk(mDrawsMutex);
    mCmdListDraws.clear();
    mDiagLogCount = 0u;
}

ActorBlasResult ActorGeometryCapture::DispatchAndBuildBlas(
    ID3D12GraphicsCommandList* cmdList,
    ID3D12CommandList* const*  submittedLists,
    uint32_t                   actorStartIdx,
    uint32_t                   opaqueDoneIdx,
    const float                cameraPos[3],
    uint32_t                   frameSlot
) noexcept {
    ActorBlasResult res{};
    if (cmdList == nullptr || !mInitialized || submittedLists == nullptr || actorStartIdx > opaqueDoneIdx) {
        return res;
    }
    if (!core::SettingsStore::Instance().Snapshot().gpuActorShadows) {
        return res;
    }

    mFrameDraws.clear();
    auto& frameDraws = mFrameDraws;
    uint32_t matchedCmdLists = 0u;
    const uint32_t curEpoch = mFrameEpoch.fetch_add(1u, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lk(mDrawsMutex);
        for (uint32_t i = actorStartIdx; i <= opaqueDoneIdx; ++i) {
            auto* gcl = static_cast<ID3D12GraphicsCommandList*>(submittedLists[i]);
            auto it = mCmdListDraws.find(gcl);
            if (it != mCmdListDraws.end()) {
                if (it->second.frameEpoch == curEpoch && !it->second.draws.empty()) {
                    ++matchedCmdLists;
                    for (const auto& d : it->second.draws) {
                        if (frameDraws.size() >= kMaxActorDraws) break;
                        frameDraws.push_back(d);
                    }
                }
                it->second.draws.clear();
            }
        }
        // Purge any unconsumed command-list buckets from this/previous epochs so closed/offscreen lists never leak.
        for (auto it = mCmdListDraws.begin(); it != mCmdListDraws.end(); ) {
            if (it->second.frameEpoch <= curEpoch) {
                it = mCmdListDraws.erase(it);
            } else {
                ++it;
            }
        }
    }
    const uint32_t drawCount = static_cast<uint32_t>(frameDraws.size());
    if (drawCount == 0u) {
        return res;
    }

    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> cmdList4;
    if (FAILED(cmdList->QueryInterface(IID_PPV_ARGS(&cmdList4)))) {
        return res;
    }

    // Validate draws & compute total triangle count
    uint32_t validDraws  = 0u;
    uint32_t totalTris   = 0u;
    uint32_t maxDrawTris = 0u;
    uint32_t instCount   = 0u;
    uint32_t nonInstCnt  = 0u;
    uint32_t rootCbvCnt  = 0u;
    uint32_t tblCbvCnt   = 0u;
    uint32_t firstPosFmt = 0u, firstBoneFmt = 0u, firstStride = 0u, firstBonesBase = 28u;

    uint32_t validIndices[kMaxActorDraws]{};
    uint32_t triOffsets[kMaxActorDraws]{};
    uint32_t triCounts[kMaxActorDraws]{};

    for (uint32_t i = 0u; i < drawCount; ++i) {
        const auto& d = frameDraws[i];
        if (!d.layout.valid || d.cb0GpuVa == 0ull || d.vbGpuVa == 0ull ||
            d.vbSizeBytes == 0u || d.vbStride < 24u || d.vbStride > 128u ||
            d.indexCountPerInst > 30000u || d.instanceCount == 0u || d.instanceCount > 512u ||
            (d.cb0GpuVa & 3ull) != 0ull || (d.vbGpuVa & 3ull) != 0ull) {
            continue;
        }
        if (d.isIndexed && (d.ibGpuVa == 0ull || d.ibSizeBytes == 0u || (d.ibGpuVa & 3ull) != 0ull)) {
            continue;
        }
        const uint32_t trisPerInst = d.indexCountPerInst / 3u;
        const uint32_t insts       = std::max(d.instanceCount, 1u);
        const uint32_t tris        = trisPerInst * insts;
        if (tris == 0u || tris > 24000u || totalTris + tris > kMaxActorTris) {
            continue;
        }
        maxDrawTris = std::max(maxDrawTris, tris);
        if (validDraws == 0u) {
            firstPosFmt    = d.layout.posFmt;
            firstBoneFmt   = d.layout.boneFmt;
            firstStride    = d.vbStride;
            firstBonesBase = d.layout.bonesRegBase;
        }
        if (d.layout.isInstanced) ++instCount; else ++nonInstCnt;
        if (d.cbvFromTable) ++tblCbvCnt; else ++rootCbvCnt;

        validIndices[validDraws] = i;
        triOffsets[validDraws]   = totalTris;
        triCounts[validDraws]    = tris;
        totalTris += tris;
        ++validDraws;
    }

    if (validDraws == 0u || totalTris == 0u) {
        return res;
    }

    // Transition mSkinnedVertBuffer NON_PIXEL_SHADER_RESOURCE -> UNORDERED_ACCESS
    D3D12_RESOURCE_BARRIER bToUav{};
    bToUav.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bToUav.Transition.pResource   = mSkinnedVertBuffer.Get();
    bToUav.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    bToUav.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    bToUav.Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    cmdList->ResourceBarrier(1u, &bToUav);

    cmdList->SetComputeRootSignature(mRootSig.Get());
    cmdList->SetPipelineState(mPso.Get());
    cmdList->SetComputeRootUnorderedAccessView(5u, mSkinnedVertBuffer->GetGPUVirtualAddress());

    const D3D12_GPU_VIRTUAL_ADDRESS dummyVa = mDummySrvBuffer->GetGPUVirtualAddress();
    for (uint32_t k = 0u; k < validDraws; ++k) {
        const auto& d = frameDraws[validIndices[k]];
        ActorSkinConstants c{};
        c.triCount          = triCounts[k];
        c.startIndex        = d.startIndex;
        c.baseVertex        = d.baseVertex;
        c.startInstance     = d.startInstance;
        c.indexCountPerInst = d.indexCountPerInst;
        c.isIndexed         = d.isIndexed ? 1u : 0u;
        c.is16BitIndex      = d.is16BitIndex ? 1u : 0u;
        c.isInstanced       = (d.layout.isInstanced && d.instVbGpuVa != 0ull) ? 1u : 0u;
        c.vbStride          = d.vbStride;
        c.vbSizeBytes       = d.vbSizeBytes;
        c.posOffset         = d.layout.posOffset;
        c.posFmt            = d.layout.posFmt;
        c.boneOffset        = d.layout.boneOffset;
        c.boneFmt           = d.layout.boneFmt;
        c.hasBone           = d.layout.hasBone ? 1u : 0u;
        c.ibSizeBytes       = d.ibSizeBytes;
        c.instStride        = d.instVbStride;
        c.instSizeBytes     = d.instVbSizeBytes;
        c.instOff0          = d.layout.instOff0;
        c.instOff1          = d.layout.instOff1;
        c.instOff2          = d.layout.instOff2;
        c.outTriOffset      = triOffsets[k];
        c.coordMode         = 0u; // RenderDragon ActorPrepass u_model[0] is camera-relative
        c.bonesRegOff       = d.layout.bonesRegBase;
        c.camPosX           = cameraPos[0];
        c.camPosY           = cameraPos[1];
        c.camPosZ           = cameraPos[2];
        c.pad0              = 0u;

        cmdList->SetComputeRoot32BitConstants(0u, 28u, &c, 0u);
        cmdList->SetComputeRootConstantBufferView(1u, d.cb0GpuVa);
        cmdList->SetComputeRootShaderResourceView(2u, d.vbGpuVa);
        cmdList->SetComputeRootShaderResourceView(3u, (d.isIndexed && d.ibGpuVa != 0ull) ? d.ibGpuVa : dummyVa);
        cmdList->SetComputeRootShaderResourceView(4u, (c.isInstanced != 0u) ? d.instVbGpuVa : dummyVa);
        cmdList->Dispatch((triCounts[k] + 63u) / 64u, 1u, 1u);
    }

    // Transition mSkinnedVertBuffer UNORDERED_ACCESS -> NON_PIXEL_SHADER_RESOURCE
    D3D12_RESOURCE_BARRIER bToSrv = bToUav;
    std::swap(bToSrv.Transition.StateBefore, bToSrv.Transition.StateAfter);
    cmdList->ResourceBarrier(1u, &bToSrv);

    // Build per-frame PREFER_FAST_BUILD dynamic entity BLAS
    const uint32_t blasSlot = frameSlot % kBlasSlots;
    D3D12_RAYTRACING_GEOMETRY_DESC gDesc{};
    gDesc.Type                                 = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    gDesc.Flags                                = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    gDesc.Triangles.VertexFormat               = DXGI_FORMAT_R32G32B32_FLOAT;
    gDesc.Triangles.VertexCount                = totalTris * 3u;
    gDesc.Triangles.VertexBuffer.StartAddress  = mSkinnedVertBuffer->GetGPUVirtualAddress();
    gDesc.Triangles.VertexBuffer.StrideInBytes = 12u;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
    buildDesc.Inputs.Type                      = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    buildDesc.Inputs.Flags                     = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    buildDesc.Inputs.NumDescs                  = 1u;
    buildDesc.Inputs.DescsLayout               = D3D12_ELEMENTS_LAYOUT_ARRAY;
    buildDesc.Inputs.pGeometryDescs            = &gDesc;
    buildDesc.DestAccelerationStructureData    = mActorBlasBuffer[blasSlot]->GetGPUVirtualAddress();
    buildDesc.ScratchAccelerationStructureData = mActorBlasScratch->GetGPUVirtualAddress();
    cmdList4->BuildRaytracingAccelerationStructure(&buildDesc, 0u, nullptr);

    D3D12_RESOURCE_BARRIER blasUav{};
    blasUav.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    blasUav.UAV.pResource = mActorBlasBuffer[blasSlot].Get();
    cmdList->ResourceBarrier(1u, &blasUav);

    if (mDiagLogCount < 5u) {
        ++mDiagLogCount;
        char buf[256]{};
        std::snprintf(
            buf, sizeof(buf),
            "[ACTOR_CAP] draws=%u valid=%u tris=%u inst=%u nonInst=%u cbvSrc=(root:%u tbl:%u) posFmt=%u boneFmt=%u stride=%u bonesBase=%u",
            drawCount, validDraws, totalTris, instCount, nonInstCnt, rootCbvCnt, tblCbvCnt,
            firstPosFmt, firstBoneFmt, firstStride, firstBonesBase
        );
        core::AsyncLogger::Instance().LogCalibration(buf);
    }
    static bool sLoggedSpike = false;
    if (!sLoggedSpike && (drawCount > 400u || totalTris > 60000u)) {
        sLoggedSpike = true;
        char sbuf[192]{};
        std::snprintf(
            sbuf, sizeof(sbuf),
            "[ACTOR_CAP_SPIKE] draws=%u valid=%u tris=%u cmdLists=%u maxDrawTris=%u",
            drawCount, validDraws, totalTris, matchedCmdLists, maxDrawTris
        );
        core::AsyncLogger::Instance().LogCalibration(sbuf);
    }

    res.blasVa       = buildDesc.DestAccelerationStructureData;
    res.triCount     = totalTris;
    res.drawCount    = validDraws;
    res.cmdListCount = matchedCmdLists;
    return res;
}

} // namespace vibrantpt::dxr
