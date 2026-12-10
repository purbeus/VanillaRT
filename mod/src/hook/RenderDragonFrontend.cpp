#include "hook/RenderDragonFrontend.h"
#include "hook/D3D12ArkeHook.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace vanillart::hook {

RenderDragonFrontend& RenderDragonFrontend::Instance() noexcept {
    static RenderDragonFrontend inst;
    return inst;
}

void RenderDragonFrontend::InitializeOnce() noexcept {
    if (mInitialized.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
#if defined(VANILLART_STANDALONE)
    mEnabled     = true;
    mPrimaryMode = true;
#endif
    if (const char* v = std::getenv("VANILLART_FRONTEND"); v != nullptr && std::strcmp(v, "renderdragon") == 0) {
        mEnabled     = true;
        mPrimaryMode = true;
    }
    if (const char* v = std::getenv("VANILLART_DISABLE_ARKE"); v != nullptr && v[0] == '1') {
        mEnabled = true;
    }
    if (const char* v = std::getenv("VANILLART_SKIP_VV_COMPUTE"); v != nullptr && v[0] == '0') {
        mSkipVvComputeEnabled = false;
    }
}

void RenderDragonFrontend::OnOMSetRenderTargets(
    ID3D12GraphicsCommandList* cmdList,
    uint32_t                   numRTVs,
    ID3D12Resource* const*     rtvs,
    ID3D12Resource*            dsv,
    uint32_t                   swapW,
    uint32_t                   swapH,
    bool                       firstRtvIsBackbuffer
) noexcept {
    if (!mEnabled || swapW == 0u || swapH == 0u) {
        return;
    }

    std::lock_guard<std::mutex> lock(mMutex);

    if (cmdList != nullptr) {
        if (numRTVs == 0u && dsv != nullptr) {
            const D3D12_RESOURCE_DESC dd = dsv->GetDesc();
            if (dd.Width == 2048u && dd.Height == 2048u &&
                (dd.Format == DXGI_FORMAT_R16_TYPELESS || dd.Format == DXGI_FORMAT_D16_UNORM)) {
                if (mDisqualifiedShadowCmdLists.find(cmdList) == mDisqualifiedShadowCmdLists.end()) {
                    mShadowCandidateCmdLists.insert(cmdList);
                }
            } else {
                mDisqualifiedShadowCmdLists.insert(cmdList);
                mShadowCandidateCmdLists.erase(cmdList);
            }
        } else {
            mDisqualifiedShadowCmdLists.insert(cmdList);
            mShadowCandidateCmdLists.erase(cmdList);
        }
    }

    if (cmdList != nullptr && mLocked && mLastFrameSpliced.load(std::memory_order_relaxed)) {
        // w39i: Barrier-safe per-cmdList draw suppression for dead Vibrant Visuals shadow, lighting, SSR, bloom, and tonemap passes.
        uint8_t skipKind = 0u;
        if (numRTVs == 0u && dsv != nullptr) {
            if (mSkipShadowsActive.load(std::memory_order_relaxed)) {
                const D3D12_RESOURCE_DESC dd = dsv->GetDesc();
                if (dd.Width >= 1024u && dd.Height >= 1024u &&
                    (dd.Format == DXGI_FORMAT_R16_TYPELESS || dd.Format == DXGI_FORMAT_D16_UNORM)) {
                    skipKind = 1u;
                }
            }
        } else if (mSkipVvActive.load(std::memory_order_relaxed) && !firstRtvIsBackbuffer && numRTVs >= 1u && rtvs != nullptr) {
            const bool isGbufMrt = (numRTVs == 3u && rtvs[0] != nullptr &&
                                    rtvs[0]->GetDesc().Format == DXGI_FORMAT_R16G16B16A16_UINT);
            if (!isGbufMrt) {
                const bool fwdActive = mForwardSpliceActive.load(std::memory_order_relaxed);
                const bool isForwardGeomPass = fwdActive && (dsv != nullptr) && (rtvs[0] == mTargets.deferredHdr);
                const bool isPostDeferredPair = !fwdActive && (numRTVs >= 2u && rtvs[0] == mTargets.deferredHdr);
                bool allDeadVv = !isForwardGeomPass;
                for (uint32_t ri = 0u; allDeadVv && ri < numRTVs; ++ri) {
                    ID3D12Resource* r = rtvs[ri];
                    if (r == nullptr || r == mTargets.gbuf0Uint16 || r == mTargets.gbuf1Unorm8 ||
                        (r == mTargets.gbuf2Fp16 && !isPostDeferredPair) ||
                        (fwdActive && r == mTargets.linearDepthR32)) {
                        allDeadVv = false;
                        break;
                    }
                    const D3D12_RESOURCE_DESC rd = r->GetDesc();
                    const bool isDeadTarget =
                        (r == mTargets.deferredHdr && dsv == nullptr) ||
                        (!fwdActive && r == mTargets.deferredHdr) ||
                        (!fwdActive && r == mTargets.linearDepthR32) ||
                        (r == mTargets.preHudLdr && dsv == nullptr) ||
                        (rd.Format == DXGI_FORMAT_R11G11B10_FLOAT && r != mTargets.deferredHdr) ||
                        (rd.Format == DXGI_FORMAT_R16_FLOAT) ||
                        (rd.Format == DXGI_FORMAT_R16G16_FLOAT) ||
                        (rd.Format == DXGI_FORMAT_R16G16B16A16_UNORM) ||
                        (rd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && dsv == nullptr);
                    if (!isDeadTarget) {
                        allDeadVv = false;
                        break;
                    }
                }
                if (allDeadVv) {
                    skipKind = 2u;
                }
            }
        }
        {
            std::unique_lock<std::shared_mutex> slk(mSkipDrawMutex);
            if (skipKind != 0u) {
                mSkipDrawCmdState[cmdList] = skipKind;
            } else {
                mSkipDrawCmdState.erase(cmdList);
            }
            mActiveSkipCmdCount.store(static_cast<uint32_t>(mSkipDrawCmdState.size()), std::memory_order_relaxed);
        }
    }

    if (cmdList != nullptr && mLocked) {
        // w39h: Identify barrier-free worker lists that only draw Vibrant Visuals dead HDR/bloom/linearZ passes.
        bool allDeadVvTargets = (numRTVs >= 1u && rtvs != nullptr && !firstRtvIsBackbuffer && dsv == nullptr);
        if (allDeadVvTargets) {
            for (uint32_t ri = 0u; ri < numRTVs; ++ri) {
                ID3D12Resource* r = rtvs[ri];
                if (r == nullptr || r == mTargets.gbuf0Uint16 || r == mTargets.gbuf1Unorm8 ||
                    r == mTargets.gbuf2Fp16 || r == mTargets.preHudLdr) {
                    allDeadVvTargets = false;
                    break;
                }
                const D3D12_RESOURCE_DESC rd = r->GetDesc();
                const bool isVvHdrOrBloom = (r == mTargets.deferredHdr || r == mTargets.linearDepthR32 ||
                                             rd.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
                                             rd.Format == DXGI_FORMAT_R16_FLOAT);
                if (!isVvHdrOrBloom) {
                    allDeadVvTargets = false;
                    break;
                }
            }
        }
        if (allDeadVvTargets) {
            if (mDisqualifiedDeadVvCmdLists.find(cmdList) == mDisqualifiedDeadVvCmdLists.end()) {
                mDeadVvCandidateCmdLists.insert(cmdList);
            }
        } else {
            mDisqualifiedDeadVvCmdLists.insert(cmdList);
            mDeadVvCandidateCmdLists.erase(cmdList);
        }
    }

    if (rtvs == nullptr) {
        return;
    }

    // 1. Confirmed 3-RT Vibrant Visuals G-buffer signature:
    //    RT0 = R16G16B16A16_UINT, RT1 = R8G8B8A8_UNORM, RT2 = R16G16B16A16_FLOAT, DSV != null
    if (numRTVs == 3u && rtvs[0] != nullptr && rtvs[1] != nullptr && rtvs[2] != nullptr && dsv != nullptr) {
        const D3D12_RESOURCE_DESC d0 = rtvs[0]->GetDesc();
        const D3D12_RESOURCE_DESC d1 = rtvs[1]->GetDesc();
        const D3D12_RESOURCE_DESC d2 = rtvs[2]->GetDesc();
        if (d0.Width == swapW && d0.Height == swapH &&
            d1.Width == swapW && d1.Height == swapH &&
            d2.Width == swapW && d2.Height == swapH &&
            d0.Format == DXGI_FORMAT_R16G16B16A16_UINT &&
            d1.Format == DXGI_FORMAT_R8G8B8A8_UNORM &&
            d2.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
            if (mTargets.width != 0u && (mTargets.width != swapW || mTargets.height != swapH)) {
                mTargets                   = {};
                mOpaqueDsvLockedThisFrame  = false;
                mDepthRolesLockedByBarrier = false;
            }
            mTargets.gbuf0Uint16 = rtvs[0];
            mTargets.gbuf1Unorm8 = rtvs[1];
            mTargets.gbuf2Fp16   = rtvs[2];
            mTargets.width       = swapW;
            mTargets.height      = swapH;
            // w39d: Once barrier detection locks opaqueDepth vs translucentDepth, never let worker-thread races swap them.
            if (!mDepthRolesLockedByBarrier) {
                if (!mOpaqueDsvLockedThisFrame) {
                    mTargets.opaqueDepth      = dsv;
                    mOpaqueDsvLockedThisFrame = true;
                } else if (dsv != mTargets.opaqueDepth) {
                    mTargets.translucentDepth = dsv;
                }
            } else if (mTargets.translucentDepth == nullptr && dsv != mTargets.opaqueDepth) {
                mTargets.translucentDepth = dsv;
            }
            return;
        }
    }

    // 2. Secondary single-RT markers
    if (numRTVs == 1u && rtvs[0] != nullptr) {
        const D3D12_RESOURCE_DESC d0 = rtvs[0]->GetDesc();
        if (d0.Width == swapW && d0.Height == swapH) {
            if (d0.Format == DXGI_FORMAT_R32_FLOAT && dsv == nullptr) {
                mTargets.linearDepthR32 = rtvs[0];
            } else if (d0.Format == DXGI_FORMAT_R11G11B10_FLOAT && dsv != nullptr && (dsv == mTargets.opaqueDepth || dsv == mTargets.translucentDepth)) {
                mTargets.deferredHdr = rtvs[0];
            } else if (d0.Format == DXGI_FORMAT_R8G8B8A8_UNORM && dsv == nullptr && !firstRtvIsBackbuffer) {
                mTargets.preHudLdr = rtvs[0];
            }
        }
    }

    // w39d: One-shot full-res post-G-buffer RT spy (identifies RenderChunkForwardPBR glass/portal targets).
    if (mLocked && !firstRtvIsBackbuffer && numRTVs >= 1u && rtvs[0] != nullptr && mPostRtLogCount < 24u) {
        const D3D12_RESOURCE_DESC d0 = rtvs[0]->GetDesc();
        if (d0.Width == swapW && d0.Height == swapH) {
            const uint32_t f0 = static_cast<uint32_t>(d0.Format);
            const uint32_t f1 = (numRTVs >= 2u && rtvs[1] != nullptr) ? static_cast<uint32_t>(rtvs[1]->GetDesc().Format) : 0u;
            const uint32_t df = (dsv != nullptr) ? static_cast<uint32_t>(dsv->GetDesc().Format) : 0u;
            const uint64_t sig = (static_cast<uint64_t>(numRTVs) << 48u) | (static_cast<uint64_t>(f0) << 32u) | (static_cast<uint64_t>(f1) << 16u) | df;
            if (mLoggedPostRtKeys.insert(sig).second) {
                ++mPostRtLogCount;
                char pbuf[256]{};
                std::snprintf(
                    pbuf, sizeof(pbuf),
                    "[RD_POST_RT] nRT=%u rt0=%p(f=%u) rt1=%p(f=%u) dsv=%p(f=%u isOpq=%d isTr=%d)",
                    numRTVs, static_cast<void*>(rtvs[0]), f0,
                    (numRTVs >= 2u) ? static_cast<void*>(rtvs[1]) : nullptr, f1,
                    static_cast<void*>(dsv), df,
                    (dsv != nullptr && dsv == mTargets.opaqueDepth) ? 1 : 0,
                    (dsv != nullptr && dsv == mTargets.translucentDepth) ? 1 : 0
                );
                D3D12ArkeHook::LogCalibrationLine(pbuf);
            }
        }
    }
}

void RenderDragonFrontend::OnResourceBarrier(
    ID3D12GraphicsCommandList* cmdList,
    ID3D12Resource*            res,
    D3D12_RESOURCE_STATES      beforeState,
    D3D12_RESOURCE_STATES      afterState
) noexcept {
    if (!mEnabled || cmdList == nullptr || res == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(mMutex);
    mDisqualifiedShadowCmdLists.insert(cmdList);
    mShadowCandidateCmdLists.erase(cmdList);
    mDisqualifiedDeadVvCmdLists.insert(cmdList);
    mDeadVvCandidateCmdLists.erase(cmdList);

    // w39d: Deterministic depth-copy barrier lock (Mojang copies opaqueDepth [DW->COPY_SRC] -> translucentDepth [->COPY_DEST]).
    if (mTargets.width > 0u && mTargets.height > 0u) {
        const bool isCopySrc = ((beforeState & D3D12_RESOURCE_STATE_DEPTH_WRITE) != 0) &&
                               ((afterState & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0);
        const bool isCopyDst = ((afterState & D3D12_RESOURCE_STATE_COPY_DEST) != 0);
        if (isCopySrc || isCopyDst) {
            const D3D12_RESOURCE_DESC rd = res->GetDesc();
            if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                rd.Width == mTargets.width && rd.Height == mTargets.height &&
                (rd.Format == DXGI_FORMAT_R24G8_TYPELESS || rd.Format == DXGI_FORMAT_D24_UNORM_S8_UINT || rd.Format == DXGI_FORMAT_R32_TYPELESS)) {
                if (isCopySrc) {
                    mTargets.opaqueDepth       = res;
                    mDepthRolesLockedByBarrier = true;
                    if (mTargets.translucentDepth == res) mTargets.translucentDepth = nullptr;
                } else if (isCopyDst && res != mTargets.opaqueDepth) {
                    mTargets.translucentDepth  = res;
                    mDepthRolesLockedByBarrier = true;
                }
            }
        }
    }

    if ((beforeState & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0 &&
        (afterState & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0) {
        if (res == mTargets.gbuf1Unorm8 || res == mTargets.gbuf0Uint16) {
            mGbufDoneCmdLists.insert(cmdList);
            if (mTargets.opaqueGbufDoneCmdList == nullptr) {
                mTargets.opaqueGbufDoneCmdList = cmdList;
            } else if (cmdList != mTargets.opaqueGbufDoneCmdList &&
                       mTargets.translucentGbufDoneCmdList == nullptr) {
                mTargets.translucentGbufDoneCmdList = cmdList;
            }
        } else if (res == mTargets.preHudLdr &&
                   mTargets.preHudDoneCmdList == nullptr) {
            mTargets.preHudDoneCmdList = cmdList;
        }
    }

    // w39f: Detect RenderChunkForwardPBR pass on deferredHdr (0x8C0->0x4 begin, 0x4->0xAC3 end).
    // Gate on translucentGbufDoneCmdList != nullptr so deferred lighting's earlier 0xAC3->0x4 is ignored.
    if (mTargets.deferredHdr != nullptr && res == mTargets.deferredHdr &&
        mTargets.translucentGbufDoneCmdList != nullptr) {
        constexpr D3D12_RESOURCE_STATES kForwardPreState =
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
            D3D12_RESOURCE_STATE_COPY_SOURCE; // 0x8C0
        if (beforeState == kForwardPreState &&
            (afterState & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0 &&
            mTargets.forwardBeginCmdList == nullptr) {
            mTargets.forwardBeginCmdList     = cmdList;
            mTargets.forwardBeginBeforeState = static_cast<uint32_t>(beforeState);
        } else if ((beforeState & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0 &&
                   (afterState & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0 &&
                   mTargets.forwardBeginCmdList != nullptr &&
                   mTargets.forwardEndCmdList == nullptr) {
            mTargets.forwardEndCmdList    = cmdList;
            mTargets.forwardEndAfterState = static_cast<uint32_t>(afterState);
        }
    }
}

void RenderDragonFrontend::OnDispatch(ID3D12GraphicsCommandList* cmdList) noexcept {
    if (!mEnabled || cmdList == nullptr) return;
    std::lock_guard<std::mutex> lock(mMutex);
    mDisqualifiedShadowCmdLists.insert(cmdList);
    mShadowCandidateCmdLists.erase(cmdList);
}

bool RenderDragonFrontend::IsShadowOnlyCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    std::lock_guard<std::mutex> lock(mMutex);
    return mShadowCandidateCmdLists.find(cmdList) != mShadowCandidateCmdLists.end() &&
           mDisqualifiedShadowCmdLists.find(cmdList) == mDisqualifiedShadowCmdLists.end();
}

bool RenderDragonFrontend::IsDeadVvOnlyCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    std::lock_guard<std::mutex> lock(mMutex);
    return mDeadVvCandidateCmdLists.find(cmdList) != mDeadVvCandidateCmdLists.end() &&
           mDisqualifiedDeadVvCmdLists.find(cmdList) == mDisqualifiedDeadVvCmdLists.end();
}

void RenderDragonFrontend::SetLastFrameSpliced(bool spliced, bool skipShadows, bool skipVv, bool forwardSplice) noexcept {
    mLastFrameSpliced.store(spliced, std::memory_order_relaxed);
    mSkipShadowsActive.store(spliced && skipShadows, std::memory_order_relaxed);
    mSkipVvActive.store(spliced && skipVv, std::memory_order_relaxed);
    mForwardSpliceActive.store(spliced && forwardSplice, std::memory_order_relaxed);
}

bool RenderDragonFrontend::ShouldSkipDraw(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr ||
        !mLastFrameSpliced.load(std::memory_order_relaxed) ||
        mActiveSkipCmdCount.load(std::memory_order_relaxed) == 0u) {
        return false;
    }
    std::shared_lock<std::shared_mutex> slk(mSkipDrawMutex);
    auto it = mSkipDrawCmdState.find(cmdList);
    if (it == mSkipDrawCmdState.end()) return false;
    if (it->second == 1u) {
        mSkippedShadowDraws.fetch_add(1u, std::memory_order_relaxed);
    } else {
        mSkippedVvDraws.fetch_add(1u, std::memory_order_relaxed);
    }
    return true;
}

bool RenderDragonFrontend::ShouldSkipDispatch(ID3D12GraphicsCommandList* cmdList, uint32_t gx, uint32_t gy, uint32_t gz) noexcept {
    if (!mEnabled || !mSkipVvComputeEnabled || cmdList == nullptr ||
        !mLastFrameSpliced.load(std::memory_order_relaxed) ||
        !mSkipVvActive.load(std::memory_order_relaxed)) {
        return false;
    }
    // w39j2: Only suppress heavy screen/froxel VV compute passes (gx>=16 && gy>=8); spare tiny 1x1x1 / 2x1x4 helper dispatches.
    if (gx < 16u || gy < 8u) {
        return false;
    }
    if (mLoggedDispatchShapeCount.load(std::memory_order_relaxed) < 32u) {
        const uint64_t key = (static_cast<uint64_t>(gx & 0xFFFFFu) << 40u) |
                             (static_cast<uint64_t>(gy & 0xFFFFFu) << 20u) |
                             static_cast<uint64_t>(gz & 0xFFFFFu);
        std::lock_guard<std::mutex> lock(mMutex);
        if (mLoggedDispatchShapeCount.load(std::memory_order_relaxed) < 32u && mLoggedDispatchShapes.insert(key).second) {
            mLoggedDispatchShapeCount.fetch_add(1u, std::memory_order_relaxed);
            char dbuf[128]{};
            std::snprintf(dbuf, sizeof(dbuf), "[RD_VV_DISPATCH] gx=%u gy=%u gz=%u skipped=1", gx, gy, gz);
            D3D12ArkeHook::LogCalibrationLine(dbuf);
        }
    }
    mSkippedVvDispatches.fetch_add(1u, std::memory_order_relaxed);
    return true;
}

bool RenderDragonFrontend::IsGbufDoneCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    std::lock_guard<std::mutex> lock(mMutex);
    return mGbufDoneCmdLists.find(cmdList) != mGbufDoneCmdLists.end();
}

void RenderDragonFrontend::OnPresent(uint32_t frameIndex) noexcept {
    if (!mEnabled) {
        return;
    }

    bool                     shouldLog = false;
    RenderDragonFrameTargets snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mFrameIndex = frameIndex;
        if (mTargets.HasOpaqueGBuffer()) {
            mLocked = true;
            if (mTargets.width != mLoggedW || mTargets.height != mLoggedH) {
                mLoggedW  = mTargets.width;
                mLoggedH  = mTargets.height;
                shouldLog = true;
                snap      = mTargets;
            }
        }
        // Reset only per-frame lock & command-list completion markers; texture pointers persist until OnBeforeResize().
        mOpaqueDsvLockedThisFrame           = false;
        mTargets.opaqueGbufDoneCmdList      = nullptr;
        mTargets.translucentGbufDoneCmdList = nullptr;
        mTargets.preHudDoneCmdList          = nullptr;
        mTargets.forwardBeginCmdList        = nullptr;
        mTargets.forwardEndCmdList          = nullptr;
        mTargets.forwardBeginBeforeState    = 0u;
        mTargets.forwardEndAfterState       = 0u;
        mGbufDoneCmdLists.clear();
        mShadowCandidateCmdLists.clear();
        mDisqualifiedShadowCmdLists.clear();
        mDeadVvCandidateCmdLists.clear();
        mDisqualifiedDeadVvCmdLists.clear();
    }
    {
        std::unique_lock<std::shared_mutex> slk(mSkipDrawMutex);
        mSkipDrawCmdState.clear();
        mActiveSkipCmdCount.store(0u, std::memory_order_relaxed);
    }
    const uint32_t sd = mSkippedShadowDraws.exchange(0u, std::memory_order_relaxed);
    const uint32_t vd = mSkippedVvDraws.exchange(0u, std::memory_order_relaxed);
    const uint32_t vc = mSkippedVvDispatches.exchange(0u, std::memory_order_relaxed);
    static bool sLoggedDrawSkip = false;
    if (!sLoggedDrawSkip && (sd > 0u || vd > 0u || vc > 0u)) {
        sLoggedDrawSkip = true;
        char dsBuf[160]{};
        std::snprintf(dsBuf, sizeof(dsBuf), "[RD_VV_DRAW_SKIP] skippedShadowDraws=%u skippedVvDraws=%u skippedVvDispatches=%u", sd, vd, vc);
        D3D12ArkeHook::LogCalibrationLine(dsBuf);
    }

    if (shouldLog) {
        char buf[320]{};
        std::snprintf(
            buf, sizeof(buf),
            "[RD_FRONTEND] Locked Vibrant Visuals MRT (%ux%u) gbuf0=%p gbuf1=%p gbuf2=%p depth=%p transDepth=%p linZ=%p hdr=%p preHud=%p",
            snap.width, snap.height,
            static_cast<void*>(snap.gbuf0Uint16),
            static_cast<void*>(snap.gbuf1Unorm8),
            static_cast<void*>(snap.gbuf2Fp16),
            static_cast<void*>(snap.opaqueDepth),
            static_cast<void*>(snap.translucentDepth),
            static_cast<void*>(snap.linearDepthR32),
            static_cast<void*>(snap.deferredHdr),
            static_cast<void*>(snap.preHudLdr)
        );
        D3D12ArkeHook::LogCalibrationLine(buf);
    }
}

void RenderDragonFrontend::OnBeforeResize() noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    mTargets                   = {};
    mOpaqueDsvLockedThisFrame  = false;
    mDepthRolesLockedByBarrier = false;
    mPostRtLogCount            = 0u;
    mLoggedPostRtKeys.clear();
    mLoggedDispatchShapes.clear();
    mLoggedDispatchShapeCount.store(0u, std::memory_order_relaxed);
    mGbufDoneCmdLists.clear();
    mShadowCandidateCmdLists.clear();
    mDisqualifiedShadowCmdLists.clear();
    mDeadVvCandidateCmdLists.clear();
    mDisqualifiedDeadVvCmdLists.clear();
    mLastFrameSpliced.store(false, std::memory_order_relaxed);
    mSkipShadowsActive.store(false, std::memory_order_relaxed);
    mSkipVvActive.store(false, std::memory_order_relaxed);
    mForwardSpliceActive.store(false, std::memory_order_relaxed);
    {
        std::unique_lock<std::shared_mutex> slk(mSkipDrawMutex);
        mSkipDrawCmdState.clear();
        mActiveSkipCmdCount.store(0u, std::memory_order_relaxed);
    }
    mLocked                   = false;
    mLoggedW                  = 0u;
    mLoggedH                  = 0u;
}

} // namespace vanillart::hook
