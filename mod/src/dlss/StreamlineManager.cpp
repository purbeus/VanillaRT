#include "dlss/StreamlineManager.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace vibrantpt::dlss {

namespace {

#ifdef VIBRANTPT_HAS_STREAMLINE
sl::float4x4 ToSlFloat4x4(const float m[16]) noexcept {
    sl::float4x4 out{};
    out.setRow(0, sl::float4(m[0], m[1], m[2], m[3]));
    out.setRow(1, sl::float4(m[4], m[5], m[6], m[7]));
    out.setRow(2, sl::float4(m[8], m[9], m[10], m[11]));
    out.setRow(3, sl::float4(m[12], m[13], m[14], m[15]));
    return out;
}

sl::Resource MakeD3D12TextureResource(
    ID3D12Resource*       nativeRes,
    D3D12_RESOURCE_STATES state,
    uint32_t              width,
    uint32_t              height,
    DXGI_FORMAT           format
) noexcept {
    sl::Resource res(sl::ResourceType::eTex2d, nativeRes, nullptr, nullptr, static_cast<uint32_t>(state));
    res.width       = width;
    res.height      = height;
    res.nativeFormat = static_cast<uint32_t>(format);
    res.mipLevels   = 1u;
    res.arrayLayers = 1u;
    return res;
}

template <typename FnT>
bool LoadProc(HMODULE mod, const char* name, FnT& outFn) noexcept {
    outFn = reinterpret_cast<FnT>(GetProcAddress(mod, name));
    return outFn != nullptr;
}
#endif

void ComputeFallbackResolution(
    sl::DLSSMode mode,
    uint32_t     outputWidth,
    uint32_t     outputHeight,
    uint32_t&    outRenderWidth,
    uint32_t&    outRenderHeight
) noexcept {
    float scale = 1.0f;
    switch (mode) {
    case sl::DLSSMode::eMaxQuality:
        scale = 1.5f;
        break;
    case sl::DLSSMode::eBalanced:
        scale = 1.7f;
        break;
    case sl::DLSSMode::eMaxPerformance:
        scale = 2.0f;
        break;
    case sl::DLSSMode::eUltraPerformance:
        scale = 3.0f;
        break;
    case sl::DLSSMode::eUltraQuality:
        scale = 1.3f;
        break;
    case sl::DLSSMode::eDLAA:
    case sl::DLSSMode::eOff:
    default:
        scale = 1.0f;
        break;
    }

    outRenderWidth  = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(outputWidth) / scale)));
    outRenderHeight = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(outputHeight) / scale)));
}

} // namespace

StreamlineManager::~StreamlineManager() {
    Shutdown();
}

bool StreamlineManager::EnsureInitialized(void (*logFn)(const char*)) {
    if (mInitialized) {
        return true;
    }
    if (mInitAttempted) {
        return false;
    }
    mInitAttempted = true;
    return Initialize(mPluginDirectory, logFn);
}

bool StreamlineManager::Initialize(const std::wstring& pluginDirectory, void (*logFn)(const char*)) {
    if (mInitialized) {
        return true;
    }
    mInitAttempted = true;
    if (logFn != nullptr) mLogFn = logFn;

#ifdef VIBRANTPT_HAS_STREAMLINE
    // Only load sl.interposer.dll from our own mod directory so we never accidentally
    // bind to an incompatible sl.interposer.dll shipped in the game directory or PATH.
    if (pluginDirectory.empty()) {
        if (logFn) logFn("[VibrantPT] Streamline::Initialize empty pluginDirectory");
        return false;
    }

    wchar_t dllPath[1024]{};
    wcsncpy_s(dllPath, pluginDirectory.c_str(), _TRUNCATE);
    const size_t n = std::wcslen(dllPath);
    if (n > 0u && dllPath[n - 1u] != L'\\' && dllPath[n - 1u] != L'/') {
        wcsncat_s(dllPath, L"\\", _TRUNCATE);
    }
    wcsncat_s(dllPath, L"sl.interposer.dll", _TRUNCATE);

    if (logFn) logFn("[VibrantPT] Streamline::Initialize checking GetFileAttributesW");
    const DWORD attrs = GetFileAttributesW(dllPath);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
        if (logFn) logFn("[VibrantPT] Streamline::Initialize sl.interposer.dll absent -> passthrough");
        return false;
    }

    if (logFn) logFn("[VibrantPT] Streamline::Initialize calling LoadLibraryExW(sl.interposer.dll)");
    mInterposerModule = LoadLibraryExW(dllPath, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mInterposerModule) {
        if (logFn) logFn("[VibrantPT] Streamline::Initialize LoadLibraryExW failed");
        return false;
    }
    if (logFn) logFn("[VibrantPT] Streamline::Initialize LoadLibraryExW ok, resolving exports");

    const bool coreLoaded =
        LoadProc(mInterposerModule, "slInit", mFnInit) &&
        LoadProc(mInterposerModule, "slShutdown", mFnShutdown) &&
        LoadProc(mInterposerModule, "slSetD3DDevice", mFnSetD3DDevice) &&
        LoadProc(mInterposerModule, "slIsFeatureSupported", mFnIsFeatureSupported) &&
        LoadProc(mInterposerModule, "slGetFeatureFunction", mFnGetFeatureFunction) &&
        LoadProc(mInterposerModule, "slGetNewFrameToken", mFnGetNewFrameToken) &&
        LoadProc(mInterposerModule, "slSetConstants", mFnSetConstants) &&
        LoadProc(mInterposerModule, "slSetTagForFrame", mFnSetTagForFrame) &&
        LoadProc(mInterposerModule, "slEvaluateFeature", mFnEvaluateFeature) &&
        LoadProc(mInterposerModule, "slAllocateResources", mFnAllocateResources) &&
        LoadProc(mInterposerModule, "slFreeResources", mFnFreeResources);

    if (!coreLoaded) {
        FreeLibrary(mInterposerModule);
        mInterposerModule = nullptr;
        return false;
    }

    const sl::Feature features[] = { sl::kFeatureDLSS_RR, sl::kFeatureDLSS, sl::kFeatureReflex, sl::kFeaturePCL };
    const wchar_t*    pluginPaths[1]{ pluginDirectory.c_str() };

    sl::Preferences pref{};
    pref.showConsole       = false;
    pref.logLevel          = sl::LogLevel::eDefault;
    pref.pathsToPlugins    = pluginPaths;
    pref.numPathsToPlugins = 1u;
    pref.flags             = sl::PreferenceFlags::eUseManualHooking |
                             sl::PreferenceFlags::eUseFrameBasedResourceTagging |
                             sl::PreferenceFlags::eDisableCLStateTracking;
    pref.featuresToLoad    = features;
    pref.numFeaturesToLoad = static_cast<uint32_t>(std::size(features));
    pref.engine            = sl::EngineType::eCustom;
    pref.engineVersion     = "Bedrock-RenderDragon";
    pref.projectId         = "7e418f62-9f40-4d06-a5f4-9c4f7f161b01";
    pref.renderAPI         = sl::RenderAPI::eD3D12;

    if (logFn) logFn("[VibrantPT] Streamline::Initialize calling slInit");
    if (SL_FAILED(res, mFnInit(pref, sl::kSDKVersion))) {
        if (logFn) logFn("[VibrantPT] Streamline::Initialize slInit returned failure");
        mFnInit = nullptr;
        return false;
    }

    if (logFn) logFn("[VibrantPT] Streamline::Initialize slInit succeeded");
    mInitialized = true;
    return true;
#else
    (void)pluginDirectory;
    return false;
#endif
}

bool StreamlineManager::AttachD3D12Device(ID3D12Device* device, IDXGIAdapter* adapter) {
    if (!mInitialized || device == nullptr) {
        return false;
    }
    if (mDeviceAttached) {
        return mDlssRrSupported;
    }

#ifdef VIBRANTPT_HAS_STREAMLINE
    if (SL_FAILED(res, mFnSetD3DDevice(device))) {
        return false;
    }
    mDeviceAttached = true;

    sl::AdapterInfo adapterInfo{};
    DXGI_ADAPTER_DESC desc{};
    if (adapter != nullptr && SUCCEEDED(adapter->GetDesc(&desc))) {
        adapterInfo.deviceLUID            = reinterpret_cast<uint8_t*>(&desc.AdapterLuid);
        adapterInfo.deviceLUIDSizeInBytes = sizeof(LUID);
    } else {
        LUID luid = device->GetAdapterLuid();
        adapterInfo.deviceLUID            = reinterpret_cast<uint8_t*>(&luid);
        adapterInfo.deviceLUIDSizeInBytes = sizeof(LUID);
    }

    if (mFnIsFeatureSupported(sl::kFeatureDLSS_RR, adapterInfo) == sl::Result::eOk) {
        const bool dlssdLoaded =
            (mFnGetFeatureFunction(sl::kFeatureDLSS_RR, "slDLSSDGetOptimalSettings", reinterpret_cast<void*&>(mFnDLSSDGetOptimalSettings)) == sl::Result::eOk) &&
            (mFnGetFeatureFunction(sl::kFeatureDLSS_RR, "slDLSSDSetOptions", reinterpret_cast<void*&>(mFnDLSSDSetOptions)) == sl::Result::eOk) &&
            (mFnGetFeatureFunction(sl::kFeatureDLSS_RR, "slDLSSDGetState", reinterpret_cast<void*&>(mFnDLSSDGetState)) == sl::Result::eOk);
        mDlssRrSupported = dlssdLoaded && mFnDLSSDGetOptimalSettings != nullptr && mFnDLSSDSetOptions != nullptr;
    }
    if (mFnIsFeatureSupported(sl::kFeatureDLSS, adapterInfo) == sl::Result::eOk) {
        const bool dlssLoaded =
            (mFnGetFeatureFunction(sl::kFeatureDLSS, "slDLSSGetOptimalSettings", reinterpret_cast<void*&>(mFnDLSSGetOptimalSettings)) == sl::Result::eOk) &&
            (mFnGetFeatureFunction(sl::kFeatureDLSS, "slDLSSSetOptions", reinterpret_cast<void*&>(mFnDLSSSetOptions)) == sl::Result::eOk) &&
            (mFnGetFeatureFunction(sl::kFeatureDLSS, "slDLSSGetState", reinterpret_cast<void*&>(mFnDLSSGetState)) == sl::Result::eOk);
        mDlssSrSupported = dlssLoaded && mFnDLSSGetOptimalSettings != nullptr && mFnDLSSSetOptions != nullptr;
    }
    if (mLogFn != nullptr) {
        char fbuf[160]{};
        std::snprintf(fbuf, sizeof(fbuf), "[SL_FEATURES] dlssRr=%d dlssSr=%d", mDlssRrSupported ? 1 : 0, mDlssSrSupported ? 1 : 0);
        mLogFn(fbuf);
    }
    if (mFnGetFeatureFunction != nullptr) {
        if (mFnIsFeatureSupported(sl::kFeatureReflex, adapterInfo) == sl::Result::eOk) {
            const bool rOk = (mFnGetFeatureFunction(sl::kFeatureReflex, "slReflexSetOptions", reinterpret_cast<void*&>(mFnReflexSetOptions)) == sl::Result::eOk) &&
                             (mFnGetFeatureFunction(sl::kFeatureReflex, "slReflexSleep", reinterpret_cast<void*&>(mFnReflexSleep)) == sl::Result::eOk);
            mFnGetFeatureFunction(sl::kFeatureReflex, "slReflexGetState", reinterpret_cast<void*&>(mFnReflexGetState));
            mReflexSupported = rOk && mFnReflexSetOptions != nullptr && mFnReflexSleep != nullptr;
        }
        if (mFnIsFeatureSupported(sl::kFeaturePCL, adapterInfo) == sl::Result::eOk) {
            mPclSupported = (mFnGetFeatureFunction(sl::kFeaturePCL, "slPCLSetMarker", reinterpret_cast<void*&>(mFnPCLSetMarker)) == sl::Result::eOk) && (mFnPCLSetMarker != nullptr);
        }
    }
    if (mReflexSupported) SetReflexMode(mReflexMode);
    if (mLogFn != nullptr) {
        char rbuf[160]{};
        std::snprintf(rbuf, sizeof(rbuf), "[SL_REFLEX] reflexSupported=%d pclSupported=%d mode=%d", mReflexSupported ? 1 : 0, mPclSupported ? 1 : 0, mReflexMode);
        mLogFn(rbuf);
    }
    // Bind sl.common Present/AfterPresent hooks so Streamline's D3D12 garbage collector runs under eUseManualHooking
    void* pPres = nullptr;
    void* pAfter = nullptr;
    if (mFnGetFeatureFunction != nullptr) {
        if (mFnGetFeatureFunction(sl::kFeatureCommon, "slHookPresent", pPres) == sl::Result::eOk) {
            mFnHookPresent = reinterpret_cast<PFun_slHookPresent>(pPres);
        }
        if (mFnGetFeatureFunction(sl::kFeatureCommon, "slHookAfterPresent", pAfter) == sl::Result::eOk) {
            mFnHookAfterPresent = reinterpret_cast<PFun_slHookAfterPresent>(pAfter);
        }
    }
    if (mFnHookPresent == nullptr || mFnHookAfterPresent == nullptr) {
        if (HMODULE hCommon = GetModuleHandleW(L"sl.common.dll")) {
            using PFun_GetPluginFn = void* (*)(const char*);
            if (auto* getFn = reinterpret_cast<PFun_GetPluginFn>(GetProcAddress(hCommon, "slGetPluginFunction"))) {
                if (mFnHookPresent == nullptr)      mFnHookPresent      = reinterpret_cast<PFun_slHookPresent>(getFn("slHookPresent"));
                if (mFnHookAfterPresent == nullptr) mFnHookAfterPresent = reinterpret_cast<PFun_slHookAfterPresent>(getFn("slHookAfterPresent"));
            }
        }
    }
    return mDlssRrSupported;
#else
    (void)adapter;
    return false;
#endif
}

void StreamlineManager::QueryOptimalSettings(
    uint32_t  outputWidth,
    uint32_t  outputHeight,
    uint32_t& outRenderWidth,
    uint32_t& outRenderHeight
) const {
    if (outputWidth == 0u || outputHeight == 0u) {
        outRenderWidth  = 0u;
        outRenderHeight = 0u;
        return;
    }

#ifdef VIBRANTPT_HAS_STREAMLINE
    if (!mUseSrMode && mDlssRrSupported && mFnDLSSDGetOptimalSettings != nullptr && mMode != sl::DLSSMode::eOff) {
        const sl::DLSSDPreset activePreset =
            (mPresetIdx == 0) ? sl::DLSSDPreset::ePresetD :
            (mPresetIdx == 1) ? sl::DLSSDPreset::ePresetE :
            (mPresetIdx == 2) ? sl::DLSSDPreset::ePresetF :
                                sl::DLSSDPreset::eDefault;
        sl::DLSSDOptions opts{};
        opts.mode                   = mMode;
        opts.outputWidth            = outputWidth;
        opts.outputHeight           = outputHeight;
        opts.colorBuffersHDR        = sl::Boolean::eTrue;
        opts.normalRoughnessMode    = sl::DLSSDNormalRoughnessMode::eUnpacked;
        opts.ultraPerformancePreset = activePreset;
        opts.balancedPreset         = activePreset;
        opts.performancePreset      = activePreset;
        opts.qualityPreset          = activePreset;
        opts.dlaaPreset             = activePreset;
        sl::DLSSDOptimalSettings settings{};
        if (mFnDLSSDGetOptimalSettings(opts, settings) == sl::Result::eOk &&
            settings.optimalRenderWidth > 0u && settings.optimalRenderHeight > 0u) {
            outRenderWidth  = settings.optimalRenderWidth;
            outRenderHeight = settings.optimalRenderHeight;
            return;
        }
    } else if (mUseSrMode && mDlssSrSupported && mFnDLSSGetOptimalSettings != nullptr && mMode != sl::DLSSMode::eOff) {
        sl::DLSSOptions opts{};
        opts.mode            = mMode;
        opts.outputWidth     = outputWidth;
        opts.outputHeight    = outputHeight;
        opts.colorBuffersHDR = sl::Boolean::eTrue;
        sl::DLSSOptimalSettings settings{};
        if (mFnDLSSGetOptimalSettings(opts, settings) == sl::Result::eOk &&
            settings.optimalRenderWidth > 0u && settings.optimalRenderHeight > 0u) {
            outRenderWidth  = settings.optimalRenderWidth;
            outRenderHeight = settings.optimalRenderHeight;
            return;
        }
    }
#endif

    ComputeFallbackResolution(mMode, outputWidth, outputHeight, outRenderWidth, outRenderHeight);
}

bool StreamlineManager::Evaluate(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::VibrantPtFrameResources&      frameRes,
    ID3D12Resource*                     roughnessRes,
    ID3D12Resource*                     specHitDistRes,
    ID3D12Resource*                     specAlbedoRes,
    const camera::CameraHistoryTracker& cam,
    const camera::JitterSample&         jitter,
    uint32_t                            frameIndex,
    bool                                resetHistory
) {
#ifdef VIBRANTPT_HAS_STREAMLINE
    mLastErrorStep = "ok";
    mLastSlResult  = 0;

    if (mUseSrMode ? !mDlssSrSupported : !mDlssRrSupported) {
        mLastErrorStep = "not_supported";
        return false;
    }
    if (mMode == sl::DLSSMode::eOff) {
        mLastErrorStep = "mode_off";
        return false;
    }
    if (cmdList == nullptr || !frameRes.IsComplete()) {
        mLastErrorStep = "incomplete_res";
        return false;
    }
    if (roughnessRes == nullptr || specHitDistRes == nullptr) {
        mLastErrorStep = "null_aux";
        return false;
    }

    sl::FrameToken* frameToken = nullptr;
    if (SL_FAILED(res, mFnGetNewFrameToken(frameToken, &frameIndex)) || frameToken == nullptr) {
        mLastErrorStep = "GetNewFrameToken";
        mLastSlResult  = static_cast<int>(res);
        return false;
    }

    const sl::ViewportHandle viewport(0u);

    // 1. Common constants (unjittered matrices; jitter in pixels; mvecScale {1,1})
    sl::Constants consts{};
    consts.cameraViewToClip       = ToSlFloat4x4(cam.Proj());
    consts.clipToCameraView       = ToSlFloat4x4(cam.InvProj());
    consts.clipToPrevClip         = ToSlFloat4x4(cam.ClipToPrevClip());
    consts.prevClipToClip         = ToSlFloat4x4(cam.PrevClipToClip());
    consts.jitterOffset           = sl::float2(-jitter.xPx, -jitter.yPx);
    consts.mvecScale              = sl::float2(1.0f, 1.0f);
    consts.cameraPos              = sl::float3(cam.CameraPos()[0], cam.CameraPos()[1], cam.CameraPos()[2]);
    consts.cameraUp               = sl::float3(cam.CameraUp()[0], cam.CameraUp()[1], cam.CameraUp()[2]);
    consts.cameraRight            = sl::float3(cam.CameraRight()[0], cam.CameraRight()[1], cam.CameraRight()[2]);
    consts.cameraFwd              = sl::float3(cam.CameraFwd()[0], cam.CameraFwd()[1], cam.CameraFwd()[2]);
    consts.cameraNear             = cam.NearPlane();
    consts.cameraFar              = cam.FarPlane();
    consts.cameraFOV              = cam.FovRadians();
    consts.cameraAspectRatio      = cam.AspectRatio();
    consts.depthInverted          = cam.IsDepthInverted() ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    consts.cameraMotionIncluded   = sl::Boolean::eTrue;
    consts.motionVectors3D        = sl::Boolean::eFalse;
    consts.reset                  = (resetHistory || !cam.HasPrevFrame()) ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    consts.orthographicProjection = sl::Boolean::eFalse;
    consts.motionVectorsDilated   = sl::Boolean::eFalse;
    consts.motionVectorsJittered  = sl::Boolean::eFalse;

    if (SL_FAILED(res, mFnSetConstants(consts, *frameToken, viewport))) {
        mLastErrorStep = "SetConstants";
        mLastSlResult  = static_cast<int>(res);
        return false;
    }

    // 2. DLSS-RR feature options (unpacked normal/roughness, HDR, world<->view matrices)
    mLastOutW = frameRes.outputWidth;
    mLastOutH = frameRes.outputHeight;
    const bool isNativeRes = (frameRes.renderWidth == frameRes.outputWidth &&
                              frameRes.renderHeight == frameRes.outputHeight);
    if (!mUseSrMode) {
        const sl::DLSSDPreset activePreset =
            (mPresetIdx == 0) ? sl::DLSSDPreset::ePresetD :
            (mPresetIdx == 1) ? sl::DLSSDPreset::ePresetE :
            (mPresetIdx == 2) ? sl::DLSSDPreset::ePresetF :
                                sl::DLSSDPreset::eDefault;
        sl::DLSSDOptions dlssdOpts{};
        dlssdOpts.mode                   = isNativeRes ? sl::DLSSMode::eDLAA : mMode;
        dlssdOpts.outputWidth            = frameRes.outputWidth;
        dlssdOpts.outputHeight           = frameRes.outputHeight;
        dlssdOpts.preExposure            = 1.0f;
        dlssdOpts.exposureScale          = 1.0f;
        dlssdOpts.colorBuffersHDR        = sl::Boolean::eTrue;
        dlssdOpts.normalRoughnessMode    = sl::DLSSDNormalRoughnessMode::eUnpacked;
        dlssdOpts.worldToCameraView      = ToSlFloat4x4(cam.View());
        dlssdOpts.cameraViewToWorld      = ToSlFloat4x4(cam.InvView());
        dlssdOpts.alphaUpscalingEnabled  = sl::Boolean::eFalse;
        dlssdOpts.dlaaPreset             = activePreset;
        dlssdOpts.qualityPreset          = activePreset;
        dlssdOpts.balancedPreset         = activePreset;
        dlssdOpts.performancePreset      = activePreset;
        dlssdOpts.ultraPerformancePreset = activePreset;
        if (SL_FAILED(res, mFnDLSSDSetOptions(viewport, dlssdOpts))) {
            mLastErrorStep = "DLSSDSetOptions"; mLastSlResult = static_cast<int>(res); return false;
        }
    } else {
        sl::DLSSOptions dlssOpts{};
        dlssOpts.mode            = isNativeRes ? sl::DLSSMode::eDLAA : mMode;
        dlssOpts.outputWidth     = frameRes.outputWidth;
        dlssOpts.outputHeight    = frameRes.outputHeight;
        dlssOpts.colorBuffersHDR = sl::Boolean::eTrue;
        dlssOpts.useAutoExposure = sl::Boolean::eFalse;
        dlssOpts.preExposure     = 1.0f;
        dlssOpts.exposureScale   = 1.0f;
        if (SL_FAILED(res, mFnDLSSSetOptions(viewport, dlssOpts))) {
            mLastErrorStep = "DLSSSetOptions"; mLastSlResult = static_cast<int>(res); return false;
        }
    }

    // 3. Tag all buffers with exact Barrier-Set-2 D3D12_RESOURCE_STATES
    const sl::Extent internalExtent{ 0u, 0u, frameRes.renderWidth, frameRes.renderHeight };
    const sl::Extent nativeExtent{ 0u, 0u, frameRes.outputWidth, frameRes.outputHeight };
    const DXGI_FORMAT depthNativeFormat = frameRes.depthtex0->GetDesc().Format;

    sl::Resource resColorIn = MakeD3D12TextureResource(
        frameRes.colortex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        frameRes.renderWidth, frameRes.renderHeight, DXGI_FORMAT_R16G16B16A16_FLOAT);
    sl::Resource resAlbedo = MakeD3D12TextureResource(
        frameRes.colortex1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        frameRes.renderWidth, frameRes.renderHeight, DXGI_FORMAT_R8G8B8A8_UNORM);
    sl::Resource resSpecAlbedo = MakeD3D12TextureResource(
        (specAlbedoRes != nullptr) ? specAlbedoRes : frameRes.colortex2,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        frameRes.renderWidth, frameRes.renderHeight, DXGI_FORMAT_R8G8B8A8_UNORM);
    sl::Resource resNormals = MakeD3D12TextureResource(
        frameRes.colortex3, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        frameRes.renderWidth, frameRes.renderHeight, DXGI_FORMAT_R16G16B16A16_FLOAT);
    sl::Resource resMvec = MakeD3D12TextureResource(
        frameRes.colortex4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        frameRes.renderWidth, frameRes.renderHeight, DXGI_FORMAT_R16G16_FLOAT);
    sl::Resource resDepth = MakeD3D12TextureResource(
        frameRes.depthtex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        frameRes.renderWidth, frameRes.renderHeight, depthNativeFormat);
    sl::Resource resRoughness = MakeD3D12TextureResource(
        roughnessRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        frameRes.renderWidth, frameRes.renderHeight, DXGI_FORMAT_R8_UNORM);
    sl::Resource resSpecHitDist = MakeD3D12TextureResource(
        specHitDistRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        frameRes.renderWidth, frameRes.renderHeight, DXGI_FORMAT_R16_FLOAT);
    sl::Resource resColorOut = MakeD3D12TextureResource(
        frameRes.colortex5, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        frameRes.outputWidth, frameRes.outputHeight, DXGI_FORMAT_R16G16B16A16_FLOAT);

    const sl::Feature evalFeature = mUseSrMode ? sl::kFeatureDLSS : sl::kFeatureDLSS_RR;
    if (!mUseSrMode) {
        const sl::ResourceTag tags[] = {
            sl::ResourceTag(&resColorIn,     sl::kBufferTypeScalingInputColor,   sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resAlbedo,      sl::kBufferTypeAlbedo,               sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resSpecAlbedo,  sl::kBufferTypeSpecularAlbedo,       sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resNormals,     sl::kBufferTypeNormals,              sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resMvec,        sl::kBufferTypeMotionVectors,        sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resDepth,       sl::kBufferTypeDepth,                sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resRoughness,   sl::kBufferTypeRoughness,            sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resSpecHitDist, sl::kBufferTypeSpecularHitDistance,  sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resColorOut,    sl::kBufferTypeScalingOutputColor,   sl::ResourceLifecycle::eValidUntilEvaluate, &nativeExtent),
        };
        if (SL_FAILED(res, mFnSetTagForFrame(*frameToken, viewport, tags, static_cast<uint32_t>(std::size(tags)), cmdList))) {
            mLastErrorStep = "SetTagForFrame"; mLastSlResult = static_cast<int>(res); return false;
        }
    } else {
        const sl::ResourceTag tags[] = {
            sl::ResourceTag(&resColorIn,  sl::kBufferTypeScalingInputColor,  sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resMvec,     sl::kBufferTypeMotionVectors,      sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resDepth,    sl::kBufferTypeDepth,              sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
            sl::ResourceTag(&resColorOut, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &nativeExtent),
        };
        if (SL_FAILED(res, mFnSetTagForFrame(*frameToken, viewport, tags, static_cast<uint32_t>(std::size(tags)), cmdList))) {
            mLastErrorStep = "SetTagForFrame"; mLastSlResult = static_cast<int>(res); return false;
        }
    }

    // 4. Evaluate DLSS SR (or legacy RR) on Bedrock's graphics command list
    const sl::BaseStructure* inputs[] = { &viewport };
    if (SL_FAILED(res, mFnEvaluateFeature(evalFeature, *frameToken, inputs, static_cast<uint32_t>(std::size(inputs)), cmdList))) {
        mLastErrorStep = "EvaluateFeature";
        mLastSlResult  = static_cast<int>(res);
        return false;
    }

    return true;
#else
    (void)cmdList;
    (void)frameRes;
    (void)roughnessRes;
    (void)specHitDistRes;
    (void)cam;
    (void)jitter;
    (void)frameIndex;
    (void)resetHistory;
    return false;
#endif
}

void StreamlineManager::OnBeforePresent(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags) {
#ifdef VIBRANTPT_HAS_STREAMLINE
    if (mDeviceAttached && mFnHookPresent != nullptr) {
        bool skip = false;
        mFnHookPresent(swapChain, syncInterval, flags, skip);
    }
#else
    (void)swapChain; (void)syncInterval; (void)flags;
#endif
}

void StreamlineManager::OnAfterPresent(UINT flags) {
#ifdef VIBRANTPT_HAS_STREAMLINE
    if (mDeviceAttached && mFnHookAfterPresent != nullptr) {
        mFnHookAfterPresent(flags);
    }
#else
    (void)flags;
#endif
}

void StreamlineManager::FreeViewportResources() {
#ifdef VIBRANTPT_HAS_STREAMLINE
    mLastFreeRes1   = -999;
    mLastFreeOffRes = -999;
    mLastFreeRes2   = -999;
    if (mDeviceAttached && mFnFreeResources != nullptr) {
        const sl::ViewportHandle viewport(0u);
        if (mDlssRrSupported) {
            mLastFreeRes1 = static_cast<int>(mFnFreeResources(sl::kFeatureDLSS_RR, viewport));
            if (mFnDLSSDSetOptions != nullptr) {
                sl::DLSSDOptions offOpts{}; offOpts.mode = sl::DLSSMode::eOff; offOpts.outputWidth = mLastOutW; offOpts.outputHeight = mLastOutH;
                mLastFreeOffRes = static_cast<int>(mFnDLSSDSetOptions(viewport, offOpts));
            }
            mLastFreeRes2 = static_cast<int>(mFnFreeResources(sl::kFeatureDLSS_RR, viewport));
        }
        if (mDlssSrSupported) {
            (void)mFnFreeResources(sl::kFeatureDLSS, viewport);
            if (mFnDLSSSetOptions != nullptr) {
                sl::DLSSOptions offOpts{}; offOpts.mode = sl::DLSSMode::eOff; offOpts.outputWidth = mLastOutW; offOpts.outputHeight = mLastOutH;
                (void)mFnDLSSSetOptions(viewport, offOpts);
            }
            (void)mFnFreeResources(sl::kFeatureDLSS, viewport);
        }
        // Pump sl.common garbage collector (GPU queue is already flushed idle before FreeViewportResources)
        for (uint32_t i = 0u; i < 4u; ++i) {
            OnBeforePresent(nullptr, 0u, 0u);
            OnAfterPresent(0u);
        }
    }
#endif
}

void StreamlineManager::SetReflexMode(int mode) noexcept {
    mReflexMode = (mode < 0) ? 0 : ((mode > 2) ? 2 : mode);
#ifdef VIBRANTPT_HAS_STREAMLINE
    if (mDeviceAttached && mReflexSupported && mFnReflexSetOptions != nullptr) {
        sl::ReflexOptions opts{};
        opts.mode = (mReflexMode == 0) ? sl::ReflexMode::eOff : ((mReflexMode == 1) ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eLowLatencyWithBoost);
        opts.frameLimitUs = 0u; opts.useMarkersToOptimize = false;
        mFnReflexSetOptions(opts);
    }
#endif
}
void StreamlineManager::OnReflexFrameBegin(uint32_t frameIndex) noexcept {
    mLastReflexSleepMs = 0.0;
#ifdef VIBRANTPT_HAS_STREAMLINE
    if (!mDeviceAttached || mFnGetNewFrameToken == nullptr) return;
    if ((!mReflexSupported || mReflexMode == 0 || mFnReflexSleep == nullptr) && (!mPclSupported || mFnPCLSetMarker == nullptr)) return;
    sl::FrameToken* tok = nullptr;
    if (SL_FAILED(res, mFnGetNewFrameToken(tok, &frameIndex)) || tok == nullptr) return;
    if (mReflexSupported && mReflexMode > 0 && mFnReflexSleep != nullptr) {
        LARGE_INTEGER rq0{}, rq1{}, rqFreq{};
        QueryPerformanceFrequency(&rqFreq);
        QueryPerformanceCounter(&rq0);
        mFnReflexSleep(*tok);
        QueryPerformanceCounter(&rq1);
        if (rqFreq.QuadPart > 0) {
            mLastReflexSleepMs = static_cast<double>(rq1.QuadPart - rq0.QuadPart) * 1000.0 / static_cast<double>(rqFreq.QuadPart);
        }
    }
    if (mPclSupported && mFnPCLSetMarker != nullptr) mFnPCLSetMarker(sl::PCLMarker::eSimulationStart, *tok);
#else
    (void)frameIndex;
#endif
}
void StreamlineManager::MarkPclPresent(bool isStart, uint32_t frameIndex) noexcept {
#ifdef VIBRANTPT_HAS_STREAMLINE
    if (!mDeviceAttached || !mPclSupported || mFnPCLSetMarker == nullptr || mFnGetNewFrameToken == nullptr) return;
    sl::FrameToken* tok = nullptr;
    if (SL_FAILED(res, mFnGetNewFrameToken(tok, &frameIndex)) || tok == nullptr) return;
    mFnPCLSetMarker(isStart ? sl::PCLMarker::ePresentStart : sl::PCLMarker::ePresentEnd, *tok);
#else
    (void)isStart; (void)frameIndex;
#endif
}
void StreamlineManager::Shutdown() {
#ifdef VIBRANTPT_HAS_STREAMLINE
    // During Bedrock process/mod shutdown the D3D12 device may already be destroyed;
    // avoid FreeViewportResources()/slShutdown() dereferencing stale device state in sl.common.dll.
    mDeviceAttached  = false;
    mDlssRrSupported = false;
    mReflexSupported = false;
    mPclSupported    = false;
    mInitialized     = false;
    mInitAttempted   = false;
    mInterposerModule = nullptr;
    mFnInit                   = nullptr;
    mFnShutdown               = nullptr;
    mFnSetD3DDevice           = nullptr;
    mFnIsFeatureSupported     = nullptr;
    mFnGetFeatureFunction     = nullptr;
    mFnGetNewFrameToken       = nullptr;
    mFnSetConstants           = nullptr;
    mFnSetTagForFrame         = nullptr;
    mFnEvaluateFeature        = nullptr;
    mFnAllocateResources      = nullptr;
    mFnFreeResources          = nullptr;
    mFnHookPresent            = nullptr;
    mFnHookAfterPresent       = nullptr;
    mFnReflexSetOptions       = nullptr;
    mFnReflexSleep            = nullptr;
    mFnReflexGetState         = nullptr;
    mFnPCLSetMarker           = nullptr;
    mFnDLSSDGetOptimalSettings = nullptr;
    mFnDLSSDSetOptions         = nullptr;
    mFnDLSSDGetState           = nullptr;
    mFnDLSSGetOptimalSettings  = nullptr;
    mFnDLSSSetOptions          = nullptr;
    mFnDLSSGetState            = nullptr;
    mDlssSrSupported           = false;
#endif
}

} // namespace vibrantpt::dlss
