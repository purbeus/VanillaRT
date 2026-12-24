#include "RuntimeBridge.h"

#include "dlss/StreamlineManager.h"
#include "dxr/AccelerationStructureManager.h"
#include "dxr/RayQueryLightingPass.h"
#include "dxr/RenderDragonUnpackPass.h"
#include "hook/D3D12Runtime.h"
#include "hook/ResourceStateTracker.h"
#include "overlay/ImGuiOverlay.h"

#include <Windows.h>
#include <cstring>

namespace vibrantpt {

namespace {
bool IsProcessTerminatingBridge() noexcept {
    using RtlDllShutdownInProgressFn = BOOLEAN(NTAPI*)();
    static RtlDllShutdownInProgressFn sFn = []() noexcept -> RtlDllShutdownInProgressFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<RtlDllShutdownInProgressFn>(GetProcAddress(ntdll, "RtlDllShutdownInProgress")) : nullptr;
    }();
    return (sFn != nullptr) && (sFn() != 0);
}
} // namespace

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
    if (IsProcessTerminatingBridge()) {
        // Alt-F4 / ExitProcess: avoid releasing thousands of D3D12/DXR COM objects under the Windows Loader Lock.
        mImpl->hooksInstalled = false;
        mImpl->streamline.Shutdown();
        (void)mImpl.release();
        return;
    }
    Disable();
}

RuntimeDiagnostics RuntimeBridge::Load(const std::wstring& modDirectory, const PlatformServices& services) {
    RuntimeDiagnostics diag{};
    mImpl->services = services;

    // Default to Ultra Performance (DLSS_MODE=0) per shaderpack defaults.
    // Defer sl.interposer.dll LoadLibrary/slInit out of ll_mod_load() to avoid Windows Loader Lock deadlock!
    mImpl->streamline.SetQualityMode(sl::DLSSMode::eUltraPerformance);
    mImpl->streamline.SetPluginDirectory(modDirectory);
    diag.streamlineInitialized = false;
    if (services.logInfo) services.logInfo("[VibrantPT] RuntimeBridge: Streamline deferred until first Present (avoids Loader Lock)");

    // Install passive D3D12/DXGI entry hooks in load() before Bedrock creates its device/window.
    auto& hook = hook::D3D12Runtime::Instance();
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
        auto& h = hook::D3D12Runtime::Instance();
        h.SetTLASResource(mImpl->asManager.TLASResource());
        h.SetTlasStats(mImpl->asManager.ActiveTlasInstanceCount(), mImpl->asManager.ActiveEmissiveLightCount());
    });

    hook.SetTranslucentCallback([this](ID3D12GraphicsCommandList* cmdList, const abi::VibrantPtFrameResources& frameRes, ID3D12Resource* opaqueDepth) {
        mImpl->lightingPass.DispatchTranslucent(cmdList, frameRes, opaqueDepth);
    });
    hook.SetGlassCompositeCallback([this](ID3D12GraphicsCommandList* cmdList, const abi::VibrantPtFrameResources& glassRes, ID3D12Resource* deferredHdr, ID3D12Resource* opaqueDepth, ID3D12Resource* handDepth) {
        mImpl->lightingPass.DispatchGlassComposite(cmdList, glassRes, deferredHdr, opaqueDepth, handDepth);
    });
    hook.SetRayQueryCallback([this](
        ID3D12GraphicsCommandList*          cmdList,
        const abi::VibrantPtFrameResources&      frameRes,
        const hook::ResourceStateTracker&   stateTracker,
        const camera::CameraHistoryTracker& camera,
        const camera::JitterSample&         jitter,
        uint32_t                            frameIndex,
        ID3D12QueryHeap*                    tsHeap,
        uint32_t                            tsBase
    ) {
        mImpl->lightingPass.Dispatch(
            cmdList, frameRes, stateTracker, mImpl->asManager, camera, jitter, frameIndex, tsHeap, tsBase
        );
    });
    hook.SetWorldResetCallback([this]() {
        mImpl->asManager.ClearAllWorldGeometry();
        mImpl->lightingPass.RequestFullWorldReset();
        dxr::RenderDragonUnpackPass::ClearVoxelBlockIdVolume();
        mImpl->stateTracker.RequestVolumetricReset();
    });
    hook.SetLightingHistoryResetCallback([this]() {
        mImpl->lightingPass.RequestFullWorldReset();
        mImpl->stateTracker.RequestVolumetricReset();
    });

    mImpl->hooksInstalled = hook.Install(&mImpl->streamline, &mImpl->stateTracker, mImpl->services, false);
    diag.hooksInstalled   = mImpl->hooksInstalled;
    return diag;
}

bool RuntimeBridge::Enable() {
    mImpl->hooksInstalled = hook::D3D12Runtime::Instance().Install(
        &mImpl->streamline, &mImpl->stateTracker, mImpl->services, true
    );
    return mImpl->hooksInstalled;
}

void RuntimeBridge::Disable() {
    if (!mImpl) {
        return;
    }
    if (IsProcessTerminatingBridge()) {
        // Alt-F4 / ExitProcess: avoid releasing thousands of D3D12/DXR COM objects & unhooking under Loader Lock.
        mImpl->hooksInstalled = false;
        mImpl->streamline.Shutdown();
        return;
    }
    auto& hook = hook::D3D12Runtime::Instance();
    hook.SetDeviceReadyCallback({});
    hook.SetPreDXRCallback({});
    hook.SetRayQueryCallback({});
    hook.SetTranslucentCallback({});
    hook.SetGlassCompositeCallback({});
    hook.SetWorldResetCallback({});
    hook.SetLightingHistoryResetCallback({});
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
    hook::D3D12Runtime::Instance().UpdateCamera(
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
    hook::D3D12Runtime::Instance().SetEnvironment(
        sunDir, sunAngularRadiusRad, sunRadiance, sunElevationSin,
        skyZenith, rainStrength, skyHorizon, timeOfDayNorm
    );
}

void RuntimeBridge::SetBiomeAtmosphere(const float params28[28]) noexcept {
    hook::D3D12Runtime::Instance().SetBiomeAtmosphere(params28);
}

void RuntimeBridge::SetCloudNoiseParams(float scaleXZ, float wispyMix) noexcept {
    hook::D3D12Runtime::SetLiveCloudNoiseParams(scaleXZ, wispyMix);
}

void RuntimeBridge::SetCloudShape(const float shape16[16]) noexcept {
    hook::D3D12Runtime::SetLiveCloudShape(shape16);
}

void RuntimeBridge::SetVibrantVisualsEnv(const float env12[12]) noexcept {
    hook::D3D12Runtime::SetLiveVibrantVisualsEnv(env12);
}

void RuntimeBridge::SetMoonPhaseNorm(float moonPhaseNorm) noexcept {
    hook::D3D12Runtime::SetLiveMoonPhaseNorm(moonPhaseNorm);
}

bool RuntimeBridge::IsOverlayMenuOpen() const noexcept {
    return overlay::ImGuiOverlay::Instance().IsMenuOpen();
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

    mImpl->asManager.SubmitSubchunkMesh(key, std::move(dst), mesh.urgent, mesh.fromBlockEdit);
}

void RuntimeBridge::RemoveSubchunk(int32_t cx, int32_t cy, int32_t cz, bool fromBlockEdit) {
    if (!mImpl) {
        return;
    }
    mImpl->asManager.RemoveSubchunk(dxr::SubchunkKey{ cx, cy, cz }, fromBlockEdit);
}

namespace {

const dxr::GeometrySliceData& GetUnitEntityCubeSlice() {
    static const dxr::GeometrySliceData kCube = []() {
        dxr::GeometrySliceData slice{};
        static constexpr float kFaceNorms[6][3] = {
            {  0.0f,  1.0f,  0.0f }, // +Y
            {  0.0f, -1.0f,  0.0f }, // -Y
            {  1.0f,  0.0f,  0.0f }, // +X
            { -1.0f,  0.0f,  0.0f }, // -X
            {  0.0f,  0.0f,  1.0f }, // +Z
            {  0.0f,  0.0f, -1.0f }, // -Z
        };
        static constexpr float kFaceCorners[6][4][3] = {
            { {0,1,0}, {0,1,1}, {1,1,1}, {1,1,0} }, // +Y
            { {0,0,0}, {1,0,0}, {1,0,1}, {0,0,1} }, // -Y
            { {1,0,0}, {1,1,0}, {1,1,1}, {1,0,1} }, // +X
            { {0,0,1}, {0,1,1}, {0,1,0}, {0,0,0} }, // -X
            { {1,0,1}, {1,1,1}, {0,1,1}, {0,0,1} }, // +Z
            { {0,0,0}, {0,1,0}, {1,1,0}, {1,0,0} }, // -Z
        };
        static constexpr float kQuadUv[4][2] = { {0,0}, {0,1}, {1,1}, {1,0} };
        slice.vertices.reserve(24u);
        slice.indices.reserve(36u);
        for (int d = 0; d < 6; ++d) {
            const uint32_t base = static_cast<uint32_t>(slice.vertices.size());
            const auto sx = static_cast<int8_t>(kFaceNorms[d][0] * 127.0f);
            const auto sy = static_cast<int8_t>(kFaceNorms[d][1] * 127.0f);
            const auto sz = static_cast<int8_t>(kFaceNorms[d][2] * 127.0f);
            const uint32_t pnf =
                static_cast<uint32_t>(static_cast<uint8_t>(sx)) |
                (static_cast<uint32_t>(static_cast<uint8_t>(sy)) << 8u) |
                (static_cast<uint32_t>(static_cast<uint8_t>(sz)) << 16u) |
                (3u << 24u);
            for (int c = 0; c < 4; ++c) {
                dxr::ChunkVertex v{};
                v.position[0]       = kFaceCorners[d][c][0];
                v.position[1]       = kFaceCorners[d][c][1];
                v.position[2]       = kFaceCorners[d][c][2];
                v.uv[0]             = kQuadUv[c][0];
                v.uv[1]             = kQuadUv[c][1];
                v.packedNormalFlags = pnf;
                slice.vertices.push_back(v);
            }
            slice.indices.push_back(base + 0u);
            slice.indices.push_back(base + 1u);
            slice.indices.push_back(base + 2u);
            slice.indices.push_back(base + 0u);
            slice.indices.push_back(base + 2u);
            slice.indices.push_back(base + 3u);
        }
        return slice;
    }();
    return kCube;
}

} // namespace

void RuntimeBridge::UpdateDynamicEntity(uint64_t entityId, const float transform3x4[12], bool meshDirty) {
    if (!mImpl || transform3x4 == nullptr) {
        return;
    }
    dxr::DynamicEntityInstance inst{};
    inst.entityId  = entityId;
    inst.meshDirty = meshDirty;
    std::memcpy(inst.worldTransform3x4, transform3x4, sizeof(inst.worldTransform3x4));
    if (meshDirty) {
        inst.mesh = GetUnitEntityCubeSlice();
    }
    mImpl->asManager.UpdateDynamicEntity(inst);
}

void RuntimeBridge::RemoveDynamicEntity(uint64_t entityId) {
    if (!mImpl) {
        return;
    }
    mImpl->asManager.RemoveDynamicEntity(entityId);
}

void RuntimeBridge::SetDynamicEntityEmitters(const BridgeEmissiveLight* lights, uint32_t count) {
    if (!mImpl) return;
    std::vector<abi::EmissiveLight> dst;
    if (lights != nullptr && count > 0u) {
        dst.resize(count);
        std::memcpy(dst.data(), lights, static_cast<size_t>(count) * sizeof(abi::EmissiveLight));
    }
    mImpl->asManager.SetDynamicEntityEmitters(std::move(dst));
}

void RuntimeBridge::UpdateEntityMotionBoxes(const BridgeEntityMotionBox* boxes, uint32_t count) {
    static_assert(sizeof(BridgeEntityMotionBox) == sizeof(abi::EntityMotionBox));
    hook::D3D12Runtime::Instance().SetEntityMotionBoxes(
        reinterpret_cast<const abi::EntityMotionBox*>(boxes), count
    );
}

void RuntimeBridge::LogCalibrationLine(const char* line) noexcept {
    hook::D3D12Runtime::LogCalibrationLine(line);
}

void RuntimeBridge::RecordStreamerMs(double ms) noexcept {
    hook::D3D12Runtime::RecordStreamerMs(ms);
}

void RuntimeBridge::ResetWorldRenderState(const char* reason) noexcept {
    hook::D3D12Runtime::Instance().TriggerWorldReset(reason);
}

uint64_t RuntimeBridge::WorldResetEpoch() const noexcept {
    return hook::D3D12Runtime::WorldResetEpoch();
}

} // namespace vibrantpt
