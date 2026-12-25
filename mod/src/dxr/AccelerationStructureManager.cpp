#include "dxr/AccelerationStructureManager.h"
#include "core/SettingsStore.h"
#include "interop/InteropHost.h"

#include "hook/D3D12Runtime.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace vibrantpt::dxr {

static std::atomic<void (*)(int32_t, int32_t, int32_t) noexcept> g_SubchunkEvictedCb{ nullptr };

void AccelerationStructureManager::SetSubchunkEvictedCallback(void (*fn)(int32_t, int32_t, int32_t) noexcept) noexcept {
    g_SubchunkEvictedCb.store(fn, std::memory_order_release);
}

namespace {

std::atomic<uint64_t> g_ActiveGpuActorBlasVa{ 0ull };
std::atomic<uint32_t> g_ActiveGpuActorTriCount{ 0u };

uint64_t AlignUp64(uint64_t value, uint64_t alignment) noexcept {
    return (value + alignment - 1ull) & ~(alignment - 1ull);
}

bool CreateBuffer(
    ID3D12Device*                           device,
    uint64_t                                byteSize,
    D3D12_HEAP_TYPE                         heapType,
    D3D12_RESOURCE_FLAGS                    flags,
    D3D12_RESOURCE_STATES                   initialState,
    Microsoft::WRL::ComPtr<ID3D12Resource>& outResource
) {
    D3D12_HEAP_PROPERTIES heapProps{};
    heapProps.Type                 = heapType;
    heapProps.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Alignment          = 0;
    desc.Width              = std::max<uint64_t>(byteSize, 256ull);
    desc.Height             = 1;
    desc.DepthOrArraySize   = 1;
    desc.MipLevels          = 1;
    desc.Format             = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count   = 1;
    desc.SampleDesc.Quality = 0;
    desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags              = flags;

    return SUCCEEDED(device->CreateCommittedResource(
        &heapProps,
        D3D12_HEAP_FLAG_NONE,
        &desc,
        initialState,
        nullptr,
        IID_PPV_ARGS(outResource.ReleaseAndGetAddressOf())
    ));
}

uint32_t MaskForClass(GeometryClass gc) noexcept {
    switch (gc) {
    case GeometryClass::Opaque: return abi::kRayMaskOpaque;
    case GeometryClass::Cutout: return abi::kRayMaskCutout;
    case GeometryClass::Water:  return abi::kRayMaskWater;
    case GeometryClass::Entity: return abi::kRayMaskEntity;
    default:                    return abi::kRayMaskOpaque;
    }
}

uint32_t InstanceFlagsBitfieldForClass(GeometryClass gc) noexcept {
    switch (gc) {
    case GeometryClass::Cutout: return 1u << 0;
    case GeometryClass::Water:  return 1u << 1;
    case GeometryClass::Entity: return 1u << 2;
    case GeometryClass::Opaque:
    default:                    return 0u;
    }
}

void TransitionPools(
    ID3D12GraphicsCommandList* cmdList,
    ID3D12Resource*            vertexPool,
    ID3D12Resource*            indexPool,
    D3D12_RESOURCE_STATES      beforeState,
    D3D12_RESOURCE_STATES      afterState
) {
    if (cmdList == nullptr || beforeState == afterState) {
        return;
    }
    D3D12_RESOURCE_BARRIER barriers[2]{};
    barriers[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barriers[0].Transition.pResource   = vertexPool;
    barriers[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barriers[0].Transition.StateBefore = beforeState;
    barriers[0].Transition.StateAfter  = afterState;
    barriers[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barriers[1].Transition.pResource   = indexPool;
    barriers[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barriers[1].Transition.StateBefore = beforeState;
    barriers[1].Transition.StateAfter  = afterState;
    cmdList->ResourceBarrier(2u, barriers);
}

} // namespace

bool AccelerationStructureManager::Initialize(ID3D12Device* device, const BlasBudgetConfig& config) {
    if (device == nullptr) {
        return false;
    }

    Shutdown();
    mConfig = config;

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 opts5{};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opts5, sizeof(opts5))) ||
        opts5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) {
        mDxrSupported = false;
        return false;
    }

    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&mDevice5)))) {
        mDxrSupported = false;
        return false;
    }

    // VRAM-budget-aware pool sizing (keeps RTX 3050 Laptop 4GB comfortably inside local GDDR6 budget!)
    uint32_t vramBudgetMb = 0u;
    {
        Microsoft::WRL::ComPtr<IDXGIFactory4> fac;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&fac))) && fac) {
            const LUID luid = device->GetAdapterLuid();
            Microsoft::WRL::ComPtr<IDXGIAdapter3> adp;
            if (SUCCEEDED(fac->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adp))) && adp) {
                DXGI_QUERY_VIDEO_MEMORY_INFO vmi{};
                if (SUCCEEDED(adp->QueryVideoMemoryInfo(0u, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi))) {
                    vramBudgetMb = static_cast<uint32_t>(vmi.Budget / (1024ull * 1024ull));
                }
            }
        }
    }
    const auto initSettings = core::SettingsStore::Instance().Snapshot();
    const bool isLowVram = initSettings.simulate4GbVram || (vramBudgetMb > 0u && vramBudgetMb <= 5120u);
    interop::InteropHost::Instance().SetVramTier(isLowVram ? 1u : 0u);
    const uint32_t vertPoolBytes  = isLowVram ? (64u * 1024u * 1024u)  : (224u * 1024u * 1024u);
    const uint32_t idxPoolBytes   = isLowVram ? (32u * 1024u * 1024u)  : (96u * 1024u * 1024u);
    const uint32_t stagePoolBytes = isLowVram ? (8u * 1024u * 1024u)   : (16u * 1024u * 1024u);
    mBlasFreePoolMaxCount         = isLowVram ? 96u : 256u;
    mBlasFreePoolMaxBytes         = isLowVram ? (16ull * 1024ull * 1024ull) : (48ull * 1024ull * 1024ull);
    if (isLowVram) {
        mConfig.maxTlasInstances        = std::min(mConfig.maxTlasInstances, 4096u);
        mConfig.maxScratchBytesPerFrame = std::min<uint64_t>(mConfig.maxScratchBytesPerFrame, 8ull * 1024ull * 1024ull);
    } else {
        mConfig.maxTlasInstances        = std::min(mConfig.maxTlasInstances, 8192u);
        mConfig.maxScratchBytesPerFrame = std::min<uint64_t>(mConfig.maxScratchBytesPerFrame, 12ull * 1024ull * 1024ull);
    }

    if (!mGeometryPool.Initialize(mDevice5.Get(), vertPoolBytes, idxPoolBytes, 65536u, stagePoolBytes)) {
        Shutdown();
        return false;
    }

    mBlasScratchSize   = std::max<uint64_t>(mConfig.maxScratchBytesPerFrame, 8ull * 1024ull * 1024ull);
    mInstDescSlotBytes = AlignUp64(static_cast<uint64_t>(mConfig.maxTlasInstances) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC), 256ull);
    mMetaSlotBytes     = AlignUp64(static_cast<uint64_t>(mConfig.maxTlasInstances) * sizeof(abi::InstanceMetadata), 256ull);

    const uint64_t totalInstDescBytes = static_cast<uint64_t>(kDirectFrameSlots) * mInstDescSlotBytes;
    const uint64_t totalMetaBytes     = static_cast<uint64_t>(kDirectFrameSlots) * mMetaSlotBytes;

    mTlasBufferSize  = 4ull * 1024ull * 1024ull;
    mTlasScratchSize = 4ull * 1024ull * 1024ull;
    const uint64_t compactQueryBytes = static_cast<uint64_t>(kCompactionRingSlots) * static_cast<uint64_t>(kMaxCompactionQueries) * sizeof(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC);

    const bool ok =
        CreateBuffer(mDevice5.Get(), mBlasScratchSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, mBlasScratch) &&
        CreateBuffer(mDevice5.Get(), mTlasBufferSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, mTlasBuffer) &&
        CreateBuffer(mDevice5.Get(), mTlasScratchSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, mTlasScratch) &&
        CreateBuffer(mDevice5.Get(), totalInstDescBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, mInstanceDescUpload) &&
        CreateBuffer(mDevice5.Get(), mMetaSlotBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mInstanceMetadataDefault) &&
        CreateBuffer(mDevice5.Get(), totalMetaBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, mInstanceMetadataUpload) &&
        CreateBuffer(mDevice5.Get(), compactQueryBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, mCompactionSizeBuffer) &&
        CreateBuffer(mDevice5.Get(), compactQueryBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, mCompactionReadback);

    if (!ok) {
        Shutdown();
        return false;
    }

    const D3D12_RANGE emptyRange{ 0, 0 };
    if (FAILED(mInstanceDescUpload->Map(0, &emptyRange, reinterpret_cast<void**>(&mMappedInstanceDescs))) ||
        FAILED(mInstanceMetadataUpload->Map(0, &emptyRange, reinterpret_cast<void**>(&mMappedMetadata)))) {
        Shutdown();
        return false;
    }

    mDirectFrameCounter.store(0ull, std::memory_order_release);
    mActiveInstanceCount = 0u;
    mDxrSupported        = true;
    return true;
}

void AccelerationStructureManager::Shutdown() noexcept {
    if (mInstanceDescUpload && mMappedInstanceDescs != nullptr) {
        mInstanceDescUpload->Unmap(0, nullptr);
        mMappedInstanceDescs = nullptr;
    }
    if (mInstanceMetadataUpload && mMappedMetadata != nullptr) {
        mInstanceMetadataUpload->Unmap(0, nullptr);
        mMappedMetadata = nullptr;
    }

    {
        std::lock_guard<std::mutex> lock(mDataMutex);
        mSubchunks.clear();
        mPendingSubchunks.clear();
        mBlasFreePool.clear();
        mBlasFreePoolCount = 0u;
        mBlasFreePoolBytes = 0ull;
        mUrgentKeys.clear();
        mEntities.clear();
        mPendingEntities.clear();
        mSharedEntityBlas    = {};
        mHasSharedEntityBlas = false;
        mRetiredDirect.clear(); mBlasDestroyQueue.clear(); mPendingCompactions.clear(); mCompactedBlasArenas.clear();
        mCompactedBlasSavedBytes = 0ull; mCompactedBlasCount = 0u;
        mRankedPendingScratch.clear();
        mQueuedBuildsScratch.clear();
        mEvictKeysScratch.clear();
    }

    mGeometryPool.Shutdown();

    mBlasScratch.Reset();
    mTlasBuffer.Reset();
    mTlasScratch.Reset();
    mInstanceDescUpload.Reset();
    mInstanceMetadataDefault.Reset();
    mInstanceMetadataUpload.Reset();
    mCompactionSizeBuffer.Reset();
    mCompactionReadback.Reset();
    mDevice5.Reset();

    mBlasScratchSize     = 0u;
    mTlasBufferSize      = 0u;
    mTlasScratchSize     = 0u;
    mInstDescSlotBytes   = 0u;
    mMetaSlotBytes       = 0u;
    mDirectFrameCounter.store(0ull, std::memory_order_release);
    mDxrSupported        = false;
    mActiveInstanceCount = 0u;
}

void AccelerationStructureManager::SubmitSubchunkMesh(const SubchunkKey& key, SubchunkMeshData mesh, bool urgent, bool fromBlockEdit) {
    if (mGeometryPool.SetSubchunkEmissiveLights(key, mesh.emissiveLights) && fromBlockEdit) {
        mUrgentEmissiveChange.store(true, std::memory_order_release);
    }

    std::lock_guard<std::mutex> lock(mDataMutex);
    mPendingSubchunks[key] = PendingSubchunkBuild{ key, std::move(mesh) };
    if (urgent) {
        mUrgentKeys.insert(key);
    }
}

void AccelerationStructureManager::RemoveSubchunk(const SubchunkKey& key, bool fromBlockEdit) {
    if (mGeometryPool.RemoveSubchunkEmissiveLights(key) && fromBlockEdit) {
        mUrgentEmissiveChange.store(true, std::memory_order_release);
    }

    std::lock_guard<std::mutex> lock(mDataMutex);
    mPendingSubchunks.erase(key);
    mUrgentKeys.erase(key);

    auto it = mSubchunks.find(key);
    if (it != mSubchunks.end()) {
        ++mTlasGeometryGen;
        for (size_t i = 0; i < 3; ++i) {
            if (it->second.hasSlice[i]) {
                RetireBlasEntry(it->second.slices[i]);
            }
        }
        mSubchunks.erase(it);
    }
}

void AccelerationStructureManager::ClearAllWorldGeometry() noexcept {
    g_ActiveGpuActorBlasVa.store(0ull, std::memory_order_release);
    g_ActiveGpuActorTriCount.store(0u, std::memory_order_release);
    mUrgentEmissiveChange.store(false, std::memory_order_release);
    mGeometryPool.ClearAllEmissiveLights();

    std::lock_guard<std::mutex> lock(mDataMutex);
    mPendingSubchunks.clear();
    mPendingEntities.clear();
    mPendingCompactions.clear();
    mUrgentKeys.clear();
    for (auto& [key, rec] : mSubchunks) {
        (void)key;
        for (size_t i = 0; i < 3; ++i) {
            if (rec.hasSlice[i]) {
                RetireBlasEntry(rec.slices[i]);
            }
        }
    }
    mSubchunks.clear();
    for (auto& [eid, rec] : mEntities) {
        (void)eid;
        if (rec.hasMesh &&
            (!mHasSharedEntityBlas || rec.blas.blasResource.Get() != mSharedEntityBlas.blasResource.Get())) {
            RetireBlasEntry(rec.blas);
        }
    }
    mEntities.clear();
    mGpuActorBlasVa      = 0ull;
    mGpuActorTriCount    = 0u;
    mActiveInstanceCount = 0u;
    ++mTlasGeometryGen;
}

void AccelerationStructureManager::UpdateDynamicEntity(const DynamicEntityInstance& entity) {
    std::lock_guard<std::mutex> lock(mDataMutex);
    auto& rec = mEntities[entity.entityId];
    std::memcpy(rec.transform3x4, entity.worldTransform3x4, sizeof(rec.transform3x4));

    if (entity.meshDirty && !entity.mesh.Empty()) {
        PendingEntityBuild pending{};
        pending.entityId = entity.entityId;
        std::memcpy(pending.transform3x4, entity.worldTransform3x4, sizeof(pending.transform3x4));
        pending.mesh = entity.mesh;
        mPendingEntities[entity.entityId] = std::move(pending);
    }
}

void AccelerationStructureManager::RemoveDynamicEntity(uint64_t entityId) {
    std::lock_guard<std::mutex> lock(mDataMutex);
    mPendingEntities.erase(entityId);
    auto it = mEntities.find(entityId);
    if (it != mEntities.end()) {
        if (it->second.hasMesh &&
            (!mHasSharedEntityBlas || it->second.blas.blasResource.Get() != mSharedEntityBlas.blasResource.Get())) {
            RetireBlasEntry(it->second.blas);
        }
        mEntities.erase(it);
    }
}

void AccelerationStructureManager::RetireBlasEntry(BlasEntry& entry) {
    if (entry.blasResource || entry.vertAlloc.Valid() || entry.idxAlloc.Valid() || entry.compactedAlloc.Valid()) {
        Microsoft::WRL::ComPtr<ID3D12Resource> ownedRes = (entry.compactedArenaIdx >= 0) ? nullptr : std::move(entry.blasResource);
        const bool canRecycle = (ownedRes != nullptr && entry.vertAlloc.Valid());
        entry.blasResource.Reset();
        const uint64_t curFrame = mDirectFrameCounter.load(std::memory_order_acquire);
        mRetiredDirect.push_back(RetiredBlasResource{ std::move(ownedRes), entry.vertAlloc, entry.idxAlloc, curFrame, entry.compactedArenaIdx, entry.compactedAlloc, canRecycle });
        entry.vertAlloc = {}; entry.idxAlloc = {}; entry.compactedArenaIdx = -1; entry.compactedAlloc = {}; entry.gpuVa = 0ull;
    }
}

namespace {

thread_local std::vector<D3D12_RAYTRACING_INSTANCE_DESC>         sInstStaging;
thread_local std::vector<abi::InstanceMetadata>                  sMetaStaging;
} // namespace

void AccelerationStructureManager::ReclaimDirectRetired() {
    const uint64_t curFrame = mDirectFrameCounter.load(std::memory_order_acquire);
    uint32_t reclaimed = 0u;
    while (!mRetiredDirect.empty() && reclaimed < 16u) {
        auto& front = mRetiredDirect.front();
        if (curFrame < front.retireDirectFrame + 8ull) {
            break;
        }
        ++reclaimed;
        mGeometryPool.DeferFree(front.vertAlloc, front.idxAlloc, curFrame);
        if (front.compactedArenaIdx >= 0 && static_cast<size_t>(front.compactedArenaIdx) < mCompactedBlasArenas.size() && front.compactedAlloc.Valid()) {
            mCompactedBlasArenas[static_cast<size_t>(front.compactedArenaIdx)].allocator.Free(front.compactedAlloc);
        }
        if (front.resource) {
            if (front.recyclableBlas) {
                const uint64_t w = front.resource->GetDesc().Width;
                auto& bucket = mBlasFreePool[w];
                if (mBlasFreePoolCount < mBlasFreePoolMaxCount &&
                    (mBlasFreePoolBytes + w) <= mBlasFreePoolMaxBytes &&
                    w >= 65536ull && w <= (8ull * 1024ull * 1024ull) && bucket.size() < 48u) {
                    bucket.push_back(std::move(front.resource));
                    ++mBlasFreePoolCount;
                    mBlasFreePoolBytes += w;
                } else {
                    mBlasDestroyQueue.push_back(std::move(front.resource));
                }
            } else {
                mBlasDestroyQueue.push_back(std::move(front.resource));
            }
        }
        mRetiredDirect.pop_front();
    }
    mGeometryPool.ReclaimRetired(curFrame);
}

void AccelerationStructureManager::BuildTLASOnDirectList(
    ID3D12GraphicsCommandList* cmdList,
    const float                cameraPos[3]
) {
    if (!mDxrSupported || cmdList == nullptr || !mDevice5) {
        return;
    }

    const float camX = cameraPos ? cameraPos[0] : 0.0f;
    const float camY = cameraPos ? cameraPos[1] : 0.0f;
    const float camZ = cameraPos ? cameraPos[2] : 0.0f;

    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> cmdList4;
    if (FAILED(cmdList->QueryInterface(IID_PPV_ARGS(&cmdList4)))) {
        return;
    }

    const uint64_t curDirectFrame = mDirectFrameCounter.fetch_add(1ull, std::memory_order_acq_rel) + 1ull;
    const uint32_t frameSlot = static_cast<uint32_t>(curDirectFrame % kDirectFrameSlots);

    mGeometryPool.BeginStagingSlot(frameSlot, kDirectFrameSlots);
    mGeometryPool.FlushEmissiveLights(cmdList, cameraPos, frameSlot, kDirectFrameSlots);

    uint32_t instCount = 0u;

    {
        std::lock_guard<std::mutex> lock(mDataMutex);
        ReclaimDirectRetired();

        // Variable RT Chunk Distance eviction every 8 frames
        if ((curDirectFrame & 7ull) == 0ull) {
            const auto stSnap = core::SettingsStore::Instance().Snapshot();
            const bool lowTier = stSnap.simulate4GbVram || (interop::InteropHost::Instance().VramTier() != 0u);
            const int effChunks = (stSnap.rtChunkDistance > 0) ? std::clamp(stSnap.rtChunkDistance, 8, 32) : (lowTier ? 10 : 12);
            const float evictBlocks = std::clamp(static_cast<float>(effChunks + 4) * 16.0f, 176.0f, 576.0f);
            const float kEvictDistSq = evictBlocks * evictBlocks;
            mEvictKeysScratch.clear();
            for (const auto& [k, rec] : mSubchunks) {
                (void)rec;
                const float cx = static_cast<float>(k.cx * 16 + 8) - camX;
                const float cy = static_cast<float>(k.cy * 16 + 8) - camY;
                const float cz = static_cast<float>(k.cz * 16 + 8) - camZ;
                if (cx * cx + cy * cy + cz * cz > kEvictDistSq) {
                    mEvictKeysScratch.push_back(k);
                }
            }
            uint32_t evicted = 0u;
            for (const SubchunkKey& ek : mEvictKeysScratch) {
                if (evicted >= 24u) {
                    break;
                }
                auto it = mSubchunks.find(ek);
                if (it != mSubchunks.end()) {
                    for (size_t i = 0; i < 3; ++i) {
                        if (it->second.hasSlice[i]) {
                            RetireBlasEntry(it->second.slices[i]);
                        }
                    }
                    mSubchunks.erase(it);
                    mGeometryPool.RemoveSubchunkEmissiveLights(ek);
                    if (auto cb = g_SubchunkEvictedCb.load(std::memory_order_acquire); cb != nullptr) {
                        cb(ek.cx, ek.cy, ek.cz);
                    }
                    ++evicted;
                }
            }
        }

        bool        poolsInCopyDest     = false;
        uint64_t    scratchOffset       = 0ull;
        uint32_t    buildsDone          = 0u;
        uint32_t    newBlasAllocsDone   = 0u;
        const char* lastFailReason      = "none";
        mQueuedBuildsScratch.clear();

        auto stageSlice = [&](
            const GeometrySliceData& slice,
            GeometryClass            geomClass,
            const float              origin[3],
            BlasEntry&               outEntry
        ) -> bool {
            if (slice.Empty() || !mBlasScratch) {
                lastFailReason = "empty_or_noscratch";
                return false;
            }

            if (!poolsInCopyDest) {
                TransitionPools(
                    cmdList4.Get(),
                    mGeometryPool.VertexPoolResource(),
                    mGeometryPool.IndexPoolResource(),
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_COPY_DEST
                );
                poolsInCopyDest = true;
            }

            const uint32_t vertBytes = static_cast<uint32_t>(slice.vertices.size() * sizeof(ChunkVertex));
            const uint32_t idxBytes  = static_cast<uint32_t>(slice.indices.size() * sizeof(uint32_t));

            PoolAllocation vertAlloc{};
            PoolAllocation idxAlloc{};
            if (!mGeometryPool.AllocateAndStage(
                    cmdList4.Get(),
                    slice.vertices.data(), vertBytes,
                    slice.indices.data(), idxBytes,
                    vertAlloc, idxAlloc)) {
                lastFailReason = mGeometryPool.LastStageFailReason();
                return false;
            }

            D3D12_RAYTRACING_GEOMETRY_DESC geomDesc{};
            geomDesc.Type                                 = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
            geomDesc.Flags                                = (geomClass == GeometryClass::Opaque)
                                                                ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE
                                                                : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
            geomDesc.Triangles.VertexBuffer.StartAddress  = mGeometryPool.VertexPoolResource()->GetGPUVirtualAddress() + vertAlloc.byteOffset;
            geomDesc.Triangles.VertexBuffer.StrideInBytes = sizeof(ChunkVertex);
            geomDesc.Triangles.VertexFormat               = DXGI_FORMAT_R32G32B32_FLOAT;
            geomDesc.Triangles.VertexCount                = static_cast<UINT>(slice.vertices.size());
            geomDesc.Triangles.IndexBuffer                = mGeometryPool.IndexPoolResource()->GetGPUVirtualAddress() + idxAlloc.byteOffset;
            geomDesc.Triangles.IndexFormat                = DXGI_FORMAT_R32_UINT;
            geomDesc.Triangles.IndexCount                 = static_cast<UINT>(slice.indices.size());

            const bool allowCompact = (geomClass != GeometryClass::Entity);
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
            inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
            inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE | (allowCompact ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE);
            inputs.NumDescs       = 1;
            inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
            inputs.pGeometryDescs = &geomDesc;

            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
            mDevice5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);

            const uint64_t scratchAligned = AlignUp64(scratchOffset, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
            if (scratchAligned + prebuild.ScratchDataSizeInBytes > mBlasScratchSize) {
                lastFailReason = "scratch";
                mGeometryPool.DeferFree(vertAlloc, idxAlloc, curDirectFrame + 4ull);
                return false;
            }

            // Tight linear 64 KB buckets up to 512 KB, 128 KB above (avoids ~35-50% power-of-2 BLAS VRAM waste)
            const uint64_t reqBytes = std::max<uint64_t>(prebuild.ResultDataMaxSizeInBytes, 65536ull);
            const uint64_t bucketBytes = (reqBytes <= 524288ull)
                ? AlignUp64(reqBytes, 65536ull)
                : AlignUp64(reqBytes, 131072ull);
            Microsoft::WRL::ComPtr<ID3D12Resource> blasRes;
            auto poolIt = mBlasFreePool.find(bucketBytes);
            if (poolIt != mBlasFreePool.end() && !poolIt->second.empty()) {
                blasRes = std::move(poolIt->second.back());
                poolIt->second.pop_back();
                if (mBlasFreePoolCount > 0u) {
                    --mBlasFreePoolCount;
                }
                mBlasFreePoolBytes = (mBlasFreePoolBytes >= bucketBytes) ? (mBlasFreePoolBytes - bucketBytes) : 0ull;
            }
            if (!blasRes) {
                if (!CreateBuffer(
                        mDevice5.Get(),
                        bucketBytes,
                        D3D12_HEAP_TYPE_DEFAULT,
                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                        D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                        blasRes)) {
                    lastFailReason = "blasAlloc";
                    mGeometryPool.DeferFree(vertAlloc, idxAlloc, curDirectFrame + 4ull);
                    return false;
                }
                ++newBlasAllocsDone;
            }

            scratchOffset        = scratchAligned + prebuild.ScratchDataSizeInBytes;
            outEntry.geomClass   = geomClass;
            outEntry.vertAlloc   = vertAlloc;
            outEntry.idxAlloc    = idxAlloc;
            outEntry.vertexCount = static_cast<uint32_t>(slice.vertices.size());
            outEntry.indexCount  = static_cast<uint32_t>(slice.indices.size());
            outEntry.origin[0]   = origin[0];
            outEntry.origin[1]   = origin[1];
            outEntry.origin[2]   = origin[2];
            outEntry.blasResource = blasRes;
            outEntry.gpuVa        = blasRes->GetGPUVirtualAddress();

            QueuedBlasBuild q{};
            q.geomDesc      = geomDesc;
            q.inputs        = inputs;
            q.inputs.pGeometryDescs = nullptr;
            q.scratchOffset = scratchAligned;
            q.blasRes       = outEntry.blasResource.Get();
            q.allowCompact  = allowCompact;
            mQueuedBuildsScratch.push_back(q);
            return true;
        };

        // 0. Instant shared unit-cube BLAS for ALL dynamic entities (runs BEFORE subchunks so Elytra flights
        // NEVER starve new-area entity shadows for 15s waiting on 500+ subchunk BLAS builds!)
        if (!mPendingEntities.empty()) {
            const float zeroOrigin[3]{ 0.0f, 0.0f, 0.0f };
            if (!mHasSharedEntityBlas) {
                for (const auto& [eid, pend] : mPendingEntities) {
                    (void)eid;
                    if (!pend.mesh.Empty() && stageSlice(pend.mesh, GeometryClass::Entity, zeroOrigin, mSharedEntityBlas)) {
                        mHasSharedEntityBlas = true;
                        break;
                    }
                }
            }
            if (mHasSharedEntityBlas) {
                for (auto it = mPendingEntities.begin(); it != mPendingEntities.end();) {
                    auto& ent = mEntities[it->first];
                    ent.blas    = mSharedEntityBlas;
                    ent.hasMesh = true;
                    it = mPendingEntities.erase(it);
                }
            }
        }

        // Proactive far-subchunk eviction whenever vpool exceeds 85% so urgent nearby BLAS builds never hit vpool exhaustion
        const uint32_t vCap = mGeometryPool.VertexCapacityBytes();
        if (vCap > 0u && mGeometryPool.VertexUsedBytes() > (vCap / 100u) * 85u && mSubchunks.size() > 64u) {
            std::vector<RankedPending> farList;
            farList.reserve(mSubchunks.size());
            for (const auto& [ek, erec] : mSubchunks) {
                (void)erec;
                const float edx = static_cast<float>(ek.cx * 16 + 8) - camX;
                const float edy = static_cast<float>(ek.cy * 16 + 8) - camY;
                const float edz = static_cast<float>(ek.cz * 16 + 8) - camZ;
                const float ed2 = edx * edx + edy * edy + edz * edz;
                if (ed2 > 96.0f * 96.0f) {
                    farList.push_back(RankedPending{ ek, ed2 });
                }
            }
            const size_t evictCount = std::min<size_t>(farList.size(), 24u);
            if (evictCount > 0u) {
                std::partial_sort(
                    farList.begin(),
                    farList.begin() + static_cast<ptrdiff_t>(evictCount),
                    farList.end(),
                    [](const RankedPending& a, const RankedPending& b) { return a.distSq > b.distSq; }
                );
                for (size_t ei = 0; ei < evictCount; ++ei) {
                    auto eit = mSubchunks.find(farList[ei].key);
                    if (eit != mSubchunks.end()) {
                        for (size_t si = 0; si < 3; ++si) {
                            if (eit->second.hasSlice[si]) {
                                RetireBlasEntry(eit->second.slices[si]);
                            }
                        }
                        mSubchunks.erase(eit);
                        mGeometryPool.RemoveSubchunkEmissiveLights(farList[ei].key);
                        if (auto cb = g_SubchunkEvictedCb.load(std::memory_order_acquire); cb != nullptr) {
                            cb(farList[ei].key.cx, farList[ei].key.cy, farList[ei].key.cz);
                        }
                    }
                }
            }
        }

        // 1. Build pending subchunks nearest to cameraPos within budget
        if (!mPendingSubchunks.empty() && buildsDone < mConfig.maxBlasBuildsPerFrame) {
            mRankedPendingScratch.clear();
            for (const auto& [k, item] : mPendingSubchunks) {
                const float dx = (item.mesh.chunkOrigin[0] + 8.0f) - camX;
                const float dy = (item.mesh.chunkOrigin[1] + 8.0f) - camY;
                const float dz = (item.mesh.chunkOrigin[2] + 8.0f) - camZ;
                const float rankDist = (mUrgentKeys.find(k) != mUrgentKeys.end()) ? -1.0f : (dx * dx + dy * dy + dz * dz);
                mRankedPendingScratch.push_back(RankedPending{ k, rankDist });
            }
            std::sort(mRankedPendingScratch.begin(), mRankedPendingScratch.end(), [](const RankedPending& a, const RankedPending& b) {
                return a.distSq < b.distSq;
            });

            for (const auto& r : mRankedPendingScratch) {
                if (buildsDone >= mConfig.maxBlasBuildsPerFrame ||
                    scratchOffset >= mConfig.maxScratchBytesPerFrame ||
                    (buildsDone > 0u && newBlasAllocsDone >= 3u)) {
                    break;
                }
                auto pIt = mPendingSubchunks.find(r.key);
                if (pIt == mPendingSubchunks.end()) {
                    continue;
                }
                PendingSubchunkBuild pending = std::move(pIt->second);
                const bool wasUrgent = (mUrgentKeys.erase(pending.key) > 0u);
                mPendingSubchunks.erase(pIt);

                const GeometrySliceData* slices[3] = {
                    &pending.mesh.opaque,
                    &pending.mesh.cutout,
                    &pending.mesh.water
                };
                const GeometryClass classes[3] = {
                    GeometryClass::Opaque,
                    GeometryClass::Cutout,
                    GeometryClass::Water
                };

                const size_t   queuedStart  = mQueuedBuildsScratch.size();
                const uint64_t scratchStart = scratchOffset;
                std::array<BlasEntry, 3> newSlices{};
                std::array<bool, 3>      newHas{};
                uint32_t                 localBuilds = 0u;
                bool                     allStaged   = true;

                for (size_t i = 0; i < 3; ++i) {
                    if (!slices[i]->Empty()) {
                        if (stageSlice(*slices[i], classes[i], pending.mesh.chunkOrigin, newSlices[i])) {
                            newHas[i] = true;
                            ++localBuilds;
                            if (!mQueuedBuildsScratch.empty()) { mQueuedBuildsScratch.back().subchunkKey = pending.key; mQueuedBuildsScratch.back().sliceIdx = static_cast<uint32_t>(i); }
                        } else {
                            allStaged = false;
                            break;
                        }
                    }
                }

                if (!allStaged) {
                    mQueuedBuildsScratch.resize(queuedStart);
                    scratchOffset = scratchStart;
                    for (size_t i = 0; i < 3; ++i) {
                        if (newHas[i]) {
                            RetireBlasEntry(newSlices[i]);
                        }
                    }

                    // If vertex/index pool is full, evict up to 16 farthest distant subchunks (>64 blocks)
                    const bool isPoolOom =
                        (std::strcmp(lastFailReason, "vpool") == 0 ||
                         std::strcmp(lastFailReason, "ipool") == 0);
                    if (isPoolOom && mSubchunks.size() > 64u) {
                        std::vector<RankedPending> farList;
                        farList.reserve(mSubchunks.size());
                        for (const auto& [ek, erec] : mSubchunks) {
                            (void)erec;
                            if (ek == pending.key) continue;
                            const float edx = static_cast<float>(ek.cx * 16 + 8) - camX;
                            const float edy = static_cast<float>(ek.cy * 16 + 8) - camY;
                            const float edz = static_cast<float>(ek.cz * 16 + 8) - camZ;
                            const float ed2 = edx * edx + edy * edy + edz * edz;
                            if (ed2 > 64.0f * 64.0f) {
                                farList.push_back(RankedPending{ ek, ed2 });
                            }
                        }
                        const size_t evictCount = std::min<size_t>(farList.size(), 16u);
                        if (evictCount > 0u) {
                            std::partial_sort(
                                farList.begin(),
                                farList.begin() + static_cast<ptrdiff_t>(evictCount),
                                farList.end(),
                                [](const RankedPending& a, const RankedPending& b) { return a.distSq > b.distSq; }
                            );
                            for (size_t ei = 0; ei < evictCount; ++ei) {
                                auto eit = mSubchunks.find(farList[ei].key);
                                if (eit != mSubchunks.end()) {
                                    for (size_t si = 0; si < 3; ++si) {
                                        if (eit->second.hasSlice[si]) {
                                            RetireBlasEntry(eit->second.slices[si]);
                                        }
                                    }
                                    mSubchunks.erase(eit);
                                    mGeometryPool.RemoveSubchunkEmissiveLights(farList[ei].key);
                                    if (auto cb = g_SubchunkEvictedCb.load(std::memory_order_acquire); cb != nullptr) {
                                        cb(farList[ei].key.cx, farList[ei].key.cy, farList[ei].key.cz);
                                    }
                                }
                            }
                        }
                    }

                    static uint32_t sStageFailLogs = 0u;
                    if (sStageFailLogs < 24u) {
                        ++sStageFailLogs;
                        char fBuf[256]{};
                        std::snprintf(
                            fBuf, sizeof(fBuf),
                            "[BLAS_STAGE_FAIL] key=(%d,%d,%d) urgent=%d buildsDone=%u scratch=%llu reason=%s vUsed=%u/%u iUsed=%u/%u",
                            pending.key.cx, pending.key.cy, pending.key.cz,
                            wasUrgent ? 1 : 0, buildsDone, static_cast<unsigned long long>(scratchOffset),
                            lastFailReason,
                            mGeometryPool.VertexUsedBytes() / (1024u * 1024u),
                            mGeometryPool.VertexCapacityBytes() / (1024u * 1024u),
                            mGeometryPool.IndexUsedBytes() / (1024u * 1024u),
                            mGeometryPool.IndexCapacityBytes() / (1024u * 1024u)
                        );
                        hook::D3D12Runtime::LogCalibrationLine(fBuf);
                    }

                    mPendingSubchunks[pending.key] = std::move(pending);
                    if (buildsDone == 0u) {
                        // Never head-of-line stall the entire build queue on a single failing subchunk
                        continue;
                    }
                    if (wasUrgent) {
                        mUrgentKeys.insert(r.key);
                    }
                    break;
                }

                auto& rec = mSubchunks[pending.key];
                ++mTlasGeometryGen;
                for (size_t i = 0; i < 3; ++i) {
                    if (rec.hasSlice[i]) {
                        RetireBlasEntry(rec.slices[i]);
                    }
                    rec.slices[i]   = std::move(newSlices[i]);
                    rec.hasSlice[i] = newHas[i];
                }
                buildsDone += localBuilds;
            }
        }

        // 2. Fallback per-entity build only if shared unit-cube BLAS failed to stage
        for (auto it = mPendingEntities.begin(); it != mPendingEntities.end();) {
            if (buildsDone >= mConfig.maxBlasBuildsPerFrame ||
                scratchOffset >= mConfig.maxScratchBytesPerFrame) {
                break;
            }
            auto& ent = mEntities[it->first];
            if (ent.hasMesh &&
                (!mHasSharedEntityBlas || ent.blas.blasResource.Get() != mSharedEntityBlas.blasResource.Get())) {
                RetireBlasEntry(ent.blas);
                ent.hasMesh = false;
            }
            const float zeroOrigin[3]{ 0.0f, 0.0f, 0.0f };
            if (stageSlice(it->second.mesh, GeometryClass::Entity, zeroOrigin, ent.blas)) {
                ent.hasMesh = true;
                ++buildsDone;
            }
            it = mPendingEntities.erase(it);
        }

        // Transition vertex/index pools back to NON_PIXEL_SHADER_RESOURCE before BLAS builds & RayQuery
        if (poolsInCopyDest) {
            TransitionPools(
                cmdList4.Get(),
                mGeometryPool.VertexPoolResource(),
                mGeometryPool.IndexPoolResource(),
                D3D12_RESOURCE_STATE_COPY_DEST,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
            );
        }

        uint32_t compactQueriesWritten = 0u;
        const uint32_t compactSlot = static_cast<uint32_t>(curDirectFrame % kCompactionRingSlots);
        bool compactSlotBusy = false;
        for (const auto& pc : mPendingCompactions) {
            if (pc.slot == compactSlot) {
                compactSlotBusy = true;
                break;
            }
        }
        const uint64_t slotQueryBaseBytes = static_cast<uint64_t>(compactSlot) * static_cast<uint64_t>(kMaxCompactionQueries) * sizeof(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC);
        if (!mQueuedBuildsScratch.empty()) {
            for (auto& q : mQueuedBuildsScratch) {
                q.inputs.pGeometryDescs = &q.geomDesc;
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
                buildDesc.Inputs                           = q.inputs;
                buildDesc.DestAccelerationStructureData    = q.blasRes->GetGPUVirtualAddress();
                buildDesc.ScratchAccelerationStructureData = mBlasScratch->GetGPUVirtualAddress() + q.scratchOffset;
                if (q.allowCompact && !compactSlotBusy && mCompactionSizeBuffer && compactQueriesWritten < kMaxCompactionQueries) {
                    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC postDesc{};
                    postDesc.InfoType   = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
                    postDesc.DestBuffer = mCompactionSizeBuffer->GetGPUVirtualAddress() + slotQueryBaseBytes + static_cast<uint64_t>(compactQueriesWritten) * sizeof(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC);
                    cmdList4->BuildRaytracingAccelerationStructure(&buildDesc, 1u, &postDesc);
                    mPendingCompactions.push_back(PendingBlasCompaction{ q.subchunkKey, q.sliceIdx, buildDesc.DestAccelerationStructureData, compactSlot, compactQueriesWritten, curDirectFrame });
                    ++compactQueriesWritten;
                } else { cmdList4->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr); }
            }
            D3D12_RESOURCE_BARRIER blasUav{}; blasUav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; blasUav.UAV.pResource = nullptr;
            cmdList4->ResourceBarrier(1u, &blasUav);
            if (compactQueriesWritten > 0u && mCompactionSizeBuffer && mCompactionReadback) {
                const uint64_t copyBytes = static_cast<uint64_t>(compactQueriesWritten) * sizeof(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC);
                D3D12_RESOURCE_BARRIER toCopy{}; toCopy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; toCopy.Transition.pResource = mCompactionSizeBuffer.Get();
                toCopy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; toCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS; toCopy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                cmdList4->ResourceBarrier(1u, &toCopy);
                cmdList4->CopyBufferRegion(mCompactionReadback.Get(), slotQueryBaseBytes, mCompactionSizeBuffer.Get(), slotQueryBaseBytes, copyBytes);
                std::swap(toCopy.Transition.StateBefore, toCopy.Transition.StateAfter);
                cmdList4->ResourceBarrier(1u, &toCopy);
            }
        }
        if (!mPendingCompactions.empty() && mCompactionReadback) {
            uint32_t compactedThisFrame = 0u;
            const D3D12_RANGE rbAll{ 0u, static_cast<SIZE_T>(kCompactionRingSlots) * static_cast<SIZE_T>(kMaxCompactionQueries) * sizeof(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC) };
            const D3D12_RANGE rbEmpty{ 0u, 0u }; uint8_t* mappedRb = nullptr;
            while (!mPendingCompactions.empty() && compactedThisFrame < kMaxCompactionQueries) {
                const PendingBlasCompaction pc = mPendingCompactions.front();
                if (curDirectFrame < pc.buildDirectFrame + 8ull) break;
                mPendingCompactions.pop_front();
                auto subIt = mSubchunks.find(pc.key);
                if (subIt == mSubchunks.end() || pc.sliceIdx >= 3u || !subIt->second.hasSlice[pc.sliceIdx]) continue;
                auto& slc = subIt->second.slices[pc.sliceIdx];
                if (slc.compactedArenaIdx >= 0 || !slc.blasResource || slc.gpuVa != pc.expectedSrcVa) continue;
                if (mappedRb == nullptr && (FAILED(mCompactionReadback->Map(0u, &rbAll, reinterpret_cast<void**>(&mappedRb))) || mappedRb == nullptr)) break;
                const size_t entryOff = (static_cast<size_t>(pc.slot) * static_cast<size_t>(kMaxCompactionQueries) + static_cast<size_t>(pc.entryIdx)) * sizeof(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC);
                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC cDesc{}; std::memcpy(&cDesc, mappedRb + entryOff, sizeof(cDesc));
                const uint64_t origBytes = slc.blasResource->GetDesc().Width;
                if (cDesc.CompactedSizeInBytes == 0ull || cDesc.CompactedSizeInBytes > (8ull * 1024ull * 1024ull) || cDesc.CompactedSizeInBytes + 8192ull >= origBytes) continue;
                const uint32_t reqAlloc = static_cast<uint32_t>(AlignUp64(cDesc.CompactedSizeInBytes, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT));
                int32_t chosenArena = -1; PoolAllocation chosenAlloc{};
                for (size_t ai = 0u; ai < mCompactedBlasArenas.size(); ++ai) { chosenAlloc = mCompactedBlasArenas[ai].allocator.Allocate(reqAlloc, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT); if (chosenAlloc.Valid()) { chosenArena = static_cast<int32_t>(ai); break; } }
                if (chosenArena < 0 && mCompactedBlasArenas.size() < 16u) {
                    CompactedBlasArena newArena{}; constexpr uint32_t kArenaBytes = 16u * 1024u * 1024u;
                    if (CreateBuffer(mDevice5.Get(), kArenaBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, newArena.buffer)) {
                        newArena.allocator.Reset(kArenaBytes); chosenAlloc = newArena.allocator.Allocate(reqAlloc, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
                        if (chosenAlloc.Valid()) { chosenArena = static_cast<int32_t>(mCompactedBlasArenas.size()); mCompactedBlasArenas.push_back(std::move(newArena)); }
                    }
                }
                if (chosenArena >= 0 && chosenAlloc.Valid()) {
                    ID3D12Resource* arenaBuf = mCompactedBlasArenas[static_cast<size_t>(chosenArena)].buffer.Get();
                    const D3D12_GPU_VIRTUAL_ADDRESS dstVa = arenaBuf->GetGPUVirtualAddress() + chosenAlloc.byteOffset;
                    cmdList4->CopyRaytracingAccelerationStructure(dstVa, pc.expectedSrcVa, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
                    mRetiredDirect.push_back(RetiredBlasResource{ std::move(slc.blasResource), {}, {}, curDirectFrame, -1, {}, true });
                    slc.blasResource = arenaBuf; slc.gpuVa = dstVa; slc.compactedArenaIdx = chosenArena; slc.compactedAlloc = chosenAlloc;
                    ++compactedThisFrame; ++mCompactedBlasCount;
                    if (origBytes > chosenAlloc.byteSize) mCompactedBlasSavedBytes += (origBytes - chosenAlloc.byteSize);
                }
            }
            if (mappedRb != nullptr) mCompactionReadback->Unmap(0u, &rbEmpty);
            if (compactedThisFrame > 0u) {
                D3D12_RESOURCE_BARRIER compUav{}; compUav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; compUav.UAV.pResource = nullptr;
                cmdList4->ResourceBarrier(1u, &compUav); ++mTlasGeometryGen;
            }
        }

        // 3. Stage descriptors in cached system RAM (avoids 3255 COM calls + scattered WC writes)
        sInstStaging.clear();
        sMetaStaging.clear();
        const size_t estInst = mSubchunks.size() * 2u + mEntities.size();
        if (sInstStaging.capacity() < estInst) {
            sInstStaging.reserve(estInst);
            sMetaStaging.reserve(estInst);
        }

        auto appendInstance = [&](const BlasEntry& entry, const float transform3x4[12], const float relOrigin[3]) {
            if (instCount >= mConfig.maxTlasInstances || !entry.blasResource) {
                return;
            }

            D3D12_RAYTRACING_INSTANCE_DESC desc{};
            std::memcpy(desc.Transform, transform3x4, sizeof(desc.Transform));
            desc.InstanceID                          = instCount;
            desc.InstanceMask                        = MaskForClass(entry.geomClass);
            desc.InstanceContributionToHitGroupIndex = 0u;
            desc.Flags = (entry.geomClass == GeometryClass::Cutout || entry.geomClass == GeometryClass::Entity)
                ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE
                : D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
            desc.AccelerationStructure               = entry.gpuVa ? entry.gpuVa : entry.blasResource->GetGPUVirtualAddress();
            sInstStaging.push_back(desc);

            abi::InstanceMetadata meta{};
            meta.vertexByteOffset  = entry.vertAlloc.byteOffset;
            meta.indexByteOffset   = entry.idxAlloc.byteOffset;
            meta.vertexStrideBytes = sizeof(ChunkVertex);
            meta.instanceFlags     = InstanceFlagsBitfieldForClass(entry.geomClass);
            meta.chunkOrigin[0]    = relOrigin[0];
            meta.chunkOrigin[1]    = relOrigin[1];
            meta.chunkOrigin[2]    = relOrigin[2];
            meta._pad              = 0u;
            sMetaStaging.push_back(meta);

            ++instCount;
        };

        // Reserve last 64 TLAS instance slots for dynamic entities so subchunks never evict entity shadows
        const uint32_t maxSubchunkInstances = (mConfig.maxTlasInstances > 64u) ? (mConfig.maxTlasInstances - 64u) : mConfig.maxTlasInstances;
        auto pushSubRec = [&](const SubchunkRecord& rec) {
            for (size_t i = 0; i < 3; ++i) {
                if (!rec.hasSlice[i] || instCount >= maxSubchunkInstances) continue;
                const float relOrigin[3] = {
                    rec.slices[i].origin[0] - camX,
                    rec.slices[i].origin[1] - camY,
                    rec.slices[i].origin[2] - camZ
                };
                const float xform[12] = {
                    1.0f, 0.0f, 0.0f, relOrigin[0],
                    0.0f, 1.0f, 0.0f, relOrigin[1],
                    0.0f, 0.0f, 1.0f, relOrigin[2]
                };
                appendInstance(rec.slices[i], xform, relOrigin);
            }
        };
        if (mSubchunks.size() * 2u > maxSubchunkInstances) {
            struct NearSub { float d2; const SubchunkRecord* rec; };
            static thread_local std::vector<NearSub> sNearSubs;
            sNearSubs.clear();
            sNearSubs.reserve(mSubchunks.size());
            for (const auto& [key, rec] : mSubchunks) {
                const float dx = static_cast<float>(key.cx * 16 + 8) - camX;
                const float dy = static_cast<float>(key.cy * 16 + 8) - camY;
                const float dz = static_cast<float>(key.cz * 16 + 8) - camZ;
                sNearSubs.push_back(NearSub{ dx * dx + dy * dy + dz * dz, &rec });
            }
            std::sort(sNearSubs.begin(), sNearSubs.end(), [](const NearSub& a, const NearSub& b) noexcept { return a.d2 < b.d2; });
            for (const auto& ns : sNearSubs) {
                if (instCount >= maxSubchunkInstances) break;
                pushSubRec(*ns.rec);
            }
        } else {
            for (const auto& [key, rec] : mSubchunks) {
                (void)key;
                if (instCount >= maxSubchunkInstances) break;
                pushSubRec(rec);
            }
        }

        const uint64_t gpuActorVa   = mGpuActorBlasVa ? mGpuActorBlasVa : g_ActiveGpuActorBlasVa.load(std::memory_order_acquire);
        const uint32_t gpuActorTris = mGpuActorBlasVa ? mGpuActorTriCount : g_ActiveGpuActorTriCount.load(std::memory_order_acquire);
        if (gpuActorVa != 0ull && gpuActorTris > 0u && instCount < mConfig.maxTlasInstances) {
            D3D12_RAYTRACING_INSTANCE_DESC desc{};
            desc.Transform[0][0] = 1.0f;
            desc.Transform[1][1] = 1.0f;
            desc.Transform[2][2] = 1.0f;
            desc.InstanceID                          = instCount;
            desc.InstanceMask                        = abi::kRayMaskEntity;
            desc.InstanceContributionToHitGroupIndex = 0u;
            desc.Flags                               = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
            desc.AccelerationStructure               = gpuActorVa;
            sInstStaging.push_back(desc);

            abi::InstanceMetadata meta{};
            meta.vertexByteOffset  = 0u;
            meta.indexByteOffset   = 0u;
            meta.vertexStrideBytes = 0u; // Guarded in contract_abi.hlsli so reflections never index g_ChunkVertices
            meta.instanceFlags     = 1u << 2;
            sMetaStaging.push_back(meta);
            ++instCount;
        } else {
            for (const auto& [eid, ent] : mEntities) {
                (void)eid;
                if (ent.hasMesh) {
                    float relXform[12]{};
                    std::memcpy(relXform, ent.transform3x4, sizeof(relXform));
                    relXform[3]  -= camX;
                    relXform[7]  -= camY;
                    relXform[11] -= camZ;
                    const float relOrigin[3] = { relXform[3], relXform[7], relXform[11] };
                    appendInstance(ent.blas, relXform, relOrigin);
                }
            }
        }
    }

    // Drain retired BLAS COM resources outside mDataMutex every frame (prevents unbounded 4GB VRAM growth during continuous chunk streaming)
    {
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> toRelease;
        {
            std::lock_guard<std::mutex> lock(mDataMutex);
            const size_t drainBudget = (mBlasDestroyQueue.size() > 64u) ? 32u : 8u;
            const size_t n = std::min(drainBudget, mBlasDestroyQueue.size());
            if (n > 0u) {
                toRelease.reserve(n);
                for (size_t i = 0u; i < n; ++i) {
                    toRelease.push_back(std::move(mBlasDestroyQueue.back()));
                    mBlasDestroyQueue.pop_back();
                }
            }
        }
    }
    if (instCount > 0u) {
        const size_t instByteOff = static_cast<size_t>(frameSlot) * static_cast<size_t>(mInstDescSlotBytes);
        const size_t metaByteOff = static_cast<size_t>(frameSlot) * static_cast<size_t>(mMetaSlotBytes);
        std::memcpy(mMappedInstanceDescs + instByteOff, sInstStaging.data(), static_cast<size_t>(instCount) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
        std::memcpy(mMappedMetadata + metaByteOff, sMetaStaging.data(), static_cast<size_t>(instCount) * sizeof(abi::InstanceMetadata));
    }

    mActiveInstanceCount = instCount;

    const uint64_t instGpuOffset = static_cast<uint64_t>(frameSlot) * mInstDescSlotBytes;
    const uint64_t metaGpuOffset = static_cast<uint64_t>(frameSlot) * mMetaSlotBytes;

    if (instCount > 0u) {
        D3D12_RESOURCE_BARRIER toCopy{};
        toCopy.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toCopy.Transition.pResource   = mInstanceMetadataDefault.Get();
        toCopy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        toCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        toCopy.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
        cmdList4->ResourceBarrier(1, &toCopy);

        cmdList4->CopyBufferRegion(
            mInstanceMetadataDefault.Get(), 0,
            mInstanceMetadataUpload.Get(), metaGpuOffset,
            static_cast<uint64_t>(instCount) * sizeof(abi::InstanceMetadata)
        );

        D3D12_RESOURCE_BARRIER toSrv = toCopy;
        toSrv.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        toSrv.Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        cmdList4->ResourceBarrier(1, &toSrv);
    }

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs{};
    tlasInputs.Type          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    tlasInputs.Flags         = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    tlasInputs.NumDescs      = instCount;
    tlasInputs.DescsLayout   = D3D12_ELEMENTS_LAYOUT_ARRAY;
    tlasInputs.InstanceDescs = (instCount > 0u) ? (mInstanceDescUpload->GetGPUVirtualAddress() + instGpuOffset) : 0ull;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
    mDevice5->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &prebuild);

    if (prebuild.ResultDataMaxSizeInBytes > mTlasBufferSize) {
        const uint64_t newSize = AlignUp64(prebuild.ResultDataMaxSizeInBytes, 65536ull);
        Microsoft::WRL::ComPtr<ID3D12Resource> newBuf;
        if (CreateBuffer(
                mDevice5.Get(), newSize, D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, newBuf)) {
            if (mTlasBuffer) {
                std::lock_guard<std::mutex> lock(mDataMutex);
                mRetiredDirect.push_back(RetiredBlasResource{
                    std::move(mTlasBuffer), {}, {}, curDirectFrame
                });
            }
            mTlasBuffer     = std::move(newBuf);
            mTlasBufferSize = newSize;
        }
    }
    if (prebuild.ScratchDataSizeInBytes > mTlasScratchSize) {
        const uint64_t newSize = AlignUp64(prebuild.ScratchDataSizeInBytes, 65536ull);
        Microsoft::WRL::ComPtr<ID3D12Resource> newScratch;
        if (CreateBuffer(
                mDevice5.Get(), newSize, D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, newScratch)) {
            if (mTlasScratch) {
                std::lock_guard<std::mutex> lock(mDataMutex);
                mRetiredDirect.push_back(RetiredBlasResource{
                    std::move(mTlasScratch), {}, {}, curDirectFrame
                });
            }
            mTlasScratch     = std::move(newScratch);
            mTlasScratchSize = newSize;
        }
    }

    if (mTlasBuffer && mTlasScratch &&
        prebuild.ResultDataMaxSizeInBytes <= mTlasBufferSize &&
        prebuild.ScratchDataSizeInBytes <= mTlasScratchSize) {
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasDesc{};
        tlasDesc.Inputs                           = tlasInputs;
        tlasDesc.DestAccelerationStructureData    = mTlasBuffer->GetGPUVirtualAddress();
        tlasDesc.ScratchAccelerationStructureData = mTlasScratch->GetGPUVirtualAddress();
        cmdList4->BuildRaytracingAccelerationStructure(&tlasDesc, 0, nullptr);
    }
}

void AccelerationStructureManager::SetGpuActorBlas(D3D12_GPU_VIRTUAL_ADDRESS blasVa, uint32_t triCount) noexcept {
    mGpuActorBlasVa   = blasVa;
    mGpuActorTriCount = triCount;
}

void AccelerationStructureManager::SetActiveGpuActorBlas(D3D12_GPU_VIRTUAL_ADDRESS blasVa, uint32_t triCount) noexcept {
    g_ActiveGpuActorBlasVa.store(blasVa, std::memory_order_release);
    g_ActiveGpuActorTriCount.store(triCount, std::memory_order_release);
}

} // namespace vibrantpt::dxr
