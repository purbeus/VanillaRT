#include "dxr/ChunkGeometryPool.h"

#include <algorithm>
#include <cmath>
#include "hook/D3D12ArkeHook.h"
#include <cstdio>
#include <cstring>

namespace vanillart::dxr {

namespace {

uint32_t AlignUp(uint32_t value, uint32_t alignment) noexcept {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

bool CreatePoolBuffer(
    ID3D12Device*                           device,
    uint64_t                                byteSize,
    D3D12_HEAP_TYPE                         heapType,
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
    desc.Width              = byteSize;
    desc.Height             = 1;
    desc.DepthOrArraySize   = 1;
    desc.MipLevels          = 1;
    desc.Format             = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count   = 1;
    desc.SampleDesc.Quality = 0;
    desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

    return SUCCEEDED(device->CreateCommittedResource(
        &heapProps,
        D3D12_HEAP_FLAG_NONE,
        &desc,
        initialState,
        nullptr,
        IID_PPV_ARGS(outResource.ReleaseAndGetAddressOf())
    ));
}

} // namespace

void FreeListAllocator::Reset(uint32_t totalBytes) {
    mCapacity  = totalBytes;
    mUsedBytes = 0u;
    mFreeBlocks.clear();
    if (totalBytes > 0u) {
        mFreeBlocks.push_back(Block{ 0u, totalBytes });
    }
}

PoolAllocation FreeListAllocator::Allocate(uint32_t requestedBytes, uint32_t alignment) {
    if (requestedBytes == 0u) {
        return {};
    }
    const uint32_t alignedSize = AlignUp(requestedBytes, std::max(alignment, 16u));

    for (size_t i = 0; i < mFreeBlocks.size(); ++i) {
        Block& blk           = mFreeBlocks[i];
        const uint32_t start = AlignUp(blk.offset, alignment);
        const uint32_t pad   = start - blk.offset;
        if (blk.size < pad || (blk.size - pad) < alignedSize) {
            continue;
        }

        const uint32_t remAfter = blk.size - pad - alignedSize;
        if (pad > 0u && remAfter > 0u) {
            const uint32_t remStart = start + alignedSize;
            blk.size = pad;
            mFreeBlocks.insert(mFreeBlocks.begin() + static_cast<ptrdiff_t>(i + 1), Block{ remStart, remAfter });
        } else if (pad > 0u) {
            blk.size = pad;
        } else if (remAfter > 0u) {
            blk.offset = start + alignedSize;
            blk.size   = remAfter;
        } else {
            mFreeBlocks.erase(mFreeBlocks.begin() + static_cast<ptrdiff_t>(i));
        }

        mUsedBytes += alignedSize;
        return PoolAllocation{ start, alignedSize };
    }

    return {};
}

void FreeListAllocator::Free(PoolAllocation alloc) {
    if (!alloc.Valid()) {
        return;
    }

    mUsedBytes = (mUsedBytes >= alloc.byteSize) ? (mUsedBytes - alloc.byteSize) : 0u;

    Block inserted{ alloc.byteOffset, alloc.byteSize };
    auto  it = std::lower_bound(
        mFreeBlocks.begin(), mFreeBlocks.end(), inserted.offset,
        [](const Block& b, uint32_t off) { return b.offset < off; }
    );
    it = mFreeBlocks.insert(it, inserted);

    // Coalesce with next block
    auto next = std::next(it);
    if (next != mFreeBlocks.end() && it->offset + it->size == next->offset) {
        it->size += next->size;
        mFreeBlocks.erase(next);
    }

    // Coalesce with previous block
    if (it != mFreeBlocks.begin()) {
        auto prev = std::prev(it);
        if (prev->offset + prev->size == it->offset) {
            prev->size += it->size;
            mFreeBlocks.erase(it);
        }
    }
}

bool ChunkGeometryPool::Initialize(
    ID3D12Device* device,
    uint32_t      vertexPoolBytes,
    uint32_t      indexPoolBytes,
    uint32_t      maxEmissiveLights
) {
    if (device == nullptr || vertexPoolBytes == 0u || indexPoolBytes == 0u || maxEmissiveLights == 0u) {
        return false;
    }

    Shutdown();

    constexpr uint32_t kStagingBytes       = 24u * 1024u * 1024u;
    const uint32_t     emissiveBytes       = AlignUp(maxEmissiveLights * sizeof(abi::EmissiveLight), 256u);
    const uint64_t     emissiveUploadBytes = static_cast<uint64_t>(kEmissiveUploadSlots) * emissiveBytes;
    const uint32_t     cellsBytes          = AlignUp(kLightGridTotalCells * sizeof(abi::LightGridCell), 256u);
    const uint64_t     cellsUploadBytes    = static_cast<uint64_t>(kEmissiveUploadSlots) * cellsBytes;
    const uint32_t     indicesBytes        = AlignUp(kMaxLightGridIndices * sizeof(uint32_t), 256u);
    const uint64_t     indicesUploadBytes  = static_cast<uint64_t>(kEmissiveUploadSlots) * indicesBytes;

    const bool ok =
        CreatePoolBuffer(device, vertexPoolBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mVertexPool) &&
        CreatePoolBuffer(device, indexPoolBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mIndexPool) &&
        CreatePoolBuffer(device, kStagingBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, mUploadStaging) &&
        CreatePoolBuffer(device, emissiveBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mEmissiveBuffer) &&
        CreatePoolBuffer(device, emissiveUploadBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, mEmissiveUpload) &&
        CreatePoolBuffer(device, cellsBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mLightGridCellsBuffer) &&
        CreatePoolBuffer(device, cellsUploadBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, mLightGridCellsUpload) &&
        CreatePoolBuffer(device, indicesBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mLightGridIndicesBuffer) &&
        CreatePoolBuffer(device, indicesUploadBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, mLightGridIndicesUpload);

    if (!ok) {
        Shutdown();
        return false;
    }

    const D3D12_RANGE emptyRead{ 0, 0 };
    if (FAILED(mUploadStaging->Map(0, &emptyRead, reinterpret_cast<void**>(&mMappedStaging))) ||
        FAILED(mEmissiveUpload->Map(0, &emptyRead, reinterpret_cast<void**>(&mMappedEmissive))) ||
        FAILED(mLightGridCellsUpload->Map(0, &emptyRead, reinterpret_cast<void**>(&mMappedLightGridCells))) ||
        FAILED(mLightGridIndicesUpload->Map(0, &emptyRead, reinterpret_cast<void**>(&mMappedLightGridIndices)))) {
        Shutdown();
        return false;
    }

    mUploadCapacity        = kStagingBytes;
    mUploadCursor          = 0u;
    mUploadSlotLimit       = kStagingBytes;
    mEmissiveSlotBytes     = emissiveBytes;
    mLightGridCellsBytes   = cellsBytes;
    mLightGridIndicesBytes = indicesBytes;
    mMaxEmissiveLights     = maxEmissiveLights;
    mActiveEmissiveCount   = 0u;
    mLightGridIndexCount   = 0u;

    {
        std::lock_guard<std::mutex> lock(mEmissiveMutex);
        mKeyToSlot.clear();
        mSlotKeys.assign(maxEmissiveLights, UINT64_MAX);
        mSlotTieHash.assign(maxEmissiveLights, 0ull);
        mSlotLights.assign(maxEmissiveLights, abi::EmissiveLight{});
        mFreeSlots.clear();
        mFreeSlots.reserve(maxEmissiveLights);
        for (uint32_t i = maxEmissiveLights; i > 0u; --i) {
            mFreeSlots.push_back(i - 1u);
        }
        mCellBuckets.assign(kLightGridTotalCells, {});
        mEmissivesDirty     = true;
        mHasLightGridOrigin = false;
        mOverflowLogged     = false;
    }

    mVertexAllocator.Reset(vertexPoolBytes);
    mIndexAllocator.Reset(indexPoolBytes);
    return true;
}

void ChunkGeometryPool::Shutdown() noexcept {
    if (mUploadStaging && mMappedStaging != nullptr) {
        mUploadStaging->Unmap(0, nullptr);
        mMappedStaging = nullptr;
    }
    if (mEmissiveUpload && mMappedEmissive != nullptr) {
        mEmissiveUpload->Unmap(0, nullptr);
        mMappedEmissive = nullptr;
    }
    if (mLightGridCellsUpload && mMappedLightGridCells != nullptr) {
        mLightGridCellsUpload->Unmap(0, nullptr);
        mMappedLightGridCells = nullptr;
    }
    if (mLightGridIndicesUpload && mMappedLightGridIndices != nullptr) {
        mLightGridIndicesUpload->Unmap(0, nullptr);
        mMappedLightGridIndices = nullptr;
    }

    mVertexPool.Reset();
    mIndexPool.Reset();
    mUploadStaging.Reset();
    mEmissiveBuffer.Reset();
    mEmissiveUpload.Reset();
    mLightGridCellsBuffer.Reset();
    mLightGridCellsUpload.Reset();
    mLightGridIndicesBuffer.Reset();
    mLightGridIndicesUpload.Reset();
    mRetired.clear();

    {
        std::lock_guard<std::mutex> lock(mEmissiveMutex);
        mSubchunkEmissives.clear();
        mCandidatesScratch.clear();
        mKeyToSlot.clear();
        mSlotKeys.clear();
        mSlotTieHash.clear();
        mSlotLights.clear();
        mFreeSlots.clear();
        mCellBuckets.clear();
        mEmissivesDirty     = false;
        mHasLightGridOrigin = false;
        mOverflowLogged     = false;
    }

    mUploadCapacity        = 0u;
    mUploadCursor          = 0u;
    mUploadSlotLimit       = 0u;
    mEmissiveSlotBytes     = 0u;
    mLightGridCellsBytes   = 0u;
    mLightGridIndicesBytes = 0u;
    mMaxEmissiveLights     = 0u;
    mActiveEmissiveCount   = 0u;
    mLightGridIndexCount   = 0u;
}

void ChunkGeometryPool::BeginStagingSlot(uint32_t slotIndex, uint32_t numSlots) noexcept {
    if (numSlots == 0u || mUploadCapacity == 0u) {
        mUploadCursor    = 0u;
        mUploadSlotLimit = 0u;
        return;
    }
    const uint32_t sliceSize = (mUploadCapacity / numSlots) & ~15u;
    const uint32_t start     = std::min(slotIndex * sliceSize, mUploadCapacity);
    mUploadCursor            = start;
    mUploadSlotLimit         = std::min(start + sliceSize, mUploadCapacity);
}

bool ChunkGeometryPool::AllocateAndStage(
    ID3D12GraphicsCommandList* cmdList,
    const void*                vertData,
    uint32_t                   vertBytes,
    const void*                idxData,
    uint32_t                   idxBytes,
    PoolAllocation&            outVertAlloc,
    PoolAllocation&            outIdxAlloc
) {
    outVertAlloc = {};
    outIdxAlloc  = {};

    mLastStageFailReason = "ok";
    if (cmdList == nullptr || mMappedStaging == nullptr ||
        vertData == nullptr || vertBytes == 0u || idxData == nullptr || idxBytes == 0u) {
        mLastStageFailReason = "null_arg";
        return false;
    }

    const uint32_t alignedVert = AlignUp(vertBytes, 16u);
    const uint32_t alignedIdx  = AlignUp(idxBytes, 16u);
    const uint32_t stagingNeed = alignedVert + alignedIdx;

    const uint32_t stagingCursor = AlignUp(mUploadCursor, 16u);
    if (stagingCursor + stagingNeed > mUploadSlotLimit) {
        mLastStageFailReason = "staging";
        return false;
    }

    outVertAlloc = mVertexAllocator.Allocate(vertBytes, 16u);
    if (!outVertAlloc.Valid()) {
        mLastStageFailReason = "vpool";
        return false;
    }

    outIdxAlloc = mIndexAllocator.Allocate(idxBytes, 16u);
    if (!outIdxAlloc.Valid()) {
        mVertexAllocator.Free(outVertAlloc);
        outVertAlloc = {};
        mLastStageFailReason = "ipool";
        return false;
    }

    const uint32_t vertStageOff = stagingCursor;
    const uint32_t idxStageOff  = stagingCursor + alignedVert;
    std::memcpy(mMappedStaging + vertStageOff, vertData, vertBytes);
    std::memcpy(mMappedStaging + idxStageOff, idxData, idxBytes);
    mUploadCursor = idxStageOff + alignedIdx;

    cmdList->CopyBufferRegion(mVertexPool.Get(), outVertAlloc.byteOffset, mUploadStaging.Get(), vertStageOff, vertBytes);
    cmdList->CopyBufferRegion(mIndexPool.Get(), outIdxAlloc.byteOffset, mUploadStaging.Get(), idxStageOff, idxBytes);
    return true;
}

void ChunkGeometryPool::DeferFree(PoolAllocation vertAlloc, PoolAllocation idxAlloc, uint64_t retireFenceValue) {
    if (!vertAlloc.Valid() && !idxAlloc.Valid()) {
        return;
    }
    mRetired.push_back(RetiredAlloc{ vertAlloc, idxAlloc, retireFenceValue });
}

void ChunkGeometryPool::ReclaimRetired(uint64_t completedFenceValue) {
    auto it = mRetired.begin();
    while (it != mRetired.end()) {
        if (it->retireFenceValue <= completedFenceValue) {
            mVertexAllocator.Free(it->vert);
            mIndexAllocator.Free(it->idx);
            it = mRetired.erase(it);
        } else {
            ++it;
        }
    }
}

void ChunkGeometryPool::SetSubchunkEmissiveLights(
    const SubchunkKey&                  key,
    std::vector<abi::EmissiveLight> lights
) {
    std::lock_guard<std::mutex> lock(mEmissiveMutex);
    auto it = mSubchunkEmissives.find(key);
    if (lights.empty()) {
        if (it == mSubchunkEmissives.end()) {
            return; // Emissive list unchanged (still empty)
        }
        mSubchunkEmissives.erase(it);
    } else {
        if (it != mSubchunkEmissives.end() &&
            it->second.size() == lights.size() &&
            std::memcmp(it->second.data(), lights.data(), lights.size() * sizeof(abi::EmissiveLight)) == 0) {
            return; // Emissive list unchanged
        }
        mSubchunkEmissives[key] = std::move(lights);
    }

    if (!mHasLightGridOrigin) {
        mEmissivesDirty = true;
    } else {
        const int32_t minX = key.cx * 16;
        const int32_t minY = key.cy * 16;
        const int32_t minZ = key.cz * 16;
        const int32_t span = static_cast<int32_t>(kLightGridDim * kLightGridCellSize);
        if (minX + 16 >= mLightGridOrigin[0] - 24 && minX <= mLightGridOrigin[0] + span + 24 &&
            minY + 16 >= mLightGridOrigin[1] - 24 && minY <= mLightGridOrigin[1] + span + 24 &&
            minZ + 16 >= mLightGridOrigin[2] - 24 && minZ <= mLightGridOrigin[2] + span + 24) {
            mEmissivesDirty = true;
        }
    }
}

void ChunkGeometryPool::RemoveSubchunkEmissiveLights(const SubchunkKey& key) {
    std::lock_guard<std::mutex> lock(mEmissiveMutex);
    if (mSubchunkEmissives.erase(key) > 0u) {
        mEmissivesDirty = true;
    }
}

void ChunkGeometryPool::FlushEmissiveLights(
    ID3D12GraphicsCommandList* cmdList,
    const float                cameraPos[3],
    uint32_t                   slotIndex,
    uint32_t                   numSlots
) {
    if (cmdList == nullptr || !mEmissiveBuffer || !mEmissiveUpload || mMappedEmissive == nullptr ||
        !mLightGridCellsBuffer || !mLightGridIndicesBuffer ||
        mMappedLightGridCells == nullptr || mMappedLightGridIndices == nullptr) {
        return;
    }

    auto packBlockKey = [](int32_t bx, int32_t by, int32_t bz) noexcept -> uint64_t {
        return (static_cast<uint64_t>(static_cast<uint32_t>(bx + 0x100000) & 0x3FFFFFu) << 42u) |
               (static_cast<uint64_t>(static_cast<uint32_t>(bz + 0x100000) & 0x3FFFFFu) << 20u) |
               static_cast<uint64_t>(static_cast<uint32_t>(by + 0x10000) & 0xFFFFFu);
    };
    auto splitMix64 = [](uint64_t x) noexcept -> uint64_t {
        x += 0x9E3779B97F4A7C15ull;
        x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
        x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
        return x ^ (x >> 31u);
    };

    const float    camX        = cameraPos ? cameraPos[0] : 0.0f;
    const float    camY        = cameraPos ? cameraPos[1] : 0.0f;
    const float    camZ        = cameraPos ? cameraPos[2] : 0.0f;
    const uint32_t safeSlots   = std::clamp(numSlots, 1u, kEmissiveUploadSlots);
    const uint32_t safeSlot    = slotIndex % safeSlots;
    const uint64_t emUploadOff = static_cast<uint64_t>(safeSlot) * mEmissiveSlotBytes;
    const uint64_t clUploadOff = static_cast<uint64_t>(safeSlot) * mLightGridCellsBytes;
    const uint64_t ixUploadOff = static_cast<uint64_t>(safeSlot) * mLightGridIndicesBytes;

    constexpr int32_t kCellSz   = static_cast<int32_t>(kLightGridCellSize);
    constexpr int32_t kGridSpan = static_cast<int32_t>(kLightGridDim * kLightGridCellSize);
    constexpr int32_t kHalfSpan = kGridSpan / 2;

    const int32_t newOrigin[3] = {
        ((static_cast<int32_t>(std::floor(camX)) >> 3) * kCellSz) - kHalfSpan,
        ((static_cast<int32_t>(std::floor(camY)) >> 3) * kCellSz) - kHalfSpan,
        ((static_cast<int32_t>(std::floor(camZ)) >> 3) * kCellSz) - kHalfSpan
    };

    uint32_t highWaterCount   = 0u;
    uint32_t totalGridIndices = 0u;

    {
        std::lock_guard<std::mutex> lock(mEmissiveMutex);
        const bool originMoved =
            !mHasLightGridOrigin ||
            newOrigin[0] != mLightGridOrigin[0] ||
            newOrigin[1] != mLightGridOrigin[1] ||
            newOrigin[2] != mLightGridOrigin[2];

        if (!mEmissivesDirty && !originMoved) {
            return;
        }

        const float minX = static_cast<float>(newOrigin[0]);
        const float minY = static_cast<float>(newOrigin[1]);
        const float minZ = static_cast<float>(newOrigin[2]);
        const float maxX = minX + static_cast<float>(kGridSpan);
        const float maxY = minY + static_cast<float>(kGridSpan);
        const float maxZ = minZ + static_cast<float>(kGridSpan);

        mCandidatesScratch.clear();
        for (const auto& [sk, list] : mSubchunkEmissives) {
            (void)sk;
            for (const auto& light : list) {
                const float r = std::max(light.radius, 0.5f);
                if (light.position[0] + r < minX || light.position[0] - r >= maxX ||
                    light.position[1] + r < minY || light.position[1] - r >= maxY ||
                    light.position[2] + r < minZ || light.position[2] - r >= maxZ) {
                    continue;
                }
                const int32_t  bx     = static_cast<int32_t>(std::floor(light.position[0]));
                const int32_t  by     = static_cast<int32_t>(std::floor(light.position[1]));
                const int32_t  bz     = static_cast<int32_t>(std::floor(light.position[2]));
                const uint64_t bkey   = packBlockKey(bx, by, bz);
                const float    lum    = 0.2126f * light.radiance[0] + 0.7152f * light.radiance[1] + 0.0722f * light.radiance[2];
                const float    cdx    = light.position[0] - camX;
                const float    cdy    = light.position[1] - camY;
                const float    cdz    = light.position[2] - camZ;
                const float    distSq = cdx * cdx + cdy * cdy + cdz * cdz;
                const float    score  = (lum * r * r) / (distSq + 256.0f);
                mCandidatesScratch.push_back(CandidateLight{ bkey, splitMix64(bkey), score, light });
            }
        }

        if (mCandidatesScratch.size() > mMaxEmissiveLights) {
            static bool sEmitCapLogged = false;
            if (!sEmitCapLogged) {
                sEmitCapLogged = true;
                char cBuf[160]{};
                std::snprintf(
                    cBuf, sizeof(cBuf),
                    "[LIGHTGRID_EMIT_CAP] candidates=%zu cap=%u",
                    mCandidatesScratch.size(), mMaxEmissiveLights
                );
                hook::D3D12ArkeHook::LogCalibrationLine(cBuf);
            }
            std::partial_sort(
                mCandidatesScratch.begin(),
                mCandidatesScratch.begin() + static_cast<ptrdiff_t>(mMaxEmissiveLights),
                mCandidatesScratch.end(),
                [](const CandidateLight& a, const CandidateLight& b) noexcept {
                    if (a.power != b.power) return a.power > b.power;
                    return a.tieHash < b.tieHash;
                }
            );
            mCandidatesScratch.resize(mMaxEmissiveLights);
        }

        std::unordered_map<uint64_t, size_t> wantedIdx;
        wantedIdx.reserve(mCandidatesScratch.size() * 2u + 16u);
        for (size_t i = 0; i < mCandidatesScratch.size(); ++i) {
            wantedIdx[mCandidatesScratch[i].blockKey] = i;
        }

        for (uint32_t s = 0u; s < mMaxEmissiveLights; ++s) {
            const uint64_t curKey = mSlotKeys[s];
            if (curKey != UINT64_MAX && wantedIdx.find(curKey) == wantedIdx.end()) {
                mKeyToSlot.erase(curKey);
                mSlotKeys[s]          = UINT64_MAX;
                mSlotTieHash[s]       = 0ull;
                mSlotLights[s].radius = 0.0f;
                mFreeSlots.push_back(s);
            }
        }

        for (const auto& [bkey, cIdx] : wantedIdx) {
            const CandidateLight& cand = mCandidatesScratch[cIdx];
            auto it = mKeyToSlot.find(bkey);
            if (it != mKeyToSlot.end()) {
                mSlotLights[it->second] = cand.light;
            } else if (!mFreeSlots.empty()) {
                const uint32_t slot = mFreeSlots.back();
                mFreeSlots.pop_back();
                mKeyToSlot[bkey]    = slot;
                mSlotKeys[slot]     = bkey;
                mSlotTieHash[slot]  = cand.tieHash;
                mSlotLights[slot]   = cand.light;
            }
        }

        for (uint32_t s = 0u; s < mMaxEmissiveLights; ++s) {
            if (mSlotKeys[s] != UINT64_MAX) {
                highWaterCount = s + 1u;
            }
        }

        for (auto& b : mCellBuckets) {
            b.clear();
        }
        const float invCell = 1.0f / static_cast<float>(kCellSz);
        for (uint32_t s = 0u; s < highWaterCount; ++s) {
            if (mSlotKeys[s] == UINT64_MAX || mSlotLights[s].radius <= 0.0f) {
                continue;
            }
            const abi::EmissiveLight& lgt = mSlotLights[s];
            const float r = lgt.radius;
            const int32_t x0 = std::clamp(static_cast<int32_t>(std::floor((lgt.position[0] - r - minX) * invCell)), 0, static_cast<int32_t>(kLightGridDim) - 1);
            const int32_t x1 = std::clamp(static_cast<int32_t>(std::floor((lgt.position[0] + r - minX) * invCell)), 0, static_cast<int32_t>(kLightGridDim) - 1);
            const int32_t y0 = std::clamp(static_cast<int32_t>(std::floor((lgt.position[1] - r - minY) * invCell)), 0, static_cast<int32_t>(kLightGridDim) - 1);
            const int32_t y1 = std::clamp(static_cast<int32_t>(std::floor((lgt.position[1] + r - minY) * invCell)), 0, static_cast<int32_t>(kLightGridDim) - 1);
            const int32_t z0 = std::clamp(static_cast<int32_t>(std::floor((lgt.position[2] - r - minZ) * invCell)), 0, static_cast<int32_t>(kLightGridDim) - 1);
            const int32_t z1 = std::clamp(static_cast<int32_t>(std::floor((lgt.position[2] + r - minZ) * invCell)), 0, static_cast<int32_t>(kLightGridDim) - 1);

            for (int32_t cz = z0; cz <= z1; ++cz) {
                const uint32_t zBase = static_cast<uint32_t>(cz) * kLightGridDim * kLightGridDim;
                for (int32_t cy = y0; cy <= y1; ++cy) {
                    const uint32_t yBase = zBase + static_cast<uint32_t>(cy) * kLightGridDim;
                    for (int32_t cx = x0; cx <= x1; ++cx) {
                        mCellBuckets[yBase + static_cast<uint32_t>(cx)].push_back(s);
                    }
                }
            }
        }

        auto* dstEmissives = reinterpret_cast<abi::EmissiveLight*>(mMappedEmissive + emUploadOff);
        if (highWaterCount > 0u) {
            std::memcpy(dstEmissives, mSlotLights.data(), static_cast<size_t>(highWaterCount) * sizeof(abi::EmissiveLight));
        }

        auto* dstCells   = reinterpret_cast<abi::LightGridCell*>(mMappedLightGridCells + clUploadOff);
        auto* dstIndices = reinterpret_cast<uint32_t*>(mMappedLightGridIndices + ixUploadOff);

        bool overflowed = false;
        size_t maxCellBucket = 0u;
        for (uint32_t cellIdx = 0u; cellIdx < kLightGridTotalCells; ++cellIdx) {
            auto& bucket = mCellBuckets[cellIdx];
            if (bucket.empty()) {
                dstCells[cellIdx] = abi::LightGridCell{ totalGridIndices, 0u };
                continue;
            }
            maxCellBucket = std::max(maxCellBucket, bucket.size());
            if (bucket.size() > kMaxLightsPerCell) {
                const uint32_t cx = cellIdx % kLightGridDim;
                const uint32_t cy = (cellIdx / kLightGridDim) % kLightGridDim;
                const uint32_t cz = cellIdx / (kLightGridDim * kLightGridDim);
                const float cMinX = minX + static_cast<float>(cx * kCellSz);
                const float cMinY = minY + static_cast<float>(cy * kCellSz);
                const float cMinZ = minZ + static_cast<float>(cz * kCellSz);
                const float cMaxX = cMinX + static_cast<float>(kCellSz);
                const float cMaxY = cMinY + static_cast<float>(kCellSz);
                const float cMaxZ = cMinZ + static_cast<float>(kCellSz);
                auto scoreSlot = [&](uint32_t s) noexcept -> float {
                    const abi::EmissiveLight& l = mSlotLights[s];
                    const float dx = std::max({ cMinX - l.position[0], 0.0f, l.position[0] - cMaxX });
                    const float dy = std::max({ cMinY - l.position[1], 0.0f, l.position[1] - cMaxY });
                    const float dz = std::max({ cMinZ - l.position[2], 0.0f, l.position[2] - cMaxZ });
                    const float lum = 0.2126f * l.radiance[0] + 0.7152f * l.radiance[1] + 0.0722f * l.radiance[2];
                    return lum / (dx * dx + dy * dy + dz * dz + 0.35f);
                };
                std::partial_sort(
                    bucket.begin(),
                    bucket.begin() + static_cast<ptrdiff_t>(kMaxLightsPerCell),
                    bucket.end(),
                    [&](uint32_t a, uint32_t b) noexcept {
                        const float sa = scoreSlot(a);
                        const float sb = scoreSlot(b);
                        if (sa != sb) return sa > sb;
                        return mSlotTieHash[a] < mSlotTieHash[b];
                    }
                );
                bucket.resize(kMaxLightsPerCell);
            }

            const uint32_t avail    = (totalGridIndices < kMaxLightGridIndices) ? (kMaxLightGridIndices - totalGridIndices) : 0u;
            const uint32_t writeCnt = static_cast<uint32_t>(std::min<size_t>(bucket.size(), avail));
            if (writeCnt < bucket.size()) {
                overflowed = true;
            }
            dstCells[cellIdx] = abi::LightGridCell{ totalGridIndices, writeCnt };
            if (writeCnt > 0u) {
                std::memcpy(dstIndices + totalGridIndices, bucket.data(), static_cast<size_t>(writeCnt) * sizeof(uint32_t));
                totalGridIndices += writeCnt;
            }
        }

        if (maxCellBucket > kMaxLightsPerCell) {
            static bool sCellCapLogged = false;
            if (!sCellCapLogged) {
                sCellCapLogged = true;
                char bBuf[160]{};
                std::snprintf(
                    bBuf, sizeof(bBuf),
                    "[LIGHTGRID_CELL_CAP] maxBucket=%zu cap=%u",
                    maxCellBucket, kMaxLightsPerCell
                );
                hook::D3D12ArkeHook::LogCalibrationLine(bBuf);
            }
        }

        if (overflowed && !mOverflowLogged) {
            mOverflowLogged = true;
            char oBuf[160]{};
            std::snprintf(
                oBuf, sizeof(oBuf),
                "[LIGHTGRID_OVERFLOW] truncated g_LightGridIndices at %u",
                kMaxLightGridIndices
            );
            hook::D3D12ArkeHook::LogCalibrationLine(oBuf);
        }

        const bool wasDirty  = mEmissivesDirty;
        mActiveEmissiveCount = highWaterCount;
        mLightGridIndexCount = totalGridIndices;
        mLightGridOrigin[0]  = newOrigin[0];
        mLightGridOrigin[1]  = newOrigin[1];
        mLightGridOrigin[2]  = newOrigin[2];
        mEmissivesDirty      = false;
        mHasLightGridOrigin  = true;

        static uint32_t sResortLogCount = 0u;
        if (sResortLogCount < 40u) {
            ++sResortLogCount;
            char rBuf[224]{};
            std::snprintf(
                rBuf, sizeof(rBuf),
                "[LIGHTGRID_BUILD] reason=%s slots=%u indices=%u origin=(%d,%d,%d)",
                wasDirty ? "dirty" : "origin", highWaterCount, totalGridIndices,
                newOrigin[0], newOrigin[1], newOrigin[2]
            );
            hook::D3D12ArkeHook::LogCalibrationLine(rBuf);
        }
    }

    D3D12_RESOURCE_BARRIER toCopy[3]{};
    uint32_t numCopy = 0u;
    auto pushBarrier = [&](ID3D12Resource* res) {
        D3D12_RESOURCE_BARRIER& b = toCopy[numCopy++];
        b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource   = res;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
    };

    if (highWaterCount > 0u)   pushBarrier(mEmissiveBuffer.Get());
    pushBarrier(mLightGridCellsBuffer.Get());
    if (totalGridIndices > 0u) pushBarrier(mLightGridIndicesBuffer.Get());
    cmdList->ResourceBarrier(numCopy, toCopy);

    if (highWaterCount > 0u) {
        cmdList->CopyBufferRegion(
            mEmissiveBuffer.Get(), 0,
            mEmissiveUpload.Get(), emUploadOff,
            static_cast<uint64_t>(highWaterCount) * sizeof(abi::EmissiveLight)
        );
    }
    cmdList->CopyBufferRegion(
        mLightGridCellsBuffer.Get(), 0,
        mLightGridCellsUpload.Get(), clUploadOff,
        static_cast<uint64_t>(kLightGridTotalCells) * sizeof(abi::LightGridCell)
    );
    if (totalGridIndices > 0u) {
        cmdList->CopyBufferRegion(
            mLightGridIndicesBuffer.Get(), 0,
            mLightGridIndicesUpload.Get(), ixUploadOff,
            static_cast<uint64_t>(totalGridIndices) * sizeof(uint32_t)
        );
    }

    for (uint32_t i = 0u; i < numCopy; ++i) {
        toCopy[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        toCopy[i].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }
    cmdList->ResourceBarrier(numCopy, toCopy);
}

} // namespace vanillart::dxr
