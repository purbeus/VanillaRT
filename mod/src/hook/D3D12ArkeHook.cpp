#include "hook/D3D12ArkeHook.h"
#include "core/LogDir.h"
#include "hook/RenderDragonDumper.h"
#include "hook/RenderDragonFrontend.h"
#include "core/BiomeAtmosphere.h"
#include "core/CloudShapeStore.h"
#include "core/SettingsStore.h"
#include "dxr/FinalPostPass.h"
#include "dxr/GBufferDownsamplePass.h"
#include "dxr/RenderDragonUnpackPass.h"
#include "overlay/ImGuiOverlay.h"

#include <MinHook.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <wrl/client.h>

namespace vanillart::hook {

namespace {

constexpr size_t kIdxFactoryCreateSwapChain            = 10;
constexpr size_t kIdxFactoryCreateSwapChainForHwnd     = 15;
constexpr size_t kIdxFactoryCreateSwapChainForCoreWnd  = 16;

constexpr size_t kIdxDeviceCreateGraphicsPso           = 10;
constexpr size_t kIdxDeviceCreateComputePso            = 11;
constexpr size_t kIdxDevice2CreatePipelineState        = 47;
constexpr size_t kIdxDeviceCreateCommandList           = 12;
constexpr size_t kIdxDeviceCreateRTV                   = 20;
constexpr size_t kIdxDeviceCreateDSV                   = 21;
constexpr size_t kIdxDeviceCreateCommitted             = 27;

constexpr size_t kIdxCmdQueueExecuteCommandLists       = 10;

constexpr size_t kIdxCmdListReset                      = 10;
constexpr size_t kIdxCmdListDrawInstanced              = 12;
constexpr size_t kIdxCmdListDrawIndexedInstanced       = 13;
constexpr size_t kIdxCmdListDispatch                   = 14;
constexpr size_t kIdxCmdListSetPipelineState            = 25;
constexpr size_t kIdxCmdListResourceBarrier            = 26;
constexpr size_t kIdxCmdListSetDescriptorHeaps         = 28;
constexpr size_t kIdxCmdListSetGraphicsRootSig         = 30;
constexpr size_t kIdxCmdListSetGraphicsRootDescTable   = 32;
constexpr size_t kIdxCmdListSetGraphicsRootCbv         = 38;
constexpr size_t kIdxCmdListOMSetRenderTargets         = 46;

constexpr size_t kIdxSwapChainPresent                  = 8;
constexpr size_t kIdxSwapChainResizeBuffers            = 13;

std::atomic<bool> g_CalibLogInitialized{ false };

void WriteCalibrationLine(const char* line) noexcept {
    wchar_t tempDir[MAX_PATH]{};
    const DWORD len = vanillart::core::GetLogDirW(MAX_PATH, tempDir);
    if (len == 0u || len >= MAX_PATH - 40u) {
        return;
    }
    wchar_t logPath[MAX_PATH]{};
    wcsncpy_s(logPath, tempDir, _TRUNCATE);
    wcsncat_s(logPath, L"vanillart_calibration.log", _TRUNCATE);

    const bool truncate = !g_CalibLogInitialized.exchange(true);
    HANDLE hFile = CreateFileW(
        logPath,
        truncate ? GENERIC_WRITE : FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        truncate ? CREATE_ALWAYS : OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    if (line != nullptr) {
        WriteFile(hFile, line, static_cast<DWORD>(std::strlen(line)), &written, nullptr);
    }
    const char crlf[] = "\r\n";
    WriteFile(hFile, crlf, 2u, &written, nullptr);
    if (line != nullptr && (std::strncmp(line, "[PRESENT_ERR]", 13) == 0 || std::strncmp(line, "[DRED_", 6) == 0)) {
        FlushFileBuffers(hFile);
    }
    CloseHandle(hFile);
}

thread_local int g_InternalCallDepth = 0;

struct ScopedInternalGuard {
    ScopedInternalGuard() noexcept { ++g_InternalCallDepth; }
    ~ScopedInternalGuard() noexcept { --g_InternalCallDepth; }
};

bool IsSwapchainBuffer(const std::vector<ID3D12Resource*>& backbuffers, ID3D12Resource* res) noexcept {
    return res != nullptr &&
           std::find(backbuffers.begin(), backbuffers.end(), res) != backbuffers.end();
}

struct PendingCameraFrame {
    float view[16]{};
    float proj[16]{};
    float pos[3]{};
    float nearP         = 0.05f;
    float farP          = 512.0f;
    float fov           = 1.22173048f;
    float aspect        = 16.0f / 9.0f;
    bool  depthInverted = false;
};

std::deque<PendingCameraFrame> g_PendingCamQueue;
camera::CameraHistoryTracker   g_LatchedGbufferCamera{};
bool                           g_HasLatchedGbufferCamera = false;
int                            g_CamPopLogCount          = 0;
std::atomic<bool>              g_RdNeedsCamDrain{ true };
uint32_t                       g_RdLastSpliceFrame       = 0u;

// Heap-allocated so D3D12 COM destructors NEVER run inside DLL_PROCESS_DETACH under the Windows Loader Lock
// on Alt-F4; both are still explicitly freed in D3D12ArkeHook::Uninstall() during live mod unload.
dxr::GBufferDownsamplePass&    g_DownsamplePass          = *(new dxr::GBufferDownsamplePass());
dxr::RenderDragonUnpackPass&   g_RdUnpackPass            = *(new dxr::RenderDragonUnpackPass());
dxr::FinalPostPass&            g_FinalPostPass           = *(new dxr::FinalPostPass());
std::atomic<bool>              g_MinHookInitialized{ false };
uint64_t                       g_LastAppliedSettingsRev  = 0ull;
bool                           g_PrevEnableDlssRr        = true;
LARGE_INTEGER                  g_PostStartQpc{};
sl::DLSSMode                   g_LoggedDlssMode          = sl::DLSSMode::eCount;
uint32_t                       g_LoggedRenderW           = 0u;
uint32_t                       g_LoggedRenderH           = 0u;
uint32_t                       g_ReloadCooldownFrames      = 0u;
uint64_t                       g_LastArkeRgba16fBurstFrame = 0ull;
bool                           g_HasArkeRgba16fBurst       = false;
struct DeferredOpaqueDepth {
    Microsoft::WRL::ComPtr<ID3D12Resource> res;
    uint32_t                               framesLeft = 0u;
};
std::vector<DeferredOpaqueDepth>& g_DeferredOpaqueDepths = *(new std::vector<DeferredOpaqueDepth>());

const char* DlssModeName(sl::DLSSMode m) noexcept {
    switch (m) {
    case sl::DLSSMode::eUltraPerformance: return "UltraPerformance";
    case sl::DLSSMode::eMaxPerformance:   return "Performance";
    case sl::DLSSMode::eBalanced:         return "Balanced";
    case sl::DLSSMode::eMaxQuality:       return "Quality";
    case sl::DLSSMode::eDLAA:             return "DLAA";
    default:                              return "Off";
    }
}

// Detect Windows process teardown (Alt-F4 / ExitProcess -> DLL_PROCESS_DETACH under Loader Lock).
// During process termination, calling D3D12/DXGI Release() or removeHook thread-suspension under the
// Loader Lock stalls DWM/Windows for ~1-2s; letting the OS kernel reclaim handles exits in < 1ms.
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
        char tmp[MAX_PATH]{}; vanillart::core::GetLogDirA(MAX_PATH, tmp);
        return std::string(tmp) + "vanillart_trigger_capture.txt";
    }();
    return p.c_str();
}
const char* GetTempBenchTriggerPath() noexcept {
    static const std::string p = [] {
        char tmp[MAX_PATH]{}; vanillart::core::GetLogDirA(MAX_PATH, tmp);
        return std::string(tmp) + "vanillart_trigger_bench.txt";
    }();
    return p.c_str();
}

// Raw pointer (never a static ComPtr) so IDXGIAdapter3::Release() NEVER executes inside DLL_PROCESS_DETACH
// under the Windows Loader Lock during Alt-F4 exit. Released explicitly on live hot-unload in Uninstall().
std::mutex     g_VramAdapterMutex;
IDXGIAdapter3* g_CachedVramAdapter = nullptr;
LUID           g_CachedVramLuid{};

void ReleaseCachedVramAdapter() noexcept {
    if (IsProcessTerminating()) {
        return;
    }
    std::lock_guard<std::mutex> lk(g_VramAdapterMutex);
    if (g_CachedVramAdapter != nullptr) {
        g_CachedVramAdapter->Release();
        g_CachedVramAdapter = nullptr;
    }
    g_CachedVramLuid = {};
}

void QueryLocalVramMb(ID3D12Device* dev, uint32_t& outUsedMb, uint32_t& outBudgetMb) noexcept {
    outUsedMb   = 0u;
    outBudgetMb = 0u;
    if (dev == nullptr || IsProcessTerminating()) return;
    std::lock_guard<std::mutex> lk(g_VramAdapterMutex);
    const LUID luid = dev->GetAdapterLuid();
    if (g_CachedVramAdapter == nullptr || g_CachedVramLuid.LowPart != luid.LowPart || g_CachedVramLuid.HighPart != luid.HighPart) {
        if (g_CachedVramAdapter != nullptr) {
            g_CachedVramAdapter->Release();
            g_CachedVramAdapter = nullptr;
        }
        Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory) {
            factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&g_CachedVramAdapter));
        }
        g_CachedVramLuid = luid;
    }
    if (g_CachedVramAdapter == nullptr) return;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (SUCCEEDED(g_CachedVramAdapter->QueryVideoMemoryInfo(0u, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
        outUsedMb   = static_cast<uint32_t>(info.CurrentUsage / (1024ull * 1024ull));
        outBudgetMb = static_cast<uint32_t>(info.Budget / (1024ull * 1024ull));
    }
}

// Phase 1: Sync live settings from core::SettingsStore (vanillart_settings.json + F8 overlay)
// directly to StreamlineManager with zero per-frame file polling!
bool SyncSettingsStoreToStreamline(dlss::StreamlineManager* slMgr) noexcept {
    if (slMgr == nullptr) return false;
    auto& store = core::SettingsStore::Instance();
    const uint64_t rev = store.Revision();
    if (rev == g_LastAppliedSettingsRev) {
        return false;
    }
    g_LastAppliedSettingsRev = rev;

    const core::VanillaRTSettings s = store.Snapshot();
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
    const bool rrToggleChanged = (s.enableDlssRr != g_PrevEnableDlssRr);
    g_PrevEnableDlssRr         = s.enableDlssRr;
    if (modeChanged)   slMgr->SetQualityMode(m);
    if (presetChanged) slMgr->SetDlssRrPreset(s.dlssRrPreset);
    return modeChanged || presetChanged || rrToggleChanged;
}

std::mutex                       g_EntityMotionMutex;
std::vector<abi::EntityMotionBox> g_EntityMotionBoxes;
} // namespace

void D3D12ArkeHook::SetEntityMotionBoxes(const abi::EntityMotionBox* boxes, uint32_t count) noexcept {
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

void D3D12ArkeHook::SetBiomeAtmosphere(const float params28[28]) noexcept {
    if (params28 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_BiomeAtmosMutex);
    std::memcpy(g_BiomeAtmos, params28, sizeof(g_BiomeAtmos));
}

void D3D12ArkeHook::GetLiveBiomeAtmosphere(float out28[28]) noexcept {
    if (out28 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_BiomeAtmosMutex);
    std::memcpy(out28, g_BiomeAtmos, sizeof(g_BiomeAtmos));
}

void D3D12ArkeHook::SetLiveCloudNoiseParams(float scaleXZ, float wispyMix) noexcept {
    g_CloudScaleXZ.store(scaleXZ, std::memory_order_relaxed);
    g_CloudWispyMix.store(wispyMix, std::memory_order_relaxed);
}

void D3D12ArkeHook::GetLiveCloudNoiseParams(float& outScaleXZ, float& outWispyMix) noexcept {
    outScaleXZ  = g_CloudScaleXZ.load(std::memory_order_relaxed);
    outWispyMix = g_CloudWispyMix.load(std::memory_order_relaxed);
}

void D3D12ArkeHook::SetLiveCloudShape(const float shape16[16]) noexcept {
    if (shape16 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_CloudShapeMutex);
    std::memcpy(g_CloudShape, shape16, sizeof(g_CloudShape));
}

void D3D12ArkeHook::GetLiveCloudShape(float out16[16]) noexcept {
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

void D3D12ArkeHook::SetLiveVibrantVisualsEnv(const float env12[12]) noexcept {
    if (env12 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_VvEnvMutex);
    std::memcpy(g_VvEnv, env12, sizeof(g_VvEnv));
}

void D3D12ArkeHook::GetLiveVibrantVisualsEnv(float out12[12]) noexcept {
    if (out12 == nullptr) return;
    std::lock_guard<std::mutex> lock(g_VvEnvMutex);
    std::memcpy(out12, g_VvEnv, sizeof(g_VvEnv));
}

std::atomic<float> g_MoonPhaseNorm{ 0.0f };

void D3D12ArkeHook::SetLiveMoonPhaseNorm(float moonPhaseNorm) noexcept {
    g_MoonPhaseNorm.store(moonPhaseNorm, std::memory_order_relaxed);
}

float D3D12ArkeHook::GetLiveMoonPhaseNorm() noexcept {
    return g_MoonPhaseNorm.load(std::memory_order_relaxed);
}

void D3D12ArkeHook::RecordStreamerMs(double ms) noexcept {
    double prev = g_LastCpuStreamerMs.load(std::memory_order_relaxed);
    if (ms > prev) g_LastCpuStreamerMs.store(ms, std::memory_order_relaxed);
}

D3D12ArkeHook::LiveTuning D3D12ArkeHook::GetLiveTuning() noexcept {
    const core::VanillaRTSettings s = core::SettingsStore::Instance().Snapshot();
    LiveTuning out{};
    out.enableDlssRr        = s.enableDlssRr;
    out.bayerCrush          = s.bayerCrush;
    out.preDlssShadowSnap   = s.preDlssShadowSnap && s.debugView != 2;
    out.debugView           = s.debugView;
    out.tintedShadows       = s.tintedShadows;
    out.distanceFog         = s.distanceFog;
    out.groundFog           = s.groundFog;
    out.entityMotionVectors = s.entityMotionVectors;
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

D3D12ArkeHook& D3D12ArkeHook::Instance() noexcept {
    // Intentionally immortal singleton so member D3D12 ComPtrs never destruct under Windows Loader Lock on Alt-F4;
    // live mod hot-unload cleans up explicitly via Uninstall().
    static D3D12ArkeHook* instance = new D3D12ArkeHook();
    return *instance;
}

bool D3D12ArkeHook::InstallSingleHook(void* target, void* detour, void** outOriginal) {
    if (target == nullptr || detour == nullptr || outOriginal == nullptr) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mMutex);
        for (const auto& existing : mInstalledHooks) {
            if (existing.target == target && existing.detour == detour) {
                return true;
            }
        }
    }

    if (!g_MinHookInitialized.load(std::memory_order_acquire)) {
        const MH_STATUS initSt = MH_Initialize();
        if (initSt == MH_OK || initSt == MH_ERROR_ALREADY_INITIALIZED) {
            g_MinHookInitialized.store(true, std::memory_order_release);
        } else {
            return false;
        }
    }

    const MH_STATUS cr = MH_CreateHook(target, detour, outOriginal);
    if (cr != MH_OK && cr != MH_ERROR_ALREADY_CREATED) {
        return false;
    }
    const MH_STATUS en = MH_EnableHook(target);
    if (en != MH_OK && en != MH_ERROR_ENABLED) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mMutex);
    mInstalledHooks.push_back(InstalledHook{ target, detour });
    return true;
}

bool D3D12ArkeHook::Install(
    dlss::StreamlineManager* streamline,
    ResourceStateTracker*    stateTracker,
    const PlatformServices&  services,
    bool                     allowLoadLibrary
) {
    mStreamline   = streamline;
    mStateTracker = stateTracker;
    mServices     = services;

    // Initialize standalone JSON settings store (migrating shaderpack.txt once on first launch)
    std::filesystem::path modDir;
    if (streamline != nullptr && !streamline->PluginDirectory().empty()) {
        modDir = streamline->PluginDirectory();
    } else {
        HMODULE selfMod = nullptr;
        wchar_t dllPath[MAX_PATH]{};
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&D3D12ArkeHook::Instance),
                &selfMod) &&
            GetModuleFileNameW(selfMod, dllPath, MAX_PATH) > 0u) {
            modDir = std::filesystem::path(dllPath).parent_path();
        }
    }
    if (!modDir.empty()) {
        core::SettingsStore::Instance().Initialize(modDir);
        core::BiomeArchetypeStore::Instance().Initialize(modDir);
        core::CloudShapeStore::Instance().Initialize(modDir);
    }
    if (g_PostStartQpc.QuadPart == 0) {
        QueryPerformanceCounter(&g_PostStartQpc);
    }

    if (mOrigD3D12CreateDevice != nullptr &&
        mOrigCreateDXGIFactory1 != nullptr &&
        mOrigCreateDXGIFactory2 != nullptr) {
        mInstalled = true;
        return true;
    }

    if (mServices.logInfo) mServices.logInfo("[VanillaRT] D3D12ArkeHook::Install begin");

    HMODULE d3d12Mod = GetModuleHandleW(L"d3d12.dll");
    if (d3d12Mod == nullptr && allowLoadLibrary) {
        d3d12Mod = LoadLibraryW(L"d3d12.dll");
    }
    HMODULE dxgiMod = GetModuleHandleW(L"dxgi.dll");
    if (dxgiMod == nullptr && allowLoadLibrary) {
        dxgiMod = LoadLibraryW(L"dxgi.dll");
    }

    void* pD3D12CreateDevice  = d3d12Mod ? reinterpret_cast<void*>(GetProcAddress(d3d12Mod, "D3D12CreateDevice")) : nullptr;
    void* pCreateDXGIFactory1 = dxgiMod ? reinterpret_cast<void*>(GetProcAddress(dxgiMod, "CreateDXGIFactory1")) : nullptr;
    void* pCreateDXGIFactory2 = dxgiMod ? reinterpret_cast<void*>(GetProcAddress(dxgiMod, "CreateDXGIFactory2")) : nullptr;

    bool anyHooked = mInstalled;
    if (pD3D12CreateDevice != nullptr && mOrigD3D12CreateDevice == nullptr) {
        if (mServices.logInfo) mServices.logInfo("[VanillaRT] Hooking D3D12CreateDevice");
        anyHooked |= InstallSingleHook(pD3D12CreateDevice, reinterpret_cast<void*>(&HookD3D12CreateDevice), reinterpret_cast<void**>(&mOrigD3D12CreateDevice));
    }
    if (pCreateDXGIFactory1 != nullptr && mOrigCreateDXGIFactory1 == nullptr) {
        if (mServices.logInfo) mServices.logInfo("[VanillaRT] Hooking CreateDXGIFactory1");
        anyHooked |= InstallSingleHook(pCreateDXGIFactory1, reinterpret_cast<void*>(&HookCreateDXGIFactory1), reinterpret_cast<void**>(&mOrigCreateDXGIFactory1));
    }
    if (pCreateDXGIFactory2 != nullptr && mOrigCreateDXGIFactory2 == nullptr) {
        if (mServices.logInfo) mServices.logInfo("[VanillaRT] Hooking CreateDXGIFactory2");
        anyHooked |= InstallSingleHook(pCreateDXGIFactory2, reinterpret_cast<void*>(&HookCreateDXGIFactory2), reinterpret_cast<void**>(&mOrigCreateDXGIFactory2));
    }

    if (mServices.logInfo) mServices.logInfo("[VanillaRT] D3D12ArkeHook::Install end");

    mInstalled = anyHooked;
    return mInstalled;
}

void D3D12ArkeHook::Uninstall() {
    if (IsProcessTerminating()) {
        // Alt-F4 / ExitProcess: skip D3D12 COM Release() and MinHook teardown under the Loader Lock.
        overlay::ImGuiOverlay::Instance().Shutdown(true);
        mInstalled = false;
        return;
    }

    overlay::ImGuiOverlay::Instance().Shutdown(false);
    g_FinalPostPass.Shutdown();
    ReleaseCachedVramAdapter();
    ReleaseProfilerAndCaptureResources();
    ReleaseRdSpliceResources();

    std::vector<InstalledHook> toRemove;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mInstalled) {
            return;
        }
        toRemove = std::move(mInstalledHooks);
        mInstalledHooks.clear();
        mRtvToResource.clear();
        mDsvToResource.clear();
        mTrackedResourceStates.clear();
        mCmdListStates.clear();
        mSwapchainBackbuffers.clear();
        mArkeRgba16fTargets.clear();
        mFrameRes               = {};
        mDevice                 = nullptr;
        mCommandQueue           = nullptr;
        mSwapChain              = nullptr;
        mTlasResource           = nullptr;
        mLastRgba16fToSrv       = nullptr;
        mGbufferSeenThisFrame     = false;
        mDlssEvaluatedThisFrame   = false;
        g_HasLatchedGbufferCamera = false;
        g_PendingCamQueue.clear();
        g_DeferredOpaqueDepths.clear();
        g_HasArkeRgba16fBurst       = false;
        g_LastArkeRgba16fBurstFrame = 0ull;
        g_DownsamplePass.Shutdown();
        g_RdUnpackPass.Shutdown();
        g_LastAppliedSettingsRev = 0ull;
        g_LoggedDlssMode  = sl::DLSSMode::eCount;
        mRtvDescriptorSize      = 0u;
        mFramesSinceCamera      = 0u;
        mFramesSinceCamPush     = 0u;
        mCalibTextureCount      = 0u;
        mCalibLinesInFrame      = 0u;
        mDeviceAttached         = false;
        mDeviceReadyFired       = false;
        mCameraUpdated          = false;
        mLastDlssOk             = false;
        mCalibCameraLogged      = false;
        mCalibCapturing         = false;
        mCalibFrameDone         = false;
        mCalibExecLogged        = false;
        mInstalled              = false;
    }

    if (g_MinHookInitialized.load(std::memory_order_acquire)) {
        for (auto it = toRemove.rbegin(); it != toRemove.rend(); ++it) {
            MH_DisableHook(it->target);
            MH_RemoveHook(it->target);
        }
        MH_Uninitialize();
        g_MinHookInitialized.store(false, std::memory_order_release);
    }

    mFactoryHooksAttempted.store(false);
    mDeviceHooksAttempted.store(false);
    mCmdQueueHooksAttempted.store(false);
    mCmdListHooksAttempted.store(false);
    mSwapChainHooksAttempted.store(false);
    RenderDragonDumper::Instance().Shutdown();
    RenderDragonFrontend::Instance().OnBeforeResize();
}

void D3D12ArkeHook::LazyHookFactory(IUnknown* factoryUnknown) {
    if (factoryUnknown == nullptr || mFactoryHooksAttempted.exchange(true)) {
        return;
    }

    Microsoft::WRL::ComPtr<IDXGIFactory2> factory2;
    if (SUCCEEDED(factoryUnknown->QueryInterface(IID_PPV_ARGS(&factory2)))) {
        void** vtbl = *reinterpret_cast<void***>(factory2.Get());
        InstallSingleHook(vtbl[kIdxFactoryCreateSwapChain], reinterpret_cast<void*>(&HookCreateSwapChain), reinterpret_cast<void**>(&mOrigCreateSwapChain));
        InstallSingleHook(vtbl[kIdxFactoryCreateSwapChainForHwnd], reinterpret_cast<void*>(&HookCreateSwapChainForHwnd), reinterpret_cast<void**>(&mOrigCreateSwapChainForHwnd));
        InstallSingleHook(vtbl[kIdxFactoryCreateSwapChainForCoreWnd], reinterpret_cast<void*>(&HookCreateSwapChainForCoreWindow), reinterpret_cast<void**>(&mOrigCreateSwapChainForCoreWnd));
        if (mServices.logInfo != nullptr) {
            mServices.logInfo("VanillaRT: DXGI factory swapchain hooks installed");
        }
    } else {
        mFactoryHooksAttempted.store(false);
    }
}

void D3D12ArkeHook::LazyHookDevice(ID3D12Device* device) {
    if (device == nullptr || mDeviceHooksAttempted.exchange(true)) {
        return;
    }

    mRtvDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    void** vtbl = *reinterpret_cast<void***>(device);
    InstallSingleHook(vtbl[kIdxDeviceCreateGraphicsPso], reinterpret_cast<void*>(&HookCreateGraphicsPipelineState), reinterpret_cast<void**>(&mOrigCreateGraphicsPso));
    InstallSingleHook(vtbl[kIdxDeviceCreateComputePso], reinterpret_cast<void*>(&HookCreateComputePipelineState), reinterpret_cast<void**>(&mOrigCreateComputePso));
    InstallSingleHook(vtbl[kIdxDeviceCreateCommandList], reinterpret_cast<void*>(&HookCreateCommandList), reinterpret_cast<void**>(&mOrigCreateCommandList));
    InstallSingleHook(vtbl[kIdxDeviceCreateRTV], reinterpret_cast<void*>(&HookCreateRenderTargetView), reinterpret_cast<void**>(&mOrigCreateRenderTargetView));
    InstallSingleHook(vtbl[kIdxDeviceCreateDSV], reinterpret_cast<void*>(&HookCreateDepthStencilView), reinterpret_cast<void**>(&mOrigCreateDepthStencilView));
    InstallSingleHook(vtbl[kIdxDeviceCreateCommitted], reinterpret_cast<void*>(&HookCreateCommittedResource), reinterpret_cast<void**>(&mOrigCreateCommittedResource));
    Microsoft::WRL::ComPtr<ID3D12Device2> dev2;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dev2))) && dev2 != nullptr) {
        void** vtbl2 = *reinterpret_cast<void***>(dev2.Get());
        InstallSingleHook(vtbl2[kIdxDevice2CreatePipelineState], reinterpret_cast<void*>(&HookCreatePipelineState), reinterpret_cast<void**>(&mOrigCreatePipelineState));
    }

    if (mServices.logInfo != nullptr) {
        mServices.logInfo("VanillaRT: ID3D12Device hooks installed");
    }
}

void D3D12ArkeHook::LazyHookCommandQueue(ID3D12CommandQueue* queue) {
    if (queue == nullptr || mCmdQueueHooksAttempted.exchange(true)) {
        return;
    }
    void** vtbl = *reinterpret_cast<void***>(queue);
    InstallSingleHook(
        vtbl[kIdxCmdQueueExecuteCommandLists],
        reinterpret_cast<void*>(&HookExecuteCommandLists),
        reinterpret_cast<void**>(&mOrigExecuteCommandLists)
    );
    if (mServices.logInfo != nullptr) {
        mServices.logInfo("VanillaRT: ID3D12CommandQueue ExecuteCommandLists hook installed");
    }
}

void D3D12ArkeHook::LazyHookCommandList(ID3D12GraphicsCommandList* cmdList) {
    if (cmdList == nullptr || mCmdListHooksAttempted.exchange(true)) {
        return;
    }

    void** vtbl = *reinterpret_cast<void***>(cmdList);
    InstallSingleHook(vtbl[kIdxCmdListReset], reinterpret_cast<void*>(&HookCmdListReset), reinterpret_cast<void**>(&mOrigCmdListReset));
    InstallSingleHook(vtbl[kIdxCmdListDrawInstanced], reinterpret_cast<void*>(&HookDrawInstanced), reinterpret_cast<void**>(&mOrigDrawInstanced));
    InstallSingleHook(vtbl[kIdxCmdListDrawIndexedInstanced], reinterpret_cast<void*>(&HookDrawIndexedInstanced), reinterpret_cast<void**>(&mOrigDrawIndexedInstanced));
    InstallSingleHook(vtbl[kIdxCmdListDispatch], reinterpret_cast<void*>(&HookDispatch), reinterpret_cast<void**>(&mOrigDispatch));
    InstallSingleHook(vtbl[kIdxCmdListSetPipelineState], reinterpret_cast<void*>(&HookSetPipelineState), reinterpret_cast<void**>(&mOrigSetPipelineState));
    InstallSingleHook(vtbl[kIdxCmdListResourceBarrier], reinterpret_cast<void*>(&HookResourceBarrier), reinterpret_cast<void**>(&mOrigResourceBarrier));
    InstallSingleHook(vtbl[kIdxCmdListSetDescriptorHeaps], reinterpret_cast<void*>(&HookSetDescriptorHeaps), reinterpret_cast<void**>(&mOrigSetDescriptorHeaps));
    InstallSingleHook(vtbl[kIdxCmdListSetGraphicsRootSig], reinterpret_cast<void*>(&HookSetGraphicsRootSignature), reinterpret_cast<void**>(&mOrigSetGraphicsRootSignature));
    InstallSingleHook(vtbl[kIdxCmdListSetGraphicsRootDescTable], reinterpret_cast<void*>(&HookSetGraphicsRootDescriptorTable), reinterpret_cast<void**>(&mOrigSetGraphicsRootDescriptorTable));
    InstallSingleHook(vtbl[kIdxCmdListSetGraphicsRootCbv], reinterpret_cast<void*>(&HookSetGraphicsRootConstantBufferView), reinterpret_cast<void**>(&mOrigSetGraphicsRootConstantBufferView));
    InstallSingleHook(vtbl[kIdxCmdListOMSetRenderTargets], reinterpret_cast<void*>(&HookOMSetRenderTargets), reinterpret_cast<void**>(&mOrigOMSetRenderTargets));

    if (mServices.logInfo != nullptr) {
        mServices.logInfo("VanillaRT: ID3D12GraphicsCommandList hooks installed");
    }
}

void D3D12ArkeHook::LazyHookSwapChain(IDXGISwapChain* swapChain) {
    if (swapChain == nullptr || mSwapChainHooksAttempted.exchange(true)) {
        return;
    }

    void** vtbl = *reinterpret_cast<void***>(swapChain);
    InstallSingleHook(vtbl[kIdxSwapChainPresent], reinterpret_cast<void*>(&HookPresent), reinterpret_cast<void**>(&mOrigPresent));
    InstallSingleHook(vtbl[kIdxSwapChainResizeBuffers], reinterpret_cast<void*>(&HookResizeBuffers), reinterpret_cast<void**>(&mOrigResizeBuffers));

    if (mServices.logInfo != nullptr) {
        mServices.logInfo("VanillaRT: IDXGISwapChain Present/ResizeBuffers hooks installed");
    }
}

void D3D12ArkeHook::LogCalibrationLine(const char* line) noexcept {
    WriteCalibrationLine(line);
}

void D3D12ArkeHook::UpdateCamera(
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

void D3D12ArkeHook::SetEnvironment(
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

D3D12_CPU_DESCRIPTOR_HANDLE D3D12ArkeHook::ResolveRtvHandle(
    const D3D12_CPU_DESCRIPTOR_HANDLE* handles,
    UINT                               index,
    BOOL                               isSingleRange
) const noexcept {
    if (handles == nullptr) {
        return D3D12_CPU_DESCRIPTOR_HANDLE{ 0 };
    }
    if (!isSingleRange) {
        return handles[index];
    }
    D3D12_CPU_DESCRIPTOR_HANDLE h = handles[0];
    h.ptr += static_cast<SIZE_T>(index) * static_cast<SIZE_T>(mRtvDescriptorSize);
    return h;
}

void D3D12ArkeHook::ClassifyAndTrackResource(
    ID3D12Resource*            res,
    const D3D12_RESOURCE_DESC& desc,
    D3D12_RESOURCE_STATES      initialState
) {
    if (res == nullptr || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !mCameraUpdated) {
        return;
    }

    const uint32_t w = static_cast<uint32_t>(desc.Width);
    const uint32_t h = desc.Height;
    if (w < 640u || h < 360u || w == h) {
        return;
    }

    const bool isRT = (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0;
    const bool isDS = (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0;
    if (!isRT && !isDS) {
        return;
    }

    const bool isMainColorFmt =
        (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
         desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
         desc.Format == DXGI_FORMAT_R16G16_FLOAT);

    // Replace any pre-world QueryOptimalSettings guess once Arke's actual in-world RTs appear
    if (isRT && isMainColorFmt && initialState == D3D12_RESOURCE_STATE_RENDER_TARGET &&
        (mFrameRes.outputWidth == 0u || w <= mFrameRes.outputWidth) &&
        ((mFrameRes.colortex1 == nullptr && mFrameRes.colortex4 == nullptr) ||
         (desc.Format == DXGI_FORMAT_R16G16_FLOAT && mFrameRes.colortex4 == nullptr))) {
        mFrameRes.renderWidth  = w;
        mFrameRes.renderHeight = h;
    }

    // Native swapchain resolution RGBA16F render target -> colortex5 (when render != output)
    if (isRT && desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
        initialState == D3D12_RESOURCE_STATE_RENDER_TARGET &&
        mFrameRes.renderWidth > 0u && mFrameRes.outputWidth > 0u &&
        mFrameRes.renderWidth != mFrameRes.outputWidth &&
        w == mFrameRes.outputWidth && h == mFrameRes.outputHeight) {
        mFrameRes.colortex5 = res;
        return;
    }

    if (w != mFrameRes.renderWidth || h != mFrameRes.renderHeight) {
        return;
    }

    const bool isDepthFmt =
        (desc.Format == DXGI_FORMAT_R32_TYPELESS ||
         desc.Format == DXGI_FORMAT_D32_FLOAT ||
         desc.Format == DXGI_FORMAT_R24G8_TYPELESS ||
         desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT);

    if (isDS && isDepthFmt) {
        if (mFrameRes.depthtex0 == nullptr || initialState == D3D12_RESOURCE_STATE_DEPTH_WRITE) {
            mFrameRes.depthtex0 = res;
        }
    } else if (isRT && desc.Format == DXGI_FORMAT_R16G16_FLOAT) {
        mFrameRes.colortex4 = res;
    }
    // Note: colortex0/1/2/3/5 are bound authoritatively in HookOMSetRenderTargets once Arke's
    // exact (RGBA8, RGBA8, RGBA16F, RG16F) G-buffer pass executes; avoid guessing ping-pong pairs here.
}

void D3D12ArkeHook::RegisterRTV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res) {
    if (res == nullptr) {
        return;
    }
    mRtvToResource[handle.ptr] = res;
    auto it = mTrackedResourceStates.find(res);
    const D3D12_RESOURCE_STATES st =
        (it != mTrackedResourceStates.end()) ? it->second : D3D12_RESOURCE_STATE_COMMON;
    ClassifyAndTrackResource(res, res->GetDesc(), st);
}

void D3D12ArkeHook::RegisterDSV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res) {
    if (res == nullptr) {
        return;
    }
    mDsvToResource[handle.ptr] = res;
    auto it = mTrackedResourceStates.find(res);
    const D3D12_RESOURCE_STATES st =
        (it != mTrackedResourceStates.end()) ? it->second : D3D12_RESOURCE_STATE_COMMON;
    ClassifyAndTrackResource(res, res->GetDesc(), st);
}

void D3D12ArkeHook::RestoreCommandListState(ID3D12GraphicsCommandList* cmdList, const CommandListState& state) {
    if (cmdList == nullptr) {
        return;
    }
    ScopedInternalGuard guard;
    if (!state.descriptorHeaps.empty() && mOrigSetDescriptorHeaps != nullptr) {
        mOrigSetDescriptorHeaps(
            cmdList,
            static_cast<UINT>(state.descriptorHeaps.size()),
            state.descriptorHeaps.data()
        );
    }
    if (state.pipelineState != nullptr && mOrigSetPipelineState != nullptr) {
        mOrigSetPipelineState(cmdList, state.pipelineState);
    }
    if (state.graphicsRootSig != nullptr && mOrigSetGraphicsRootSignature != nullptr) {
        mOrigSetGraphicsRootSignature(cmdList, state.graphicsRootSig);
        if (mOrigSetGraphicsRootDescriptorTable != nullptr) {
            for (const auto& [paramIdx, gpuHandle] : state.graphicsRootTables) {
                mOrigSetGraphicsRootDescriptorTable(cmdList, paramIdx, gpuHandle);
            }
        }
        if (mOrigSetGraphicsRootConstantBufferView != nullptr) {
            for (const auto& [paramIdx, gpuAddr] : state.graphicsRootCbvs) {
                mOrigSetGraphicsRootConstantBufferView(cmdList, paramIdx, gpuAddr);
            }
        }
    }
}

void D3D12ArkeHook::ReleaseRdSpliceResources() noexcept {
    for (uint32_t i = 0u; i < kRdSpliceSlots; ++i) {
        mRdSpliceRing[i].listA.Reset();
        mRdSpliceRing[i].listB.Reset();
        mRdSpliceRing[i].listA2.Reset();
        mRdSpliceRing[i].listCPre.Reset();
        mRdSpliceRing[i].listC.Reset();
        mRdSpliceRing[i].allocA.Reset();
        mRdSpliceRing[i].allocA2.Reset();
        mRdSpliceRing[i].allocB.Reset();
        mRdSpliceRing[i].allocCPre.Reset();
        mRdSpliceRing[i].allocC.Reset();
        mRdSpliceRing[i].fenceValue = 0ull;
    }
    mRdSpliceFence.Reset();
    if (mRdSpliceFenceEvent != nullptr) {
        CloseHandle(mRdSpliceFenceEvent);
        mRdSpliceFenceEvent = nullptr;
    }
    mRdSpliceFenceVal = 0ull;
    mRdSpliceCursor   = 0u;
    mRdOutputLdr.Reset();
    mRdC6.Reset();
    mRdC7.Reset();
    mRdOpaqueDepthCopy.Reset();
    mRdOutputW = 0u;
    mRdOutputH = 0u;
}

bool D3D12ArkeHook::EnsureRdSpliceResources(uint32_t outW, uint32_t outH) noexcept {
    if (mDevice == nullptr || outW == 0u || outH == 0u) return false;

    if (!mRdSpliceFence) {
        if (FAILED(mDevice->CreateFence(0ull, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&mRdSpliceFence)))) {
            return false;
        }
    }
    if (mRdSpliceFenceEvent == nullptr) {
        mRdSpliceFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (mRdSpliceFenceEvent == nullptr) return false;
    }

    for (uint32_t i = 0u; i < kRdSpliceSlots; ++i) {
        auto& s = mRdSpliceRing[i];
        if (!s.allocA && FAILED(mDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.allocA)))) {
            return false;
        }
        if (!s.allocA2 && FAILED(mDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.allocA2)))) {
            return false;
        }
        if (!s.allocB && FAILED(mDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.allocB)))) {
            return false;
        }
        if (!s.allocCPre && FAILED(mDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.allocCPre)))) {
            return false;
        }
        if (!s.allocC && FAILED(mDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.allocC)))) {
            return false;
        }
        if (!s.listA) {
            if (FAILED(mDevice->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocA.Get(), nullptr, IID_PPV_ARGS(&s.listA)))) {
                return false;
            }
            s.listA->SetName(L"VanillaRT_listA1");
            s.listA->Close();
        }
        if (!s.listA2) {
            if (FAILED(mDevice->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocA2.Get(), nullptr, IID_PPV_ARGS(&s.listA2)))) {
                return false;
            }
            s.listA2->SetName(L"VanillaRT_listA2");
            s.listA2->Close();
        }
        if (!s.listB) {
            if (FAILED(mDevice->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocB.Get(), nullptr, IID_PPV_ARGS(&s.listB)))) {
                return false;
            }
            s.listB->SetName(L"VanillaRT_listB");
            s.listB->Close();
        }
        if (!s.listCPre) {
            if (FAILED(mDevice->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocCPre.Get(), nullptr, IID_PPV_ARGS(&s.listCPre)))) {
                return false;
            }
            s.listCPre->SetName(L"VanillaRT_listCPre");
            s.listCPre->Close();
        }
        if (!s.listC) {
            if (FAILED(mDevice->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocC.Get(), nullptr, IID_PPV_ARGS(&s.listC)))) {
                return false;
            }
            s.listC->SetName(L"VanillaRT_listC");
            s.listC->Close();
        }
    }

    if (!mRdOutputLdr || !mRdC6 || !mRdC7 || !mRdOpaqueDepthCopy || mRdOutputW != outW || mRdOutputH != outH) {
        if (mRdOutputW != 0u && (mRdOutputW != outW || mRdOutputH != outH)) {
            // w57: Bedrock resizes its deferred MRT 1-2 frames AFTER ResizeBuffers; flush GPU idle and reset DLSS-RR + scaled/post targets (eliminates resize flicker!)
            FlushCommandQueueIdle(mDevice, mCommandQueue);
            g_FinalPostPass.DeferReleaseSizedResources();
            if (mStateTracker != nullptr) {
                mStateTracker->DeferReleaseScaledResources();
            }
            if (mStreamline != nullptr) {
                mStreamline->FreeViewportResources();
            }
            mResetDlssHistory = true;
            mCamera.InvalidateHistory();
        }
        mRdOutputLdr.Reset();
        mRdC6.Reset();
        mRdC7.Reset();
        mRdOpaqueDepthCopy.Reset();
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width            = outW;
        desc.Height           = outH;
        desc.DepthOrArraySize = 1u;
        desc.MipLevels        = 1u;
        desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1u;
        desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(mDevice->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&mRdOutputLdr)))) {
            return false;
        }
        if (FAILED(mDevice->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&mRdC6)))) {
            return false;
        }
        desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (FAILED(mDevice->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&mRdC7)))) {
            return false;
        }
        desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
        desc.Flags  = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        if (FAILED(mDevice->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&mRdOpaqueDepthCopy)))) {
            return false;
        }
        mRdOutputW = outW;
        mRdOutputH = outH;
    }
    return true;
}

bool D3D12ArkeHook::RecordRdSpliceLists(
    ID3D12GraphicsCommandList4*     listA1,
    ID3D12GraphicsCommandList4*     listA2,
    ID3D12GraphicsCommandList4*     listCPre,
    ID3D12GraphicsCommandList4*     listC,
    ID3D12GraphicsCommandList4*     listB,
    const RenderDragonFrameTargets& targets,
    bool                            hasTranslucentSplice,
    bool                            hasForwardSplice
) {
    if (listA1 == nullptr || (hasTranslucentSplice && listA2 == nullptr) ||
        (hasForwardSplice && (listCPre == nullptr || listC == nullptr || targets.deferredHdr == nullptr)) ||
        listB == nullptr ||
        mDevice == nullptr || mStateTracker == nullptr || mStreamline == nullptr ||
        !targets.HasOpaqueGBuffer() || targets.preHudLdr == nullptr) {
        return false;
    }
    ID3D12GraphicsCommandList4* mainList = hasTranslucentSplice ? listA2 : listA1;
    LARGE_INTEGER rdCpuStart{};
    QueryPerformanceCounter(&rdCpuStart);
    double rdPreDxrMs = 0.0;

    camera::CameraHistoryTracker camSnap{};
    ID3D12Resource*              tlas      = nullptr;
    camera::JitterSample         jitter{};
    uint32_t                     frameIdx  = 0u;
    bool                         resetHist = false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!g_PendingCamQueue.empty()) {
            // w39h: True FIFO (front/pop_front) in steady state so GPU G-buffer frame N matches CPU camera N
            // (zero shadow detachment/pan flicker), with automatic drain on startup, resize, or skipped frames.
            const size_t qBefore = g_PendingCamQueue.size();
            const bool frameGap  = (g_RdLastSpliceFrame != 0u) &&
                                   (mFrameIndex < g_RdLastSpliceFrame || (mFrameIndex - g_RdLastSpliceFrame) > 2u);
            PendingCameraFrame f{};
            if (g_RdNeedsCamDrain.exchange(false, std::memory_order_acq_rel) || frameGap) {
                f = g_PendingCamQueue.back();
                g_PendingCamQueue.clear();
            } else {
                while (g_PendingCamQueue.size() > 2u) {
                    g_PendingCamQueue.pop_front();
                }
                f = g_PendingCamQueue.front();
                g_PendingCamQueue.pop_front();
            }
            g_RdLastSpliceFrame = mFrameIndex;
            mCamera.SetCurrentCamera(
                f.view, f.proj, f.pos, f.nearP, f.farP, f.fov, f.aspect, f.depthInverted
            );
            static float sLastPopFwd[3]{ 0.0f, 0.0f, 0.0f };
            static uint32_t sRdRotPopLogs = 0u;
            const float fx = -f.view[2], fy = -f.view[6], fz = -f.view[10];
            const float df = std::fabs(fx - sLastPopFwd[0]) + std::fabs(fy - sLastPopFwd[1]) + std::fabs(fz - sLastPopFwd[2]);
            if (sRdRotPopLogs < 12u && (df > 0.015f || sRdRotPopLogs < 3u)) {
                ++sRdRotPopLogs;
                sLastPopFwd[0] = fx; sLastPopFwd[1] = fy; sLastPopFwd[2] = fz;
                char pbuf[240]{};
                std::snprintf(pbuf, sizeof(pbuf), "[RD_CAM_POP] tid=%lu qBefore=%zu fwd=(%.3f,%.3f,%.3f) pos=(%.2f,%.2f,%.2f)",
                    static_cast<unsigned long>(GetCurrentThreadId()), qBefore, fx, fy, fz, f.pos[0], f.pos[1], f.pos[2]);
                WriteCalibrationLine(pbuf);
            }
        }
        camSnap   = mCamera;
        tlas      = mTlasResource;
        jitter    = mCurrJitter;
        frameIdx  = mFrameIndex;
        resetHist = mResetDlssHistory;
    }

    uint32_t scaledW = targets.width;
    uint32_t scaledH = targets.height;
    const sl::DLSSMode activeMode = mStreamline->QualityMode();
    if (mStreamline->IsDLSSRRSupported() && activeMode != sl::DLSSMode::eDLAA && activeMode != sl::DLSSMode::eOff) {
        uint32_t qW = targets.width, qH = targets.height;
        mStreamline->QueryOptimalSettings(targets.width, targets.height, qW, qH);
        scaledW = std::clamp(qW & ~1u, 16u, targets.width);
        scaledH = std::clamp(qH & ~1u, 16u, targets.height);
    }
    const bool srOff = !GetLiveTuning().enableDlssRr || (activeMode == sl::DLSSMode::eOff);

    if (!mStateTracker->EnsureScaledResources(mDevice, scaledW, scaledH) ||
        !mStateTracker->EnsureAuxiliaryResources(mDevice, scaledW, scaledH) ||
        !g_RdUnpackPass.Initialize(mDevice)) {
        WriteCalibrationLine("[RD_SPLICE_ERR] EnsureScaledResources/EnsureAuxiliaryResources/g_RdUnpackPass.Initialize failed");
        return false;
    }

    EnsureTimestampResources();
    const bool     doTs   = (mTimestampHeap != nullptr && mTimestampReadback != nullptr && mGpuTimestampFreq > 0ull);
    const uint32_t tsSlot = mTimestampWriteIdx % kTimestampRingSlots;
    const uint32_t tsBase = tsSlot * kQueriesPerSlot;

    // 1. Pre-DXR BLAS/TLAS build (when 2-point splice: runs on listA1; when 3-point: runs on listA2
    //    so all 13 GPU timestamp queries live on one uninterrupted command list with zero Mojang passes in between).
    if (!hasTranslucentSplice) {
        if (doTs) listA1->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 0u);
        if (mPreDxrCb) {
            LARGE_INTEGER p0{}, p1{}; QueryPerformanceCounter(&p0);
            mPreDxrCb(listA1, camSnap);
            QueryPerformanceCounter(&p1);
            if (mQpcFreq.QuadPart > 0) rdPreDxrMs = (static_cast<double>(p1.QuadPart - p0.QuadPart) * 1000.0) / static_cast<double>(mQpcFreq.QuadPart);
            std::lock_guard<std::mutex> lock(mMutex);
            tlas = mTlasResource;
        }
        if (doTs) listA1->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 1u);
    }

    // 2. Unpack Mojang's 3 RenderDragon MRTs + opaqueDepth into ScaledColor1..4 + ScaledDepth
    if (hasTranslucentSplice) {
        // Snapshot opaqueDepth (DEPTH_WRITE at opaqueIdx) into the mod-owned copy BEFORE the unpack transitions it.
        D3D12_RESOURCE_BARRIER copyOpq[2]{};
        copyOpq[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        copyOpq[0].Transition.pResource   = targets.opaqueDepth;
        copyOpq[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        copyOpq[0].Transition.StateBefore = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        copyOpq[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
        listA1->ResourceBarrier(1u, copyOpq);
        listA1->CopyResource(mRdOpaqueDepthCopy.Get(), targets.opaqueDepth);
        copyOpq[1]                         = copyOpq[0];
        copyOpq[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        copyOpq[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        listA1->ResourceBarrier(1u, &copyOpq[1]);
    }
    mStateTracker->TransitionPreRenderDragonUnpack(listA1, targets.opaqueDepth, hasTranslucentSplice ? nullptr : tlas);

    const auto liveTuning = GetLiveTuning();
    std::vector<abi::EntityMotionBox> entSnap;
    if (liveTuning.entityMotionVectors) {
        std::lock_guard<std::mutex> elk(g_EntityMotionMutex);
        entSnap = g_EntityMotionBoxes;
    }
    g_RdUnpackPass.Dispatch(
        listA1,
        targets.gbuf1Unorm8,
        targets.gbuf0Uint16,
        targets.gbuf2Fp16,
        targets.opaqueDepth,
        *mStateTracker,
        camSnap,
        entSnap.empty() ? nullptr : entSnap.data(),
        static_cast<uint32_t>(entSnap.size()),
        liveTuning.entityMotionVectors,
        targets.width, targets.height,
        scaledW, scaledH
    );

    mStateTracker->TransitionPostRenderDragonUnpack(listA1, targets.opaqueDepth);

    if (hasTranslucentSplice) {
        if (FAILED(listA1->Close())) {
            WriteCalibrationLine("[RD_SPLICE_ERR] listA1->Close() failed");
            return false;
        }

        // On listA2 (at translucentIdx): run PreDXR + all 13 GPU timestamps contiguously.
        if (doTs) mainList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 0u);
        if (mPreDxrCb) {
            LARGE_INTEGER p0{}, p1{}; QueryPerformanceCounter(&p0);
            mPreDxrCb(mainList, camSnap);
            QueryPerformanceCounter(&p1);
            if (mQpcFreq.QuadPart > 0) rdPreDxrMs = (static_cast<double>(p1.QuadPart - p0.QuadPart) * 1000.0) / static_cast<double>(mQpcFreq.QuadPart);
            std::lock_guard<std::mutex> lock(mMutex);
            tlas = mTlasResource;
        }
        if (tlas != nullptr) {
            D3D12_RESOURCE_BARRIER tlasUav{};
            tlasUav.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            tlasUav.UAV.pResource = tlas;
            mainList->ResourceBarrier(1u, &tlasUav);
        }
        if (doTs) mainList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 1u);

        // translucentDepth is ALREADY DEPTH_READ|NON_PIXEL_SHADER_RESOURCE|PIXEL_SHADER_RESOURCE (Mojang cmds[50]).
        D3D12_RESOURCE_BARRIER preTrans[2]{};
        preTrans[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        preTrans[0].Transition.pResource   = mRdOpaqueDepthCopy.Get();
        preTrans[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        preTrans[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        preTrans[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        mainList->ResourceBarrier(1u, preTrans);

        g_RdUnpackPass.DispatchTranslucent(
            mainList,
            targets.gbuf1Unorm8,
            targets.gbuf0Uint16,
            targets.gbuf2Fp16,
            targets.translucentDepth,
            mRdOpaqueDepthCopy.Get(),
            mRdC6.Get(),
            mRdC7.Get(),
            camSnap,
            targets.width,
            targets.height
        );

        D3D12_RESOURCE_BARRIER postTrans[2]{};
        postTrans[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        postTrans[0].Transition.pResource   = mRdC6.Get();
        postTrans[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        postTrans[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        postTrans[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        postTrans[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        postTrans[1].Transition.pResource   = mRdC7.Get();
        postTrans[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        postTrans[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        postTrans[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        mainList->ResourceBarrier(2u, postTrans);
    }
    if (doTs) mainList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 2u);

    // 3. Stage B: RayQuery cs_6_5 compute pass
    abi::ArkeFrameResources execRes{};
    execRes.colortex0    = mStateTracker->ScaledColor0();
    execRes.colortex1    = mStateTracker->ScaledColor1();
    execRes.colortex2    = mStateTracker->ScaledColor2();
    execRes.colortex3    = mStateTracker->ScaledColor3();
    execRes.colortex4    = mStateTracker->ScaledColor4();
    execRes.depthtex0    = mStateTracker->ScaledDepth();
    execRes.renderWidth  = scaledW;
    execRes.renderHeight = scaledH;
    execRes.outputWidth  = targets.width;
    execRes.outputHeight = targets.height;

    ID3D12Resource* hdrTarget = g_FinalPostPass.PrepareHdrTarget(mDevice, targets.width, targets.height);
    if (hdrTarget == nullptr) {
        WriteCalibrationLine("[RD_SPLICE_ERR] PrepareHdrTarget returned null");
        return false;
    }
    execRes.colortex5 = hdrTarget;

    if (mRayQueryCb) {
        mRayQueryCb(
            mainList, execRes, *mStateTracker, camSnap, jitter, frameIdx,
            doTs ? mTimestampHeap.Get() : nullptr, tsBase
        );
    }

    // 4. Stage C: DLSS-RR into hdrTarget (or CopyResource fallback if srOff / !dlssOk and 1:1)
    mStateTracker->TransitionRenderDragonPreDLSSRR(mainList);
    const bool dlssOk = srOff ? false : mStreamline->Evaluate(
        mainList,
        execRes,
        mStateTracker->RoughnessResource(),
        mStateTracker->SpecHitDistResource(),
        mStateTracker->SpecAlbedoResource(),
        camSnap,
        jitter,
        frameIdx,
        resetHist
    );
    if (!dlssOk && scaledW == targets.width && scaledH == targets.height) {
        D3D12_RESOURCE_BARRIER toCopy[2]{};
        toCopy[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toCopy[0].Transition.pResource   = execRes.colortex0;
        toCopy[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        toCopy[0].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        toCopy[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
        toCopy[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toCopy[1].Transition.pResource   = hdrTarget;
        toCopy[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        toCopy[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        toCopy[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
        mainList->ResourceBarrier(2u, toCopy);
        mainList->CopyResource(hdrTarget, execRes.colortex0);
        std::swap(toCopy[0].Transition.StateBefore, toCopy[0].Transition.StateAfter);
        std::swap(toCopy[1].Transition.StateBefore, toCopy[1].Transition.StateAfter);
        mainList->ResourceBarrier(2u, toCopy);
    }
    if (doTs) mainList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 10u);

    // 4.5. Stage C2: Translucent Water / Glass / Portal composite onto hdrTarget
    if (hasTranslucentSplice) {
        D3D12_RESOURCE_BARRIER uavHdr{};
        uavHdr.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uavHdr.UAV.pResource = hdrTarget;
        if (mTranslucentCb) {
            mainList->ResourceBarrier(1u, &uavHdr);
            abi::ArkeFrameResources transRes = execRes;
            transRes.colortex6 = mRdC6.Get();
            transRes.colortex7 = mRdC7.Get();
            transRes.depthtex0 = targets.translucentDepth;
            mTranslucentCb(mainList, transRes, mRdOpaqueDepthCopy.Get());
            mainList->ResourceBarrier(1u, &uavHdr);
        }

        // Always restore mod-owned translucent buffers to their frame-start states (translucentDepth untouched).
        D3D12_RESOURCE_BARRIER restoreTrans[3]{};
        restoreTrans[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        restoreTrans[0].Transition.pResource   = mRdOpaqueDepthCopy.Get();
        restoreTrans[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        restoreTrans[0].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        restoreTrans[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
        restoreTrans[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        restoreTrans[1].Transition.pResource   = mRdC6.Get();
        restoreTrans[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        restoreTrans[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        restoreTrans[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        restoreTrans[2].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        restoreTrans[2].Transition.pResource   = mRdC7.Get();
        restoreTrans[2].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        restoreTrans[2].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        restoreTrans[2].Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        mainList->ResourceBarrier(3u, restoreTrans);
    }
    if (doTs) mainList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 11u);

    // w39f: When RenderChunkForwardPBR is active on deferredHdr, defer Stage D FinalPost until
    // listC (after fwdEndIdx) and blit mHdrTarget -> deferredHdr in listCPre (before fwdBegIdx).
    const bool finalPostReady = g_FinalPostPass.Initialize(mDevice);
    abi::ArkeFrameResources postRes = execRes;
    postRes.colortex5 = mRdOutputLdr.Get();
    if (hasTranslucentSplice) { postRes.colortex6 = mRdC6.Get(); postRes.colortex7 = mRdC7.Get(); }
    float frameTimeSec = 0.0f;
    core::VanillaRTSettings postSettings{};
    int eyeMedium = 0;
    float ba[28]{};
    if (finalPostReady) {
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        frameTimeSec = (mQpcFreq.QuadPart > 0)
            ? static_cast<float>(static_cast<double>(nowQpc.QuadPart - g_PostStartQpc.QuadPart) / static_cast<double>(mQpcFreq.QuadPart))
            : 0.0f;
        postSettings = core::SettingsStore::Instance().Snapshot();
        eyeMedium = core::SettingsStore::Instance().EyeMedium();
        GetLiveBiomeAtmosphere(ba);
    }

    if (!hasForwardSplice && hasTranslucentSplice && mGlassCompositeCb && mRdOpaqueDepthCopy && mRdC7) {
        // w48: Run CSGlassComposite BEFORE Stage D FinalPost and mainList->Close() when F1 hides forward pass
        D3D12_RESOURCE_BARRIER opqSrv{}; opqSrv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        opqSrv.Transition.pResource = mRdOpaqueDepthCopy.Get(); opqSrv.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        opqSrv.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST; opqSrv.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        mainList->ResourceBarrier(1u, &opqSrv);
        abi::ArkeFrameResources glassRes = execRes; glassRes.colortex5 = hdrTarget; glassRes.colortex7 = mRdC7.Get(); glassRes.depthtex0 = targets.translucentDepth;
        mGlassCompositeCb(mainList, glassRes, execRes.colortex1, mRdOpaqueDepthCopy.Get(), nullptr);
        D3D12_RESOURCE_BARRIER pG[2]{};
        pG[0].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; pG[0].UAV.pResource = hdrTarget;
        pG[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; pG[1].Transition.pResource = mRdOpaqueDepthCopy.Get();
        pG[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; pG[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        pG[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        mainList->ResourceBarrier(2u, pG);
    }
    if (!hasForwardSplice && finalPostReady) {
        g_FinalPostPass.Dispatch(
            mainList, postRes, execRes.colortex0, true, camSnap, postSettings, eyeMedium, frameTimeSec,
            ba[26], ba[27], mStateTracker->SpecAlbedoResource()
        );
    }

    mStateTracker->AdvanceRenderDragonPingPong();
    if (doTs && !hasForwardSplice) {
        mainList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 12u);
        mainList->ResolveQueryData(
            mTimestampHeap.Get(),
            D3D12_QUERY_TYPE_TIMESTAMP,
            tsBase,
            kQueriesPerSlot,
            mTimestampReadback.Get(),
            static_cast<UINT64>(tsBase) * sizeof(uint64_t)
        );
    }
    if (FAILED(mainList->Close())) {
        WriteCalibrationLine("[RD_SPLICE] ERROR: mainList->Close() failed");
        return false;
    }
    if (hasForwardSplice) {
        // 5a. listCPre (before fwdBegIdx): Blit mHdrTarget (RGBA16F) -> deferredHdr (R11G11B10F)
        const D3D12_RESOURCE_STATES fwdPreState = static_cast<D3D12_RESOURCE_STATES>(targets.forwardBeginBeforeState);
        if (!finalPostReady ||
            !g_FinalPostPass.BlitHdrToRenderTarget(listCPre, targets.deferredHdr, fwdPreState, targets.width, targets.height)) {
            WriteCalibrationLine("[RD_SPLICE] ERROR: BlitHdrToRenderTarget failed");
            return false;
        }
        if (FAILED(listCPre->Close())) {
            WriteCalibrationLine("[RD_SPLICE] ERROR: listCPre->Close() failed");
            return false;
        }

        // 5b. listC (after fwdEndIdx): Run Stage D FinalPost reading deferredHdr (with blended glass/portals) -> mRdOutputLdr
        const D3D12_RESOURCE_STATES fwdPostState = static_cast<D3D12_RESOURCE_STATES>(targets.forwardEndAfterState);
        const bool needHdrStateFix = ((fwdPostState & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0);
        ID3D12Resource* handDepthRes = nullptr;
        if (targets.handDepth != nullptr) {
            const D3D12_RESOURCE_DESC hdd = targets.handDepth->GetDesc();
            if (hdd.Width == targets.width && hdd.Height == targets.height) { handDepthRes = targets.handDepth; }
        }
        D3D12_RESOURCE_BARRIER prePost[4]{};
        uint32_t prePostCount = 0u;
        if (needHdrStateFix) {
            prePost[prePostCount].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            prePost[prePostCount].Transition.pResource   = targets.deferredHdr;
            prePost[prePostCount].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            prePost[prePostCount].Transition.StateBefore = fwdPostState;
            prePost[prePostCount].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            ++prePostCount;
        }
        if (handDepthRes != nullptr) {
            prePost[prePostCount].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            prePost[prePostCount].Transition.pResource   = handDepthRes;
            prePost[prePostCount].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            prePost[prePostCount].Transition.StateBefore = D3D12_RESOURCE_STATE_DEPTH_WRITE;
            prePost[prePostCount].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            ++prePostCount;
        }
        if (prePostCount > 0u) { listC->ResourceBarrier(prePostCount, prePost); }
        if (hasTranslucentSplice && mGlassCompositeCb && mRdOpaqueDepthCopy && mRdC7) {
            D3D12_RESOURCE_BARRIER opqSrv{}; opqSrv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            opqSrv.Transition.pResource = mRdOpaqueDepthCopy.Get(); opqSrv.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            opqSrv.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST; opqSrv.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            listC->ResourceBarrier(1u, &opqSrv);
            abi::ArkeFrameResources glassRes = execRes; glassRes.colortex5 = hdrTarget; glassRes.colortex7 = mRdC7.Get(); glassRes.depthtex0 = targets.translucentDepth;
            mGlassCompositeCb(listC, glassRes, targets.deferredHdr, mRdOpaqueDepthCopy.Get(), handDepthRes);
            D3D12_RESOURCE_BARRIER pG[2]{};
            pG[0].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; pG[0].UAV.pResource = hdrTarget;
            pG[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; pG[1].Transition.pResource = mRdOpaqueDepthCopy.Get();
            pG[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; pG[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            pG[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            listC->ResourceBarrier(2u, pG);
        }
        const uint32_t c67Beg = prePostCount;
        prePost[prePostCount].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        prePost[prePostCount].Transition.pResource   = mRdC6.Get();
        prePost[prePostCount].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        prePost[prePostCount].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        prePost[prePostCount].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        ++prePostCount;
        prePost[prePostCount].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        prePost[prePostCount].Transition.pResource   = mRdC7.Get();
        prePost[prePostCount].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        prePost[prePostCount].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        prePost[prePostCount].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        ++prePostCount;
        listC->ResourceBarrier(prePostCount - c67Beg, prePost + c67Beg);

        if (finalPostReady) {
            g_FinalPostPass.Dispatch(
                listC, postRes, execRes.colortex0, true, camSnap, postSettings, eyeMedium, frameTimeSec,
                ba[26], ba[27], mStateTracker->SpecAlbedoResource(), targets.deferredHdr, handDepthRes
            );
        }

        for (uint32_t bi = 0u; bi < prePostCount; ++bi) {
            std::swap(prePost[bi].Transition.StateBefore, prePost[bi].Transition.StateAfter);
        }
        listC->ResourceBarrier(prePostCount, prePost);
        if (doTs) {
            listC->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 12u);
            listC->ResolveQueryData(
                mTimestampHeap.Get(),
                D3D12_QUERY_TYPE_TIMESTAMP,
                tsBase,
                kQueriesPerSlot,
                mTimestampReadback.Get(),
                static_cast<UINT64>(tsBase) * sizeof(uint64_t)
            );
        }

        if (FAILED(listC->Close())) {
            WriteCalibrationLine("[RD_SPLICE] ERROR: listC->Close() failed");
            return false;
        }
    }

    // 6. listB: Copy mRdOutputLdr -> Mojang preHudLdr before HUD pass
    const D3D12_RESOURCE_STATES preHudSrvState =
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
        D3D12_RESOURCE_STATE_COPY_SOURCE;
    D3D12_RESOURCE_BARRIER preCopy[2]{};
    preCopy[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    preCopy[0].Transition.pResource   = targets.preHudLdr;
    preCopy[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    preCopy[0].Transition.StateBefore = preHudSrvState;
    preCopy[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
    preCopy[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    preCopy[1].Transition.pResource   = mRdOutputLdr.Get();
    preCopy[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    preCopy[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    preCopy[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
    listB->ResourceBarrier(2u, preCopy);

    listB->CopyResource(targets.preHudLdr, mRdOutputLdr.Get());

    std::swap(preCopy[0].Transition.StateBefore, preCopy[0].Transition.StateAfter);
    std::swap(preCopy[1].Transition.StateBefore, preCopy[1].Transition.StateAfter);
    listB->ResourceBarrier(2u, preCopy);

    if (FAILED(listB->Close())) {
        WriteCalibrationLine("[RD_SPLICE] ERROR: listB->Close() failed");
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mMutex);
        mFrameRes.renderWidth  = scaledW;
        mFrameRes.renderHeight = scaledH;
        mFrameRes.outputWidth  = targets.width;
        mFrameRes.outputHeight = targets.height;
        g_LoggedRenderW        = scaledW;
        g_LoggedRenderH        = scaledH;
        mLastDlssOk            = dlssOk;
        mCamera.CommitExecutedFrame();
        LARGE_INTEGER rdCpuEnd{}; QueryPerformanceCounter(&rdCpuEnd);
        if (mQpcFreq.QuadPart > 0) {
            const double totalRecMs = (static_cast<double>(rdCpuEnd.QuadPart - rdCpuStart.QuadPart) * 1000.0) / static_cast<double>(mQpcFreq.QuadPart);
            mLastCpuPreDxrMs = rdPreDxrMs;
            mLastCpuDxrMs    = (totalRecMs > rdPreDxrMs) ? (totalRecMs - rdPreDxrMs) : 0.0;
        }
        mResetDlssHistory      = false;
        if (doTs) {
            mTsSlotExecuted[tsSlot] = true;
            mTsSlotHasFinal[tsSlot] = false;
            mTsSlotFrameIdx[tsSlot] = frameIdx;
            mActiveTsSlot           = tsSlot;
            mActiveTsCmdList        = mainList;
            mActiveTsFrameValid     = true;
        }
        if (!mRdSpliceLogged) {
            mRdSpliceLogged = true;
            char sb[224]{};
            std::snprintf(
                sb, sizeof(sb),
                "[RD_SPLICE] Active! render=%ux%u out=%ux%u dlssOk=%d",
                scaledW, scaledH, targets.width, targets.height, dlssOk ? 1 : 0
            );
            WriteCalibrationLine(sb);
        }
    }
    return true;
}

void D3D12ArkeHook::ExecuteLightingAndDLSSRR(ID3D12GraphicsCommandList* cmdList) {
    if (cmdList == nullptr || mStateTracker == nullptr || mStreamline == nullptr || mDevice == nullptr) {
        return;
    }

    LARGE_INTEGER dxrQpcStart{};
    QueryPerformanceCounter(&dxrQpcStart);

    abi::ArkeFrameResources      res{};
    TrackedArkeStates            trackedStates{};
    camera::CameraHistoryTracker camSnap{};
    ID3D12Resource*              tlas         = nullptr;
    camera::JitterSample         jitter{};
    uint32_t                     frameIdx     = 0u;
    bool                         resetHist    = false;
    bool                         logOnce      = false;
    bool                         doCaptureHdr = false;
    bool                         logSkip      = false;

    Microsoft::WRL::ComPtr<ID3D12Resource> keepC0, keepC1, keepC2, keepC3, keepC4, keepC5, keepC6, keepC7, keepD0, keepOpqD;
    bool hasOpaqueDepth = false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (g_ReloadCooldownFrames > 0u) {
            --g_ReloadCooldownFrames;
            return;
        }
        res = mFrameRes;
        if (!res.IsComplete() ||
            res.renderWidth < 64u || res.renderHeight < 64u ||
            res.outputWidth < 64u || res.outputHeight < 64u ||
            res.colortex0 == res.colortex5 ||
            res.colortex0 == res.colortex3 ||
            res.colortex3 == res.colortex5) {
            return;
        }
        ++mTriggerCount;
        keepC0 = res.colortex0;
        keepC1 = res.colortex1;
        keepC2 = res.colortex2;
        keepC3 = res.colortex3;
        keepC4 = res.colortex4;
        keepC5 = res.colortex5;
        keepC6 = res.colortex6;
        keepC7 = res.colortex7;
        keepD0 = res.depthtex0;
        hasOpaqueDepth = (mOpaqueDepthCopiedThisFrame && mOpaqueDepthTex != nullptr);
        if (hasOpaqueDepth) keepOpqD = mOpaqueDepthTex;

        auto stateOf = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES fallback) noexcept {
            auto it = mTrackedResourceStates.find(r);
            return (it != mTrackedResourceStates.end()) ? it->second : fallback;
        };
        trackedStates.colortex0 = stateOf(res.colortex0, D3D12_RESOURCE_STATE_RENDER_TARGET);
        trackedStates.colortex1 = stateOf(res.colortex1, D3D12_RESOURCE_STATE_RENDER_TARGET);
        trackedStates.colortex2 = stateOf(res.colortex2, D3D12_RESOURCE_STATE_RENDER_TARGET);
        trackedStates.colortex3 = stateOf(res.colortex3, D3D12_RESOURCE_STATE_RENDER_TARGET);
        trackedStates.colortex4 = stateOf(res.colortex4, D3D12_RESOURCE_STATE_RENDER_TARGET);
        trackedStates.colortex5 = stateOf(res.colortex5, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        trackedStates.colortex6 = stateOf(res.colortex6, D3D12_RESOURCE_STATE_RENDER_TARGET);
        trackedStates.colortex7 = stateOf(res.colortex7, D3D12_RESOURCE_STATE_RENDER_TARGET);
        trackedStates.depthtex0 = stateOf(res.depthtex0, D3D12_RESOURCE_STATE_DEPTH_WRITE);

        camSnap      = g_HasLatchedGbufferCamera ? g_LatchedGbufferCamera : mCamera;
        tlas         = mTlasResource;
        jitter       = mCurrJitter;
        frameIdx     = mFrameIndex;
        resetHist    = mResetDlssHistory;
        doCaptureHdr = (mCaptureActive && mCaptureDumpHdr && mCaptureWrittenCount < 2u);
        logOnce      = !mCalibExecLogged;
        if (logOnce) {
            mCalibExecLogged = true;
        }
        logSkip = (mSkipLogCount < 8u);
    }

    const D3D12_RESOURCE_DESC descC0 = res.colortex0->GetDesc();
    const D3D12_RESOURCE_DESC descC1 = res.colortex1->GetDesc();
    const D3D12_RESOURCE_DESC descC2 = res.colortex2->GetDesc();
    const D3D12_RESOURCE_DESC descC3 = res.colortex3->GetDesc();
    const D3D12_RESOURCE_DESC descC4 = res.colortex4->GetDesc();
    const D3D12_RESOURCE_DESC descC5 = res.colortex5->GetDesc();
    const D3D12_RESOURCE_DESC descD0 = res.depthtex0->GetDesc();
    const bool dimsMatch =
        (descC0.Width == res.renderWidth && descC0.Height == res.renderHeight) &&
        (descC1.Width == res.renderWidth && descC1.Height == res.renderHeight) &&
        (descC2.Width == res.renderWidth && descC2.Height == res.renderHeight) &&
        (descC3.Width == res.renderWidth && descC3.Height == res.renderHeight) &&
        (descC4.Width == res.renderWidth && descC4.Height == res.renderHeight) &&
        (descD0.Width == res.renderWidth && descD0.Height == res.renderHeight) &&
        (descC5.Width == res.outputWidth && descC5.Height == res.outputHeight);
    if (!dimsMatch) {
        if (logSkip) {
            std::lock_guard<std::mutex> lock(mMutex);
            ++mSkipLogCount;
            char sb[256]{};
            std::snprintf(
                sb, sizeof(sb),
                "[EXEC_SKIP_DIMS] render=%ux%u out=%ux%u c0=%llux%u c5=%llux%u",
                res.renderWidth, res.renderHeight, res.outputWidth, res.outputHeight,
                static_cast<unsigned long long>(descC0.Width), descC0.Height,
                static_cast<unsigned long long>(descC5.Width), descC5.Height
            );
            WriteCalibrationLine(sb);
        }
        return;
    }

    const bool c0HasUav = (descC0.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0;
    const bool c5HasUav = (descC5.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0;
    if (!c0HasUav || !c5HasUav) {
        if (logSkip) {
            std::lock_guard<std::mutex> lock(mMutex);
            ++mSkipLogCount;
            char skipBuf[512]{};
            std::snprintf(
                skipBuf, sizeof(skipBuf),
                "[EXEC_SKIP] missing UAV flag c0=%p(fmt=%u,flags=0x%X,uav=%d) "
                "c5=%p(fmt=%u,flags=0x%X,uav=%d) c1=%p c2=%p c3=%p c4=%p d0=%p",
                static_cast<void*>(res.colortex0), static_cast<unsigned>(descC0.Format),
                static_cast<unsigned>(descC0.Flags), c0HasUav ? 1 : 0,
                static_cast<void*>(res.colortex5), static_cast<unsigned>(descC5.Format),
                static_cast<unsigned>(descC5.Flags), c5HasUav ? 1 : 0,
                static_cast<void*>(res.colortex1), static_cast<void*>(res.colortex2),
                static_cast<void*>(res.colortex3), static_cast<void*>(res.colortex4),
                static_cast<void*>(res.depthtex0)
            );
            WriteCalibrationLine(skipBuf);
        }
        return;
    }

    ScopedInternalGuard guard;

    uint32_t scaledW = res.renderWidth;
    uint32_t scaledH = res.renderHeight;
    const sl::DLSSMode activeMode = mStreamline ? mStreamline->QualityMode() : sl::DLSSMode::eDLAA;
    if (mStreamline != nullptr && mStreamline->IsDLSSRRSupported() && activeMode != sl::DLSSMode::eDLAA) {
        static uint32_t     sOptOutW = 0u, sOptOutH = 0u, sOptScaledW = 0u, sOptScaledH = 0u;
        static sl::DLSSMode sOptMode = sl::DLSSMode::eCount;
        if (sOptOutW != res.outputWidth || sOptOutH != res.outputHeight || sOptMode != activeMode) {
            uint32_t qW = res.renderWidth, qH = res.renderHeight;
            mStreamline->QueryOptimalSettings(res.outputWidth, res.outputHeight, qW, qH);
            sOptOutW    = res.outputWidth;
            sOptOutH    = res.outputHeight;
            sOptMode    = activeMode;
            sOptScaledW = qW;
            sOptScaledH = qH;
        }
        scaledW = std::clamp(sOptScaledW & ~1u, 16u, res.renderWidth);
        scaledH = std::clamp(sOptScaledH & ~1u, 16u, res.renderHeight);
    }

    // P3: M3a Texel Cache + DLSS SR (off | dlaa | quality | balanced; default dlaa)
    const bool srOff = !GetLiveTuning().enableDlssRr || (activeMode == sl::DLSSMode::eOff);
    bool useScaled =
        !srOff &&
        (activeMode != sl::DLSSMode::eDLAA) &&
        (scaledW < res.renderWidth || scaledH < res.renderHeight) &&
        mStreamline != nullptr && mStreamline->IsDLSSRRSupported();
    if (useScaled) {
        if (!mStateTracker->EnsureScaledResources(mDevice, scaledW, scaledH) ||
            !g_DownsamplePass.Initialize(mDevice)) {
            useScaled = false;
        }
    }

    abi::ArkeFrameResources opaqueRes = res;
    if (hasOpaqueDepth && keepOpqD) { opaqueRes.depthtex0 = keepOpqD.Get(); }
    abi::ArkeFrameResources execRes = opaqueRes;
    if (useScaled) {
        execRes.colortex0    = mStateTracker->ScaledColor0();
        execRes.colortex1    = mStateTracker->ScaledColor1();
        execRes.colortex2    = mStateTracker->ScaledColor2();
        execRes.colortex3    = mStateTracker->ScaledColor3();
        execRes.colortex4    = mStateTracker->ScaledColor4();
        execRes.depthtex0    = mStateTracker->ScaledDepth();
        execRes.renderWidth  = scaledW;
        execRes.renderHeight = scaledH;
    }

    if (activeMode != g_LoggedDlssMode ||
        execRes.renderWidth != g_LoggedRenderW ||
        execRes.renderHeight != g_LoggedRenderH) {
        g_LoggedDlssMode = activeMode;
        g_LoggedRenderW  = execRes.renderWidth;
        g_LoggedRenderH  = execRes.renderHeight;
        char modeBuf[192]{};
        std::snprintf(
            modeBuf, sizeof(modeBuf),
            "[DLSS_MODE] mode=%s scaled=%d render=%ux%u out=%ux%u",
            DlssModeName(activeMode), useScaled ? 1 : 0,
            execRes.renderWidth, execRes.renderHeight,
            execRes.outputWidth, execRes.outputHeight
        );
        WriteCalibrationLine(modeBuf);
    }

    if (!mStateTracker->EnsureAuxiliaryResources(mDevice, execRes.renderWidth, execRes.renderHeight)) {
        return;
    }

    EnsureTimestampResources();
    if (doCaptureHdr) {
        if (!EnsureCaptureResources(res.colortex5->GetDesc(), execRes.colortex0, res.colortex5, true)) {
            doCaptureHdr = false;
        }
    }

    const bool     doTs   = (mTimestampHeap != nullptr && mTimestampReadback != nullptr && mGpuTimestampFreq > 0ull);
    const uint32_t tsSlot = mTimestampWriteIdx % kTimestampRingSlots;
    const uint32_t tsBase = tsSlot * kQueriesPerSlot;

    if (doTs) {
        cmdList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 0u);
    }

    // Pre-DXR: Build budgeted pending BLASes and per-frame TLAS before Barrier Set 1
    uint32_t activeTlas    = 0u;
    uint32_t activeEmit    = 0u;
    double   cpuPreDxrMs   = 0.0;
    if (mPreDxrCb) {
        LARGE_INTEGER preQpc0{}, preQpc1{}, qpcFreq{};
        QueryPerformanceFrequency(&qpcFreq);
        QueryPerformanceCounter(&preQpc0);
        mPreDxrCb(cmdList, camSnap);
        QueryPerformanceCounter(&preQpc1);
        if (qpcFreq.QuadPart > 0) {
            cpuPreDxrMs =
                static_cast<double>(preQpc1.QuadPart - preQpc0.QuadPart) * 1000.0 /
                static_cast<double>(qpcFreq.QuadPart);
        }
        std::lock_guard<std::mutex> lock(mMutex);
        tlas       = mTlasResource;
        activeTlas = mActiveTlasInstances;
        activeEmit = mActiveEmissiveCount;
    }

    if (doTs) {
        cmdList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 1u);
    }

    // Barrier Set 1: G-Buffer outputs -> Downsample / DXR RayQuery inputs/outputs (+ TLAS UAV barrier)
    mStateTracker->TransitionPreDXR(cmdList, res, trackedStates, tlas, useScaled);

    if (useScaled) {
        const auto liveTuning = GetLiveTuning();
        std::vector<abi::EntityMotionBox> entSnap;
        if (liveTuning.entityMotionVectors) {
            std::lock_guard<std::mutex> elk(g_EntityMotionMutex);
            entSnap = g_EntityMotionBoxes;
        }
        g_DownsamplePass.Dispatch(
            cmdList, opaqueRes, *mStateTracker, camSnap,
            entSnap.empty() ? nullptr : entSnap.data(),
            static_cast<uint32_t>(entSnap.size()),
            liveTuning.entityMotionVectors,
            res.renderWidth, res.renderHeight,
            execRes.renderWidth, execRes.renderHeight
        );
        mStateTracker->TransitionPostDownsample(cmdList);
    }
    if (doTs) {
        cmdList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 2u);
    }

    // Stage B: RayQuery cs_6_5 compute pass (at internal DLSS render resolution)
    if (mRayQueryCb) {
        mRayQueryCb(
            cmdList, execRes, *mStateTracker, camSnap, jitter, frameIdx,
            doTs ? mTimestampHeap.Get() : nullptr, tsBase
        );
    } else if (doTs) {
        for (uint32_t qi = 3u; qi <= 9u; ++qi) {
            cmdList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + qi);
        }
    }

    // Barrier Set 2: UAVs -> NON_PIXEL_SHADER_RESOURCE, colortex5 -> UNORDERED_ACCESS
    mStateTracker->TransitionPreDLSSRR(cmdList, execRes);

    if (doCaptureHdr && mHdrReadbackC0) {
        RecordHdrTapCopy(
            cmdList, execRes.colortex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            mHdrReadbackC0.Get(), mHdrFootprintC0
        );
    }

    // Zero-copy HDR target owned by FinalPostPass (DLSS-RR + CSTranslucent render directly into it)
    ID3D12Resource* hdrTarget = g_FinalPostPass.PrepareHdrTarget(mDevice, res.outputWidth, res.outputHeight);
    const bool      useZeroCopyHdr = (hdrTarget != nullptr);
    abi::ArkeFrameResources dlssExecRes = execRes;
    abi::ArkeFrameResources transRes    = res;
    if (useZeroCopyHdr) {
        dlssExecRes.colortex5 = hdrTarget;
        transRes.colortex5    = hdrTarget;
    }

    // Stage C: P3 DLSS-RR (or bypass CopyResource when SR_MODE=off)
    const bool dlssOk = srOff ? false : mStreamline->Evaluate(
        cmdList,
        dlssExecRes,
        mStateTracker->RoughnessResource(),
        mStateTracker->SpecHitDistResource(),
        mStateTracker->SpecAlbedoResource(),
        camSnap,
        jitter,
        frameIdx,
        resetHist
    );

    if (!dlssOk && execRes.renderWidth == execRes.outputWidth && execRes.renderHeight == execRes.outputHeight) {
        ID3D12Resource* dstHdr = useZeroCopyHdr ? hdrTarget : res.colortex5;
        D3D12_RESOURCE_BARRIER toCopy[2]{};
        toCopy[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toCopy[0].Transition.pResource   = res.colortex0;
        toCopy[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        toCopy[0].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        toCopy[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
        toCopy[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toCopy[1].Transition.pResource   = dstHdr;
        toCopy[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        toCopy[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        toCopy[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
        cmdList->ResourceBarrier(2u, toCopy);

        cmdList->CopyResource(dstHdr, res.colortex0);

        D3D12_RESOURCE_BARRIER fromCopy[2] = { toCopy[0], toCopy[1] };
        std::swap(fromCopy[0].Transition.StateBefore, fromCopy[0].Transition.StateAfter);
        std::swap(fromCopy[1].Transition.StateBefore, fromCopy[1].Transition.StateAfter);
        cmdList->ResourceBarrier(2u, fromCopy);
    }

    if (doTs) {
        cmdList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 10u);
    }

    // Stage C2: Native-res Revox translucent glass & water composite onto HDR target
    if (mTranslucentCb && res.colortex6 != nullptr && res.colortex7 != nullptr) {
        D3D12_RESOURCE_BARRIER uavC5{};
        uavC5.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uavC5.UAV.pResource = transRes.colortex5;
        cmdList->ResourceBarrier(1u, &uavC5);
        mTranslucentCb(cmdList, transRes, opaqueRes.depthtex0);
    }

    if (doTs) {
        cmdList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 11u);
    }

    // Stage D (Phase 1 Native HLSL Post-Processing): 1/4-res Dual-Kawase bloom + CSFinalPost -> colortex5
    if (g_FinalPostPass.Initialize(mDevice)) {
        if (!useZeroCopyHdr) {
            D3D12_RESOURCE_BARRIER uavC5Post{};
            uavC5Post.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uavC5Post.UAV.pResource = res.colortex5;
            cmdList->ResourceBarrier(1u, &uavC5Post);
        }

        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        const float frameTimeSec = (mQpcFreq.QuadPart > 0)
            ? static_cast<float>(static_cast<double>(nowQpc.QuadPart - g_PostStartQpc.QuadPart) / static_cast<double>(mQpcFreq.QuadPart))
            : 0.0f;

        const core::VanillaRTSettings postSettings = core::SettingsStore::Instance().Snapshot();
        const int eyeMedium = core::SettingsStore::Instance().EyeMedium();
        float ba[28]{};
        GetLiveBiomeAtmosphere(ba);
        g_FinalPostPass.Dispatch(
            cmdList, res, execRes.colortex0, useZeroCopyHdr, camSnap, postSettings, eyeMedium, frameTimeSec,
            ba[26], ba[27], mStateTracker->SpecAlbedoResource()
        );
    }

    // Barrier Set 3: colortex5 -> PIXEL_SHADER_RESOURCE (or saved SRV state) and restore Arke G-buffers
    mStateTracker->TransitionPreFinal(cmdList, res);

    if (doTs) {
        cmdList->EndQuery(mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 12u);
        cmdList->ResolveQueryData(
            mTimestampHeap.Get(),
            D3D12_QUERY_TYPE_TIMESTAMP,
            tsBase,
            13u,
            mTimestampReadback.Get(),
            static_cast<UINT64>(tsBase) * sizeof(uint64_t)
        );
    }

    const D3D12_RESOURCE_STATES srvMask =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const D3D12_RESOURCE_STATES colortex5After =
        ((trackedStates.colortex5 & srvMask) != 0)
            ? trackedStates.colortex5
            : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    if (doCaptureHdr && mHdrReadbackC5) {
        RecordHdrTapCopy(
            cmdList, res.colortex5, colortex5After,
            mHdrReadbackC5.Get(), mHdrFootprintC5
        );
        mHdrCopiedThisFrame = true;
    }

    LARGE_INTEGER dxrQpcEnd{}, dxrQpcFreq{};
    QueryPerformanceFrequency(&dxrQpcFreq);
    QueryPerformanceCounter(&dxrQpcEnd);
    const double cpuDxrMs =
        (dxrQpcFreq.QuadPart > 0)
            ? (static_cast<double>(dxrQpcEnd.QuadPart - dxrQpcStart.QuadPart) * 1000.0 /
               static_cast<double>(dxrQpcFreq.QuadPart))
            : 0.0;

    bool logFirstTlas = false;
    bool logDlssFail  = false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mLastCpuPreDxrMs = cpuPreDxrMs;
        mLastCpuDxrMs    = cpuDxrMs;
        mCamera.CommitExecutedFrame();
        mResetDlssHistory = false;
        mLastDlssOk       = dlssOk;
        if (!dlssOk && mDlssFailLogCount < 8u) {
            ++mDlssFailLogCount;
            logDlssFail = true;
        }
        if (activeTlas > 0u && !mCalibTlasLogged) {
            mCalibTlasLogged = true;
            logFirstTlas     = true;
        }
        mTrackedResourceStates[res.colortex5] = colortex5After;
        if (doTs) {
            mTsSlotExecuted[tsSlot] = true;
            mTsSlotHasFinal[tsSlot] = false;
            mTsSlotFrameIdx[tsSlot] = frameIdx;
            mActiveTsSlot           = tsSlot;
            mActiveTsCmdList        = cmdList;
            mActiveTsFrameValid     = true;
        }
    }

    if (logDlssFail) {
        char fbBuf[256]{};
        std::snprintf(
            fbBuf, sizeof(fbBuf),
            "[DLSS_FALLBACK] frame=%u step=%s slRes=%d",
            frameIdx, mStreamline->LastErrorStep(), mStreamline->LastSlResult()
        );
        WriteCalibrationLine(fbBuf);
    }

    if (logFirstTlas) {
        char tlasBuf[256]{};
        std::snprintf(
            tlasBuf, sizeof(tlasBuf),
            "[EXEC_TLAS] frame=%u tlas=%u emit=%u dlssOk=%d slStep=%s slRes=%d",
            frameIdx,
            activeTlas,
            activeEmit,
            dlssOk ? 1 : 0,
            mStreamline->LastErrorStep(),
            mStreamline->LastSlResult()
        );
        WriteCalibrationLine(tlasBuf);
    }

    if (logOnce) {
        char execBuf[768]{};
        std::snprintf(
            execBuf, sizeof(execBuf),
            "[EXEC] tid=%lu render=%ux%u out=%ux%u dlssOk=%d slStep=%s slRes=%d "
            "c0=%p(0x%X) c1=%p(0x%X) c2=%p(0x%X) c3=%p(0x%X) c4=%p(0x%X) c5=%p(0x%X) d0=%p(0x%X)",
            static_cast<unsigned long>(GetCurrentThreadId()),
            res.renderWidth, res.renderHeight, res.outputWidth, res.outputHeight, dlssOk ? 1 : 0,
            mStreamline->LastErrorStep(), mStreamline->LastSlResult(),
            static_cast<void*>(res.colortex0), static_cast<unsigned>(trackedStates.colortex0),
            static_cast<void*>(res.colortex1), static_cast<unsigned>(trackedStates.colortex1),
            static_cast<void*>(res.colortex2), static_cast<unsigned>(trackedStates.colortex2),
            static_cast<void*>(res.colortex3), static_cast<unsigned>(trackedStates.colortex3),
            static_cast<void*>(res.colortex4), static_cast<unsigned>(trackedStates.colortex4),
            static_cast<void*>(res.colortex5), static_cast<unsigned>(trackedStates.colortex5),
            static_cast<void*>(res.depthtex0), static_cast<unsigned>(trackedStates.depthtex0)
        );
        WriteCalibrationLine(execBuf);
    }
}

void D3D12ArkeHook::ReleaseProfilerAndCaptureResources() noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    mCaptureActive        = false;
    mCaptureDumpHdr       = false;
    mHdrCopiedThisFrame   = false;
    mBenchActive          = false;
    mActiveTsFrameValid   = false;
    mActiveTsCmdList      = nullptr;
    for (uint32_t i = 0u; i < kTimestampRingSlots; ++i) {
        mTsSlotExecuted[i] = false;
        mTsSlotHasFinal[i] = false;
    }

    mTimestampHeap.Reset();
    mTimestampReadback.Reset();
    mGpuTimestampFreq = 0ull;

    mCaptureCmdList.Reset();
    mCaptureAllocator.Reset();
    mCaptureFence.Reset();
    if (mCaptureFenceEvent != nullptr) {
        CloseHandle(mCaptureFenceEvent);
        mCaptureFenceEvent = nullptr;
    }
    mCaptureReadback.Reset();
    mCaptureReadbackBytes = 0ull;
    mHdrReadbackC0.Reset();
    mHdrBytesC0 = 0ull;
    mHdrReadbackC5.Reset();
    mHdrBytesC5 = 0ull;
}

bool D3D12ArkeHook::EnsureTimestampResources() noexcept {
    if (mTimestampHeap && mTimestampReadback && mGpuTimestampFreq > 0ull) {
        return true;
    }
    if (mDevice == nullptr || mCommandQueue == nullptr) {
        return false;
    }

    UINT64 freq = 0ull;
    if (FAILED(mCommandQueue->GetTimestampFrequency(&freq)) || freq == 0ull) {
        return false;
    }

    D3D12_QUERY_HEAP_DESC qhDesc{};
    qhDesc.Type     = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qhDesc.Count    = kTimestampRingSlots * kQueriesPerSlot;
    qhDesc.NodeMask = 0u;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap;
    if (FAILED(mDevice->CreateQueryHeap(&qhDesc, IID_PPV_ARGS(&heap)))) {
        return false;
    }

    D3D12_HEAP_PROPERTIES rbHeap{};
    rbHeap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rbDesc{};
    rbDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    rbDesc.Width            = static_cast<UINT64>(kTimestampRingSlots * kQueriesPerSlot) * sizeof(uint64_t);
    rbDesc.Height           = 1u;
    rbDesc.DepthOrArraySize = 1u;
    rbDesc.MipLevels        = 1u;
    rbDesc.SampleDesc.Count = 1u;
    rbDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    Microsoft::WRL::ComPtr<ID3D12Resource> rbBuf;
    if (FAILED(mDevice->CreateCommittedResource(
            &rbHeap, D3D12_HEAP_FLAG_NONE, &rbDesc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rbBuf)))) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mMutex);
    mGpuTimestampFreq  = freq;
    mTimestampHeap     = std::move(heap);
    mTimestampReadback = std::move(rbBuf);
    return true;
}

bool D3D12ArkeHook::EnsureCaptureResources(
    const D3D12_RESOURCE_DESC& bbDesc,
    ID3D12Resource*            c0Res,
    ID3D12Resource*            c5Res,
    bool                       needHdr
) noexcept {
    if (mDevice == nullptr || mCommandQueue == nullptr) {
        return false;
    }

    if (!mCaptureAllocator) {
        if (FAILED(mDevice->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&mCaptureAllocator)))) {
            return false;
        }
    }
    if (!mCaptureCmdList) {
        if (FAILED(mDevice->CreateCommandList(
                0u, D3D12_COMMAND_LIST_TYPE_DIRECT, mCaptureAllocator.Get(),
                nullptr, IID_PPV_ARGS(&mCaptureCmdList)))) {
            return false;
        }
        mCaptureCmdList->Close();
    }
    if (!mCaptureFence) {
        if (FAILED(mDevice->CreateFence(0ull, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&mCaptureFence)))) {
            return false;
        }
        mCaptureFenceVal = 0ull;
    }
    if (mCaptureFenceEvent == nullptr) {
        mCaptureFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (mCaptureFenceEvent == nullptr) {
            return false;
        }
    }

    auto makeReadback = [&](
        ID3D12Resource*                         srcRes,
        const D3D12_RESOURCE_DESC&              srcDesc,
        Microsoft::WRL::ComPtr<ID3D12Resource>& outBuf,
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT&     outFootprint,
        uint64_t&                               outBytes
    ) noexcept -> bool {
        (void)srcRes;
        UINT64 totalBytes = 0ull;
        mDevice->GetCopyableFootprints(&srcDesc, 0u, 1u, 0ull, &outFootprint, nullptr, nullptr, &totalBytes);
        if (totalBytes == 0ull) {
            return false;
        }
        if (outBuf && outBytes >= totalBytes) {
            return true;
        }
        D3D12_HEAP_PROPERTIES rbHeap{};
        rbHeap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rbDesc{};
        rbDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        rbDesc.Width            = totalBytes;
        rbDesc.Height           = 1u;
        rbDesc.DepthOrArraySize = 1u;
        rbDesc.MipLevels        = 1u;
        rbDesc.SampleDesc.Count = 1u;
        rbDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(mDevice->CreateCommittedResource(
                &rbHeap, D3D12_HEAP_FLAG_NONE, &rbDesc,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                IID_PPV_ARGS(outBuf.ReleaseAndGetAddressOf())))) {
            outBytes = 0ull;
            return false;
        }
        outBytes = totalBytes;
        return true;
    };

    if (!needHdr) {
        return makeReadback(nullptr, bbDesc, mCaptureReadback, mCaptureFootprint, mCaptureReadbackBytes);
    }

    bool ok = true;
    if (c0Res != nullptr) {
        ok &= makeReadback(c0Res, c0Res->GetDesc(), mHdrReadbackC0, mHdrFootprintC0, mHdrBytesC0);
    }
    if (c5Res != nullptr) {
        ok &= makeReadback(c5Res, c5Res->GetDesc(), mHdrReadbackC5, mHdrFootprintC5, mHdrBytesC5);
    }
    return ok;
}

void D3D12ArkeHook::RecordHdrTapCopy(
    ID3D12GraphicsCommandList*                cmdList,
    ID3D12Resource*                           srcRes,
    D3D12_RESOURCE_STATES                     currentState,
    ID3D12Resource*                           readbackBuf,
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint
) noexcept {
    if (cmdList == nullptr || srcRes == nullptr || readbackBuf == nullptr || footprint.Footprint.Width == 0u) {
        return;
    }
    D3D12_RESOURCE_BARRIER toCopy{};
    toCopy.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    toCopy.Transition.pResource   = srcRes;
    toCopy.Transition.Subresource = 0u;
    toCopy.Transition.StateBefore = currentState;
    toCopy.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (currentState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        cmdList->ResourceBarrier(1u, &toCopy);
    }

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource        = srcRes;
    srcLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0u;

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource       = readbackBuf;
    dstLoc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dstLoc.PlacedFootprint = footprint;

    cmdList->CopyTextureRegion(&dstLoc, 0u, 0u, 0u, &srcLoc, nullptr);

    if (currentState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        std::swap(toCopy.Transition.StateBefore, toCopy.Transition.StateAfter);
        cmdList->ResourceBarrier(1u, &toCopy);
    }
}

void D3D12ArkeHook::PollControlFiles() noexcept {
    static const char* kCaptureTrigger =
        GetTempCaptureTriggerPath();
    static const char* kBenchTrigger =
        GetTempBenchTriggerPath();

    // Prefer benchmark or capture one at a time so captures never skew perf CSVs.
    {
        std::ifstream fin(kCaptureTrigger);
        if (fin.is_open()) {
            std::string line;
            std::getline(fin, line);
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
                line.pop_back();
            }
            const size_t p1 = line.find('|');
            if (p1 != std::string::npos) {
                const size_t p2       = line.find('|', p1 + 1u);
                std::string  outDir   = line.substr(0u, p1);
                std::string  cntStr   = (p2 != std::string::npos) ? line.substr(p1 + 1u, p2 - p1 - 1u) : line.substr(p1 + 1u);
                std::string  hdrStr   = (p2 != std::string::npos) ? line.substr(p2 + 1u) : "0";
                const uint32_t frames = static_cast<uint32_t>(std::max(2, std::atoi(cntStr.c_str())));
                const bool     hdr    = (std::atoi(hdrStr.c_str()) != 0);

                std::error_code ec;
                std::filesystem::create_directories(outDir, ec);
                if (hdr) {
                    std::filesystem::create_directories(outDir + "\\hdr", ec);
                }

                std::lock_guard<std::mutex> lock(mMutex);
                mCaptureOutDir       = std::move(outDir);
                mCaptureTargetFrames = frames;
                mCaptureWrittenCount = 0u;
                mCaptureDumpHdr      = hdr;
                mHdrCopiedThisFrame  = false;
                mCaptureActive       = true;
                return;
            }
        }
    }

    {
        std::ifstream fin(kBenchTrigger);
        if (fin.is_open()) {
            std::string line;
            std::getline(fin, line);
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
                line.pop_back();
            }
            const size_t p1 = line.find('|');
            if (p1 != std::string::npos) {
                std::string    csvPath = line.substr(0u, p1);
                const uint32_t frames  = static_cast<uint32_t>(std::max(30, std::atoi(line.substr(p1 + 1u).c_str())));
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(csvPath).parent_path(), ec);

                std::lock_guard<std::mutex> lock(mMutex);
                mBenchCsvPath      = std::move(csvPath);
                mBenchTargetFrames = frames;
                mBenchRows.clear();
                mBenchRows.reserve(frames);
                mBenchActive = true;
            }
        }
    }
}

void D3D12ArkeHook::CaptureFrameBeforePresent() noexcept {
    if (mDevice == nullptr || mCommandQueue == nullptr || mSwapChain == nullptr || mSwapchainBackbuffers.empty()) {
        return;
    }
    const UINT bbIdx = mSwapChain->GetCurrentBackBufferIndex();
    if (bbIdx >= mSwapchainBackbuffers.size()) {
        return;
    }
    ID3D12Resource* bb = mSwapchainBackbuffers[bbIdx];
    if (bb == nullptr) {
        return;
    }

    const D3D12_RESOURCE_DESC bbDesc = bb->GetDesc();
    ScopedInternalGuard       guard;
    if (!EnsureCaptureResources(bbDesc, nullptr, nullptr, false)) {
        return;
    }

    if (FAILED(mCaptureAllocator->Reset()) || FAILED(mCaptureCmdList->Reset(mCaptureAllocator.Get(), nullptr))) {
        return;
    }

    D3D12_RESOURCE_BARRIER toCopy{};
    toCopy.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    toCopy.Transition.pResource   = bb;
    toCopy.Transition.Subresource = 0u;
    toCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    toCopy.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
    mCaptureCmdList->ResourceBarrier(1u, &toCopy);

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource        = bb;
    srcLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0u;

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource       = mCaptureReadback.Get();
    dstLoc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dstLoc.PlacedFootprint = mCaptureFootprint;

    mCaptureCmdList->CopyTextureRegion(&dstLoc, 0u, 0u, 0u, &srcLoc, nullptr);

    toCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    toCopy.Transition.StateAfter  = D3D12_RESOURCE_STATE_PRESENT;
    mCaptureCmdList->ResourceBarrier(1u, &toCopy);
    if (FAILED(mCaptureCmdList->Close())) {
        return;
    }

    ID3D12CommandList* lists[1] = { mCaptureCmdList.Get() };
    mCommandQueue->ExecuteCommandLists(1u, lists);
    const UINT64 fenceTarget = ++mCaptureFenceVal;
    if (FAILED(mCommandQueue->Signal(mCaptureFence.Get(), fenceTarget))) {
        return;
    }
    if (mCaptureFence->GetCompletedValue() < fenceTarget) {
        mCaptureFence->SetEventOnCompletion(fenceTarget, mCaptureFenceEvent);
        WaitForSingleObject(mCaptureFenceEvent, 2000u);
    }

    const uint32_t w         = mCaptureFootprint.Footprint.Width;
    const uint32_t h         = mCaptureFootprint.Footprint.Height;
    const uint32_t srcPitch  = mCaptureFootprint.Footprint.RowPitch;
    const bool     isBgra    = (bbDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                                bbDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    const bool     is10Bit   = (bbDesc.Format == DXGI_FORMAT_R10G10B10A2_UNORM);

    const D3D12_RANGE rbRange{ 0u, static_cast<SIZE_T>(mCaptureReadbackBytes) };
    const D3D12_RANGE emptyWrite{ 0u, 0u };
    uint8_t*          mapped = nullptr;
    if (SUCCEEDED(mCaptureReadback->Map(0u, &rbRange, reinterpret_cast<void**>(&mapped))) && mapped != nullptr) {
        const uint32_t bmpStride  = (w * 3u + 3u) & ~3u;
        const uint32_t pixBytes   = bmpStride * h;
        const uint32_t fileBytes  = 54u + pixBytes;
        std::vector<uint8_t> bmp(fileBytes, 0u);

        bmp[0] = 'B';
        bmp[1] = 'M';
        std::memcpy(&bmp[2], &fileBytes, 4u);
        const uint32_t offBits = 54u;
        std::memcpy(&bmp[10], &offBits, 4u);
        const uint32_t hdrSize = 40u;
        std::memcpy(&bmp[14], &hdrSize, 4u);
        const int32_t bw = static_cast<int32_t>(w);
        const int32_t bh = static_cast<int32_t>(h);
        std::memcpy(&bmp[18], &bw, 4u);
        std::memcpy(&bmp[22], &bh, 4u);
        const uint16_t planes = 1u;
        const uint16_t bpp    = 24u;
        std::memcpy(&bmp[26], &planes, 2u);
        std::memcpy(&bmp[28], &bpp, 2u);
        std::memcpy(&bmp[34], &pixBytes, 4u);

        for (uint32_t y = 0u; y < h; ++y) {
            const uint8_t* srcRow = mapped + static_cast<size_t>(y) * srcPitch;
            uint8_t*       dstRow = bmp.data() + 54u + static_cast<size_t>(h - 1u - y) * bmpStride;
            if (is10Bit) {
                const uint32_t* p32 = reinterpret_cast<const uint32_t*>(srcRow);
                for (uint32_t x = 0u; x < w; ++x) {
                    const uint32_t v = p32[x];
                    dstRow[x * 3u + 2u] = static_cast<uint8_t>((v & 0x3FFu) >> 2u);
                    dstRow[x * 3u + 1u] = static_cast<uint8_t>(((v >> 10u) & 0x3FFu) >> 2u);
                    dstRow[x * 3u + 0u] = static_cast<uint8_t>(((v >> 20u) & 0x3FFu) >> 2u);
                }
            } else if (isBgra) {
                for (uint32_t x = 0u; x < w; ++x) {
                    dstRow[x * 3u + 0u] = srcRow[x * 4u + 0u];
                    dstRow[x * 3u + 1u] = srcRow[x * 4u + 1u];
                    dstRow[x * 3u + 2u] = srcRow[x * 4u + 2u];
                }
            } else {
                for (uint32_t x = 0u; x < w; ++x) {
                    dstRow[x * 3u + 0u] = srcRow[x * 4u + 2u];
                    dstRow[x * 3u + 1u] = srcRow[x * 4u + 1u];
                    dstRow[x * 3u + 2u] = srcRow[x * 4u + 0u];
                }
            }
        }
        mCaptureReadback->Unmap(0u, &emptyWrite);

        char fname[64]{};
        std::snprintf(fname, sizeof(fname), "\\frame_%04u.bmp", mCaptureWrittenCount);
        std::ofstream fout(mCaptureOutDir + fname, std::ios::binary | std::ios::trunc);
        if (fout.is_open()) {
            fout.write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
        }
    }

    if (mHdrCopiedThisFrame) {
        auto writeHdrFile = [&](
            ID3D12Resource*                           rb,
            const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp,
            uint64_t                                  bytes,
            const char*                               prefix
        ) noexcept {
            if (rb == nullptr || bytes == 0u || fp.Footprint.Width == 0u) {
                return;
            }
            const D3D12_RANGE hdrRange{ 0u, static_cast<SIZE_T>(bytes) };
            uint8_t*          ptr = nullptr;
            if (SUCCEEDED(rb->Map(0u, &hdrRange, reinterpret_cast<void**>(&ptr))) && ptr != nullptr) {
                const uint32_t tightRow = fp.Footprint.Width * 8u; // RGBA16F
                char           hdrName[96]{};
                std::snprintf(hdrName, sizeof(hdrName), "\\hdr\\%s_%04u.f16", prefix, mCaptureWrittenCount);
                std::ofstream hout(mCaptureOutDir + hdrName, std::ios::binary | std::ios::trunc);
                if (hout.is_open()) {
                    for (uint32_t row = 0u; row < fp.Footprint.Height; ++row) {
                        hout.write(
                            reinterpret_cast<const char*>(ptr + static_cast<size_t>(row) * fp.Footprint.RowPitch),
                            static_cast<std::streamsize>(tightRow)
                        );
                    }
                }
                rb->Unmap(0u, &emptyWrite);
            }
        };
        writeHdrFile(mHdrReadbackC0.Get(), mHdrFootprintC0, mHdrBytesC0, "colortex0");
        writeHdrFile(mHdrReadbackC5.Get(), mHdrFootprintC5, mHdrBytesC5, "colortex5");
        mHdrCopiedThisFrame = false;
    }

    ++mCaptureWrittenCount;
    if (mCaptureWrittenCount >= mCaptureTargetFrames) {
        std::error_code ec;
        std::filesystem::remove(
            GetTempCaptureTriggerPath(), ec
        );
        std::ofstream df(mCaptureOutDir + "\\capture.done", std::ios::trunc);
        if (df.is_open()) {
            df << "frames=" << mCaptureWrittenCount << "\n";
        }
        mCaptureActive = false;
    }
}

HRESULT WINAPI D3D12ArkeHook::HookD3D12CreateDevice(
    IUnknown*         pAdapter,
    D3D_FEATURE_LEVEL MinimumFeatureLevel,
    REFIID            riid,
    void**            ppDevice
) {
    auto& hook = Instance();
#if defined(VANILLART_STANDALONE) || defined(VANILLART_DRED)
    {
        static bool sDredArmed = false;
        if (!sDredArmed) {
            Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dredSettings;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dredSettings))) && dredSettings) {
                dredSettings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                dredSettings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                sDredArmed = true;
            }
        }
    }
#endif
    const HRESULT hr = hook.mOrigD3D12CreateDevice(pAdapter, MinimumFeatureLevel, riid, ppDevice);
    if (SUCCEEDED(hr) && ppDevice != nullptr && *ppDevice != nullptr && g_InternalCallDepth == 0) {
        if (pAdapter != nullptr) {
            Microsoft::WRL::ComPtr<IDXGIObject> dxgiObj;
            if (SUCCEEDED(pAdapter->QueryInterface(IID_PPV_ARGS(&dxgiObj)))) {
                Microsoft::WRL::ComPtr<IDXGIFactory2> fac2;
                if (SUCCEEDED(dxgiObj->GetParent(IID_PPV_ARGS(&fac2)))) {
                    hook.LazyHookFactory(fac2.Get());
                }
            }
        }
        if (riid == __uuidof(ID3D12Device)) {
            hook.LazyHookDevice(static_cast<ID3D12Device*>(*ppDevice));
        } else {
            Microsoft::WRL::ComPtr<ID3D12Device> dev;
            if (SUCCEEDED(static_cast<IUnknown*>(*ppDevice)->QueryInterface(IID_PPV_ARGS(&dev)))) {
                hook.LazyHookDevice(dev.Get());
            }
        }
    }
    return hr;
}

HRESULT WINAPI D3D12ArkeHook::HookCreateDXGIFactory1(REFIID riid, void** ppFactory) {
    auto& hook = Instance();
    const HRESULT hr = hook.mOrigCreateDXGIFactory1(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory != nullptr && *ppFactory != nullptr && g_InternalCallDepth == 0) {
        hook.LazyHookFactory(static_cast<IUnknown*>(*ppFactory));
    }
    return hr;
}

HRESULT WINAPI D3D12ArkeHook::HookCreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    auto& hook = Instance();
    const HRESULT hr = hook.mOrigCreateDXGIFactory2(Flags, riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory != nullptr && *ppFactory != nullptr && g_InternalCallDepth == 0) {
        hook.LazyHookFactory(static_cast<IUnknown*>(*ppFactory));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookCreateSwapChain(
    IDXGIFactory*         self,
    IUnknown*             pDevice,
    DXGI_SWAP_CHAIN_DESC* pDesc,
    IDXGISwapChain**      ppSwapChain
) {
    auto& hook = Instance();
    if (pDevice != nullptr && hook.mCommandQueue == nullptr && g_InternalCallDepth == 0) {
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> cq;
        if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(&cq))) &&
            cq->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            {
                std::lock_guard<std::mutex> lock(hook.mMutex);
                hook.mCommandQueue = cq.Get();
            }
            hook.LazyHookCommandQueue(cq.Get());
        }
    }
    const HRESULT hr = hook.mOrigCreateSwapChain(self, pDevice, pDesc, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain != nullptr && *ppSwapChain != nullptr && g_InternalCallDepth == 0) {
        hook.LazyHookSwapChain(*ppSwapChain);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookCreateSwapChainForHwnd(
    IDXGIFactory2*                         self,
    IUnknown*                              pDevice,
    HWND                                   hWnd,
    const DXGI_SWAP_CHAIN_DESC1*           pDesc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
    IDXGIOutput*                           pRestrictToOutput,
    IDXGISwapChain1**                      ppSwapChain
) {
    auto& hook = Instance();
    if (pDevice != nullptr && hook.mCommandQueue == nullptr && g_InternalCallDepth == 0) {
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> cq;
        if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(&cq))) &&
            cq->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            {
                std::lock_guard<std::mutex> lock(hook.mMutex);
                hook.mCommandQueue = cq.Get();
            }
            hook.LazyHookCommandQueue(cq.Get());
        }
    }
    const HRESULT hr = hook.mOrigCreateSwapChainForHwnd(
        self, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain
    );
    if (SUCCEEDED(hr) && ppSwapChain != nullptr && *ppSwapChain != nullptr && g_InternalCallDepth == 0) {
        hook.LazyHookSwapChain(*ppSwapChain);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookCreateSwapChainForCoreWindow(
    IDXGIFactory2*               self,
    IUnknown*                    pDevice,
    IUnknown*                    pWindow,
    const DXGI_SWAP_CHAIN_DESC1* pDesc,
    IDXGIOutput*                 pRestrictToOutput,
    IDXGISwapChain1**            ppSwapChain
) {
    auto& hook = Instance();
    if (pDevice != nullptr && hook.mCommandQueue == nullptr && g_InternalCallDepth == 0) {
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> cq;
        if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(&cq))) &&
            cq->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            {
                std::lock_guard<std::mutex> lock(hook.mMutex);
                hook.mCommandQueue = cq.Get();
            }
            hook.LazyHookCommandQueue(cq.Get());
        }
    }
    const HRESULT hr = hook.mOrigCreateSwapChainForCoreWnd(
        self, pDevice, pWindow, pDesc, pRestrictToOutput, ppSwapChain
    );
    if (SUCCEEDED(hr) && ppSwapChain != nullptr && *ppSwapChain != nullptr && g_InternalCallDepth == 0) {
        hook.LazyHookSwapChain(*ppSwapChain);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookCreateCommandList(
    ID3D12Device*           self,
    UINT                    nodeMask,
    D3D12_COMMAND_LIST_TYPE type,
    ID3D12CommandAllocator* pCommandAllocator,
    ID3D12PipelineState*    pInitialState,
    REFIID                  riid,
    void**                  ppCommandList
) {
    auto& hook = Instance();
    const HRESULT hr = hook.mOrigCreateCommandList(
        self, nodeMask, type, pCommandAllocator, pInitialState, riid, ppCommandList
    );
    if (SUCCEEDED(hr) && type == D3D12_COMMAND_LIST_TYPE_DIRECT &&
        ppCommandList != nullptr && *ppCommandList != nullptr && g_InternalCallDepth == 0) {
        if (riid == __uuidof(ID3D12GraphicsCommandList)) {
            hook.LazyHookCommandList(static_cast<ID3D12GraphicsCommandList*>(*ppCommandList));
        } else {
            Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cl;
            if (SUCCEEDED(static_cast<IUnknown*>(*ppCommandList)->QueryInterface(IID_PPV_ARGS(&cl)))) {
                hook.LazyHookCommandList(cl.Get());
            }
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookCreateCommittedResource(
    ID3D12Device*                self,
    const D3D12_HEAP_PROPERTIES* pHeapProperties,
    D3D12_HEAP_FLAGS             HeapFlags,
    const D3D12_RESOURCE_DESC*   pDesc,
    D3D12_RESOURCE_STATES        InitialResourceState,
    const D3D12_CLEAR_VALUE*     pOptimizedClearValue,
    REFIID                       riidResource,
    void**                       ppvResource
) {
    auto& hook = Instance();
    if (g_InternalCallDepth > 0) {
        return hook.mOrigCreateCommittedResource(
            self, pHeapProperties, HeapFlags, pDesc,
            InitialResourceState, pOptimizedClearValue, riidResource, ppvResource
        );
    }

    D3D12_RESOURCE_DESC        modifiedDesc{};
    const D3D12_RESOURCE_DESC* effectiveDesc = pDesc;
    bool                       triedAddUav   = false;

    RenderDragonDumper::Instance().InitializeOnce();
    RenderDragonFrontend::Instance().InitializeOnce();
    if (!RenderDragonDumper::Instance().IsArkeBypassed() &&
        pHeapProperties != nullptr && pHeapProperties->Type == D3D12_HEAP_TYPE_DEFAULT &&
        pDesc != nullptr &&
        pDesc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        pDesc->Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
        pDesc->SampleDesc.Count == 1u &&
        (pDesc->Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 &&
        (pDesc->Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0 &&
        (pDesc->Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) {
        // Ensure colortex0 and colortex5 allow UAV access for RayQuery & DLSS-RR.
        modifiedDesc = *pDesc;
        modifiedDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        effectiveDesc = &modifiedDesc;
        triedAddUav   = true;
    }

    // Detect Arke shaderpack reload / switch / Apply: trigger ONCE at the START of a new
    // screen-sized RGBA16F creation burst (never mid-burst after colortex0/3 were already created).
    const bool isArkeRgba16fCreate =
        triedAddUav &&
        g_InternalCallDepth == 0 &&
        InitialResourceState == D3D12_RESOURCE_STATE_RENDER_TARGET &&
        effectiveDesc->Width >= 640ull &&
        effectiveDesc->Height >= 360u &&
        effectiveDesc->Width != effectiveDesc->Height;

    if (isArkeRgba16fCreate) {
        ID3D12Device*       dev        = nullptr;
        ID3D12CommandQueue* q          = nullptr;
        bool                needReload = false;
        {
            std::lock_guard<std::mutex> lock(hook.mMutex);
            const uint64_t curFrame = hook.mFrameIndex;
            if (g_HasArkeRgba16fBurst && curFrame > g_LastArkeRgba16fBurstFrame + 2ull) {
                dev                              = hook.mDevice;
                q                                = hook.mCommandQueue;
                hook.mFrameRes.colortex0         = nullptr;
                hook.mFrameRes.colortex1         = nullptr;
                hook.mFrameRes.colortex2         = nullptr;
                hook.mFrameRes.colortex3         = nullptr;
                hook.mFrameRes.colortex4         = nullptr;
                hook.mFrameRes.colortex5         = nullptr;
                hook.mFrameRes.colortex6         = nullptr;
                hook.mFrameRes.colortex7         = nullptr;
                hook.mFrameRes.depthtex0         = nullptr;
                hook.mOpaqueDepthCopiedThisFrame = false;
                hook.mFrameRes.renderWidth       = 0u;
                hook.mFrameRes.renderHeight      = 0u;
                hook.mArkeRgba16fTargets.clear();
                hook.mCmdListStates.clear();
                hook.mLastRgba16fToSrv           = nullptr;
                hook.mGbufferSeenThisFrame       = false;
                hook.mDlssEvaluatedThisFrame     = false;
                hook.mResetDlssHistory           = true;
                g_ReloadCooldownFrames           = 12u;
                needReload                       = true;
            }
            g_HasArkeRgba16fBurst       = true;
            g_LastArkeRgba16fBurstFrame = curFrame;
        }
        if (needReload) {
            FlushCommandQueueIdle(dev, q);
            if (hook.mStreamline != nullptr) {
                hook.mStreamline->FreeViewportResources();
            }
            if (hook.mStateTracker != nullptr) {
                hook.mStateTracker->DeferReleaseScaledResources();
                hook.mStateTracker->DeferReleaseResources();
            }
            {
                std::lock_guard<std::mutex> lock(hook.mMutex);
                hook.mOpaqueDepthTex.Reset();
                hook.mOpaqueDepthW = 0u;
                hook.mOpaqueDepthH = 0u;
                g_DeferredOpaqueDepths.clear();
            }
            uint32_t vramUsedMb = 0u, vramBudgetMb = 0u;
            QueryLocalVramMb(dev, vramUsedMb, vramBudgetMb);
            char rBuf[224]{};
            std::snprintf(
                rBuf, sizeof(rBuf),
                "[RELOAD_RESET] new Arke RGBA16F burst; flushed GPU, freed DLSS viewport & reset mFrameRes vram=%uMB/%uMB",
                vramUsedMb, vramBudgetMb
            );
            D3D12ArkeHook::LogCalibrationLine(rBuf);
        }
    }

    HRESULT hr = hook.mOrigCreateCommittedResource(
        self, pHeapProperties, HeapFlags, effectiveDesc,
        InitialResourceState, pOptimizedClearValue, riidResource, ppvResource
    );

    if (FAILED(hr) && triedAddUav) {
        effectiveDesc = pDesc;
        hr = hook.mOrigCreateCommittedResource(
            self, pHeapProperties, HeapFlags, pDesc,
            InitialResourceState, pOptimizedClearValue, riidResource, ppvResource
        );
    }

    if (SUCCEEDED(hr) && ppvResource != nullptr && *ppvResource != nullptr && effectiveDesc != nullptr) {
        ID3D12Resource* createdRes = nullptr;
        if (riidResource == __uuidof(ID3D12Resource)) {
            createdRes = static_cast<ID3D12Resource*>(*ppvResource);
        }

        if (createdRes != nullptr) {
            const bool isTex2D = (effectiveDesc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D);
            const bool isRtOrDs = ((effectiveDesc->Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                                                            D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) != 0);
            bool shouldLogTex = false;
            {
                std::lock_guard<std::mutex> lock(hook.mMutex);
                if (isTex2D && effectiveDesc->Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
                    (effectiveDesc->Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 &&
                    InitialResourceState == D3D12_RESOURCE_STATE_RENDER_TARGET &&
                    effectiveDesc->Width >= 640ull && effectiveDesc->Height >= 360u &&
                    effectiveDesc->Width != effectiveDesc->Height) {
                    if (!hook.mArkeRgba16fTargets.empty()) {
                        const D3D12_RESOURCE_DESC frontDesc = hook.mArkeRgba16fTargets.front()->GetDesc();
                        if (frontDesc.Width != effectiveDesc->Width || frontDesc.Height != effectiveDesc->Height) {
                            hook.mArkeRgba16fTargets.clear();
                        }
                    }
                    if (std::find(hook.mArkeRgba16fTargets.begin(), hook.mArkeRgba16fTargets.end(), createdRes) ==
                        hook.mArkeRgba16fTargets.end()) {
                        if (hook.mArkeRgba16fTargets.size() >= 16u) {
                            hook.mArkeRgba16fTargets.erase(hook.mArkeRgba16fTargets.begin());
                        }
                        hook.mArkeRgba16fTargets.push_back(createdRes);
                    }
                }
                hook.ClassifyAndTrackResource(createdRes, *effectiveDesc, InitialResourceState);
                RenderDragonDumper::Instance().TrackTexture2D(createdRes, *effectiveDesc, InitialResourceState);
                if (isTex2D && isRtOrDs) {
                    hook.mTrackedResourceStates[createdRes] = InitialResourceState;
                    if (!hook.mCameraUpdated && hook.mCalibTextureCount < 96u) {
                        ++hook.mCalibTextureCount;
                        shouldLogTex = true;
                    }
                }
            }
            if (shouldLogTex) {
                char buf[288]{};
                std::snprintf(
                    buf, sizeof(buf),
                    "[TEX] res=%p %llux%u fmt=%u flags=0x%X initState=0x%X heap=%u msaa=%u addUav=%d hr=0x%08lX",
                    static_cast<void*>(createdRes),
                    static_cast<unsigned long long>(effectiveDesc->Width),
                    effectiveDesc->Height,
                    static_cast<unsigned>(effectiveDesc->Format),
                    static_cast<unsigned>(effectiveDesc->Flags),
                    static_cast<unsigned>(InitialResourceState),
                    pHeapProperties ? static_cast<unsigned>(pHeapProperties->Type) : 99u,
                    effectiveDesc->SampleDesc.Count,
                    triedAddUav ? 1 : 0,
                    static_cast<unsigned long>(hr)
                );
                WriteCalibrationLine(buf);
            }
        }
    }
    return hr;
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookCreateRenderTargetView(
    ID3D12Device*                        self,
    ID3D12Resource*                      pResource,
    const D3D12_RENDER_TARGET_VIEW_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE          DestDescriptor
) {
    auto& hook = Instance();
    hook.mOrigCreateRenderTargetView(self, pResource, pDesc, DestDescriptor);

    if (g_InternalCallDepth == 0 && pResource != nullptr) {
        RenderDragonDumper::Instance().TrackRTV(DestDescriptor, pResource, pDesc ? pDesc->Format : DXGI_FORMAT_UNKNOWN);
        std::lock_guard<std::mutex> lock(hook.mMutex);
        hook.RegisterRTV(DestDescriptor, pResource);
    }
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookCreateDepthStencilView(
    ID3D12Device*                         self,
    ID3D12Resource*                       pResource,
    const D3D12_DEPTH_STENCIL_VIEW_DESC*  pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE           DestDescriptor
) {
    auto& hook = Instance();
    hook.mOrigCreateDepthStencilView(self, pResource, pDesc, DestDescriptor);

    if (g_InternalCallDepth == 0 && pResource != nullptr) {
        RenderDragonDumper::Instance().TrackDSV(DestDescriptor, pResource, pDesc ? pDesc->Format : DXGI_FORMAT_UNKNOWN);
        std::lock_guard<std::mutex> lock(hook.mMutex);
        hook.RegisterDSV(DestDescriptor, pResource);
    }
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookResourceBarrier(
    ID3D12GraphicsCommandList*    self,
    UINT                          NumBarriers,
    const D3D12_RESOURCE_BARRIER* pBarriers
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0 && RenderDragonDumper::Instance().IsRecording()) {
        RenderDragonDumper::Instance().RecordResourceBarrier(self, NumBarriers, pBarriers);
    }
    if (g_InternalCallDepth == 0 && pBarriers != nullptr && NumBarriers > 0u) {
        if (RenderDragonFrontend::Instance().IsRenderDragonPrimary()) {
            auto& rd = RenderDragonFrontend::Instance();
            for (UINT i = 0; i < NumBarriers; ++i) {
                if (pBarriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION &&
                    pBarriers[i].Transition.pResource != nullptr) {
                    rd.OnResourceBarrier(
                        self,
                        pBarriers[i].Transition.pResource,
                        pBarriers[i].Transition.StateBefore,
                        pBarriers[i].Transition.StateAfter
                    );
                }
            }
        }
        std::lock_guard<std::mutex> lock(hook.mMutex);
        for (UINT i = 0; i < NumBarriers; ++i) {
            if (pBarriers[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                continue;
            }
            const auto& tr = pBarriers[i].Transition;
            if (tr.pResource == nullptr) {
                continue;
            }
            auto it = hook.mTrackedResourceStates.find(tr.pResource);
            if (it != hook.mTrackedResourceStates.end()) {
                if (tr.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || tr.Subresource == 0u) {
                    it->second = tr.StateAfter;
                }
                const D3D12_RESOURCE_STATES srvMask =
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                if (tr.StateBefore == D3D12_RESOURCE_STATE_RENDER_TARGET &&
                    (tr.StateAfter & srvMask) != 0 &&
                    tr.pResource != hook.mFrameRes.colortex3 &&
                    std::find(hook.mArkeRgba16fTargets.begin(), hook.mArkeRgba16fTargets.end(), tr.pResource) !=
                        hook.mArkeRgba16fTargets.end()) {
                    hook.mLastRgba16fToSrv = tr.pResource;
                }
                if (hook.mCalibCapturing && hook.mCalibLinesInFrame < 600u) {
                    ++hook.mCalibLinesInFrame;
                    char buf[192]{};
                    std::snprintf(
                        buf, sizeof(buf),
                        "[BARRIER] cmd=%p res=%p sub=%u 0x%X->0x%X",
                        static_cast<void*>(self),
                        static_cast<void*>(tr.pResource),
                        tr.Subresource,
                        static_cast<unsigned>(tr.StateBefore),
                        static_cast<unsigned>(tr.StateAfter)
                    );
                    WriteCalibrationLine(buf);
                }
            }
        }
    }
    if (hook.mOrigResourceBarrier != nullptr) {
        hook.mOrigResourceBarrier(self, NumBarriers, pBarriers);
    }
    if (g_InternalCallDepth == 0 && RenderDragonDumper::Instance().IsRecording()) {
        ScopedInternalGuard guard;
        RenderDragonDumper::Instance().OnPostResourceBarrier(self, NumBarriers, pBarriers);
    }
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookSetPipelineState(
    ID3D12GraphicsCommandList* self,
    ID3D12PipelineState*       pPipelineState
) {
    if (g_InternalCallDepth == 0) { RenderDragonFrontend::Instance().OnSetPipelineState(self, pPipelineState); }
    auto& hook = Instance();
    if (g_InternalCallDepth == 0) {
        if (RenderDragonDumper::Instance().IsRecording()) {
            RenderDragonDumper::Instance().RecordSetPipelineState(self, pPipelineState);
        }
        std::lock_guard<std::mutex> lock(hook.mMutex);
        hook.mCmdListStates[self].pipelineState = pPipelineState;
    }
    hook.mOrigSetPipelineState(self, pPipelineState);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookExecuteCommandLists(
    ID3D12CommandQueue*       self,
    UINT                      NumCommandLists,
    ID3D12CommandList* const* ppCommandLists
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0 && RenderDragonDumper::Instance().IsRecording()) {
        RenderDragonDumper::Instance().OnExecuteCommandLists(self, NumCommandLists, ppCommandLists);
    }

    if (g_InternalCallDepth == 0 &&
        NumCommandLists >= 8u &&
        ppCommandLists != nullptr &&
        RenderDragonFrontend::Instance().IsRenderDragonPrimary()) {
        static const bool sRdSpliceDisabled = []() noexcept {
            char buf[16]{};
            const DWORD n = GetEnvironmentVariableA("VANILLART_RD_SPLICE", buf, sizeof(buf));
            return (n > 0u && buf[0] == '0');
        }();
        bool camReady = false;
        {
            std::lock_guard<std::mutex> lock(hook.mMutex);
            camReady = hook.mCameraUpdated;
        }
        if (!sRdSpliceDisabled) {
            RenderDragonFrameTargets targets = RenderDragonFrontend::Instance().Targets();
            const bool hasGbuf   = targets.HasOpaqueGBuffer();
            const bool hasPreHud = (targets.preHudLdr != nullptr);
            int opaqueIdx  = -1;
            int transIdx   = -1;
            int fwdBegIdx  = -1;
            int fwdEndIdx  = -1;
            int preHudIdx  = -1;
            if (camReady && hasGbuf && hasPreHud &&
                targets.opaqueGbufDoneCmdList != nullptr &&
                targets.preHudDoneCmdList != nullptr) {
                auto& rdFeIdx = RenderDragonFrontend::Instance();
                for (UINT i = 0u; i < NumCommandLists; ++i) {
                    auto* gcl = static_cast<ID3D12GraphicsCommandList*>(ppCommandLists[i]);
                    if (rdFeIdx.IsGbufDoneCmdList(gcl)) {
                        if (opaqueIdx < 0) {
                            opaqueIdx = static_cast<int>(i);
                        } else {
                            transIdx = static_cast<int>(i);
                        }
                    }
                    if (targets.forwardBeginCmdList != nullptr && ppCommandLists[i] == targets.forwardBeginCmdList && fwdBegIdx < 0) {
                        fwdBegIdx = static_cast<int>(i);
                    }
                    if (targets.forwardEndCmdList != nullptr && ppCommandLists[i] == targets.forwardEndCmdList && fwdEndIdx < 0) {
                        fwdEndIdx = static_cast<int>(i);
                    }
                    if (ppCommandLists[i] == targets.preHudDoneCmdList && preHudIdx < 0) {
                        preHudIdx = static_cast<int>(i);
                    }
                }
                static const bool sRdTransDisabled = []() noexcept {
                    char b[16]{};
                    const DWORD n = GetEnvironmentVariableA("VANILLART_RD_TRANSLUCENT", b, sizeof(b));
                    return (n > 0u && b[0] == '0');
                }();
                const bool hasTranslucentSplice =
                    !sRdTransDisabled && (opaqueIdx >= 0) && (transIdx > opaqueIdx) && (transIdx < preHudIdx) &&
                    (targets.translucentDepth != nullptr) && (targets.opaqueDepth != nullptr) &&
                    (targets.translucentDepth != targets.opaqueDepth);
                if (hasTranslucentSplice) {
                    static bool sLoggedTrans = false;
                    if (!sLoggedTrans) {
                        sLoggedTrans = true;
                        char tb[192]{};
                        std::snprintf(tb, sizeof(tb),
                            "[RD_TRANS_SPLICE] Active! opaqueIdx=%d transIdx=%d preHudIdx=%d transDepth=%p",
                            opaqueIdx, transIdx, preHudIdx, static_cast<void*>(targets.translucentDepth));
                        WriteCalibrationLine(tb);
                    }
                }
                if (opaqueIdx >= 0 && preHudIdx > opaqueIdx) {
                    ScopedInternalGuard guard;
                    if (hook.EnsureRdSpliceResources(targets.width, targets.height)) {
                        const uint32_t slotIdx = hook.mRdSpliceCursor % kRdSpliceSlots;
                        hook.mRdSpliceCursor   = (hook.mRdSpliceCursor + 1u) % kRdSpliceSlots;
                        auto& slot = hook.mRdSpliceRing[slotIdx];

                        if (slot.fenceValue > hook.mRdSpliceFence->GetCompletedValue()) {
                            hook.mRdSpliceFence->SetEventOnCompletion(slot.fenceValue, hook.mRdSpliceFenceEvent);
                            WaitForSingleObject(hook.mRdSpliceFenceEvent, 2000u);
                        }

                        // w39j2: Forward PBR splice ON by default (restores Nether portals, stained glass, and held items;
                        // final_post.hlsl preserves VanillaRT 16x16 ray-traced water on mRdC7 water pixels). Set VANILLART_RD_FORWARD=0 to disable.
                        static const bool sRdForwardEnabled = []() noexcept {
                            char fb[16]{};
                            const DWORD n = GetEnvironmentVariableA("VANILLART_RD_FORWARD", fb, sizeof(fb));
                            return !(n > 0u && fb[0] == '0');
                        }();
                        int ssrCompIdx = -1;
                        if (targets.ssrCompositeCmdList != nullptr) {
                            for (UINT si = 0u; si < NumCommandLists; ++si) {
                                if (ppCommandLists[si] == targets.ssrCompositeCmdList) { ssrCompIdx = static_cast<int>(si); break; }
                            }
                        }
                        if (ssrCompIdx > transIdx && (ssrCompIdx + 1) < fwdEndIdx) {
                            // w40-B2: Blit mHdrTarget -> deferredHdr right after SSR composite (before World Forward CMD[69..74]: BeaconBeam, glass, portals, particles)!
                            fwdBegIdx = ssrCompIdx + 1;
                            targets.forwardBeginBeforeState = static_cast<uint32_t>(D3D12_RESOURCE_STATE_RENDER_TARGET);
                        }
                        const bool deferredHdrSizeOk = (targets.deferredHdr != nullptr) &&
                            (targets.deferredHdr->GetDesc().Width == targets.width) &&
                            (targets.deferredHdr->GetDesc().Height == targets.height);
                        const bool hasForwardSplice =
                            sRdForwardEnabled && hasTranslucentSplice &&
                            deferredHdrSizeOk && (targets.forwardBeginBeforeState != 0u) &&
                            (fwdBegIdx > transIdx) && (fwdEndIdx >= fwdBegIdx) && (fwdEndIdx < preHudIdx);
                        if (hasForwardSplice) {
                            static bool sLoggedFwd = false;
                            if (!sLoggedFwd) {
                                sLoggedFwd = true;
                                char fbuf[224]{};
                                std::snprintf(fbuf, sizeof(fbuf),
                                    "[RD_FWD_SPLICE] Active! fwdBegIdx=%d fwdEndIdx=%d preState=0x%X postState=0x%X deferredHdr=%p",
                                    fwdBegIdx, fwdEndIdx, targets.forwardBeginBeforeState, targets.forwardEndAfterState,
                                    static_cast<void*>(targets.deferredHdr));
                                WriteCalibrationLine(fbuf);
                            }
                        }
                        const bool resetOk =
                            SUCCEEDED(slot.allocA->Reset()) &&
                            SUCCEEDED(slot.listA->Reset(slot.allocA.Get(), nullptr)) &&
                            (!hasTranslucentSplice || (SUCCEEDED(slot.allocA2->Reset()) && SUCCEEDED(slot.listA2->Reset(slot.allocA2.Get(), nullptr)))) &&
                            (!hasForwardSplice || (SUCCEEDED(slot.allocCPre->Reset()) && SUCCEEDED(slot.listCPre->Reset(slot.allocCPre.Get(), nullptr)) &&
                                                   SUCCEEDED(slot.allocC->Reset()) && SUCCEEDED(slot.listC->Reset(slot.allocC.Get(), nullptr)))) &&
                            SUCCEEDED(slot.allocB->Reset()) &&
                            SUCCEEDED(slot.listB->Reset(slot.allocB.Get(), nullptr));

                        if (resetOk &&
                            hook.RecordRdSpliceLists(slot.listA.Get(), slot.listA2.Get(), slot.listCPre.Get(), slot.listC.Get(), slot.listB.Get(), targets, hasTranslucentSplice, hasForwardSplice)) {
                            static const bool sSkipShadowsEnv = []() noexcept {
                                char buf[16]{};
                                const DWORD n = GetEnvironmentVariableA("VANILLART_RD_SKIP_SHADOWS", buf, sizeof(buf));
                                return (n > 0u && buf[0] == '1');
                            }();
                            const bool sSkipShadows = sSkipShadowsEnv || core::SettingsStore::Instance().Snapshot().skipNativeShadows;
                            static const bool sSkipDeadVv = []() noexcept {
                                char vb[16]{};
                                const DWORD n = GetEnvironmentVariableA("VANILLART_RD_SKIP_VV", vb, sizeof(vb));
                                return !(n > 0u && vb[0] == '0');
                            }();
                            static bool sLoggedSkip = false;
                            uint32_t skippedCount = 0u;
                            uint32_t skippedVvCount = 0u;
                            std::vector<ID3D12CommandList*> spliced;
                            spliced.reserve(NumCommandLists + 5u);
                            auto& rdFe = RenderDragonFrontend::Instance();
                            for (UINT i = 0u; i < NumCommandLists; ++i) {
                                const bool isAnchorIdx =
                                    static_cast<int>(i) == opaqueIdx ||
                                    static_cast<int>(i) == transIdx ||
                                    static_cast<int>(i) == fwdBegIdx ||
                                    static_cast<int>(i) == fwdEndIdx ||
                                    static_cast<int>(i) == preHudIdx;
                                auto* gclSkip = static_cast<ID3D12GraphicsCommandList*>(ppCommandLists[i]);
                                if (!isAnchorIdx && sSkipShadows && rdFe.IsShadowOnlyCmdList(gclSkip)) {
                                    ++skippedCount;
                                    continue;
                                }
                                if (!isAnchorIdx && sSkipDeadVv && rdFe.IsDeadVvOnlyCmdList(gclSkip)) {
                                    ++skippedVvCount;
                                    continue;
                                }
                                if (hasForwardSplice && static_cast<int>(i) == fwdBegIdx) {
                                    spliced.push_back(slot.listCPre.Get());
                                }
                                spliced.push_back(ppCommandLists[i]);
                                if (static_cast<int>(i) == opaqueIdx) {
                                    spliced.push_back(slot.listA.Get());
                                } else if (hasTranslucentSplice && static_cast<int>(i) == transIdx) {
                                    spliced.push_back(slot.listA2.Get());
                                } else if (hasForwardSplice && static_cast<int>(i) == fwdEndIdx) {
                                    spliced.push_back(slot.listC.Get());
                                } else if (static_cast<int>(i) == preHudIdx) {
                                    spliced.push_back(slot.listB.Get());
                                }
                            }
                            if ((skippedCount > 0u || skippedVvCount > 0u) && !sLoggedSkip) {
                                sLoggedSkip = true;
                                char skBuf[128]{};
                                std::snprintf(skBuf, sizeof(skBuf), "[RD_PASS_SKIP] skippedShadowLists=%u skippedVvLists=%u", skippedCount, skippedVvCount);
                                WriteCalibrationLine(skBuf);
                            }
                            rdFe.SetLastFrameSpliced(true, sSkipShadows, sSkipDeadVv, hasForwardSplice);
                            hook.mOrigExecuteCommandLists(self, static_cast<UINT>(spliced.size()), spliced.data());
                            self->Signal(hook.mRdSpliceFence.Get(), ++hook.mRdSpliceFenceVal);
                            slot.fenceValue = hook.mRdSpliceFenceVal;
                            return;
                        } else {
                            WriteCalibrationLine("[RD_SPLICE_ERR] Alloc/List Reset or RecordRdSpliceLists failed");
                        }
                    } else {
                        WriteCalibrationLine("[RD_SPLICE_ERR] EnsureRdSpliceResources failed");
                    }
                }
            }

            if (NumCommandLists >= 16u) {
                // w49: Any unspliced world-scale batch must disarm skipping so preHudLdr can re-lock after resize
                RenderDragonFrontend::Instance().SetLastFrameSpliced(false, false, false);
            }
            static uint32_t sLastDiagFrame = 0u;
            const uint32_t f = hook.mFrameIndex;
            if (f >= 60u && (sLastDiagFrame == 0u || (f - sLastDiagFrame) >= 300u)) {
                sLastDiagFrame = f;
                char diagBuf[256]{};
                std::snprintf(
                    diagBuf, sizeof(diagBuf),
                    "[RD_SPLICE_DIAG] hasGbuf=%d hasPreHud=%d hasCam=%d opaqueCmd=%p preHudCmd=%p opaqueIdx=%d preHudIdx=%d numCmds=%u",
                    hasGbuf ? 1 : 0,
                    hasPreHud ? 1 : 0,
                    camReady ? 1 : 0,
                    static_cast<void*>(targets.opaqueGbufDoneCmdList),
                    static_cast<void*>(targets.preHudDoneCmdList),
                    opaqueIdx,
                    preHudIdx,
                    NumCommandLists
                );
                WriteCalibrationLine(diagBuf);
            }
        }
    }

    hook.mOrigExecuteCommandLists(self, NumCommandLists, ppCommandLists);
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookCreateGraphicsPipelineState(
    ID3D12Device* self, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState
) {
    auto& hook = Instance();
    const HRESULT hr = hook.mOrigCreateGraphicsPso(self, pDesc, riid, ppPipelineState);
    if (SUCCEEDED(hr) && g_InternalCallDepth == 0 && pDesc != nullptr && ppPipelineState != nullptr && *ppPipelineState != nullptr) {
        RenderDragonFrontend::Instance().OnCreateGraphicsPipelineState(pDesc, static_cast<ID3D12PipelineState*>(*ppPipelineState));
        RenderDragonDumper::Instance().TrackGraphicsPso(pDesc, static_cast<ID3D12PipelineState*>(*ppPipelineState));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookCreateComputePipelineState(
    ID3D12Device* self, const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState
) {
    auto& hook = Instance();
    const HRESULT hr = hook.mOrigCreateComputePso(self, pDesc, riid, ppPipelineState);
    if (SUCCEEDED(hr) && g_InternalCallDepth == 0 && pDesc != nullptr && ppPipelineState != nullptr && *ppPipelineState != nullptr) {
        RenderDragonFrontend::Instance().OnCreateComputePipelineState(pDesc, static_cast<ID3D12PipelineState*>(*ppPipelineState));
        RenderDragonDumper::Instance().TrackComputePso(pDesc, static_cast<ID3D12PipelineState*>(*ppPipelineState));
    }
    return hr;
}
HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookCreatePipelineState(
    ID3D12Device2* self, const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc, REFIID riid, void** ppPipelineState
) {
    auto& hook = Instance();
    const HRESULT hr = hook.mOrigCreatePipelineState(self, pDesc, riid, ppPipelineState);
    if (SUCCEEDED(hr) && g_InternalCallDepth == 0 && pDesc != nullptr && ppPipelineState != nullptr && *ppPipelineState != nullptr) {
        RenderDragonFrontend::Instance().OnCreatePipelineStateStream(pDesc, static_cast<ID3D12PipelineState*>(*ppPipelineState));
        RenderDragonDumper::Instance().TrackPipelineStateStream(pDesc, static_cast<ID3D12PipelineState*>(*ppPipelineState));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookCmdListReset(
    ID3D12GraphicsCommandList* self,
    ID3D12CommandAllocator*    pAllocator,
    ID3D12PipelineState*       pInitialState
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0) {
        RenderDragonFrontend::Instance().OnCommandListReset(self);
        if (pInitialState != nullptr) {
            RenderDragonFrontend::Instance().OnSetPipelineState(self, pInitialState);
            if (RenderDragonDumper::Instance().IsRecording()) RenderDragonDumper::Instance().RecordSetPipelineState(self, pInitialState);
        }
    }
    return hook.mOrigCmdListReset(self, pAllocator, pInitialState);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookDrawInstanced(
    ID3D12GraphicsCommandList* self,
    UINT                       VertexCountPerInstance,
    UINT                       InstanceCount,
    UINT                       StartVertexLocation,
    UINT                       StartInstanceLocation
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0) {
        const bool skip = RenderDragonFrontend::Instance().ShouldSkipDraw(self);
        if (RenderDragonDumper::Instance().IsRecording()) RenderDragonDumper::Instance().RecordDraw(self, skip);
        if (skip) return;
    }
    hook.mOrigDrawInstanced(self, VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookDrawIndexedInstanced(
    ID3D12GraphicsCommandList* self,
    UINT                       IndexCountPerInstance,
    UINT                       InstanceCount,
    UINT                       StartIndexLocation,
    INT                        BaseVertexLocation,
    UINT                       StartInstanceLocation
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0) {
        const bool skip = RenderDragonFrontend::Instance().ShouldSkipDraw(self);
        if (RenderDragonDumper::Instance().IsRecording()) RenderDragonDumper::Instance().RecordDraw(self, skip);
        if (skip) return;
    }
    hook.mOrigDrawIndexedInstanced(self, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookDispatch(
    ID3D12GraphicsCommandList* self,
    UINT                       ThreadGroupCountX,
    UINT                       ThreadGroupCountY,
    UINT                       ThreadGroupCountZ
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0) {
        if (RenderDragonFrontend::Instance().IsRenderDragonPrimary()) {
            RenderDragonFrontend::Instance().OnDispatch(self);
            if (RenderDragonFrontend::Instance().ShouldSkipDispatch(self, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ)) {
                return;
            }
        }
        if (RenderDragonDumper::Instance().IsRecording()) {
            RenderDragonDumper::Instance().RecordDispatch(self, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
        }
    }
    hook.mOrigDispatch(self, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookSetDescriptorHeaps(
    ID3D12GraphicsCommandList*   self,
    UINT                         NumDescriptorHeaps,
    ID3D12DescriptorHeap* const* ppDescriptorHeaps
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0) {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        auto& state = hook.mCmdListStates[self];
        state.descriptorHeaps.clear();
        if (ppDescriptorHeaps != nullptr && NumDescriptorHeaps > 0u) {
            state.descriptorHeaps.assign(ppDescriptorHeaps, ppDescriptorHeaps + NumDescriptorHeaps);
        }
    }
    hook.mOrigSetDescriptorHeaps(self, NumDescriptorHeaps, ppDescriptorHeaps);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookSetGraphicsRootSignature(
    ID3D12GraphicsCommandList* self,
    ID3D12RootSignature*       pRootSignature
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0) {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        auto& st           = hook.mCmdListStates[self];
        st.graphicsRootSig = pRootSignature;
        st.graphicsRootTables.clear();
        st.graphicsRootCbvs.clear();
    }
    hook.mOrigSetGraphicsRootSignature(self, pRootSignature);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookSetGraphicsRootDescriptorTable(
    ID3D12GraphicsCommandList*  self,
    UINT                        RootParameterIndex,
    D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0) {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        hook.mCmdListStates[self].graphicsRootTables[RootParameterIndex] = BaseDescriptor;
    }
    hook.mOrigSetGraphicsRootDescriptorTable(self, RootParameterIndex, BaseDescriptor);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookSetGraphicsRootConstantBufferView(
    ID3D12GraphicsCommandList* self,
    UINT                       RootParameterIndex,
    D3D12_GPU_VIRTUAL_ADDRESS  BufferLocation
) {
    auto& hook = Instance();
    if (g_InternalCallDepth == 0) {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        hook.mCmdListStates[self].graphicsRootCbvs[RootParameterIndex] = BufferLocation;
    }
    hook.mOrigSetGraphicsRootConstantBufferView(self, RootParameterIndex, BufferLocation);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookOMSetRenderTargets(
    ID3D12GraphicsCommandList*         self,
    UINT                               NumRenderTargetDescriptors,
    const D3D12_CPU_DESCRIPTOR_HANDLE* pRenderTargetDescriptors,
    BOOL                               RTsSingleHandleToDescriptorRange,
    const D3D12_CPU_DESCRIPTOR_HANDLE* pDepthStencilDescriptor
) {
    auto& hook = Instance();
    if (g_InternalCallDepth > 0) {
        hook.mOrigOMSetRenderTargets(
            self, NumRenderTargetDescriptors, pRenderTargetDescriptors,
            RTsSingleHandleToDescriptorRange, pDepthStencilDescriptor
        );
        return;
    }

    if (RenderDragonDumper::Instance().IsRecording()) {
        UINT rtvInc = hook.mRtvDescriptorSize;
        if (rtvInc == 0u && hook.mDevice != nullptr) {
            rtvInc = hook.mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        }
        RenderDragonDumper::Instance().RecordOMSetRenderTargets(
            self, NumRenderTargetDescriptors, pRenderTargetDescriptors,
            RTsSingleHandleToDescriptorRange, rtvInc, pDepthStencilDescriptor
        );
    }
    if (RenderDragonFrontend::Instance().IsEnabled()) {
        ID3D12Resource* rts[8]{};
        ID3D12Resource* dsvRes          = nullptr;
        uint32_t        swapW           = 0u;
        uint32_t        swapH           = 0u;
        bool            firstIsBackbuf  = false;
        const UINT      nRtvs           = std::min<UINT>(NumRenderTargetDescriptors, 8u);
        {
            std::lock_guard<std::mutex> lock(hook.mMutex);
            swapW = hook.mFrameRes.outputWidth;
            swapH = hook.mFrameRes.outputHeight;
            if (pRenderTargetDescriptors != nullptr) {
                for (UINT i = 0u; i < nRtvs; ++i) {
                    const D3D12_CPU_DESCRIPTOR_HANDLE h =
                        hook.ResolveRtvHandle(pRenderTargetDescriptors, i, RTsSingleHandleToDescriptorRange);
                    auto it = hook.mRtvToResource.find(h.ptr);
                    rts[i]  = (it != hook.mRtvToResource.end()) ? it->second : nullptr;
                }
                if (rts[0] != nullptr) {
                    firstIsBackbuf = IsSwapchainBuffer(hook.mSwapchainBackbuffers, rts[0]);
                }
            }
            if (pDepthStencilDescriptor != nullptr) {
                auto dit = hook.mDsvToResource.find(pDepthStencilDescriptor->ptr);
                dsvRes   = (dit != hook.mDsvToResource.end()) ? dit->second : nullptr;
            }
        }
        RenderDragonFrontend::Instance().OnOMSetRenderTargets(
            self, nRtvs, rts, dsvRes, swapW, swapH, firstIsBackbuf
        );
    }
    if (RenderDragonDumper::Instance().IsArkeBypassed()) {
        hook.mOrigOMSetRenderTargets(
            self, NumRenderTargetDescriptors, pRenderTargetDescriptors,
            RTsSingleHandleToDescriptorRange, pDepthStencilDescriptor
        );
        return;
    }

    bool             triggerPostGBuffer = false;
    ID3D12Resource*       copySrcD0          = nullptr;
    D3D12_RESOURCE_STATES copyD0State        = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    CommandListState savedState{};

    {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        auto& clState = hook.mCmdListStates[self];

        if (hook.mRtvDescriptorSize == 0u && hook.mDevice != nullptr) {
            hook.mRtvDescriptorSize = hook.mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        }

        if (hook.mCalibCapturing && hook.mCalibLinesInFrame < 600u) {
            ++hook.mCalibLinesInFrame;
            char line[512]{};
            int  pos = std::snprintf(
                line, sizeof(line),
                "[OMSetRT] cmd=%p numRT=%u single=%d",
                static_cast<void*>(self),
                NumRenderTargetDescriptors,
                RTsSingleHandleToDescriptorRange ? 1 : 0
            );
            if (pRenderTargetDescriptors != nullptr) {
                const UINT logCount = std::min<UINT>(NumRenderTargetDescriptors, 8u);
                for (UINT i = 0; i < logCount && pos > 0 && static_cast<size_t>(pos) < sizeof(line) - 64u; ++i) {
                    const D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle =
                        hook.ResolveRtvHandle(pRenderTargetDescriptors, i, RTsSingleHandleToDescriptorRange);
                    auto            it  = hook.mRtvToResource.find(rtvHandle.ptr);
                    ID3D12Resource* res = (it != hook.mRtvToResource.end()) ? it->second : nullptr;
                    if (res != nullptr) {
                        const D3D12_RESOURCE_DESC d = res->GetDesc();
                        auto stIt = hook.mTrackedResourceStates.find(res);
                        const unsigned st = (stIt != hook.mTrackedResourceStates.end()) ? static_cast<unsigned>(stIt->second) : 0xFFFFFFFFu;
                        const bool isBB = IsSwapchainBuffer(hook.mSwapchainBackbuffers, res);
                        pos += std::snprintf(
                            line + pos, sizeof(line) - static_cast<size_t>(pos),
                            " RT%u(%p %llux%u f=%u st=0x%X bb=%d)",
                            i, static_cast<void*>(res),
                            static_cast<unsigned long long>(d.Width), d.Height,
                            static_cast<unsigned>(d.Format), st, isBB ? 1 : 0
                        );
                    } else {
                        pos += std::snprintf(
                            line + pos, sizeof(line) - static_cast<size_t>(pos),
                            " RT%u(untracked ptr=0x%llX)",
                            i, static_cast<unsigned long long>(rtvHandle.ptr)
                        );
                    }
                }
            }
            if (pDepthStencilDescriptor != nullptr && pos > 0 && static_cast<size_t>(pos) < sizeof(line) - 48u) {
                auto            dit  = hook.mDsvToResource.find(pDepthStencilDescriptor->ptr);
                ID3D12Resource* dsvR = (dit != hook.mDsvToResource.end()) ? dit->second : nullptr;
                if (dsvR != nullptr) {
                    const D3D12_RESOURCE_DESC dd = dsvR->GetDesc();
                    auto stIt = hook.mTrackedResourceStates.find(dsvR);
                    const unsigned st = (stIt != hook.mTrackedResourceStates.end()) ? static_cast<unsigned>(stIt->second) : 0xFFFFFFFFu;
                    std::snprintf(
                        line + pos, sizeof(line) - static_cast<size_t>(pos),
                        " DSV(%p %llux%u f=%u st=0x%X)",
                        static_cast<void*>(dsvR),
                        static_cast<unsigned long long>(dd.Width), dd.Height,
                        static_cast<unsigned>(dd.Format), st
                    );
                } else {
                    std::snprintf(
                        line + pos, sizeof(line) - static_cast<size_t>(pos),
                        " DSV(untracked ptr=0x%llX)",
                        static_cast<unsigned long long>(pDepthStencilDescriptor->ptr)
                    );
                }
            }
            WriteCalibrationLine(line);
        }

        // Detect Arke's multi-RT G-buffer pass (colortex1..4 + depthtex0) only while in-world
        if (hook.mCameraUpdated && NumRenderTargetDescriptors >= 4u && pRenderTargetDescriptors != nullptr) {
            const UINT count = std::min<UINT>(NumRenderTargetDescriptors, 8u);
            ID3D12Resource* rts[8]{};
            for (UINT i = 0; i < count; ++i) {
                const D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle =
                    hook.ResolveRtvHandle(pRenderTargetDescriptors, i, RTsSingleHandleToDescriptorRange);
                auto it = hook.mRtvToResource.find(rtvHandle.ptr);
                rts[i] = (it != hook.mRtvToResource.end()) ? it->second : nullptr;
            }

            bool matchedExact = false;
            if (NumRenderTargetDescriptors == 4u && rts[0] && rts[1] && rts[2] && rts[3]) {
                const D3D12_RESOURCE_DESC d0 = rts[0]->GetDesc();
                const D3D12_RESOURCE_DESC d1 = rts[1]->GetDesc();
                const D3D12_RESOURCE_DESC d2 = rts[2]->GetDesc();
                const D3D12_RESOURCE_DESC d3 = rts[3]->GetDesc();
                if (d0.Format == DXGI_FORMAT_R8G8B8A8_UNORM &&
                    d1.Format == DXGI_FORMAT_R8G8B8A8_UNORM &&
                    d2.Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
                    d3.Format == DXGI_FORMAT_R16G16_FLOAT) {
                    matchedExact                = true;
                    hook.mFrameRes.colortex1    = rts[0];
                    hook.mFrameRes.colortex2    = rts[1];
                    hook.mFrameRes.colortex3    = rts[2];
                    hook.mFrameRes.colortex4    = rts[3];
                    hook.mFrameRes.renderWidth  = static_cast<uint32_t>(d0.Width);
                    hook.mFrameRes.renderHeight = d0.Height;

                    // Reconcile colortex0 and colortex5 from RGBA16F ping-pong pairs ([c0_m, c0_a, c3_m, c3_a, c5_m, c5_a])
                    size_t c3Idx = hook.mArkeRgba16fTargets.size();
                    for (size_t k = 0; k < hook.mArkeRgba16fTargets.size(); ++k) {
                        if (hook.mArkeRgba16fTargets[k] == hook.mFrameRes.colortex3) {
                            c3Idx = k;
                            break;
                        }
                    }

                    ID3D12Resource* c0Cand = nullptr;
                    ID3D12Resource* c5Cand = nullptr;
                    for (size_t k = 0; k < hook.mArkeRgba16fTargets.size(); ++k) {
                        ID3D12Resource* cand = hook.mArkeRgba16fTargets[k];
                        if (cand == nullptr || cand == hook.mFrameRes.colortex3) {
                            continue;
                        }
                        if (c3Idx < hook.mArkeRgba16fTargets.size() && k >= c3Idx) {
                            continue;
                        }
                        const D3D12_RESOURCE_DESC cd = cand->GetDesc();
                        if (cd.Width >= 640ull && cd.Height >= 360u && cd.Width != cd.Height &&
                            static_cast<uint32_t>(cd.Width) == hook.mFrameRes.renderWidth &&
                            cd.Height == hook.mFrameRes.renderHeight) {
                            c0Cand = cand;
                            break;
                        }
                    }
                    if (c0Cand == nullptr) {
                        for (ID3D12Resource* cand : hook.mArkeRgba16fTargets) {
                            if (cand == nullptr || cand == hook.mFrameRes.colortex3) {
                                continue;
                            }
                            const D3D12_RESOURCE_DESC cd = cand->GetDesc();
                            if (static_cast<uint32_t>(cd.Width) == hook.mFrameRes.renderWidth &&
                                cd.Height == hook.mFrameRes.renderHeight) {
                                c0Cand = cand;
                                break;
                            }
                        }
                    }

                    if (c3Idx < hook.mArkeRgba16fTargets.size() && c3Idx + 2u < hook.mArkeRgba16fTargets.size()) {
                        ID3D12Resource* mainC5 = hook.mArkeRgba16fTargets[c3Idx + 2u];
                        if (mainC5 != nullptr && mainC5 != hook.mFrameRes.colortex3 && mainC5 != c0Cand) {
                            const D3D12_RESOURCE_DESC cd = mainC5->GetDesc();
                            if (hook.mFrameRes.outputWidth == 0u ||
                                (static_cast<uint32_t>(cd.Width) == hook.mFrameRes.outputWidth &&
                                 cd.Height == hook.mFrameRes.outputHeight)) {
                                c5Cand = mainC5;
                            }
                        }
                    }
                    if (c5Cand == nullptr) {
                        for (size_t k = 0; k < hook.mArkeRgba16fTargets.size(); ++k) {
                            if (c3Idx < hook.mArkeRgba16fTargets.size() && (k <= c3Idx || k == c3Idx + 1u)) {
                                continue;
                            }
                            ID3D12Resource* cand = hook.mArkeRgba16fTargets[k];
                            if (cand == nullptr || cand == hook.mFrameRes.colortex3 || cand == c0Cand) {
                                continue;
                            }
                            const D3D12_RESOURCE_DESC cd = cand->GetDesc();
                            if (hook.mFrameRes.outputWidth == 0u ||
                                (static_cast<uint32_t>(cd.Width) == hook.mFrameRes.outputWidth &&
                                 cd.Height == hook.mFrameRes.outputHeight)) {
                                c5Cand = cand;
                                break;
                            }
                        }
                    }
                    if (c0Cand != nullptr) {
                        hook.mFrameRes.colortex0 = c0Cand;
                    }
                    if (c5Cand != nullptr) {
                        hook.mFrameRes.colortex5 = c5Cand;
                    }
                }
            }

            if (matchedExact) {
                if (pDepthStencilDescriptor != nullptr) {
                    auto dit = hook.mDsvToResource.find(pDepthStencilDescriptor->ptr);
                    if (dit != hook.mDsvToResource.end() && dit->second != nullptr) {
                        hook.mFrameRes.depthtex0 = dit->second;
                    }
                }
                if (!hook.mGbufferSeenThisFrame) {
                    const size_t qBefore = g_PendingCamQueue.size();
                    if (!g_PendingCamQueue.empty()) {
                        const PendingCameraFrame f = g_PendingCamQueue.front();
                        g_PendingCamQueue.pop_front();
                        hook.mCamera.SetCurrentCamera(
                            f.view, f.proj, f.pos, f.nearP, f.farP, f.fov, f.aspect, f.depthInverted
                        );
                        if (g_CamPopLogCount < 12) {
                            ++g_CamPopLogCount;
                            char popBuf[192]{};
                            std::snprintf(
                                popBuf, sizeof(popBuf),
                                "[CAM_POP] tid=%lu qBefore=%zu pos=(%.3f,%.3f,%.3f)",
                                static_cast<unsigned long>(GetCurrentThreadId()),
                                qBefore, f.pos[0], f.pos[1], f.pos[2]
                            );
                            WriteCalibrationLine(popBuf);
                        }
                    }
                    g_LatchedGbufferCamera    = hook.mCamera;
                    g_HasLatchedGbufferCamera = true;
                }
                hook.mGbufferSeenThisFrame = true;
            }
        }
        // Detect gbuffers_water (colortex6, colortex7 RGBA8) and snapshot pre-water opaque depth
        else if (hook.mGbufferSeenThisFrame && !hook.mDlssEvaluatedThisFrame &&
                 NumRenderTargetDescriptors == 2u && pRenderTargetDescriptors != nullptr &&
                 pDepthStencilDescriptor != nullptr) {
            const D3D12_CPU_DESCRIPTOR_HANDLE h0 = hook.ResolveRtvHandle(pRenderTargetDescriptors, 0u, RTsSingleHandleToDescriptorRange);
            const D3D12_CPU_DESCRIPTOR_HANDLE h1 = hook.ResolveRtvHandle(pRenderTargetDescriptors, 1u, RTsSingleHandleToDescriptorRange);
            auto it0 = hook.mRtvToResource.find(h0.ptr);
            auto it1 = hook.mRtvToResource.find(h1.ptr);
            ID3D12Resource* r0 = (it0 != hook.mRtvToResource.end()) ? it0->second : nullptr;
            ID3D12Resource* r1 = (it1 != hook.mRtvToResource.end()) ? it1->second : nullptr;
            if (r0 && r1 && r0 != r1 && r0 != hook.mFrameRes.colortex1 && r0 != hook.mFrameRes.colortex2 && r1 != hook.mFrameRes.colortex1 && r1 != hook.mFrameRes.colortex2) {
                const D3D12_RESOURCE_DESC d0 = r0->GetDesc();
                const D3D12_RESOURCE_DESC d1 = r1->GetDesc();
                if (d0.Format == DXGI_FORMAT_R8G8B8A8_UNORM && d1.Format == DXGI_FORMAT_R8G8B8A8_UNORM &&
                    static_cast<uint32_t>(d0.Width) == hook.mFrameRes.renderWidth && d0.Height == hook.mFrameRes.renderHeight &&
                    static_cast<uint32_t>(d1.Width) == hook.mFrameRes.renderWidth && d1.Height == hook.mFrameRes.renderHeight) {
                    hook.mFrameRes.colortex6 = r0;
                    hook.mFrameRes.colortex7 = r1;
                    if (!hook.mOpaqueDepthCopiedThisFrame) {
                        auto dit = hook.mDsvToResource.find(pDepthStencilDescriptor->ptr);
                        ID3D12Resource* srcD = (dit != hook.mDsvToResource.end() && dit->second != nullptr) ? dit->second : hook.mFrameRes.depthtex0;
                        if (srcD != nullptr) {
                            auto sit = hook.mTrackedResourceStates.find(srcD);
                            copyD0State = (sit != hook.mTrackedResourceStates.end()) ? sit->second : D3D12_RESOURCE_STATE_DEPTH_WRITE;
                            copySrcD0   = srcD;
                            hook.mOpaqueDepthCopiedThisFrame = true;
                        }
                    }
                }
            }
        }
        // Optional post-final.fsh timestamp bracket on subsequent RT switch of the same command list
        else if (hook.mDlssEvaluatedThisFrame && hook.mActiveTsFrameValid &&
                 self == hook.mActiveTsCmdList && !hook.mTsSlotHasFinal[hook.mActiveTsSlot] &&
                 hook.mTimestampHeap && hook.mTimestampReadback) {
            const uint32_t tsSlot = hook.mActiveTsSlot;
            const uint32_t qIdx   = tsSlot * kQueriesPerSlot + 13u;
            self->EndQuery(hook.mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, qIdx);
            self->ResolveQueryData(
                hook.mTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, qIdx, 1u,
                hook.mTimestampReadback.Get(), static_cast<UINT64>(qIdx) * sizeof(uint64_t)
            );
            hook.mTsSlotHasFinal[tsSlot] = true;
        }
        // Detect transition from G-buffer pass -> final.fsh (single full-res non-colortex RT, no DSV)
        if (hook.mGbufferSeenThisFrame && !hook.mDlssEvaluatedThisFrame &&
            NumRenderTargetDescriptors == 1u && pRenderTargetDescriptors != nullptr &&
            pDepthStencilDescriptor == nullptr) {
            const D3D12_CPU_DESCRIPTOR_HANDLE rt0Handle =
                hook.ResolveRtvHandle(pRenderTargetDescriptors, 0u, RTsSingleHandleToDescriptorRange);
            auto it = hook.mRtvToResource.find(rt0Handle.ptr);
            ID3D12Resource* target = (it != hook.mRtvToResource.end()) ? it->second : nullptr;
            const bool isArkeColorTex =
                (target == hook.mFrameRes.colortex0 ||
                 target == hook.mFrameRes.colortex1 ||
                 target == hook.mFrameRes.colortex2 ||
                 target == hook.mFrameRes.colortex3 ||
                 target == hook.mFrameRes.colortex4 ||
                 target == hook.mFrameRes.colortex5 ||
                 target == hook.mFrameRes.colortex6 ||
                 target == hook.mFrameRes.colortex7);
            if (target != nullptr && !isArkeColorTex) {
                const D3D12_RESOURCE_DESC td = target->GetDesc();
                const bool isFullOutputTarget =
                    IsSwapchainBuffer(hook.mSwapchainBackbuffers, target) ||
                    (hook.mFrameRes.outputWidth > 0u &&
                     static_cast<uint32_t>(td.Width) == hook.mFrameRes.outputWidth &&
                     td.Height == hook.mFrameRes.outputHeight);
                if (isFullOutputTarget) {
                    if (hook.mLastRgba16fToSrv != nullptr &&
                        hook.mLastRgba16fToSrv != hook.mFrameRes.colortex3 &&
                        hook.mLastRgba16fToSrv != hook.mFrameRes.colortex0) {
                        const D3D12_RESOURCE_DESC ld = hook.mLastRgba16fToSrv->GetDesc();
                        if (hook.mFrameRes.outputWidth > 0u &&
                            static_cast<uint32_t>(ld.Width) == hook.mFrameRes.outputWidth &&
                            ld.Height == hook.mFrameRes.outputHeight &&
                            ld.Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
                            (ld.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0) {
                            hook.mFrameRes.colortex5 = hook.mLastRgba16fToSrv;
                        }
                    }
                    hook.mDlssEvaluatedThisFrame = true;
                    savedState                   = clState;
                    triggerPostGBuffer           = true;
                }
            }
        }
    }

    if (copySrcD0 != nullptr) {
        ScopedInternalGuard guard;
        if (hook.EnsureOpaqueDepthCopy(copySrcD0)) {
            D3D12_RESOURCE_BARRIER pre[2]{}; uint32_t pn = 0u;
            if (copyD0State != D3D12_RESOURCE_STATE_COPY_SOURCE) {
                pre[pn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; pre[pn].Transition.pResource = copySrcD0; pre[pn].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; pre[pn].Transition.StateBefore = copyD0State; pre[pn].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE; ++pn;
            }
            if (hook.mOpaqueDepthState != D3D12_RESOURCE_STATE_COPY_DEST) {
                pre[pn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; pre[pn].Transition.pResource = hook.mOpaqueDepthTex.Get(); pre[pn].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; pre[pn].Transition.StateBefore = hook.mOpaqueDepthState; pre[pn].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST; ++pn;
            }
            if (pn > 0u) self->ResourceBarrier(pn, pre);
            self->CopyResource(hook.mOpaqueDepthTex.Get(), copySrcD0);
            D3D12_RESOURCE_BARRIER post[2]{}; uint32_t qn = 0u;
            if (copyD0State != D3D12_RESOURCE_STATE_COPY_SOURCE) {
                post[qn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; post[qn].Transition.pResource = copySrcD0; post[qn].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; post[qn].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE; post[qn].Transition.StateAfter = copyD0State; ++qn;
            }
            post[qn].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; post[qn].Transition.pResource = hook.mOpaqueDepthTex.Get(); post[qn].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; post[qn].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST; post[qn].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE; ++qn;
            self->ResourceBarrier(qn, post);
            hook.mOpaqueDepthState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
    }

    if (triggerPostGBuffer) {
        hook.ExecuteLightingAndDLSSRR(self);
        hook.RestoreCommandListState(self, savedState);
    }

    hook.mOrigOMSetRenderTargets(
        self, NumRenderTargetDescriptors, pRenderTargetDescriptors,
        RTsSingleHandleToDescriptorRange, pDepthStencilDescriptor
    );
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookPresent(
    IDXGISwapChain* self,
    UINT            SyncInterval,
    UINT            Flags
) {
    auto& hook = Instance();
    if (g_InternalCallDepth > 0) {
        return hook.mOrigPresent(self, SyncInterval, Flags);
    }

    bool                needAttachStreamline = false;
    bool                needQueryOptimal     = false;
    uint32_t            optOutW              = 0u;
    uint32_t            optOutH              = 0u;
    DeviceReadyCallback readyCbToInvoke;
    ID3D12Device*       deviceForReadyCb     = nullptr;
    bool                shouldCapture        = false;
    bool                shouldPoll           = false;
    double              presentMs            = 0.0;
    uint32_t            curFrameIdx          = 0u;
    DXGI_FORMAT         swapFmt              = DXGI_FORMAT_UNKNOWN;
    bool                tsReadyToRead        = false;
    uint32_t            tsReadSlot           = 0u;
    bool                tsHasFinal           = false;
    UINT64              tsFreq               = 0ull;
    ID3D12Resource*     tsRbRes              = nullptr;

    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);

    {
        std::lock_guard<std::mutex> lock(hook.mMutex);

        if (hook.mQpcFreq.QuadPart == 0) {
            QueryPerformanceFrequency(&hook.mQpcFreq);
        }
        if (hook.mHasPrevQpc && hook.mQpcFreq.QuadPart > 0) {
            presentMs =
                static_cast<double>(nowQpc.QuadPart - hook.mPrevPresentQpc.QuadPart) * 1000.0 /
                static_cast<double>(hook.mQpcFreq.QuadPart);
        }
        hook.mPrevPresentQpc = nowQpc;
        hook.mHasPrevQpc     = true;

        if (hook.mSwapChain == nullptr) {
            self->QueryInterface(IID_PPV_ARGS(&hook.mSwapChain));
        }
        if (hook.mDevice == nullptr && hook.mSwapChain != nullptr) {
            Microsoft::WRL::ComPtr<ID3D12Device> swapDev;
            if (SUCCEEDED(hook.mSwapChain->GetDevice(IID_PPV_ARGS(&swapDev)))) {
                hook.mDevice = swapDev.Get();
            }
        }

        if (hook.mSwapChain != nullptr) {
            DXGI_SWAP_CHAIN_DESC1 scDesc{};
            if (SUCCEEDED(hook.mSwapChain->GetDesc1(&scDesc))) {
                const bool sizeChanged = (hook.mFrameRes.outputWidth != scDesc.Width ||
                                          hook.mFrameRes.outputHeight != scDesc.Height);
                hook.mFrameRes.outputWidth  = scDesc.Width;
                hook.mFrameRes.outputHeight = scDesc.Height;
                swapFmt                     = scDesc.Format;

                if (sizeChanged || hook.mSwapchainBackbuffers.empty()) {
                    hook.mSwapchainBackbuffers.clear();
                    for (UINT i = 0; i < scDesc.BufferCount; ++i) {
                        Microsoft::WRL::ComPtr<ID3D12Resource> bb;
                        if (SUCCEEDED(hook.mSwapChain->GetBuffer(i, IID_PPV_ARGS(&bb)))) {
                            hook.mSwapchainBackbuffers.push_back(bb.Get());
                        }
                    }
                    hook.mResetDlssHistory = true;
                }
            }
        }

        if (!hook.mDeviceAttached && hook.mDevice != nullptr && hook.mStreamline != nullptr) {
            hook.mDeviceAttached = true;
            needAttachStreamline = true;
            if (hook.mFrameRes.outputWidth > 0u && hook.mFrameRes.renderWidth == 0u) {
                needQueryOptimal = true;
                optOutW          = hook.mFrameRes.outputWidth;
                optOutH          = hook.mFrameRes.outputHeight;
            }
        }

        ++hook.mFrameIndex;
        curFrameIdx = hook.mFrameIndex;
        if (hook.mCameraUpdated) {
            ++hook.mFramesSinceCamera;
            ++hook.mFramesSinceCamPush;
            if (hook.mFramesSinceCamPush > 15u) {
                hook.mCameraUpdated     = false;
                hook.mFramesSinceCamera = 0u;
                hook.mResetDlssHistory  = true;
                g_PendingCamQueue.clear();
                RenderDragonFrontend::Instance().SetLastFrameSpliced(false, false, false, false);
                RenderDragonFrontend::Instance().OnBeforeResize();
                if (hook.mServices.logInfo != nullptr) {
                    hook.mServices.logInfo("[RD_MENU] Camera idle >15 frames; disarmed world splice for main menu");
                }
            }
        }
        if (hook.mRtvDescriptorSize == 0u && hook.mDevice != nullptr) {
            hook.mRtvDescriptorSize = hook.mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        }
        if (hook.mFrameIndex == 1u && hook.mServices.logInfo != nullptr) {
            hook.mServices.logInfo("VanillaRT: first SwapChain::Present observed");
        }
        if (hook.mCalibCapturing) {
            char summary[512]{};
            std::snprintf(
                summary, sizeof(summary),
                "[FRAME_SUMMARY] frame=%u out=%ux%u render=%ux%u "
                "c0=%p c1=%p c2=%p c3=%p c4=%p c5=%p d0=%p complete=%d camUpd=%d trig=%u dlssOk=%d tlas=%u emit=%u",
                hook.mFrameIndex,
                hook.mFrameRes.outputWidth, hook.mFrameRes.outputHeight,
                hook.mFrameRes.renderWidth, hook.mFrameRes.renderHeight,
                static_cast<void*>(hook.mFrameRes.colortex0),
                static_cast<void*>(hook.mFrameRes.colortex1),
                static_cast<void*>(hook.mFrameRes.colortex2),
                static_cast<void*>(hook.mFrameRes.colortex3),
                static_cast<void*>(hook.mFrameRes.colortex4),
                static_cast<void*>(hook.mFrameRes.colortex5),
                static_cast<void*>(hook.mFrameRes.depthtex0),
                hook.mFrameRes.IsComplete() ? 1 : 0,
                hook.mCameraUpdated ? 1 : 0,
                hook.mTriggerCount,
                hook.mLastDlssOk ? 1 : 0,
                hook.mActiveTlasInstances,
                hook.mActiveEmissiveCount
            );
            WriteCalibrationLine(summary);
            hook.mCalibCapturing = false;
            hook.mCalibFrameDone = true;
        } else if (!hook.mCalibFrameDone && hook.mCameraUpdated && hook.mFramesSinceCamera == 60u) {
            hook.mCalibCapturing    = true;
            hook.mCalibLinesInFrame = 0u;
            char hdr[160]{};
            std::snprintf(
                hdr, sizeof(hdr),
                "[FRAME_BEGIN] frame=%u trigger=inWorld60 out=%ux%u render=%ux%u",
                hook.mFrameIndex,
                hook.mFrameRes.outputWidth, hook.mFrameRes.outputHeight,
                hook.mFrameRes.renderWidth, hook.mFrameRes.renderHeight
            );
            WriteCalibrationLine(hdr);
        }
        // Zero jitter until projection-matrix jitter injection is active in Bedrock/Arke
        hook.mCurrJitter = camera::JitterSample{};

        if (!hook.mDeviceReadyFired && hook.mDevice != nullptr && hook.mDeviceReadyCb) {
            hook.mDeviceReadyFired = true;
            readyCbToInvoke        = hook.mDeviceReadyCb;
            deviceForReadyCb       = hook.mDevice;
        }

        if (hook.mActiveTsFrameValid) {
            ++hook.mTimestampWriteIdx;
            hook.mActiveTsFrameValid = false;
            hook.mActiveTsCmdList    = nullptr;
        }
        if (hook.mTimestampWriteIdx >= 3u && hook.mTimestampReadback && hook.mGpuTimestampFreq > 0ull) {
            const uint32_t candidate = (hook.mTimestampWriteIdx - 3u) % kTimestampRingSlots;
            if (hook.mTsSlotExecuted[candidate]) {
                tsReadyToRead                  = true;
                tsReadSlot                     = candidate;
                tsHasFinal                     = hook.mTsSlotHasFinal[candidate];
                tsFreq                         = hook.mGpuTimestampFreq;
                tsRbRes                        = hook.mTimestampReadback.Get();
                hook.mTsSlotExecuted[candidate] = false;
                hook.mTsSlotHasFinal[candidate] = false;
            }
        }

        shouldCapture = hook.mCaptureActive;
        shouldPoll    = (!hook.mCaptureActive && !hook.mBenchActive && (hook.mFrameIndex % 15u == 0u));

        if (!hook.mGbufferSeenThisFrame && !RenderDragonFrontend::Instance().IsRenderDragonPrimary()) {
            g_PendingCamQueue.clear();
        }
        g_HasLatchedGbufferCamera    = false;
        hook.mLastRgba16fToSrv       = nullptr;
        hook.mGbufferSeenThisFrame       = false;
        hook.mDlssEvaluatedThisFrame     = false;
        hook.mOpaqueDepthCopiedThisFrame = false;
        for (auto it = g_DeferredOpaqueDepths.begin(); it != g_DeferredOpaqueDepths.end();) {
            if (it->framesLeft > 1u) {
                --it->framesLeft;
                ++it;
            } else {
                it = g_DeferredOpaqueDepths.erase(it);
            }
        }
    }

    RenderDragonFrontend::Instance().InitializeOnce();
    RenderDragonFrontend::Instance().SetDevice(hook.mDevice);
    RenderDragonFrontend::Instance().OnPresent(curFrameIdx);
    RenderDragonDumper::Instance().OnPresent(
        hook.mDevice, curFrameIdx, hook.mFrameRes.outputWidth, hook.mFrameRes.outputHeight, swapFmt
    );

    if (SyncSettingsStoreToStreamline(hook.mStreamline)) {
        ID3D12Device*       dev = nullptr;
        ID3D12CommandQueue* q   = nullptr;
        {
            std::lock_guard<std::mutex> lock(hook.mMutex);
            dev                    = hook.mDevice;
            q                      = hook.mCommandQueue;
            hook.mResetDlssHistory = true;
            g_ReloadCooldownFrames = 8u;
        }
        uint32_t vramBefore = 0u, vramAfter = 0u, vramBudget = 0u;
        QueryLocalVramMb(dev, vramBefore, vramBudget);
        FlushCommandQueueIdle(dev, q);
        if (hook.mStreamline != nullptr) {
            hook.mStreamline->FreeViewportResources();
        }
        if (hook.mStateTracker != nullptr) {
            hook.mStateTracker->DeferReleaseScaledResources();
            hook.mStateTracker->DeferReleaseResources();
            for (uint32_t i = 0u; i < 4u; ++i) {
                hook.mStateTracker->TickDeferredReleases();
            }
        }
        QueryLocalVramMb(dev, vramAfter, vramBudget);
        char swBuf[224]{};
        std::snprintf(
            swBuf, sizeof(swBuf),
            "[DLSS_SWITCH_FREE] hooks=%d free1=%d off=%d free2=%d vram=%uMB->%uMB/%uMB",
            (hook.mStreamline && hook.mStreamline->HasPresentHooks()) ? 1 : 0,
            hook.mStreamline ? hook.mStreamline->LastFreeRes1() : -1,
            hook.mStreamline ? hook.mStreamline->LastFreeOffRes() : -1,
            hook.mStreamline ? hook.mStreamline->LastFreeRes2() : -1,
            vramBefore, vramAfter, vramBudget
        );
        WriteCalibrationLine(swBuf);
    }

    // One-click F8 overlay CSV benchmark trigger
    if (const uint32_t benchReq = core::SettingsStore::Instance().ConsumeBenchmarkRequest(); benchReq > 0u) {
        char tmpDir[MAX_PATH]{};
        vanillart::core::GetLogDirA(MAX_PATH, tmpDir);
        std::lock_guard<std::mutex> lock(hook.mMutex);
        if (!hook.mBenchActive) {
            hook.mBenchCsvPath      = std::string(tmpDir) + "vanillart_bench.csv";
            hook.mBenchTargetFrames = benchReq;
            hook.mBenchRows.clear();
            hook.mBenchRows.reserve(benchReq);
            hook.mBenchActive       = true;
        }
    }

    // Flush completed GPU timestamp ring slot from 3 frames ago (zero stalls) and record benchmark CSV
    double tlasMs     = 0.0;
    double dsMs       = 0.0;
    double b0Ms       = 0.0;
    double b1VisMs    = 0.0;
    double b2TraceMs  = 0.0;
    double b3ResMs    = 0.0;
    double b4vMs      = 0.0;
    double b4aMs      = 0.0;
    double b4bMs      = 0.0;
    double b4CompMs   = 0.0;
    double rayqueryMs = 0.0;
    double dlssRrMs   = 0.0;
    double c2TransMs  = 0.0;
    double postMs     = 0.0;
    double finalMs    = 0.0;
    if (tsReadyToRead && tsRbRes != nullptr && tsFreq > 0ull) {
        const uint32_t    qBase = tsReadSlot * kQueriesPerSlot;
        const D3D12_RANGE rbRange{
            static_cast<SIZE_T>(qBase) * sizeof(uint64_t),
            static_cast<SIZE_T>(qBase + kQueriesPerSlot) * sizeof(uint64_t)
        };
        const D3D12_RANGE emptyWrite{ 0u, 0u };
        uint64_t*         tsPtr = nullptr;
        if (SUCCEEDED(tsRbRes->Map(0u, &rbRange, reinterpret_cast<void**>(&tsPtr))) && tsPtr != nullptr) {
            const uint64_t* q    = tsPtr + qBase;
            const double    toMs = 1000.0 / static_cast<double>(tsFreq);
            auto dt = [&](uint32_t a, uint32_t b) noexcept {
                return (q[a] > 0ull && q[b] > q[a]) ? static_cast<double>(q[b] - q[a]) * toMs : 0.0;
            };
            tlasMs     = dt(0u, 1u);
            dsMs       = dt(1u, 2u);
            b0Ms       = dt(2u, 3u);
            b1VisMs    = dt(3u, 4u);
            b2TraceMs  = dt(4u, 5u);
            b3ResMs    = dt(5u, 6u);
            b4vMs      = dt(6u, 7u);
            b4aMs      = dt(7u, 8u);
            b4bMs      = dt(8u, 9u);
            b4CompMs   = b4vMs + b4aMs + b4bMs;
            rayqueryMs = dt(1u, 9u);
            dlssRrMs   = dt(9u, 10u);
            c2TransMs  = dt(10u, 11u);
            postMs     = dt(11u, 12u);
            if (tsHasFinal) {
                finalMs = dt(12u, 13u);
            }
            tsRbRes->Unmap(0u, &emptyWrite);
        }
    }

    // Publish lightweight smoothed telemetry snapshot for the F8 ImGui overlay (~every 4 frames)
    {
        static uint32_t sTeleCounter = 0u;
        if ((++sTeleCounter & 3u) == 0u || overlay::ImGuiOverlay::Instance().IsVisible()) {
            ID3D12Device* tDev = nullptr;
            uint32_t tTlas = 0u, tEmit = 0u, tOutW = 0u, tOutH = 0u;
            {
                std::lock_guard<std::mutex> lock(hook.mMutex);
                tDev  = hook.mDevice;
                tTlas = hook.mActiveTlasInstances;
                tEmit = hook.mActiveEmissiveCount;
                tOutW = hook.mFrameRes.outputWidth;
                tOutH = hook.mFrameRes.outputHeight;
            }
            uint32_t tVramUsed = 0u, tVramBudget = 0u;
            QueryLocalVramMb(tDev, tVramUsed, tVramBudget);
            core::SettingsStore::Instance().ApplyLowVramDefaultsIfFirstRun(tVramBudget);
            core::TelemetrySnapshot ts{};
            ts.presentMs     = presentMs;
            ts.fps           = (presentMs > 0.1) ? (1000.0 / presentMs) : 0.0;
            ts.tlasMs        = tlasMs;
            ts.dsMs          = dsMs;
            ts.b0Ms          = b0Ms;
            ts.b1VisMs       = b1VisMs;
            ts.b2TraceMs     = b2TraceMs;
            ts.b3ResMs       = b3ResMs;
            ts.b4CompMs      = b4CompMs;
            ts.dlssMs        = dlssRrMs;
            ts.c2TransMs     = c2TransMs;
            ts.postMs        = postMs;
            ts.finalMs       = finalMs;
            ts.streamerMs    = g_LastCpuStreamerMs.load(std::memory_order_relaxed);
            ts.vramUsageMb   = tVramUsed;
            ts.vramBudgetMb  = tVramBudget;
            ts.renderW       = g_LoggedRenderW;
            ts.renderH       = g_LoggedRenderH;
            ts.outputW       = tOutW;
            ts.outputH       = tOutH;
            ts.activeTlas    = tTlas;
            ts.activeEmit    = tEmit;
            ts.eyeMedium     = core::SettingsStore::Instance().EyeMedium();
            core::SettingsStore::Instance().UpdateTelemetry(ts);
        }
    }

    // Embedded Hitch Profiler: automatically log any frame > 16.67 ms with per-GPU-function breakdown
    if (presentMs > 16.67) {
        double cPre = 0.0, cDxr = 0.0, cPres = 0.0;
        uint32_t hTlas = 0u, hEmit = 0u;
        ID3D12Device* hDev = nullptr;
        {
            std::lock_guard<std::mutex> lock(hook.mMutex);
            cPre  = hook.mLastCpuPreDxrMs;
            cDxr  = hook.mLastCpuDxrMs;
            cPres = hook.mLastCpuPresentMs;
            hTlas = hook.mActiveTlasInstances;
            hEmit = hook.mActiveEmissiveCount;
            hDev  = hook.mDevice;
        }
        static uint32_t sCachedVramUsedMb = 0u, sCachedVramBudgetMb = 0u, sVramPollTick = 0u;
        if ((sVramPollTick++ & 31u) == 0u) {
            QueryLocalVramMb(hDev, sCachedVramUsedMb, sCachedVramBudgetMb);
        }
        const uint32_t hVramUsedMb = sCachedVramUsedMb, hVramBudgetMb = sCachedVramBudgetMb;
        const double cStream = g_LastCpuStreamerMs.exchange(0.0, std::memory_order_relaxed);
        const double gpuTotalMs = tlasMs + dsMs + rayqueryMs + dlssRrMs + c2TransMs + postMs + finalMs;
        const char* culprit = "HOST_SYNC/DWM";
        if (presentMs > 25.0 && (gpuTotalMs + cDxr + cStream) < presentMs * 0.55) {
            culprit = "HOST_BEDROCK/ARKE";
        } else {
            double maxStage = 6.0;
            if (rayqueryMs > maxStage) { maxStage = rayqueryMs; culprit = "GPU_RAYQUERY"; }
            if (tlasMs     > maxStage) { maxStage = tlasMs;     culprit = "GPU_TLAS"; }
            if (dlssRrMs   > maxStage) { maxStage = dlssRrMs;   culprit = "GPU_DLSS"; }
            if (c2TransMs  > maxStage) { maxStage = c2TransMs;  culprit = "GPU_TRANSLUCENT"; }
            if (postMs     > maxStage) { maxStage = postMs;     culprit = "GPU_POST"; }
            if (finalMs    > maxStage) { maxStage = finalMs;    culprit = "GPU_FINAL"; }
            if (cPre       > maxStage) { maxStage = cPre;       culprit = "CPU_PREDXR"; }
            if (cDxr       > maxStage) { maxStage = cDxr;       culprit = "CPU_DXR"; }
            if (cPres      > maxStage) { maxStage = cPres;      culprit = "CPU_PRESENT"; }
            if (cStream    > maxStage) { maxStage = cStream;    culprit = "CPU_STREAMER"; }
        }

        static std::ofstream sHitchLog;
        if (!sHitchLog.is_open()) {
            char tmpDir[MAX_PATH]{};
            vanillart::core::GetLogDirA(MAX_PATH, tmpDir);
            sHitchLog.open(std::string(tmpDir) + "vanillart_hitch.log", std::ios::trunc);
            if (sHitchLog.is_open()) {
                sHitchLog << "frame,present_ms,culprit,tlas_ms,ds_ms,b0_ms,b1_vis_ms,b2_trace_ms,b3_res_ms,b4_comp_ms,rayquery_ms,dlss_ms,c2_trans_ms,post_ms,final_ms,cpu_predxr_ms,cpu_dxr_ms,cpu_present_ms,cpu_streamer_ms,tlas,emit,vram_mb,budget_mb\n";
            }
        }
        if (sHitchLog.is_open()) {
            char hBuf[512]{};
            std::snprintf(
                hBuf, sizeof(hBuf),
                "%u,%.2f,%s,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%u,%u,%u\n",
                curFrameIdx, presentMs, culprit, tlasMs, dsMs, b0Ms, b1VisMs, b2TraceMs, b3ResMs, b4CompMs,
                rayqueryMs, dlssRrMs, c2TransMs, postMs, finalMs,
                cPre, cDxr, cPres, cStream, hTlas, hEmit, hVramUsedMb, hVramBudgetMb
            );
            sHitchLog << hBuf;
            if (presentMs > 500.0) {
                sHitchLog.flush();
            }
        }
    } else {
        g_LastCpuStreamerMs.store(0.0, std::memory_order_relaxed);
    }

    if (presentMs > 0.0 && hook.mBenchActive) {
        std::vector<PerfSampleRow> flushRows;
        std::string                flushPath;
        {
            std::lock_guard<std::mutex> lock(hook.mMutex);
            if (hook.mBenchActive && (b4CompMs > 0.0 || dlssRrMs > 0.0)) {
                hook.mBenchRows.push_back(PerfSampleRow{
                    curFrameIdx,
                    presentMs,
                    tlasMs,
                    dsMs,
                    b0Ms,
                    b1VisMs,
                    b2TraceMs,
                    b3ResMs,
                    b4CompMs,
                    b4vMs,
                    b4aMs,
                    b4bMs,
                    rayqueryMs,
                    dlssRrMs,
                    c2TransMs,
                    postMs,
                    finalMs,
                    hook.mLastCpuPreDxrMs,
                    hook.mLastCpuDxrMs,
                    hook.mLastCpuPresentMs
                });
                if (hook.mBenchRows.size() >= hook.mBenchTargetFrames) {
                    flushRows          = std::move(hook.mBenchRows);
                    flushPath          = hook.mBenchCsvPath;
                    hook.mBenchRows.clear();
                    hook.mBenchActive  = false;
                }
            }
            hook.mLastCpuPreDxrMs  = 0.0;
            hook.mLastCpuDxrMs     = 0.0;
            hook.mLastCpuPresentMs = 0.0;
        }
        if (!flushRows.empty() && !flushPath.empty()) {
            std::ofstream csvOut(flushPath, std::ios::trunc);
            if (csvOut.is_open()) {
                csvOut << "frame_idx,present_ms,tlas_ms,ds_ms,b0_ms,b1_vis_ms,b2_trace_ms,b3_res_ms,b4_comp_ms,b4v_ms,b4a_ms,b4b_ms,rayquery_ms,dlss_rr_ms,c2_trans_ms,post_ms,final_ms,cpu_predxr_ms,cpu_dxr_ms,cpu_present_ms\n";
                char rowBuf[448]{};
                for (const PerfSampleRow& r : flushRows) {
                    std::snprintf(
                        rowBuf, sizeof(rowBuf),
                        "%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f\n",
                        r.frameIdx, r.presentMs, r.tlasMs, r.dsMs, r.b0Ms, r.b1VisMs, r.b2TraceMs, r.b3ResMs, r.b4CompMs,
                        r.b4vMs, r.b4aMs, r.b4bMs,
                        r.rayqueryMs, r.dlssRrMs, r.c2TransMs, r.postMs, r.finalMs,
                        r.cpuPreDxrMs, r.cpuDxrMs, r.cpuPresentMs
                    );
                    csvOut << rowBuf;
                }
            }
            std::error_code ec;
            std::filesystem::remove(
                GetTempBenchTriggerPath(), ec
            );
            std::ofstream doneF(flushPath + ".done", std::ios::trunc);
            if (doneF.is_open()) {
                doneF << "rows=" << flushRows.size() << "\n";
            }
        }
    }

    if (shouldCapture) {
        hook.CaptureFrameBeforePresent();
    } else if (shouldPoll) {
        hook.PollControlFiles();
    }

    if (needAttachStreamline && hook.mStreamline != nullptr && hook.mDevice != nullptr) {
        ScopedInternalGuard guard;
        if (hook.mStreamline->EnsureInitialized(hook.mServices.logInfo)) {
            Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
            if (hook.mSwapChain != nullptr) {
                Microsoft::WRL::ComPtr<IDXGIFactory> fac;
                if (SUCCEEDED(hook.mSwapChain->GetParent(IID_PPV_ARGS(&fac)))) {
                    fac->EnumAdapters(0, &adapter);
                }
            }
            if (hook.mStreamline->AttachD3D12Device(hook.mDevice, adapter.Get())) {
                if (hook.mServices.logInfo) {
                    hook.mServices.logInfo("[VanillaRT] Streamline DLSS-RR attached to D3D12 device");
                }
            } else if (hook.mServices.logWarn) {
                hook.mServices.logWarn("[VanillaRT] Streamline DLSS-RR not supported or AttachD3D12Device failed");
            }
        }
        if (needQueryOptimal) {
            uint32_t rw = 0u;
            uint32_t rh = 0u;
            hook.mStreamline->QueryOptimalSettings(optOutW, optOutH, rw, rh);
            std::lock_guard<std::mutex> lock(hook.mMutex);
            if (hook.mFrameRes.renderWidth == 0u) {
                hook.mFrameRes.renderWidth  = rw;
                hook.mFrameRes.renderHeight = rh;
            }
        }
    }

    if (readyCbToInvoke && deviceForReadyCb != nullptr) {
        ScopedInternalGuard guard;
        readyCbToInvoke(deviceForReadyCb);
    }

    if (hook.mStateTracker != nullptr) {
        hook.mStateTracker->TickDeferredReleases();
    }

    // In-game F8 D3D12 ImGui Settings & Telemetry Overlay (rendered directly onto the swapchain backbuffer)
    {
        ID3D12Device*       ovDev = nullptr;
        ID3D12CommandQueue* ovQ   = nullptr;
        {
            std::lock_guard<std::mutex> lock(hook.mMutex);
            ovDev = hook.mDevice;
            ovQ   = hook.mCommandQueue;
        }
        if (ovDev != nullptr && ovQ != nullptr && !IsProcessTerminating()) {
            ScopedInternalGuard guard;
            overlay::ImGuiOverlay::Instance().RenderOnPresent(ovDev, ovQ, self);
        }
    }

    if (hook.mStreamline != nullptr && !IsProcessTerminating()) {
        hook.mStreamline->OnBeforePresent(self, SyncInterval, Flags);
    }
    LARGE_INTEGER presQpc0{}, presQpc1{};
    QueryPerformanceCounter(&presQpc0);
    const HRESULT hr = hook.mOrigPresent(self, SyncInterval, Flags);
    QueryPerformanceCounter(&presQpc1);
    if (hook.mStreamline != nullptr && !IsProcessTerminating()) {
        hook.mStreamline->OnAfterPresent(Flags);
    }
    {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        if (hook.mQpcFreq.QuadPart > 0) {
            hook.mLastCpuPresentMs =
                static_cast<double>(presQpc1.QuadPart - presQpc0.QuadPart) * 1000.0 /
                static_cast<double>(hook.mQpcFreq.QuadPart);
        }
    }
    if (FAILED(hr)) {
        bool     shouldLog = false;
        uint32_t frameIdx  = 0u;
        uint32_t tlasCnt   = 0u;
        uint32_t emitCnt   = 0u;
        HRESULT  reason    = S_OK;
        {
            std::lock_guard<std::mutex> lock(hook.mMutex);
            if (!hook.mDeviceRemovedLogged) {
                hook.mDeviceRemovedLogged = true;
                shouldLog                 = true;
                frameIdx                  = hook.mFrameIndex;
                tlasCnt                   = hook.mActiveTlasInstances;
                emitCnt                   = hook.mActiveEmissiveCount;
                if (hook.mDevice != nullptr) {
                    reason = hook.mDevice->GetDeviceRemovedReason();
                }
            }
        }
        if (shouldLog) {
            char errBuf[256]{};
            std::snprintf(
                errBuf, sizeof(errBuf),
                "[PRESENT_ERR] hr=0x%08lX reason=0x%08lX frame=%u tlas=%u emit=%u",
                static_cast<unsigned long>(hr),
                static_cast<unsigned long>(reason),
                frameIdx,
                tlasCnt,
                emitCnt
            );
            WriteCalibrationLine(errBuf);
            if (hook.mDevice != nullptr) {
                Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedData> dred;
                if (SUCCEEDED(hook.mDevice->QueryInterface(IID_PPV_ARGS(&dred))) && dred) {
                    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT bo{};
                    if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&bo))) {
                        uint32_t listCount = 0u;
                        for (const D3D12_AUTO_BREADCRUMB_NODE* n = bo.pHeadAutoBreadcrumbNode; n != nullptr && listCount < 64u; n = n->pNext, ++listCount) {
                            const uint32_t last  = (n->pLastBreadcrumbValue != nullptr) ? *n->pLastBreadcrumbValue : 0u;
                            if (last >= n->BreadcrumbCount) continue; // fully completed list
                            char nb[512]{};
                            char nameA[96]{};
                            if (n->pCommandListDebugNameW != nullptr) {
                                WideCharToMultiByte(CP_UTF8, 0, n->pCommandListDebugNameW, -1, nameA, sizeof(nameA) - 1, nullptr, nullptr);
                            }
                            std::snprintf(nb, sizeof(nb),
                                "[DRED_BREADCRUMB] list=%s lastBreadcrumb=%u count=%u",
                                nameA[0] ? nameA : "(unnamed)", last, n->BreadcrumbCount);
                            WriteCalibrationLine(nb);
                            if (n->pCommandHistory != nullptr) {
                                const uint32_t lo = (last > 3u) ? last - 3u : 0u;
                                const uint32_t hi = std::min<uint32_t>(n->BreadcrumbCount, last + 4u);
                                for (uint32_t i = lo; i < hi; ++i) {
                                    char ob[128]{};
                                    std::snprintf(ob, sizeof(ob), "[DRED_OP] idx=%u op=%d%s",
                                        i, static_cast<int>(n->pCommandHistory[i]), (i == last) ? " <-- next/hung" : "");
                                    WriteCalibrationLine(ob);
                                }
                            }
                        }
                    }
                    D3D12_DRED_PAGE_FAULT_OUTPUT pf{};
                    if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&pf)) && pf.PageFaultVA != 0ull) {
                        char pb[128]{};
                        std::snprintf(pb, sizeof(pb), "[DRED_PAGEFAULT] VA=0x%llX",
                            static_cast<unsigned long long>(pf.PageFaultVA));
                        WriteCalibrationLine(pb);
                    }
                }
            }
            if (hook.mServices.logError != nullptr) {
                hook.mServices.logError(errBuf);
            }
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D12ArkeHook::HookResizeBuffers(
    IDXGISwapChain* self,
    UINT            BufferCount,
    UINT            Width,
    UINT            Height,
    DXGI_FORMAT     NewFormat,
    UINT            SwapChainFlags
) {
    auto& hook = Instance();
    if (g_InternalCallDepth > 0) {
        return hook.mOrigResizeBuffers(self, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    }

    ID3D12Device*       preDev = nullptr;
    ID3D12CommandQueue* preQ   = nullptr;
    {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        preDev = hook.mDevice;
        preQ   = hook.mCommandQueue;
    }
    if (!IsProcessTerminating()) {
        overlay::ImGuiOverlay::Instance().OnBeforeResize();
        RenderDragonFrontend::Instance().OnBeforeResize();
    }
    if (!IsProcessTerminating()) {
        // w48: Always flush and release sized resources on ResizeBuffers (UWP Bedrock passes Width=0, Height=0!)
        FlushCommandQueueIdle(preDev, preQ);
        hook.ReleaseRdSpliceResources();
        g_FinalPostPass.DeferReleaseSizedResources();
        if (hook.mStateTracker != nullptr) {
            hook.mStateTracker->DeferReleaseScaledResources();
        }
        if (hook.mStreamline != nullptr) {
            hook.mStreamline->FreeViewportResources();
        }
    }

    const HRESULT hr = hook.mOrigResizeBuffers(self, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    if (SUCCEEDED(hr)) {
        {
            std::lock_guard<std::mutex> lock(hook.mMutex);
            hook.mSwapchainBackbuffers.clear();
            hook.mArkeRgba16fTargets.clear();
            g_PendingCamQueue.clear();
            g_RdNeedsCamDrain.store(true, std::memory_order_release);
            hook.mTrackedResourceStates.clear();
            hook.mCmdListStates.clear();
            hook.mFrameRes.colortex0    = nullptr;
            hook.mFrameRes.colortex1    = nullptr;
            hook.mFrameRes.colortex2    = nullptr;
            hook.mFrameRes.colortex3    = nullptr;
            hook.mFrameRes.colortex4    = nullptr;
            hook.mFrameRes.colortex5    = nullptr;
            hook.mFrameRes.colortex6    = nullptr;
            hook.mFrameRes.colortex7    = nullptr;
            hook.mFrameRes.depthtex0    = nullptr;
            hook.mOpaqueDepthCopiedThisFrame = false;
            hook.mOpaqueDepthTex.Reset();
            hook.mOpaqueDepthW          = 0u;
            hook.mOpaqueDepthH          = 0u;
            g_DeferredOpaqueDepths.clear();
            hook.mFrameRes.renderWidth  = 0u;
            hook.mFrameRes.renderHeight = 0u;
            hook.mFrameRes.outputWidth  = Width;
            hook.mFrameRes.outputHeight = Height;
            hook.mResetDlssHistory       = true;
            hook.mLastRgba16fToSrv       = nullptr;
            hook.mGbufferSeenThisFrame   = false;
            hook.mDlssEvaluatedThisFrame = false;
            g_HasLatchedGbufferCamera    = false;
            g_HasArkeRgba16fBurst        = false;
            g_ReloadCooldownFrames       = 8u;
            g_PendingCamQueue.clear();
            if (hook.mStateTracker != nullptr) {
                hook.mStateTracker->DeferReleaseScaledResources();
            }
            hook.mCaptureReadback.Reset();
            hook.mCaptureReadbackBytes   = 0ull;
            hook.mHdrReadbackC0.Reset();
            hook.mHdrBytesC0             = 0ull;
            hook.mHdrReadbackC5.Reset();
            hook.mHdrBytesC5             = 0ull;
            hook.mCamera.InvalidateHistory();
        }
        if (hook.mStateTracker != nullptr) {
            hook.mStateTracker->DeferReleaseResources();
        }
    }

    return hr;
}

bool D3D12ArkeHook::EnsureOpaqueDepthCopy(ID3D12Resource* srcDepth) {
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
} // namespace vanillart::hook
