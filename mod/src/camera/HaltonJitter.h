#pragma once

#include "ContractABI.h"

#include <cstdint>

namespace vanillart::camera {

struct JitterSample {
    float    xPx        = 0.0f; // [-0.5, +0.5) screen pixels (+X right)
    float    yPx        = 0.0f; // [-0.5, +0.5) screen pixels (+Y down in D3D12)
    float    xNdc       = 0.0f; // 2 * xPx / renderWidth
    float    yNdc       = 0.0f; // -2 * yPx / renderHeight (RH OpenGL +Y up)
    uint32_t phaseIndex = 1;    // 1-based Halton sample index
    uint32_t phaseCount = 8;    // N = clamp(ceil(8 * (W_out / W_in)^2), 8, 64)
};

/// Computes low-discrepancy Van der Corput radical inverse in base 2 or 3.
[[nodiscard]] float VanDerCorput(uint32_t index, uint32_t base) noexcept;

/// Computes Halton phase count N scaled by upscaling ratio squared (clamped [8, 64]).
[[nodiscard]] uint32_t ComputeHaltonPhaseCount(uint32_t renderWidth, uint32_t outputWidth) noexcept;

/// Evaluates deterministic 1-based Halton (2,3) sub-pixel jitter for the given frame.
[[nodiscard]] JitterSample ComputeHaltonJitter(
    uint32_t frameIndex,
    uint32_t renderWidth,
    uint32_t renderHeight,
    uint32_t outputWidth
) noexcept;

/// Injects sub-pixel jitter into an OpenGL/Iris column-major right-handed projection matrix.
void InjectProjectionJitterGL(float colMajorProj[16], const JitterSample& jitter) noexcept;

/// Injects sub-pixel jitter into a DirectX row-major projection matrix.
void InjectProjectionJitterDX(float rowMajorProj[16], const JitterSample& jitter, bool rightHanded = true) noexcept;

/// Tracks unjittered camera transforms across frames for FrameConstants and sl::Constants.
class CameraHistoryTracker {
public:
    CameraHistoryTracker() noexcept;

    /// Updates current unjittered camera state (row-major 4x4 view & proj) without advancing history.
    void SetCurrentCamera(
        const float rowMajorView[16],
        const float rowMajorProjUnjittered[16],
        const float cameraPosWorld[3],
        float       nearPlane,
        float       farPlane,
        float       fovRadians,
        float       aspectRatio,
        bool        depthInverted
    ) noexcept;

    /// Shifts current frame transforms into previous-frame history once per executed frame.
    void CommitExecutedFrame() noexcept;

    /// Legacy convenience wrapper: shifts history then sets current camera.
    void UpdateFrame(
        const float rowMajorView[16],
        const float rowMajorProjUnjittered[16],
        const float cameraPosWorld[3],
        float       nearPlane,
        float       farPlane,
        float       fovRadians,
        float       aspectRatio,
        bool        depthInverted
    ) noexcept;

    /// Marks history invalid (e.g., teleport, world reload, or resolution change).
    void InvalidateHistory() noexcept { mHasPrevFrame = false; }

    /// Updates sun/sky environment parameters fed into FrameConstants.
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

    /// Populates FrameConstants (b0) with unjittered matrices and current Halton jitter.
    void FillFrameConstants(
        abi::FrameConstants& out,
        const JitterSample&  jitter,
        uint32_t             frameIndex,
        uint32_t             renderWidth,
        uint32_t             renderHeight,
        uint32_t             outputWidth,
        uint32_t             outputHeight,
        uint32_t             emissiveLightCount = 0,
        uint32_t             featureFlags       = abi::kFeatureFlagGI | abi::kFeatureFlagReSTIR | abi::kFeatureFlagSpecular | abi::kFeatureFlagTexelSnap,
        uint32_t             texelGridDensity   = 16u
    ) const noexcept;

    [[nodiscard]] const float* View() const noexcept { return mView; }
    [[nodiscard]] const float* InvView() const noexcept { return mInvView; }
    [[nodiscard]] const float* Proj() const noexcept { return mProj; }
    [[nodiscard]] const float* InvProj() const noexcept { return mInvProj; }
    [[nodiscard]] const float* ViewProj() const noexcept { return mViewProj; }
    [[nodiscard]] const float* InvViewProj() const noexcept { return mInvViewProj; }
    [[nodiscard]] const float* PrevViewProj() const noexcept { return mPrevViewProj; }
    [[nodiscard]] const float* ClipToPrevClip() const noexcept { return mClipToPrevClip; }
    [[nodiscard]] const float* PrevClipToClip() const noexcept { return mPrevClipToClip; }

    [[nodiscard]] const float* CameraPos() const noexcept { return mCameraPos; }
    [[nodiscard]] const float* PrevCameraPos() const noexcept { return mPrevCameraPos; }
    [[nodiscard]] const float* CameraUp() const noexcept { return mCameraUp; }
    [[nodiscard]] const float* CameraRight() const noexcept { return mCameraRight; }
    [[nodiscard]] const float* CameraFwd() const noexcept { return mCameraFwd; }

    [[nodiscard]] float NearPlane() const noexcept { return mNearPlane; }
    [[nodiscard]] float FarPlane() const noexcept { return mFarPlane; }
    [[nodiscard]] float FovRadians() const noexcept { return mFovRadians; }
    [[nodiscard]] float AspectRatio() const noexcept { return mAspectRatio; }
    [[nodiscard]] bool  IsDepthInverted() const noexcept { return mDepthInverted; }
    [[nodiscard]] bool  HasPrevFrame() const noexcept { return mHasPrevFrame; }

private:
    float mView[16]{};
    float mInvView[16]{};
    float mProj[16]{};
    float mInvProj[16]{};
    float mViewProj[16]{};
    float mInvViewProj[16]{};
    float mPrevViewProj[16]{};
    float mRelViewProj[16]{};
    float mInvRelViewProj[16]{};
    float mPrevRelViewProj[16]{};
    float mClipToPrevClip[16]{};
    float mPrevClipToClip[16]{};

    float mCameraPos[3]{0.0f, 64.0f, 0.0f};
    float mPrevCameraPos[3]{0.0f, 64.0f, 0.0f};
    float mCameraUp[3]{0.0f, 1.0f, 0.0f};
    float mCameraRight[3]{1.0f, 0.0f, 0.0f};
    float mCameraFwd[3]{0.0f, 0.0f, -1.0f};

    float mSunDir[4]{0.42f, 0.80f, 0.42f, 0.00465f};
    float mSunRadiance[4]{5.5f, 4.7f, 3.8f, 0.80f};
    float mSkyZenith[4]{0.045f, 0.14f, 0.48f, 0.0f};
    float mSkyHorizon[4]{0.22f, 0.42f, 0.72f, 0.25f};

    float mNearPlane    = 0.05f;
    float mFarPlane     = 512.0f;
    float mFovRadians   = 1.22173048f; // 70 deg default
    float mAspectRatio  = 16.0f / 9.0f;
    bool  mDepthInverted = false;
    bool  mHasPrevFrame  = false;
};

} // namespace vanillart::camera
