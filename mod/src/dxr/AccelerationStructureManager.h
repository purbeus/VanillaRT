#pragma once

#include "ContractABI.h"
#include "dxr/ChunkGeometryPool.h"

#include <array>
#include <cstdint>
#include <d3d12.h>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

namespace vanillart::dxr {

struct BlasBudgetConfig {
    uint32_t maxBlasBuildsPerFrame      = 6u;
    uint32_t maxBlasCompactionsPerFrame = 4u;
    uint64_t maxScratchBytesPerFrame    = 12ull * 1024ull * 1024ull;
    uint32_t maxTlasInstances           = 16384u;
};

struct DynamicEntityInstance {
    uint64_t          entityId = 0u;
    float             worldTransform3x4[12]{ 1,0,0,0, 0,1,0,0, 0,0,1,0 };
    GeometrySliceData mesh;
    bool              meshDirty = true;
};

/// Manages DXR 1.1 Bottom-Level Acceleration Structures (async compute queue with per-frame
/// build + compaction budgeting) and the per-frame Top-Level Acceleration Structure (TLAS).
class AccelerationStructureManager {
public:
    AccelerationStructureManager() = default;
    ~AccelerationStructureManager() { Shutdown(); }

    AccelerationStructureManager(const AccelerationStructureManager&)            = delete;
    AccelerationStructureManager& operator=(const AccelerationStructureManager&) = delete;

    bool Initialize(ID3D12Device* device, const BlasBudgetConfig& config = {});
    void Shutdown() noexcept;

    /// Thread-safe ingestion of subchunk geometry & emissive lights from world/chunk hooks.
    void SubmitSubchunkMesh(const SubchunkKey& key, SubchunkMeshData mesh);
    void RemoveSubchunk(const SubchunkKey& key);

    /// Thread-safe ingestion of dynamic entity meshes/transforms (kRayMaskEntity).
    void UpdateDynamicEntity(const DynamicEntityInstance& entity);
    void RemoveDynamicEntity(uint64_t entityId);

    /// Advances async compute BLAS builds and compactions within the configured per-frame budget.
    void PumpAsyncCompute(const float cameraPos[3]);

    /// Builds g_SceneTLAS and uploads g_InstanceMetadata on the direct graphics command list.
    void BuildTLASOnDirectList(ID3D12GraphicsCommandList* cmdList, const float cameraPos[3]);

    [[nodiscard]] bool            IsDXRSupported() const noexcept { return mDxrSupported; }
    [[nodiscard]] ID3D12Resource* TLASResource() const noexcept { return mTlasBuffer.Get(); }
    [[nodiscard]] ID3D12Resource* ChunkVerticesResource() const noexcept { return mGeometryPool.VertexPoolResource(); }
    [[nodiscard]] ID3D12Resource* ChunkIndicesResource() const noexcept { return mGeometryPool.IndexPoolResource(); }
    [[nodiscard]] ID3D12Resource* InstanceMetadataResource() const noexcept { return mInstanceMetadataDefault.Get(); }
    [[nodiscard]] ID3D12Resource* EmissiveLightsResource() const noexcept { return mGeometryPool.EmissiveLightsResource(); }
    [[nodiscard]] uint32_t        ActiveEmissiveLightCount() const noexcept { return mGeometryPool.ActiveEmissiveLightCount(); }
    [[nodiscard]] uint32_t        ActiveTlasInstanceCount() const noexcept { return mActiveInstanceCount; }

private:
    static constexpr uint32_t kAsyncFrameSlots     = 3u;
    static constexpr uint32_t kMaxPostbuildQueries = 32u;

    struct AsyncFrameSlot {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        uint64_t                                       fenceValue = 0u;
    };

    struct BlasEntry {
        GeometryClass                          geomClass = GeometryClass::Opaque;
        PoolAllocation                         vertAlloc{};
        PoolAllocation                         idxAlloc{};
        uint32_t                               vertexCount       = 0u;
        uint32_t                               indexCount        = 0u;
        float                                  origin[3]{};
        Microsoft::WRL::ComPtr<ID3D12Resource> uncompactedBlas;
        Microsoft::WRL::ComPtr<ID3D12Resource> compactedBlas;
        uint64_t                               buildFenceValue   = 0u;
        uint64_t                               compactFenceValue = 0u;
        uint32_t                               postbuildSlot     = UINT32_MAX;
        bool                                   compacting        = false;
        bool                                   compacted         = false;

        [[nodiscard]] ID3D12Resource* ActiveResource(uint64_t completedAsyncFence) const noexcept {
            if (compacted && compactedBlas && completedAsyncFence >= compactFenceValue) {
                return compactedBlas.Get();
            }
            if (uncompactedBlas && completedAsyncFence >= buildFenceValue) {
                return uncompactedBlas.Get();
            }
            return nullptr;
        }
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
    };

    bool BuildSingleBLAS(
        const GeometrySliceData& slice,
        GeometryClass            geomClass,
        const float              origin[3],
        uint64_t&                ioScratchOffset,
        uint64_t                 nextFenceValue,
        BlasEntry&               outEntry
    );

    void RetireBlasEntry(BlasEntry& entry);
    void ReclaimDirectRetired();
    void WaitForAsyncIdle() noexcept;

    BlasBudgetConfig mConfig{};
    bool             mDxrSupported = false;

    Microsoft::WRL::ComPtr<ID3D12Device5>               mDevice5;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue>          mAsyncQueue;
    std::array<AsyncFrameSlot, kAsyncFrameSlots>        mAsyncSlots;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4>  mAsyncCmdList;
    Microsoft::WRL::ComPtr<ID3D12Fence>                 mAsyncFence;
    HANDLE                                              mAsyncEvent     = nullptr;
    uint64_t                                            mNextAsyncFence = 1u;
    uint32_t                                            mAsyncSlotIdx   = 0u;

    ChunkGeometryPool                                   mGeometryPool;
    Microsoft::WRL::ComPtr<ID3D12Resource>              mAsyncScratch;
    uint64_t                                            mAsyncScratchSize = 0u;

    Microsoft::WRL::ComPtr<ID3D12Resource>              mPostbuildUav;
    Microsoft::WRL::ComPtr<ID3D12Resource>              mPostbuildReadback;
    uint64_t*                                           mMappedPostbuild = nullptr;
    uint32_t                                            mPostbuildCursor = 0u;

    // TLAS & instance buffers (direct queue)
    Microsoft::WRL::ComPtr<ID3D12Resource>              mTlasBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>              mTlasScratch;
    uint64_t                                            mTlasBufferSize  = 0u;
    uint64_t                                            mTlasScratchSize = 0u;

    Microsoft::WRL::ComPtr<ID3D12Resource>              mInstanceDescUpload;
    D3D12_RAYTRACING_INSTANCE_DESC*                     mMappedInstanceDescs = nullptr;

    Microsoft::WRL::ComPtr<ID3D12Resource>              mInstanceMetadataDefault;
    Microsoft::WRL::ComPtr<ID3D12Resource>              mInstanceMetadataUpload;
    abi::InstanceMetadata*                              mMappedMetadata      = nullptr;

    uint32_t                                            mActiveInstanceCount = 0u;
    uint64_t                                            mDirectFrameCounter  = 0u;

    std::mutex                                                                mDataMutex;
    std::unordered_map<SubchunkKey, SubchunkRecord, SubchunkKeyHash>          mSubchunks;
    std::unordered_map<SubchunkKey, PendingSubchunkBuild, SubchunkKeyHash>    mPendingSubchunks;
    std::unordered_map<uint64_t, EntityRecord>                                mEntities;
    std::unordered_map<uint64_t, PendingEntityBuild>                          mPendingEntities;
    std::deque<RetiredBlasResource>                                           mRetiredDirect;
};

} // namespace vanillart::dxr
