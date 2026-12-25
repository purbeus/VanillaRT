#include "dxr/ChunkGeometryPool.h"

#include <algorithm>
#include <cmath>
#include "hook/D3D12Runtime.h"
#include <cstdio>
#include <cstring>

namespace vibrantpt::dxr {

namespace {

uint32_t AlignUp(uint32_t value, uint32_t alignment) noexcept {
    if (alignment <= 1u) return value;
    const uint64_t mask = static_cast<uint64_t>(alignment) - 1ull;
    if ((alignment & (alignment - 1u)) != 0u) return 0u;
    const uint64_t aligned = (static_cast<uint64_t>(value) + mask) & ~mask;
    return (aligned <= static_cast<uint64_t>(UINT32_MAX)) ? static_cast<uint32_t>(aligned) : 0u;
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
    if (requestedBytes == 0u || alignment == 0u || (alignment & (alignment - 1u)) != 0u) {
        return {};
    }
    const uint32_t effAlign    = std::max(alignment, 16u);
    const uint32_t alignedSize = AlignUp(requestedBytes, effAlign);
    if (alignedSize == 0u || alignedSize > mCapacity) {
        return {};
    }

    for (size_t i = 0; i < mFreeBlocks.size(); ++i) {
        Block& blk = mFreeBlocks[i];
        const uint64_t mask  = static_cast<uint64_t>(effAlign) - 1ull;
        const uint64_t start = (static_cast<uint64_t>(blk.offset) + mask) & ~mask;
        if (start < blk.offset || start > mCapacity) {
            continue;
        }
        const uint64_t pad = start - static_cast<uint64_t>(blk.offset);
        if (pad > blk.size || (static_cast<uint64_t>(blk.size) - pad) < alignedSize ||
            start + alignedSize > mCapacity) {
            continue;
        }

        const uint32_t start32  = static_cast<uint32_t>(start);
        const uint32_t pad32    = static_cast<uint32_t>(pad);
        const uint32_t remAfter = blk.size - pad32 - alignedSize;
        if (pad32 > 0u && remAfter > 0u) {
            const uint32_t remStart = start32 + alignedSize;
            blk.size = pad32;
            mFreeBlocks.insert(mFreeBlocks.begin() + static_cast<ptrdiff_t>(i + 1), Block{ remStart, remAfter });
        } else if (pad32 > 0u) {
            blk.size = pad32;
        } else if (remAfter > 0u) {
            blk.offset = start32 + alignedSize;
            blk.size   = remAfter;
        } else {
            mFreeBlocks.erase(mFreeBlocks.begin() + static_cast<ptrdiff_t>(i));
        }

        mUsedBytes += alignedSize;
        return PoolAllocation{ start32, alignedSize };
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
    uint32_t      maxEmissiveLights,
    uint32_t      stagingBytes
) {
    if (device == nullptr || vertexPoolBytes == 0u || indexPoolBytes == 0u || maxEmissiveLights == 0u) {
        return false;
    }
    const uint64_t rawEmissiveBytes = static_cast<uint64_t>(maxEmissiveLights) * sizeof(abi::EmissiveLight);
    if (rawEmissiveBytes > static_cast<uint64_t>(UINT32_MAX) - 256ull) {
        return false;
    }

    Shutdown();

    const uint32_t kStagingBytes       = std::max<uint32_t>(stagingBytes, 6u * 1024u * 1024u);
    const uint32_t emissiveBytes       = AlignUp(static_cast<uint32_t>(rawEmissiveBytes), 256u);
    const uint64_t emissiveUploadBytes = static_cast<uint64_t>(kEmissiveUploadSlots) * emissiveBytes;
    if (emissiveBytes == 0u) {
        return false;
    }

    const bool ok =
        CreatePoolBuffer(device, vertexPoolBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mVertexPool) &&
        CreatePoolBuffer(device, indexPoolBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mIndexPool) &&
        CreatePoolBuffer(device, kStagingBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, mUploadStaging) &&
        CreatePoolBuffer(device, emissiveBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mEmissiveBuffer) &&
        CreatePoolBuffer(device, emissiveUploadBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, mEmissiveUpload);

    if (!ok) {
        Shutdown();
        return false;
    }

    const D3D12_RANGE emptyRead{ 0, 0 };
    if (FAILED(mUploadStaging->Map(0, &emptyRead, reinterpret_cast<void**>(&mMappedStaging))) ||
        FAILED(mEmissiveUpload->Map(0, &emptyRead, reinterpret_cast<void**>(&mMappedEmissive)))) {
        Shutdown();
        return false;
    }

    mUploadCapacity        = kStagingBytes;
    mUploadCursor          = 0u;
    mUploadSlotLimit       = kStagingBytes;
    mEmissiveSlotBytes     = emissiveBytes;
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
        mSlotHighWater              = 0u;
        mEmissiveGeneration         = 0ull;
        mUploadedEmissiveGeneration = 0ull;
        mHasLastCamPos              = false;
        mEmissivesDirty             = true;
        mHasLightGridOrigin         = false;
        // w51: Replay any emissives submitted before Initialize() so initial spawn/valley chunks NEVER lose their lights!
        mSubchunkSlots.clear();
        mDirtyEmitterSlots.clear();
        mSlotHighWater = 0u;
        for (const auto& [sk, lvec] : mSubchunkEmissives) {
            if (lvec.empty()) continue;
            auto& assigned = mSubchunkSlots[sk];
            assigned.reserve(lvec.size());
            for (const abi::EmissiveLight& l : lvec) {
                if (mFreeSlots.empty()) break;
                const uint32_t slot = mFreeSlots.back();
                mFreeSlots.pop_back();
                mSlotLights[slot] = l;
                if (slot + 1u > mSlotHighWater) mSlotHighWater = slot + 1u;
                assigned.push_back(slot);
                mDirtyEmitterSlots.push_back(slot);
            }
        }
        mActiveEmissiveCount = mSlotHighWater;
        if (!mDirtyEmitterSlots.empty()) {
            ++mEmissiveGeneration;
            mEmissivesDirty = true;
        }
        mOverflowLogged             = false;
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

    mVertexPool.Reset();
    mIndexPool.Reset();
    mUploadStaging.Reset();
    mEmissiveBuffer.Reset();
    mEmissiveUpload.Reset();
    mRetired.clear();

    {
        std::lock_guard<std::mutex> lock(mEmissiveMutex);
        mSubchunkEmissives.clear();
        mCandidatesScratch.clear();
        mSelectScratch.clear();
        mKeyToSlot.clear();
        mSlotKeys.clear();
        mSlotTieHash.clear();
        mSlotLights.clear();
        mFreeSlots.clear();
        mEmissivesDirty     = false;
        mHasLightGridOrigin = false;
        mOverflowLogged     = false;
    }

    mUploadCapacity        = 0u;
    mUploadCursor          = 0u;
    mUploadSlotLimit       = 0u;
    mEmissiveSlotBytes     = 0u;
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

    const uint32_t alignedVert   = AlignUp(vertBytes, 16u);
    const uint32_t alignedIdx    = AlignUp(idxBytes, 16u);
    const uint32_t stagingCursor = AlignUp(mUploadCursor, 16u);
    if (alignedVert == 0u || alignedIdx == 0u || (mUploadCursor > 0u && stagingCursor == 0u)) {
        mLastStageFailReason = "staging_overflow";
        return false;
    }
    const uint64_t stagingNeed = static_cast<uint64_t>(alignedVert) + static_cast<uint64_t>(alignedIdx);
    if (stagingCursor > mUploadSlotLimit || stagingNeed > static_cast<uint64_t>(mUploadSlotLimit - stagingCursor)) {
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

bool ChunkGeometryPool::SetSubchunkEmissiveLights(
    const SubchunkKey&             key,
    std::vector<abi::EmissiveLight> lights
) {
    std::lock_guard<std::mutex> lock(mEmissiveMutex);
    const uint32_t cap = (mMaxEmissiveLights > 0u) ? mMaxEmissiveLights : abi::kEmitterSortCapacity;
    if (mSlotLights.size() < cap) {
        mSlotLights.resize(cap, abi::EmissiveLight{});
    }

    auto it = mSubchunkEmissives.find(key);
    auto existingSlotIt = mSubchunkSlots.find(key);
    if (lights.empty()) {
        if (it == mSubchunkEmissives.end() && existingSlotIt == mSubchunkSlots.end()) {
            return false;
        }
        if (it != mSubchunkEmissives.end()) {
            mSubchunkEmissives.erase(it);
        }
    } else {
        if (it != mSubchunkEmissives.end() &&
            existingSlotIt != mSubchunkSlots.end() &&
            it->second.size() == lights.size() &&
            existingSlotIt->second.size() == lights.size() &&
            std::memcmp(it->second.data(), lights.data(), lights.size() * sizeof(abi::EmissiveLight)) == 0) {
            return false;
        }
        mSubchunkEmissives[key] = lights;
    }

    // Free previous slots owned by this subchunk (O(old subchunk lights))
    auto sit = mSubchunkSlots.find(key);
    if (sit != mSubchunkSlots.end()) {
        for (uint32_t slot : sit->second) {
            if (slot < cap) {
                mSlotLights[slot] = abi::EmissiveLight{}; // radius = 0 -> culled on GPU
                mFreeSlots.push_back(slot);
                mDirtyEmitterSlots.push_back(slot);
            }
        }
        if (lights.empty()) {
            mSubchunkSlots.erase(sit);
        } else {
            sit->second.clear();
        }
    }

    // Assign persistent slots for new lights; if cap is exhausted, evict the farthest subchunk from camera
    if (!lights.empty()) {
        bool incomingHasNonLava = false;
        for (const abi::EmissiveLight& l : lights) if (((l.blockTypeId >> 24u) & 7u) != 3u) { incomingHasNonLava = true; break; }
        auto evictFarthestSubchunk = [&](bool allowLavaEvict) -> bool {
            const float refX = mHasLastCamPos ? mLastCamPos[0] : static_cast<float>(key.cx * 16 + 8);
            const float refY = mHasLastCamPos ? mLastCamPos[1] : static_cast<float>(key.cy * 16 + 8);
            const float refZ = mHasLastCamPos ? mLastCamPos[2] : static_cast<float>(key.cz * 16 + 8);
            const float kdx  = static_cast<float>(key.cx * 16 + 8) - refX;
            const float kdy  = static_cast<float>(key.cy * 16 + 8) - refY;
            const float kdz  = static_cast<float>(key.cz * 16 + 8) - refZ;
            const float keyD2 = kdx * kdx + kdy * kdy + kdz * kdz;

            SubchunkKey victim{};
            float       bestD2 = keyD2;
            bool        found  = false;
            for (const auto& [sk, slots] : mSubchunkSlots) {
                if (sk == key || sk.cy == 127 || slots.empty()) {
                    continue;
                }
                const float dx = static_cast<float>(sk.cx * 16 + 8) - refX;
                const float dy = static_cast<float>(sk.cy * 16 + 8) - refY;
                const float dz = static_cast<float>(sk.cz * 16 + 8) - refZ;
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 > bestD2) {
                    bestD2 = d2;
                    victim = sk;
                    found  = true;
                }
            }
            if (!found && allowLavaEvict) {
                float bestLavaD2 = -1.0f;
                for (const auto& [sk, slots] : mSubchunkSlots) {
                    if (sk == key || slots.empty()) continue;
                    bool allLava = true;
                    for (uint32_t s : slots) if (s < cap && (((mSlotLights[s].blockTypeId >> 24u) & 7u) != 3u)) { allLava = false; break; }
                    if (!allLava) continue;
                    const float dx = static_cast<float>(sk.cx * 16 + 8) - refX, dy = static_cast<float>(sk.cy * 16 + 8) - refY, dz = static_cast<float>(sk.cz * 16 + 8) - refZ;
                    const float d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 > bestLavaD2) { bestLavaD2 = d2; victim = sk; found = true; }
                }
            }
            if (!found) {
                return false;
            }
            auto vit = mSubchunkSlots.find(victim);
            if (vit != mSubchunkSlots.end()) {
                for (uint32_t s : vit->second) {
                    if (s < cap) {
                        mSlotLights[s] = abi::EmissiveLight{};
                        mFreeSlots.push_back(s);
                        mDirtyEmitterSlots.push_back(s);
                    }
                }
                mSubchunkSlots.erase(vit);
            }
            mSubchunkEmissives.erase(victim);
            return !mFreeSlots.empty();
        };

        auto& assigned = mSubchunkSlots[key];
        assigned.reserve(lights.size());
        for (const abi::EmissiveLight& l : lights) {
            if (mFreeSlots.empty() && mSlotHighWater >= cap) {
                const bool isPrio = (((l.blockTypeId >> 24u) & 7u) != 3u);
                if (!evictFarthestSubchunk(incomingHasNonLava && isPrio)) {
                    break;
                }
            }
            uint32_t slot = UINT32_MAX;
            if (!mFreeSlots.empty()) {
                slot = mFreeSlots.back();
                mFreeSlots.pop_back();
            } else if (mSlotHighWater < cap) {
                slot = mSlotHighWater++;
            } else {
                break;
            }
            mSlotLights[slot] = l;
            if (slot + 1u > mSlotHighWater) {
                mSlotHighWater = slot + 1u;
            }
            assigned.push_back(slot);
            mDirtyEmitterSlots.push_back(slot);
        }
    }

    mActiveEmissiveCount = mSlotHighWater;
    ++mEmissiveGeneration;
    mEmissivesDirty = true;
    const float bx = static_cast<float>(key.cx * 16);
    const float by = static_cast<float>(key.cy * 16);
    const float bz = static_cast<float>(key.cz * 16);
    const DirtyAabb da{ { bx - 16.0f, by - 16.0f, bz - 16.0f }, { bx + 32.0f, by + 32.0f, bz + 32.0f } };
    if (mDirtyAabbs.size() < 16u) { mDirtyAabbs.push_back(da); } else { mDirtyAabbs.back() = da; }
    return true;
}

uint32_t ChunkGeometryPool::DrainDirtyAabbs(float outMinMaxPairs[32][4], uint32_t maxPairs) noexcept {
    std::lock_guard<std::mutex> lock(mEmissiveMutex);
    const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(mDirtyAabbs.size()), std::min(maxPairs, 16u));
    for (uint32_t i = 0u; i < n; ++i) {
        outMinMaxPairs[i * 2u][0]     = mDirtyAabbs[i].minPos[0];
        outMinMaxPairs[i * 2u][1]     = mDirtyAabbs[i].minPos[1];
        outMinMaxPairs[i * 2u][2]     = mDirtyAabbs[i].minPos[2];
        outMinMaxPairs[i * 2u][3]     = 0.0f;
        outMinMaxPairs[i * 2u + 1u][0] = mDirtyAabbs[i].maxPos[0];
        outMinMaxPairs[i * 2u + 1u][1] = mDirtyAabbs[i].maxPos[1];
        outMinMaxPairs[i * 2u + 1u][2] = mDirtyAabbs[i].maxPos[2];
        outMinMaxPairs[i * 2u + 1u][3] = 0.0f;
    }
    mDirtyAabbs.clear();
    return n;
}

bool ChunkGeometryPool::RemoveSubchunkEmissiveLights(const SubchunkKey& key) {
    std::lock_guard<std::mutex> lock(mEmissiveMutex);
    mSubchunkEmissives.erase(key);
    auto sit = mSubchunkSlots.find(key);
    if (sit == mSubchunkSlots.end()) {
        return false;
    }
    for (uint32_t slot : sit->second) {
        if (slot < mSlotLights.size()) {
            mSlotLights[slot] = abi::EmissiveLight{};
            mFreeSlots.push_back(slot);
            mDirtyEmitterSlots.push_back(slot);
        }
    }
    mSubchunkSlots.erase(sit);
    ++mEmissiveGeneration;
    mEmissivesDirty = true;
    const float bx = static_cast<float>(key.cx * 16);
    const float by = static_cast<float>(key.cy * 16);
    const float bz = static_cast<float>(key.cz * 16);
    const DirtyAabb da{ { bx - 16.0f, by - 16.0f, bz - 16.0f }, { bx + 32.0f, by + 32.0f, bz + 32.0f } };
    if (mDirtyAabbs.size() < 16u) { mDirtyAabbs.push_back(da); } else { mDirtyAabbs.back() = da; }
    return true;
}

void ChunkGeometryPool::ClearAllEmissiveLights() noexcept {
    std::lock_guard<std::mutex> lock(mEmissiveMutex);
    const uint32_t cap = (mMaxEmissiveLights > 0u) ? mMaxEmissiveLights : static_cast<uint32_t>(mSlotLights.size());
    mSubchunkEmissives.clear();
    mSubchunkSlots.clear();
    mCandidatesScratch.clear();
    mKeyToSlot.clear();
    mDirtyAabbs.clear();
    mDirtyEmitterSlots.clear();
    const uint32_t clearCount = std::min<uint32_t>(mSlotHighWater, static_cast<uint32_t>(mSlotLights.size()));
    for (uint32_t s = 0u; s < clearCount; ++s) {
        mSlotLights[s] = abi::EmissiveLight{};
        mDirtyEmitterSlots.push_back(s);
    }
    std::fill(mSlotKeys.begin(), mSlotKeys.end(), UINT64_MAX);
    std::fill(mSlotTieHash.begin(), mSlotTieHash.end(), 0ull);
    mFreeSlots.clear();
    mFreeSlots.reserve(cap);
    for (uint32_t i = cap; i > 0u; --i) {
        mFreeSlots.push_back(i - 1u);
    }
    mSlotHighWater       = 0u;
    mActiveEmissiveCount = 0u;
    mHasLastCamPos       = false;
    ++mEmissiveGeneration;
    mEmissivesDirty      = true;
}

void ChunkGeometryPool::FlushEmissiveLights(
    ID3D12GraphicsCommandList* cmdList,
    const float                cameraPos[3],
    uint32_t                   slotIndex,
    uint32_t                   numSlots
) {
    if (cmdList == nullptr || !mEmissiveBuffer || !mEmissiveUpload || mMappedEmissive == nullptr) {
        return;
    }

    static thread_local std::vector<uint32_t> dirtyLocal;
    dirtyLocal.clear();
    const uint32_t safeSlots   = std::clamp(numSlots, 1u, kEmissiveUploadSlots);
    const uint32_t safeSlot    = slotIndex % safeSlots;
    const uint64_t emUploadOff = static_cast<uint64_t>(safeSlot) * mEmissiveSlotBytes;
    auto* dstEmissives = reinterpret_cast<abi::EmissiveLight*>(mMappedEmissive + emUploadOff);

    {
        std::lock_guard<std::mutex> lock(mEmissiveMutex);
        if (cameraPos != nullptr) {
            mLastCamPos[0] = cameraPos[0];
            mLastCamPos[1] = cameraPos[1];
            mLastCamPos[2] = cameraPos[2];
            mHasLastCamPos = true;
        }
        if (!mEmissivesDirty || mDirtyEmitterSlots.empty()) {
            mEmissivesDirty = false;
            return;
        }
        dirtyLocal.swap(mDirtyEmitterSlots);
        mEmissivesDirty = false;

        std::sort(dirtyLocal.begin(), dirtyLocal.end());
        dirtyLocal.erase(std::unique(dirtyLocal.begin(), dirtyLocal.end()), dirtyLocal.end());

        for (uint32_t s : dirtyLocal) {
            if (s < mSlotLights.size() && s < mMaxEmissiveLights) {
                dstEmissives[s] = mSlotLights[s];
            }
        }
        mActiveEmissiveCount = mSlotHighWater;
    }

    if (dirtyLocal.empty()) {
        return;
    }

    D3D12_RESOURCE_BARRIER toCopy{};
    toCopy.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    toCopy.Transition.pResource   = mEmissiveBuffer.Get();
    toCopy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    toCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    toCopy.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
    cmdList->ResourceBarrier(1, &toCopy);

    // Coalesce contiguous dirty slots into minimal CopyBufferRegion calls (strictly O(changed))
    size_t i = 0;
    while (i < dirtyLocal.size()) {
        const uint32_t runStart = dirtyLocal[i];
        uint32_t       runEnd   = runStart;
        ++i;
        while (i < dirtyLocal.size() && dirtyLocal[i] == runEnd + 1u) {
            runEnd = dirtyLocal[i];
            ++i;
        }
        if (runStart < mMaxEmissiveLights) {
            const uint32_t clampedEnd = std::min(runEnd, mMaxEmissiveLights - 1u);
            const uint64_t byteOff    = static_cast<uint64_t>(runStart) * sizeof(abi::EmissiveLight);
            const uint64_t byteLen    = static_cast<uint64_t>(clampedEnd - runStart + 1u) * sizeof(abi::EmissiveLight);
            cmdList->CopyBufferRegion(
                mEmissiveBuffer.Get(), byteOff,
                mEmissiveUpload.Get(), emUploadOff + byteOff,
                byteLen
            );
        }
    }

    D3D12_RESOURCE_BARRIER toSrv = toCopy;
    toSrv.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    toSrv.Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmdList->ResourceBarrier(1, &toSrv);
    ++mUploadedEmissiveGeneration;
}

uint32_t ChunkGeometryPool::SelectNearestActiveEmitters(
    const float cameraPos[3],
    uint32_t*   outSlots,
    uint32_t    maxOut
) const noexcept {
    if (outSlots == nullptr || maxOut == 0u) {
        return 0u;
    }
    const float cx = (cameraPos != nullptr && std::isfinite(cameraPos[0])) ? cameraPos[0] : 0.0f;
    const float cy = (cameraPos != nullptr && std::isfinite(cameraPos[1])) ? cameraPos[1] : 0.0f;
    const float cz = (cameraPos != nullptr && std::isfinite(cameraPos[2])) ? cameraPos[2] : 0.0f;

    std::lock_guard<std::mutex> lock(mEmissiveMutex);
    const uint32_t limit = std::min<uint32_t>(mSlotHighWater, static_cast<uint32_t>(mSlotLights.size()));
    if (limit == 0u) {
        return 0u;
    }

    mSelectScratch.clear();
    if (mSelectScratch.capacity() < std::min<uint32_t>(limit, 4096u)) {
        mSelectScratch.reserve(std::min<uint32_t>(limit, 4096u));
    }

    for (uint32_t s = 0u; s < limit; ++s) {
        const abi::EmissiveLight& l = mSlotLights[s];
        if (l.radius <= 0.0f) continue;
        const float dx = l.position[0] - cx;
        const float dy = l.position[1] - cy;
        const float dz = l.position[2] - cz;
        if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz)) continue;
        if (std::fabs(dx) > 256.0f || std::fabs(dy) > 256.0f || std::fabs(dz) > 256.0f) continue;
        mSelectScratch.emplace_back(dx * dx + dy * dy + dz * dz, s);
    }

    const uint32_t total = static_cast<uint32_t>(mSelectScratch.size());
    if (total == 0u) {
        return 0u;
    }
    const uint32_t take = std::min(total, maxOut);
    if (total > maxOut) {
        std::nth_element(
            mSelectScratch.begin(),
            mSelectScratch.begin() + static_cast<ptrdiff_t>(maxOut),
            mSelectScratch.end(),
            [](const std::pair<float, uint32_t>& a, const std::pair<float, uint32_t>& b) noexcept {
                return (a.first < b.first) || (a.first == b.first && a.second < b.second);
            }
        );
    }
    for (uint32_t i = 0u; i < take; ++i) {
        outSlots[i] = mSelectScratch[i].second;
    }
    return take;
}
} // namespace vibrantpt::dxr
