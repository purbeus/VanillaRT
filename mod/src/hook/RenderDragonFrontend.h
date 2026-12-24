#pragma once

#include "ContractABI.h"
#include "core/IGBufferFrontend.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <wrl/client.h>

namespace vibrantpt::hook {

struct RenderDragonFrameTargets {
    ID3D12Resource* gbuf0Uint16      = nullptr; // R16G16B16A16_UINT
    ID3D12Resource* gbuf1Unorm8      = nullptr; // R8G8B8A8_UNORM
    ID3D12Resource* gbuf2Fp16        = nullptr; // R16G16B16A16_FLOAT
    ID3D12Resource* opaqueDepth      = nullptr; // R24G8_TYPELESS (D24_UNORM_S8_UINT)
    ID3D12Resource* translucentDepth = nullptr; // R24G8_TYPELESS (copied D24S8)
    ID3D12Resource* linearDepthR32   = nullptr; // R32_FLOAT
    ID3D12Resource* deferredHdr      = nullptr; // R11G11B10_FLOAT (bound with opaqueDepth)
    ID3D12Resource* preHudLdr        = nullptr; // R8G8B8A8_UNORM (single RT, no DSV, before swapchain UI)
    ID3D12GraphicsCommandList* firstActorPrepassCmdList   = nullptr;
    ID3D12GraphicsCommandList* opaqueGbufDoneCmdList      = nullptr;
    ID3D12GraphicsCommandList* translucentGbufDoneCmdList = nullptr;
    ID3D12GraphicsCommandList* preHudDoneCmdList          = nullptr;
    ID3D12GraphicsCommandList* forwardBeginCmdList        = nullptr;
    ID3D12GraphicsCommandList* forwardEndCmdList          = nullptr;
    ID3D12GraphicsCommandList* ssrCompositeCmdList        = nullptr;
    ID3D12GraphicsCommandList* selectionOutlineCmdList    = nullptr;
    ID3D12Resource*            handDepth                  = nullptr;
    uint32_t                   forwardBeginBeforeState    = 0u;
    uint32_t                   forwardEndAfterState       = 0u;
    uint32_t                   selectionOutlineEndAfterState = 0u;
    uint32_t        width              = 0u;
    uint32_t        height             = 0u;
    uint32_t        opaquePrepassDraws = 0u;
    bool            gbufSeenThisFrame        = false;
    bool            translucentSeenThisFrame = false;
    bool            deferredHdrSeenThisFrame = false;
    bool            preHudSeenThisFrame      = false;

    // Same-frame liveness invariant: NEVER call ->GetDesc() on a cached ID3D12Resource* from a
    // previous frame (Mojang frees MRTs on world switch / menu exit, causing DEP faults).
    // Dimensions are already validated live during the current frame's OMSetRenderTargets.
    [[nodiscard]] bool HasOpaqueGBuffer() const noexcept {
        return gbufSeenThisFrame &&
               gbuf0Uint16 != nullptr && gbuf1Unorm8 != nullptr &&
               gbuf2Fp16 != nullptr && opaqueDepth != nullptr &&
               width > 0u && height > 0u;
    }
};

/// Native RenderDragon / Vibrant Visuals D3D12 G-buffer frontend (w39k-1).
/// Resolution-independent MRT lock + startup PSO classification + lock-free per-cmdList skip table.
class RenderDragonFrontend final : public core::IGBufferFrontend {
public:
    static RenderDragonFrontend& Instance() noexcept;

    void InitializeOnce() noexcept;
    void SetDevice(ID3D12Device* device) noexcept { mDevice = device; }

    [[nodiscard]] bool IsEnabled() const noexcept { return mEnabled; }
    [[nodiscard]] bool IsRenderDragonPrimary() const noexcept { return mPrimaryMode; }

    // Startup PSO classification (zero runtime GetDesc overhead)
    void OnCreateGraphicsPipelineState(ID3D12Device* device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, ID3D12PipelineState* pso, const D3D12_PIPELINE_STATE_STREAM_DESC* streamDesc = nullptr) noexcept;
    void OnCreateComputePipelineState(ID3D12Device* device, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, ID3D12PipelineState* pso) noexcept;
    void OnCreatePipelineStateStream(ID3D12Device* device, const D3D12_PIPELINE_STATE_STREAM_DESC* desc, ID3D12PipelineState* pso) noexcept;
    void OnCommandListReset(ID3D12GraphicsCommandList* cmdList) noexcept;
    void OnSetPipelineState(ID3D12GraphicsCommandList* cmdList, ID3D12PipelineState* pso) noexcept;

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
    void SetCurrentFrameHasForwardSplice(bool active) noexcept { mCurrentFrameHasForwardSplice.store(active, std::memory_order_relaxed); }
    [[nodiscard]] bool CurrentFrameHasForwardSplice() const noexcept { return mCurrentFrameHasForwardSplice.load(std::memory_order_relaxed); }
    [[nodiscard]] bool ShouldSkipDraw(ID3D12GraphicsCommandList* cmdList) const noexcept;
    [[nodiscard]] bool IsCommandListMainOpaqueGbuf(ID3D12GraphicsCommandList* cmdList) const noexcept;
    [[nodiscard]] bool IsCommandListActorPrepassOnOpaque(ID3D12GraphicsCommandList* cmdList) const noexcept;
    [[nodiscard]] bool IsCommandListSelectionOutline(ID3D12GraphicsCommandList* cmdList) const noexcept;
    [[nodiscard]] bool ShouldSkipDispatch(ID3D12GraphicsCommandList* cmdList, uint32_t gx, uint32_t gy, uint32_t gz) noexcept;
    [[nodiscard]] ID3D12PipelineState* ResolveNeutralPsoForDispatch(ID3D12GraphicsCommandList* cmdList, ID3D12PipelineState** outOrigPso = nullptr) noexcept;
    [[nodiscard]] ID3D12PipelineState* ResolveSelectionOutlinePso(ID3D12PipelineState* origPso) const noexcept;
    [[nodiscard]] bool IsGbufDoneCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept;
    [[nodiscard]] bool IsSsrCompositeCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept;
    [[nodiscard]] bool IsForwardBeginCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept;
    [[nodiscard]] uint32_t GetForwardEndAfterState(ID3D12GraphicsCommandList* cmdList) const noexcept;

    void OnPresent(uint32_t frameIndex) noexcept;
    void OnBeforeResize() noexcept;
    // Resets ONLY locked target pointers + per-frame latches; intentionally preserves mRtvToResource /
    // mDsvToResource / mKnownResources across world switches so reused MRT heaps re-lock on frame 1.
    void ResetTargets() noexcept { OnBeforeResize(); }
    void ResetForMenuExit() noexcept;

    [[nodiscard]] RenderDragonFrameTargets Targets() const noexcept {
        std::lock_guard<std::mutex> lock(mMutex);
        RenderDragonFrameTargets out = mTargets;
        out.opaquePrepassDraws = mOpaquePrepassDraws.load(std::memory_order_relaxed);
        return out;
    }

    // core::IGBufferFrontend
    [[nodiscard]] const char* FrontendName() const noexcept override { return "RenderDragon-VV-D3D12"; }
    [[nodiscard]] bool IsInstalled() const noexcept override { return mEnabled && mLocked; }
    [[nodiscard]] ID3D12Device* Device() const noexcept override { return mDevice; }
    [[nodiscard]] const abi::VibrantPtFrameResources& FrameResources() const noexcept override { return mFrameRes; }
    [[nodiscard]] uint32_t FrameIndex() const noexcept override { return mFrameIndex; }

private:
    RenderDragonFrontend() = default;

    enum class PsoClass : uint8_t {
        Unknown    = 0u,
        ShadowMap  = 1u,
        DeadVvPost = 2u,
        AllowGeom  = 3u, // GBuffer MRT, ForwardPBR, UI
        VvCompute  = 4u,
        ExactSkip    = 5u, // Exact .material.bin digest skip (Clouds/CloudsForwardPBR)
        ActorPrepass = 6u, // Exact Actor*Prepass.material.bin digest (entities/players/banners)
        WaterPrepass      = 7u,  // Exact WaterPrepass.material.bin digest (CMD[20..21] kept; CMD[59..62] skipped)
        UiKeep            = 8u,  // Exact UI* / UIText / Gameface digests (NEVER skipped across resize/menu)
        VvNeutralVolume       = 9u,  // VolumeScattering output pass -> swapped to deterministic (0,0,0,1) Neutral PSO on spliced frames
        VvNeutralExposure     = 10u, // LuminanceHistogram output pass -> swapped to deterministic 0.18f Neutral PSO on spliced frames
        SelectionOutline      = 11u, // w89: BlockSelectionOutline.material.bin -> companion HDR sentinel PS for dynamic-contrast outlines
    };

    static constexpr uint32_t kCmdSkipTableSize = 512u;
    static constexpr uint32_t kCmdSkipTableMask = kCmdSkipTableSize - 1u;
    struct alignas(32) CmdSkipEntry {
        std::atomic<uintptr_t> cmdPtr{ 0u };
        std::atomic<uintptr_t> origPso{ 0u };
        std::atomic<uint8_t>   omSkip{ 0u };      // 0=none, 1=shadow, 2=deadVv
        std::atomic<uint8_t>   psoSkip{ 0u };     // 0=unknown, 1=shadow, 2=deadVv, 3=forceAllow, 4=vvCompute, 9/10=neutral
        std::atomic<uint8_t>   isOpaqueMrt{ 0u }; // 1=main 3-MRT G-buffer + opaqueDepth bound on this cmdList
        std::atomic<uint8_t>   hasBarrierOrDispatch{ 0u };
    };

    [[nodiscard]] CmdSkipEntry* FindOrInsertCmdEntry(ID3D12GraphicsCommandList* cmdList) noexcept;
    [[nodiscard]] const CmdSkipEntry* FindCmdEntry(ID3D12GraphicsCommandList* cmdList) const noexcept;
    void ClearCmdSkipTable() noexcept;

    std::atomic<bool>       mInitialized{ false };
    std::atomic<void*>      mAtomOpaqueDepth{ nullptr }, mAtomTranslucentDepth{ nullptr }, mAtomGbuf0{ nullptr }, mAtomPreHudLdr{ nullptr }, mAtomDeferredHdr{ nullptr };
    std::atomic<bool>       mAtomDepthRolesLocked{ false };
    bool                    mEnabled     = false;
    bool                    mPrimaryMode = false;
    bool                    mLocked      = false;
    uint32_t                mLoggedW     = 0u;
    uint32_t                mLoggedH     = 0u;
    ID3D12Device*           mDevice      = nullptr;
    uint32_t                mFrameIndex  = 0u;
    abi::VibrantPtFrameResources mFrameRes{};

    mutable std::mutex       mMutex;
    RenderDragonFrameTargets mTargets{};
    bool                     mOpaqueDsvLockedThisFrame = false;
    bool                     mDepthRolesLockedByBarrier = false;
    uint32_t                 mPostRtLogCount           = 0u;
    std::unordered_set<uint64_t>                   mLoggedPostRtKeys;
    std::unordered_set<ID3D12GraphicsCommandList*> mGbufDoneCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mSsrCompositeCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mForwardBeginCmdLists;
    std::unordered_map<ID3D12GraphicsCommandList*, uint32_t> mForwardEndCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mShadowCandidateCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mDisqualifiedShadowCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mDeadVvCandidateCmdLists;
    std::unordered_set<ID3D12GraphicsCommandList*> mDisqualifiedDeadVvCmdLists;

    std::atomic<bool>                              mLastFrameSpliced{ false };
    std::atomic<bool>                              mSkipShadowsActive{ false };
    std::atomic<bool>                              mSkipVvActive{ false };
    std::atomic<bool>                              mSkipVolumetricsActive{ true };
    std::atomic<bool>                              mSkipDupWaterActive{ true };
    std::atomic<bool>                              mTranslucentGbufReadyThisFrame{ false };
    std::atomic<bool>                              mForwardSpliceActive{ false };
    std::atomic<bool>                              mCurrentFrameHasForwardSplice{ false };
    mutable std::atomic<uint32_t>                  mSkippedShadowDraws{ 0u };
    mutable std::atomic<uint32_t>                  mSkippedVvDraws{ 0u };
    mutable std::atomic<uint32_t>                  mSkippedVvDispatches{ 0u };
    mutable std::atomic<uint32_t>                  mNeutralVolumeSwaps{ 0u };
    mutable std::atomic<uint32_t>                  mNeutralExposureSwaps{ 0u };
    mutable std::atomic<uint32_t>                  mOpaquePrepassDraws{ 0u };
    bool                                           mSkipVvComputeEnabled = true;
    std::atomic<uint32_t>                          mLoggedDispatchShapeCount{ 0u };
    std::unordered_set<uint64_t>                   mLoggedDispatchShapes;
    std::atomic<uint32_t>                          mClassifiedGfxPsos{ 0u };
    std::atomic<uint32_t>                          mClassifiedCsPsos{ 0u };
    std::atomic<uint32_t>                          mClassifiedActorPsos{ 0u };
    std::atomic<uint64_t>                          mPsoMapVersion{ 1ull };

    mutable std::shared_mutex                                                     mPsoMutex;
    std::unordered_map<ID3D12PipelineState*, PsoClass>                            mPsoClasses;
    std::unordered_map<ID3D12PipelineState*, Microsoft::WRL::ComPtr<ID3D12PipelineState>> mNeutralPsoMap;
    std::unordered_map<ID3D12PipelineState*, Microsoft::WRL::ComPtr<ID3D12PipelineState>> mSelectionPsoMap;
    std::array<CmdSkipEntry, kCmdSkipTableSize>    mCmdSkipTable{};
};

} // namespace vibrantpt::hook