#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace vibrantpt {

struct alignas(4) BridgeChunkVertex {
    float    position[3]{};
    float    uv[2]{};
    uint32_t packedNormalFlags = 0u;
};
static_assert(sizeof(BridgeChunkVertex) == 24, "BridgeChunkVertex must match ChunkVertex (24 bytes)");

struct alignas(16) BridgeEmissiveLight {
    float    position[3]{};
    float    radius = 12.0f;
    float    radiance[3]{};
    uint32_t blockTypeId = 0u;
};
static_assert(sizeof(BridgeEmissiveLight) == 32, "BridgeEmissiveLight must match abi::EmissiveLight (32 bytes)");

struct alignas(16) BridgeEntityMotionBox {
    float center[3]{};
    float halfExtentXZ = 0.5f;
    float delta[3]{};
    float halfExtentY  = 1.0f;
    float yawDelta     = 0.0f;
    float _pad0[3]{};
};
static_assert(sizeof(BridgeEntityMotionBox) == 48u, "BridgeEntityMotionBox must match abi::EntityMotionBox");

struct BridgeSubchunkMesh {
    int32_t                          cx = 0;
    int32_t                          cy = 0;
    int32_t                          cz = 0;
    float                            origin[3]{};
    std::vector<BridgeChunkVertex>   opaqueVerts;
    std::vector<uint32_t>            opaqueIdx;
    std::vector<BridgeChunkVertex>   cutoutVerts;
    std::vector<uint32_t>            cutoutIdx;
    std::vector<BridgeChunkVertex>   waterVerts;
    std::vector<uint32_t>            waterIdx;
    std::vector<BridgeEmissiveLight> emissiveLights;
    bool urgent        = false;
    bool fromBlockEdit = false;
};

struct PlatformServices {
    int  (*installHook)(void* target, void* detour, void** outOriginal, bool suspendThreads) = nullptr;
    bool (*removeHook)(void* target, void* detour, bool suspendThreads) = nullptr;
    void (*logInfo)(const char* msg)  = nullptr;
    void (*logWarn)(const char* msg)  = nullptr;
    void (*logError)(const char* msg) = nullptr;
};

struct RuntimeDiagnostics {
    bool streamlineInitialized = false;
    bool hooksInstalled        = false;
};

/// Isolates D3D12 / Streamline / DXR headers from legacy-loader's mc/_HeaderOutputPredefine.h.
class RuntimeBridge {
public:
    RuntimeBridge();
    ~RuntimeBridge();

    RuntimeBridge(const RuntimeBridge&)            = delete;
    RuntimeBridge& operator=(const RuntimeBridge&) = delete;

    RuntimeDiagnostics Load(const std::wstring& modDirectory, const PlatformServices& services);
    bool               Enable();
    void               Disable();

    void UpdateCamera(
        const float rowMajorView[16],
        const float rowMajorProjUnjittered[16],
        const float cameraPosWorld[3],
        float       nearPlane,
        float       farPlane,
        float       fovRadians,
        float       aspectRatio,
        bool        depthInverted
    ) noexcept;

    void SetEnvironment(
        const float sunDir[3],
        float       sunAngularRadiusRad,
        const float sunRadiance[3],
        float       sunElevationSin,
        const float skyZenith[3],
        float       rainStrength,
        const float skyHorizon[3],
        float       timeOfDayNorm
    ) noexcept;

    void SetBiomeAtmosphere(const float params28[28]) noexcept;
    void SetCloudNoiseParams(float scaleXZ, float wispyMix) noexcept;
    void SetCloudShape(const float shape16[16]) noexcept;
    void SetVibrantVisualsEnv(const float env12[12]) noexcept;
    void SetMoonPhaseNorm(float moonPhaseNorm) noexcept;
    [[nodiscard]] bool IsOverlayMenuOpen() const noexcept;

    void SubmitSubchunkMesh(BridgeSubchunkMesh&& mesh);
    void RemoveSubchunk(int32_t cx, int32_t cy, int32_t cz, bool fromBlockEdit = false);
    void UpdateDynamicEntity(uint64_t entityId, const float transform3x4[12], bool meshDirty);
    void RemoveDynamicEntity(uint64_t entityId);
    void UpdateEntityMotionBoxes(const BridgeEntityMotionBox* boxes, uint32_t count);
    void SetDynamicEntityEmitters(const BridgeEmissiveLight* lights, uint32_t count);
    void LogCalibrationLine(const char* line) noexcept;
    void RecordStreamerMs(double ms) noexcept;
    void ResetWorldRenderState(const char* reason = "chunk_streamer") noexcept;
    [[nodiscard]] uint64_t WorldResetEpoch() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace vibrantpt
