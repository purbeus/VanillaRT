#pragma once

#include "hook/D3D12Hook.h"
#include "hook/RenderDragonFrontend.h"
#include "dxr/FinalPostPass.h"
#include "dxr/GBufferDownsamplePass.h"
#include "dxr/RenderDragonUnpackPass.h"

namespace vanillart::hook {

struct PendingCameraFrame {
    float view[16]{};
    float proj[16]{};
    float pos[3]{};
    float nearP         = 0.05f;
    float farP          = 512.0f;
    float fov           = 1.22173048f;
    float aspect        = 16.0f / 9.0f;
    bool  depthInverted = false;
};

extern std::deque<PendingCameraFrame>  g_PendingCamQueue;
extern camera::CameraHistoryTracker    g_LatchedGbufferCamera;
extern bool                            g_HasLatchedGbufferCamera;
extern int                             g_CamPopLogCount;
extern std::atomic<bool>               g_RdNeedsCamDrain;
extern uint32_t                        g_RdLastSpliceFrame;
extern dxr::FinalPostPass              g_FinalPostPass;
extern dxr::GBufferDownsamplePass      g_DownsamplePass;
extern dxr::RenderDragonUnpackPass     g_RdUnpackPass;
struct DeferredOpaqueDepth {
    Microsoft::WRL::ComPtr<ID3D12Resource> res;
    uint32_t                               framesLeft = 4u;
};

extern std::vector<DeferredOpaqueDepth> g_DeferredOpaqueDepths;
extern uint32_t                        g_ReloadCooldownFrames;
extern uint64_t                        g_LastArkeRgba16fBurstFrame;
extern bool                            g_HasArkeRgba16fBurst;
extern std::mutex                      g_EntityMotionMutex;
extern std::vector<abi::EntityMotionBox> g_EntityMotionBoxes;
extern LARGE_INTEGER                   g_PostStartQpc;
extern uint32_t                        g_LoggedRenderW;
extern uint32_t                        g_LoggedRenderH;
extern sl::DLSSMode                    g_LoggedDlssMode;
extern std::atomic<double>             g_LastCpuStreamerMs;
const char* DlssModeName(sl::DLSSMode mode) noexcept;

} // namespace vanillart::hook
