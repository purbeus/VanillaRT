#pragma once

#include "ContractABI.h"
#include "camera/HaltonJitter.h"
#include "dlss/StreamlineManager.h"
#include "hook/ResourceStateTracker.h"

#include <cstdint>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace vanillart::hook {

using DeviceReadyCallback = std::function<void(ID3D12Device* device)>;

using PreDXRCallback = std::function<void(
    ID3D12GraphicsCommandList*          cmdList,
    const camera::CameraHistoryTracker& camera
)>;

using RayQueryCallback = std::function<void(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::ArkeFrameResources&      arkeRes,
    const ResourceStateTracker&         stateTracker,
    const camera::CameraHistoryTracker& camera,
    const camera::JitterSample&         jitter,
    uint32_t                            frameIndex
)>;

/// Hooks Bedrock/Arke's D3D12 device, command list, and DXGI swapchain vtables to:
///  1. Discover colortex0..5 and depthtex0 by format & resolution.
///  2. Ensure colortex5 carries D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS for DLSS-RR output.
///  3. Intercept the G-buffer -> final.fsh transition boundary to run Stage B (RayQuery)
///     and Stage C (Streamline DLSS-RR) and restore Arke's descriptor heaps/root signature.
class D3D12ArkeHook {
public:
    static D3D12ArkeHook& Instance() noexcept;

    bool Install(
        dlss::StreamlineManager* streamline,
        ResourceStateTracker*    stateTracker
    );
    void Uninstall();

    void SetDeviceReadyCallback(DeviceReadyCallback cb) { mDeviceReadyCb = std::move(cb); }
    void SetPreDXRCallback(PreDXRCallback cb) { mPreDxrCb = std::move(cb); }
    void SetRayQueryCallback(RayQueryCallback cb) { mRayQueryCb = std::move(cb); }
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

    [[nodiscard]] bool IsInstalled() const noexcept { return mInstalled; }
    [[nodiscard]] ID3D12Device* Device() const noexcept { return mDevice; }
    [[nodiscard]] const abi::ArkeFrameResources& FrameResources() const noexcept { return mFrameRes; }
    [[nodiscard]] uint32_t FrameIndex() const noexcept { return mFrameIndex; }
    [[nodiscard]] const camera::JitterSample& CurrentJitter() const noexcept { return mCurrJitter; }

private:
    D3D12ArkeHook() = default;
    ~D3D12ArkeHook() { Uninstall(); }

    struct VTablePatch {
        void** vtable   = nullptr;
        size_t index    = 0;
        void*  original = nullptr;
        void*  detour   = nullptr;
    };

    struct CommandListState {
        std::vector<ID3D12DescriptorHeap*> descriptorHeaps;
        ID3D12RootSignature*               graphicsRootSig = nullptr;
        bool                               gbufferSeenThisFrame = false;
        bool                               dlssEvaluatedThisFrame = false;
    };

    bool PatchVTableSlot(void** vtable, size_t index, void* detour, void** outOriginal);
    void RestoreAllVTables();

    void ClassifyAndTrackResource(ID3D12Resource* res, const D3D12_RESOURCE_DESC& desc);
    void RegisterRTV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res);
    void RegisterDSV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res);
    void RestoreCommandListState(ID3D12GraphicsCommandList* cmdList, const CommandListState& state);
    void ExecuteLightingAndDLSSRR(ID3D12GraphicsCommandList* cmdList);

    // Detours
    static HRESULT STDMETHODCALLTYPE HookCreateCommittedResource(
        ID3D12Device*        self,
        const D3D12_HEAP_PROPERTIES* pHeapProperties,
        D3D12_HEAP_FLAGS     HeapFlags,
        const D3D12_RESOURCE_DESC* pDesc,
        D3D12_RESOURCE_STATES InitialResourceState,
        const D3D12_CLEAR_VALUE* pOptimizedClearValue,
        REFIID               riidResource,
        void**               ppvResource
    );

    static void STDMETHODCALLTYPE HookCreateRenderTargetView(
        ID3D12Device*                     self,
        ID3D12Resource*                   pResource,
        const D3D12_RENDER_TARGET_VIEW_DESC* pDesc,
        D3D12_CPU_DESCRIPTOR_HANDLE       DestDescriptor
    );

    static void STDMETHODCALLTYPE HookCreateDepthStencilView(
        ID3D12Device*                      self,
        ID3D12Resource*                    pResource,
        const D3D12_DEPTH_STENCIL_VIEW_DESC* pDesc,
        D3D12_CPU_DESCRIPTOR_HANDLE        DestDescriptor
    );

    static void STDMETHODCALLTYPE HookSetDescriptorHeaps(
        ID3D12GraphicsCommandList* self,
        UINT                       NumDescriptorHeaps,
        ID3D12DescriptorHeap* const* ppDescriptorHeaps
    );

    static void STDMETHODCALLTYPE HookSetGraphicsRootSignature(
        ID3D12GraphicsCommandList* self,
        ID3D12RootSignature*       pRootSignature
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

    // Originals
    using FnCreateCommittedResource = decltype(&HookCreateCommittedResource);
    using FnCreateRenderTargetView  = decltype(&HookCreateRenderTargetView);
    using FnCreateDepthStencilView  = decltype(&HookCreateDepthStencilView);
    using FnSetDescriptorHeaps      = decltype(&HookSetDescriptorHeaps);
    using FnSetGraphicsRootSignature = decltype(&HookSetGraphicsRootSignature);
    using FnOMSetRenderTargets      = decltype(&HookOMSetRenderTargets);
    using FnPresent                 = decltype(&HookPresent);
    using FnResizeBuffers           = decltype(&HookResizeBuffers);

    FnCreateCommittedResource  mOrigCreateCommittedResource  = nullptr;
    FnCreateRenderTargetView   mOrigCreateRenderTargetView   = nullptr;
    FnCreateDepthStencilView   mOrigCreateDepthStencilView   = nullptr;
    FnSetDescriptorHeaps       mOrigSetDescriptorHeaps       = nullptr;
    FnSetGraphicsRootSignature mOrigSetGraphicsRootSignature = nullptr;
    FnOMSetRenderTargets       mOrigOMSetRenderTargets       = nullptr;
    FnPresent                  mOrigPresent                  = nullptr;
    FnResizeBuffers            mOrigResizeBuffers            = nullptr;

    std::vector<VTablePatch> mPatches;
    std::mutex               mMutex;

    dlss::StreamlineManager* mStreamline   = nullptr;
    ResourceStateTracker*    mStateTracker = nullptr;
    DeviceReadyCallback      mDeviceReadyCb;
    PreDXRCallback           mPreDxrCb;
    RayQueryCallback         mRayQueryCb;

    ID3D12Device*            mDevice       = nullptr;
    IDXGISwapChain3*         mSwapChain    = nullptr;
    ID3D12Resource*          mTlasResource = nullptr;

    abi::ArkeFrameResources      mFrameRes{};
    camera::CameraHistoryTracker mCamera{};
    camera::JitterSample         mCurrJitter{};

    std::unordered_map<SIZE_T, ID3D12Resource*>               mRtvToResource;
    std::unordered_map<SIZE_T, ID3D12Resource*>               mDsvToResource;
    std::unordered_map<ID3D12GraphicsCommandList*, CommandListState> mCmdListStates;
    std::vector<ID3D12Resource*>                              mSwapchainBackbuffers;

    uint32_t mFrameIndex       = 0u;
    bool     mInstalled        = false;
    bool     mDeviceAttached   = false;
    bool     mDeviceReadyFired = false;
    bool     mResetDlssHistory = true;
};

} // namespace vanillart::hook
