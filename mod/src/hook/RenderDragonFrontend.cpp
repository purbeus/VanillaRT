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
            mTargets.gbuf0Uint16 = rtvs[0];
            mTargets.gbuf1Unorm8 = rtvs[1];
            mTargets.gbuf2Fp16   = rtvs[2];
            mTargets.width       = swapW;
            mTargets.height      = swapH;
            if (!mOpaqueDsvLockedThisFrame) {
                mTargets.opaqueDepth      = dsv;
                mOpaqueDsvLockedThisFrame = true;
            } else if (dsv != mTargets.opaqueDepth) {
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
            } else if (d0.Format == DXGI_FORMAT_R11G11B10_FLOAT && dsv != nullptr && dsv == mTargets.opaqueDepth) {
                mTargets.deferredHdr = rtvs[0];
            } else if (d0.Format == DXGI_FORMAT_R8G8B8A8_UNORM && dsv == nullptr && !firstRtvIsBackbuffer) {
                mTargets.preHudLdr = rtvs[0];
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

    if ((beforeState & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0 &&
        (afterState & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0) {
        if (res == mTargets.gbuf1Unorm8 || res == mTargets.gbuf0Uint16) {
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
        mShadowCandidateCmdLists.clear();
        mDisqualifiedShadowCmdLists.clear();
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
    mTargets                  = {};
    mOpaqueDsvLockedThisFrame = false;
    mShadowCandidateCmdLists.clear();
    mDisqualifiedShadowCmdLists.clear();
    mLocked                   = false;
    mLoggedW                  = 0u;
    mLoggedH                  = 0u;
}

} // namespace vanillart::hook
