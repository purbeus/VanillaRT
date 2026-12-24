#pragma once

#include "ContractABI.h"
#include "core/SettingsStore.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace vibrantpt::core {

/// Immutable per-frame snapshot of all cross-thread inputs (camera, environment,
/// biome/cloud/fog params, user VibrantPtSettings, and dynamic EntityMotionBoxes).
/// Latched ONCE at ExecuteCommandLists splice entry so listA1, listA2, listCPre,
/// listC, and listB read identical matrices and tuning parameters with zero tearing.
struct FrameSnapshot {
    // Camera transforms (row-major, unjittered)
    float view[16]{};
    float proj[16]{};
    float viewProj[16]{};
    float invViewProj[16]{};
    float prevViewProj[16]{};
    float cameraPos[3]{};
    float prevCameraPos[3]{};
    float nearPlane     = 0.05f;
    float farPlane      = 256.0f;
    float fovRadians    = 1.22173f;
    float aspectRatio   = 16.0f / 9.0f;
    bool  depthInverted = false;
    bool  hasCamera     = false;

    // Environment / Sky / Weather
    float sunDir[3]{ 0.35f, 0.85f, 0.38f };
    float sunAngularRadiusRad = 0.014f;
    float sunRadiance[3]{ 4.0f, 3.8f, 3.4f };
    float sunElevationSin     = 0.85f;
    float skyZenith[3]{ 0.22f, 0.45f, 0.90f };
    float rainStrength        = 0.0f;
    float skyHorizon[3]{ 0.55f, 0.72f, 0.92f };
    float timeOfDayNorm       = 0.25f;
    float thunderLevel        = 0.0f;
    float moonPhaseNorm       = 0.0f;
    int   dimensionId         = 0;
    int   eyeMedium           = 0;

    // Biome, Cloud & Vibrant Visuals params
    float biomeAtmos[28]{
        1.0f, 1.0f, 1.0f, 0.0f,
        1.0f, 1.0f, 1.0f, 0.0f,
        0.42f, 6.0f, 192.0f, 0.25f,
        1.0f, 1.0f, 1.0f, 0.0f,
        1.0f, 1.0f, 1.0f, 1.0f,
        1.0f, 1.0f, 1.0f, 1.0f,
        1.0f, 12.0f, 0.0f, 1.0f
    };
    float cloudShape[16]{
        0.78f, 0.22f, 0.14f, 0.00f,
        0.18f, 0.55f, 0.95f, 1.00f,
        48.0f, 8.0f,  0.65f, 0.72f,
        0.0f,  0.18f, 1.00f, 0.00f
    };
    float vvEnv[12]{
        0.0f, 1.0f, 0.0f, 0.0f,
        0.92f, 0.72f, 1.40f, 0.0f,
        1.0f, 1.0f, 1.0f, 1.0f
    };
    float cloudNoiseScaleXZ  = 1.0f;
    float cloudNoiseWispyMix = 0.0f;

    // User settings & active render/style mode
    VibrantPtSettings settings{};

    // Dynamic entity motion boxes
    std::array<abi::EntityMotionBox, abi::kMaxEntityMotionBoxes> entityMotionBoxes{};
    uint32_t entityMotionBoxCount = 0u;
};

/// Triple-buffered lock-free snapshot bus between game/UI producer threads and
/// the D3D12 ExecuteCommandLists splice consumer.
class FrameSnapshotBus {
public:
    static FrameSnapshotBus& Instance() noexcept {
        static FrameSnapshotBus sBus;
        return sBus;
    }

    /// Publishes a new snapshot from producer thread(s).
    void Publish(const FrameSnapshot& next) noexcept {
        const uint32_t w = mWriteIdx.load(std::memory_order_relaxed);
        mSlots[w] = next;
        const uint32_t prevPublished = mPublishedIdx.exchange(w, std::memory_order_acq_rel);
        mWriteIdx.store(prevPublished, std::memory_order_relaxed);
    }

    /// Latches the latest published snapshot ONCE at the start of ExecuteCommandLists splice.
    /// All 5 splice lists (listA1..listB) read from the returned immutable reference.
    const FrameSnapshot& LatchForSplice() noexcept {
        const uint32_t r = mReadIdx.load(std::memory_order_relaxed);
        const uint32_t latest = mPublishedIdx.exchange(r, std::memory_order_acq_rel);
        mReadIdx.store(latest, std::memory_order_relaxed);
        return mSlots[latest];
    }

    [[nodiscard]] const FrameSnapshot& CurrentLatched() const noexcept {
        return mSlots[mReadIdx.load(std::memory_order_acquire)];
    }

private:
    FrameSnapshotBus() = default;

    FrameSnapshot         mSlots[3]{};
    std::atomic<uint32_t> mWriteIdx{ 0u };
    std::atomic<uint32_t> mPublishedIdx{ 1u };
    std::atomic<uint32_t> mReadIdx{ 2u };
};

} // namespace vibrantpt::core
