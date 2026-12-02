#include "hook/D3D12ArkeHook.h"

#include <algorithm>
#include <cstring>
#include <wrl/client.h>

namespace vanillart::hook {

namespace {

constexpr size_t kIdxDeviceCreateRTV              = 20;
constexpr size_t kIdxDeviceCreateDSV              = 21;
constexpr size_t kIdxDeviceCreateCommitted        = 29;
constexpr size_t kIdxCmdListSetDescriptorHeaps    = 28;
constexpr size_t kIdxCmdListSetGraphicsRootSig    = 30;
constexpr size_t kIdxCmdListOMSetRenderTargets    = 46;
constexpr size_t kIdxSwapChainPresent             = 8;
constexpr size_t kIdxSwapChainResizeBuffers       = 13;

LRESULT CALLBACK DummyWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool IsSwapchainBuffer(const std::vector<ID3D12Resource*>& backbuffers, ID3D12Resource* res) noexcept {
    return res != nullptr &&
           std::find(backbuffers.begin(), backbuffers.end(), res) != backbuffers.end();
}

} // namespace

D3D12ArkeHook& D3D12ArkeHook::Instance() noexcept {
    static D3D12ArkeHook instance;
    return instance;
}

bool D3D12ArkeHook::PatchVTableSlot(void** vtable, size_t index, void* detour, void** outOriginal) {
    if (vtable == nullptr || detour == nullptr || outOriginal == nullptr) {
        return false;
    }

    // Avoid double-patching the same slot
    for (const auto& patch : mPatches) {
        if (patch.vtable == vtable && patch.index == index) {
            return true;
        }
    }

    DWORD oldProtect = 0;
    if (!VirtualProtect(&vtable[index], sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProtect)) {
        return false;
    }

    *outOriginal  = vtable[index];
    vtable[index] = detour;

    DWORD unused = 0;
    VirtualProtect(&vtable[index], sizeof(void*), oldProtect, &unused);

    mPatches.push_back(VTablePatch{ vtable, index, *outOriginal, detour });
    return true;
}

void D3D12ArkeHook::RestoreAllVTables() {
    for (auto it = mPatches.rbegin(); it != mPatches.rend(); ++it) {
        DWORD oldProtect = 0;
        if (VirtualProtect(&it->vtable[it->index], sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProtect)) {
            it->vtable[it->index] = it->original;
            DWORD unused = 0;
            VirtualProtect(&it->vtable[it->index], sizeof(void*), oldProtect, &unused);
        }
    }
    mPatches.clear();
}

bool D3D12ArkeHook::Install(
    dlss::StreamlineManager* streamline,
    ResourceStateTracker*    stateTracker
) {
    std::lock_guard<std::mutex> lock(mMutex);
    if (mInstalled) {
        return true;
    }

    mStreamline   = streamline;
    mStateTracker = stateTracker;

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = DummyWndProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"VanillaRTDummyD3D12Wnd";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"VanillaRT", WS_OVERLAPPEDWINDOW,
        0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr
    );
    if (hwnd == nullptr) {
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmdList;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain1;

    bool ok = SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
              SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));

    if (ok) {
        D3D12_COMMAND_QUEUE_DESC qDesc{};
        qDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ok = SUCCEEDED(device->CreateCommandQueue(&qDesc, IID_PPV_ARGS(&queue))) &&
             SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
             SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&cmdList)));
    }

    if (ok) {
        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width              = 64;
        scDesc.Height             = 64;
        scDesc.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
        scDesc.SampleDesc.Count   = 1;
        scDesc.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount        = 2;
        scDesc.SwapEffect         = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ok = SUCCEEDED(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &scDesc, nullptr, nullptr, &swapChain1));
    }

    if (ok) {
        void** deviceVtbl  = *reinterpret_cast<void***>(device.Get());
        void** cmdListVtbl = *reinterpret_cast<void***>(cmdList.Get());
        void** swapVtbl    = *reinterpret_cast<void***>(swapChain1.Get());

        ok = PatchVTableSlot(deviceVtbl,  kIdxDeviceCreateRTV,           reinterpret_cast<void*>(&HookCreateRenderTargetView),  reinterpret_cast<void**>(&mOrigCreateRenderTargetView)) &&
             PatchVTableSlot(deviceVtbl,  kIdxDeviceCreateDSV,           reinterpret_cast<void*>(&HookCreateDepthStencilView),  reinterpret_cast<void**>(&mOrigCreateDepthStencilView)) &&
             PatchVTableSlot(deviceVtbl,  kIdxDeviceCreateCommitted,     reinterpret_cast<void*>(&HookCreateCommittedResource), reinterpret_cast<void**>(&mOrigCreateCommittedResource)) &&
             PatchVTableSlot(cmdListVtbl, kIdxCmdListSetDescriptorHeaps, reinterpret_cast<void*>(&HookSetDescriptorHeaps),      reinterpret_cast<void**>(&mOrigSetDescriptorHeaps)) &&
             PatchVTableSlot(cmdListVtbl, kIdxCmdListSetGraphicsRootSig, reinterpret_cast<void*>(&HookSetGraphicsRootSignature), reinterpret_cast<void**>(&mOrigSetGraphicsRootSignature)) &&
             PatchVTableSlot(cmdListVtbl, kIdxCmdListOMSetRenderTargets, reinterpret_cast<void*>(&HookOMSetRenderTargets),      reinterpret_cast<void**>(&mOrigOMSetRenderTargets)) &&
             PatchVTableSlot(swapVtbl,    kIdxSwapChainPresent,          reinterpret_cast<void*>(&HookPresent),                 reinterpret_cast<void**>(&mOrigPresent)) &&
             PatchVTableSlot(swapVtbl,    kIdxSwapChainResizeBuffers,    reinterpret_cast<void*>(&HookResizeBuffers),           reinterpret_cast<void**>(&mOrigResizeBuffers));
    }

    if (!ok) {
        RestoreAllVTables();
    } else {
        mInstalled = true;
    }

    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return mInstalled;
}

void D3D12ArkeHook::Uninstall() {
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mInstalled) {
        return;
    }
    RestoreAllVTables();
    mRtvToResource.clear();
    mDsvToResource.clear();
    mCmdListStates.clear();
    mSwapchainBackbuffers.clear();
    mFrameRes         = {};
    mDevice           = nullptr;
    mSwapChain        = nullptr;
    mTlasResource     = nullptr;
    mDeviceAttached   = false;
    mDeviceReadyFired = false;
    mInstalled        = false;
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
    mCamera.UpdateFrame(
        rowMajorView, rowMajorProjUnjittered, cameraPosWorld,
        nearPlane, farPlane, fovRadians, aspectRatio, depthInverted
    );
}

void D3D12ArkeHook::ClassifyAndTrackResource(ID3D12Resource* res, const D3D12_RESOURCE_DESC& desc) {
    if (res == nullptr || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        return;
    }

    const uint32_t w = static_cast<uint32_t>(desc.Width);
    const uint32_t h = desc.Height;

    // Native swapchain resolution RGBA16F render target -> colortex5 (DLSS-RR output)
    if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
        (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 &&
        mFrameRes.outputWidth > 0u && w == mFrameRes.outputWidth && h == mFrameRes.outputHeight) {
        mFrameRes.colortex5 = res;
        return;
    }

    // Internal render resolution targets (colortex0..4, depthtex0)
    const bool isRT = (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0;
    const bool isDS = (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0;
    if (!isRT && !isDS) {
        return;
    }

    if (mFrameRes.renderWidth == 0u && isRT &&
        (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM) &&
        (mFrameRes.outputWidth == 0u || w <= mFrameRes.outputWidth)) {
        mFrameRes.renderWidth  = w;
        mFrameRes.renderHeight = h;
    }

    if (w != mFrameRes.renderWidth || h != mFrameRes.renderHeight) {
        return;
    }

    if (isDS && (desc.Format == DXGI_FORMAT_R32_TYPELESS || desc.Format == DXGI_FORMAT_D32_FLOAT)) {
        mFrameRes.depthtex0 = res;
    } else if (desc.Format == DXGI_FORMAT_R16G16_FLOAT) {
        mFrameRes.colortex4 = res;
    } else if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        if (mFrameRes.colortex0 == nullptr) {
            mFrameRes.colortex0 = res;
        } else if (mFrameRes.colortex3 == nullptr && mFrameRes.colortex0 != res) {
            mFrameRes.colortex3 = res;
        }
    } else if (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM) {
        if (mFrameRes.colortex1 == nullptr) {
            mFrameRes.colortex1 = res;
        } else if (mFrameRes.colortex2 == nullptr && mFrameRes.colortex1 != res) {
            mFrameRes.colortex2 = res;
        }
    }
}

void D3D12ArkeHook::RegisterRTV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res) {
    if (res == nullptr) {
        return;
    }
    mRtvToResource[handle.ptr] = res;
    ClassifyAndTrackResource(res, res->GetDesc());
}

void D3D12ArkeHook::RegisterDSV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res) {
    if (res == nullptr) {
        return;
    }
    mDsvToResource[handle.ptr] = res;
    ClassifyAndTrackResource(res, res->GetDesc());
}

void D3D12ArkeHook::RestoreCommandListState(ID3D12GraphicsCommandList* cmdList, const CommandListState& state) {
    if (cmdList == nullptr) {
        return;
    }
    if (!state.descriptorHeaps.empty() && mOrigSetDescriptorHeaps != nullptr) {
        mOrigSetDescriptorHeaps(
            cmdList,
            static_cast<UINT>(state.descriptorHeaps.size()),
            state.descriptorHeaps.data()
        );
    }
    if (state.graphicsRootSig != nullptr && mOrigSetGraphicsRootSignature != nullptr) {
        mOrigSetGraphicsRootSignature(cmdList, state.graphicsRootSig);
    }
}

void D3D12ArkeHook::ExecuteLightingAndDLSSRR(ID3D12GraphicsCommandList* cmdList) {
    if (cmdList == nullptr || mStateTracker == nullptr || mStreamline == nullptr) {
        return;
    }
    if (!mFrameRes.IsComplete()) {
        return;
    }
    if (!mStateTracker->EnsureAuxiliaryResources(mDevice, mFrameRes.renderWidth, mFrameRes.renderHeight)) {
        return;
    }

    // Pre-DXR: Pump async BLAS compute budget and build per-frame TLAS before Barrier Set 1
    if (mPreDxrCb) {
        mPreDxrCb(cmdList, mCamera);
    }

    // Barrier Set 1: G-Buffer outputs -> DXR RayQuery inputs/outputs (+ TLAS UAV barrier)
    mStateTracker->TransitionPreDXR(cmdList, mFrameRes, mTlasResource);

    // Stage B: RayQuery cs_6_5 compute pass (hooked by Phase 3/5)
    if (mRayQueryCb) {
        mRayQueryCb(cmdList, mFrameRes, *mStateTracker, mCamera, mCurrJitter, mFrameIndex);
    }

    // Barrier Set 2: UAVs -> NON_PIXEL_SHADER_RESOURCE, colortex5 -> UNORDERED_ACCESS
    mStateTracker->TransitionPreDLSSRR(cmdList, mFrameRes);

    // Stage C: NVIDIA Streamline DLSS-RR evaluation
    mStreamline->Evaluate(
        cmdList,
        mFrameRes,
        mStateTracker->RoughnessResource(),
        mStateTracker->SpecHitDistResource(),
        mCamera,
        mCurrJitter,
        mFrameIndex,
        mResetDlssHistory
    );
    mResetDlssHistory = false;

    // Barrier Set 3: colortex5 -> PIXEL_SHADER_RESOURCE and restore Arke G-buffers
    mStateTracker->TransitionPreFinal(cmdList, mFrameRes);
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
    D3D12_RESOURCE_DESC modifiedDesc{};
    const D3D12_RESOURCE_DESC* effectiveDesc = pDesc;

    if (pDesc != nullptr &&
        pDesc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        pDesc->Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
        (pDesc->Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0) {
        // Ensure colortex0, colortex3, and colortex5 all allow UAV access for RayQuery & DLSS-RR.
        modifiedDesc = *pDesc;
        modifiedDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        effectiveDesc = &modifiedDesc;
    }

    const HRESULT hr = hook.mOrigCreateCommittedResource(
        self, pHeapProperties, HeapFlags, effectiveDesc,
        InitialResourceState, pOptimizedClearValue, riidResource, ppvResource
    );

    if (SUCCEEDED(hr) && ppvResource != nullptr && *ppvResource != nullptr && effectiveDesc != nullptr) {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        if (hook.mDevice == nullptr) {
            hook.mDevice = self;
        }
        if (riidResource == __uuidof(ID3D12Resource)) {
            hook.ClassifyAndTrackResource(static_cast<ID3D12Resource*>(*ppvResource), *effectiveDesc);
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

    std::lock_guard<std::mutex> lock(hook.mMutex);
    if (hook.mDevice == nullptr) {
        hook.mDevice = self;
    }
    hook.RegisterRTV(DestDescriptor, pResource);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookCreateDepthStencilView(
    ID3D12Device*                         self,
    ID3D12Resource*                       pResource,
    const D3D12_DEPTH_STENCIL_VIEW_DESC*  pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE           DestDescriptor
) {
    auto& hook = Instance();
    hook.mOrigCreateDepthStencilView(self, pResource, pDesc, DestDescriptor);

    std::lock_guard<std::mutex> lock(hook.mMutex);
    if (hook.mDevice == nullptr) {
        hook.mDevice = self;
    }
    hook.RegisterDSV(DestDescriptor, pResource);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookSetDescriptorHeaps(
    ID3D12GraphicsCommandList*   self,
    UINT                         NumDescriptorHeaps,
    ID3D12DescriptorHeap* const* ppDescriptorHeaps
) {
    auto& hook = Instance();
    {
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
    {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        hook.mCmdListStates[self].graphicsRootSig = pRootSignature;
    }
    hook.mOrigSetGraphicsRootSignature(self, pRootSignature);
}

void STDMETHODCALLTYPE D3D12ArkeHook::HookOMSetRenderTargets(
    ID3D12GraphicsCommandList*         self,
    UINT                               NumRenderTargetDescriptors,
    const D3D12_CPU_DESCRIPTOR_HANDLE* pRenderTargetDescriptors,
    BOOL                               RTsSingleHandleToDescriptorRange,
    const D3D12_CPU_DESCRIPTOR_HANDLE* pDepthStencilDescriptor
) {
    auto& hook = Instance();
    bool  triggerPostGBuffer = false;
    CommandListState savedState{};

    {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        auto& clState = hook.mCmdListStates[self];

        // Detect Arke's multi-RT G-buffer pass (colortex1..4 + depthtex0)
        if (NumRenderTargetDescriptors >= 4u && pRenderTargetDescriptors != nullptr && !RTsSingleHandleToDescriptorRange) {
            for (UINT i = 0; i < NumRenderTargetDescriptors; ++i) {
                auto it = hook.mRtvToResource.find(pRenderTargetDescriptors[i].ptr);
                if (it == hook.mRtvToResource.end() || it->second == nullptr) {
                    continue;
                }
                const D3D12_RESOURCE_DESC d = it->second->GetDesc();
                if (d.Format == DXGI_FORMAT_R8G8B8A8_UNORM) {
                    if (hook.mFrameRes.colortex1 == nullptr) {
                        hook.mFrameRes.colortex1 = it->second;
                    } else if (hook.mFrameRes.colortex2 == nullptr && hook.mFrameRes.colortex1 != it->second) {
                        hook.mFrameRes.colortex2 = it->second;
                    }
                } else if (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                    hook.mFrameRes.colortex3 = it->second;
                } else if (d.Format == DXGI_FORMAT_R16G16_FLOAT) {
                    hook.mFrameRes.colortex4 = it->second;
                }
                if (hook.mFrameRes.renderWidth == 0u) {
                    hook.mFrameRes.renderWidth  = static_cast<uint32_t>(d.Width);
                    hook.mFrameRes.renderHeight = d.Height;
                }
            }
            if (pDepthStencilDescriptor != nullptr) {
                auto dit = hook.mDsvToResource.find(pDepthStencilDescriptor->ptr);
                if (dit != hook.mDsvToResource.end()) {
                    hook.mFrameRes.depthtex0 = dit->second;
                }
            }
            clState.gbufferSeenThisFrame = true;
        }
        // Detect transition from G-buffer pass -> final.fsh (single swapchain RTV, no depth)
        else if (clState.gbufferSeenThisFrame && !clState.dlssEvaluatedThisFrame &&
                 NumRenderTargetDescriptors == 1u && pRenderTargetDescriptors != nullptr) {
            auto it = hook.mRtvToResource.find(pRenderTargetDescriptors[0].ptr);
            ID3D12Resource* target = (it != hook.mRtvToResource.end()) ? it->second : nullptr;
            if (IsSwapchainBuffer(hook.mSwapchainBackbuffers, target)) {
                clState.dlssEvaluatedThisFrame = true;
                savedState                     = clState;
                triggerPostGBuffer             = true;
            }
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
    DeviceReadyCallback readyCbToInvoke;
    ID3D12Device*       deviceForReadyCb = nullptr;
    {
        std::lock_guard<std::mutex> lock(hook.mMutex);

        if (hook.mSwapChain == nullptr) {
            self->QueryInterface(IID_PPV_ARGS(&hook.mSwapChain));
        }
        if (hook.mSwapChain != nullptr) {
            DXGI_SWAP_CHAIN_DESC1 scDesc{};
            if (SUCCEEDED(hook.mSwapChain->GetDesc1(&scDesc))) {
                const bool sizeChanged = (hook.mFrameRes.outputWidth != scDesc.Width ||
                                          hook.mFrameRes.outputHeight != scDesc.Height);
                hook.mFrameRes.outputWidth  = scDesc.Width;
                hook.mFrameRes.outputHeight = scDesc.Height;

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
            Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDev;
            Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
            if (hook.mSwapChain != nullptr) {
                Microsoft::WRL::ComPtr<IDXGIFactory> fac;
                if (SUCCEEDED(hook.mSwapChain->GetParent(IID_PPV_ARGS(&fac)))) {
                    fac->EnumAdapters(0, &adapter);
                }
            }
            hook.mStreamline->AttachD3D12Device(hook.mDevice, adapter.Get());
            hook.mDeviceAttached = true;

            if (hook.mFrameRes.outputWidth > 0u && hook.mFrameRes.renderWidth == 0u) {
                hook.mStreamline->QueryOptimalSettings(
                    hook.mFrameRes.outputWidth, hook.mFrameRes.outputHeight,
                    hook.mFrameRes.renderWidth, hook.mFrameRes.renderHeight
                );
            }
        }

        ++hook.mFrameIndex;
        const uint32_t rw = hook.mFrameRes.renderWidth > 0u ? hook.mFrameRes.renderWidth : hook.mFrameRes.outputWidth;
        const uint32_t rh = hook.mFrameRes.renderHeight > 0u ? hook.mFrameRes.renderHeight : hook.mFrameRes.outputHeight;
        hook.mCurrJitter = camera::ComputeHaltonJitter(
            hook.mFrameIndex, rw, rh, hook.mFrameRes.outputWidth
        );

        if (!hook.mDeviceReadyFired && hook.mDevice != nullptr && hook.mDeviceReadyCb) {
            hook.mDeviceReadyFired = true;
            readyCbToInvoke        = hook.mDeviceReadyCb;
            deviceForReadyCb       = hook.mDevice;
        }

        for (auto& [cl, st] : hook.mCmdListStates) {
            (void)cl;
            st.gbufferSeenThisFrame   = false;
            st.dlssEvaluatedThisFrame = false;
        }
    }

    if (readyCbToInvoke && deviceForReadyCb != nullptr) {
        readyCbToInvoke(deviceForReadyCb);
    }

    return hook.mOrigPresent(self, SyncInterval, Flags);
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
    {
        std::lock_guard<std::mutex> lock(hook.mMutex);
        hook.mSwapchainBackbuffers.clear();
        hook.mFrameRes.colortex5    = nullptr;
        hook.mFrameRes.outputWidth  = Width;
        hook.mFrameRes.outputHeight = Height;
        hook.mResetDlssHistory      = true;
        hook.mCamera.InvalidateHistory();
        if (hook.mStreamline != nullptr) {
            hook.mStreamline->FreeViewportResources();
            if (Width > 0u && Height > 0u) {
                hook.mStreamline->QueryOptimalSettings(
                    Width, Height, hook.mFrameRes.renderWidth, hook.mFrameRes.renderHeight
                );
            }
        }
        if (hook.mStateTracker != nullptr) {
            hook.mStateTracker->ReleaseResources();
        }
    }

    return hook.mOrigResizeBuffers(self, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

} // namespace vanillart::hook
