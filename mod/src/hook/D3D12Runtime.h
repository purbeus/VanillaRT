#pragma once

#include "ContractABI.h"
#include "RuntimeBridge.h"
#include "camera/HaltonJitter.h"
#include "core/IGBufferFrontend.h"
#include "dlss/StreamlineManager.h"
#include "hook/ResourceStateTracker.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <wrl/client.h>

namespace vibrantpt::hook {

struct RenderDragonFrameTargets;

using DeviceReadyCallback = std::function<void(ID3D12Device* device)>;

using PreDXRCallback = std::function<void(
    ID3D12GraphicsCommandList*          cmdList,
    const camera::CameraHistoryTracker& camera
)>;

using RayQueryCallback = std::function<void(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::VibrantPtFrameResources&      frameRes,
    const ResourceStateTracker&         stateTracker,
    const camera::CameraHistoryTracker& camera,
    const camera::JitterSample&         jitter,
    uint32_t                            frameIndex,
    ID3D12QueryHeap*                    tsHeap,
    uint32_t                            tsBase
)>;

/// Passively hooks Bedrock/RenderDragon's real D3D12 device, command list, and DXGI swapchain
/// via vendored MinHook (zero legacy-loader hook dependency, zero dummy windows/devices) to:
///  1. Discover colortex0..7 and depthtex0 by format & resolution.
///  2. Safely request D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS on RGBA16F RTs with fallback.
///  3. Intercept the G-buffer -> final.fsh transition boundary to run Stage B (RayQuery),
///     Stage C (Streamline DLSS-RR), Stage C2 (Translucent), Stage D (HLSL CSFinalPost),
///     and the in-game F8 ImGui overlay on Present.
class D3D12Runtime : public core::IGBufferFrontend {
public:
    static D3D12Runtime& Instance() noexcept;

    bool Install(
        dlss::StreamlineManager* streamline,
        ResourceStateTracker*    stateTracker,
        const PlatformServices&  services,
        bool                     allowLoadLibrary = false
    );
    void Uninstall();

    void SetDeviceReadyCallback(DeviceReadyCallback cb) { mDeviceReadyCb = std::move(cb); }
    void SetPreDXRCallback(PreDXRCallback cb) { mPreDxrCb = std::move(cb); }
    using TranslucentCallback = std::function<void(ID3D12GraphicsCommandList*, const abi::VibrantPtFrameResources&, ID3D12Resource*)>;
    void SetTranslucentCallback(TranslucentCallback cb) { std::lock_guard<std::mutex> lock(mMutex); mTranslucentCb = std::move(cb); }
    using GlassCompositeCallback = std::function<void(ID3D12GraphicsCommandList*, const abi::VibrantPtFrameResources&, ID3D12Resource*, ID3D12Resource*, ID3D12Resource*)>;
    void SetGlassCompositeCallback(GlassCompositeCallback cb) { std::lock_guard<std::mutex> lock(mMutex); mGlassCompositeCb = std::move(cb); }
    void SetRayQueryCallback(RayQueryCallback cb) { mRayQueryCb = std::move(cb); }
    using WorldResetCallback = std::function<void()>;
    void SetWorldResetCallback(WorldResetCallback cb) { std::lock_guard<std::mutex> lock(mMutex); mWorldResetCb = std::move(cb); }
    void SetLightingHistoryResetCallback(WorldResetCallback cb) { std::lock_guard<std::mutex> lock(mMutex); mLightingHistoryResetCb = std::move(cb); }
    void TriggerWorldReset(const char* reason) noexcept;
    [[nodiscard]] static uint64_t WorldResetEpoch() noexcept;
    void SetTLASResource(ID3D12Resource* tlas) noexcept { mTlasResource = tlas; }

    /// Feeds updated unjittered camera transforms from the game/camera hook into the tracker.
    void UpdateCamera(
        const float rowMajorView[16],
        const float rowMajorProjUnjittered[16],
        const float cameraPosWorld[3],
        float       nearPlane,
        float       farPlane,
        float       fovRadians,
        float       aspectRatio,
        bool        depthInverted
    ) noexcept;

    /// Feeds live sun/moon/sky/weather state into CameraHistoryTracker for FrameConstants.
    void SetEnvironment(
        const float sunDir[3],
        float       sunAngularRadiusRad,
        const float sunRadiance[3],
        float       sunElevationSin,
        const float skyZenith[3],
        float       rainStrength,
        const float skyHorizon[3],
        float       timeOfDayNorm
    ) noexcept;

    void SetBiomeAtmosphere(const float params28[28]) noexcept;

    void SetTlasStats(uint32_t instCount, uint32_t emissiveCount) noexcept {
        mActiveTlasInstances = instCount;
        mActiveEmissiveCount = emissiveCount;
    }

    void SetEntityMotionBoxes(const abi::EntityMotionBox* boxes, uint32_t count) noexcept;
    [[nodiscard]] static uint64_t GetEntityMotionConsumedSeq() noexcept;
    static void NotifyEntityMotionConsumed() noexcept;

    static void LogCalibrationLine(const char* line) noexcept;
    static void LogInfoLine(const char* line) noexcept;
    [[nodiscard]] static uint32_t ResizeResetFramesRemaining() noexcept;
    static void SetResizeResetFramesRemaining(uint32_t frames) noexcept;

    [[nodiscard]] const char* FrontendName() const noexcept override { return "VibrantPT-D3D12-MinHook"; }
    [[nodiscard]] bool IsInstalled() const noexcept override { return mInstalled; }
    [[nodiscard]] ID3D12Device* Device() const noexcept override { return mDevice; }
    [[nodiscard]] const abi::VibrantPtFrameResources& FrameResources() const noexcept override { return mFrameRes; }
    [[nodiscard]] uint32_t FrameIndex() const noexcept override { return mFrameIndex; }
    [[nodiscard]] const camera::JitterSample& CurrentJitter() const noexcept { return mCurrJitter; }

    struct LiveTuning {
        bool  enableDlssRr = true, bayerCrush = true, tintedShadows = true, distanceFog = true, groundFog = true;
        bool  enableRtDlssSr = true, worldTexelSmooth = false; int lightingPipeline = 0, worldTexelRes = 1;
        bool  entityMotionVectors = true, preDlssShadowSnap = false, halfRateGi = false; int debugView = 0;
        int   directLightSamples = 1, volumetricQuality = 1, reflectionQuality = 1, sharcUpdateRate = 1, dlssRrPreset = 2;
        float bayerLevels = 31.0f, shadowSoftness = 1.0f, sunBrightness = 1.0f, moonBrightness = 0.35f, giBounceStrength = 1.0f;
        float blocklightBrightness = 1.0f, blocklightR = 1.0f, blocklightG = 1.0f, blocklightB = 1.0f;
        float groupScale[6]{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.10f };
        float skySteps = 32.0f, skyDitherSize = 560.0f, sunsetWarmth = 1.60f, cloudSss = 1.0f;
        float distFogStart = 96.0f, distFogDensity = 1.25f, groundFogStart = 32.0f, groundFogDensity = 0.15f;
        float waterClarity = 1.0f, waterReflectivity = 1.0f, glassOpacity = 1.0f;
    };
    static LiveTuning GetLiveTuning() noexcept;
    static void GetLiveBiomeAtmosphere(float out28[28]) noexcept;
    static void SetLiveCloudNoiseParams(float scaleXZ, float wispyMix) noexcept;
    static void GetLiveCloudNoiseParams(float& outScaleXZ, float& outWispyMix) noexcept;
    static void SetLiveCloudShape(const float shape16[16]) noexcept;
    static void GetLiveCloudShape(float out16[16]) noexcept;
    static void SetLiveVibrantVisualsEnv(const float env12[12]) noexcept;
    static void GetLiveVibrantVisualsEnv(float out12[12]) noexcept;
    static void SetLiveMoonPhaseNorm(float moonPhaseNorm) noexcept;
    static float GetLiveMoonPhaseNorm() noexcept;
    static void RecordStreamerMs(double ms) noexcept;

private:
    D3D12Runtime() = default;
    ~D3D12Runtime() { Uninstall(); }

    struct InstalledHook {
        void* target = nullptr;
        void* detour = nullptr;
    };

    struct CommandListState {
        ID3D12DescriptorHeap*                                descriptorHeaps[2]{};
        uint32_t                                             descriptorHeapCount = 0u;
        ID3D12DescriptorHeap*                                cbvSrvUavHeap   = nullptr;
        ID3D12RootSignature*                                 graphicsRootSig = nullptr;
        ID3D12PipelineState*                                 pipelineState   = nullptr;
        std::unordered_map<UINT, D3D12_GPU_DESCRIPTOR_HANDLE> graphicsRootTables;
        std::unordered_map<UINT, D3D12_GPU_VIRTUAL_ADDRESS>   graphicsRootCbvs;
        D3D12_VERTEX_BUFFER_VIEW                             vbViews[8]{};
        uint32_t                                             vbValidMask     = 0u;
        D3D12_INDEX_BUFFER_VIEW                              ibView{};
        bool                                                 ibValid         = false;
        D3D12_GPU_VIRTUAL_ADDRESS                            rootCbvs[16]{};
        D3D12_GPU_DESCRIPTOR_HANDLE                          rootTables[16]{};
    };

    struct PerfSampleRow {
        uint32_t frameIdx     = 0u;
        double   presentMs    = 0.0;
        double   tlasMs       = 0.0;
        double   dsMs         = 0.0;
        double   b0Ms         = 0.0;
        double   b1VisMs      = 0.0;
        double   b2TraceMs    = 0.0;
        double   b3ResMs      = 0.0;
        double   b4CompMs     = 0.0;
        double   b4vMs        = 0.0;
        double   b4aMs        = 0.0;
        double   b4bMs        = 0.0;
        double   rayqueryMs   = 0.0;
        double   dlssRrMs     = 0.0;
        double   c2TransMs    = 0.0;
        double   postMs       = 0.0;
        double   finalMs      = 0.0;
        double   cpuPreDxrMs  = 0.0;
        double   cpuDxrMs     = 0.0;
        double   cpuPresentMs = 0.0;
    };

    bool InstallSingleHook(void* target, void* detour, void** outOriginal);
    void LazyHookFactory(IUnknown* factoryUnknown);
    void LazyHookDevice(ID3D12Device* device);
    void LazyHookCommandQueue(ID3D12CommandQueue* queue);
    void LazyHookCommandList(ID3D12GraphicsCommandList* cmdList);
    void LazyHookSwapChain(IDXGISwapChain* swapChain);

    void ClassifyAndTrackResource(
        ID3D12Resource*            res,
        const D3D12_RESOURCE_DESC& desc,
        D3D12_RESOURCE_STATES      initialState = D3D12_RESOURCE_STATE_COMMON
    );
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE ResolveRtvHandle(
        const D3D12_CPU_DESCRIPTOR_HANDLE* handles,
        UINT                               index,
        BOOL                               isSingleRange
    ) const noexcept;
    void RegisterRTV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res);
    void RegisterDSV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res);
    void RestoreCommandListState(ID3D12GraphicsCommandList* cmdList, const CommandListState& state);
    void ExecuteLightingAndDLSSRR(ID3D12GraphicsCommandList* cmdList);
    bool EnsureRdSpliceResources(uint32_t outW, uint32_t outH) noexcept;
    void ReleaseRdSpliceResources() noexcept;
    bool RecordRdSpliceLists(
        ID3D12GraphicsCommandList4*     listA0,
        ID3D12GraphicsCommandList4*     listA1,
        ID3D12GraphicsCommandList4*     listA2,
        ID3D12GraphicsCommandList4*     listCPre,
        ID3D12GraphicsCommandList4*     listC,
        ID3D12GraphicsCommandList4*     listB,
        const RenderDragonFrameTargets& targets,
        bool                            hasPreActorCopy,
        bool                            hasTranslucentSplice,
        bool                            hasForwardSplice,
        ID3D12CommandList* const*       submittedLists,
        uint32_t                        actorStartIdx,
        uint32_t                        opaqueDoneIdx
    );
    bool EnsureTimestampResources() noexcept;
    bool EnsureCaptureResources(
        const D3D12_RESOURCE_DESC& bbDesc,
        ID3D12Resource*            c0Res,
        ID3D12Resource*            c5Res,
        bool                       needHdr
    ) noexcept;
    void ReleaseProfilerAndCaptureResources() noexcept;
    void PollControlFiles() noexcept;
    void CaptureFrameBeforePresent() noexcept;
    void RecordHdrTapCopy(
        ID3D12GraphicsCommandList* cmdList,
        ID3D12Resource*            srcRes,
        D3D12_RESOURCE_STATES      currentState,
        ID3D12Resource*            readbackBuf,
        const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint
    ) noexcept;

    // Entry-point detours (d3d12.dll & dxgi.dll)
    static HRESULT WINAPI HookD3D12CreateDevice(
        IUnknown*         pAdapter,
        D3D_FEATURE_LEVEL MinimumFeatureLevel,
        REFIID            riid,
        void**            ppDevice
    );
    static HRESULT WINAPI HookCreateDXGIFactory1(REFIID riid, void** ppFactory);
    static HRESULT WINAPI HookCreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory);

    // Factory detours
    static HRESULT STDMETHODCALLTYPE HookCreateSwapChain(
        IDXGIFactory*         self,
        IUnknown*             pDevice,
        DXGI_SWAP_CHAIN_DESC* pDesc,
        IDXGISwapChain**      ppSwapChain
    );
    static HRESULT STDMETHODCALLTYPE HookCreateSwapChainForHwnd(
        IDXGIFactory2*                        self,
        IUnknown*                             pDevice,
        HWND                                  hWnd,
        const DXGI_SWAP_CHAIN_DESC1*          pDesc,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
        IDXGIOutput*                          pRestrictToOutput,
        IDXGISwapChain1**                     ppSwapChain
    );
    static HRESULT STDMETHODCALLTYPE HookCreateSwapChainForCoreWindow(
        IDXGIFactory2*               self,
        IUnknown*                    pDevice,
        IUnknown*                    pWindow,
        const DXGI_SWAP_CHAIN_DESC1* pDesc,
        IDXGIOutput*                 pRestrictToOutput,
        IDXGISwapChain1**            ppSwapChain
    );

    // Device detours
    static HRESULT STDMETHODCALLTYPE HookCreateCommandList(
        ID3D12Device*           self,
        UINT                    nodeMask,
        D3D12_COMMAND_LIST_TYPE type,
        ID3D12CommandAllocator* pCommandAllocator,
        ID3D12PipelineState*    pInitialState,
        REFIID                  riid,
        void**                  ppCommandList
    );
    static HRESULT STDMETHODCALLTYPE HookCreateCommittedResource(
        ID3D12Device*                self,
        const D3D12_HEAP_PROPERTIES* pHeapProperties,
        D3D12_HEAP_FLAGS             HeapFlags,
        const D3D12_RESOURCE_DESC*   pDesc,
        D3D12_RESOURCE_STATES        InitialResourceState,
        const D3D12_CLEAR_VALUE*     pOptimizedClearValue,
        REFIID                       riidResource,
        void**                       ppvResource
    );
    static void STDMETHODCALLTYPE HookCreateRenderTargetView(
        ID3D12Device*                        self,
        ID3D12Resource*                      pResource,
        const D3D12_RENDER_TARGET_VIEW_DESC* pDesc,
        D3D12_CPU_DESCRIPTOR_HANDLE          DestDescriptor
    );
    static void STDMETHODCALLTYPE HookCreateDepthStencilView(
        ID3D12Device*                         self,
        ID3D12Resource*                       pResource,
        const D3D12_DEPTH_STENCIL_VIEW_DESC*  pDesc,
        D3D12_CPU_DESCRIPTOR_HANDLE           DestDescriptor
    );

    // CommandList & SwapChain detours
    static void STDMETHODCALLTYPE HookSetPipelineState(
        ID3D12GraphicsCommandList* self,
        ID3D12PipelineState*       pPipelineState
    );
    static void STDMETHODCALLTYPE HookResourceBarrier(
        ID3D12GraphicsCommandList*    self,
        UINT                          NumBarriers,
        const D3D12_RESOURCE_BARRIER* pBarriers
    );
    static void STDMETHODCALLTYPE HookSetDescriptorHeaps(
        ID3D12GraphicsCommandList*   self,
        UINT                         NumDescriptorHeaps,
        ID3D12DescriptorHeap* const* ppDescriptorHeaps
    );
    static void STDMETHODCALLTYPE HookSetGraphicsRootSignature(
        ID3D12GraphicsCommandList* self,
        ID3D12RootSignature*       pRootSignature
    );
    static void STDMETHODCALLTYPE HookSetGraphicsRootDescriptorTable(
        ID3D12GraphicsCommandList*  self,
        UINT                        RootParameterIndex,
        D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor
    );
    static void STDMETHODCALLTYPE HookSetGraphicsRootConstantBufferView(
        ID3D12GraphicsCommandList* self,
        UINT                       RootParameterIndex,
        D3D12_GPU_VIRTUAL_ADDRESS  BufferLocation
    );
    static void STDMETHODCALLTYPE HookExecuteCommandLists(
        ID3D12CommandQueue*       self,
        UINT                      NumCommandLists,
        ID3D12CommandList* const* ppCommandLists
    );
    static void STDMETHODCALLTYPE HookDispatch(
        ID3D12GraphicsCommandList* self,
        UINT                       ThreadGroupCountX,
        UINT                       ThreadGroupCountY,
        UINT                       ThreadGroupCountZ
    );
    static void STDMETHODCALLTYPE HookOMSetRenderTargets(
        ID3D12GraphicsCommandList*         self,
        UINT                               NumRenderTargetDescriptors,
        const D3D12_CPU_DESCRIPTOR_HANDLE* pRenderTargetDescriptors,
        BOOL                               RTsSingleHandleToDescriptorRange,
        const D3D12_CPU_DESCRIPTOR_HANDLE* pDepthStencilDescriptor
    );
    static HRESULT STDMETHODCALLTYPE HookPresent(
        IDXGISwapChain* self,
        UINT            SyncInterval,
        UINT            Flags
    );
    static HRESULT STDMETHODCALLTYPE HookResizeBuffers(
        IDXGISwapChain* self,
        UINT            BufferCount,
        UINT            Width,
        UINT            Height,
        DXGI_FORMAT     NewFormat,
        UINT            SwapChainFlags
    );
    static HRESULT STDMETHODCALLTYPE HookResizeBuffers1(
        IDXGISwapChain3* self,
        UINT             BufferCount,
        UINT             Width,
        UINT             Height,
        DXGI_FORMAT      Format,
        UINT             SwapChainFlags,
        const UINT*      pCreationNodeMask,
        IUnknown* const* ppPresentQueue
    );
    void PrepareForSwapChainResize() noexcept;
    void FinishSwapChainResize(IDXGISwapChain* self, UINT Width, UINT Height) noexcept;

    // Originals
    using FnD3D12CreateDevice         = decltype(&HookD3D12CreateDevice);
    using FnCreateDXGIFactory1        = decltype(&HookCreateDXGIFactory1);
    using FnCreateDXGIFactory2        = decltype(&HookCreateDXGIFactory2);
    using FnCreateSwapChain           = decltype(&HookCreateSwapChain);
    using FnCreateSwapChainForHwnd    = decltype(&HookCreateSwapChainForHwnd);
    using FnCreateSwapChainForCoreWnd = decltype(&HookCreateSwapChainForCoreWindow);
    using FnCreateCommandList         = decltype(&HookCreateCommandList);
    using FnCreateCommittedResource   = decltype(&HookCreateCommittedResource);
    using FnCreateRenderTargetView           = decltype(&HookCreateRenderTargetView);
    using FnCreateDepthStencilView           = decltype(&HookCreateDepthStencilView);
    using FnSetPipelineState                 = decltype(&HookSetPipelineState);
    using FnResourceBarrier                  = decltype(&HookResourceBarrier);
    using FnSetDescriptorHeaps               = decltype(&HookSetDescriptorHeaps);
    using FnSetGraphicsRootSignature         = decltype(&HookSetGraphicsRootSignature);
    using FnSetGraphicsRootDescriptorTable   = decltype(&HookSetGraphicsRootDescriptorTable);
    using FnSetGraphicsRootConstantBufferView = decltype(&HookSetGraphicsRootConstantBufferView);
    using FnExecuteCommandLists                = decltype(&HookExecuteCommandLists);
    using FnDispatch                         = decltype(&HookDispatch);
    using FnOMSetRenderTargets               = decltype(&HookOMSetRenderTargets);
    using FnPresent                          = decltype(&HookPresent);
    using FnResizeBuffers                    = decltype(&HookResizeBuffers);
    using FnResizeBuffers1                   = decltype(&HookResizeBuffers1);

    FnD3D12CreateDevice                 mOrigD3D12CreateDevice                 = nullptr;
    FnCreateDXGIFactory1                mOrigCreateDXGIFactory1                = nullptr;
    FnCreateDXGIFactory2                mOrigCreateDXGIFactory2                = nullptr;
    FnCreateSwapChain                   mOrigCreateSwapChain                   = nullptr;
    FnCreateSwapChainForHwnd            mOrigCreateSwapChainForHwnd            = nullptr;
    FnCreateSwapChainForCoreWnd         mOrigCreateSwapChainForCoreWnd         = nullptr;
    FnCreateCommandList                 mOrigCreateCommandList                 = nullptr;
    FnCreateCommittedResource           mOrigCreateCommittedResource           = nullptr;
    FnCreateRenderTargetView            mOrigCreateRenderTargetView            = nullptr;
    FnCreateDepthStencilView            mOrigCreateDepthStencilView            = nullptr;
    FnSetPipelineState                  mOrigSetPipelineState                  = nullptr;
    FnResourceBarrier                   mOrigResourceBarrier                   = nullptr;
    FnSetDescriptorHeaps                mOrigSetDescriptorHeaps                = nullptr;
    FnSetGraphicsRootSignature          mOrigSetGraphicsRootSignature          = nullptr;
    FnSetGraphicsRootDescriptorTable    mOrigSetGraphicsRootDescriptorTable    = nullptr;
    FnSetGraphicsRootConstantBufferView mOrigSetGraphicsRootConstantBufferView = nullptr;
    FnExecuteCommandLists               mOrigExecuteCommandLists               = nullptr;
    FnDispatch                          mOrigDispatch                          = nullptr;
    FnOMSetRenderTargets                mOrigOMSetRenderTargets                = nullptr;
    FnPresent                           mOrigPresent                           = nullptr;
    FnResizeBuffers                     mOrigResizeBuffers                     = nullptr;
    FnResizeBuffers1                    mOrigResizeBuffers1                    = nullptr;

    std::atomic<bool> mFactoryHooksAttempted{ false };
    std::atomic<bool> mDeviceHooksAttempted{ false };
    std::atomic<bool> mCmdQueueHooksAttempted{ false };
    std::atomic<bool> mCmdListHooksAttempted{ false };
    std::atomic<bool> mSwapChainHooksAttempted{ false };

    PlatformServices           mServices{};
    std::vector<InstalledHook> mInstalledHooks;
    std::mutex                 mMutex;

    dlss::StreamlineManager* mStreamline   = nullptr;
    ResourceStateTracker*    mStateTracker = nullptr;
    DeviceReadyCallback      mDeviceReadyCb;
    PreDXRCallback           mPreDxrCb;
    RayQueryCallback         mRayQueryCb;
    WorldResetCallback       mWorldResetCb;
    WorldResetCallback       mLightingHistoryResetCb;

    ID3D12Device*            mDevice       = nullptr;
    ID3D12CommandQueue*      mCommandQueue = nullptr;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> mSwapChain;
    ID3D12Resource*          mTlasResource = nullptr;

    abi::VibrantPtFrameResources      mFrameRes{};
    camera::CameraHistoryTracker mCamera{};
    camera::JitterSample         mCurrJitter{};

    std::unordered_map<SIZE_T, ID3D12Resource*>                      mRtvToResource;
    std::unordered_map<SIZE_T, ID3D12Resource*>                      mDsvToResource;
    std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES>       mTrackedResourceStates;
    struct CmdListShard {
        std::mutex mutex;
        std::unordered_map<ID3D12GraphicsCommandList*, CommandListState> map;
    };
    static constexpr size_t kCmdListShardCount = 16u;
    std::array<CmdListShard, kCmdListShardCount> mCmdListShards;
    [[nodiscard]] CmdListShard& GetCmdListShard(ID3D12GraphicsCommandList* cmdList) noexcept {
        return mCmdListShards[(reinterpret_cast<uintptr_t>(cmdList) >> 6u) & (kCmdListShardCount - 1u)];
    }
    void ClearAllCmdListShards() noexcept;
    void PurgeTrackedResourceMapsLocked() noexcept;
    std::vector<ID3D12Resource*>                                     mSwapchainBackbuffers;
    std::vector<ID3D12Resource*>                                     mHdrRgba16fTargets;
    uint64_t                                                         mHdrRgba16fWidth  = 0ull;
    uint32_t                                                         mHdrRgba16fHeight = 0u;
    std::atomic<bool>                                                mPendingWorldReset{ false };
    std::atomic<bool>                                                mPendingLegacyReload{ false };
    uint64_t                                                         mAppliedStyleShaderGen = 0ull;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>                      mActiveStyleFinalPostPso;
    std::vector<std::pair<Microsoft::WRL::ComPtr<ID3D12PipelineState>, uint32_t>> mRetiredStylePsos;
    void ProcessPendingWorldResetOnRenderThread() noexcept;
    TranslucentCallback                                              mTranslucentCb;
    GlassCompositeCallback mGlassCompositeCb;
    Microsoft::WRL::ComPtr<ID3D12Resource>                           mOpaqueDepthTex;
    D3D12_RESOURCE_STATES                                            mOpaqueDepthState = D3D12_RESOURCE_STATE_COPY_DEST;
    uint32_t                                                         mOpaqueDepthW     = 0u;
    uint32_t                                                         mOpaqueDepthH     = 0u;
    DXGI_FORMAT                                                      mOpaqueDepthFmt   = DXGI_FORMAT_UNKNOWN;
    bool                                                             mOpaqueDepthCopiedThisFrame = false;
    bool EnsureOpaqueDepthCopy(ID3D12Resource* srcDepth);

    // Frame-level G-buffer/DLSS-RR state (survives nvoglv64 command-list splits)
    ID3D12Resource* mLastRgba16fToSrv       = nullptr;
    bool            mGbufferSeenThisFrame   = false;
    bool            mDlssEvaluatedThisFrame = false;

    // Mod-owned fenced 3-frame RenderDragon splice command-list ring (w29)
    static constexpr uint32_t kRdSpliceSlots = 6u;
    struct RdSpliceSlot {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator>     allocA0;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator>     allocA;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator>     allocA2;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator>     allocB;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator>     allocCPre;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator>     allocC;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> listA0;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> listA;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> listA2;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> listB;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> listCPre;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> listC;
        uint64_t                                           fenceValue = 0ull;
    };
    using DrawInstancedFn        = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
    using DrawIndexedInstancedFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, INT, UINT);
    using CmdListResetFn         = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
    using CreateGraphicsPsoFn    = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**);
    using CreateComputePsoFn     = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**);
    using CreatePipelineStateFn  = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device2*, const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**);
    using CreateCbvFn            = void(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
    using CopyDescriptorsSimpleFn = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE);
    using IASetIndexBufferFn     = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, const D3D12_INDEX_BUFFER_VIEW*);
    using IASetVertexBuffersFn   = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, const D3D12_VERTEX_BUFFER_VIEW*);
    DrawInstancedFn        mOrigDrawInstanced        = nullptr;
    DrawIndexedInstancedFn mOrigDrawIndexedInstanced = nullptr;
    CmdListResetFn         mOrigCmdListReset         = nullptr;
    CreateGraphicsPsoFn    mOrigCreateGraphicsPso    = nullptr;
    CreateComputePsoFn     mOrigCreateComputePso     = nullptr;
    CreatePipelineStateFn  mOrigCreatePipelineState  = nullptr;
    CreateCbvFn            mOrigCreateCbv            = nullptr;
    CopyDescriptorsSimpleFn mOrigCopyDescriptorsSimple = nullptr;
    IASetIndexBufferFn     mOrigIASetIndexBuffer     = nullptr;
    IASetVertexBuffersFn   mOrigIASetVertexBuffers   = nullptr;
    UINT                   mCbvDescriptorSize        = 0u;
    using SetMaxFrameLatencyFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain2*, UINT);
    SetMaxFrameLatencyFn mOrigSetMaxFrameLatency = nullptr;
    static HRESULT STDMETHODCALLTYPE HookSetMaximumFrameLatency(IDXGISwapChain2* self, UINT MaxLatency);
    void ApplySwapChainMaxFrameLatency(IDXGISwapChain* sc, uint32_t targetLat) noexcept;
    static void STDMETHODCALLTYPE HookDrawInstanced(ID3D12GraphicsCommandList* self, UINT VertexCountPerInstance, UINT InstanceCount, UINT StartVertexLocation, UINT StartInstanceLocation);
    static void STDMETHODCALLTYPE HookDrawIndexedInstanced(ID3D12GraphicsCommandList* self, UINT IndexCountPerInstance, UINT InstanceCount, UINT StartIndexLocation, INT BaseVertexLocation, UINT StartInstanceLocation);
    static HRESULT STDMETHODCALLTYPE HookCmdListReset(ID3D12GraphicsCommandList* self, ID3D12CommandAllocator* pAllocator, ID3D12PipelineState* pInitialState);
    static HRESULT STDMETHODCALLTYPE HookCreateGraphicsPipelineState(ID3D12Device* self, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState);
    static HRESULT STDMETHODCALLTYPE HookCreateComputePipelineState(ID3D12Device* self, const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState);
    static HRESULT STDMETHODCALLTYPE HookCreatePipelineState(ID3D12Device2* self, const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc, REFIID riid, void** ppPipelineState);
    static void STDMETHODCALLTYPE HookCreateConstantBufferView(ID3D12Device* self, const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    static void STDMETHODCALLTYPE HookCopyDescriptorsSimple(ID3D12Device* self, UINT NumDescriptors, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptorRangeStart, D3D12_CPU_DESCRIPTOR_HANDLE SrcDescriptorRangeStart, D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType);
    static void STDMETHODCALLTYPE HookIASetIndexBuffer(ID3D12GraphicsCommandList* self, const D3D12_INDEX_BUFFER_VIEW* pView);
    static void STDMETHODCALLTYPE HookIASetVertexBuffers(ID3D12GraphicsCommandList* self, UINT StartSlot, UINT NumViews, const D3D12_VERTEX_BUFFER_VIEW* pViews);

    RdSpliceSlot                           mRdSpliceRing[kRdSpliceSlots]{};
    Microsoft::WRL::ComPtr<ID3D12Fence>    mRdSpliceFence;
    HANDLE                                 mRdSpliceFenceEvent = nullptr;
    uint64_t                               mRdSpliceFenceVal   = 0ull;
    uint32_t                               mRdSpliceCursor     = 0u;
    Microsoft::WRL::ComPtr<ID3D12Resource> mRdOutputLdr;
    Microsoft::WRL::ComPtr<ID3D12Resource> mRdC6;
    Microsoft::WRL::ComPtr<ID3D12Resource> mRdC7;
    Microsoft::WRL::ComPtr<ID3D12Resource> mRdOpaqueDepthCopy;
    Microsoft::WRL::ComPtr<ID3D12Resource> mPreActorDepth;
    uint32_t                               mRdOutputW          = 0u;
    uint32_t                               mRdOutputH          = 0u;
    uint32_t                               mLastSwapW          = 0u;
    uint32_t                               mLastSwapH          = 0u;
    bool                                   mRdSpliceLogged     = false;

    // Ring-buffered GPU timestamp profiler (CONTRACT.md §3.2.6)
    // Per-slot indices: 0=PreTLAS, 1=PostTLAS, 2=PostDS, 3=PostB0, 4=PostB1, 5=PostB2,
    //                   6=PostB3, 7=PostB4, 8=PostDLSS, 9=PostC2, 10=PostFinal
    static constexpr uint32_t kTimestampRingSlots = 4u;
    static constexpr uint32_t kQueriesPerSlot     = 14u;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> mTimestampHeap;
    Microsoft::WRL::ComPtr<ID3D12Resource>  mTimestampReadback;
    UINT64                                  mGpuTimestampFreq    = 0ull;
    uint32_t                                mTimestampWriteIdx   = 0u;
    uint32_t                                mActiveTsSlot        = 0u;
    ID3D12GraphicsCommandList*              mActiveTsCmdList     = nullptr;
    bool                                    mActiveTsFrameValid  = false;
    bool                                    mTsSlotExecuted[kTimestampRingSlots]{};
    bool                                    mTsSlotHasFinal[kTimestampRingSlots]{};
    uint32_t                                mTsSlotFrameIdx[kTimestampRingSlots]{};
    LARGE_INTEGER                           mQpcFreq{};
    LARGE_INTEGER                           mPrevPresentQpc{};
    bool                                    mHasPrevQpc = false;

    // Headless perf benchmark state (image capture disabled)
    bool                       mBenchActive       = false;
    uint32_t                   mBenchTargetFrames = 0u;
    std::string                mBenchCsvPath;
    std::vector<PerfSampleRow> mBenchRows;
    double                     mLastCpuPreDxrMs   = 0.0;
    double                     mLastCpuDxrMs      = 0.0;
    double                     mLastCpuPresentMs  = 0.0;

    // Non-invasive swapchain + optional HDR tap capture state (CONTRACT.md §3.2.5)
    bool                                    mCaptureActive       = false;
    bool                                    mCaptureDumpHdr      = false;
    uint32_t                                mCaptureTargetFrames = 0u;
    uint32_t                                mCaptureWrittenCount = 0u;
    bool                                    mHdrCopiedThisFrame  = false;
    std::string                             mCaptureOutDir;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator>    mCaptureAllocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> mCaptureCmdList;
    Microsoft::WRL::ComPtr<ID3D12Fence>               mCaptureFence;
    HANDLE                                            mCaptureFenceEvent = nullptr;
    UINT64                                            mCaptureFenceVal   = 0ull;
    Microsoft::WRL::ComPtr<ID3D12Resource>            mCaptureReadback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT                mCaptureFootprint{};
    uint64_t                                          mCaptureReadbackBytes = 0ull;
    Microsoft::WRL::ComPtr<ID3D12Resource>            mHdrReadbackC0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT                mHdrFootprintC0{};
    uint64_t                                          mHdrBytesC0 = 0ull;
    Microsoft::WRL::ComPtr<ID3D12Resource>            mHdrReadbackC5;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT                mHdrFootprintC5{};
    uint64_t                                          mHdrBytesC5 = 0ull;

    UINT     mRtvDescriptorSize   = 0u;
    uint32_t mFrameIndex          = 0u;
    uint32_t mFramesSinceCamera   = 0u;
    uint32_t mFramesSinceCamPush  = 0u;
    uint32_t mTriggerCount        = 0u;
    uint32_t mSkipLogCount        = 0u;
    uint32_t mDlssFailLogCount    = 0u;
    uint32_t mActiveTlasInstances = 0u;
    uint32_t mActiveEmissiveCount = 0u;
    uint32_t mCalibTextureCount   = 0u;
    uint32_t mCalibLinesInFrame = 0u;
    bool     mInstalled         = false;
    bool     mDeviceAttached    = false;
    bool     mDeviceReadyFired  = false;
    bool     mResetDlssHistory         = true;
    uint32_t mPendingResizeResetFrames = 0u;
    bool     mRdSplicedThisFrame       = false;
    uint32_t mResizeDiagLogFrames      = 0u;
    uint32_t mResizeSkipLogFrames      = 0u;
    bool     mCameraUpdated     = false;
    bool     mLastDlssOk        = false;
    bool     mCalibCameraLogged = false;
    bool     mCalibCapturing    = false;
    bool     mCalibFrameDone    = false;
    bool     mCalibExecLogged   = false;
    bool     mCalibTlasLogged   = false;
    bool     mDeviceRemovedLogged = false;
};

} // namespace vibrantpt::hook
