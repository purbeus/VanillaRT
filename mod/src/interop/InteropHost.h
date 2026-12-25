#pragma once

#include "interop/BedrockModInteropV1.h"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace vibrantpt::interop {

class InteropHost {
public:
    static InteropHost& Instance() noexcept;

    void SetHostReady(bool ready) noexcept { mHostReady.store(ready, std::memory_order_release); }
    [[nodiscard]] bool IsHostReady() const noexcept { return mHostReady.load(std::memory_order_acquire); }

    void SetVramTier(uint32_t tier) noexcept { mVramTier.store(tier, std::memory_order_release); }
    [[nodiscard]] uint32_t VramTier() const noexcept { return mVramTier.load(std::memory_order_acquire); }

    void SetDetectedNativeDistBlocks(float blocks) noexcept { mDetectedNativeDistBlocks.store(blocks, std::memory_order_relaxed); }
    [[nodiscard]] float DetectedNativeDistBlocks() const noexcept { return mDetectedNativeDistBlocks.load(std::memory_order_relaxed); }

    bool RegisterProvider(const BedrockLodProviderV1* provider) noexcept;
    void UnregisterProvider(const BedrockLodProviderV1* provider) noexcept;
    [[nodiscard]] bool HasProvider() const noexcept { return mHasProvider.load(std::memory_order_acquire); }

    [[nodiscard]] bool  HasActiveLod() const noexcept { return mLodActive.load(std::memory_order_acquire); }
    [[nodiscard]] float ActiveLodMaxDistBlocks() const noexcept { return mLodMaxDistBlocks.load(std::memory_order_relaxed); }
    [[nodiscard]] float ActiveLodFogDensity() const noexcept { return mLodFogDensity.load(std::memory_order_relaxed); }
    [[nodiscard]] float ActiveLodFadeStartBlocks() const noexcept { return mLodFadeStartBlocks.load(std::memory_order_relaxed); }
    [[nodiscard]] bool  CopyLastLodOutputs(BedrockLodOutputsV1& out) const noexcept;

    void NotifyDeviceReady(ID3D12Device* device, ID3D12CommandQueue* queue) noexcept;
    void NotifyCameraAndEnv(const BedrockLodFrameInputV1& input) noexcept;
    void NotifyChunkBuilt(int32_t cx, int32_t cy, int32_t cz, void* chunkSource) noexcept;
    void NotifyBlockChanged(int32_t bx, int32_t by, int32_t bz, void* chunkSource) noexcept;
    void NotifyWorldReset(int32_t newDimensionId) noexcept;
    [[nodiscard]] bool WantsLiveChunkSnapshots() const noexcept { return mHasLiveChunkCb.load(std::memory_order_acquire); }
    void NotifyLiveChunkSnapshot(const BedrockLodLiveChunkV1& snapshot) noexcept;
    bool RecordLodPasses(
        ID3D12Device*                    device,
        ID3D12GraphicsCommandList*       cmdList,
        const BedrockLodRenderContextV1& ctx,
        BedrockLodOutputsV1&             out
    ) noexcept;
    void DrawLodImGuiSection(const BedrockLodUiApiV1* ui) noexcept;
    void NotifyBeforeResize() noexcept;
    void NotifyShutdown(bool processTerminating) noexcept;

    [[nodiscard]] ID3D12Device*       Device() const noexcept;
    [[nodiscard]] ID3D12CommandQueue* CommandQueue() const noexcept;

private:
    InteropHost() = default;

    mutable std::mutex    mMutex;
    BedrockLodProviderV1  mProvider{};
    BedrockLodOutputsV1   mLastLodOutputs{};
    bool                  mHasLastLodOutputs = false;
    ID3D12Device*         mDevice = nullptr;
    ID3D12CommandQueue*   mQueue  = nullptr;
    std::atomic<bool>     mHostReady{ false };
    std::atomic<bool>     mHasProvider{ false };
    std::atomic<bool>     mHasLiveChunkCb{ false };
    std::atomic<bool>     mLodActive{ false };
    std::atomic<uint32_t> mVramTier{ 0u };
    std::atomic<float>    mDetectedNativeDistBlocks{ 256.0f };
    std::atomic<float>    mLodMaxDistBlocks{ 0.0f };
    std::atomic<float>    mLodFogDensity{ 0.0f };
    std::atomic<float>    mLodFadeStartBlocks{ 0.0f };
};

} // namespace vibrantpt::interop
