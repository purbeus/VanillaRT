#include "RuntimeBridge.h"

#include "dlss/StreamlineManager.h"
#include "dxr/AccelerationStructureManager.h"
#include "dxr/RayQueryLightingPass.h"
#include "hook/D3D12ArkeHook.h"
#include "hook/ResourceStateTracker.h"

#include <cstring>

namespace vanillart {

struct RuntimeBridge::Impl {
    PlatformServices                  services{};
    dlss::StreamlineManager           streamline;
    hook::ResourceStateTracker        stateTracker;
    dxr::AccelerationStructureManager asManager;
    dxr::RayQueryLightingPass         lightingPass;
    bool                              hooksInstalled = false;
};

RuntimeBridge::RuntimeBridge()
    : mImpl(std::make_unique<Impl>()) {}

RuntimeBridge::~RuntimeBridge() {
    Disable();
}

RuntimeDiagnostics RuntimeBridge::Load(const std::wstring& modDirectory, const PlatformServices& services) {
    RuntimeDiagnostics diag{};
    mImpl->services = services;

    // Default to Balanced (1.7x) for 4K on RTX 4070 Super.
    // Defer sl.interposer.dll LoadLibrary/slInit out of ll_mod_load() to avoid Windows Loader Lock deadlock!
    mImpl->streamline.SetQualityMode(sl::DLSSMode::eBalanced);
    mImpl->streamline.SetPluginDirectory(modDirectory);
    diag.streamlineInitialized = false;
    if (services.logInfo) services.logInfo("[VanillaRT] RuntimeBridge: Streamline deferred until first Present (avoids Loader Lock)");

    // Install passive D3D12/DXGI entry hooks in load() before Bedrock creates its device/window.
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
        mImpl->asManager.BuildTLASOnDirectList(cmdList, cam.CameraPos());
        auto& h = hook::D3D12ArkeHook::Instance();
        h.SetTLASResource(mImpl->asManager.TLASResource());
        h.SetTlasStats(mImpl->asManager.ActiveTlasInstanceCount(), mImpl->asManager.ActiveEmissiveLightCount());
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

    mImpl->hooksInstalled = hook.Install(&mImpl->streamline, &mImpl->stateTracker, mImpl->services, false);
    diag.hooksInstalled   = mImpl->hooksInstalled;
    return diag;
}

bool RuntimeBridge::Enable() {
    mImpl->hooksInstalled = hook::D3D12ArkeHook::Instance().Install(
        &mImpl->streamline, &mImpl->stateTracker, mImpl->services, true
    );
    return mImpl->hooksInstalled;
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
    mImpl->hooksInstalled = false;

    mImpl->lightingPass.Shutdown();
    mImpl->asManager.Shutdown();
    mImpl->stateTracker.ReleaseResources();
    mImpl->streamline.Shutdown();
}

void RuntimeBridge::UpdateCamera(
    const float rowMajorView[16],
    const float rowMajorProjUnjittered[16],
    const float cameraPosWorld[3],
    float       nearPlane,
    float       farPlane,
    float       fovRadians,
    float       aspectRatio,
    bool        depthInverted
) noexcept {
    hook::D3D12ArkeHook::Instance().UpdateCamera(
        rowMajorView, rowMajorProjUnjittered, cameraPosWorld,
        nearPlane, farPlane, fovRadians, aspectRatio, depthInverted
    );
}

void RuntimeBridge::SetEnvironment(
    const float sunDir[3],
    float       sunAngularRadiusRad,
    const float sunRadiance[3],
    float       sunElevationSin,
    const float skyZenith[3],
    float       rainStrength,
    const float skyHorizon[3],
    float       timeOfDayNorm
) noexcept {
    hook::D3D12ArkeHook::Instance().SetEnvironment(
        sunDir, sunAngularRadiusRad, sunRadiance, sunElevationSin,
        skyZenith, rainStrength, skyHorizon, timeOfDayNorm
    );
}

void RuntimeBridge::SubmitSubchunkMesh(BridgeSubchunkMesh&& mesh) {
    if (!mImpl) {
        return;
    }

    dxr::SubchunkKey      key{ mesh.cx, mesh.cy, mesh.cz };
    dxr::SubchunkMeshData dst{};
    dst.chunkOrigin[0] = mesh.origin[0];
    dst.chunkOrigin[1] = mesh.origin[1];
    dst.chunkOrigin[2] = mesh.origin[2];

    auto copyVerts = [](const std::vector<BridgeChunkVertex>& src, std::vector<dxr::ChunkVertex>& out) {
        if (!src.empty()) {
            out.resize(src.size());
            std::memcpy(out.data(), src.data(), src.size() * sizeof(dxr::ChunkVertex));
        }
    };

    copyVerts(mesh.opaqueVerts, dst.opaque.vertices);
    dst.opaque.indices = std::move(mesh.opaqueIdx);

    copyVerts(mesh.cutoutVerts, dst.cutout.vertices);
    dst.cutout.indices = std::move(mesh.cutoutIdx);

    copyVerts(mesh.waterVerts, dst.water.vertices);
    dst.water.indices = std::move(mesh.waterIdx);

    if (!mesh.emissiveLights.empty()) {
        dst.emissiveLights.resize(mesh.emissiveLights.size());
        std::memcpy(
            dst.emissiveLights.data(),
            mesh.emissiveLights.data(),
            mesh.emissiveLights.size() * sizeof(abi::EmissiveLight)
        );
    }

    mImpl->asManager.SubmitSubchunkMesh(key, std::move(dst));
}

void RuntimeBridge::RemoveSubchunk(int32_t cx, int32_t cy, int32_t cz) {
    if (!mImpl) {
        return;
    }
    mImpl->asManager.RemoveSubchunk(dxr::SubchunkKey{ cx, cy, cz });
}

void RuntimeBridge::LogCalibrationLine(const char* line) noexcept {
    hook::D3D12ArkeHook::LogCalibrationLine(line);
}

} // namespace vanillart
