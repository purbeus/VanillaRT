#include "dxr/AccelerationStructureManager.h"

#include <algorithm>
#include <cstring>

namespace vanillart::dxr {

namespace {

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

    D3D12_COMMAND_QUEUE_DESC qDesc{};
    qDesc.Type     = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    qDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    if (FAILED(mDevice5->CreateCommandQueue(&qDesc, IID_PPV_ARGS(&mAsyncQueue)))) {
        Shutdown();
        return false;
    }

    for (auto& slot : mAsyncSlots) {
        if (FAILED(mDevice5->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&slot.allocator)))) {
            Shutdown();
            return false;
        }
        slot.fenceValue = 0u;
    }

    if (FAILED(mDevice5->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_COMPUTE, mAsyncSlots[0].allocator.Get(),
            nullptr, IID_PPV_ARGS(&mAsyncCmdList))) ||
        FAILED(mAsyncCmdList->Close())) {
        Shutdown();
        return false;
    }

    if (FAILED(mDevice5->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&mAsyncFence)))) {
        Shutdown();
        return false;
    }
    mAsyncEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    if (!mGeometryPool.Initialize(mDevice5.Get())) {
        Shutdown();
        return false;
    }

    mAsyncScratchSize = std::max<uint64_t>(mConfig.maxScratchBytesPerFrame, 16ull * 1024ull * 1024ull);
    const uint64_t postbuildBytes = static_cast<uint64_t>(kMaxPostbuildQueries) * sizeof(uint64_t);
    const uint64_t instDescBytes  = static_cast<uint64_t>(mConfig.maxTlasInstances) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
    const uint64_t metaBytes      = static_cast<uint64_t>(mConfig.maxTlasInstances) * sizeof(abi::InstanceMetadata);

    mTlasBufferSize  = 4ull * 1024ull * 1024ull;
    mTlasScratchSize = 4ull * 1024ull * 1024ull;

    const bool ok =
        CreateBuffer(mDevice5.Get(), mAsyncScratchSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, mAsyncScratch) &&
        CreateBuffer(mDevice5.Get(), postbuildBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, mPostbuildUav) &&
        CreateBuffer(mDevice5.Get(), postbuildBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, mPostbuildReadback) &&
        CreateBuffer(mDevice5.Get(), mTlasBufferSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, mTlasBuffer) &&
        CreateBuffer(mDevice5.Get(), mTlasScratchSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, mTlasScratch) &&
        CreateBuffer(mDevice5.Get(), instDescBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, mInstanceDescUpload) &&
        CreateBuffer(mDevice5.Get(), metaBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mInstanceMetadataDefault) &&
        CreateBuffer(mDevice5.Get(), metaBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, mInstanceMetadataUpload);

    if (!ok) {
        Shutdown();
        return false;
    }

    const D3D12_RANGE emptyRange{ 0, 0 };
    const D3D12_RANGE fullReadRange{ 0, static_cast<SIZE_T>(postbuildBytes) };
    if (FAILED(mPostbuildReadback->Map(0, &fullReadRange, reinterpret_cast<void**>(&mMappedPostbuild))) ||
        FAILED(mInstanceDescUpload->Map(0, &emptyRange, reinterpret_cast<void**>(&mMappedInstanceDescs))) ||
        FAILED(mInstanceMetadataUpload->Map(0, &emptyRange, reinterpret_cast<void**>(&mMappedMetadata)))) {
        Shutdown();
        return false;
    }

    mDxrSupported = true;
    return true;
}

void AccelerationStructureManager::WaitForAsyncIdle() noexcept {
    if (!mAsyncQueue || !mAsyncFence || mAsyncEvent == nullptr) {
        return;
    }
    const uint64_t waitVal = mNextAsyncFence++;
    if (SUCCEEDED(mAsyncQueue->Signal(mAsyncFence.Get(), waitVal))) {
        if (mAsyncFence->GetCompletedValue() < waitVal) {
            mAsyncFence->SetEventOnCompletion(waitVal, mAsyncEvent);
            WaitForSingleObject(mAsyncEvent, 2000);
        }
    }
}

void AccelerationStructureManager::Shutdown() noexcept {
    WaitForAsyncIdle();

    if (mPostbuildReadback && mMappedPostbuild != nullptr) {
        mPostbuildReadback->Unmap(0, nullptr);
        mMappedPostbuild = nullptr;
    }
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
        mEntities.clear();
        mPendingEntities.clear();
        mRetiredDirect.clear();
    }

    mGeometryPool.Shutdown();

    mAsyncScratch.Reset();
    mPostbuildUav.Reset();
    mPostbuildReadback.Reset();
    mTlasBuffer.Reset();
    mTlasScratch.Reset();
    mInstanceDescUpload.Reset();
    mInstanceMetadataDefault.Reset();
    mInstanceMetadataUpload.Reset();

    mAsyncCmdList.Reset();
    for (auto& slot : mAsyncSlots) {
        slot.allocator.Reset();
        slot.fenceValue = 0u;
    }
    mAsyncFence.Reset();
    mAsyncQueue.Reset();
    mDevice5.Reset();

    if (mAsyncEvent != nullptr) {
        CloseHandle(mAsyncEvent);
        mAsyncEvent = nullptr;
    }

    mDxrSupported        = false;
    mActiveInstanceCount = 0u;
}

void AccelerationStructureManager::SubmitSubchunkMesh(const SubchunkKey& key, SubchunkMeshData mesh) {
    mGeometryPool.SetSubchunkEmissiveLights(key, mesh.emissiveLights);

    std::lock_guard<std::mutex> lock(mDataMutex);
    mPendingSubchunks[key] = PendingSubchunkBuild{ key, std::move(mesh) };
}

void AccelerationStructureManager::RemoveSubchunk(const SubchunkKey& key) {
    mGeometryPool.RemoveSubchunkEmissiveLights(key);

    std::lock_guard<std::mutex> lock(mDataMutex);
    mPendingSubchunks.erase(key);

    auto it = mSubchunks.find(key);
    if (it != mSubchunks.end()) {
        for (size_t i = 0; i < 3; ++i) {
            if (it->second.hasSlice[i]) {
                RetireBlasEntry(it->second.slices[i]);
            }
        }
        mSubchunks.erase(it);
    }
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
        if (it->second.hasMesh) {
            RetireBlasEntry(it->second.blas);
        }
        mEntities.erase(it);
    }
}

void AccelerationStructureManager::RetireBlasEntry(BlasEntry& entry) {
    if (entry.uncompactedBlas) {
        mRetiredDirect.push_back(RetiredBlasResource{
            std::move(entry.uncompactedBlas),
            entry.vertAlloc,
            entry.idxAlloc,
            mDirectFrameCounter
        });
        entry.vertAlloc = {};
        entry.idxAlloc  = {};
    }
    if (entry.compactedBlas) {
        mRetiredDirect.push_back(RetiredBlasResource{
            std::move(entry.compactedBlas),
            {},
            {},
            mDirectFrameCounter
        });
    }
}

void AccelerationStructureManager::ReclaimDirectRetired() {
    while (!mRetiredDirect.empty()) {
        auto& front = mRetiredDirect.front();
        if (mDirectFrameCounter < front.retireDirectFrame + 3ull) {
            break;
        }
        mGeometryPool.DeferFree(front.vertAlloc, front.idxAlloc, mAsyncFence->GetCompletedValue());
        mRetiredDirect.pop_front();
    }
}

bool AccelerationStructureManager::BuildSingleBLAS(
    const GeometrySliceData& slice,
    GeometryClass            geomClass,
    const float              origin[3],
    uint64_t&                ioScratchOffset,
    uint64_t                 nextFenceValue,
    BlasEntry&               outEntry
) {
    if (slice.Empty() || !mDevice5 || !mAsyncCmdList) {
        return false;
    }

    const uint32_t vertBytes = static_cast<uint32_t>(slice.vertices.size() * sizeof(ChunkVertex));
    const uint32_t idxBytes  = static_cast<uint32_t>(slice.indices.size() * sizeof(uint32_t));

    PoolAllocation vertAlloc{};
    PoolAllocation idxAlloc{};
    if (!mGeometryPool.AllocateAndStage(
            mAsyncCmdList.Get(),
            slice.vertices.data(), vertBytes,
            slice.indices.data(), idxBytes,
            vertAlloc, idxAlloc)) {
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

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION |
                            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    inputs.NumDescs       = 1;
    inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.pGeometryDescs = &geomDesc;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
    mDevice5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);

    const uint64_t scratchAligned = AlignUp64(ioScratchOffset, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
    if (scratchAligned + prebuild.ScratchDataSizeInBytes > mAsyncScratchSize) {
        mGeometryPool.DeferFree(vertAlloc, idxAlloc, nextFenceValue);
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D12Resource> blasRes;
    if (!CreateBuffer(
            mDevice5.Get(),
            prebuild.ResultDataMaxSizeInBytes,
            D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
            blasRes)) {
        mGeometryPool.DeferFree(vertAlloc, idxAlloc, nextFenceValue);
        return false;
    }

    const uint32_t postSlot = mPostbuildCursor;
    mPostbuildCursor        = (mPostbuildCursor + 1u) % kMaxPostbuildQueries;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC postInfo{};
    postInfo.InfoType    = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
    postInfo.DestBuffer  = mPostbuildUav->GetGPUVirtualAddress() + static_cast<uint64_t>(postSlot) * sizeof(uint64_t);

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
    buildDesc.Inputs                           = inputs;
    buildDesc.DestAccelerationStructureData    = blasRes->GetGPUVirtualAddress();
    buildDesc.ScratchAccelerationStructureData = mAsyncScratch->GetGPUVirtualAddress() + scratchAligned;

    mAsyncCmdList->BuildRaytracingAccelerationStructure(&buildDesc, 1, &postInfo);

    D3D12_RESOURCE_BARRIER uavBarrier{};
    uavBarrier.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uavBarrier.UAV.pResource = blasRes.Get();
    mAsyncCmdList->ResourceBarrier(1, &uavBarrier);

    mAsyncCmdList->CopyBufferRegion(
        mPostbuildReadback.Get(), static_cast<uint64_t>(postSlot) * sizeof(uint64_t),
        mPostbuildUav.Get(), static_cast<uint64_t>(postSlot) * sizeof(uint64_t),
        sizeof(uint64_t)
    );

    ioScratchOffset          = scratchAligned + prebuild.ScratchDataSizeInBytes;
    outEntry.geomClass       = geomClass;
    outEntry.vertAlloc       = vertAlloc;
    outEntry.idxAlloc        = idxAlloc;
    outEntry.vertexCount     = static_cast<uint32_t>(slice.vertices.size());
    outEntry.indexCount      = static_cast<uint32_t>(slice.indices.size());
    outEntry.origin[0]       = origin[0];
    outEntry.origin[1]       = origin[1];
    outEntry.origin[2]       = origin[2];
    outEntry.uncompactedBlas = std::move(blasRes);
    outEntry.compactedBlas.Reset();
    outEntry.buildFenceValue   = nextFenceValue;
    outEntry.compactFenceValue = 0u;
    outEntry.postbuildSlot     = postSlot;
    outEntry.compacting        = false;
    outEntry.compacted         = false;
    return true;
}

void AccelerationStructureManager::PumpAsyncCompute(const float cameraPos[3]) {
    if (!mDxrSupported || !mAsyncCmdList || !mAsyncFence || !mAsyncQueue) {
        return;
    }

    const uint64_t completedAsync = mAsyncFence->GetCompletedValue();
    mGeometryPool.ReclaimRetired(completedAsync);

    auto& frameSlot = mAsyncSlots[mAsyncSlotIdx];
    if (completedAsync < frameSlot.fenceValue && mAsyncEvent != nullptr) {
        mAsyncFence->SetEventOnCompletion(frameSlot.fenceValue, mAsyncEvent);
        WaitForSingleObject(mAsyncEvent, 100);
    }

    if (FAILED(frameSlot.allocator->Reset()) ||
        FAILED(mAsyncCmdList->Reset(frameSlot.allocator.Get(), nullptr))) {
        return;
    }

    mGeometryPool.BeginStagingSlot(mAsyncSlotIdx, kAsyncFrameSlots);

    const uint64_t nextFenceValue = mNextAsyncFence;
    uint64_t       scratchOffset  = 0ull;
    uint32_t       buildsDone     = 0u;
    uint32_t       compactsDone   = 0u;
    bool           recordedWork   = false;

    std::lock_guard<std::mutex> lock(mDataMutex);
    ReclaimDirectRetired();

    // 1. Schedule compactions for completed BLAS builds (within compaction budget)
    auto tryCompact = [&](BlasEntry& entry) {
        if (compactsDone >= mConfig.maxBlasCompactionsPerFrame ||
            entry.compacted || entry.compacting || !entry.uncompactedBlas ||
            entry.postbuildSlot >= kMaxPostbuildQueries ||
            completedAsync < entry.buildFenceValue) {
            return;
        }
        const uint64_t compactedSize = mMappedPostbuild[entry.postbuildSlot];
        if (compactedSize == 0ull || compactedSize >= entry.uncompactedBlas->GetDesc().Width) {
            entry.compacting = true;
            entry.compacted  = false;
            return;
        }
        Microsoft::WRL::ComPtr<ID3D12Resource> compactBuf;
        if (!CreateBuffer(
                mDevice5.Get(),
                compactedSize,
                D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                compactBuf)) {
            return;
        }
        mAsyncCmdList->CopyRaytracingAccelerationStructure(
            compactBuf->GetGPUVirtualAddress(),
            entry.uncompactedBlas->GetGPUVirtualAddress(),
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT
        );
        entry.compactedBlas     = std::move(compactBuf);
        entry.compactFenceValue = nextFenceValue;
        entry.compacting        = true;
        entry.compacted         = true;
        ++compactsDone;
        recordedWork = true;
    };

    for (auto& [key, rec] : mSubchunks) {
        (void)key;
        for (size_t i = 0; i < 3; ++i) {
            if (rec.hasSlice[i]) {
                tryCompact(rec.slices[i]);
                if (rec.slices[i].compacted && rec.slices[i].uncompactedBlas &&
                    completedAsync >= rec.slices[i].compactFenceValue) {
                    mRetiredDirect.push_back(RetiredBlasResource{
                        std::move(rec.slices[i].uncompactedBlas),
                        {},
                        {},
                        mDirectFrameCounter
                    });
                }
            }
        }
    }

    // 2. Sort pending subchunks by squared distance to cameraPos (nearest first)
    if (!mPendingSubchunks.empty() && buildsDone < mConfig.maxBlasBuildsPerFrame) {
        struct RankedPending {
            SubchunkKey key;
            float       distSq;
        };
        std::vector<RankedPending> ranked;
        ranked.reserve(mPendingSubchunks.size());
        for (const auto& [k, item] : mPendingSubchunks) {
            const float dx = (item.mesh.chunkOrigin[0] + 8.0f) - cameraPos[0];
            const float dy = (item.mesh.chunkOrigin[1] + 8.0f) - cameraPos[1];
            const float dz = (item.mesh.chunkOrigin[2] + 8.0f) - cameraPos[2];
            ranked.push_back(RankedPending{ k, dx * dx + dy * dy + dz * dz });
        }
        std::sort(ranked.begin(), ranked.end(), [](const RankedPending& a, const RankedPending& b) {
            return a.distSq < b.distSq;
        });

        for (const auto& r : ranked) {
            if (buildsDone >= mConfig.maxBlasBuildsPerFrame ||
                scratchOffset >= mConfig.maxScratchBytesPerFrame) {
                break;
            }
            auto pIt = mPendingSubchunks.find(r.key);
            if (pIt == mPendingSubchunks.end()) {
                continue;
            }
            const PendingSubchunkBuild pending = std::move(pIt->second);
            mPendingSubchunks.erase(pIt);

            auto& rec = mSubchunks[pending.key];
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

            for (size_t i = 0; i < 3; ++i) {
                if (rec.hasSlice[i]) {
                    RetireBlasEntry(rec.slices[i]);
                    rec.hasSlice[i] = false;
                }
                if (!slices[i]->Empty()) {
                    if (BuildSingleBLAS(*slices[i], classes[i], pending.mesh.chunkOrigin, scratchOffset, nextFenceValue, rec.slices[i])) {
                        rec.hasSlice[i] = true;
                        ++buildsDone;
                        recordedWork = true;
                    }
                }
            }
        }
    }

    // 3. Process pending dynamic entity BLAS builds
    for (auto it = mPendingEntities.begin(); it != mPendingEntities.end();) {
        if (buildsDone >= mConfig.maxBlasBuildsPerFrame ||
            scratchOffset >= mConfig.maxScratchBytesPerFrame) {
            break;
        }
        auto& ent = mEntities[it->first];
        if (ent.hasMesh) {
            RetireBlasEntry(ent.blas);
            ent.hasMesh = false;
        }
        const float zeroOrigin[3]{ 0.0f, 0.0f, 0.0f };
        if (BuildSingleBLAS(it->second.mesh, GeometryClass::Entity, zeroOrigin, scratchOffset, nextFenceValue, ent.blas)) {
            ent.hasMesh  = true;
            ++buildsDone;
            recordedWork = true;
        }
        it = mPendingEntities.erase(it);
    }

    if (SUCCEEDED(mAsyncCmdList->Close()) && recordedWork) {
        ID3D12CommandList* lists[] = { mAsyncCmdList.Get() };
        mAsyncQueue->ExecuteCommandLists(1, lists);
        mAsyncQueue->Signal(mAsyncFence.Get(), nextFenceValue);
        frameSlot.fenceValue = nextFenceValue;
        ++mNextAsyncFence;
    }

    mAsyncSlotIdx = (mAsyncSlotIdx + 1u) % kAsyncFrameSlots;
}

void AccelerationStructureManager::BuildTLASOnDirectList(
    ID3D12GraphicsCommandList* cmdList,
    const float                cameraPos[3]
) {
    (void)cameraPos;
    if (!mDxrSupported || cmdList == nullptr || !mDevice5) {
        return;
    }

    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> cmdList4;
    if (FAILED(cmdList->QueryInterface(IID_PPV_ARGS(&cmdList4)))) {
        return;
    }

    ++mDirectFrameCounter;
    mGeometryPool.FlushEmissiveLights(cmdList);

    const uint64_t completedAsync = mAsyncFence ? mAsyncFence->GetCompletedValue() : 0ull;
    uint32_t       instCount      = 0u;

    {
        std::lock_guard<std::mutex> lock(mDataMutex);

        auto appendInstance = [&](const BlasEntry& entry, const float transform3x4[12]) {
            if (instCount >= mConfig.maxTlasInstances) {
                return;
            }
            ID3D12Resource* blasRes = entry.ActiveResource(completedAsync);
            if (blasRes == nullptr) {
                return;
            }

            D3D12_RAYTRACING_INSTANCE_DESC& desc = mMappedInstanceDescs[instCount];
            std::memcpy(desc.Transform, transform3x4, sizeof(desc.Transform));
            desc.InstanceID                          = instCount;
            desc.InstanceMask                        = MaskForClass(entry.geomClass);
            desc.InstanceContributionToHitGroupIndex = 0u;
            desc.Flags                               = (entry.geomClass == GeometryClass::Cutout)
                                                           ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE
                                                           : D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
            desc.AccelerationStructure               = blasRes->GetGPUVirtualAddress();

            abi::InstanceMetadata& meta = mMappedMetadata[instCount];
            meta.vertexByteOffset  = entry.vertAlloc.byteOffset;
            meta.indexByteOffset   = entry.idxAlloc.byteOffset;
            meta.vertexStrideBytes = sizeof(ChunkVertex);
            meta.instanceFlags     = InstanceFlagsBitfieldForClass(entry.geomClass);
            meta.chunkOrigin[0]    = entry.origin[0];
            meta.chunkOrigin[1]    = entry.origin[1];
            meta.chunkOrigin[2]    = entry.origin[2];
            meta._pad              = 0u;

            ++instCount;
        };

        for (const auto& [key, rec] : mSubchunks) {
            (void)key;
            for (size_t i = 0; i < 3; ++i) {
                if (!rec.hasSlice[i]) {
                    continue;
                }
                const float xform[12] = {
                    1.0f, 0.0f, 0.0f, rec.slices[i].origin[0],
                    0.0f, 1.0f, 0.0f, rec.slices[i].origin[1],
                    0.0f, 0.0f, 1.0f, rec.slices[i].origin[2]
                };
                appendInstance(rec.slices[i], xform);
            }
        }

        for (const auto& [eid, ent] : mEntities) {
            (void)eid;
            if (ent.hasMesh) {
                appendInstance(ent.blas, ent.transform3x4);
            }
        }
    }

    mActiveInstanceCount = instCount;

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
            mInstanceMetadataUpload.Get(), 0,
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
    tlasInputs.InstanceDescs = (instCount > 0u) ? mInstanceDescUpload->GetGPUVirtualAddress() : 0ull;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
    mDevice5->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &prebuild);

    if (prebuild.ResultDataMaxSizeInBytes > mTlasBufferSize) {
        const uint64_t newSize = AlignUp64(prebuild.ResultDataMaxSizeInBytes, 65536ull);
        if (CreateBuffer(
                mDevice5.Get(), newSize, D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, mTlasBuffer)) {
            mTlasBufferSize = newSize;
        }
    }
    if (prebuild.ScratchDataSizeInBytes > mTlasScratchSize) {
        const uint64_t newSize = AlignUp64(prebuild.ScratchDataSizeInBytes, 65536ull);
        if (CreateBuffer(
                mDevice5.Get(), newSize, D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_COMMON, mTlasScratch)) {
            mTlasScratchSize = newSize;
        }
    }

    if (mTlasBuffer && mTlasScratch) {
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasDesc{};
        tlasDesc.Inputs                           = tlasInputs;
        tlasDesc.DestAccelerationStructureData    = mTlasBuffer->GetGPUVirtualAddress();
        tlasDesc.ScratchAccelerationStructureData = mTlasScratch->GetGPUVirtualAddress();
        cmdList4->BuildRaytracingAccelerationStructure(&tlasDesc, 0, nullptr);
    }
}

} // namespace vanillart::dxr
