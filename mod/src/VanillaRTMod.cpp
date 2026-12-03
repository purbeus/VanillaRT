#include "EmissivePalette.h"
#include "VanillaRTMod.h"

#define LL_MEMORY_OPERATORS
#include <ll/api/memory/Hook.h>
#include <ll/api/memory/MemoryOperators.h>
#include <ll/api/mod/RegisterHelper.h>
#include <mc/client/renderer/Tessellator.h>
#include <mc/client/renderer/chunks/BlockQueueEntry.h>
#include <mc/client/renderer/chunks/RenderChunkBuilder.h>
#include <mc/client/renderer/chunks/RenderChunkGeometry.h>
#include <mc/client/renderer/game/LevelRendererCamera.h>
#include <mc/client/renderer/game/LevelRendererPlayer.h>
#include <mc/deps/minecraft_renderer/renderer/MeshData.h>
#include <mc/deps/minecraft_renderer/objects/ViewRenderObject.h>
#include <mc/deps/renderer/Camera.h>
#include <mc/world/level/BlockPos.h>
#include <mc/world/level/ChunkBlockPos.h>
#include <mc/world/level/ChunkPos.h>
#include <mc/world/level/Weather.h>
#include <mc/world/level/block/Block.h>
#include <mc/world/level/block/BlockOcclusionType.h>
#include <mc/world/level/block/BlockRenderLayer.h>
#include <mc/world/level/chunk/ChunkViewSource.h>
#include <mc/world/level/chunk/LevelChunk.h>
#include <mc/world/level/dimension/Dimension.h>

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string_view>

namespace vanillart {

namespace {

VanillaRTMod* g_ModInstance = nullptr;
PVOID         g_VehHandle   = nullptr;

void WriteBootTrace(const char* line, bool truncate = false) noexcept {
    wchar_t tempDir[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, tempDir);
    if (len == 0u || len >= MAX_PATH - 32u) {
        return;
    }
    wchar_t logPath[MAX_PATH]{};
    wcsncpy_s(logPath, tempDir, _TRUNCATE);
    wcsncat_s(logPath, L"vanillart_boot.log", _TRUNCATE);

    HANDLE hFile = CreateFileW(
        logPath,
        truncate ? GENERIC_WRITE : FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        truncate ? CREATE_ALWAYS : OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    if (line != nullptr) {
        WriteFile(hFile, line, static_cast<DWORD>(std::strlen(line)), &written, nullptr);
    }
    const char crlf[] = "\r\n";
    WriteFile(hFile, crlf, 2u, &written, nullptr);
    FlushFileBuffers(hFile);
    CloseHandle(hFile);
}

LONG CALLBACK VectoredCrashLogger(PEXCEPTION_POINTERS info) noexcept {
    if (info == nullptr || info->ExceptionRecord == nullptr) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    // Ignore informational/RPC/DbgPrint/SetThreadName exceptions (< 0x80000000)
    if (code < 0x80000000u) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    const void* addr = info->ExceptionRecord->ExceptionAddress;
    HMODULE     hMod = nullptr;
    char        modNameA[MAX_PATH] = "<unknown>";
    uintptr_t   rva                = 0;

    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(addr),
            &hMod
        ) && hMod != nullptr) {
        rva = reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(hMod);
        GetModuleFileNameA(hMod, modNameA, MAX_PATH);
    }

    uintptr_t rip = 0, rsp = 0, rax = 0, rcx = 0, rdx = 0;
    if (info->ContextRecord != nullptr) {
        rip = info->ContextRecord->Rip;
        rsp = info->ContextRecord->Rsp;
        rax = info->ContextRecord->Rax;
        rcx = info->ContextRecord->Rcx;
        rdx = info->ContextRecord->Rdx;
    }

    char buf[640]{};
    std::snprintf(
        buf,
        sizeof(buf),
        "[VanillaRT][VEH] code=0x%08lX addr=%p mod=%s+0x%llX rip=%p rsp=%p rax=%p rcx=%p rdx=%p",
        code,
        addr,
        modNameA,
        static_cast<unsigned long long>(rva),
        reinterpret_cast<void*>(rip),
        reinterpret_cast<void*>(rsp),
        reinterpret_cast<void*>(rax),
        reinterpret_cast<void*>(rcx),
        reinterpret_cast<void*>(rdx)
    );
    WriteBootTrace(buf);
    return EXCEPTION_CONTINUE_SEARCH;
}

int SafeCallLlHook(void* target, void* detour, void** outOriginal, bool suspendThreads, unsigned long* outSehCode) noexcept {
    __try {
        return ll::memory::hook(
            static_cast<ll::memory::FuncPtr>(target),
            static_cast<ll::memory::FuncPtr>(detour),
            reinterpret_cast<ll::memory::FuncPtr*>(outOriginal),
            ll::memory::HookPriority::Low,
            suspendThreads
        );
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outSehCode != nullptr) {
            *outSehCode = GetExceptionCode();
        }
        return -999;
    }
}

int InstallHookAdapter(void* target, void* detour, void** outOriginal, bool suspendThreads) {
    unsigned long sehCode = 0;
    const int rc = SafeCallLlHook(target, detour, outOriginal, suspendThreads, &sehCode);
    char buf[160]{};
    if (sehCode != 0) {
        std::snprintf(buf, sizeof(buf), "[VanillaRT] ll::memory::hook SEH exception 0x%08lX on target=%p", sehCode, target);
    } else {
        std::snprintf(buf, sizeof(buf), "[VanillaRT] ll::memory::hook target=%p rc=%d orig=%p", target, rc, outOriginal ? *outOriginal : nullptr);
    }
    WriteBootTrace(buf);
    return rc;
}

bool RemoveHookAdapter(void* target, void* detour, bool suspendThreads) {
    return ll::memory::unhook(
        static_cast<ll::memory::FuncPtr>(target),
        static_cast<ll::memory::FuncPtr>(detour),
        suspendThreads
    );
}

void LogInfoAdapter(const char* msg) {
    if (msg != nullptr) {
        WriteBootTrace(msg);
    }
}

void LogWarnAdapter(const char* msg) {
    if (msg != nullptr) {
        WriteBootTrace(msg);
    }
}

void LogErrorAdapter(const char* msg) {
    if (msg != nullptr) {
        WriteBootTrace(msg);
    }
}

std::atomic<bool> g_SetupCameraActive{ false };
std::atomic<bool> g_SetupCameraLogged{ false };
std::atomic<bool> g_RenderHookSeen{ false };
std::atomic<bool> g_RenderHookInstalled{ false };
std::atomic<int>  g_RenderCamLogCount{ 0 };

// Camera snapshot captured on the game thread (setupCamera), later matched on the render thread
// against the exact camera position Bedrock stored in the frame's ViewRenderObject.
struct CamEntry {
    float    view[16]{};
    float    proj[16]{};
    float    pos[3]{};
    float    target[3]{};
    float    nearP         = 0.05f;
    float    farP          = 512.0f;
    float    fov           = 1.22173048f;
    float    aspect        = 16.0f / 9.0f;
    bool     depthInverted = false;
    uint64_t seq           = 0u;
};

constexpr size_t     kCamRingSize = 16u;
std::mutex           g_CamRingMutex;
std::array<CamEntry, kCamRingSize> g_CamRing{};
uint64_t             g_CamSeqCounter   = 0u;
uint64_t             g_LastAppliedSeq  = 0u; // render thread only

bool BuildCamEntry(
    const mce::Camera& cam,
    const Vec3*        fallbackPos,
    CamEntry&          out
) noexcept {
    if (cam.viewMatrixStack->stack->empty() || cam.projectionMatrixStack->stack->empty()) {
        return false;
    }

    float view[16]{};
    float proj[16]{};
    const glm::mat4x4& viewMat = *cam.viewMatrixStack->top()._m;
    const glm::mat4x4& projMat = *cam.projectionMatrixStack->top()._m;
    std::memcpy(view, &viewMat[0][0], sizeof(view));
    std::memcpy(proj, &projMat[0][0], sizeof(proj));

    // Reject orthographic/UI/identity matrices so world perspective camera stays clean
    if (std::abs(proj[15]) > 1e-4f || std::abs(proj[11]) < 0.5f ||
        std::abs(proj[0]) < 1e-4f || std::abs(proj[5]) < 1e-4f) {
        return false;
    }

    float camPos[3]{};
    const bool hasViewTrans =
        (std::abs(view[12]) > 1e-4f || std::abs(view[13]) > 1e-4f || std::abs(view[14]) > 1e-4f);
    if (hasViewTrans) {
        // Derive exact world camera position from row-vector view matrix (t * M = 0 => pos = -R * t_col)
        camPos[0] = -(view[0] * view[12] + view[1] * view[13] + view[2] * view[14]);
        camPos[1] = -(view[4] * view[12] + view[5] * view[13] + view[6] * view[14]);
        camPos[2] = -(view[8] * view[12] + view[9] * view[13] + view[10] * view[14]);
        if (!std::isfinite(camPos[0]) || !std::isfinite(camPos[1]) || !std::isfinite(camPos[2])) {
            return false;
        }
    } else {
        // setupCamera provides a rotation-only view matrix; recover world pos and inject translation into view
        const glm::vec3 cpos = *cam.mPosition;
        const bool cposValid =
            std::isfinite(cpos.x) && std::isfinite(cpos.y) && std::isfinite(cpos.z) &&
            (cpos.x * cpos.x + cpos.y * cpos.y + cpos.z * cpos.z) > 1e-4f;
        const bool fallbackValid =
            fallbackPos != nullptr &&
            std::isfinite(fallbackPos->x) && std::isfinite(fallbackPos->y) && std::isfinite(fallbackPos->z) &&
            (fallbackPos->x * fallbackPos->x + fallbackPos->y * fallbackPos->y + fallbackPos->z * fallbackPos->z) > 1e-4f;
        if (cposValid) {
            camPos[0] = cpos.x;
            camPos[1] = cpos.y;
            camPos[2] = cpos.z;
        } else if (fallbackValid) {
            camPos[0] = fallbackPos->x;
            camPos[1] = fallbackPos->y;
            camPos[2] = fallbackPos->z;
        } else {
            return false;
        }
        view[12] = -(camPos[0] * view[0] + camPos[1] * view[4] + camPos[2] * view[8]);
        view[13] = -(camPos[0] * view[1] + camPos[1] * view[5] + camPos[2] * view[9]);
        view[14] = -(camPos[0] * view[2] + camPos[1] * view[6] + camPos[2] * view[10]);
    }

    float nearP  = cam.mZNear;
    float farP   = cam.mZFar;
    float aspect = cam.mAspectRatio;
    float fov    = cam.mFov;

    if (fov > 3.2f) {
        fov *= 0.0174532925f;
    }
    if (nearP <= 0.0f) {
        nearP = 0.05f;
    }
    if (farP <= nearP) {
        farP = 512.0f;
    }
    if (aspect <= 0.0f) {
        aspect = 16.0f / 9.0f;
    }
    if (fov <= 0.0f) {
        fov = 1.22173048f;
    }

    std::memcpy(out.view, view, sizeof(view));
    std::memcpy(out.proj, proj, sizeof(proj));
    out.pos[0]        = camPos[0];
    out.pos[1]        = camPos[1];
    out.pos[2]        = camPos[2];
    out.nearP         = nearP;
    out.farP          = farP;
    out.fov           = fov;
    out.aspect        = aspect;
    out.depthInverted = (proj[14] > 0.0f);
    return true;
}

void ApplyCamEntry(VanillaRTMod* inst, const CamEntry& e) noexcept {
    inst->getRuntime()->UpdateCamera(
        e.view, e.proj, e.pos, e.nearP, e.farP, e.fov, e.aspect, e.depthInverted
    );
}

bool PushCameraToRuntime(
    VanillaRTMod*      inst,
    const mce::Camera& cam,
    const Vec3*        fallbackPos
) noexcept {
    if (inst == nullptr || inst->getRuntime() == nullptr) {
        return false;
    }
    CamEntry e;
    if (!BuildCamEntry(cam, fallbackPos, e)) {
        return false;
    }
    ApplyCamEntry(inst, e);
    return true;
}

void PushEnvironmentToRuntime(VanillaRTMod* inst, Dimension* dim, float partialTick) noexcept {
    if (inst == nullptr || inst->getRuntime() == nullptr || dim == nullptr) {
        return;
    }

    const float timeOfDay = dim->getTimeOfDay(partialTick);
    float       rain      = 0.0f;
    if (Weather* weather = dim->mWeather.get(); weather != nullptr) {
        rain = std::clamp(static_cast<float>(weather->mRainLevel), 0.0f, 1.0f);
    }

    constexpr float kPi      = 3.14159265359f;
    constexpr float kSunTilt = 0.0f * (kPi / 180.0f);
    const float     celAngle = timeOfDay * 2.0f * kPi;
    const float     rawX     = -std::sin(celAngle);
    const float     rawY     = std::cos(celAngle) * std::cos(kSunTilt);
    const float     rawZ     = std::cos(celAngle) * std::sin(kSunTilt);
    const float     invLen   = 1.0f / std::max(std::sqrt(rawX * rawX + rawY * rawY + rawZ * rawZ), 1e-5f);
    const float     sx       = rawX * invLen;
    const float     sy       = rawY * invLen;
    const float     sz       = rawZ * invLen;

    auto lerpf = [](float a, float b, float t) noexcept { return a + (b - a) * t; };
    auto smoothstepf = [](float e0, float e1, float x) noexcept {
        const float u = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
        return u * u * (3.0f - 2.0f * u);
    };

    float sunDir[3]{ sx, sy, sz };
    float sunRad[3]{};
    float skyZen[3]{};
    float skyHor[3]{};

    // Wide, smooth bell-curve twilight easing: night (sy <= -0.18) <-> twilight (~0.02) <-> day (sy >= 0.32)
    const float dayT = smoothstepf(-0.04f, 0.32f, sy);
    const float twiT = smoothstepf(-0.18f, 0.02f, sy) * (1.0f - smoothstepf(0.02f, 0.26f, sy));

    constexpr float kNightZen[3]{ 0.004f, 0.009f, 0.026f };
    constexpr float kNightHor[3]{ 0.012f, 0.022f, 0.052f };
    constexpr float kTwiZen[3]{ 0.055f, 0.095f, 0.240f };
    constexpr float kTwiHor[3]{ 0.620f, 0.260f, 0.130f };
    constexpr float kDayZen[3]{ 0.042f, 0.135f, 0.490f };
    constexpr float kDayHor[3]{ 0.230f, 0.435f, 0.740f };

    for (int i = 0; i < 3; ++i) {
        const float nightToDay = lerpf(kNightZen[i], kDayZen[i], dayT);
        skyZen[i]              = lerpf(nightToDay, kTwiZen[i], twiT);
        const float horBase    = lerpf(kNightHor[i], kDayHor[i], dayT);
        skyHor[i]              = lerpf(horBase, kTwiHor[i], twiT);
    }

    // Both sun and moon ease smoothly to zero at sy = -0.06 so flipping direction has zero visual pop
    if (sy >= -0.06f) {
        const float sunT     = smoothstepf(-0.06f, 0.28f, sy);
        const float riseFade = smoothstepf(-0.06f, 0.10f, sy);
        sunRad[0]            = lerpf(5.6f, 5.5f, sunT) * riseFade;
        sunRad[1]            = lerpf(2.6f, 4.7f, sunT) * riseFade;
        sunRad[2]            = lerpf(1.0f, 3.8f, sunT) * riseFade;
    } else {
        sunDir[0] = -sx;
        sunDir[1] = -sy;
        sunDir[2] = -sz;
        const float moonFade = smoothstepf(-0.06f, -0.20f, sy);
        sunRad[0]            = 0.24f * moonFade;
        sunRad[1]            = 0.31f * moonFade;
        sunRad[2]            = 0.46f * moonFade;
    }

    const float rainAtten = lerpf(1.0f, 0.32f, rain);
    sunRad[0] *= rainAtten;
    sunRad[1] *= rainAtten;
    sunRad[2] *= rainAtten;

    const float zenLum   = 0.2126f * skyZen[0] + 0.7152f * skyZen[1] + 0.0722f * skyZen[2];
    const float horLum   = 0.2126f * skyHor[0] + 0.7152f * skyHor[1] + 0.0722f * skyHor[2];
    const float skyDesat = rain * 0.65f;
    const float skyDark  = lerpf(1.0f, 0.58f, rain);
    for (int i = 0; i < 3; ++i) {
        skyZen[i] = lerpf(skyZen[i], zenLum * 1.05f, skyDesat) * skyDark;
        skyHor[i] = lerpf(skyHor[i], horLum * 0.95f, skyDesat) * skyDark;
    }

    inst->getRuntime()->SetEnvironment(
        sunDir, 0.00465f, sunRad, sy, skyZen, rain, skyHor, timeOfDay
    );
}

LL_TYPE_INSTANCE_HOOK(
    LevelRendererPlayerSetupCameraHook,
    ll::memory::HookPriority::Low,
    LevelRendererPlayer,
    &LevelRendererPlayer::setupCamera,
    void,
    mce::Camera& camera,
    float        a
) {
    origin(camera, a);

    auto* inst = VanillaRTMod::tryGetInstance();
    if (inst == nullptr || inst->getRuntime() == nullptr) {
        return;
    }
    const Vec3 fallback = *this->mCameraPos;
    const Vec3 targetPos = *this->mCameraTargetPos;
    CamEntry   entry;
    if (BuildCamEntry(camera, &fallback, entry)) {
        entry.target[0] = targetPos.x;
        entry.target[1] = targetPos.y;
        entry.target[2] = targetPos.z;
        {
            std::lock_guard<std::mutex> lock(g_CamRingMutex);
            entry.seq                           = ++g_CamSeqCounter;
            g_CamRing[entry.seq % kCamRingSize] = entry;
        }
        // Until the render-thread hook proves it can match frames, drive the camera directly.
        if (!g_RenderHookInstalled.load(std::memory_order_relaxed) &&
            !g_RenderHookSeen.load(std::memory_order_relaxed)) {
            ApplyCamEntry(inst, entry);
        }
        g_SetupCameraActive.store(true, std::memory_order_relaxed);
        PushEnvironmentToRuntime(inst, this->mDimension, a);
        if (!g_SetupCameraLogged.exchange(true)) {
            const glm::vec3 cpos = *camera.mPosition;
            char buf[224]{};
            std::snprintf(
                buf, sizeof(buf),
                "[CAM_SRC] setupCamera active a=%.3f tid=%lu cpos=(%.2f,%.2f,%.2f) mCamPos=(%.2f,%.2f,%.2f)",
                a, static_cast<unsigned long>(GetCurrentThreadId()),
                cpos.x, cpos.y, cpos.z, fallback.x, fallback.y, fallback.z
            );
            inst->getRuntime()->LogCalibrationLine(buf);
        }
    }
}

LL_TYPE_INSTANCE_HOOK(
    LevelRendererCameraPreRenderHook,
    ll::memory::HookPriority::Low,
    LevelRendererCamera,
    &LevelRendererCamera::$preRenderUpdate,
    void,
    ScreenContext&                        screenContext,
    LevelRenderPreRenderUpdateParameters& params
) {
    origin(screenContext, params);

    auto* inst = VanillaRTMod::tryGetInstance();
    if (inst == nullptr || inst->getRuntime() == nullptr) {
        return;
    }

    if (!g_SetupCameraActive.load(std::memory_order_relaxed)) {
        const Vec3 pos = *this->mCameraPos;
        PushCameraToRuntime(inst, *this->mWorldSpaceCamera, &pos);
        PushEnvironmentToRuntime(inst, this->mDimension, 0.0f);
    }
}

// Render-thread hook: Bedrock stores the exact camera position of the frame being rendered in the
// ViewRenderObject. Match it against the ring of game-thread setupCamera snapshots so the lighting
// pass uses the camera matrices that actually produced this frame's depth buffer (no 1-frame lag).
LL_TYPE_INSTANCE_HOOK(
    LevelRendererCameraRenderHook,
    ll::memory::HookPriority::Low,
    LevelRendererCamera,
    &LevelRendererCamera::$render,
    void,
    BaseActorRenderContext& baseEntityRenderContext,
    ViewRenderObject const& renderObj,
    IClientInstance&        ci
) {
    auto* inst = VanillaRTMod::tryGetInstance();
    if (inst != nullptr && inst->getRuntime() != nullptr) {
        const ViewRenderData& vd = *renderObj.mViewData;
        if (!vd.mIsShadowPass) {
            const glm::vec3 p = *vd.mCameraPos;
            const glm::vec3 t = *vd.mCameraTargetPos;

            CamEntry best;
            CamEntry newestEntry;
            float    bestCost = 1e30f;
            uint64_t newest   = 0u;
            {
                std::lock_guard<std::mutex> lock(g_CamRingMutex);
                newest = g_CamSeqCounter;
                for (const CamEntry& e : g_CamRing) {
                    if (e.seq == 0u) {
                        continue;
                    }
                    if (e.seq > newestEntry.seq) {
                        newestEntry = e;
                    }
                    const float dx = e.pos[0] - p.x, dy = e.pos[1] - p.y, dz = e.pos[2] - p.z;
                    const float tx = e.target[0] - t.x, ty = e.target[1] - t.y, tz = e.target[2] - t.z;
                    const float cost = (dx * dx + dy * dy + dz * dz) + 0.25f * (tx * tx + ty * ty + tz * tz);
                    if (cost < bestCost || (cost == bestCost && e.seq > best.seq)) {
                        bestCost = cost;
                        best     = e;
                    }
                }
            }

            // Prefer exact ViewRenderObject match, fall back to newest snapshot so fast flight never stalls mCamera
            const CamEntry& chosen = (best.seq != 0u && bestCost < 4.0f) ? best : newestEntry;
            if (chosen.seq != 0u) {
                if (chosen.seq != g_LastAppliedSeq) {
                    ApplyCamEntry(inst, chosen);
                    g_LastAppliedSeq = chosen.seq;
                }
                g_RenderHookSeen.store(true, std::memory_order_relaxed);
            }

            if (g_RenderCamLogCount.fetch_add(1) < 12) {
                char buf[256]{};
                std::snprintf(
                    buf, sizeof(buf),
                    "[CAM_RENDER] tid=%lu renderPos=(%.3f,%.3f,%.3f) matchedSeq=%llu newestSeq=%llu lag=%lld cost=%.6f",
                    static_cast<unsigned long>(GetCurrentThreadId()),
                    p.x, p.y, p.z,
                    static_cast<unsigned long long>(chosen.seq),
                    static_cast<unsigned long long>(newest),
                    static_cast<long long>(newest) - static_cast<long long>(chosen.seq),
                    bestCost
                );
                inst->getRuntime()->LogCalibrationLine(buf);
            }
        }
    }
    origin(baseEntityRenderContext, renderObj, ci);
}

uint32_t PackNormal24(float nx, float ny, float nz, uint8_t flags) noexcept {
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len > 1e-5f) {
        nx /= len;
        ny /= len;
        nz /= len;
    } else {
        nx = 0.0f;
        ny = 1.0f;
        nz = 0.0f;
    }
    const auto sx = static_cast<int8_t>(std::clamp(std::lround(nx * 127.0f), -127l, 127l));
    const auto sy = static_cast<int8_t>(std::clamp(std::lround(ny * 127.0f), -127l, 127l));
    const auto sz = static_cast<int8_t>(std::clamp(std::lround(nz * 127.0f), -127l, 127l));
    return static_cast<uint32_t>(static_cast<uint8_t>(sx)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(sy)) << 8u) |
           (static_cast<uint32_t>(static_cast<uint8_t>(sz)) << 16u) |
           (static_cast<uint32_t>(flags) << 24u);
}

enum class LayerSliceKind : uint8_t { Opaque = 0, Cutout = 1, Water = 2 };

LayerSliceKind ClassifyLayerIndex(size_t layerIdx) noexcept {
    switch (static_cast<BlockRenderLayer>(layerIdx)) {
    case BlockRenderLayer::RenderlayerDoubleSided:
    case BlockRenderLayer::RenderlayerAlphatestToOpaque:
    case BlockRenderLayer::RenderlayerAlphatest:
    case BlockRenderLayer::RenderlayerSeasonsAlphatestToOpaque:
    case BlockRenderLayer::RenderlayerAlphatestSingleSide:
    case BlockRenderLayer::RenderlayerAlphatestSingleSideToOpaque:
    case BlockRenderLayer::RenderlayerShiftAlphatestToOpaqueInternalOnly:
    case BlockRenderLayer::RenderlayerShiftAlphatestInternalOnly:
    case BlockRenderLayer::RenderlayerShiftAlphatestSingleSideInternalOnly:
    case BlockRenderLayer::RenderlayerShiftAlphatestSingleSideToOpaqueInternalOnly:
        return LayerSliceKind::Cutout;
    case BlockRenderLayer::RenderlayerRayTracedWater:
    case BlockRenderLayer::RenderlayerDeferredWater:
    case BlockRenderLayer::RenderlayerBlend:
        return LayerSliceKind::Water;
    default:
        return LayerSliceKind::Opaque;
    }
}

void EmitVoxelFace(
    std::vector<BridgeChunkVertex>& verts,
    std::vector<uint32_t>&          indices,
    int                             bx,
    int                             by,
    int                             bz,
    int                             faceDir,
    uint8_t                         flags
) {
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

    const uint32_t base = static_cast<uint32_t>(verts.size());
    const uint32_t pnf  = PackNormal24(
        kFaceNorms[faceDir][0], kFaceNorms[faceDir][1], kFaceNorms[faceDir][2], flags
    );

    for (int c = 0; c < 4; ++c) {
        BridgeChunkVertex v{};
        v.position[0]       = static_cast<float>(bx) + kFaceCorners[faceDir][c][0];
        v.position[1]       = static_cast<float>(by) + kFaceCorners[faceDir][c][1];
        v.position[2]       = static_cast<float>(bz) + kFaceCorners[faceDir][c][2];
        v.uv[0]             = kQuadUv[c][0];
        v.uv[1]             = kQuadUv[c][1];
        v.packedNormalFlags = pnf;
        verts.push_back(v);
    }

    indices.push_back(base + 0u);
    indices.push_back(base + 1u);
    indices.push_back(base + 2u);
    indices.push_back(base + 0u);
    indices.push_back(base + 2u);
    indices.push_back(base + 3u);
}

std::atomic<bool> g_ChunkDiagLogged{ false };
std::atomic<bool> g_EmissiveDiagLogged{ false };

uint8_t ClassifyVoxelBlock(const Block& blk) noexcept {
    if (blk.isAir()) {
        return 0u;
    }
    const BlockOcclusionType occ = blk.mCachedComponentData->mOcclusionType;
    if (occ == BlockOcclusionType::IsLiquid) {
        return 3u;
    }
    if (occ == BlockOcclusionType::Leaf) {
        return 2u;
    }
    if (blk.mCachedComponentData->mIsSolid) {
        return 1u;
    }
    return 0u;
}

bool TryBuildEmissiveLight(
    const Block&         blk,
    float                wx,
    float                wy,
    float                wz,
    bool                 isSolidOrLiquid,
    BridgeEmissiveLight& outLight
) noexcept {
    const uint8_t em = std::max(
        blk.getBlockType().getLightEmission(blk).mValue,
        blk.mCachedComponentData->mEmissiveBrightness->mValue
    );
    if (em == 0u) {
        return false;
    }

    const RevoxEmitterSpec spec = LookupRevoxEmitter(blk.getTypeName(), em, isSolidOrLiquid);
    const float            bNorm = std::clamp(spec.brightness / 22.0f, 0.15f, 1.35f);
    const float            scale = 34.0f * bNorm * bNorm;

    outLight.position[0] = wx + 0.50f;
    outLight.position[1] = wy + (spec.smallEmitter ? 0.62f : 0.50f);
    outLight.position[2] = wz + 0.50f;
    outLight.radius      = 4.0f + 13.5f * std::clamp(spec.brightness / 24.0f, 0.15f, 1.25f);
    outLight.radiance[0] = std::pow(spec.srgb[0], 2.2f) * scale;
    outLight.radiance[1] = std::pow(spec.srgb[1], 2.2f) * scale;
    outLight.radiance[2] = std::pow(spec.srgb[2], 2.2f) * scale;
    const bool solidFlag = !spec.smallEmitter && isSolidOrLiquid;
    outLight.blockTypeId =
        static_cast<uint32_t>(blk.getBlockItemId()) | (solidFlag ? 0x80000000u : 0u);
    return true;
}

LL_TYPE_INSTANCE_HOOK(
    RenderChunkBuilderBuildHook,
    ll::memory::HookPriority::Low,
    RenderChunkBuilder,
    &RenderChunkBuilder::build,
    void,
    RenderChunkGeometry&                                     renderChunkGeometry,
    bool                                                     transparentLeaves,
    BakedBlockLightType                                    lightingType,
    bool                                                     forExport,
    mce::framebuilder::FrameLightingModelCapabilities const& lightingModelCapabilities
) {
    origin(renderChunkGeometry, transparentLeaves, lightingType, forExport, lightingModelCapabilities);

    auto* inst = VanillaRTMod::tryGetInstance();
    if (inst == nullptr || inst->getRuntime() == nullptr) {
        return;
    }

    const BlockPos& bp = *renderChunkGeometry.mPosition;
    const int32_t cx   = bp.x >> 4;
    const int32_t cy   = bp.y >> 4;
    const int32_t cz   = bp.z >> 4;

    BridgeSubchunkMesh mesh{};
    mesh.cx        = cx;
    mesh.cy        = cy;
    mesh.cz        = cz;
    mesh.origin[0] = static_cast<float>(bp.x);
    mesh.origin[1] = static_cast<float>(bp.y);
    mesh.origin[2] = static_cast<float>(bp.z);

    // Path A: Check CPU MeshData on builder or its Tessellator
    const mce::MeshData* mData     = this->mMeshData.get();
    size_t               meshVerts = (mData != nullptr) ? mData->mPositions->size() : 0u;
    const mce::MeshData* tData     = &(*this->mTessellator.mMeshData);
    size_t               tessVerts = (tData != nullptr) ? tData->mPositions->size() : 0u;

    const mce::MeshData* srcMesh = nullptr;
    if (mData != nullptr && !mData->mPositions->empty()) {
        srcMesh = mData;
    } else if (tData != nullptr && !tData->mPositions->empty()) {
        srcMesh = tData;
    }

    if (srcMesh != nullptr) {
        const auto& positions = *srcMesh->mPositions;
        const auto& normals   = *srcMesh->mNormals;
        const auto& uvs       = *srcMesh->mTextureUVs[0];
        const auto& indices   = *srcMesh->mIndices;
        const bool  isQuad    = (srcMesh->mMode == mce::PrimitiveMode::QuadList);

        // Determine if vertices are world-space vs subchunk-local
        bool needRebase = false;
        if (!positions.empty()) {
            const glm::vec3& p0 = positions[0];
            if (std::abs(p0.x) > 32.0f || std::abs(p0.y) > 32.0f || std::abs(p0.z) > 32.0f ||
                std::abs(p0.x - mesh.origin[0]) < 24.0f) {
                if (std::abs(mesh.origin[0]) >= 16.0f || std::abs(mesh.origin[1]) >= 16.0f ||
                    std::abs(mesh.origin[2]) >= 16.0f) {
                    needRebase = (p0.x < -1.0f || p0.x > 17.0f || p0.y < -1.0f || p0.y > 17.0f ||
                                  p0.z < -1.0f || p0.z > 17.0f);
                }
            }
        }

        const size_t vertCount = positions.size();
        std::array<std::vector<int32_t>, 3> remaps;
        for (auto& r : remaps) {
            r.assign(vertCount, -1);
        }

        auto appendTriRange = [&](LayerSliceKind kind, size_t startIdx, size_t countIdx, bool useSequential) {
            const size_t kIdx = static_cast<size_t>(kind);
            auto& outV = (kind == LayerSliceKind::Cutout) ? mesh.cutoutVerts
                         : (kind == LayerSliceKind::Water) ? mesh.waterVerts
                                                           : mesh.opaqueVerts;
            auto& outI = (kind == LayerSliceKind::Cutout) ? mesh.cutoutIdx
                         : (kind == LayerSliceKind::Water) ? mesh.waterIdx
                                                           : mesh.opaqueIdx;
            auto& remap = remaps[kIdx];
            const uint8_t vFlags = static_cast<uint8_t>(kind);

            auto pushVert = [&](uint32_t srcVi) -> uint32_t {
                if (srcVi >= vertCount) {
                    return 0u;
                }
                int32_t& slot = remap[srcVi];
                if (slot >= 0) {
                    return static_cast<uint32_t>(slot);
                }
                BridgeChunkVertex bv{};
                const glm::vec3&  p = positions[srcVi];
                bv.position[0] = needRebase ? (p.x - mesh.origin[0]) : p.x;
                bv.position[1] = needRebase ? (p.y - mesh.origin[1]) : p.y;
                bv.position[2] = needRebase ? (p.z - mesh.origin[2]) : p.z;
                if (srcVi < uvs.size()) {
                    bv.uv[0] = uvs[srcVi].x;
                    bv.uv[1] = uvs[srcVi].y;
                }
                if (srcVi < normals.size()) {
                    const glm::vec4& n = normals[srcVi];
                    bv.packedNormalFlags = PackNormal24(n.x, n.y, n.z, vFlags);
                } else {
                    bv.packedNormalFlags = PackNormal24(0.0f, 1.0f, 0.0f, vFlags);
                }
                slot = static_cast<int32_t>(outV.size());
                outV.push_back(bv);
                return static_cast<uint32_t>(slot);
            };

            auto getIndex = [&](size_t pos) -> uint32_t {
                return useSequential ? static_cast<uint32_t>(pos) : indices[pos];
            };

            if (isQuad) {
                for (size_t i = 0; i + 3 < countIdx; i += 4) {
                    const uint32_t a = pushVert(getIndex(startIdx + i + 0));
                    const uint32_t b = pushVert(getIndex(startIdx + i + 1));
                    const uint32_t c = pushVert(getIndex(startIdx + i + 2));
                    const uint32_t d = pushVert(getIndex(startIdx + i + 3));
                    outI.push_back(a); outI.push_back(b); outI.push_back(c);
                    outI.push_back(a); outI.push_back(c); outI.push_back(d);
                }
            } else {
                for (size_t i = 0; i + 2 < countIdx; i += 3) {
                    outI.push_back(pushVert(getIndex(startIdx + i + 0)));
                    outI.push_back(pushVert(getIndex(startIdx + i + 1)));
                    outI.push_back(pushVert(getIndex(startIdx + i + 2)));
                }
            }
        };

        const auto& ranges = *this->mRenderLayerRanges;
        bool anyRangeUsed  = false;
        if (!indices.empty()) {
            for (size_t li = 0; li < ranges.size(); ++li) {
                const int st = ranges[li].mStart;
                const int ct = ranges[li].mCount;
                if (st >= 0 && ct >= 3 && static_cast<size_t>(st + ct) <= indices.size()) {
                    appendTriRange(ClassifyLayerIndex(li), static_cast<size_t>(st), static_cast<size_t>(ct), false);
                    anyRangeUsed = true;
                }
            }
            if (!anyRangeUsed) {
                appendTriRange(LayerSliceKind::Opaque, 0u, indices.size(), false);
            }
        } else if (vertCount >= 3u) {
            appendTriRange(LayerSliceKind::Opaque, 0u, vertCount, true);
        }
    }

    // Path B: Voxel fallback from ChunkViewSource / LevelChunk (active under split-stream pipeline)
    if (mesh.opaqueIdx.empty() && mesh.cutoutIdx.empty() && mesh.waterIdx.empty()) {
        ChunkViewSource* viewSrc = this->mLocalSource.get();
        if (viewSrc != nullptr) {
            std::shared_ptr<LevelChunk> lc = viewSrc->getExistingChunk(ChunkPos{ cx, cz });
            if (lc != nullptr && lc->mMax->y > lc->mMin->y) {
                const int minY = lc->mMin->y;
                const int maxY = lc->mMax->y;
                // cell[x][y][z]: 0=air, 1=opaque, 2=cutout, 3=water
                uint8_t cell[16][16][16]{};

                for (int y = 0; y < 16; ++y) {
                    const int wy = bp.y + y;
                    if (wy < minY || wy >= maxY) {
                        continue;
                    }
                    const ChunkLocalHeight localY{ static_cast<short>(wy - minY) };
                    for (int z = 0; z < 16; ++z) {
                        for (int x = 0; x < 16; ++x) {
                            const ChunkBlockPos cbp{ static_cast<uchar>(x), localY, static_cast<uchar>(z) };
                            const Block& blk = lc->getBlock(cbp);
                            const uint8_t cls = ClassifyVoxelBlock(blk);
                            cell[x][y][z]     = cls;

                            BridgeEmissiveLight light{};
                            if (TryBuildEmissiveLight(
                                    blk,
                                    mesh.origin[0] + static_cast<float>(x),
                                    mesh.origin[1] + static_cast<float>(y),
                                    mesh.origin[2] + static_cast<float>(z),
                                    cls != 0u,
                                    light
                                )) {
                                mesh.emissiveLights.push_back(light);
                            }
                        }
                    }
                }

                std::shared_ptr<LevelChunk> lcPosX = viewSrc->getExistingChunk(ChunkPos{ cx + 1, cz });
                std::shared_ptr<LevelChunk> lcNegX = viewSrc->getExistingChunk(ChunkPos{ cx - 1, cz });
                std::shared_ptr<LevelChunk> lcPosZ = viewSrc->getExistingChunk(ChunkPos{ cx, cz + 1 });
                std::shared_ptr<LevelChunk> lcNegZ = viewSrc->getExistingChunk(ChunkPos{ cx, cz - 1 });

                auto sampleNeighborClass = [&](int nx, int ny, int nz) noexcept -> uint8_t {
                    const LevelChunk* targetLc = lc.get();
                    int               lx       = nx;
                    int               lz       = nz;
                    if (nx < 0) {
                        targetLc = lcNegX.get();
                        lx       = 15;
                    } else if (nx >= 16) {
                        targetLc = lcPosX.get();
                        lx       = 0;
                    } else if (nz < 0) {
                        targetLc = lcNegZ.get();
                        lz       = 15;
                    } else if (nz >= 16) {
                        targetLc = lcPosZ.get();
                        lz       = 0;
                    }
                    if (targetLc == nullptr) {
                        return 0u;
                    }
                    const int nbMinY = targetLc->mMin->y;
                    const int nbMaxY = targetLc->mMax->y;
                    const int wy     = bp.y + ny;
                    if (wy < nbMinY || wy >= nbMaxY) {
                        return 0u;
                    }
                    const ChunkBlockPos cbp{
                        static_cast<uchar>(lx),
                        ChunkLocalHeight{ static_cast<short>(wy - nbMinY) },
                        static_cast<uchar>(lz)
                    };
                    return ClassifyVoxelBlock(targetLc->getBlock(cbp));
                };

                static constexpr int kDx[6] = { 0,  0, 1, -1, 0,  0 };
                static constexpr int kDy[6] = { 1, -1, 0,  0, 0,  0 };
                static constexpr int kDz[6] = { 0,  0, 0,  0, 1, -1 };

                for (int y = 0; y < 16; ++y) {
                    for (int z = 0; z < 16; ++z) {
                        for (int x = 0; x < 16; ++x) {
                            const uint8_t selfType = cell[x][y][z];
                            if (selfType == 0u) {
                                continue;
                            }
                            for (int d = 0; d < 6; ++d) {
                                const int nx = x + kDx[d];
                                const int ny = y + kDy[d];
                                const int nz = z + kDz[d];
                                const uint8_t nb =
                                    (nx >= 0 && nx < 16 && ny >= 0 && ny < 16 && nz >= 0 && nz < 16)
                                        ? cell[nx][ny][nz]
                                        : sampleNeighborClass(nx, ny, nz);
                                // Skip hidden internal faces between same or more-opaque classes
                                if (nb == selfType || (selfType == 3u && nb == 1u) || (selfType == 2u && nb == 1u)) {
                                    continue;
                                }
                                if (selfType == 1u) {
                                    EmitVoxelFace(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, d, 0u);
                                } else if (selfType == 2u) {
                                    EmitVoxelFace(mesh.cutoutVerts, mesh.cutoutIdx, x, y, z, d, 1u);
                                } else if (selfType == 3u) {
                                    EmitVoxelFace(mesh.waterVerts, mesh.waterIdx, x, y, z, d, 2u);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Collect emissive block lights from pointLightCandidates if primary/fallback scan found none
    if (mesh.emissiveLights.empty()) {
        const auto& pts = *renderChunkGeometry.mPointLightCandidates;
        for (const auto& entry : pts) {
            const BlockPos& ep = *entry.pos;
            const Block&    eb = entry.blockInfo;
            BridgeEmissiveLight light{};
            if (TryBuildEmissiveLight(
                    eb,
                    static_cast<float>(ep.x),
                    static_cast<float>(ep.y),
                    static_cast<float>(ep.z),
                    ClassifyVoxelBlock(eb) != 0u,
                    light
                )) {
                mesh.emissiveLights.push_back(light);
            }
        }
    }

    const size_t opqTris = mesh.opaqueIdx.size() / 3u;
    const size_t cutTris = mesh.cutoutIdx.size() / 3u;
    const size_t watTris = mesh.waterIdx.size() / 3u;
    const size_t emCnt   = mesh.emissiveLights.size();

    if (emCnt > 0u && !g_EmissiveDiagLogged.exchange(true)) {
        const auto& l0 = mesh.emissiveLights[0];
        char emBuf[256]{};
        std::snprintf(
            emBuf, sizeof(emBuf),
            "[EMISSIVE] subchunk=(%d,%d,%d) cnt=%zu firstPos=(%.2f,%.2f,%.2f) radius=%.1f rad=(%.2f,%.2f,%.2f)",
            bp.x, bp.y, bp.z, emCnt,
            l0.position[0], l0.position[1], l0.position[2],
            l0.radius, l0.radiance[0], l0.radiance[1], l0.radiance[2]
        );
        inst->getRuntime()->LogCalibrationLine(emBuf);
    }

    if ((opqTris > 0u || cutTris > 0u || watTris > 0u) && !g_ChunkDiagLogged.exchange(true)) {
        char diagBuf[256]{};
        std::snprintf(
            diagBuf, sizeof(diagBuf),
            "[CHUNK_BUILD] pos=(%d,%d,%d) useNew=%d meshVerts=%zu tessVerts=%zu "
            "opaqueTris=%zu cutoutTris=%zu waterTris=%zu emissives=%zu",
            bp.x, bp.y, bp.z, this->mUseNewTessellationPipeline ? 1 : 0,
            meshVerts, tessVerts, opqTris, cutTris, watTris, emCnt
        );
        inst->getRuntime()->LogCalibrationLine(diagBuf);
    }

    if (opqTris == 0u && cutTris == 0u && watTris == 0u && emCnt == 0u) {
        inst->getRuntime()->RemoveSubchunk(cx, cy, cz);
    } else {
        inst->getRuntime()->SubmitSubchunkMesh(std::move(mesh));
    }
}

LL_TYPE_INSTANCE_HOOK(
    RenderChunkGeometryResetHook,
    ll::memory::HookPriority::Low,
    RenderChunkGeometry,
    &RenderChunkGeometry::reset,
    void
) {
    // Do not call RemoveSubchunk on pool slot recycle; rebuilt subchunks replace active BLASes
    // atomically and far subchunks are retired by distance in AccelerationStructureManager.
    origin();
}

} // namespace

VanillaRTMod& VanillaRTMod::initInstance(ll::mod::NativeMod& self) {
    static VanillaRTMod instance(self);
    g_ModInstance = &instance;
    return instance;
}

VanillaRTMod* VanillaRTMod::tryGetInstance() noexcept {
    return g_ModInstance;
}

bool VanillaRTMod::load() {
    WriteBootTrace("[VanillaRT] load() enter");
    auto& logger = getSelf().getLogger();
    WriteBootTrace("[VanillaRT] load() got logger");
    logger.info("VanillaRT: loading (DXR 1.1 + DLSS Ray Reconstruction companion for Arke)");
    WriteBootTrace("[VanillaRT] load() logged banner");

    PlatformServices services{};
    services.installHook = &InstallHookAdapter;
    services.removeHook  = &RemoveHookAdapter;
    services.logInfo     = &LogInfoAdapter;
    services.logWarn     = &LogWarnAdapter;
    services.logError    = &LogErrorAdapter;

    WriteBootTrace("[VanillaRT] load() creating RuntimeBridge");
    mRuntime = std::make_unique<RuntimeBridge>();
    WriteBootTrace("[VanillaRT] load() getting modDir");
    const std::wstring modDir = getSelf().getModDir().wstring();
    WriteBootTrace("[VanillaRT] load() calling RuntimeBridge::Load");
    const auto diag = mRuntime->Load(modDir, services);
    WriteBootTrace("[VanillaRT] load() RuntimeBridge::Load returned");

    if (diag.streamlineInitialized) {
        WriteBootTrace("[VanillaRT] Streamline initialized");
        logger.info("VanillaRT: NVIDIA Streamline initialized (mode: Balanced)");
    } else {
        WriteBootTrace("[VanillaRT] Streamline deferred to render thread");
        logger.info("VanillaRT: NVIDIA Streamline configured (mode: Balanced, lazy-init on first Present)");
    }

    if (diag.hooksInstalled) {
        WriteBootTrace("[VanillaRT] Passive D3D12/DXGI entry hooks installed");
        logger.info("VanillaRT: passive D3D12/DXGI entry hooks installed");
    } else {
        WriteBootTrace("[VanillaRT] Passive D3D12/DXGI hooks deferred");
        logger.warn("VanillaRT: passive D3D12/DXGI hooks deferred until enable()");
    }

    WriteBootTrace("[VanillaRT] load() exit ok");
    return true;
}

bool VanillaRTMod::enable() {
    WriteBootTrace("[VanillaRT] enable() enter");
    auto& logger = getSelf().getLogger();

    const int camHookRc      = LevelRendererCameraPreRenderHook::hook(false);
    const int setupCamHookRc = LevelRendererPlayerSetupCameraHook::hook(false);
    const int renderHookRc   = LevelRendererCameraRenderHook::hook(false);
    g_RenderHookInstalled.store(renderHookRc == 0, std::memory_order_relaxed);
    const int buildHookRc    = RenderChunkBuilderBuildHook::hook(false);
    const int resetHookRc    = RenderChunkGeometryResetHook::hook(false);
    {
        char buf[192]{};
        std::snprintf(
            buf, sizeof(buf),
            "[VanillaRT] Hooks cam=%d setupCam=%d renderCam=%d chunkBuild=%d chunkReset=%d",
            camHookRc, setupCamHookRc, renderHookRc, buildHookRc, resetHookRc
        );
        WriteBootTrace(buf);
    }

    if (mRuntime && mRuntime->Enable()) {
        WriteBootTrace("[VanillaRT] enable() exit ok");
        logger.info("VanillaRT: D3D12 / Arke pipeline hooks active");
        return true;
    }

    WriteBootTrace("[VanillaRT] enable() failed");
    logger.error("VanillaRT: failed to activate D3D12 / Arke pipeline hooks");
    return false;
}

bool VanillaRTMod::disable() {
    WriteBootTrace("[VanillaRT] disable() enter");
    auto& logger = getSelf().getLogger();
    logger.info("VanillaRT: disabling hooks and releasing D3D12/Streamline resources");

    RenderChunkGeometryResetHook::unhook(false);
    RenderChunkBuilderBuildHook::unhook(false);
    LevelRendererCameraRenderHook::unhook(false);
    LevelRendererPlayerSetupCameraHook::unhook(false);
    LevelRendererCameraPreRenderHook::unhook(false);

    if (mRuntime) {
        mRuntime->Disable();
    }

    if (g_VehHandle != nullptr) {
        RemoveVectoredExceptionHandler(g_VehHandle);
        g_VehHandle = nullptr;
    }

    WriteBootTrace("[VanillaRT] disable() exit");
    return true;
}

} // namespace vanillart

extern "C" LL_SHARED_EXPORT bool ll_mod_load(ll::mod::NativeMod& self) {
    vanillart::WriteBootTrace("[VanillaRT] ll_mod_load() enter (v19)", true);
    if (vanillart::g_VehHandle == nullptr) {
        vanillart::g_VehHandle = AddVectoredExceptionHandler(1, &vanillart::VectoredCrashLogger);
    }
    auto& mod = vanillart::VanillaRTMod::initInstance(self);
    ::ll::mod::bindToMod(mod, self);
    return mod.load();
}
