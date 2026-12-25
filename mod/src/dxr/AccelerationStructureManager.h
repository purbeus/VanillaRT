#pragma once

#include "ContractABI.h"
#include "dxr/ChunkGeometryPool.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <wrl/client.h>

namespace vibrantpt::dxr {

struct BlasBudgetConfig {
    uint32_t maxBlasBuildsPerFrame   = 6u;
    uint64_t maxScratchBytesPerFrame = 16ull * 1024ull * 1024ull;
    uint32_t maxTlasInstances        = 16384u;
};

struct DynamicEntityInstance {
    uint64_t          entityId = 0u;
    float             worldTransform3x4[12]{ 1,0,0,0, 0,1,0,0, 0,0,1,0 };
    GeometrySliceData mesh;
    bool              meshDirty = true;
};

/// Manages DXR 1.1 Bottom-Level Acceleration Structures (budgeted on the direct graphics command
/// list with triple-buffered staging) and the per-frame Top-Level Acceleration Structure (TLAS).
class AccelerationStructureManager {
public:
    AccelerationStructureManager() = default;
    ~AccelerationStructureManager() { Shutdown(); }

    AccelerationStructureManager(const AccelerationStructureManager&)            = delete;
    AccelerationStructureManager& operator=(const AccelerationStructureManager&) = delete;

    bool Initialize(ID3D12Device* device, const BlasBudgetConfig& config = {});
    void Shutdown() noexcept;

    /// Thread-safe ingestion of subchunk geometry & emissive lights from world/chunk hooks.
    void SubmitSubchunkMesh(const SubchunkKey& key, SubchunkMeshData mesh, bool urgent = false, bool fromBlockEdit = false);
    void RemoveSubchunk(const SubchunkKey& key, bool fromBlockEdit = false);
    void ClearAllWorldGeometry() noexcept;
    static void SetSubchunkEvictedCallback(void (*fn)(int32_t cx, int32_t cy, int32_t cz) noexcept) noexcept;

    /// Thread-safe ingestion of dynamic entity meshes/transforms (kRayMaskEntity).
    void UpdateDynamicEntity(const DynamicEntityInstance& entity);
    void RemoveDynamicEntity(uint64_t entityId);
    void SetDynamicEntityEmitters(std::vector<abi::EmissiveLight> lights) { mGeometryPool.SetSubchunkEmissiveLights(SubchunkKey{ 0, 127, 0 }, std::move(lights)); }
    void SetGpuActorBlas(D3D12_GPU_VIRTUAL_ADDRESS blasVa, uint32_t triCount) noexcept;
    static void SetActiveGpuActorBlas(D3D12_GPU_VIRTUAL_ADDRESS blasVa, uint32_t triCount) noexcept;

    /// Builds budgeted pending BLASes, g_SceneTLAS, and g_InstanceMetadata on the direct command list.
    void BuildTLASOnDirectList(ID3D12GraphicsCommandList* cmdList, const float cameraPos[3]);

    [[nodiscard]] bool            IsDXRSupported() const noexcept { return mDxrSupported; }
    [[nodiscard]] ID3D12Resource* TLASResource() const noexcept { return mTlasBuffer.Get(); }
    [[nodiscard]] ID3D12Resource* ChunkVerticesResource() const noexcept { return mGeometryPool.VertexPoolResource(); }
    [[nodiscard]] ID3D12Resource* ChunkIndicesResource() const noexcept { return mGeometryPool.IndexPoolResource(); }
    [[nodiscard]] ID3D12Resource* InstanceMetadataResource() const noexcept { return mInstanceMetadataDefault.Get(); }
    [[nodiscard]] ID3D12Resource* EmissiveLightsResource() const noexcept { return mGeometryPool.EmissiveLightsResource(); }
    [[nodiscard]] ID3D12Resource* LightGridCellsResource() const noexcept { return mGeometryPool.LightGridCellsResource(); }
    [[nodiscard]] ID3D12Resource* LightGridIndicesResource() const noexcept { return mGeometryPool.LightGridIndicesResource(); }
    [[nodiscard]] uint32_t        ActiveEmissiveLightCount() const noexcept { return mGeometryPool.ActiveEmissiveLightCount(); }
    [[nodiscard]] uint32_t        EmissiveSlotHighWater() const noexcept { return mGeometryPool.EmissiveSlotHighWater(); }
    [[nodiscard]] uint64_t        EmissiveGeneration() const noexcept { return mGeometryPool.EmissiveGeneration(); }
    [[nodiscard]] uint32_t        SelectNearestActiveEmitters(const float cameraPos[3], uint32_t* outSlots, uint32_t maxOut) const noexcept { return mGeometryPool.SelectNearestActiveEmitters(cameraPos, outSlots, maxOut); }
    [[nodiscard]] bool            ConsumeUrgentEmissiveChange() const noexcept { return mUrgentEmissiveChange.exchange(false, std::memory_order_acq_rel); }
    uint32_t                      DrainDirtyAabbs(float outMinMaxPairs[32][4], uint32_t maxPairs) noexcept { return mGeometryPool.DrainDirtyAabbs(outMinMaxPairs, maxPairs); }
    [[nodiscard]] uint32_t        LightGridIndexCount() const noexcept { return mGeometryPool.LightGridIndexCount(); }
    [[nodiscard]] uint32_t        LightGridCellSize() const noexcept { return mGeometryPool.LightGridCellSize(); }
    [[nodiscard]] const int32_t*  LightGridOrigin() const noexcept { return mGeometryPool.LightGridOrigin(); }
    [[nodiscard]] uint32_t        ActiveTlasInstanceCount() const noexcept { return mActiveInstanceCount; }
    [[nodiscard]] uint64_t        TlasGeometryGeneration() const noexcept { return mTlasGeometryGen; }

private:
    static constexpr uint32_t kDirectFrameSlots = 4u;

    struct BlasEntry {
        GeometryClass                          geomClass   = GeometryClass::Opaque;
        PoolAllocation                         vertAlloc{};
        PoolAllocation                         idxAlloc{};
        uint32_t                               vertexCount = 0u;
        uint32_t                               indexCount  = 0u;
        float                                  origin[3]{};
        Microsoft::WRL::ComPtr<ID3D12Resource> blasResource;
        D3D12_GPU_VIRTUAL_ADDRESS              gpuVa             = 0ull;
        int32_t                                compactedArenaIdx = -1;
        PoolAllocation                         compactedAlloc{};
    };

    struct SubchunkRecord {
        std::array<BlasEntry, 3> slices; // Opaque, Cutout, Water
        std::array<bool, 3>      hasSlice{};
    };

    struct EntityRecord {
        float     transform3x4[12]{ 1,0,0,0, 0,1,0,0, 0,0,1,0 };
        BlasEntry blas{};
        bool      hasMesh = false;
    };

    struct PendingSubchunkBuild {
        SubchunkKey      key{};
        SubchunkMeshData mesh{};
    };

    struct PendingEntityBuild {
        uint64_t          entityId = 0u;
        float             transform3x4[12]{};
        GeometrySliceData mesh{};
    };

    struct RetiredBlasResource {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource;
        PoolAllocation                         vertAlloc{};
        PoolAllocation                         idxAlloc{};
        uint64_t                               retireDirectFrame = 0u;
        int32_t                                compactedArenaIdx = -1;
        PoolAllocation                         compactedAlloc{};
        bool                                   recyclableBlas    = false;
    };

    void RetireBlasEntry(BlasEntry& entry);
    void ReclaimDirectRetired();

    BlasBudgetConfig mConfig{};
    bool             mDxrSupported = false;

    Microsoft::WRL::ComPtr<ID3D12Device5>               mDevice5;

    ChunkGeometryPool                                   mGeometryPool;
    Microsoft::WRL::ComPtr<ID3D12Resource>              mBlasScratch;
    uint64_t                                            mBlasScratchSize = 0u;

    // TLAS & triple-buffered instance upload buffers (direct queue)
    Microsoft::WRL::ComPtr<ID3D12Resource>              mTlasBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>              mTlasScratch;
    uint64_t                                            mTlasBufferSize  = 0u;
    uint64_t                                            mTlasScratchSize = 0u;

    Microsoft::WRL::ComPtr<ID3D12Resource>              mInstanceDescUpload;
    uint8_t*                                            mMappedInstanceDescs = nullptr;
    uint64_t                                            mInstDescSlotBytes   = 0u;

    Microsoft::WRL::ComPtr<ID3D12Resource>              mInstanceMetadataDefault;
    Microsoft::WRL::ComPtr<ID3D12Resource>              mInstanceMetadataUpload;
    uint8_t*                                            mMappedMetadata      = nullptr;
    uint64_t                                            mMetaSlotBytes       = 0u;

    uint32_t                                            mActiveInstanceCount = 0u;
    std::atomic<uint64_t>                               mDirectFrameCounter{ 0ull };
    uint64_t                                            mTlasGeometryGen     = 0ull;

    struct QueuedBlasBuild {
        D3D12_RAYTRACING_GEOMETRY_DESC                       geomDesc{};
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        uint64_t                                             scratchOffset = 0ull;
        ID3D12Resource*                                      blasRes       = nullptr;
        bool                                                 allowCompact  = false;
        SubchunkKey                                          subchunkKey{};
        uint32_t                                             sliceIdx      = 0u;
    };
    struct PendingBlasCompaction {
        SubchunkKey key{}; uint32_t sliceIdx = 0u; D3D12_GPU_VIRTUAL_ADDRESS expectedSrcVa = 0ull;
        uint32_t slot = 0u; uint32_t entryIdx = 0u; uint64_t buildDirectFrame = 0ull;
    };
    struct CompactedBlasArena { Microsoft::WRL::ComPtr<ID3D12Resource> buffer; FreeListAllocator allocator; };

    struct RankedPending {
        SubchunkKey key;
        float       distSq;
    };

    std::mutex                                                                mDataMutex;
    std::unordered_map<SubchunkKey, SubchunkRecord, SubchunkKeyHash>          mSubchunks;
    std::unordered_map<SubchunkKey, PendingSubchunkBuild, SubchunkKeyHash>    mPendingSubchunks;
    std::unordered_set<SubchunkKey, SubchunkKeyHash>                          mUrgentKeys;
    std::unordered_map<uint64_t, EntityRecord>                                mEntities;
    std::unordered_map<uint64_t, PendingEntityBuild>                          mPendingEntities;
    BlasEntry                                                                 mSharedEntityBlas{};
    bool                                                                      mHasSharedEntityBlas = false;
    std::deque<RetiredBlasResource>                                           mRetiredDirect;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>                       mBlasDestroyQueue;
    std::vector<RankedPending>                                                mRankedPendingScratch;
    std::vector<QueuedBlasBuild>                                              mQueuedBuildsScratch;
    std::vector<SubchunkKey>                                                  mEvictKeysScratch;
    std::unordered_map<uint64_t, std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>> mBlasFreePool;
    uint32_t                                                                  mBlasFreePoolCount    = 0u;
    uint64_t                                                                  mBlasFreePoolBytes    = 0ull;
    uint32_t                                                                  mBlasFreePoolMaxCount = 256u;
    uint64_t                                                                  mBlasFreePoolMaxBytes = 48ull * 1024ull * 1024ull;
    static constexpr uint32_t                                                 kCompactionRingSlots  = 8u;
    static constexpr uint32_t                                                 kMaxCompactionQueries = 64u;
    Microsoft::WRL::ComPtr<ID3D12Resource>                                    mCompactionSizeBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>                                    mCompactionReadback;
    std::deque<PendingBlasCompaction>                                         mPendingCompactions;
    std::vector<CompactedBlasArena>                                           mCompactedBlasArenas;
    uint64_t                                                                  mCompactedBlasSavedBytes = 0ull;
    uint32_t                                                                  mCompactedBlasCount      = 0u;
    D3D12_GPU_VIRTUAL_ADDRESS                                                 mGpuActorBlasVa       = 0ull;
    uint32_t                                                                  mGpuActorTriCount     = 0u;
    mutable std::atomic<bool>                                                 mUrgentEmissiveChange{ false };
};

} // namespace vibrantpt::dxr
