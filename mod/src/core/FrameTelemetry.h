#pragma once

#include "core/SettingsStore.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <mutex>
#include <string>
#include <vector>
#include <wrl/client.h>

namespace vanillart::core {

/// 24-query x 4-slot full-splice GPU timestamp ring, CPU QPC timers, DXGI VRAM
/// query, DXR scene counters, hitch detection, 600-frame CSV benchmark capture,
/// and 240-frame rolling history buffers for ImGui graphs.
class FrameTelemetry {
public:
    static constexpr uint32_t kTimestampRingSlots = 4u;
    static constexpr uint32_t kQueriesPerSlot     = 24u;
    static constexpr uint32_t kTotalQueries       = kTimestampRingSlots * kQueriesPerSlot; // 96 queries (768 B)
    static constexpr uint32_t kHistorySize        = 240u;

    // 24-query per-slot layout:
    // listA1 (0..1):   0=A1_Start, 1=A1_End -> unpack_ms
    // listA2 (2..15):  2=A2_Start, 3=PostActorSkin, 4=PostTLAS, 5=PostTransUnpack,
    //                  6=PostB0, 7=PostB1B3, 8=PostB4v, 9=PostB4a, 10=PostB4b,
    //                  11=PostDLSS, 12=PostC2
    // listCPre (16..17): 16=CPre_Start, 17=CPre_End -> hdr_blit_ms
    // listC (18..20):  18=C_Start, 19=PostGlass, 20=PostFinalPost -> glass_ms, post_ms
    // listB (21..22):  21=B_Start, 22=B_End -> prehud_ms
    enum QueryIdx : uint32_t {
        kQ_A1Start       = 0u,
        kQ_A1End         = 1u,
        kQ_A2Start       = 2u,
        kQ_PostActorSkin = 3u,
        kQ_PostTlas      = 4u,
        kQ_PostTransUnp  = 5u,
        kQ_PostB0        = 6u,
        kQ_PostB1        = 7u,
        kQ_PostB2        = 8u,
        kQ_PostB3        = 9u,
        kQ_PostB4v       = 10u,
        kQ_PostB4a       = 11u,
        kQ_PostB4b       = 12u,
        kQ_PostDlss      = 13u,
        kQ_PostC2        = 14u,
        kQ_CPreStart     = 16u,
        kQ_CPreEnd       = 17u,
        kQ_CStart        = 18u,
        kQ_PostGlass     = 19u,
        kQ_PostFinalPost = 20u,
        kQ_BStart        = 21u,
        kQ_BEnd          = 22u,
    };

    struct HistorySnapshot {
        std::array<float, kHistorySize> presentMs{};
        std::array<float, kHistorySize> totalVptGpuMs{};
        std::array<float, kHistorySize> rayqueryMs{};
        std::array<float, kHistorySize> dlssRrMs{};
        std::array<float, kHistorySize> mojangFwdMs{};
        std::array<float, kHistorySize> cpuStreamerMs{};
        uint32_t count  = 0u;
        uint32_t offset = 0u;
    };

    static FrameTelemetry& Instance() noexcept;

    bool EnsureResources(ID3D12Device* device, ID3D12CommandQueue* queue) noexcept;
    void ReleaseResources() noexcept;

    /// Begins a new splice frame timestamp slot and returns its slot index (0..3).
    uint32_t BeginSpliceSlot(uint32_t frameIdx, bool hasForwardSplice) noexcept;

    void WriteTimestamp(ID3D12GraphicsCommandList* cmdList, uint32_t slot, uint32_t queryIdx) noexcept;
    void ResolveSlice(ID3D12GraphicsCommandList* cmdList, uint32_t slot, uint32_t startQuery, uint32_t count) noexcept;

    void RecordCpuTimings(double preDxrMs, double dxrMs, double presentMs) noexcept;
    void RecordCpuReflexMs(double ms) noexcept { mLastCpuReflexMs = ms; }
    void AddCpuHookQpcTicks(int64_t ticks) noexcept { mCpuHookQpcTicks.fetch_add(ticks, std::memory_order_relaxed); }
    void RecordStreamerMs(double ms) noexcept;
    void RecordSceneCounts(uint32_t tlasInst, uint32_t emitters, uint32_t actorDraws = 0xFFFFFFFFu, uint32_t actorTris = 0xFFFFFFFFu) noexcept;

    /// Consumes the oldest completed ring slot, updates rolling history, logs hitches,
    /// appends benchmark rows if active, and publishes TelemetrySnapshot to SettingsStore.
    void OnPresent(
        ID3D12Device* device,
        uint32_t      frameIdx,
        uint32_t      renderW,
        uint32_t      renderH,
        uint32_t      outW,
        uint32_t      outH,
        int           renderType,
        int           eyeMedium,
        uint32_t      entityMvCount,
        bool          isMenuOrPaused
    ) noexcept;

    void StartBenchmark(uint32_t targetFrames, const std::string& csvPath) noexcept;
    void StartBenchCaptureDelayed(uint32_t frameCount, float delaySec, const std::string& csvPath = {}) noexcept;
    [[nodiscard]] bool     IsBenchmarkActive() const noexcept { return mBenchActive; }
    [[nodiscard]] float    GetBenchDelayRemainingSec() const noexcept { return mBenchDelayRemainingSec.load(std::memory_order_relaxed); }
    [[nodiscard]] uint32_t GetBenchCapturedCount() const noexcept { return mBenchCapturedCount.load(std::memory_order_relaxed); }
    [[nodiscard]] uint32_t GetBenchTargetFrames() const noexcept { return mBenchTargetAtomic.load(std::memory_order_relaxed); }
    [[nodiscard]] bool     IsBenchCapturing() const noexcept { return mBenchCapturingAtomic.load(std::memory_order_relaxed); }
    [[nodiscard]] bool     HasBenchCompleted() const noexcept { return mBenchCompletedAtomic.load(std::memory_order_relaxed); }

    [[nodiscard]] HistorySnapshot GetHistory() const noexcept;
    [[nodiscard]] ID3D12QueryHeap* QueryHeap() const noexcept { return mTimestampHeap.Get(); }

    static void QueryLocalVramMb(ID3D12Device* dev, uint32_t& outUsedMb, uint32_t& outBudgetMb) noexcept;
    static void ReleaseCachedVramAdapter() noexcept;

private:
    FrameTelemetry() = default;

    struct BenchRow {
        uint32_t frame           = 0u;
        double   presentMs       = 0.0;
        double   totalVptGpuMs   = 0.0;
        double   unpackMs        = 0.0;
        double   actorSkinMs     = 0.0;
        double   tlasMs          = 0.0;
        double   transUnpackMs   = 0.0;
        double   b0Ms            = 0.0;
        double   b1B3Ms          = 0.0;
        double   b4vMs           = 0.0;
        double   b4aMs           = 0.0;
        double   b4bMs           = 0.0;
        double   rayqueryMs      = 0.0;
        double   dlssRrMs        = 0.0;
        double   c2TransMs       = 0.0;
        double   hdrBlitMs       = 0.0;
        double   glassMs         = 0.0;
        double   postMs          = 0.0;
        double   prehudMs        = 0.0;
        double   mojangPreMs     = 0.0;
        double   mojangMidMs     = 0.0;
        double   mojangFwdMs     = 0.0;
        double   mojangPostMs    = 0.0;
        double   presentWaitMs   = 0.0;
        double   cpuPreDxrMs     = 0.0;
        double   cpuDxrMs        = 0.0;
        double   cpuPresentMs    = 0.0;
        double   cpuStreamerMs   = 0.0;
        double   cpuReflexMs     = 0.0;
        double   cpuHooksMs      = 0.0;
        double   cpuGameLogicMs  = 0.0;
        uint32_t tlasInstances   = 0u;
        uint32_t activeEmitters  = 0u;
        uint32_t actorDraws      = 0u;
        uint32_t actorTris       = 0u;
        uint32_t vramUsedMb      = 0u;
        uint32_t vramBudgetMb    = 0u;
        uint32_t renderW         = 0u;
        uint32_t renderH         = 0u;
        uint32_t outW            = 0u;
        uint32_t outH            = 0u;
        int      renderType      = 0;
    };

    void FlushBenchmarkCsv() noexcept;

    Microsoft::WRL::ComPtr<ID3D12QueryHeap> mTimestampHeap;
    Microsoft::WRL::ComPtr<ID3D12Resource>  mTimestampReadback;
    UINT64                                  mGpuTimestampFreq = 0ull;
    uint32_t                                mWriteCursor      = 0u;
    bool                                    mSlotExecuted[kTimestampRingSlots]{};
    bool                                    mSlotHasFwdSplice[kTimestampRingSlots]{};
    uint32_t                                mSlotFrameIdx[kTimestampRingSlots]{};

    LARGE_INTEGER                           mQpcFreq{};
    LARGE_INTEGER                           mPrevPresentQpc{};
    bool                                    mHasPrevQpc = false;

    double                                  mLastCpuPreDxrMs  = 0.0;
    double                                  mLastCpuDxrMs     = 0.0;
    double                                  mLastCpuPresentMs = 0.0;
    double                                  mLastCpuReflexMs  = 0.0;
    std::atomic<int64_t>                    mCpuHookQpcTicks{ 0 };
    std::atomic<double>                     mLastStreamerMs{ 0.0 };
    std::atomic<uint32_t>                   mTlasInstances{ 0u };
    std::atomic<uint32_t>                   mActiveEmitters{ 0u };
    std::atomic<uint32_t>                   mActorDraws{ 0u };
    std::atomic<uint32_t>                   mActorTris{ 0u };

    mutable std::mutex                      mHistoryMutex;
    HistorySnapshot                         mHistory{};

    bool                                    mBenchActive       = false;
    uint32_t                                mBenchTargetFrames = 0u;
    double                                  mBenchDelaySec     = 0.0;
    LARGE_INTEGER                           mBenchDelayStartQpc{};
    std::atomic<float>                      mBenchDelayRemainingSec{ 0.0f };
    std::atomic<uint32_t>                   mBenchCapturedCount{ 0u };
    std::atomic<uint32_t>                   mBenchTargetAtomic{ 0u };
    std::atomic<bool>                       mBenchCapturingAtomic{ false };
    std::atomic<bool>                       mBenchCompletedAtomic{ false };
    std::string                             mBenchCsvPath;
    std::vector<BenchRow>                   mBenchRows;
};

} // namespace vanillart::core
