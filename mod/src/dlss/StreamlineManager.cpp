#include "dlss/StreamlineManager.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace vanillart::dlss {

namespace {

#ifdef VANILLART_HAS_STREAMLINE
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

bool StreamlineManager::Initialize(const std::wstring& pluginDirectory) {
    if (mInitialized) {
        return true;
    }

#ifdef VANILLART_HAS_STREAMLINE
    std::wstring dllPath = L"sl.interposer.dll";
    if (!pluginDirectory.empty()) {
        std::filesystem::path candidate = std::filesystem::path(pluginDirectory) / L"sl.interposer.dll";
        if (std::filesystem::exists(candidate)) {
            dllPath = candidate.wstring();
        }
    }

    mInterposerModule = LoadLibraryW(dllPath.c_str());
    if (!mInterposerModule) {
        return false;
    }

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

    const sl::Feature features[] = { sl::kFeatureDLSS_RR };
    const wchar_t*    pluginPaths[1]{};
    uint32_t          numPluginPaths = 0;
    if (!pluginDirectory.empty()) {
        pluginPaths[0] = pluginDirectory.c_str();
        numPluginPaths = 1;
    }

    sl::Preferences pref{};
    pref.showConsole      = false;
    pref.logLevel         = sl::LogLevel::eDefault;
    pref.pathsToPlugins   = numPluginPaths > 0 ? pluginPaths : nullptr;
    pref.numPathsToPlugins = numPluginPaths;
    pref.flags            = sl::PreferenceFlags::eUseManualHooking |
                            sl::PreferenceFlags::eUseFrameBasedResourceTagging |
                            sl::PreferenceFlags::eDisableCLStateTracking |
                            sl::PreferenceFlags::eAllowOTA |
                            sl::PreferenceFlags::eLoadDownloadedPlugins;
    pref.featuresToLoad    = features;
    pref.numFeaturesToLoad = static_cast<uint32_t>(std::size(features));
    pref.engine            = sl::EngineType::eCustom;
    pref.engineVersion     = "Bedrock-Arke";
    pref.projectId         = "7e418f62-9f40-4d06-a5f4-9c4f7f161b01";
    pref.renderAPI         = sl::RenderAPI::eD3D12;

    if (SL_FAILED(res, mFnInit(pref, sl::kSDKVersion))) {
        FreeLibrary(mInterposerModule);
        mInterposerModule = nullptr;
        return false;
    }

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

#ifdef VANILLART_HAS_STREAMLINE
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

    if (SL_FAILED(res, mFnIsFeatureSupported(sl::kFeatureDLSS_RR, adapterInfo))) {
        mDlssRrSupported = false;
        return false;
    }

    const bool dlssdLoaded =
        (mFnGetFeatureFunction(sl::kFeatureDLSS_RR, "slDLSSDGetOptimalSettings", reinterpret_cast<void*&>(mFnDLSSDGetOptimalSettings)) == sl::Result::eOk) &&
        (mFnGetFeatureFunction(sl::kFeatureDLSS_RR, "slDLSSDSetOptions", reinterpret_cast<void*&>(mFnDLSSDSetOptions)) == sl::Result::eOk) &&
        (mFnGetFeatureFunction(sl::kFeatureDLSS_RR, "slDLSSDGetState", reinterpret_cast<void*&>(mFnDLSSDGetState)) == sl::Result::eOk);

    mDlssRrSupported = dlssdLoaded && mFnDLSSDGetOptimalSettings != nullptr && mFnDLSSDSetOptions != nullptr;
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

#ifdef VANILLART_HAS_STREAMLINE
    if (mDlssRrSupported && mFnDLSSDGetOptimalSettings != nullptr && mMode != sl::DLSSMode::eOff) {
        sl::DLSSDOptions opts{};
        opts.mode                = mMode;
        opts.outputWidth         = outputWidth;
        opts.outputHeight        = outputHeight;
        opts.colorBuffersHDR     = sl::Boolean::eTrue;
        opts.normalRoughnessMode = sl::DLSSDNormalRoughnessMode::eUnpacked;
        opts.balancedPreset      = sl::DLSSDPreset::ePresetF;
        opts.performancePreset   = sl::DLSSDPreset::ePresetF;
        opts.qualityPreset       = sl::DLSSDPreset::ePresetF;
        opts.dlaaPreset          = sl::DLSSDPreset::ePresetF;

        sl::DLSSDOptimalSettings settings{};
        if (mFnDLSSDGetOptimalSettings(opts, settings) == sl::Result::eOk &&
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
    const abi::ArkeFrameResources&      arkeRes,
    ID3D12Resource*                     roughnessRes,
    ID3D12Resource*                     specHitDistRes,
    const camera::CameraHistoryTracker& cam,
    const camera::JitterSample&         jitter,
    uint32_t                            frameIndex,
    bool                                resetHistory
) {
#ifdef VANILLART_HAS_STREAMLINE
    if (!mDlssRrSupported || mMode == sl::DLSSMode::eOff || cmdList == nullptr || !arkeRes.IsComplete()) {
        return false;
    }
    if (roughnessRes == nullptr || specHitDistRes == nullptr) {
        return false;
    }

    sl::FrameToken* frameToken = nullptr;
    if (SL_FAILED(res, mFnGetNewFrameToken(frameToken, &frameIndex)) || frameToken == nullptr) {
        return false;
    }

    const sl::ViewportHandle viewport(0u);

    // 1. Common constants (unjittered matrices; jitter in pixels; mvecScale {1,1})
    sl::Constants consts{};
    consts.cameraViewToClip       = ToSlFloat4x4(cam.Proj());
    consts.clipToCameraView       = ToSlFloat4x4(cam.InvProj());
    consts.clipToPrevClip         = ToSlFloat4x4(cam.ClipToPrevClip());
    consts.prevClipToClip         = ToSlFloat4x4(cam.PrevClipToClip());
    consts.jitterOffset           = sl::float2(jitter.xPx, jitter.yPx);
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
        return false;
    }

    // 2. DLSS-RR feature options (unpacked normal/roughness, HDR, world<->view matrices)
    sl::DLSSDOptions dlssdOpts{};
    dlssdOpts.mode                = mMode;
    dlssdOpts.outputWidth         = arkeRes.outputWidth;
    dlssdOpts.outputHeight        = arkeRes.outputHeight;
    dlssdOpts.preExposure         = 1.0f;
    dlssdOpts.exposureScale       = 1.0f;
    dlssdOpts.colorBuffersHDR     = sl::Boolean::eTrue;
    dlssdOpts.normalRoughnessMode = sl::DLSSDNormalRoughnessMode::eUnpacked;
    dlssdOpts.worldToCameraView   = ToSlFloat4x4(cam.View());
    dlssdOpts.cameraViewToWorld   = ToSlFloat4x4(cam.InvView());
    dlssdOpts.alphaUpscalingEnabled = sl::Boolean::eFalse;
    dlssdOpts.dlaaPreset          = sl::DLSSDPreset::ePresetF;
    dlssdOpts.qualityPreset       = sl::DLSSDPreset::ePresetF;
    dlssdOpts.balancedPreset      = sl::DLSSDPreset::ePresetF;
    dlssdOpts.performancePreset   = sl::DLSSDPreset::ePresetF;

    if (SL_FAILED(res, mFnDLSSDSetOptions(viewport, dlssdOpts))) {
        return false;
    }

    // 3. Tag all 8 buffers with exact Barrier-Set-2 D3D12_RESOURCE_STATES
    const sl::Extent internalExtent{ 0u, 0u, arkeRes.renderWidth, arkeRes.renderHeight };
    const sl::Extent nativeExtent{ 0u, 0u, arkeRes.outputWidth, arkeRes.outputHeight };

    sl::Resource resColorIn = MakeD3D12TextureResource(
        arkeRes.colortex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        arkeRes.renderWidth, arkeRes.renderHeight, DXGI_FORMAT_R16G16B16A16_FLOAT);
    sl::Resource resAlbedo = MakeD3D12TextureResource(
        arkeRes.colortex1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        arkeRes.renderWidth, arkeRes.renderHeight, DXGI_FORMAT_R8G8B8A8_UNORM);
    sl::Resource resSpecAlbedo = MakeD3D12TextureResource(
        arkeRes.colortex2, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        arkeRes.renderWidth, arkeRes.renderHeight, DXGI_FORMAT_R8G8B8A8_UNORM);
    sl::Resource resNormals = MakeD3D12TextureResource(
        arkeRes.colortex3, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        arkeRes.renderWidth, arkeRes.renderHeight, DXGI_FORMAT_R16G16B16A16_FLOAT);
    sl::Resource resMvec = MakeD3D12TextureResource(
        arkeRes.colortex4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        arkeRes.renderWidth, arkeRes.renderHeight, DXGI_FORMAT_R16G16_FLOAT);
    sl::Resource resDepth = MakeD3D12TextureResource(
        arkeRes.depthtex0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        arkeRes.renderWidth, arkeRes.renderHeight, DXGI_FORMAT_R32_TYPELESS);
    sl::Resource resRoughness = MakeD3D12TextureResource(
        roughnessRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        arkeRes.renderWidth, arkeRes.renderHeight, DXGI_FORMAT_R8_UNORM);
    sl::Resource resSpecHitDist = MakeD3D12TextureResource(
        specHitDistRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        arkeRes.renderWidth, arkeRes.renderHeight, DXGI_FORMAT_R16_FLOAT);
    sl::Resource resColorOut = MakeD3D12TextureResource(
        arkeRes.colortex5, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        arkeRes.outputWidth, arkeRes.outputHeight, DXGI_FORMAT_R16G16B16A16_FLOAT);

    const sl::ResourceTag tags[] = {
        sl::ResourceTag(&resColorIn,     sl::kBufferTypeScalingInputColor,   sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
        sl::ResourceTag(&resAlbedo,      sl::kBufferTypeAlbedo,               sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
        sl::ResourceTag(&resSpecAlbedo,  sl::kBufferTypeSpecularAlbedo,       sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
        sl::ResourceTag(&resNormals,     sl::kBufferTypeNormals,              sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
        sl::ResourceTag(&resMvec,        sl::kBufferTypeMotionVectors,        sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
        sl::ResourceTag(&resDepth,       sl::kBufferTypeDepth,                sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
        sl::ResourceTag(&resRoughness,   sl::kBufferTypeRoughness,            sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
        sl::ResourceTag(&resSpecHitDist, sl::kBufferTypeSpecularHitDistance,  sl::ResourceLifecycle::eValidUntilEvaluate, &internalExtent),
        sl::ResourceTag(&resColorOut,    sl::kBufferTypeScalingOutputColor,  sl::ResourceLifecycle::eValidUntilEvaluate, &nativeExtent),
    };

    if (SL_FAILED(res, mFnSetTagForFrame(*frameToken, viewport, tags, static_cast<uint32_t>(std::size(tags)), cmdList))) {
        return false;
    }

    // 4. Evaluate DLSS-RR on Bedrock's graphics command list
    const sl::BaseStructure* inputs[] = { &viewport };
    if (SL_FAILED(res, mFnEvaluateFeature(sl::kFeatureDLSS_RR, *frameToken, inputs, static_cast<uint32_t>(std::size(inputs)), cmdList))) {
        return false;
    }

    return true;
#else
    (void)cmdList;
    (void)arkeRes;
    (void)roughnessRes;
    (void)specHitDistRes;
    (void)cam;
    (void)jitter;
    (void)frameIndex;
    (void)resetHistory;
    return false;
#endif
}

void StreamlineManager::FreeViewportResources() {
#ifdef VANILLART_HAS_STREAMLINE
    if (mDeviceAttached && mFnFreeResources != nullptr) {
        const sl::ViewportHandle viewport(0u);
        mFnFreeResources(sl::kFeatureDLSS_RR, viewport);
    }
#endif
}

void StreamlineManager::Shutdown() {
#ifdef VANILLART_HAS_STREAMLINE
    if (mDeviceAttached) {
        FreeViewportResources();
        mDeviceAttached  = false;
        mDlssRrSupported = false;
    }
    if (mInitialized) {
        if (mFnShutdown != nullptr) {
            mFnShutdown();
        }
        mInitialized = false;
    }
    if (mInterposerModule != nullptr) {
        FreeLibrary(mInterposerModule);
        mInterposerModule = nullptr;
    }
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
    mFnDLSSDGetOptimalSettings = nullptr;
    mFnDLSSDSetOptions        = nullptr;
    mFnDLSSDGetState          = nullptr;
#endif
}

} // namespace vanillart::dlss
