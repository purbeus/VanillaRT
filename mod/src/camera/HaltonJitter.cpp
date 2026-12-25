#include "camera/HaltonJitter.h"

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace vibrantpt::camera {

namespace {

void SetIdentity4x4(float m[16]) noexcept {
    std::memset(m, 0, sizeof(float) * 16);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

DirectX::XMMATRIX LoadRowMajor(const float m[16]) noexcept {
    DirectX::XMFLOAT4X4 fm;
    std::memcpy(&fm, m, sizeof(fm));
    return DirectX::XMLoadFloat4x4(&fm);
}

void StoreRowMajor(float dst[16], DirectX::FXMMATRIX mat) noexcept {
    DirectX::XMFLOAT4X4 fm;
    DirectX::XMStoreFloat4x4(&fm, mat);
    std::memcpy(dst, &fm, sizeof(fm));
}

} // namespace

float VanDerCorput(uint32_t index, uint32_t base) noexcept {
    float result = 0.0f;
    float denom  = 1.0f;
    while (index > 0u) {
        denom *= static_cast<float>(base);
        result += static_cast<float>(index % base) / denom;
        index /= base;
    }
    return result;
}

uint32_t ComputeHaltonPhaseCount(uint32_t renderWidth, uint32_t outputWidth) noexcept {
    if (renderWidth == 0u || outputWidth == 0u) {
        return 8u;
    }
    const float ratio = static_cast<float>(outputWidth) / static_cast<float>(renderWidth);
    const auto  n     = static_cast<uint32_t>(std::ceil(8.0f * ratio * ratio));
    return std::clamp(n, 8u, 64u);
}

JitterSample ComputeHaltonJitter(
    uint32_t frameIndex,
    uint32_t renderWidth,
    uint32_t renderHeight,
    uint32_t outputWidth
) noexcept {
    JitterSample sample{};
    sample.phaseCount = ComputeHaltonPhaseCount(renderWidth, outputWidth);
    sample.phaseIndex = (frameIndex % sample.phaseCount) + 1u; // 1-based to avoid (0,0)

    sample.xPx = VanDerCorput(sample.phaseIndex, 2u) - 0.5f;
    sample.yPx = VanDerCorput(sample.phaseIndex, 3u) - 0.5f;

    if (renderWidth > 0u && renderHeight > 0u) {
        sample.xNdc = (2.0f * sample.xPx) / static_cast<float>(renderWidth);
        sample.yNdc = (-2.0f * sample.yPx) / static_cast<float>(renderHeight);
    }
    return sample;
}

void InjectProjectionJitterGL(float colMajorProj[16], const JitterSample& jitter) noexcept {
    // OpenGL / Iris column-major RH (-Z forward): col 2 stores (-Z) clip offset
    colMajorProj[8] -= jitter.xNdc;
    colMajorProj[9] -= jitter.yNdc;
}

void InjectProjectionJitterDX(float rowMajorProj[16], const JitterSample& jitter, bool rightHanded) noexcept {
    // Row-major DirectX: row 2 (elements 8, 9) multiplies view Z.
    // Right-handed (-Z forward): subtract NDC jitter; Left-handed (+Z forward): add NDC jitter.
    const float sign = rightHanded ? -1.0f : 1.0f;
    rowMajorProj[8] += sign * jitter.xNdc;
    rowMajorProj[9] += sign * jitter.yNdc;
}

CameraHistoryTracker::CameraHistoryTracker() noexcept {
    SetIdentity4x4(mView);
    SetIdentity4x4(mInvView);
    SetIdentity4x4(mProj);
    SetIdentity4x4(mInvProj);
    SetIdentity4x4(mViewProj);
    SetIdentity4x4(mInvViewProj);
    SetIdentity4x4(mPrevViewProj);
    SetIdentity4x4(mRelViewProj);
    SetIdentity4x4(mInvRelViewProj);
    SetIdentity4x4(mPrevRelViewProj);
    SetIdentity4x4(mClipToPrevClip);
    SetIdentity4x4(mPrevClipToClip);
}

void CameraHistoryTracker::SetCurrentCamera(
    const float rowMajorView[16],
    const float rowMajorProjUnjittered[16],
    const float cameraPosWorld[3],
    float       nearPlane,
    float       farPlane,
    float       fovRadians,
    float       aspectRatio,
    bool        depthInverted
) noexcept {
    if (rowMajorView == nullptr || rowMajorProjUnjittered == nullptr || cameraPosWorld == nullptr) {
        return;
    }
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(rowMajorView[i]) || !std::isfinite(rowMajorProjUnjittered[i])) {
            return;
        }
    }
    if (!std::isfinite(cameraPosWorld[0]) || !std::isfinite(cameraPosWorld[1]) || !std::isfinite(cameraPosWorld[2]) ||
        !std::isfinite(nearPlane) || !std::isfinite(farPlane) ||
        !std::isfinite(fovRadians) || !std::isfinite(aspectRatio)) {
        return;
    }

    std::memcpy(mView, rowMajorView, sizeof(mView));
    std::memcpy(mProj, rowMajorProjUnjittered, sizeof(mProj));
    std::memcpy(mCameraPos, cameraPosWorld, sizeof(mCameraPos));
    mNearPlane     = nearPlane;
    mFarPlane      = farPlane;
    mFovRadians    = fovRadians;
    mAspectRatio   = aspectRatio;
    mDepthInverted = depthInverted;

    const DirectX::XMMATRIX viewMat = LoadRowMajor(mView);
    const DirectX::XMMATRIX projMat = LoadRowMajor(mProj);

    DirectX::XMVECTOR det{};
    const DirectX::XMMATRIX invViewMat = DirectX::XMMatrixInverse(&det, viewMat);
    const DirectX::XMMATRIX invProjMat = DirectX::XMMatrixInverse(&det, projMat);

    // Row-vector convention: world * view * proj (for Streamline sl::Constants)
    const DirectX::XMMATRIX vpMat    = DirectX::XMMatrixMultiply(viewMat, projMat);
    const DirectX::XMMATRIX invVpMat = DirectX::XMMatrixInverse(&det, vpMat);

    StoreRowMajor(mInvView, invViewMat);
    StoreRowMajor(mInvProj, invProjMat);
    StoreRowMajor(mViewProj, vpMat);
    StoreRowMajor(mInvViewProj, invVpMat);

    // Camera-relative view matrix (rotation only, zero translation) for RayQuery float32 precision
    float relView[16]{};
    std::memcpy(relView, mView, sizeof(relView));
    relView[12] = 0.0f;
    relView[13] = 0.0f;
    relView[14] = 0.0f;
    relView[15] = 1.0f;
    const DirectX::XMMATRIX relViewMat   = LoadRowMajor(relView);
    const DirectX::XMMATRIX relVpMat     = DirectX::XMMatrixMultiply(relViewMat, projMat);
    const DirectX::XMMATRIX invRelVpMat  = DirectX::XMMatrixInverse(&det, relVpMat);
    StoreRowMajor(mRelViewProj, relVpMat);
    StoreRowMajor(mInvRelViewProj, invRelVpMat);

    // Extract camera basis vectors from row-major cameraViewToWorld (invViewMat rows)
    DirectX::XMFLOAT4X4 invViewF{};
    DirectX::XMStoreFloat4x4(&invViewF, invViewMat);
    // When mView carries full world translation (standalone RenderDragon), derive mCameraPos
    // directly from invView row 3 so TLAS origin and depth-reconstructed relPos match to 0.000m.
    if (std::isfinite(invViewF._41) && std::isfinite(invViewF._42) && std::isfinite(invViewF._43) &&
        (std::fabs(invViewF._41) + std::fabs(invViewF._42) + std::fabs(invViewF._43)) > 1e-3f) {
        mCameraPos[0] = invViewF._41;
        mCameraPos[1] = invViewF._42;
        mCameraPos[2] = invViewF._43;
    }
    mCameraRight[0] = invViewF._11;
    mCameraRight[1] = invViewF._12;
    mCameraRight[2] = invViewF._13;

    mCameraUp[0] = invViewF._21;
    mCameraUp[1] = invViewF._22;
    mCameraUp[2] = invViewF._23;

    // Right-handed view space looks down -Z, so camera forward in world space is -row3
    mCameraFwd[0] = -invViewF._31;
    mCameraFwd[1] = -invViewF._32;
    mCameraFwd[2] = -invViewF._33;

    if (!mHasPrevFrame) {
        std::memcpy(mPrevViewProj, mViewProj, sizeof(mPrevViewProj));
        std::memcpy(mPrevRelViewProj, mRelViewProj, sizeof(mPrevRelViewProj));
        std::memcpy(mPrevCameraPos, mCameraPos, sizeof(mPrevCameraPos));
        SetIdentity4x4(mClipToPrevClip);
        SetIdentity4x4(mPrevClipToClip);
    } else {
        const DirectX::XMMATRIX prevVpMat       = LoadRowMajor(mPrevViewProj);
        const DirectX::XMMATRIX clipToPrevMat   = DirectX::XMMatrixMultiply(invVpMat, prevVpMat);
        const DirectX::XMMATRIX prevToClipMat   = DirectX::XMMatrixInverse(&det, clipToPrevMat);
        StoreRowMajor(mClipToPrevClip, clipToPrevMat);
        StoreRowMajor(mPrevClipToClip, prevToClipMat);
    }
}

void CameraHistoryTracker::CommitExecutedFrame() noexcept {
    std::memcpy(mPrevViewProj, mViewProj, sizeof(mPrevViewProj));
    std::memcpy(mPrevRelViewProj, mRelViewProj, sizeof(mPrevRelViewProj));
    std::memcpy(mPrevCameraPos, mCameraPos, sizeof(mPrevCameraPos));
    mHasPrevFrame = true;
}

void CameraHistoryTracker::UpdateFrame(
    const float rowMajorView[16],
    const float rowMajorProjUnjittered[16],
    const float cameraPosWorld[3],
    float       nearPlane,
    float       farPlane,
    float       fovRadians,
    float       aspectRatio,
    bool        depthInverted
) noexcept {
    if (mHasPrevFrame) {
        CommitExecutedFrame();
    }
    SetCurrentCamera(
        rowMajorView, rowMajorProjUnjittered, cameraPosWorld,
        nearPlane, farPlane, fovRadians, aspectRatio, depthInverted
    );
    mHasPrevFrame = true;
}

void CameraHistoryTracker::SetEnvironment(
    const float sunDir[3],
    float       sunAngularRadiusRad,
    const float sunRadiance[3],
    float       sunElevationSin,
    const float skyZenith[3],
    float       rainStrength,
    const float skyHorizon[3],
    float       timeOfDayNorm
) noexcept {
    mSunDir[0] = sunDir[0];
    mSunDir[1] = sunDir[1];
    mSunDir[2] = sunDir[2];
    mSunDir[3] = sunAngularRadiusRad;

    mSunRadiance[0] = sunRadiance[0];
    mSunRadiance[1] = sunRadiance[1];
    mSunRadiance[2] = sunRadiance[2];
    mSunRadiance[3] = sunElevationSin;

    mSkyZenith[0] = skyZenith[0];
    mSkyZenith[1] = skyZenith[1];
    mSkyZenith[2] = skyZenith[2];
    mSkyZenith[3] = rainStrength;

    mSkyHorizon[0] = skyHorizon[0];
    mSkyHorizon[1] = skyHorizon[1];
    mSkyHorizon[2] = skyHorizon[2];
    mSkyHorizon[3] = timeOfDayNorm;
}

void CameraHistoryTracker::FillFrameConstants(
    abi::FrameConstants& out,
    const JitterSample&  jitter,
    uint32_t             frameIndex,
    uint32_t             renderWidth,
    uint32_t             renderHeight,
    uint32_t             outputWidth,
    uint32_t             outputHeight,
    uint32_t             emissiveLightCount,
    uint32_t             featureFlags,
    uint32_t             texelGridDensity
) const noexcept {
    std::memcpy(out.viewProj, mRelViewProj, sizeof(out.viewProj));
    std::memcpy(out.invViewProj, mInvRelViewProj, sizeof(out.invViewProj));
    std::memcpy(out.prevViewProj, mPrevRelViewProj, sizeof(out.prevViewProj));

    out.cameraPos[0] = mCameraPos[0];
    out.cameraPos[1] = mCameraPos[1];
    out.cameraPos[2] = mCameraPos[2];
    out.cameraPos[3] = mNearPlane;

    out.prevCameraPos[0] = mPrevCameraPos[0];
    out.prevCameraPos[1] = mPrevCameraPos[1];
    out.prevCameraPos[2] = mPrevCameraPos[2];
    out.prevCameraPos[3] = mFarPlane;

    std::memcpy(out.sunDir, mSunDir, sizeof(out.sunDir));
    std::memcpy(out.sunRadiance, mSunRadiance, sizeof(out.sunRadiance));
    std::memcpy(out.skyZenith, mSkyZenith, sizeof(out.skyZenith));
    std::memcpy(out.skyHorizon, mSkyHorizon, sizeof(out.skyHorizon));

    out.renderSize[0] = renderWidth;
    out.renderSize[1] = renderHeight;
    out.outputSize[0] = outputWidth;
    out.outputSize[1] = outputHeight;

    out.jitterPx[0]        = jitter.xPx;
    out.jitterPx[1]        = jitter.yPx;
    out.frameIndex         = frameIndex;
    out.emissiveLightCount = emissiveLightCount;
    out.depthInverted      = mDepthInverted ? 1u : 0u;
    out.flags              = featureFlags;
    out.texelGridDensity    = texelGridDensity;
    out.lightGridCellSize   = 8u;
    out.lightGridOrigin[0]  = 0;
    out.lightGridOrigin[1]  = 0;
    out.lightGridOrigin[2]  = 0;
    out.lightGridIndexCount = 0u;
    out.lightGridDims[0]    = 32u;
    out.lightGridDims[1]    = 32u;
    out.lightGridDims[2]    = 32u;
    out._pad0               = 0u;
}

} // namespace vibrantpt::camera
