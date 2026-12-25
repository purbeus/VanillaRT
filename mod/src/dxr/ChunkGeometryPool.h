#pragma once

#include "ContractABI.h"

#include <cstdint>
#include <d3d12.h>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

namespace vibrantpt::dxr {

struct alignas(4) ChunkVertex {
    float    position[3];
    float    uv[2];
    uint32_t packedNormalFlags; // snorm8/octahedral normal (low 24 bits) + material flags (high 8 bits)
};
static_assert(sizeof(ChunkVertex) == 24, "ChunkVertex stride must be 24 bytes");

struct SubchunkKey {
    int32_t cx = 0;
    int32_t cy = 0;
    int32_t cz = 0;

    bool operator==(const SubchunkKey& rhs) const noexcept = default;
};

struct SubchunkKeyHash {
    size_t operator()(const SubchunkKey& k) const noexcept {
        uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(k.cx));
        h = (h * 0x9E3779B97F4A7C15ull) ^ static_cast<uint64_t>(static_cast<uint32_t>(k.cy));
        h = (h * 0x9E3779B97F4A7C15ull) ^ static_cast<uint64_t>(static_cast<uint32_t>(k.cz));
        return static_cast<size_t>(h ^ (h >> 32));
    }
};

enum class GeometryClass : uint32_t {
    Opaque = 0,
    Cutout = 1,
    Water  = 2,
    Entity = 3
};

struct GeometrySliceData {
    std::vector<ChunkVertex> vertices;
    std::vector<uint32_t>    indices;

    [[nodiscard]] bool Empty() const noexcept {
        return vertices.empty() || indices.empty();
    }
};

struct SubchunkMeshData {
    float                          chunkOrigin[3]{};
    GeometrySliceData              opaque;
    GeometrySliceData              cutout;
    GeometrySliceData              water;
    std::vector<abi::EmissiveLight> emissiveLights;
};

struct PoolAllocation {
    uint32_t byteOffset = 0u;
    uint32_t byteSize   = 0u;

    [[nodiscard]] bool Valid() const noexcept { return byteSize > 0u; }
};

/// 16-byte aligned first-fit free-list allocator with adjacent block coalescing.
class FreeListAllocator {
public:
    void Reset(uint32_t totalBytes);
    [[nodiscard]] PoolAllocation Allocate(uint32_t requestedBytes, uint32_t alignment = 16u);
    void Free(PoolAllocation alloc);

    [[nodiscard]] uint32_t Capacity() const noexcept { return mCapacity; }
    [[nodiscard]] uint32_t UsedBytes() const noexcept { return mUsedBytes; }

private:
    struct Block {
        uint32_t offset = 0u;
        uint32_t size   = 0u;
    };

    std::vector<Block> mFreeBlocks;
    uint32_t           mCapacity  = 0u;
    uint32_t           mUsedBytes = 0u;
};

/// Manages GPU-resident pooled vertex/index buffers (g_ChunkVertices, g_ChunkIndices)
/// and the active emissive block light buffer (g_EmissiveLights).
class ChunkGeometryPool {
public:
    ChunkGeometryPool() = default;
    ~ChunkGeometryPool() { Shutdown(); }

    ChunkGeometryPool(const ChunkGeometryPool&)            = delete;
    ChunkGeometryPool& operator=(const ChunkGeometryPool&) = delete;

    bool Initialize(
        ID3D12Device* device,
        uint32_t      vertexPoolBytes   = 160u * 1024u * 1024u,
        uint32_t      indexPoolBytes    = 80u * 1024u * 1024u,
        uint32_t      maxEmissiveLights = 65536u,
        uint32_t      stagingBytes      = 16u * 1024u * 1024u
    );
    void Shutdown() noexcept;

    /// Selects the active ring partition for the current async frame slot (prevents CPU/GPU staging races).
    void BeginStagingSlot(uint32_t slotIndex, uint32_t numSlots) noexcept;

    /// Sub-allocates vertex/index slices and records CopyBufferRegion onto cmdList.
    bool AllocateAndStage(
        ID3D12GraphicsCommandList* cmdList,
        const void*                vertData,
        uint32_t                   vertBytes,
        const void*                idxData,
        uint32_t                   idxBytes,
        PoolAllocation&            outVertAlloc,
        PoolAllocation&            outIdxAlloc
    );

    /// Schedules freed pool ranges to be reclaimed once completedFenceValue >= retireFenceValue.
    void DeferFree(PoolAllocation vertAlloc, PoolAllocation idxAlloc, uint64_t retireFenceValue);

    /// Reclaims all deferred frees whose retireFenceValue has completed on the GPU.
    void ReclaimRetired(uint64_t completedFenceValue);

    /// Updates emissive block lights owned by a subchunk (thread-safe). Returns true if emitters changed.
    bool SetSubchunkEmissiveLights(const SubchunkKey& key, std::vector<abi::EmissiveLight> lights);
    bool RemoveSubchunkEmissiveLights(const SubchunkKey& key);
    void ClearAllEmissiveLights() noexcept;

    /// Uploads nearest emissive lights to g_EmissiveLights on the direct command list when dirty or moved.
    void FlushEmissiveLights(
        ID3D12GraphicsCommandList* cmdList,
        const float                cameraPos[3],
        uint32_t                   slotIndex = 0u,
        uint32_t                   numSlots  = 1u
    );

    [[nodiscard]] ID3D12Resource* VertexPoolResource() const noexcept { return mVertexPool.Get(); }
    [[nodiscard]] ID3D12Resource* IndexPoolResource() const noexcept { return mIndexPool.Get(); }
    [[nodiscard]] ID3D12Resource* EmissiveLightsResource() const noexcept { return mEmissiveBuffer.Get(); }
    [[nodiscard]] ID3D12Resource* LightGridCellsResource() const noexcept { return nullptr; }
    [[nodiscard]] ID3D12Resource* LightGridIndicesResource() const noexcept { return nullptr; }
    [[nodiscard]] uint32_t        ActiveEmissiveLightCount() const noexcept { return mActiveEmissiveCount; }
    [[nodiscard]] uint32_t        EmissiveSlotHighWater() const noexcept { std::lock_guard<std::mutex> lock(mEmissiveMutex); return mSlotHighWater; }
    [[nodiscard]] uint64_t        EmissiveGeneration() const noexcept { return mUploadedEmissiveGeneration; }
    /// Selects up to maxOut nearest active emitter slot indices within the 256-block gather cube (G-05).
    [[nodiscard]] uint32_t        SelectNearestActiveEmitters(const float cameraPos[3], uint32_t* outSlots, uint32_t maxOut) const noexcept;
    uint32_t                      DrainDirtyAabbs(float outMinMaxPairs[32][4], uint32_t maxPairs) noexcept;
    [[nodiscard]] uint32_t        LightGridIndexCount() const noexcept { return mLightGridIndexCount; }
    [[nodiscard]] uint32_t        LightGridCellSize() const noexcept { return kLightGridCellSize; }
    [[nodiscard]] const int32_t*  LightGridOrigin() const noexcept { return mLightGridOrigin; }
    [[nodiscard]] const char*     LastStageFailReason() const noexcept { return mLastStageFailReason; }
    [[nodiscard]] uint32_t        VertexUsedBytes() const noexcept { return mVertexAllocator.UsedBytes(); }
    [[nodiscard]] uint32_t        VertexCapacityBytes() const noexcept { return mVertexAllocator.Capacity(); }
    [[nodiscard]] uint32_t        IndexUsedBytes() const noexcept { return mIndexAllocator.UsedBytes(); }
    [[nodiscard]] uint32_t        IndexCapacityBytes() const noexcept { return mIndexAllocator.Capacity(); }

private:
    static constexpr uint32_t kEmissiveUploadSlots  = 4u;
    static constexpr uint32_t kLightGridDim         = 16u;
    static constexpr uint32_t kLightGridCellSize    = 16u;
    static constexpr uint32_t kLightGridTotalCells  = kLightGridDim * kLightGridDim * kLightGridDim;
    static constexpr uint32_t kMaxLightsPerCell     = 64u;
    static constexpr uint32_t kMaxLightGridIndices  = 1048576u;

    struct RetiredAlloc {
        PoolAllocation vert;
        PoolAllocation idx;
        uint64_t       retireFenceValue = 0u;
    };

    Microsoft::WRL::ComPtr<ID3D12Resource> mVertexPool;
    Microsoft::WRL::ComPtr<ID3D12Resource> mIndexPool;
    Microsoft::WRL::ComPtr<ID3D12Resource> mUploadStaging;
    Microsoft::WRL::ComPtr<ID3D12Resource> mEmissiveBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource> mEmissiveUpload;

    uint8_t*    mMappedStaging          = nullptr;
    const char* mLastStageFailReason    = "none";
    uint32_t    mMoveResortCooldown     = 0u;
    uint8_t*    mMappedEmissive         = nullptr;

    uint32_t mUploadCapacity        = 0u;
    uint32_t mUploadCursor          = 0u;
    uint32_t mUploadSlotLimit       = 0u;
    uint32_t mEmissiveSlotBytes     = 0u;
    uint32_t mMaxEmissiveLights     = 0u;
    uint32_t mActiveEmissiveCount   = 0u;
    uint32_t mLightGridIndexCount   = 0u;
    int32_t  mLightGridOrigin[3]{ 0, 0, 0 };

    FreeListAllocator         mVertexAllocator;
    FreeListAllocator         mIndexAllocator;
    std::vector<RetiredAlloc> mRetired;

    struct CandidateLight {
        uint64_t           blockKey;
        uint64_t           tieHash;
        float              power;
        abi::EmissiveLight light;
    };

    mutable std::mutex mEmissiveMutex;
    std::unordered_map<SubchunkKey, std::vector<abi::EmissiveLight>, SubchunkKeyHash> mSubchunkEmissives;
    std::vector<CandidateLight>              mCandidatesScratch;
    mutable std::vector<std::pair<float, uint32_t>> mSelectScratch;
    std::unordered_map<uint64_t, uint32_t>   mKeyToSlot;
    std::vector<uint64_t>                    mSlotKeys;
    std::vector<uint64_t>                    mSlotTieHash;
    std::vector<abi::EmissiveLight>          mSlotLights;
    std::vector<uint32_t>                    mFreeSlots;
    std::unordered_map<SubchunkKey, std::vector<uint32_t>, SubchunkKeyHash> mSubchunkSlots;
    std::vector<uint32_t>                    mDirtyEmitterSlots;
    struct DirtyAabb { float minPos[3]; float maxPos[3]; };
    std::vector<DirtyAabb>                   mDirtyAabbs;
    uint32_t                                 mSlotHighWater              = 0u;
    uint64_t                                 mEmissiveGeneration         = 0ull;
    uint64_t                                 mUploadedEmissiveGeneration = 0ull;
    float                                    mLastCamPos[3]{ 0.0f, 0.0f, 0.0f };
    bool                                     mHasLastCamPos              = false;
    bool       mEmissivesDirty     = false;
    bool       mHasLightGridOrigin = false;
    bool       mOverflowLogged     = false;
};

} // namespace vibrantpt::dxr
