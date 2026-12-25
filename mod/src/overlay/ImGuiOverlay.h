#pragma once

#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <mutex>
#include <vector>
#include <Windows.h>
#include <wrl/client.h>

namespace vibrantpt::overlay {

/// In-game F8 D3D12 Dear ImGui Settings & Telemetry Overlay (Phase 1 Decoupling).
/// Renders directly onto the DXGI swapchain backbuffer inside HookPresent and writes
/// changes live to core::SettingsStore (vibrantpt_settings.json) with zero RenderDragon shader reloads.
class ImGuiOverlay {
public:
    static ImGuiOverlay& Instance() noexcept;

    /// Lazily initializes ImGui D3D12 + Win32 WndProc hook and draws the overlay if visible.
    /// Must be called inside D3D12Runtime's ScopedInternalGuard right before SwapChain::Present.
    void RenderOnPresent(
        ID3D12Device*       device,
        ID3D12CommandQueue* cmdQueue,
        IDXGISwapChain*     swapChain
    );

    /// Flushes overlay GPU work and releases all swapchain backbuffer ComPtrs prior to ResizeBuffers.
    void OnBeforeResize() noexcept;

    /// Clean teardown on live mod unload (no-op when process is terminating under Alt-F4 Loader Lock).
    void Shutdown(bool processTerminating) noexcept;

    [[nodiscard]] bool IsVisible() const noexcept { return mVisible.load(std::memory_order_relaxed) || mLodVisible.load(std::memory_order_relaxed); }
    [[nodiscard]] bool IsMenuOpen() const noexcept { return IsVisible(); }
    void SetVisible(bool visible) noexcept;
    void SetLodVisible(bool visible) noexcept;

private:
    ImGuiOverlay() = default;

    bool EnsureWndProcLocked(IDXGISwapChain* swapChain);
    bool InitializeDx12Locked(ID3D12Device* device, ID3D12CommandQueue* cmdQueue, IDXGISwapChain* swapChain);
    bool EnsureAllocatorsLocked(IDXGISwapChain* swapChain);
    bool WaitForFenceValue(uint64_t val, DWORD timeoutMs = 250u) noexcept;
    void DrawSettingsWindow();

    static LRESULT CALLBACK HookWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    struct FrameCtx {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        D3D12_CPU_DESCRIPTOR_HANDLE                    rtv{};
        uint64_t                                       fenceValue = 0ull;
    };

    std::mutex                                        mImGuiMutex;
    Microsoft::WRL::ComPtr<ID3D12Device>              mDevice;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue>        mQueue;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>      mSrvHeap;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>      mRtvHeap;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> mCmdList;
    Microsoft::WRL::ComPtr<ID3D12Fence>               mFence;
    HANDLE                                            mFenceEvent = nullptr;
    uint64_t                                          mFenceCounter = 0ull;
    std::vector<FrameCtx>                             mFrames;
    DXGI_FORMAT                                       mRtvFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    uint32_t                                          mLastWidth  = 0u;
    uint32_t                                          mLastHeight = 0u;
    float                                             mAppliedScale = 0.0f;

    HWND                                              mHwnd = nullptr;
    std::atomic<WNDPROC>                              mOrigWndProc{ nullptr };
    bool                                              mInitialized = false;
    int                                               mAddedCursorShows = 0;
    std::atomic<bool>                                 mVisible{ false };
    std::atomic<bool>                                 mLodVisible{ false };
};

} // namespace vibrantpt::overlay
