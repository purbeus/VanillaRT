#include "dxr/ChunkGeometryPool.h"

#include <algorithm>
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

    constexpr uint32_t kStagingBytes = 16u * 1024u * 1024u;
    const uint32_t     emissiveBytes = maxEmissiveLights * sizeof(abi::EmissiveLight);

    // Vertex/Index pools stay in COMMON so cross-queue async copy + direct RayQuery SRVs
    // rely on clean D3D12 buffer promotion/decay fenced by readyFenceValue.
    const bool ok =
        CreatePoolBuffer(device, vertexPoolBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, mVertexPool) &&
        CreatePoolBuffer(device, indexPoolBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, mIndexPool) &&
        CreatePoolBuffer(device, kStagingBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, mUploadStaging) &&
        CreatePoolBuffer(device, emissiveBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mEmissiveBuffer) &&
        CreatePoolBuffer(device, emissiveBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, mEmissiveUpload);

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

    mUploadCapacity      = kStagingBytes;
    mUploadCursor        = 0u;
    mUploadSlotLimit     = kStagingBytes;
    mMaxEmissiveLights   = maxEmissiveLights;
    mActiveEmissiveCount = 0u;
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
        mEmissivesDirty = false;
    }

    mUploadCapacity      = 0u;
    mUploadCursor        = 0u;
    mMaxEmissiveLights   = 0u;
    mActiveEmissiveCount = 0u;
}

void ChunkGeometryPool::BeginStagingSlot(uint32_t slotIndex, uint32_t numSlots) noexcept {
    if (numSlots == 0u || mUploadCapacity == 0u) {
        mUploadCursor    = 0u;
        mUploadSlotLimit = 0u;
        return;
    }
    const uint32_t sliceSize = AlignUp(mUploadCapacity / numSlots, 16u);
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

    if (cmdList == nullptr || mMappedStaging == nullptr ||
        vertData == nullptr || vertBytes == 0u || idxData == nullptr || idxBytes == 0u) {
        return false;
    }

    const uint32_t alignedVert = AlignUp(vertBytes, 16u);
    const uint32_t alignedIdx  = AlignUp(idxBytes, 16u);
    const uint32_t stagingNeed = alignedVert + alignedIdx;

    const uint32_t stagingCursor = AlignUp(mUploadCursor, 16u);
    if (stagingCursor + stagingNeed > mUploadSlotLimit) {
        return false;
    }

    outVertAlloc = mVertexAllocator.Allocate(vertBytes, 16u);
    if (!outVertAlloc.Valid()) {
        return false;
    }

    outIdxAlloc = mIndexAllocator.Allocate(idxBytes, 16u);
    if (!outIdxAlloc.Valid()) {
        mVertexAllocator.Free(outVertAlloc);
        outVertAlloc = {};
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

void ChunkGeometryPool::SetSubchunkEmissiveLights(const SubchunkKey& key, std::vector<abi::EmissiveLight> lights) {
    std::lock_guard<std::mutex> lock(mEmissiveMutex);
    if (lights.empty()) {
        mSubchunkEmissives.erase(key);
    } else {
        mSubchunkEmissives[key] = std::move(lights);
    }
    mEmissivesDirty = true;
}

void ChunkGeometryPool::RemoveSubchunkEmissiveLights(const SubchunkKey& key) {
    std::lock_guard<std::mutex> lock(mEmissiveMutex);
    if (mSubchunkEmissives.erase(key) > 0u) {
        mEmissivesDirty = true;
    }
}

void ChunkGeometryPool::FlushEmissiveLights(ID3D12GraphicsCommandList* cmdList) {
    if (cmdList == nullptr || mMappedEmissive == nullptr || !mEmissiveBuffer || !mEmissiveUpload) {
        return;
    }

    uint32_t count = 0u;
    {
        std::lock_guard<std::mutex> lock(mEmissiveMutex);
        if (!mEmissivesDirty) {
            return;
        }

        auto* dst = reinterpret_cast<abi::EmissiveLight*>(mMappedEmissive);
        for (const auto& [key, list] : mSubchunkEmissives) {
            (void)key;
            for (const auto& light : list) {
                if (count >= mMaxEmissiveLights) {
                    break;
                }
                dst[count++] = light;
            }
            if (count >= mMaxEmissiveLights) {
                break;
            }
        }
        mActiveEmissiveCount = count;
        mEmissivesDirty      = false;
    }

    if (count == 0u) {
        return;
    }

    D3D12_RESOURCE_BARRIER toCopy{};
    toCopy.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    toCopy.Transition.pResource   = mEmissiveBuffer.Get();
    toCopy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    toCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    toCopy.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
    cmdList->ResourceBarrier(1, &toCopy);

    cmdList->CopyBufferRegion(
        mEmissiveBuffer.Get(), 0,
        mEmissiveUpload.Get(), 0,
        static_cast<uint64_t>(count) * sizeof(abi::EmissiveLight)
    );

    D3D12_RESOURCE_BARRIER toSrv = toCopy;
    toSrv.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    toSrv.Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmdList->ResourceBarrier(1, &toSrv);
}

} // namespace vanillart::dxr
