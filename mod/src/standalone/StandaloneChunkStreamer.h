#pragma once

#include "RuntimeBridge.h"
#include "standalone/BedrockOffsets.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace vibrantpt::standalone {

/// Phase 2 Stage 2 Standalone Chunk Streamer (w30):
/// Hooks RenderChunkBuilder::build via MinHook and walks verified 1.26.7003.0
/// LevelChunk::mSubChunks / SubChunkStorage::getElement / BlockComponentDirectData
/// under SEH to stream opaque/cutout/water voxel meshes + emissive blocklights
/// into RuntimeBridge with zero legacy-loader dependency.
class StandaloneChunkStreamer final {
public:
    static StandaloneChunkStreamer& Instance() noexcept;

    bool Install(
        RuntimeBridge*        bridge,
        const BedrockOffsets& offsets,
        void (*logFn)(const char*) = nullptr
    ) noexcept;
    void Uninstall() noexcept;

    /// Called once per frame from StandaloneWorldAdapter with live camera world pos.
    void Tick(const float camPos[3]) noexcept;
    void SetFallbackChunkSource(void* chunkSrc) noexcept;
    [[nodiscard]] int SampleEyeMedium(const float camPos[3]) noexcept;
    void NotifyBlockChanged(int32_t bx, int32_t by, int32_t bz) noexcept;
    std::string SampleBiomeName(const float camPos[3]) noexcept;

private:
    StandaloneChunkStreamer() = default;

    RuntimeBridge*       mBridge = nullptr;
    BedrockStructOffsets mStructs{};
    void (*mLogFn)(const char*) = nullptr;

    std::atomic<bool>    mInstalled{ false };
    std::atomic<bool>    mDisabledByEnv{ false };
    std::atomic<void*>   mChunkSource{ nullptr };
    std::atomic<uint32_t> mStreamedCount{ 0u };
    std::atomic<bool>    mLoggedFirstMesh{ false };
    uint32_t             mZeroTickCount = 0u;
    bool                 mLoggedDiag    = false;
    int32_t              mLastSeedCx             = 0x7FFFFFFF;
    int32_t              mLastSeedCz             = 0x7FFFFFFF;
    uint64_t             mLastWorldResetEpoch    = 0ull;
    uint64_t             mLastLivePackRecapEpoch = 0ull;
    double               mQpcToMs                = 0.0;
};

} // namespace vibrantpt::standalone
