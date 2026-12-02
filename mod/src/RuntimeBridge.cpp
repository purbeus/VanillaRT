#include "RuntimeBridge.h"

#include "dlss/StreamlineManager.h"
#include "dxr/AccelerationStructureManager.h"
#include "dxr/RayQueryLightingPass.h"
#include "hook/D3D12ArkeHook.h"
#include "hook/ResourceStateTracker.h"

namespace vanillart {

struct RuntimeBridge::Impl {
    dlss::StreamlineManager           streamline;
    hook::ResourceStateTracker        stateTracker;
    dxr::AccelerationStructureManager asManager;
    dxr::RayQueryLightingPass         lightingPass;
};

RuntimeBridge::RuntimeBridge()
    : mImpl(std::make_unique<Impl>()) {}

RuntimeBridge::~RuntimeBridge() {
    Disable();
}

RuntimeDiagnostics RuntimeBridge::Load(const std::wstring& modDirectory) {
    RuntimeDiagnostics diag{};
    // Default to Balanced (1.7x) for 4K on RTX 4070 Super
    mImpl->streamline.SetQualityMode(sl::DLSSMode::eBalanced);
    diag.streamlineInitialized = mImpl->streamline.Initialize(modDirectory);
    return diag;
}

bool RuntimeBridge::Enable() {
    auto& hook = hook::D3D12ArkeHook::Instance();

    hook.SetDeviceReadyCallback([this](ID3D12Device* device) {
        if (mImpl->asManager.Initialize(device)) {
            mImpl->lightingPass.Initialize(device);
        }
    });

    hook.SetPreDXRCallback([this](ID3D12GraphicsCommandList* cmdList, const camera::CameraHistoryTracker& cam) {
        if (!mImpl->asManager.IsDXRSupported()) {
            return;
        }
        mImpl->asManager.PumpAsyncCompute(cam.CameraPos());
        mImpl->asManager.BuildTLASOnDirectList(cmdList, cam.CameraPos());
        hook::D3D12ArkeHook::Instance().SetTLASResource(mImpl->asManager.TLASResource());
    });

    hook.SetRayQueryCallback([this](
        ID3D12GraphicsCommandList*          cmdList,
        const abi::ArkeFrameResources&      arkeRes,
        const hook::ResourceStateTracker&   stateTracker,
        const camera::CameraHistoryTracker& camera,
        const camera::JitterSample&         jitter,
        uint32_t                            frameIndex
    ) {
        mImpl->lightingPass.Dispatch(
            cmdList, arkeRes, stateTracker, mImpl->asManager, camera, jitter, frameIndex
        );
    });

    return hook.Install(&mImpl->streamline, &mImpl->stateTracker);
}

void RuntimeBridge::Disable() {
    if (!mImpl) {
        return;
    }
    auto& hook = hook::D3D12ArkeHook::Instance();
    hook.SetDeviceReadyCallback({});
    hook.SetPreDXRCallback({});
    hook.SetRayQueryCallback({});
    hook.Uninstall();

    mImpl->lightingPass.Shutdown();
    mImpl->asManager.Shutdown();
    mImpl->stateTracker.ReleaseResources();
    mImpl->streamline.Shutdown();
}

} // namespace vanillart
