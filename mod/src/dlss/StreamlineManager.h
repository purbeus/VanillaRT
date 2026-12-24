#pragma once

#include "ContractABI.h"
#include "camera/HaltonJitter.h"

#include <cstdint>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <string>

#ifndef VIBRANTPT_LEGACY_RR
#define VIBRANTPT_LEGACY_RR 1
#endif

#ifdef VIBRANTPT_HAS_STREAMLINE
#include <sl.h>
#include <sl_consts.h>
#include <sl_dlss.h>
#include <sl_reflex.h>
#include <sl_dlss_d.h>
#else
namespace sl {
enum class DLSSMode : uint32_t {
    eOff = 0,
    eMaxPerformance = 1,
    eBalanced = 2,
    eMaxQuality = 3,
    eUltraPerformance = 4,
    eUltraQuality = 5,
    eDLAA = 6,
    eCount = 7
};
} // namespace sl
#endif

namespace vibrantpt::dlss {

/// Manages NVIDIA Streamline SDK lifecycle and DLSS Ray Reconstruction (sl::kFeatureDLSS_RR).
/// Loads sl.interposer.dll dynamically so the mod operates cleanly even if Streamline DLLs are absent.
class StreamlineManager {
public:
    StreamlineManager() = default;
    ~StreamlineManager();

    StreamlineManager(const StreamlineManager&)            = delete;
    StreamlineManager& operator=(const StreamlineManager&) = delete;

    /// Stores mod plugin directory for deferred initialization outside Windows Loader Lock.
    void SetPluginDirectory(const std::wstring& pluginDirectory) { mPluginDirectory = pluginDirectory; }

    /// Lazily initializes Streamline SDK once (must be called outside DllMain / Loader Lock).
    bool EnsureInitialized(void (*logFn)(const char*) = nullptr);

    /// Initializes Streamline SDK prior to D3D12 device attachment.
    bool Initialize(const std::wstring& pluginDirectory, void (*logFn)(const char*) = nullptr);

    /// Binds the native ID3D12Device and verifies DLSS-RR hardware/driver support.
    bool AttachD3D12Device(ID3D12Device* device, IDXGIAdapter* adapter);

    /// Queries internal render resolution for the given native swapchain dimensions.
    void QueryOptimalSettings(
        uint32_t  outputWidth,
        uint32_t  outputHeight,
        uint32_t& outRenderWidth,
        uint32_t& outRenderHeight
    ) const;

    /// Sets per-frame constants, DLSSD options, resource tags, and evaluates DLSS-RR.
    bool Evaluate(
        ID3D12GraphicsCommandList*          cmdList,
        const abi::VibrantPtFrameResources&      frameRes,
        ID3D12Resource*                     roughnessRes,
        ID3D12Resource*                     specHitDistRes,
        ID3D12Resource*                     specAlbedoRes,
        const camera::CameraHistoryTracker& cam,
        const camera::JitterSample&         jitter,
        uint32_t                            frameIndex,
        bool                                resetHistory
    );

    /// Drives sl.common Present bookkeeping & D3D12 garbage collection under eUseManualHooking.
    void OnBeforePresent(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags);
    void OnAfterPresent(UINT flags);

    /// Frees Streamline feature resources (must be called after GPU flush).
    void FreeViewportResources();

    /// Shuts down Streamline and unloads sl.interposer.dll.
    void Shutdown();

    void SetQualityMode(sl::DLSSMode mode) noexcept { mMode = mode; }
    [[nodiscard]] sl::DLSSMode QualityMode() const noexcept { return mMode; }
    void SetDlssRrPreset(int presetIdx) noexcept { mPresetIdx = (presetIdx < 0) ? 0 : ((presetIdx > 3) ? 3 : presetIdx); }
    [[nodiscard]] int DlssRrPreset() const noexcept { return mPresetIdx; }
    void SetReflexMode(int mode) noexcept;
    [[nodiscard]] int ReflexMode() const noexcept { return mReflexMode; }
    void OnReflexFrameBegin(uint32_t frameIndex) noexcept;
    void MarkPclPresent(bool isStart, uint32_t frameIndex) noexcept;
    [[nodiscard]] bool IsReflexSupported() const noexcept { return mReflexSupported; }
    [[nodiscard]] double LastReflexSleepMs() const noexcept { return mLastReflexSleepMs; }
    [[nodiscard]] const std::wstring& PluginDirectory() const noexcept { return mPluginDirectory; }

    [[nodiscard]] bool IsInitialized() const noexcept { return mInitialized; }
    [[nodiscard]] bool IsDeviceAttached() const noexcept { return mDeviceAttached; }
    [[nodiscard]] bool IsDLSSRRSupported() const noexcept { return mDlssRrSupported; }
    [[nodiscard]] bool IsDLSSSRSupported() const noexcept { return mDlssSrSupported; }
    void SetUseSrMode(bool useSr) noexcept { mUseSrMode = useSr; }
    [[nodiscard]] bool UseSrMode() const noexcept { return mUseSrMode; }
    [[nodiscard]] bool IsActiveUpscalerSupported() const noexcept { return mUseSrMode ? mDlssSrSupported : mDlssRrSupported; }
    [[nodiscard]] const char* LastErrorStep() const noexcept { return mLastErrorStep; }
    [[nodiscard]] int LastSlResult() const noexcept { return mLastSlResult; }
    [[nodiscard]] int LastFreeRes1() const noexcept { return mLastFreeRes1; }
    [[nodiscard]] int LastFreeOffRes() const noexcept { return mLastFreeOffRes; }
    [[nodiscard]] int LastFreeRes2() const noexcept { return mLastFreeRes2; }
    [[nodiscard]] bool HasPresentHooks() const noexcept {
#ifdef VIBRANTPT_HAS_STREAMLINE
        return mFnHookPresent != nullptr && mFnHookAfterPresent != nullptr;
#else
        return false;
#endif
    }

private:
    std::wstring mPluginDirectory;
    sl::DLSSMode mMode            = sl::DLSSMode::eUltraPerformance; // Default DLSS_MODE=0 (Ultra Performance)
    int          mPresetIdx       = 2; // 0=PresetD, 1=PresetE, 2=PresetF (default), 3=eDefault
    int          mReflexMode      = 1;
    double       mLastReflexSleepMs = 0.0;
    void         (*mLogFn)(const char*) = nullptr;
    const char*  mLastErrorStep   = "none";
    int          mLastSlResult    = 0;
    int          mLastFreeRes1    = 0;
    int          mLastFreeOffRes  = 0;
    int          mLastFreeRes2    = 0;
    uint32_t     mLastOutW        = 0u;
    uint32_t     mLastOutH        = 0u;
    bool         mInitAttempted   = false;
    bool         mInitialized     = false;
    bool         mDeviceAttached  = false;
    bool         mDlssRrSupported = false;
    bool         mDlssSrSupported = false;
    bool         mUseSrMode       = false;
    bool         mReflexSupported = false;
    bool         mPclSupported    = false;

#ifdef VIBRANTPT_HAS_STREAMLINE
    HMODULE mInterposerModule = nullptr;

    PFun_slInit*               mFnInit               = nullptr;
    PFun_slShutdown*           mFnShutdown           = nullptr;
    PFun_slSetD3DDevice*       mFnSetD3DDevice       = nullptr;
    PFun_slIsFeatureSupported* mFnIsFeatureSupported = nullptr;
    PFun_slGetFeatureFunction* mFnGetFeatureFunction = nullptr;
    PFun_slGetNewFrameToken*   mFnGetNewFrameToken   = nullptr;
    PFun_slSetConstants*       mFnSetConstants       = nullptr;
    PFun_slSetTagForFrame*     mFnSetTagForFrame     = nullptr;
    PFun_slEvaluateFeature*    mFnEvaluateFeature    = nullptr;
    PFun_slAllocateResources*  mFnAllocateResources  = nullptr;
    PFun_slFreeResources*      mFnFreeResources      = nullptr;

    using PFun_slHookPresent      = HRESULT(*)(IDXGISwapChain*, UINT, UINT, bool&);
    using PFun_slHookAfterPresent = HRESULT(*)(UINT);
    PFun_slHookPresent         mFnHookPresent        = nullptr;
    PFun_slHookAfterPresent    mFnHookAfterPresent   = nullptr;
    PFun_slReflexSetOptions*   mFnReflexSetOptions   = nullptr;
    PFun_slReflexSleep*        mFnReflexSleep        = nullptr;
    PFun_slReflexGetState*     mFnReflexGetState     = nullptr;
    PFun_slPCLSetMarker*       mFnPCLSetMarker       = nullptr;

    PFun_slDLSSDGetOptimalSettings* mFnDLSSDGetOptimalSettings = nullptr;
    PFun_slDLSSDSetOptions*         mFnDLSSDSetOptions         = nullptr;
    PFun_slDLSSDGetState*           mFnDLSSDGetState           = nullptr;
    PFun_slDLSSGetOptimalSettings*  mFnDLSSGetOptimalSettings  = nullptr;
    PFun_slDLSSSetOptions*          mFnDLSSSetOptions          = nullptr;
    PFun_slDLSSGetState*            mFnDLSSGetState            = nullptr;
#endif
};

} // namespace vibrantpt::dlss
