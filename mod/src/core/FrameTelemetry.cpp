#include "core/FrameTelemetry.h"
#include "core/AsyncLogger.h"
#include "core/LogDir.h"
#include "overlay/ImGuiOverlay.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace vibrantpt::core {

namespace {

std::mutex                              g_VramAdapterMutex;
Microsoft::WRL::ComPtr<IDXGIAdapter3>   g_CachedVramAdapter;
LUID                                    g_CachedVramLuid{};

double DeltaMs(UINT64 tStart, UINT64 tEnd, double invFreqMs) noexcept {
    if (tStart == 0ull || tEnd == 0ull || tEnd <= tStart) return 0.0;
    const double ms = static_cast<double>(tEnd - tStart) * invFreqMs;
    return (ms >= 0.0 && ms < 1000.0) ? ms : 0.0;
}

} // namespace

FrameTelemetry& FrameTelemetry::Instance() noexcept {
    static FrameTelemetry* sInstance = new FrameTelemetry();
    return *sInstance;
}

void FrameTelemetry::ReleaseCachedVramAdapter() noexcept {
    std::lock_guard<std::mutex> lock(g_VramAdapterMutex);
    g_CachedVramAdapter.Reset();
    g_CachedVramLuid = {};
}

void FrameTelemetry::QueryLocalVramMb(ID3D12Device* dev, uint32_t& outUsedMb, uint32_t& outBudgetMb) noexcept {
    outUsedMb = 0u;
    outBudgetMb = 0u;
    if (dev == nullptr) return;
    std::lock_guard<std::mutex> lock(g_VramAdapterMutex);
    const LUID luid = dev->GetAdapterLuid();
    if (!g_CachedVramAdapter ||
        g_CachedVramLuid.LowPart != luid.LowPart ||
        g_CachedVramLuid.HighPart != luid.HighPart) {
        g_CachedVramAdapter.Reset();
        Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter1;
            if (SUCCEEDED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter1)))) {
                adapter1.As(&g_CachedVramAdapter);
                g_CachedVramLuid = luid;
            }
        }
    }
    if (g_CachedVramAdapter) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (SUCCEEDED(g_CachedVramAdapter->QueryVideoMemoryInfo(0u, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
            outUsedMb = static_cast<uint32_t>(info.CurrentUsage / (1024ull * 1024ull));
            outBudgetMb = static_cast<uint32_t>(info.Budget / (1024ull * 1024ull));
        }
    }
}

bool FrameTelemetry::EnsureResources(ID3D12Device* device, ID3D12CommandQueue* queue) noexcept {
    if (mTimestampHeap && mTimestampReadback && mGpuTimestampFreq > 0ull) return true;
    if (device == nullptr || queue == nullptr) return false;

    if (mQpcFreq.QuadPart == 0) {
        ::QueryPerformanceFrequency(&mQpcFreq);
    }

    if (FAILED(queue->GetTimestampFrequency(&mGpuTimestampFreq)) || mGpuTimestampFreq == 0ull) {
        return false;
    }

    D3D12_QUERY_HEAP_DESC qh{};
    qh.Type  = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qh.Count = kTotalQueries;
    if (FAILED(device->CreateQueryHeap(&qh, IID_PPV_ARGS(&mTimestampHeap)))) {
        return false;
    }

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width            = static_cast<UINT64>(kTotalQueries) * sizeof(UINT64);
    rd.Height           = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels        = 1u;
    rd.SampleDesc.Count = 1u;
    rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
            IID_PPV_ARGS(&mTimestampReadback)))) {
        mTimestampHeap.Reset();
        return false;
    }

    std::memset(mSlotExecuted, 0, sizeof(mSlotExecuted));
    std::memset(mSlotHasFwdSplice, 0, sizeof(mSlotHasFwdSplice));
    std::memset(mSlotFrameIdx, 0, sizeof(mSlotFrameIdx));
    return true;
}

void FrameTelemetry::ReleaseResources() noexcept {
    mTimestampReadback.Reset();
    mTimestampHeap.Reset();
    mGpuTimestampFreq = 0ull;
    std::memset(mSlotExecuted, 0, sizeof(mSlotExecuted));
    std::memset(mSlotHasFwdSplice, 0, sizeof(mSlotHasFwdSplice));
    std::memset(mSlotFrameIdx, 0, sizeof(mSlotFrameIdx));
    ReleaseCachedVramAdapter();
}

uint32_t FrameTelemetry::BeginSpliceSlot(uint32_t frameIdx, bool hasForwardSplice) noexcept {
    const uint32_t slot = mWriteCursor % kTimestampRingSlots;
    mWriteCursor = (mWriteCursor + 1u) % kTimestampRingSlots;
    mSlotExecuted[slot] = true;
    mSlotHasFwdSplice[slot] = hasForwardSplice;
    mSlotFrameIdx[slot] = frameIdx;
    return slot;
}

void FrameTelemetry::WriteTimestamp(ID3D12GraphicsCommandList* cmdList, uint32_t slot, uint32_t queryIdx) noexcept {
    if (!mTimestampHeap || cmdList == nullptr || slot >= kTimestampRingSlots || queryIdx >= kQueriesPerSlot) return;
    cmdList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * kQueriesPerSlot + queryIdx);
}

void FrameTelemetry::ResolveSlice(ID3D12GraphicsCommandList* cmdList, uint32_t slot, uint32_t startQuery, uint32_t count) noexcept {
    if (!mTimestampHeap || !mTimestampReadback || cmdList == nullptr) return;
    if (slot >= kTimestampRingSlots || startQuery + count > kQueriesPerSlot) return;
    const uint32_t baseIdx = slot * kQueriesPerSlot + startQuery;
    cmdList->ResolveQueryData(
        mTimestampHeap.Get(),
        D3D12_QUERY_TYPE_TIMESTAMP,
        baseIdx,
        count,
        mTimestampReadback.Get(),
        static_cast<UINT64>(baseIdx) * sizeof(UINT64)
    );
}

void FrameTelemetry::RecordCpuTimings(double preDxrMs, double dxrMs, double presentMs) noexcept {
    mLastCpuPreDxrMs  = preDxrMs;
    mLastCpuDxrMs     = dxrMs;
    mLastCpuPresentMs = presentMs;
}

void FrameTelemetry::RecordStreamerMs(double ms) noexcept {
    mLastStreamerMs.store(ms, std::memory_order_relaxed);
}

void FrameTelemetry::RecordSceneCounts(uint32_t tlasInst, uint32_t emitters, uint32_t actorDraws, uint32_t actorTris) noexcept {
    mTlasInstances.store(tlasInst, std::memory_order_relaxed);
    mActiveEmitters.store(emitters, std::memory_order_relaxed);
    if (actorDraws != 0xFFFFFFFFu) {
        mActorDraws.store(actorDraws, std::memory_order_relaxed);
    }
    if (actorTris != 0xFFFFFFFFu) {
        mActorTris.store(actorTris, std::memory_order_relaxed);
    }
}

void FrameTelemetry::StartBenchmark(uint32_t targetFrames, const std::string& csvPath) noexcept {
    StartBenchCaptureDelayed(targetFrames, 0.0f, csvPath);
}

void FrameTelemetry::StartBenchCaptureDelayed(uint32_t frameCount, float delaySec, const std::string& csvPath) noexcept {
    if (mQpcFreq.QuadPart == 0) {
        ::QueryPerformanceFrequency(&mQpcFreq);
    }
    mBenchTargetFrames = (frameCount > 0u) ? frameCount : 600u;
    if (!csvPath.empty()) {
        mBenchCsvPath = csvPath;
    } else {
        char logDir[MAX_PATH]{};
        DWORD n = GetLogDirA(MAX_PATH, logDir);
        mBenchCsvPath = (n > 0u) ? (std::string(logDir, n) + "vibrantpt_bench.csv") : "vibrantpt_bench.csv";
    }
    mBenchRows.clear();
    mBenchRows.reserve(mBenchTargetFrames);
    mBenchDelaySec = (delaySec > 0.0f) ? static_cast<double>(delaySec) : 0.0;
    ::QueryPerformanceCounter(&mBenchDelayStartQpc);
    mBenchDelayRemainingSec.store(static_cast<float>(mBenchDelaySec), std::memory_order_relaxed);
    mBenchCapturedCount.store(0u, std::memory_order_relaxed);
    mBenchTargetAtomic.store(mBenchTargetFrames, std::memory_order_relaxed);
    mBenchCapturingAtomic.store(mBenchDelaySec <= 0.0, std::memory_order_relaxed);
    mBenchCompletedAtomic.store(false, std::memory_order_relaxed);
    mBenchActive = true;
}

void FrameTelemetry::FlushBenchmarkCsv() noexcept {
    if (mBenchRows.empty() || mBenchCsvPath.empty()) return;
    std::string csv;
    csv.reserve(mBenchRows.size() * 220u + 512u);
    csv += "frame,present_ms,total_vpt_gpu_ms,unpack_ms,actor_skin_ms,tlas_ms,trans_unpack_ms,"
           "b0_ms,b1_b3_ms,b4v_ms,b4a_ms,b4b_ms,rayquery_ms,dlss_rr_ms,c2_trans_ms,"
           "hdr_blit_ms,glass_ms,post_ms,prehud_ms,mojang_pre_ms,mojang_mid_ms,mojang_fwd_ms,mojang_post_ms,present_wait_ms,"
           "cpu_predxr_ms,cpu_dxr_ms,cpu_present_ms,cpu_streamer_ms,cpu_reflex_ms,cpu_hooks_ms,cpu_gamelogic_ms,"
           "tlas_instances,active_emitters,actor_draws,actor_tris,"
           "vram_used_mb,vram_budget_mb,render_w,render_h,out_w,out_h,render_type\n";
    char line[512]{};
    for (const auto& r : mBenchRows) {
        const int len = std::snprintf(
            line, sizeof(line),
            "%u,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,"
            "%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,"
            "%.3f,%.3f,%.3f,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d\n",
            r.frame, r.presentMs, r.totalVptGpuMs, r.unpackMs, r.actorSkinMs, r.tlasMs, r.transUnpackMs,
            r.b0Ms, r.b1B3Ms, r.b4vMs, r.b4aMs, r.b4bMs, r.rayqueryMs, r.dlssRrMs, r.c2TransMs,
            r.hdrBlitMs, r.glassMs, r.postMs, r.prehudMs, r.mojangPreMs, r.mojangMidMs, r.mojangFwdMs, r.mojangPostMs, r.presentWaitMs,
            r.cpuPreDxrMs, r.cpuDxrMs, r.cpuPresentMs, r.cpuStreamerMs, r.cpuReflexMs, r.cpuHooksMs, r.cpuGameLogicMs,
            r.tlasInstances, r.activeEmitters, r.actorDraws, r.actorTris,
            r.vramUsedMb, r.vramBudgetMb, r.renderW, r.renderH, r.outW, r.outH, r.renderType
        );
        if (len > 0) {
            csv.append(line, static_cast<size_t>(len));
        }
    }
    AsyncLogger::Instance().EnqueueOverwrite(mBenchCsvPath, std::move(csv));
    AsyncLogger::Instance().FlushNow();
    mBenchRows.clear();
    mBenchActive = false;
    mBenchDelaySec = 0.0;
    mBenchDelayRemainingSec.store(0.0f, std::memory_order_relaxed);
    mBenchCapturedCount.store(0u, std::memory_order_relaxed);
    mBenchCapturingAtomic.store(false, std::memory_order_relaxed);
    mBenchCompletedAtomic.store(true, std::memory_order_relaxed);
}

void FrameTelemetry::OnPresent(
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
) noexcept {
    if (mQpcFreq.QuadPart == 0) {
        ::QueryPerformanceFrequency(&mQpcFreq);
    }
    LARGE_INTEGER nowQpc{};
    ::QueryPerformanceCounter(&nowQpc);
    double presentMs = 0.0;
    if (mHasPrevQpc && mQpcFreq.QuadPart > 0) {
        presentMs = static_cast<double>(nowQpc.QuadPart - mPrevPresentQpc.QuadPart) * 1000.0 /
                    static_cast<double>(mQpcFreq.QuadPart);
    }
    mPrevPresentQpc = nowQpc;
    mHasPrevQpc = true;

    TelemetrySnapshot snap = SettingsStore::Instance().Telemetry();
    snap.presentMs     = presentMs;
    snap.fps           = (presentMs > 0.05) ? (1000.0 / presentMs) : 0.0;
    snap.cpuPreDxrMs    = mLastCpuPreDxrMs;
    snap.cpuDxrMs       = mLastCpuDxrMs;
    snap.cpuPresentMs   = mLastCpuPresentMs;
    snap.streamerMs     = mLastStreamerMs.load(std::memory_order_relaxed);
    snap.cpuReflexMs    = mLastCpuReflexMs;
    const int64_t hTicks = mCpuHookQpcTicks.exchange(0, std::memory_order_relaxed);
    snap.cpuHooksMs     = (mQpcFreq.QuadPart > 0 && hTicks > 0) ? (static_cast<double>(hTicks) * 1000.0 / static_cast<double>(mQpcFreq.QuadPart)) : 0.0;
    snap.cpuGameLogicMs = std::max(0.0, presentMs - snap.cpuPresentMs - snap.cpuReflexMs - snap.cpuPreDxrMs - snap.cpuDxrMs - snap.streamerMs - snap.cpuHooksMs);
    snap.activeTlas    = mTlasInstances.load(std::memory_order_relaxed);
    snap.activeEmit    = mActiveEmitters.load(std::memory_order_relaxed);
    snap.actorDraws    = mActorDraws.load(std::memory_order_relaxed);
    snap.actorTris     = mActorTris.load(std::memory_order_relaxed);
    snap.renderW       = renderW;
    snap.renderH       = renderH;
    snap.outputW       = outW;
    snap.outputH       = outH;
    snap.eyeMedium     = eyeMedium;
    snap.entityMvCount = entityMvCount;

    // Query VRAM every 30 frames to avoid DXGI overhead
    if ((frameIdx % 30u) == 0u || snap.vramBudgetMb == 0u) {
        uint32_t used = 0u, budget = 0u;
        QueryLocalVramMb(device, used, budget);
        snap.vramUsageMb  = used;
        snap.vramBudgetMb = budget;
    }

    // Readback oldest completed timestamp slot (mWriteCursor points to oldest slot)
    const uint32_t readSlot = mWriteCursor % kTimestampRingSlots;
    if (IsBypassToVibrantVisuals() && !mSlotExecuted[readSlot]) {
        snap.unpackMs = 0.0; snap.actorSkinMs = 0.0; snap.tlasMs = 0.0; snap.transUnpackMs = 0.0;
        snap.b0Ms = 0.0; snap.b1VisMs = 0.0; snap.b2TraceMs = 0.0; snap.b3ResMs = 0.0; snap.b1B3Ms = 0.0;
        snap.b4vMs = 0.0; snap.b4aMs = 0.0; snap.b4bMs = 0.0; snap.b4CompMs = 0.0; snap.rayqueryMs = 0.0;
        snap.dlssMs = 0.0; snap.c2TransMs = 0.0; snap.hdrBlitMs = 0.0; snap.glassMs = 0.0;
        snap.postMs = 0.0; snap.prehudMs = 0.0; snap.finalMs = 0.0; snap.mojangPreMs = 0.0;
        snap.mojangMidMs = 0.0; snap.mojangFwdMs = 0.0; snap.mojangPostMs = 0.0; snap.totalVptGpuMs = 0.0; snap.presentWaitMs = presentMs;
    }
    if (mTimestampReadback && mGpuTimestampFreq > 0ull && mSlotExecuted[readSlot]) {
        const double invFreqMs = 1000.0 / static_cast<double>(mGpuTimestampFreq);
        D3D12_RANGE readRange{
            static_cast<SIZE_T>(readSlot * kQueriesPerSlot) * sizeof(UINT64),
            static_cast<SIZE_T>((readSlot + 1u) * kQueriesPerSlot) * sizeof(UINT64)
        };
        void* mapped = nullptr;
        if (SUCCEEDED(mTimestampReadback->Map(0u, &readRange, &mapped)) && mapped != nullptr) {
            const auto* ts = reinterpret_cast<const UINT64*>(mapped) + (readSlot * kQueriesPerSlot);

            snap.unpackMs      = DeltaMs(ts[kQ_A1Start],       ts[kQ_A1End],         invFreqMs);
            snap.actorSkinMs   = DeltaMs(ts[kQ_A2Start],       ts[kQ_PostActorSkin], invFreqMs);
            snap.tlasMs        = DeltaMs(ts[kQ_PostActorSkin], ts[kQ_PostTlas],      invFreqMs);
            snap.transUnpackMs = DeltaMs(ts[kQ_PostTlas],      ts[kQ_PostTransUnp],  invFreqMs);
            snap.b0Ms          = DeltaMs(ts[kQ_PostTransUnp],  ts[kQ_PostB0],        invFreqMs);
            snap.b1VisMs       = DeltaMs(ts[kQ_PostB0],        ts[kQ_PostB1],        invFreqMs);
            snap.b2TraceMs     = DeltaMs(ts[kQ_PostB1],        ts[kQ_PostB2],        invFreqMs);
            snap.b3ResMs       = DeltaMs(ts[kQ_PostB2],        ts[kQ_PostB3],        invFreqMs);
            snap.b1B3Ms        = DeltaMs(ts[kQ_PostB0],        ts[kQ_PostB3],        invFreqMs);
            snap.b4vMs         = DeltaMs(ts[kQ_PostB3],        ts[kQ_PostB4v],       invFreqMs);
            snap.b4aMs         = DeltaMs(ts[kQ_PostB4v],       ts[kQ_PostB4a],       invFreqMs);
            snap.b4bMs         = DeltaMs(ts[kQ_PostB4a],       ts[kQ_PostB4b],       invFreqMs);
            snap.b4CompMs      = snap.b4vMs + snap.b4aMs + snap.b4bMs;
            snap.rayqueryMs    = snap.b0Ms + snap.b1B3Ms + snap.b4CompMs;
            snap.dlssMs        = DeltaMs(ts[kQ_PostB4b],       ts[kQ_PostDlss],      invFreqMs);
            snap.c2TransMs     = DeltaMs(ts[kQ_PostDlss],      ts[kQ_PostC2],        invFreqMs);
            snap.hdrBlitMs     = mSlotHasFwdSplice[readSlot] ? DeltaMs(ts[kQ_CPreStart], ts[kQ_CPreEnd], invFreqMs) : 0.0;
            snap.glassMs       = DeltaMs(ts[kQ_CStart],        ts[kQ_PostGlass],     invFreqMs);
            snap.postMs        = DeltaMs(ts[kQ_PostGlass],     ts[kQ_PostFinalPost], invFreqMs);
            snap.prehudMs      = DeltaMs(ts[kQ_BStart],        ts[kQ_BEnd],          invFreqMs);
            snap.finalMs       = snap.postMs;

            snap.mojangPreMs   = DeltaMs(ts[kQ_A1End], ts[kQ_A2Start], invFreqMs);
            snap.mojangMidMs   = mSlotHasFwdSplice[readSlot] ? DeltaMs(ts[kQ_PostC2], ts[kQ_CPreStart], invFreqMs) : 0.0;
            snap.mojangFwdMs   = mSlotHasFwdSplice[readSlot] ? DeltaMs(ts[kQ_CPreEnd], ts[kQ_CStart], invFreqMs) : DeltaMs(ts[kQ_PostC2], ts[kQ_CStart], invFreqMs);
            snap.mojangPostMs  = mSlotHasFwdSplice[readSlot] ? DeltaMs(ts[kQ_PostFinalPost], ts[kQ_BStart], invFreqMs) : DeltaMs(ts[kQ_PostC2], ts[kQ_BStart], invFreqMs);

            snap.totalVptGpuMs = snap.unpackMs + snap.actorSkinMs + snap.tlasMs + snap.transUnpackMs +
                                 snap.rayqueryMs + snap.dlssMs + snap.c2TransMs + snap.hdrBlitMs +
                                 snap.glassMs + snap.postMs + snap.prehudMs;
            snap.presentWaitMs = std::max(0.0, presentMs - (snap.totalVptGpuMs + snap.mojangPreMs + snap.mojangMidMs + snap.mojangFwdMs + snap.mojangPostMs));

            D3D12_RANGE emptyRange{ 0u, 0u };
            mTimestampReadback->Unmap(0u, &emptyRange);
        }
        mSlotExecuted[readSlot] = false;
    }

    // Update 240-frame rolling history & compute P50/P95/P99/1%-low FPS (copy out of mutex; skip sort when idle)
    const bool needPercentiles = mBenchActive || overlay::ImGuiOverlay::Instance().IsMenuOpen();
    std::array<float, kHistorySize> sorted{};
    uint32_t histCount = 0u;
    {
        std::lock_guard<std::mutex> lock(mHistoryMutex);
        const uint32_t idx = mHistory.offset;
        mHistory.presentMs[idx]     = static_cast<float>(snap.presentMs);
        mHistory.totalVptGpuMs[idx] = static_cast<float>(snap.totalVptGpuMs);
        mHistory.rayqueryMs[idx]    = static_cast<float>(snap.rayqueryMs);
        mHistory.dlssRrMs[idx]      = static_cast<float>(snap.dlssMs);
        mHistory.mojangFwdMs[idx]   = static_cast<float>(snap.mojangFwdMs);
        mHistory.cpuStreamerMs[idx] = static_cast<float>(snap.streamerMs);
        mHistory.offset = (idx + 1u) % kHistorySize;
        if (mHistory.count < kHistorySize) {
            ++mHistory.count;
        }
        if (needPercentiles && mHistory.count >= 4u) {
            histCount = mHistory.count;
            std::copy_n(mHistory.presentMs.begin(), histCount, sorted.begin());
        }
    }
    if (histCount >= 4u) {
        std::sort(sorted.begin(), sorted.begin() + histCount);
        snap.p50Ms = sorted[(histCount * 50u) / 100u];
        snap.p95Ms = sorted[std::min(histCount - 1u, (histCount * 95u) / 100u)];
        snap.p99Ms = sorted[std::min(histCount - 1u, (histCount * 99u) / 100u)];
        snap.onePctLowFps = (snap.p99Ms > 0.05) ? (1000.0 / snap.p99Ms) : 0.0;
    }

    SettingsStore::Instance().UpdateTelemetry(snap);

    // Log hitches (> 33.3 ms) asynchronously when in-world
    if (!isMenuOrPaused && presentMs > 33.3 && frameIdx > 30u) {
        char buf[384]{};
        std::snprintf(
            buf, sizeof(buf),
            "[Hitch] f=%u present=%.2fms vptGpu=%.2fms (unp=%.2f tlas=%.2f rq=%.2f dlss=%.2f c2=%.2f glass=%.2f post=%.2f) mojangPre=%.2f mojangFwd=%.2f wait=%.2f",
            frameIdx, snap.presentMs, snap.totalVptGpuMs, snap.unpackMs, snap.tlasMs,
            snap.rayqueryMs, snap.dlssMs, snap.c2TransMs, snap.glassMs, snap.postMs,
            snap.mojangPreMs, snap.mojangFwdMs, snap.presentWaitMs
        );
        AsyncLogger::Instance().LogHitch(buf);
    }

    // Tick benchmark delay countdown & record benchmark row if active
    if (mBenchActive && mBenchDelaySec > 0.0) {
        const double elapsedSec = (mQpcFreq.QuadPart > 0)
            ? (static_cast<double>(nowQpc.QuadPart - mBenchDelayStartQpc.QuadPart) / static_cast<double>(mQpcFreq.QuadPart))
            : mBenchDelaySec;
        if (elapsedSec < mBenchDelaySec) {
            mBenchDelayRemainingSec.store(static_cast<float>(mBenchDelaySec - elapsedSec), std::memory_order_relaxed);
        } else {
            mBenchDelaySec = 0.0;
            mBenchDelayRemainingSec.store(0.0f, std::memory_order_relaxed);
            mBenchCapturingAtomic.store(true, std::memory_order_relaxed);
        }
    }
    if (mBenchActive && mBenchDelaySec <= 0.0 && !isMenuOrPaused) {
        BenchRow row{};
        row.frame          = frameIdx;
        row.presentMs      = snap.presentMs;
        row.totalVptGpuMs  = snap.totalVptGpuMs;
        row.unpackMs       = snap.unpackMs;
        row.actorSkinMs    = snap.actorSkinMs;
        row.tlasMs         = snap.tlasMs;
        row.transUnpackMs  = snap.transUnpackMs;
        row.b0Ms           = snap.b0Ms;
        row.b1B3Ms         = snap.b1B3Ms;
        row.b4vMs          = snap.b4vMs;
        row.b4aMs          = snap.b4aMs;
        row.b4bMs          = snap.b4bMs;
        row.rayqueryMs     = snap.rayqueryMs;
        row.dlssRrMs       = snap.dlssMs;
        row.c2TransMs      = snap.c2TransMs;
        row.hdrBlitMs      = snap.hdrBlitMs;
        row.glassMs        = snap.glassMs;
        row.postMs         = snap.postMs;
        row.prehudMs       = snap.prehudMs;
        row.mojangPreMs    = snap.mojangPreMs;
        row.mojangMidMs    = snap.mojangMidMs;
        row.mojangFwdMs    = snap.mojangFwdMs;
        row.mojangPostMs   = snap.mojangPostMs;
        row.presentWaitMs  = snap.presentWaitMs;
        row.cpuPreDxrMs    = snap.cpuPreDxrMs;
        row.cpuDxrMs       = snap.cpuDxrMs;
        row.cpuPresentMs   = snap.cpuPresentMs;
        row.cpuStreamerMs  = snap.streamerMs;
        row.cpuReflexMs    = snap.cpuReflexMs;
        row.cpuHooksMs     = snap.cpuHooksMs;
        row.cpuGameLogicMs = snap.cpuGameLogicMs;
        row.tlasInstances  = snap.activeTlas;
        row.activeEmitters = snap.activeEmit;
        row.actorDraws     = snap.actorDraws;
        row.actorTris      = snap.actorTris;
        row.vramUsedMb     = snap.vramUsageMb;
        row.vramBudgetMb   = snap.vramBudgetMb;
        row.renderW        = snap.renderW;
        row.renderH        = snap.renderH;
        row.outW           = snap.outputW;
        row.outH           = snap.outputH;
        row.renderType     = renderType;
        mBenchRows.push_back(row);
        mBenchCapturedCount.store(static_cast<uint32_t>(mBenchRows.size()), std::memory_order_relaxed);
        if (mBenchRows.size() >= mBenchTargetFrames) {
            FlushBenchmarkCsv();
        }
    }
}

FrameTelemetry::HistorySnapshot FrameTelemetry::GetHistory() const noexcept {
    std::lock_guard<std::mutex> lock(mHistoryMutex);
    return mHistory;
}

} // namespace vibrantpt::core
