#pragma once

#include "ContractABI.h"
#include "core/IGBufferFrontend.h"

#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

namespace vanillart::hook {

struct RenderDragonFrameTargets {
    ID3D12Resource* gbuf0Uint16      = nullptr; // RES#177: R16G16B16A16_UINT
    ID3D12Resource* gbuf1Unorm8      = nullptr; // RES#175: R8G8B8A8_UNORM
    ID3D12Resource* gbuf2Fp16        = nullptr; // RES#176: R16G16B16A16_FLOAT
    ID3D12Resource* opaqueDepth      = nullptr; // RES#178: R24G8_TYPELESS (D24_UNORM_S8_UINT)
    ID3D12Resource* translucentDepth = nullptr; // RES#179: R24G8_TYPELESS (copied D24S8)
    ID3D12Resource* linearDepthR32   = nullptr; // RES#180: R32_FLOAT
    ID3D12Resource* deferredHdr      = nullptr; // RES#185: R11G11B10_FLOAT (bound with opaqueDepth)
    ID3D12Resource* preHudLdr        = nullptr; // RES#169: R8G8B8A8_UNORM (single full-res RTV, no DSV, before swapchain UI)
    ID3D12GraphicsCommandList* opaqueGbufDoneCmdList      = nullptr;
    ID3D12GraphicsCommandList* translucentGbufDoneCmdList = nullptr;
    ID3D12GraphicsCommandList* preHudDoneCmdList          = nullptr;
    ID3D12GraphicsCommandList* forwardBeginCmdList        = nullptr;
    ID3D12GraphicsCommandList* forwardEndCmdList          = nullptr;
    uint32_t                   forwardBeginBeforeState    = 0u;
    uint32_t                   forwardEndAfterState       = 0u;
    uint32_t        width            = 0u;
    uint32_t        height           = 0u;

    [[nodiscard]] bool HasOpaqueGBuffer() const noexcept {
        return gbuf0Uint16 && gbuf1Unorm8 && gbuf2Fp16 && opaqueDepth && width > 0u && height > 0u;
    }
};

/// Native RenderDragon / Vibrant Visuals D3D12 G-buffer frontend scaffold (w24).
/// Activated when VANILLART_FRONTEND=renderdragon or VANILLART_DISABLE_ARKE=1 is set.
/// Performs zero work during normal Arke gameplay.
class RenderDragonFrontend final : public core::IGBufferFrontend {
public:
    static RenderDragonFrontend& Instance() noexcept;

    void InitializeOnce() noexcept;
    void SetDevice(ID3D12Device* device) noexcept { mDevice = device; }

    [[nodiscard]] bool IsEnabled() const noexcept { return mEnabled; }
    [[nodiscard]] bool IsRenderDragonPrimary() const noexcept { return mPrimaryMode; }

    void OnOMSetRenderTargets(
        ID3D12GraphicsCommandList* cmdList,
        uint32_t                   numRTVs,
        ID3D12Resource* const*     rtvs,
        ID3D12Resource*            dsv,
        uint32_t                   swapW,
        uint32_t                   swapH,
        bool                       firstRtvIsBackbuffer = false
    ) noexcept;

    void OnResourceBarrier(
        ID3D12GraphicsCommandList* cmdList,
        ID3D12Resource*            res,
        D3D12_RESOURCE_STATES      beforeState,
        D3D12_RESOURCE_STATES      afterState
    ) noexcept;

    void OnDispatch(ID3D12GraphicsCommandList* cmdList) noexcept;
    [[nodiscard]] bool IsShadowOnlyCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept;
    [[nodiscard]] bool IsDeadVvOnlyCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept;
    void SetLastFrameSpliced(bool spliced, bool skipShadows, bool skipVv, bool forwardSplice = false) noexcept;
    [[nodiscard]] bool ShouldSkipDraw(ID3D12GraphicsCommandList* cmdList) const noexcept;
    [[nodiscard]] bool ShouldSkipDispatch(ID3D12GraphicsCommandList* cmdList, uint32_t gx, uint32_t gy, uint32_t gz) noexcept;
    [[nodiscard]] bool IsGbufDoneCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept;

    void OnPresent(uint32_t frameIndex) noexcept;
    void OnBeforeResize() noexcept;

    [[nodiscard]] RenderDragonFrameTargets Targets() const noexcept {
        std::lock_guard<std::mutex> lock(mMutex);
        return mTargets;
    }

    // core::IGBufferFrontend
    [[nodiscard]] const char* FrontendName() const noexcept override { return "RenderDragon-VV-D3D12"; }
    [[nodiscard]] bool IsInstalled() const noexcept override { return mEnabled && mLocked; }
    [[nodiscard]] ID3D12Device* Device() const noexcept override { return mDevice; }
    [[nodiscard]] const abi::ArkeFrameResources& FrameResources() const noexcept override { return mFrameRes; }
    [[nodiscard]] uint32_t FrameIndex() const noexcept override { return mFrameIndex; }

private:
    RenderDragonFrontend() = default;

    std::atomic<bool>       mInitialized{ false };
    bool                    mEnabled     = false;
    bool                    mPrimaryMode = false;
    bool                    mLocked      = false;
    uint32_t                mLoggedW     = 0u;
    uint32_t                mLoggedH     = 0u;
    ID3D12Device*           mDevice      = nullptr;
    uint32_t                mFrameIndex  = 0u;
    abi::ArkeFrameResources mFrameRes{};

    mutable std::mutex       mMutex;
    RenderDragonFrameTargets mTargets{};
    bool                     mOpaqueDsvLockedThisFrame = false;
    bool                     mDepthRolesLockedByBarrier = false;
    uint32_t                 mPostRtLogCount           = 0u;
    std::unordered_set<uint64_t>                   mLoggedPostRtKeys;
    std::unordered_set<ID3D12GraphicsCommandList*> mGbufDoneCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mShadowCandidateCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mDisqualifiedShadowCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mDeadVvCandidateCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mDisqualifiedDeadVvCmdLists;
    std::atomic<bool>                              mLastFrameSpliced{ false };
    std::atomic<bool>                              mSkipShadowsActive{ false };
    std::atomic<bool>                              mSkipVvActive{ false };
    std::atomic<bool>                              mForwardSpliceActive{ false };
    std::atomic<uint32_t>                          mActiveSkipCmdCount{ 0u };
    mutable std::atomic<uint32_t>                  mSkippedShadowDraws{ 0u };
    mutable std::atomic<uint32_t>                  mSkippedVvDraws{ 0u };
    mutable std::atomic<uint32_t>                  mSkippedVvDispatches{ 0u };
    bool                                           mSkipVvComputeEnabled = true;
    std::atomic<uint32_t>                          mLoggedDispatchShapeCount{ 0u };
    std::unordered_set<uint64_t>                   mLoggedDispatchShapes;
    mutable std::shared_mutex                      mSkipDrawMutex;
    std::unordered_map<ID3D12GraphicsCommandList*, uint8_t> mSkipDrawCmdState;
};

} // namespace vanillart::hook
