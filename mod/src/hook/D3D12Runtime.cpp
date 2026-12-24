#include "hook/D3D12Runtime.h"
#include "hook/D3D12Hook.h"
#include "hook/RenderDragonSplice.h"
#include "interop/InteropHost.h"
#include "core/AsyncLogger.h"
#include "core/BiomeAtmosphere.h"
#include "core/CloudShapeStore.h"
#include "core/FrameSnapshot.h"
#include "core/FrameTelemetry.h"
#include "core/LogDir.h"
#include "core/SettingsStore.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace vibrantpt::hook {

thread_local int g_InternalCallDepth = 0;

std::deque<PendingCameraFrame>  g_PendingCamQueue;
camera::CameraHistoryTracker    g_LatchedGbufferCamera{};
bool                            g_HasLatchedGbufferCamera = false;
int                             g_CamPopLogCount          = 0;
std::atomic<bool>               g_RdNeedsCamDrain{ true };
uint32_t                        g_RdLastSpliceFrame       = 0u;
dxr::FinalPostPass              g_FinalPostPass{};
dxr::GBufferDownsamplePass      g_DownsamplePass{};
dxr::RenderDragonUnpackPass     g_RdUnpackPass{};
std::vector<DeferredOpaqueDepth> g_DeferredOpaqueDepths;
uint32_t                        g_ReloadCooldownFrames      = 0u;
uint64_t                        g_LastHdrRgba16fBurstFrame = 0ull;
bool                            g_HasHdrRgba16fBurst       = false;

uint64_t        g_LastAppliedSettingsRev = 0ull;
static bool     g_PrevEnableDlssRr       = true;
uint32_t        g_LoggedRenderW          = 0u;
uint32_t        g_LoggedRenderH          = 0u;
sl::DLSSMode    g_LoggedDlssMode         = sl::DLSSMode::eOff;
LARGE_INTEGER   g_PostStartQpc{};

const char* DlssModeName(sl::DLSSMode mode) noexcept {
    switch (mode) {
    case sl::DLSSMode::eUltraPerformance: return "UltraPerf";
    case sl::DLSSMode::eMaxPerformance:   return "Perf";
    case sl::DLSSMode::eBalanced:         return "Balanced";
    case sl::DLSSMode::eMaxQuality:       return "Quality";
    case sl::DLSSMode::eDLAA:             return "DLAA";
    default:                              return "Off";
    }
}

void WriteCalibrationLine(const char* line) noexcept {
    if (line == nullptr) return;
    core::AsyncLogger::Instance().LogCalibration(line);
    if (std::strncmp(line, "[PRESENT_ERR]", 13) == 0 || std::strncmp(line, "[DRED_", 6) == 0) {
        core::AsyncLogger::Instance().FlushNow();
    }
}

void D3D12Runtime::ClearAllCmdListShards() noexcept {
    for (auto& shard : mCmdListShards) {
        std::lock_guard<std::mutex> slock(shard.mutex);
        shard.map.clear();
    }
}

void D3D12Runtime::PurgeTrackedResourceMapsLocked() noexcept {
    mTrackedResourceStates.clear();
    mRtvToResource.clear();
    mDsvToResource.clear();
    ClearAllCmdListShards();
}

bool IsProcessTerminating() noexcept {
    using RtlDllShutdownInProgressFn = BOOLEAN(NTAPI*)();
    static RtlDllShutdownInProgressFn sFn = []() noexcept -> RtlDllShutdownInProgressFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<RtlDllShutdownInProgressFn>(GetProcAddress(ntdll, "RtlDllShutdownInProgress")) : nullptr;
    }();
    return (sFn != nullptr) && (sFn() != 0);
}

void FlushCommandQueueIdle(ID3D12Device* device, ID3D12CommandQueue* queue) noexcept {
    if (device == nullptr || queue == nullptr || IsProcessTerminating()) {
        return;
    }
    if (FAILED(device->GetDeviceRemovedReason())) {
        return;
    }
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    if (FAILED(device->CreateFence(0ull, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
        return;
    }
    HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (evt == nullptr) {
        return;
    }
    if (SUCCEEDED(queue->Signal(fence.Get(), 1ull)) &&
        SUCCEEDED(fence->SetEventOnCompletion(1ull, evt))) {
        WaitForSingleObject(evt, 500u);
    }
    CloseHandle(evt);
}


const char* GetTempCaptureTriggerPath() noexcept {
    static const std::string p = [] {
        char tmp[MAX_PATH]{}; vibrantpt::core::GetLogDirA(MAX_PATH, tmp);
        return std::string(tmp) + "vibrantpt_trigger_capture.txt";
    }();
    return p.c_str();
}
const char* GetTempBenchTriggerPath() noexcept {
    static const std::string p = [] {
        char tmp[MAX_PATH]{}; vibrantpt::core::GetLogDirA(MAX_PATH, tmp);
        return std::string(tmp) + "vibrantpt_trigger_bench.txt";
    }();
    return p.c_str();
}

// Raw pointer (never a static ComPtr) so IDXGIAdapter3::Release() NEVER executes inside DLL_PROCESS_DETACH
// under the Windows Loader Lock during Alt-F4 exit. Released explicitly on live hot-unload in Uninstall().
std::mutex     g_VramAdapterMutex;

bool SyncSettingsStoreToStreamline(dlss::StreamlineManager* slMgr) noexcept {
    if (slMgr == nullptr) return false;
    auto& store = core::SettingsStore::Instance();
    const uint64_t rev = store.Revision();
    if (rev == g_LastAppliedSettingsRev) {
        return false;
    }
    g_LastAppliedSettingsRev = rev;

    const core::VibrantPtSettings s = store.Snapshot();
    sl::DLSSMode m = sl::DLSSMode::eDLAA;
    switch (s.dlssMode) {
        case 0: m = sl::DLSSMode::eUltraPerformance; break;
        case 1: m = sl::DLSSMode::eMaxPerformance;   break;
        case 2: m = sl::DLSSMode::eBalanced;         break;
        case 3: m = sl::DLSSMode::eMaxQuality;       break;
        default: m = sl::DLSSMode::eDLAA;            break;
    }
    const bool modeChanged     = (m != slMgr->QualityMode());
    const bool presetChanged   = (s.dlssRrPreset != slMgr->DlssRrPreset());
    const bool reflexChanged   = (s.reflexMode != slMgr->ReflexMode());
    static int  sPrevLightingPipeline = 0;
    static bool sPrevEnableRtDlssSr   = true;
    const bool rrToggleChanged  = (s.enableDlssRr != g_PrevEnableDlssRr);
    const bool pipeChanged      = (s.lightingPipeline != sPrevLightingPipeline);
    const bool rtSrChanged      = (s.enableRtDlssSr != sPrevEnableRtDlssSr);
    g_PrevEnableDlssRr          = s.enableDlssRr;
    sPrevLightingPipeline       = s.lightingPipeline;
    sPrevEnableRtDlssSr         = s.enableRtDlssSr;
    core::g_BypassToVibrantVisuals.store(s.bypassToVibrantVisuals, std::memory_order_relaxed);
    slMgr->SetUseSrMode(s.lightingPipeline == 1);
    if (modeChanged)   slMgr->SetQualityMode(m);
    if (presetChanged) slMgr->SetDlssRrPreset(s.dlssRrPreset);
    if (reflexChanged) slMgr->SetReflexMode(s.reflexMode);
    return modeChanged || presetChanged || rrToggleChanged || pipeChanged || rtSrChanged;
}

std::mutex                       g_EntityMotionMutex;
std::vector<abi::EntityMotionBox> g_EntityMotionBoxes;
std::atomic<uint64_t>            g_EntityMotionConsumedSeq{ 0ull };

uint64_t D3D12Runtime::GetEntityMotionConsumedSeq() noexcept {
    return g_EntityMotionConsumedSeq.load(std::memory_order_acquire);
}

void D3D12Runtime::NotifyEntityMotionConsumed() noexcept {
    g_EntityMotionConsumedSeq.fetch_add(1ull, std::memory_order_release);
}

void D3D12Runtime::SetEntityMotionBoxes(const abi::EntityMotionBox* boxes, uint32_t count) noexcept {
    std::lock_guard<std::mutex> lk(g_EntityMotionMutex);
    const uint32_t clamped = (boxes != nullptr) ? std::min(count, abi::kMaxEntityMotionBoxes) : 0u;
    g_EntityMotionBoxes.resize(clamped);
    if (clamped > 0u) {
        std::memcpy(g_EntityMotionBoxes.data(), boxes, static_cast<size_t>(clamped) * sizeof(abi::EntityMotionBox));
    }
}

std::atomic<double> g_LastCpuStreamerMs{ 0.0 };

std::mutex g_BiomeAtmosMutex;
float      g_BiomeAtmos[28] = {
    1.0f, 1.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 1.0f, 0.0f,
    0.42f, 6.0f, 192.0f, 0.25f,
    1.0f, 1.0f, 1.0f, 0.0f,
    1.0f, 1.0f, 1.0f, 1.0f,
    1.0f, 1.0f, 1.0f, 1.0f,
    1.0f, 12.0f, 0.0f, 1.0f
};

std::atomic<float> g_CloudScaleXZ{ 1.0f };
std::atomic<float> g_CloudWispyMix{ 0.0f };
std::mutex         g_CloudShapeMutex;
float              g_CloudShape[16] = {
    0.78f, 0.22f, 0.14f, 0.00f,
    0.18f, 0.55f, 0.95f, 1.00f,
    48.0f, 8.0f,  0.65f, 0.72f,
    0.0f,  0.18f, 1.00f, 0.00f
};

void D3D12Runtime::SetBiomeAtmosphere(const float params28[28]) noexcept {
    if (params28 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_BiomeAtmosMutex);
    std::memcpy(g_BiomeAtmos, params28, sizeof(g_BiomeAtmos));
}

void D3D12Runtime::GetLiveBiomeAtmosphere(float out28[28]) noexcept {
    if (out28 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_BiomeAtmosMutex);
    std::memcpy(out28, g_BiomeAtmos, sizeof(g_BiomeAtmos));
}

void D3D12Runtime::SetLiveCloudNoiseParams(float scaleXZ, float wispyMix) noexcept {
    g_CloudScaleXZ.store(scaleXZ, std::memory_order_relaxed);
    g_CloudWispyMix.store(wispyMix, std::memory_order_relaxed);
}

void D3D12Runtime::GetLiveCloudNoiseParams(float& outScaleXZ, float& outWispyMix) noexcept {
    outScaleXZ  = g_CloudScaleXZ.load(std::memory_order_relaxed);
    outWispyMix = g_CloudWispyMix.load(std::memory_order_relaxed);
}

void D3D12Runtime::SetLiveCloudShape(const float shape16[16]) noexcept {
    if (shape16 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_CloudShapeMutex);
    std::memcpy(g_CloudShape, shape16, sizeof(g_CloudShape));
}

void D3D12Runtime::GetLiveCloudShape(float out16[16]) noexcept {
    if (out16 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_CloudShapeMutex);
    std::memcpy(out16, g_CloudShape, sizeof(g_CloudShape));
}

std::mutex         g_VvEnvMutex;
float              g_VvEnv[12] = {
    0.0f, 1.0f, 0.0f, 0.0f,
    0.92f, 0.72f, 1.40f, 0.0f,
    1.00f, 1.00f, 1.00f, 1.00f
};

void D3D12Runtime::SetLiveVibrantVisualsEnv(const float env12[12]) noexcept {
    if (env12 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_VvEnvMutex);
    std::memcpy(g_VvEnv, env12, sizeof(g_VvEnv));
}

void D3D12Runtime::GetLiveVibrantVisualsEnv(float out12[12]) noexcept {
    if (out12 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_VvEnvMutex);
    std::memcpy(out12, g_VvEnv, sizeof(g_VvEnv));
}

std::atomic<float> g_MoonPhaseNorm{ 0.0f };

void D3D12Runtime::SetLiveMoonPhaseNorm(float moonPhaseNorm) noexcept {
    g_MoonPhaseNorm.store(moonPhaseNorm, std::memory_order_relaxed);
}

float D3D12Runtime::GetLiveMoonPhaseNorm() noexcept {
    return g_MoonPhaseNorm.load(std::memory_order_relaxed);
}

void D3D12Runtime::RecordStreamerMs(double ms) noexcept {
    core::FrameTelemetry::Instance().RecordStreamerMs(ms);
}

D3D12Runtime::LiveTuning D3D12Runtime::GetLiveTuning() noexcept {
    const core::VibrantPtSettings s = core::SettingsStore::Instance().Snapshot();
    LiveTuning out{};
    out.enableDlssRr        = s.enableDlssRr;
    out.lightingPipeline    = s.lightingPipeline;
    out.worldTexelRes       = s.worldTexelRes;
    out.enableRtDlssSr      = s.enableRtDlssSr;
    out.worldTexelSmooth    = s.worldTexelSmooth;
    out.bayerCrush          = s.bayerCrush;
    out.preDlssShadowSnap   = s.preDlssShadowSnap && s.debugView != 2;
    out.debugView           = s.debugView;
    out.tintedShadows       = s.tintedShadows;
    out.distanceFog         = s.distanceFog;
    out.groundFog           = s.groundFog;
    out.entityMotionVectors = s.entityMotionVectors;
    out.halfRateGi          = s.halfRateGi;
    out.directLightSamples  = s.directLightSamples;
    out.volumetricQuality   = s.volumetricQuality;
    out.reflectionQuality   = s.reflectionQuality;
    out.sharcUpdateRate     = s.sharcUpdateRate;
    out.dlssRrPreset        = s.dlssRrPreset;
    out.bayerLevels         = s.bayerLevels;
    out.shadowSoftness      = s.shadowSoftness;
    out.sunBrightness       = s.sunBrightness;
    out.moonBrightness      = s.moonBrightness;
    out.giBounceStrength    = s.giBounceStrength;
    out.blocklightBrightness= s.blocklightBrightness;
    out.blocklightR         = s.blocklightR;
    out.blocklightG         = s.blocklightG;
    out.blocklightB         = s.blocklightB;
    for (int i = 0; i < 6; ++i) out.groupScale[i] = s.groupScale[i];
    out.skySteps            = s.skySteps;
    out.skyDitherSize       = s.skyDitherSize;
    out.sunsetWarmth        = s.sunsetWarmth;
    out.cloudSss            = s.cloudSss;
    out.distFogStart        = s.distFogStart;
    out.distFogDensity      = s.distFogDensity;
    out.groundFogStart      = s.groundFogStart;
    out.groundFogDensity    = s.groundFogDensity;
    out.waterClarity        = s.waterClarity;
    out.waterReflectivity   = s.waterReflectivity;
    out.glassOpacity        = s.glassOpacity;
    return out;
}

D3D12Runtime& D3D12Runtime::Instance() noexcept {
    // Intentionally immortal singleton so member D3D12 ComPtrs never destruct under Windows Loader Lock on Alt-F4;
    // live mod hot-unload cleans up explicitly via Uninstall().
    static D3D12Runtime* instance = new D3D12Runtime();
    return *instance;
}


void D3D12Runtime::LogCalibrationLine(const char* line) noexcept {
    WriteCalibrationLine(line);
}

void D3D12Runtime::LogInfoLine(const char* line) noexcept {
    if (line == nullptr) return;
    if (auto logFn = Instance().mServices.logInfo; logFn != nullptr) {
        logFn(line);
    }
}

void D3D12Runtime::UpdateCamera(
    const float rowMajorView[16],
    const float rowMajorProjUnjittered[16],
    const float cameraPosWorld[3],
    float       nearPlane,
    float       farPlane,
    float       fovRadians,
    float       aspectRatio,
    bool        depthInverted
) noexcept {
    bool shouldLogCam = false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        PendingCameraFrame pending{};
        std::memcpy(pending.view, rowMajorView, sizeof(pending.view));
        std::memcpy(pending.proj, rowMajorProjUnjittered, sizeof(pending.proj));
        std::memcpy(pending.pos, cameraPosWorld, sizeof(pending.pos));
        pending.nearP         = nearPlane;
        pending.farP          = farPlane;
        pending.fov           = fovRadians;
        pending.aspect        = aspectRatio;
        pending.depthInverted = depthInverted;

        g_PendingCamQueue.push_back(pending);
        while (g_PendingCamQueue.size() > 3u) {
            g_PendingCamQueue.pop_front();
        }

        mFramesSinceCamPush = 0u;
        if (!mCameraUpdated) {
            mCamera.SetCurrentCamera(
                rowMajorView, rowMajorProjUnjittered, cameraPosWorld,
                nearPlane, farPlane, fovRadians, aspectRatio, depthInverted
            );
            mCameraUpdated = true;
            mResetDlssHistory = true;
        }
        if (!mCalibCameraLogged) {
            mCalibCameraLogged = true;
            shouldLogCam       = true;
        }
    }

    // Publish immutable cross-thread FrameSnapshot for the 5-point splice
    {
        core::FrameSnapshot snap{};
        std::memcpy(snap.view, rowMajorView, sizeof(snap.view));
        std::memcpy(snap.proj, rowMajorProjUnjittered, sizeof(snap.proj));
        std::memcpy(snap.cameraPos, cameraPosWorld, sizeof(snap.cameraPos));
        snap.nearPlane     = nearPlane;
        snap.farPlane      = farPlane;
        snap.fovRadians    = fovRadians;
        snap.aspectRatio   = aspectRatio;
        snap.depthInverted = depthInverted;
        snap.hasCamera     = true;
        snap.eyeMedium     = core::SettingsStore::Instance().EyeMedium();
        snap.moonPhaseNorm = GetLiveMoonPhaseNorm();
        snap.settings      = core::SettingsStore::Instance().Snapshot();
        GetLiveBiomeAtmosphere(snap.biomeAtmos);
        GetLiveCloudShape(snap.cloudShape);
        GetLiveVibrantVisualsEnv(snap.vvEnv);
        GetLiveCloudNoiseParams(snap.cloudNoiseScaleXZ, snap.cloudNoiseWispyMix);
        core::FrameSnapshotBus::Instance().Publish(snap);

        // Forward live unjittered camera & environment snapshot to BedrockLOD interop provider
        if (interop::InteropHost::Instance().HasProvider()) {
            abi::FrameConstants fc{};
            {
                std::lock_guard<std::mutex> lock(mMutex);
                mCamera.FillFrameConstants(fc, camera::JitterSample{}, mFrameIndex,
                                           mFrameRes.outputWidth, mFrameRes.outputHeight,
                                           mFrameRes.outputWidth, mFrameRes.outputHeight, 0u);
            }
            BedrockLodFrameInputV1 lodIn{};
            lodIn.structSize = sizeof(BedrockLodFrameInputV1);
            lodIn.abiVersion = BEDROCK_MOD_INTEROP_ABI_V1;
            std::memcpy(lodIn.viewMatrix, rowMajorView, sizeof(lodIn.viewMatrix));
            std::memcpy(lodIn.projMatrixUnjittered, rowMajorProjUnjittered, sizeof(lodIn.projMatrixUnjittered));
            std::memcpy(lodIn.cameraPos, cameraPosWorld, sizeof(lodIn.cameraPos));
            lodIn.nearPlane       = nearPlane;
            lodIn.farPlane        = farPlane;
            lodIn.fovRadians      = fovRadians;
            lodIn.aspectRatio     = aspectRatio;
            lodIn.depthInverted   = depthInverted ? 1u : 0u;
            lodIn.dimensionId     = core::SettingsStore::Instance().Telemetry().activeDimensionId;
            lodIn.sunDir[0]       = fc.sunDir[0];
            lodIn.sunDir[1]       = fc.sunDir[1];
            lodIn.sunDir[2]       = fc.sunDir[2];
            lodIn.sunRadiance[0]  = fc.sunRadiance[0];
            lodIn.sunRadiance[1]  = fc.sunRadiance[1];
            lodIn.sunRadiance[2]  = fc.sunRadiance[2];
            lodIn.sunElevationSin = fc.sunRadiance[3];
            lodIn.skyZenith[0]    = fc.skyZenith[0];
            lodIn.skyZenith[1]    = fc.skyZenith[1];
            lodIn.skyZenith[2]    = fc.skyZenith[2];
            lodIn.rainLevel       = fc.skyZenith[3];
            lodIn.skyHorizon[0]   = fc.skyHorizon[0];
            lodIn.skyHorizon[1]   = fc.skyHorizon[1];
            lodIn.skyHorizon[2]   = fc.skyHorizon[2];
            lodIn.fogColor[0]     = fc.skyHorizon[0];
            lodIn.fogColor[1]     = fc.skyHorizon[1];
            lodIn.fogColor[2]     = fc.skyHorizon[2];
            lodIn.timeOfDayNorm   = fc.skyHorizon[3];
            lodIn.thunderLevel    = 0.0f;
            float detDist = interop::InteropHost::Instance().DetectedNativeDistBlocks();
            if (farPlane > 64.0f && farPlane < 1600.0f) {
                detDist = std::clamp(detDist, 96.0f, farPlane);
            }
            lodIn.detectedNativeRenderDistBlocks = detDist;
            lodIn.vramTier        = (snap.settings.simulate4GbVram || interop::InteropHost::Instance().VramTier() != 0u) ? 1u : 0u;
            lodIn.preExposure     = 0.20f;
            lodIn.frameIndex      = mFrameIndex;
            LARGE_INTEGER nowQpc{};
            QueryPerformanceCounter(&nowQpc);
            lodIn.frameTimeSec    = (mQpcFreq.QuadPart > 0)
                ? static_cast<float>(static_cast<double>(nowQpc.QuadPart - g_PostStartQpc.QuadPart) / static_cast<double>(mQpcFreq.QuadPart))
                : 0.0f;
            lodIn.bypassToNativeVv = core::IsBypassToVibrantVisuals() ? 1u : 0u;
            interop::InteropHost::Instance().NotifyCameraAndEnv(lodIn);
        }
    }

    if (shouldLogCam) {
        char buf[640]{};
        std::snprintf(
            buf, sizeof(buf),
            "[CAM] pos=(%.3f,%.3f,%.3f) near=%.4f far=%.2f fov=%.4f aspect=%.4f invZ=%d "
            "view=[%.3f,%.3f,%.3f,%.3f; %.3f,%.3f,%.3f,%.3f; %.3f,%.3f,%.3f,%.3f; %.3f,%.3f,%.3f,%.3f] "
            "proj=[%.3f,%.3f,%.3f,%.3f; %.3f,%.3f,%.3f,%.3f; %.3f,%.3f,%.3f,%.3f; %.3f,%.3f,%.3f,%.3f]",
            cameraPosWorld[0], cameraPosWorld[1], cameraPosWorld[2],
            nearPlane, farPlane, fovRadians, aspectRatio, depthInverted ? 1 : 0,
            rowMajorView[0], rowMajorView[1], rowMajorView[2], rowMajorView[3],
            rowMajorView[4], rowMajorView[5], rowMajorView[6], rowMajorView[7],
            rowMajorView[8], rowMajorView[9], rowMajorView[10], rowMajorView[11],
            rowMajorView[12], rowMajorView[13], rowMajorView[14], rowMajorView[15],
            rowMajorProjUnjittered[0], rowMajorProjUnjittered[1], rowMajorProjUnjittered[2], rowMajorProjUnjittered[3],
            rowMajorProjUnjittered[4], rowMajorProjUnjittered[5], rowMajorProjUnjittered[6], rowMajorProjUnjittered[7],
            rowMajorProjUnjittered[8], rowMajorProjUnjittered[9], rowMajorProjUnjittered[10], rowMajorProjUnjittered[11],
            rowMajorProjUnjittered[12], rowMajorProjUnjittered[13], rowMajorProjUnjittered[14], rowMajorProjUnjittered[15]
        );
        WriteCalibrationLine(buf);
    }
}

void D3D12Runtime::SetEnvironment(
    const float sunDir[3],
    float       sunAngularRadiusRad,
    const float sunRadiance[3],
    float       sunElevationSin,
    const float skyZenith[3],
    float       rainStrength,
    const float skyHorizon[3],
    float       timeOfDayNorm
) noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    mCamera.SetEnvironment(
        sunDir, sunAngularRadiusRad, sunRadiance, sunElevationSin,
        skyZenith, rainStrength, skyHorizon, timeOfDayNorm
    );
}


bool D3D12Runtime::EnsureOpaqueDepthCopy(ID3D12Resource* srcDepth) {
    if (mDevice == nullptr || srcDepth == nullptr) return false;
    const D3D12_RESOURCE_DESC sd = srcDepth->GetDesc();
    if (mOpaqueDepthTex && mOpaqueDepthW == static_cast<uint32_t>(sd.Width) && mOpaqueDepthH == sd.Height && mOpaqueDepthFmt == sd.Format) return true;
    if (mOpaqueDepthTex) {
        g_DeferredOpaqueDepths.push_back(DeferredOpaqueDepth{ std::move(mOpaqueDepthTex), 4u });
    }
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC dd = sd; dd.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(mDevice->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &dd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&mOpaqueDepthTex)))) {
        mOpaqueDepthTex.Reset(); return false;
    }
    mOpaqueDepthState = D3D12_RESOURCE_STATE_COPY_DEST;
    mOpaqueDepthW     = static_cast<uint32_t>(sd.Width);
    mOpaqueDepthH     = sd.Height;
    mOpaqueDepthFmt   = sd.Format;
    return true;
}

} // namespace vibrantpt::hook
