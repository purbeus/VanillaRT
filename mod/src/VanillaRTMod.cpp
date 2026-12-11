#include "EmissivePalette.h"
#include "core/LogDir.h"
#include "VanillaRTMod.h"
#include "core/BiomeAtmosphere.h"
#include "core/CloudShapeStore.h"
#include "core/IBedrockWorldAdapter.h"
#include "core/SettingsStore.h"

#define LL_MEMORY_OPERATORS
#include <ll/api/memory/Hook.h>
#include <ll/api/memory/MemoryOperators.h>
#include <ll/api/mod/RegisterHelper.h>
#include <mc/client/player/LocalPlayer.h>
#include <mc/client/renderer/Tessellator.h>
#include <mc/client/renderer/chunks/BlockQueueEntry.h>
#include <mc/client/renderer/chunks/RenderChunkBuilder.h>
#include <mc/client/renderer/chunks/RenderChunkGeometry.h>
#include <mc/client/renderer/game/LevelRendererCamera.h>
#include <mc/client/renderer/game/LevelRendererPlayer.h>
#include <mc/deps/input/MouseDevice.h>
#include <mc/deps/minecraft_renderer/objects/ViewRenderObject.h>
#include <mc/deps/minecraft_renderer/renderer/MeshData.h>
#include <mc/deps/nbt/CompoundTagVariant.h>
#include <mc/deps/renderer/Camera.h>
#include <mc/world/actor/Actor.h>
#include <mc/world/level/BlockPos.h>
#include <mc/world/level/BlockSource.h>
#include <mc/world/level/ILevel.h>
#include <mc/world/level/ChunkBlockPos.h>
#include <mc/world/level/ChunkPos.h>
#include <mc/world/level/Weather.h>
#include <mc/world/level/biome/Biome.h>
#include <mc/world/level/block/Block.h>
#include <mc/world/level/block/BlockOcclusionType.h>
#include <mc/world/level/block/BlockRenderLayer.h>
#include <mc/world/level/block/BlockType.h>
#include <mc/world/level/chunk/ChunkSource.h>
#include <mc/world/level/chunk/ChunkViewSource.h>
#include <mc/world/level/chunk/LevelChunk.h>
#include <mc/world/level/dimension/Dimension.h>
#include <mc/world/phys/AABB.h>

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace vanillart {

namespace {

VanillaRTMod* g_ModInstance = nullptr;
PVOID         g_VehHandle   = nullptr;

void WriteBootTrace(const char* line, bool truncate = false) noexcept {
    wchar_t tempDir[MAX_PATH]{};
    const DWORD len = vanillart::core::GetLogDirW(MAX_PATH, tempDir);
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

struct CamEntry {
    float    view[16]{};
    float    proj[16]{};
    float    pos[3]{};
    float    target[3]{};
    float    nearP         = 0.05f;
    float    farP          = 512.0f;
    float    fov           = 1.22173048f;
    float    aspect        = 16.0f / 9.0f;
    float    partialTick   = 0.0f;
    bool     depthInverted = false;
    uint64_t seq           = 0u;
};

constexpr size_t                   kCamRingSize = 16u;
std::mutex                         g_CamRingMutex;
std::array<CamEntry, kCamRingSize> g_CamRing{};
uint64_t                           g_CamSeqCounter  = 0u;
uint64_t                           g_LastAppliedSeq = 0u;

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

    if (std::abs(proj[15]) > 1e-4f || std::abs(proj[11]) < 0.5f ||
        std::abs(proj[0]) < 1e-4f || std::abs(proj[5]) < 1e-4f) {
        return false;
    }

    float camPos[3]{};
    const bool hasViewTrans =
        (std::abs(view[12]) > 1e-4f || std::abs(view[13]) > 1e-4f || std::abs(view[14]) > 1e-4f);
    if (hasViewTrans) {
        camPos[0] = -(view[0] * view[12] + view[1] * view[13] + view[2] * view[14]);
        camPos[1] = -(view[4] * view[12] + view[5] * view[13] + view[6] * view[14]);
        camPos[2] = -(view[8] * view[12] + view[9] * view[13] + view[10] * view[14]);
        if (!std::isfinite(camPos[0]) || !std::isfinite(camPos[1]) || !std::isfinite(camPos[2])) {
            return false;
        }
    } else {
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

static int DetectEyeMedium(const BlockSource& bs, const BlockPos& eyeBp) {
    const std::string_view layer0 = bs.getBlock(eyeBp).getTypeName();
    const std::string_view liq    = bs.getLiquidBlock(eyeBp).getTypeName();
    const std::string_view extra  = bs.getExtraBlock(eyeBp).getTypeName();

    if (layer0.find("lava") != std::string_view::npos ||
        liq.find("lava")    != std::string_view::npos ||
        extra.find("lava")  != std::string_view::npos) {
        return 2;
    }
    if (layer0.find("water") != std::string_view::npos ||
        liq.find("water")    != std::string_view::npos ||
        extra.find("water")  != std::string_view::npos) {
        return 1;
    }
    // Inherently submerged Bedrock blocks (never dry-placed; coral/sea_pickle excluded since they can sit on land)
    if (layer0.find("seagrass")      != std::string_view::npos ||
        layer0.find("kelp")          != std::string_view::npos ||
        layer0.find("bubble_column") != std::string_view::npos) {
        return 1;
    }
    return 0;
}

void PushEnvironmentToRuntime(VanillaRTMod* inst, Dimension* dim, float partialTick, const float* camPosOpt = nullptr) noexcept {
    if (inst == nullptr || inst->getRuntime() == nullptr || dim == nullptr) {
        return;
    }

    const float timeOfDay = dim->getTimeOfDay(partialTick);
    float       rain      = 0.0f;
    float       thunder   = 0.0f;
    if (Weather* weather = dim->mWeather.get(); weather != nullptr) {
        rain    = std::clamp(static_cast<float>(weather->mRainLevel), 0.0f, 1.0f);
        thunder = std::clamp(static_cast<float>(weather->mLightningLevel), 0.0f, 1.0f);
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

    const float dayT = smoothstepf(-0.04f, 0.32f, sy);
    const float twiT = smoothstepf(-0.18f, 0.02f, sy) * (1.0f - smoothstepf(0.02f, 0.26f, sy));

    constexpr float kNightZen[3]{ 0.0010f, 0.0028f, 0.0155f };
    constexpr float kNightHor[3]{ 0.0085f, 0.0185f, 0.0480f };
    constexpr float kTwiZen[3]{ 0.036f, 0.032f, 0.300f };
    constexpr float kTwiHor[3]{ 1.420f, 0.440f, 0.140f };
    constexpr float kDayZen[3]{ 0.012f, 0.068f, 0.540f };
    constexpr float kDayHor[3]{ 0.220f, 0.500f, 0.960f };

    for (int i = 0; i < 3; ++i) {
        const float nightToDay = lerpf(kNightZen[i], kDayZen[i], dayT);
        skyZen[i]              = lerpf(nightToDay, kTwiZen[i], twiT);
        const float horBase    = lerpf(kNightHor[i], kDayHor[i], dayT);
        skyHor[i]              = lerpf(horBase, kTwiHor[i], twiT);
    }

    if (sy >= -0.06f) {
        const float sunT     = smoothstepf(-0.06f, 0.28f, sy);
        const float riseFade = smoothstepf(-0.06f, 0.10f, sy);
        sunRad[0]            = lerpf(5.2f, 5.1f, sunT) * riseFade;
        sunRad[1]            = lerpf(2.4f, 4.25f, sunT) * riseFade;
        sunRad[2]            = lerpf(0.95f, 3.25f, sunT) * riseFade;
    } else {
        sunDir[0] = -sx;
        sunDir[1] = -sy;
        sunDir[2] = -sz;
        const float moonFade = smoothstepf(-0.06f, -0.20f, sy);
        sunRad[0]            = 0.09f * moonFade;
        sunRad[1]            = 0.11f * moonFade;
        sunRad[2]            = 0.18f * moonFade;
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

    const int dimId = static_cast<int>(dim->getDimensionId());
    float envSunEl = sy;
    if (dimId == 1 || dimId == 2) {
        // WO-021 / w23: Nether & The End have zero Overworld sun/moon directional light or shadows.
        sunRad[0] = sunRad[1] = sunRad[2] = 0.0f;
        envSunEl  = 0.0f;
    }
    if (dimId == 2) {
        // w23: Dark, moody End sky irradiance constants so End terrain/pillars stay brooding between flashes.
        skyZen[0] = 0.008f; skyZen[1] = 0.003f; skyZen[2] = 0.018f;
        skyHor[0] = 0.028f; skyHor[1] = 0.010f; skyHor[2] = 0.055f;
    }
    std::string_view biomeName{};
    if (camPosOpt != nullptr) {
        const BlockSource& bs = dim->getBlockSourceFromMainChunkSource();
        const BlockPos bp{
            static_cast<int>(std::floor(camPosOpt[0])),
            static_cast<int>(std::clamp(std::floor(camPosOpt[1]), -64.0f, 319.0f)),
            static_cast<int>(std::floor(camPosOpt[2]))
        };
        const Biome& biome = bs.getBiome(bp);
        biomeName = biome.mHash->getString();
    }
    auto& biomeStore = core::BiomeArchetypeStore::Instance();
    auto& cloudStore = core::CloudShapeStore::Instance();
    const core::VanillaRTSettings snapSettings = core::SettingsStore::Instance().Snapshot();
    const int previewIdx      = snapSettings.biomePreviewOverride;
    const int cloudPreviewIdx = snapSettings.cloudPreviewOverride;
    const int profileCount    = biomeStore.Count();
    core::BiomeAtmosphereProfile target = (previewIdx >= 0 && previewIdx < profileCount)
        ? biomeStore.GetProfile(previewIdx)
        : biomeStore.ResolveProfile(biomeName, dimId);
    core::SettingsStore::Instance().SetBiomeTelemetry(biomeName, dimId, rain, thunder);

    const bool usingCloudPreview = (cloudPreviewIdx >= 0);
    const core::CloudShapePreset targetCloud = usingCloudPreview
        ? cloudStore.GetClamped(cloudPreviewIdx)
        : cloudStore.GetClamped(target.cloudNoiseType);
    if (usingCloudPreview) {
        target.cloudCoverage      = targetCloud.coverage;
        target.cloudThickness     = targetCloud.thickness;
        target.cloudAltitude      = targetCloud.altitude;
        target.cloudUpperCoverage = targetCloud.upperCoverage;
        target.cloudTint[0]       = targetCloud.cloudTint[0];
        target.cloudTint[1]       = targetCloud.cloudTint[1];
        target.cloudTint[2]       = targetCloud.cloudTint[2];
    }

    // Modulate by rain & thunder
    const float storm = std::max(rain, thunder * 0.85f);
    target.cloudCoverage      = std::clamp(lerpf(target.cloudCoverage, 0.90f, storm), 0.0f, 0.95f);
    target.cloudUpperCoverage = std::clamp(lerpf(target.cloudUpperCoverage, 0.45f, storm), 0.0f, 0.65f);
    const float skyWeatherMul = lerpf(1.0f, 0.70f, storm);
    for (int i = 0; i < 3; ++i) {
        target.skyZenithTint[i]  *= skyWeatherMul;
        target.skyHorizonTint[i] *= skyWeatherMul;
        target.cloudTint[i]      *= lerpf(1.0f, 0.62f, storm);
    }
    target.fogDensityScale   = std::clamp(target.fogDensityScale * lerpf(1.0f, 1.45f, rain), 0.4f, 3.0f);
    target.groundMistDensity = std::clamp(target.groundMistDensity * lerpf(1.0f, 1.35f, rain), 0.0f, 2.5f);

    float targetScaleXZ = 1.0f, targetWispy = 0.0f;
    core::GetCloudNoiseScaleAndWispy(usingCloudPreview ? cloudPreviewIdx : target.cloudNoiseType, targetScaleXZ, targetWispy);

    static core::BiomeAtmosphereProfile sBlended{};
    static core::CloudShapePreset       sBlendedCloud{};
    static float    sCloudScaleXZ    = 1.0f;
    static float    sCloudWispy      = 0.0f;
    static float    sCloudWindPhase  = 0.0f;
    static bool     sAtmosInit       = false;
    static int      sPrevDim         = -999;
    static int      sPrevPreview     = -1;
    static int      sPrevCloudPrev   = -1;
    static uint64_t sPrevBiomeVer    = 0ull;
    static uint64_t sPrevCloudVer    = 0ull;
    static float    sPrevPos[3]{ 0.0f, 0.0f, 0.0f };
    static LARGE_INTEGER sPrevQpc{}, sFreqQpc{};
    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);
    if (sFreqQpc.QuadPart == 0) QueryPerformanceFrequency(&sFreqQpc);
    float dt = 0.016f;
    if (sPrevQpc.QuadPart > 0 && sFreqQpc.QuadPart > 0) {
        dt = std::clamp(static_cast<float>(static_cast<double>(nowQpc.QuadPart - sPrevQpc.QuadPart) / static_cast<double>(sFreqQpc.QuadPart)), 0.001f, 0.25f);
    }
    sPrevQpc = nowQpc;

    const uint64_t curBiomeVer = biomeStore.Version();
    const uint64_t curCloudVer = cloudStore.Version();
    bool snap = !sAtmosInit || (dimId != sPrevDim) || (previewIdx != sPrevPreview) || (curBiomeVer != sPrevBiomeVer);
    bool snapCloud = snap || (cloudPreviewIdx != sPrevCloudPrev) || (curCloudVer != sPrevCloudVer);
    sPrevPreview   = previewIdx;
    sPrevCloudPrev = cloudPreviewIdx;
    sPrevBiomeVer  = curBiomeVer;
    sPrevCloudVer  = curCloudVer;
    if (camPosOpt != nullptr && sAtmosInit) {
        const float dx = camPosOpt[0] - sPrevPos[0];
        const float dy = camPosOpt[1] - sPrevPos[1];
        const float dz = camPosOpt[2] - sPrevPos[2];
        if ((dx * dx + dy * dy + dz * dz) > (64.0f * 64.0f)) {
            snap = true;
            snapCloud = true;
        }
    }
    sPrevDim = dimId;
    if (camPosOpt != nullptr) {
        sPrevPos[0] = camPosOpt[0]; sPrevPos[1] = camPosOpt[1]; sPrevPos[2] = camPosOpt[2];
    }

    const float alpha = snap ? 1.0f : (1.0f - std::exp(-dt / 2.5f));
    const float alphaCloud = snapCloud ? 1.0f : (usingCloudPreview ? (1.0f - std::exp(-dt / 0.15f)) : alpha);
    sAtmosInit = true;
    for (int i = 0; i < 3; ++i) {
        sBlended.skyZenithTint[i]  = lerpf(sBlended.skyZenithTint[i],  target.skyZenithTint[i],  alpha);
        sBlended.skyHorizonTint[i] = lerpf(sBlended.skyHorizonTint[i], target.skyHorizonTint[i], alpha);
        sBlended.cloudTint[i]      = lerpf(sBlended.cloudTint[i],      target.cloudTint[i],      alphaCloud);
        sBlended.fogColor[i]       = lerpf(sBlended.fogColor[i],       target.fogColor[i],       alpha);
        sBlended.waterTint[i]      = lerpf(sBlended.waterTint[i],      target.waterTint[i],      alpha);
        sBlended.ambientTint[i]    = lerpf(sBlended.ambientTint[i],    target.ambientTint[i],    alpha);
    }
    sBlended.ambientFloor       = lerpf(sBlended.ambientFloor,       target.ambientFloor,       alpha);
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; i < 3; ++i) {
            sBlended.todKeyframes[k].skyTint[i] = lerpf(sBlended.todKeyframes[k].skyTint[i], target.todKeyframes[k].skyTint[i], alpha);
            sBlended.todKeyframes[k].fogTint[i] = lerpf(sBlended.todKeyframes[k].fogTint[i], target.todKeyframes[k].fogTint[i], alpha);
            sBlended.todKeyframes[k].sunTint[i] = lerpf(sBlended.todKeyframes[k].sunTint[i], target.todKeyframes[k].sunTint[i], alpha);
        }
        sBlended.todKeyframes[k].fogDensityMult   = lerpf(sBlended.todKeyframes[k].fogDensityMult,   target.todKeyframes[k].fogDensityMult,   alpha);
        sBlended.todKeyframes[k].sunIntensityMult = lerpf(sBlended.todKeyframes[k].sunIntensityMult, target.todKeyframes[k].sunIntensityMult, alpha);
    }
    sBlended.cloudCoverage      = lerpf(sBlended.cloudCoverage,      target.cloudCoverage,      alphaCloud);
    sBlended.cloudThickness     = lerpf(sBlended.cloudThickness,     target.cloudThickness,     alphaCloud);
    sBlended.cloudAltitude      = lerpf(sBlended.cloudAltitude,      target.cloudAltitude,      alphaCloud);
    sBlended.cloudUpperCoverage = lerpf(sBlended.cloudUpperCoverage, target.cloudUpperCoverage, alphaCloud);
    sBlended.fogDensityScale    = lerpf(sBlended.fogDensityScale,    target.fogDensityScale,    alpha);
    sBlended.groundMistDensity  = lerpf(sBlended.groundMistDensity,  target.groundMistDensity,  alpha);
    sBlended.groundMistHeight   = lerpf(sBlended.groundMistHeight,   target.groundMistHeight,   alpha);
    sBlended.waterClarityScale  = lerpf(sBlended.waterClarityScale,  target.waterClarityScale,  alpha);
    sBlended.colorGradeTemp     = lerpf(sBlended.colorGradeTemp,     target.colorGradeTemp,     alpha);
    sBlended.colorGradeSat      = lerpf(sBlended.colorGradeSat,      target.colorGradeSat,      alpha);
    sCloudScaleXZ               = lerpf(sCloudScaleXZ,               targetScaleXZ,             alphaCloud);
    sCloudWispy                 = lerpf(sCloudWispy,                 targetWispy,               alphaCloud);
    inst->getRuntime()->SetCloudNoiseParams(sCloudScaleXZ, sCloudWispy);

    sBlendedCloud.macroCumulusWeight  = lerpf(sBlendedCloud.macroCumulusWeight,  targetCloud.macroCumulusWeight,  alphaCloud);
    sBlendedCloud.midClumpWeight      = lerpf(sBlendedCloud.midClumpWeight,      targetCloud.midClumpWeight,      alphaCloud);
    sBlendedCloud.fineBreakupWeight   = lerpf(sBlendedCloud.fineBreakupWeight,   targetCloud.fineBreakupWeight,   alphaCloud);
    sBlendedCloud.streakAnisotropy    = lerpf(sBlendedCloud.streakAnisotropy,    targetCloud.streakAnisotropy,    alphaCloud);
    sBlendedCloud.verticalTaper       = lerpf(sBlendedCloud.verticalTaper,       targetCloud.verticalTaper,       alphaCloud);
    sBlendedCloud.edgeBevel           = lerpf(sBlendedCloud.edgeBevel,           targetCloud.edgeBevel,           alphaCloud);
    sBlendedCloud.selfShadowDepth     = lerpf(sBlendedCloud.selfShadowDepth,     targetCloud.selfShadowDepth,     alphaCloud);
    sBlendedCloud.silverLiningSss     = lerpf(sBlendedCloud.silverLiningSss,     targetCloud.silverLiningSss,     alphaCloud);
    sBlendedCloud.upperAltitudeOffset = lerpf(sBlendedCloud.upperAltitudeOffset, targetCloud.upperAltitudeOffset, alphaCloud);
    sBlendedCloud.upperThickness      = lerpf(sBlendedCloud.upperThickness,      targetCloud.upperThickness,      alphaCloud);
    sBlendedCloud.upperStreakWeight   = lerpf(sBlendedCloud.upperStreakWeight,   targetCloud.upperStreakWeight,   alphaCloud);
    sBlendedCloud.upperOpacity        = lerpf(sBlendedCloud.upperOpacity,        targetCloud.upperOpacity,        alphaCloud);
    sBlendedCloud.frontContrast       = lerpf(sBlendedCloud.frontContrast,       targetCloud.frontContrast,       alphaCloud);
    sBlendedCloud.windSpeed           = lerpf(sBlendedCloud.windSpeed,           targetCloud.windSpeed,           alphaCloud);

    const float dtWind = std::clamp(dt, 0.0f, 0.1f);
    sCloudWindPhase = std::fmod(sCloudWindPhase + dtWind * sBlendedCloud.windSpeed * 0.45f, 4096.0f);
    if (sCloudWindPhase < 0.0f) sCloudWindPhase += 4096.0f;

    const float cloudShape16[16] = {
        sBlendedCloud.macroCumulusWeight, sBlendedCloud.midClumpWeight, sBlendedCloud.fineBreakupWeight, sBlendedCloud.streakAnisotropy,
        sBlendedCloud.verticalTaper,      sBlendedCloud.edgeBevel,      sBlendedCloud.selfShadowDepth,   sBlendedCloud.silverLiningSss,
        sBlendedCloud.upperAltitudeOffset,sBlendedCloud.upperThickness, sBlendedCloud.upperStreakWeight, sBlendedCloud.upperOpacity,
        sCloudWindPhase,                  sBlendedCloud.frontContrast,  snapSettings.cloudHorizonFade,   0.0f
    };
    inst->getRuntime()->SetCloudShape(cloudShape16);

    // WO-021: Smooth 4-phase Time-of-Day Keyframe Interpolation (Overworld only)
    float effZenithTint[3]{ sBlended.skyZenithTint[0], sBlended.skyZenithTint[1], sBlended.skyZenithTint[2] };
    float effHorizonTint[3]{ sBlended.skyHorizonTint[0], sBlended.skyHorizonTint[1], sBlended.skyHorizonTint[2] };
    float effFogColor[3]{ sBlended.fogColor[0], sBlended.fogColor[1], sBlended.fogColor[2] };
    float effFogDens = sBlended.fogDensityScale;
    if (dimId == 0 && snapSettings.enableTodBiomeKeyframes) {
        const float wNoon     = smoothstepf(0.10f, 0.65f, sy);
        const float wMidnight = smoothstepf(-0.10f, -0.65f, sy);
        const float twiBand   = std::max(0.0f, 1.0f - wNoon - wMidnight);
        const float dawnFrac  = smoothstepf(-0.20f, 0.20f, rawX);
        const float w[4]      = { twiBand * dawnFrac, wNoon, twiBand * (1.0f - dawnFrac), wMidnight };
        float skyM[3]{}, fogM[3]{}, sunM[3]{};
        float fogDM = 0.0f, sunIM = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const auto& kf = sBlended.todKeyframes[k];
            for (int i = 0; i < 3; ++i) {
                skyM[i] += kf.skyTint[i] * w[k];
                fogM[i] += kf.fogTint[i] * w[k];
                sunM[i] += kf.sunTint[i] * w[k];
            }
            fogDM += kf.fogDensityMult * w[k];
            sunIM += kf.sunIntensityMult * w[k];
        }
        for (int i = 0; i < 3; ++i) {
            effZenithTint[i]  *= skyM[i];
            effHorizonTint[i] *= skyM[i];
            effFogColor[i]    *= fogM[i];
            sunRad[i]         *= sunM[i] * sunIM;
        }
        effFogDens = std::clamp(effFogDens * fogDM, 0.1f, 3.5f);
    }

    inst->getRuntime()->SetEnvironment(
        sunDir, 0.00465f, sunRad, envSunEl, skyZen, rain, skyHor, timeOfDay
    );

    const float packed28[28] = {
        effZenithTint[0],           effZenithTint[1],           effZenithTint[2],           rain,
        effHorizonTint[0],          effHorizonTint[1],          effHorizonTint[2],          static_cast<float>(dimId),
        sBlended.cloudCoverage,     sBlended.cloudThickness,    sBlended.cloudAltitude,     sBlended.cloudUpperCoverage,
        sBlended.cloudTint[0],      sBlended.cloudTint[1],      sBlended.cloudTint[2],      thunder,
        effFogColor[0],             effFogColor[1],             effFogColor[2],             effFogDens,
        sBlended.waterTint[0],      sBlended.waterTint[1],      sBlended.waterTint[2],      sBlended.waterClarityScale,
        sBlended.groundMistDensity, sBlended.groundMistHeight,  sBlended.colorGradeTemp,    sBlended.colorGradeSat
    };
    inst->getRuntime()->SetBiomeAtmosphere(packed28);

    // WO-021: End Light Flash State Machine (dimId == 2 only)
    static float    sFlashCooldownSec = 6.0f;
    static float    sFlashElapsedSec  = 0.0f;
    static bool     sFlashActive      = false;
    static float    sFlashDir[3]      = { 0.0f, 1.0f, 0.0f };
    static uint32_t sFlashRng         = 0x9E3779B9u;
    auto nextFlashRand = [&]() noexcept -> float {
        sFlashRng ^= sFlashRng << 13u;
        sFlashRng ^= sFlashRng >> 17u;
        sFlashRng ^= sFlashRng << 5u;
        return static_cast<float>(sFlashRng & 0x00FFFFFFu) * (1.0f / 16777216.0f);
    };
    const bool manualTrigger = core::SettingsStore::Instance().ConsumeEndFlashRequest() || snapSettings.triggerEndFlashNow;
    float flashIntensity = 0.0f;
    float skyBurstGlow   = 0.0f;
    if (dimId == 2 && snapSettings.enableEndLightFlash) {
        if (manualTrigger || (!sFlashActive && (sFlashCooldownSec -= dt) <= 0.0f)) {
            sFlashActive     = true;
            sFlashElapsedSec = 0.0f;
            sFlashCooldownSec = 14.0f + nextFlashRand() * 14.0f;
            const float az   = nextFlashRand() * (2.0f * kPi);
            const float el   = (24.0f + nextFlashRand() * 38.0f) * (kPi / 180.0f);
            const float cosE = std::cos(el);
            sFlashDir[0] = std::cos(az) * cosE;
            sFlashDir[1] = std::sin(el);
            sFlashDir[2] = std::sin(az) * cosE;
        }
        if (sFlashActive) {
            const float t = sFlashElapsedSec;
            if (t < 0.10f) {
                const float r = smoothstepf(0.0f, 0.10f, t);
                flashIntensity = r;
                skyBurstGlow   = r;
            } else if (t < 0.42f) {
                const float u = t - 0.10f;
                const float p = 1.0f - 0.18f * std::sin(u * 28.0f) * std::exp(-u * 4.0f);
                flashIntensity = p;
                skyBurstGlow   = p;
            } else if (t < 2.40f) {
                const float u = t - 0.42f;
                flashIntensity = std::exp(-u * 2.4f);
                skyBurstGlow   = std::exp(-u * 1.5f);
            } else {
                sFlashActive = false;
            }
            sFlashElapsedSec += dt;
        }
    } else {
        sFlashActive = false;
    }
    const float vvEnv12[12] = {
        sFlashDir[0], sFlashDir[1], sFlashDir[2], flashIntensity * 2.40f,
        0.72f, 0.16f, 1.00f, skyBurstGlow,
        sBlended.ambientTint[0], sBlended.ambientTint[1], sBlended.ambientTint[2], sBlended.ambientFloor
    };
    const int64_t worldTicks = static_cast<int64_t>(dim->mLevel.getTime());
    const int     moonPhase  = static_cast<int>(((worldTicks / 24000ll) % 8ll + 8ll) % 8ll);
    inst->getRuntime()->SetMoonPhaseNorm(static_cast<float>(moonPhase) / 8.0f);
    inst->getRuntime()->SetVibrantVisualsEnv(vvEnv12);
}

// -----------------------------------------------------------------------------
// Phase A & B: Voxel Geometry, NBT State Decoder & Full-Column World Streamer
// -----------------------------------------------------------------------------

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

struct SubBox {
    float x0, y0, z0;
    float x1, y1, z1;
};

void EmitVoxelBox(
    std::vector<BridgeChunkVertex>& verts,
    std::vector<uint32_t>&          indices,
    int                             bx,
    int                             by,
    int                             bz,
    float                           x0,
    float                           y0,
    float                           z0,
    float                           x1,
    float                           y1,
    float                           z1,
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

    const float fx0 = static_cast<float>(bx) + x0;
    const float fy0 = static_cast<float>(by) + y0;
    const float fz0 = static_cast<float>(bz) + z0;
    const float fx1 = static_cast<float>(bx) + x1;
    const float fy1 = static_cast<float>(by) + y1;
    const float fz1 = static_cast<float>(bz) + z1;

    for (int d = 0; d < 6; ++d) {
        const uint32_t base = static_cast<uint32_t>(verts.size());
        const uint32_t pnf  = PackNormal24(
            kFaceNorms[d][0], kFaceNorms[d][1], kFaceNorms[d][2], flags
        );
        for (int c = 0; c < 4; ++c) {
            BridgeChunkVertex v{};
            v.position[0]       = (kFaceCorners[d][c][0] > 0.5f) ? fx1 : fx0;
            v.position[1]       = (kFaceCorners[d][c][1] > 0.5f) ? fy1 : fy0;
            v.position[2]       = (kFaceCorners[d][c][2] > 0.5f) ? fz1 : fz0;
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
}

template <typename TagT>
int ExtractNbtInt(const TagT& t, int fallback) noexcept {
    if constexpr (requires { static_cast<int>(t); }) {
        return static_cast<int>(t);
    } else if constexpr (requires { static_cast<int>(t.data); }) {
        return static_cast<int>(t.data);
    } else if constexpr (requires { static_cast<int>(*t.data); }) {
        return static_cast<int>(*t.data);
    } else {
        return fallback;
    }
}

template <typename TagT>
std::string_view ExtractNbtStr(const TagT& t) noexcept {
    if constexpr (std::is_convertible_v<const TagT&, std::string_view>) {
        return static_cast<std::string_view>(t);
    } else if constexpr (requires { std::string_view(t.data); }) {
        return std::string_view(t.data);
    } else if constexpr (requires { std::string_view(*t.data); }) {
        return std::string_view(*t.data);
    } else {
        return {};
    }
}

int GetStateInt(const CompoundTag* states, std::string_view key, int fallback) noexcept {
    if (states == nullptr || !states->contains(key)) {
        return fallback;
    }
    const CompoundTagVariant& var = (*states)[key];
    switch (static_cast<unsigned int>(var.index())) {
    case 1u: return ExtractNbtInt(var.get<ByteTag>(), fallback);
    case 2u: return ExtractNbtInt(var.get<ShortTag>(), fallback);
    case 3u: return ExtractNbtInt(var.get<IntTag>(), fallback);
    default: return fallback;
    }
}

std::string_view GetStateStr(const CompoundTag* states, std::string_view key) noexcept {
    if (states == nullptr || !states->contains(key)) {
        return {};
    }
    const CompoundTagVariant& var = (*states)[key];
    if (static_cast<unsigned int>(var.index()) == 8u) {
        return ExtractNbtStr(var.get<StringTag>());
    }
    return {};
}

const CompoundTag* GetBlockStatesTag(const Block& blk) noexcept {
    const CompoundTag& ser = *blk.mSerializationId;
    if (!ser.contains("states")) {
        return nullptr;
    }
    const CompoundTagVariant& sv = ser["states"];
    if (static_cast<unsigned int>(sv.index()) == 10u) {
        return &sv.get<CompoundTag>();
    }
    return nullptr;
}

bool HasWindowedDoorPattern(std::string_view name) noexcept {
    if (name.find("spruce") != std::string_view::npos ||
        name.find("birch") != std::string_view::npos ||
        name.find("dark_oak") != std::string_view::npos ||
        name.find("crimson") != std::string_view::npos ||
        name.find("warped") != std::string_view::npos) {
        return false;
    }
    return true;
}

void AppendBoxesForThinPanel(std::vector<SubBox>& out, const SubBox& panel, bool windowed) {
    const float dx = panel.x1 - panel.x0;
    const float dy = panel.y1 - panel.y0;
    const float dz = panel.z1 - panel.z0;
    if (dx <= 0.02f || dy <= 0.02f || dz <= 0.02f) {
        return;
    }
    if (!windowed) {
        out.push_back(panel);
        return;
    }

    auto lerpf = [](float a, float b, float t) noexcept { return a + (b - a) * t; };
    static constexpr float kRects[6][4] = {
        { 0.0f,    0.0f,    0.1875f, 1.0f    }, // left stile
        { 0.8125f, 0.0f,    1.0f,    1.0f    }, // right stile
        { 0.1875f, 0.0f,    0.8125f, 0.1875f }, // bottom rail
        { 0.1875f, 0.8125f, 0.8125f, 1.0f    }, // top rail
        { 0.4375f, 0.1875f, 0.5625f, 0.8125f }, // center mullion
        { 0.1875f, 0.4375f, 0.8125f, 0.5625f }, // center muntin
    };

    if (dx <= dy && dx <= dz && dx <= 0.32f) {
        for (const auto& r : kRects) {
            out.push_back(SubBox{
                panel.x0, lerpf(panel.y0, panel.y1, r[1]), lerpf(panel.z0, panel.z1, r[0]),
                panel.x1, lerpf(panel.y0, panel.y1, r[3]), lerpf(panel.z0, panel.z1, r[2])
            });
        }
    } else if (dz <= dx && dz <= dy && dz <= 0.32f) {
        for (const auto& r : kRects) {
            out.push_back(SubBox{
                lerpf(panel.x0, panel.x1, r[0]), lerpf(panel.y0, panel.y1, r[1]), panel.z0,
                lerpf(panel.x0, panel.x1, r[2]), lerpf(panel.y0, panel.y1, r[3]), panel.z1
            });
        }
    } else if (dy <= dx && dy <= dz && dy <= 0.32f) {
        for (const auto& r : kRects) {
            out.push_back(SubBox{
                lerpf(panel.x0, panel.x1, r[0]), panel.y0, lerpf(panel.z0, panel.z1, r[1]),
                lerpf(panel.x0, panel.x1, r[2]), panel.y1, lerpf(panel.z0, panel.z1, r[3])
            });
        }
    } else {
        out.push_back(panel);
    }
}

bool ExtractLocalAABB(const AABB& raw, int wx, int wy, int wz, SubBox& out) noexcept {
    float x0 = raw.min.x, y0 = raw.min.y, z0 = raw.min.z;
    float x1 = raw.max.x, y1 = raw.max.y, z1 = raw.max.z;
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(z0) ||
        !std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(z1)) {
        return false;
    }
    if (x0 < -0.01f || x1 > 1.01f || y0 < -0.01f || y1 > 1.01f || z0 < -0.01f || z1 > 1.01f) {
        x0 -= static_cast<float>(wx);
        x1 -= static_cast<float>(wx);
        y0 -= static_cast<float>(wy);
        y1 -= static_cast<float>(wy);
        z0 -= static_cast<float>(wz);
        z1 -= static_cast<float>(wz);
    }
    x0 = std::clamp(x0, 0.0f, 1.0f);
    y0 = std::clamp(y0, 0.0f, 1.0f);
    z0 = std::clamp(z0, 0.0f, 1.0f);
    x1 = std::clamp(x1, 0.0f, 1.0f);
    y1 = std::clamp(y1, 0.0f, 1.0f);
    z1 = std::clamp(z1, 0.0f, 1.0f);
    if ((x1 - x0) <= 0.02f || (y1 - y0) <= 0.02f || (z1 - z0) <= 0.02f) {
        return false;
    }
    out = SubBox{ x0, y0, z0, x1, y1, z1 };
    return true;
}

enum class CachedShapeKind : uint8_t {
    Empty        = 0,
    Fence        = 1,
    Wall         = 2,
    SubBoxes     = 3,
    Door         = 4,
    ThinConnect  = 5, // iron_bars, copper_bars (all variants), glass_pane
    BrewingStand = 6, // opaque base + emissive blaze rod (matId=17)
    Chest        = 7, // inset 14/16 chest body that connects cleanly across double-chest halves
    Stairs       = 8, // neighbor-aware exact Bedrock StairBlock::addAABBs (inner/outer corners + seam seal)
};

struct CachedBlockShape {
    CachedShapeKind     kind = CachedShapeKind::Empty;
    std::vector<SubBox> boxes;
};

std::mutex                                          g_ShapeCacheMutex;
std::unordered_map<const Block*, CachedBlockShape>  g_ShapeCache;

const CachedBlockShape& GetOrBuildBlockShape(const Block& blk) {
    {
        std::lock_guard<std::mutex> lock(g_ShapeCacheMutex);
        auto it = g_ShapeCache.find(&blk);
        if (it != g_ShapeCache.end()) {
            return it->second;
        }
    }

    CachedBlockShape shape{};
    const std::string_view name   = blk.getTypeName();
    const CompoundTag*     states = GetBlockStatesTag(blk);

    if (name.find("fence_gate") != std::string_view::npos) {
        shape.kind = CachedShapeKind::SubBoxes;
        int dir = -1;
        const std::string_view card = GetStateStr(states, "minecraft:cardinal_direction");
        if      (card == "south") dir = 0;
        else if (card == "west")  dir = 1;
        else if (card == "north") dir = 2;
        else if (card == "east")  dir = 3;
        else                      dir = GetStateInt(states, "direction", 0) & 3;

        const bool  open   = GetStateInt(states, "open_bit", 0) != 0;
        const bool  inWall = GetStateInt(states, "in_wall_bit", 0) != 0;
        const float yOff   = inWall ? -0.1875f : 0.0f;
        auto pushGateBox = [&](float x0, float y0, float z0, float x1, float y1, float z1) {
            const float cy0 = std::clamp(y0 + yOff, 0.0f, 1.0f);
            const float cy1 = std::clamp(y1 + yOff, 0.0f, 1.0f);
            if (cy1 > cy0 + 1e-4f) {
                shape.boxes.push_back(SubBox{ x0, cy0, z0, x1, cy1, z1 });
            }
        };

        const bool alongX = (dir == 0 || dir == 2);
        if (alongX) {
            // Fixed side posts
            pushGateBox(0.0f,   0.3125f, 0.4375f, 0.125f, 1.0f, 0.5625f);
            pushGateBox(0.875f, 0.3125f, 0.4375f, 1.0f,   1.0f, 0.5625f);
            if (!open) {
                // Closed bars
                pushGateBox(0.125f, 0.375f,  0.4375f, 0.875f, 0.5625f, 0.5625f);
                pushGateBox(0.125f, 0.750f,  0.4375f, 0.875f, 0.9375f, 0.5625f);
                pushGateBox(0.375f, 0.5625f, 0.4375f, 0.625f, 0.750f,  0.5625f);
            } else if (dir == 0) {
                // Swung open toward +Z (south), central passage [0.125..0.875] completely clear
                pushGateBox(0.0f,   0.375f,  0.5625f, 0.125f, 0.5625f, 0.9375f);
                pushGateBox(0.0f,   0.750f,  0.5625f, 0.125f, 0.9375f, 0.9375f);
                pushGateBox(0.0f,   0.5625f, 0.8125f, 0.125f, 0.750f,  0.9375f);
                pushGateBox(0.875f, 0.375f,  0.5625f, 1.0f,   0.5625f, 0.9375f);
                pushGateBox(0.875f, 0.750f,  0.5625f, 1.0f,   0.9375f, 0.9375f);
                pushGateBox(0.875f, 0.5625f, 0.8125f, 1.0f,   0.750f,  0.9375f);
            } else {
                // Swung open toward -Z (north)
                pushGateBox(0.0f,   0.375f,  0.0625f, 0.125f, 0.5625f, 0.4375f);
                pushGateBox(0.0f,   0.750f,  0.0625f, 0.125f, 0.9375f, 0.4375f);
                pushGateBox(0.0f,   0.5625f, 0.0625f, 0.125f, 0.750f,  0.1875f);
                pushGateBox(0.875f, 0.375f,  0.0625f, 1.0f,   0.5625f, 0.4375f);
                pushGateBox(0.875f, 0.750f,  0.0625f, 1.0f,   0.9375f, 0.4375f);
                pushGateBox(0.875f, 0.5625f, 0.0625f, 1.0f,   0.750f,  0.1875f);
            }
        } else {
            // Fixed side posts (along Z)
            pushGateBox(0.4375f, 0.3125f, 0.0f,   0.5625f, 1.0f, 0.125f);
            pushGateBox(0.4375f, 0.3125f, 0.875f, 0.5625f, 1.0f, 1.0f);
            if (!open) {
                pushGateBox(0.4375f, 0.375f,  0.125f, 0.5625f, 0.5625f, 0.875f);
                pushGateBox(0.4375f, 0.750f,  0.125f, 0.5625f, 0.9375f, 0.875f);
                pushGateBox(0.4375f, 0.5625f, 0.375f, 0.5625f, 0.750f,  0.625f);
            } else if (dir == 1) {
                // Swung open toward -X (west)
                pushGateBox(0.0625f, 0.375f,  0.0f,   0.4375f, 0.5625f, 0.125f);
                pushGateBox(0.0625f, 0.750f,  0.0f,   0.4375f, 0.9375f, 0.125f);
                pushGateBox(0.0625f, 0.5625f, 0.0f,   0.1875f, 0.750f,  0.125f);
                pushGateBox(0.0625f, 0.375f,  0.875f, 0.4375f, 0.5625f, 1.0f);
                pushGateBox(0.0625f, 0.750f,  0.875f, 0.4375f, 0.9375f, 1.0f);
                pushGateBox(0.0625f, 0.5625f, 0.875f, 0.1875f, 0.750f,  1.0f);
            } else {
                // Swung open toward +X (east)
                pushGateBox(0.5625f, 0.375f,  0.0f,   0.9375f, 0.5625f, 0.125f);
                pushGateBox(0.5625f, 0.750f,  0.0f,   0.9375f, 0.9375f, 0.125f);
                pushGateBox(0.8125f, 0.5625f, 0.0f,   0.9375f, 0.750f,  0.125f);
                pushGateBox(0.5625f, 0.375f,  0.875f, 0.9375f, 0.5625f, 1.0f);
                pushGateBox(0.5625f, 0.750f,  0.875f, 0.9375f, 0.9375f, 1.0f);
                pushGateBox(0.8125f, 0.5625f, 0.875f, 0.9375f, 0.750f,  1.0f);
            }
        }
    } else if (name.find("fence") != std::string_view::npos) {
        shape.kind = CachedShapeKind::Fence;
    } else if (name.find("trapdoor") != std::string_view::npos) {
        AABB   buf{};
        SubBox panel{};
        bool   gotPanel = ExtractLocalAABB(blk.getBlockType().getVisualShape(blk, buf), 0, 0, 0, panel);
        if (!gotPanel) {
            constexpr float t = 0.1875f;
            int dir = -1;
            const std::string_view card = GetStateStr(states, "minecraft:cardinal_direction");
            if      (card == "east")  dir = 0;
            else if (card == "west")  dir = 1;
            else if (card == "south") dir = 2;
            else if (card == "north") dir = 3;
            else                      dir = GetStateInt(states, "direction", 0) & 3;
            const bool      open     = GetStateInt(states, "open_bit", 0) != 0;
            const bool      upsideDn = GetStateInt(states, "upside_down_bit", 0) != 0;
            if (!open) {
                panel = upsideDn ? SubBox{ 0.0f, 1.0f - t, 0.0f, 1.0f, 1.0f, 1.0f }
                                 : SubBox{ 0.0f, 0.0f,     0.0f, 1.0f, t,    1.0f };
            } else {
                switch (dir) {
                case 0: panel = SubBox{ 0.0f,     0.0f, 0.0f,     t,    1.0f, 1.0f }; break;
                case 1: panel = SubBox{ 1.0f - t, 0.0f, 0.0f,     1.0f, 1.0f, 1.0f }; break;
                case 2: panel = SubBox{ 0.0f,     0.0f, 0.0f,     1.0f, 1.0f, t    }; break;
                default:panel = SubBox{ 0.0f,     0.0f, 1.0f - t, 1.0f, 1.0f, 1.0f }; break;
                }
            }
            gotPanel = true;
        }
        if (gotPanel) {
            shape.kind = CachedShapeKind::SubBoxes;
            AppendBoxesForThinPanel(shape.boxes, panel, HasWindowedDoorPattern(name));
        }
    } else if (name.find("door") != std::string_view::npos) {
        shape.kind = CachedShapeKind::Door;
    } else if (name.find("stairs") != std::string_view::npos) {
        // World-space StairBlock::addAABBs resolves straight, inner-corner & outer-corner geometry;
        // store straight-stair boxes as fallback only when blockSrc is unavailable.
        shape.kind          = CachedShapeKind::Stairs;
        const bool upsideDn = GetStateInt(states, "upside_down_bit", 0) != 0;
        const int  wdir     = GetStateInt(states, "weirdo_direction", 0) & 3;
        if (upsideDn) {
            shape.boxes.push_back(SubBox{ 0.0f, 0.5f, 0.0f, 1.0f, 1.0f, 1.0f });
        } else {
            shape.boxes.push_back(SubBox{ 0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 1.0f });
        }
        const float sy0 = upsideDn ? 0.0f : 0.5f;
        const float sy1 = upsideDn ? 0.5f : 1.0f;
        switch (wdir) {
        case 0: shape.boxes.push_back(SubBox{ 0.5f, sy0, 0.0f, 1.0f, sy1, 1.0f }); break;
        case 1: shape.boxes.push_back(SubBox{ 0.0f, sy0, 0.0f, 0.5f, sy1, 1.0f }); break;
        case 2: shape.boxes.push_back(SubBox{ 0.0f, sy0, 0.5f, 1.0f, sy1, 1.0f }); break;
        default:shape.boxes.push_back(SubBox{ 0.0f, sy0, 0.0f, 1.0f, sy1, 0.5f }); break;
        }
    } else if ((name.find("slab") != std::string_view::npos && name.find("double_") == std::string_view::npos) ||
               blk.mCachedComponentData->mOcclusionType == BlockOcclusionType::HalfSlab) {
        shape.kind = CachedShapeKind::SubBoxes;
        AABB   buf{};
        SubBox slabBox{};
        if (ExtractLocalAABB(blk.getBlockType().getVisualShape(blk, buf), 0, 0, 0, slabBox)) {
            shape.boxes.push_back(slabBox);
        } else {
            const std::string_view vhalf = GetStateStr(states, "minecraft:vertical_half");
            const bool isTop = (vhalf == "top") || (GetStateInt(states, "top_slot_bit", 0) != 0);
            shape.boxes.push_back(isTop ? SubBox{ 0.0f, 0.5f, 0.0f, 1.0f, 1.0f, 1.0f }
                                        : SubBox{ 0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 1.0f });
        }
    } else if (name.find("_wall") != std::string_view::npos &&
               name.find("sign") == std::string_view::npos &&
               name.find("torch") == std::string_view::npos &&
               name.find("banner") == std::string_view::npos &&
               name.find("fan") == std::string_view::npos) {
        shape.kind = CachedShapeKind::Wall;
    } else if (name.find("_bars") != std::string_view::npos ||
               name.find("glass_pane") != std::string_view::npos) {
        shape.kind = CachedShapeKind::ThinConnect;
    } else if (name.find("brewing_stand") != std::string_view::npos) {
        shape.kind = CachedShapeKind::BrewingStand;
    } else if (name.find("chest") != std::string_view::npos) {
        // Explicit slightly-inset chest shape so rendered 14/16 chests NEVER bury inside Bedrock's oversized 0.025..0.975 AABB
        shape.kind = CachedShapeKind::Chest;
    } else if (name.find("copper_grate") != std::string_view::npos) {
        // Hollow 4-bar skylight/floor grate perimeter so grates cast crisp patterned shadows
        shape.kind = CachedShapeKind::SubBoxes;
        constexpr float t = 0.125f;
        shape.boxes.push_back(SubBox{ 0.0f, 0.0f, 0.0f, 1.0f, t, t });
        shape.boxes.push_back(SubBox{ 0.0f, 0.0f, 1.0f - t, 1.0f, t, 1.0f });
        shape.boxes.push_back(SubBox{ 0.0f, 1.0f - t, 0.0f, 1.0f, 1.0f, t });
        shape.boxes.push_back(SubBox{ 0.0f, 1.0f - t, 1.0f - t, 1.0f, 1.0f, 1.0f });
        shape.boxes.push_back(SubBox{ 0.0f, 0.0f, 0.0f, t, 1.0f, t });
        shape.boxes.push_back(SubBox{ 1.0f - t, 0.0f, 0.0f, 1.0f, 1.0f, t });
        shape.boxes.push_back(SubBox{ 0.0f, 0.0f, 1.0f - t, t, 1.0f, 1.0f });
        shape.boxes.push_back(SubBox{ 1.0f - t, 0.0f, 1.0f - t, 1.0f, 1.0f, 1.0f });
    } else if (name.find("lightning_rod") != std::string_view::npos) {
        shape.kind = CachedShapeKind::SubBoxes;
        const int fd = GetStateInt(states, "facing_direction", 1);
        if (fd == 0 || fd == 1) {
            shape.boxes.push_back(SubBox{ 0.4375f, 0.0f, 0.4375f, 0.5625f, 1.0f, 0.5625f });
            shape.boxes.push_back(fd == 1
                ? SubBox{ 0.375f, 0.75f, 0.375f, 0.625f, 1.0f, 0.625f }
                : SubBox{ 0.375f, 0.0f,  0.375f, 0.625f, 0.25f, 0.625f });
        } else if (fd == 2 || fd == 3) {
            shape.boxes.push_back(SubBox{ 0.4375f, 0.4375f, 0.0f, 0.5625f, 0.5625f, 1.0f });
            shape.boxes.push_back(fd == 3
                ? SubBox{ 0.375f, 0.375f, 0.75f, 0.625f, 0.625f, 1.0f }
                : SubBox{ 0.375f, 0.375f, 0.0f,  0.625f, 0.625f, 0.25f });
        } else {
            shape.boxes.push_back(SubBox{ 0.0f, 0.4375f, 0.4375f, 1.0f, 0.5625f, 0.5625f });
            shape.boxes.push_back(fd == 5
                ? SubBox{ 0.75f, 0.375f, 0.375f, 1.0f,  0.625f, 0.625f }
                : SubBox{ 0.0f,  0.375f, 0.375f, 0.25f, 0.625f, 0.625f });
        }
    } else if (name.find("chain") != std::string_view::npos) {
        shape.kind = CachedShapeKind::SubBoxes;
        const std::string_view ax = GetStateStr(states, "pillar_axis");
        if (ax == "x") {
            shape.boxes.push_back(SubBox{ 0.0f, 0.40625f, 0.40625f, 1.0f, 0.59375f, 0.59375f });
        } else if (ax == "z") {
            shape.boxes.push_back(SubBox{ 0.40625f, 0.40625f, 0.0f, 0.59375f, 0.59375f, 1.0f });
        } else {
            shape.boxes.push_back(SubBox{ 0.40625f, 0.0f, 0.40625f, 0.59375f, 1.0f, 0.59375f });
        }
    } else if (name.find("ladder") != std::string_view::npos) {
        shape.kind = CachedShapeKind::SubBoxes;
        const int fd = GetStateInt(states, "facing_direction", 2);
        constexpr float t = 0.125f;
        if (fd == 2)      shape.boxes.push_back(SubBox{ 0.0625f, 0.0f, 1.0f - t, 0.9375f, 1.0f, 1.0f });
        else if (fd == 3) shape.boxes.push_back(SubBox{ 0.0625f, 0.0f, 0.0f,     0.9375f, 1.0f, t });
        else if (fd == 4) shape.boxes.push_back(SubBox{ 1.0f - t, 0.0f, 0.0625f, 1.0f,    1.0f, 0.9375f });
        else              shape.boxes.push_back(SubBox{ 0.0f,     0.0f, 0.0625f, t,       1.0f, 0.9375f });
    } else if (name.find("carpet") != std::string_view::npos) {
        // Carpets (all 16 wool dyes + moss_carpet): always emit 1/16 opaque box so they bounce dye GI
        shape.kind = CachedShapeKind::SubBoxes;
        shape.boxes.push_back(SubBox{ 0.0f, 0.0f, 0.0f, 1.0f, 0.0625f, 1.0f });
    } else if (name.find("snow_layer") != std::string_view::npos ||
               name.find("top_snow") != std::string_view::npos) {
        shape.kind = CachedShapeKind::SubBoxes;
        const int h = std::clamp(GetStateInt(states, "height", 0), 0, 7);
        shape.boxes.push_back(SubBox{ 0.0f, 0.0f, 0.0f, 1.0f, static_cast<float>(h + 1) * 0.125f, 1.0f });
    } else if (name.find("enchanting_table") != std::string_view::npos) {
        shape.kind = CachedShapeKind::SubBoxes;
        shape.boxes.push_back(SubBox{ 0.0f, 0.0f, 0.0f, 1.0f, 0.75f, 1.0f });
    } else if ((std::max(blk.getBlockType().getLightEmission(blk).mValue,
                         blk.mCachedComponentData->mEmissiveBrightness->mValue) == 0u) &&
               name.find("glass") == std::string_view::npos &&
               name.find("air") == std::string_view::npos &&
               name.find("rail") == std::string_view::npos &&
               name.find("redstone_wire") == std::string_view::npos &&
               name.find("tripwire") == std::string_view::npos &&
               name.find("web") == std::string_view::npos &&
               name.find("vine") == std::string_view::npos &&
               name.find("lichen") == std::string_view::npos &&
               name.find("portal") == std::string_view::npos &&
               name.find("fire") == std::string_view::npos &&
               name.find("torch") == std::string_view::npos &&
               name.find("button") == std::string_view::npos &&
               name.find("barrier") == std::string_view::npos &&
               name.find("structure_void") == std::string_view::npos &&
               name.find("light_block") == std::string_view::npos &&
               name.find("invisible") == std::string_view::npos &&
               name.find("leaf_litter") == std::string_view::npos &&
               name.find("pink_petals") == std::string_view::npos &&
               name.find("wildflowers") == std::string_view::npos) {
        // Auto-mesh ANY non-emissive partial block from Bedrock's visual AABB
        // (chests, anvils, cauldrons, hoppers, lecterns, beds, bells, carpets, pots, heads, levers, signs, etc.)
        AABB buf{};
        const AABB& sh = blk.getBlockType().getVisualShape(blk, buf);
        const float x0 = std::clamp(sh.min.x, 0.0f, 1.0f);
        const float y0 = std::clamp(sh.min.y, 0.0f, 1.0f);
        const float z0 = std::clamp(sh.min.z, 0.0f, 1.0f);
        const float x1 = std::clamp(sh.max.x, 0.0f, 1.0f);
        const float y1 = std::clamp(sh.max.y, 0.0f, 1.0f);
        const float z1 = std::clamp(sh.max.z, 0.0f, 1.0f);
        if ((x1 - x0) > 0.02f && (y1 - y0) > 0.02f && (z1 - z0) > 0.02f) {
            shape.kind = CachedShapeKind::SubBoxes;
            shape.boxes.push_back(SubBox{ x0, y0, z0, x1, y1, z1 });
        }
    }

    std::lock_guard<std::mutex> lock(g_ShapeCacheMutex);
    auto [it, inserted] = g_ShapeCache.emplace(&blk, std::move(shape));
    (void)inserted;
    return it->second;
}

bool CanFenceOrWallConnect(const Block& blk, uint8_t cls) noexcept {
    if (cls == 1u) {
        return true;
    }
    const std::string_view name = blk.getTypeName();
    return name.find("fence") != std::string_view::npos ||
           (name.find("_wall") != std::string_view::npos &&
            name.find("sign") == std::string_view::npos &&
            name.find("torch") == std::string_view::npos);
}

uint8_t ResolveBlockEmissionFallback(std::string_view name) noexcept {
    if (name.find("unlit_") != std::string_view::npos) return 0u;
    if (name.find("with_berries") != std::string_view::npos) return 14u;
    if (name.find("sea_lantern") != std::string_view::npos ||
        name.find("glowstone") != std::string_view::npos ||
        name.find("froglight") != std::string_view::npos ||
        name.find("shroomlight") != std::string_view::npos ||
        name.find("lantern") != std::string_view::npos ||
        name.find("end_rod") != std::string_view::npos ||
        name.find("beacon") != std::string_view::npos ||
        name.find("conduit") != std::string_view::npos ||
        name.find("lava") != std::string_view::npos ||
        name.find("jack_o_lantern") != std::string_view::npos) {
        return 15u;
    }
    if (name.find("soul_torch") != std::string_view::npos ||
        name.find("soul_campfire") != std::string_view::npos) {
        return 10u;
    }
    if (name.find("redstone_torch") != std::string_view::npos) {
        return 7u;
    }
    if (name.find("torch") != std::string_view::npos ||
        name.find("campfire") != std::string_view::npos) {
        return 14u;
    }
    if (name.find("magma") != std::string_view::npos) {
        return 3u;
    }
    return 0u;
}

bool IsCrossFoliageCutout(std::string_view name) noexcept {
    return name.find("tallgrass") != std::string_view::npos ||
           name.find("tall_grass") != std::string_view::npos ||
           name.find("short_grass") != std::string_view::npos ||
           name.find("double_plant") != std::string_view::npos ||
           name == "minecraft:grass" ||
           name.find("fern") != std::string_view::npos ||
           name.find("deadbush") != std::string_view::npos ||
           name.find("dead_bush") != std::string_view::npos ||
           name.find("reeds") != std::string_view::npos ||
           name.find("sugar_cane") != std::string_view::npos ||
           name.find("bamboo") != std::string_view::npos ||
           name.find("sweet_berry_bush") != std::string_view::npos ||
           name.find("sapling") != std::string_view::npos ||
           name.find("flower") != std::string_view::npos ||
           name.find("dandelion") != std::string_view::npos ||
           name.find("poppy") != std::string_view::npos ||
           name.find("tulip") != std::string_view::npos ||
           name.find("daisy") != std::string_view::npos ||
           name.find("cornflower") != std::string_view::npos ||
           name.find("lily_of_the_valley") != std::string_view::npos ||
           name.find("orchid") != std::string_view::npos ||
           name.find("allium") != std::string_view::npos ||
           name.find("azure_bluet") != std::string_view::npos ||
           name.find("sunflower") != std::string_view::npos ||
           name.find("lilac") != std::string_view::npos ||
           name.find("rose_bush") != std::string_view::npos ||
           name.find("peony") != std::string_view::npos ||
           name.find("wheat") != std::string_view::npos ||
           name.find("carrots") != std::string_view::npos ||
           name.find("potatoes") != std::string_view::npos ||
           name.find("beetroot") != std::string_view::npos ||
           name.find("seagrass") != std::string_view::npos ||
           name.find("kelp") != std::string_view::npos ||
           name.find("red_flower") != std::string_view::npos ||
           name.find("yellow_flower") != std::string_view::npos ||
           name.find("dry_grass") != std::string_view::npos;
}


uint8_t ResolveDyeColorMaterialId(std::string_view s) noexcept {
    if (s.empty()) return 0u;
    if (s.find("light_gray") != std::string_view::npos || s.find("silver") != std::string_view::npos) return 27u;
    if (s.find("light_blue") != std::string_view::npos) return 37u;
    if (s.find("white")      != std::string_view::npos) return 26u;
    if (s.find("gray")       != std::string_view::npos) return 28u;
    if (s.find("black")      != std::string_view::npos) return 29u;
    if (s.find("brown")      != std::string_view::npos) return 30u;
    if (s.find("red")        != std::string_view::npos) return 31u;
    if (s.find("orange")     != std::string_view::npos) return 32u;
    if (s.find("yellow")     != std::string_view::npos) return 33u;
    if (s.find("lime")       != std::string_view::npos) return 34u;
    if (s.find("green")      != std::string_view::npos) return 35u;
    if (s.find("cyan")       != std::string_view::npos) return 36u;
    if (s.find("blue")       != std::string_view::npos) return 38u;
    if (s.find("purple")     != std::string_view::npos) return 39u;
    if (s.find("magenta")    != std::string_view::npos) return 40u;
    if (s.find("pink")       != std::string_view::npos) return 41u;
    return 0u;
}

uint8_t ResolveOpaqueMaterialId(std::string_view name, int faceDir, const CompoundTag* states = nullptr) noexcept {
    // 1. Emissive families (preserve 15..20 for texel_trace / composite emissive bounce)
    if (name.find("sea_lantern") != std::string_view::npos ||
        name.find("end_rod") != std::string_view::npos ||
        name.find("beacon") != std::string_view::npos) return 15u;
    if (name.find("soul_") != std::string_view::npos) return 18u;
    if (name.find("lava") != std::string_view::npos || name.find("magma") != std::string_view::npos ||
        name.find("brewing") != std::string_view::npos || name.find("shroomlight") != std::string_view::npos) return 17u;
    if (name.find("portal") != std::string_view::npos || name.find("crying_obsidian") != std::string_view::npos ||
        name.find("respawn_anchor") != std::string_view::npos) return 19u;
    if (name.find("redstone_block") != std::string_view::npos || name.find("redstone_torch") != std::string_view::npos ||
        name.find("redstone_lamp") != std::string_view::npos) return 20u;
    if (name.find("glowstone") != std::string_view::npos || name.find("lantern") != std::string_view::npos ||
        name.find("lamp") != std::string_view::npos || name.find("froglight") != std::string_view::npos) return 16u;

    // 2. Moss / grass / dirt / leaves (check moss_carpet before carpet, cherry_leaves before leaves)
    if (name.find("moss_carpet") != std::string_view::npos || name.find("moss_block") != std::string_view::npos) return 3u;
    if (name.find("grass_block") != std::string_view::npos) return (faceDir == 0) ? 3u : 4u;
    if (name.find("leaves") != std::string_view::npos || name.find("azalea") != std::string_view::npos) {
        if (name.find("cherry") != std::string_view::npos) return 44u;
        if (name.find("pale_oak") != std::string_view::npos) return 45u;
        if (name.find("mangrove") != std::string_view::npos) return 46u;
        if (name.find("spruce") != std::string_view::npos || name.find("dark_oak") != std::string_view::npos) return 42u;
        if (name.find("birch") != std::string_view::npos) return 43u;
        const std::string_view oldLeaf = GetStateStr(states, "old_leaf_type");
        const std::string_view newLeaf = GetStateStr(states, "new_leaf_type");
        if (oldLeaf == "spruce" || newLeaf == "dark_oak") return 42u;
        if (oldLeaf == "birch") return 43u;
        return 1u;
    }

    // 3. Dyed block families (flattened names + Bedrock unflattened "color" state)
    const bool isDyedFamily =
        name.find("wool") != std::string_view::npos ||
        name.find("carpet") != std::string_view::npos ||
        name.find("concrete") != std::string_view::npos ||
        name.find("terracotta") != std::string_view::npos ||
        name.find("stained_glass") != std::string_view::npos ||
        name.find("bed") != std::string_view::npos ||
        name.find("shulker_box") != std::string_view::npos ||
        name.find("banner") != std::string_view::npos ||
        name.find("candle") != std::string_view::npos;
    if (isDyedFamily) {
        uint8_t dye = ResolveDyeColorMaterialId(name);
        if (dye == 0u) dye = ResolveDyeColorMaterialId(GetStateStr(states, "color"));
        if (dye != 0u) return dye;
        if (name.find("shulker_box") != std::string_view::npos) return 39u; // Undyed shulker box
        if (name.find("terracotta") != std::string_view::npos) return 13u;  // Plain terracotta
        if (name.find("wool") != std::string_view::npos || name.find("carpet") != std::string_view::npos) return 26u;
    }

    // 4. Copper oxidation states (check oxidized/weathered/exposed before copper)
    if (name.find("oxidized_copper") != std::string_view::npos || name.find("oxidized_cut_copper") != std::string_view::npos ||
        name.find("oxidized_chiseled_copper") != std::string_view::npos || name.find("oxidized_grate") != std::string_view::npos) return 55u;
    if (name.find("weathered_copper") != std::string_view::npos || name.find("weathered_cut_copper") != std::string_view::npos ||
        name.find("weathered_chiseled_copper") != std::string_view::npos || name.find("weathered_grate") != std::string_view::npos) return 21u;
    if (name.find("exposed_copper") != std::string_view::npos || name.find("exposed_cut_copper") != std::string_view::npos ||
        name.find("exposed_chiseled_copper") != std::string_view::npos || name.find("exposed_grate") != std::string_view::npos) return 54u;
    if (name.find("copper") != std::string_view::npos || name.find("lightning_rod") != std::string_view::npos) return 11u;

    // 5. Metals, gems & bright minerals
    if (name.find("gold") != std::string_view::npos || name.find("honey") != std::string_view::npos) return 24u;
    if (name.find("diamond") != std::string_view::npos || name.find("prismarine") != std::string_view::npos) return 56u;
    if (name.find("emerald") != std::string_view::npos || name.find("slime") != std::string_view::npos) return 57u;
    if (name.find("lapis") != std::string_view::npos) return 23u;
    if (name.find("iron_block") != std::string_view::npos || name.find("iron_door") != std::string_view::npos ||
        name.find("iron_bars") != std::string_view::npos || name.find("iron_trapdoor") != std::string_view::npos) return 25u;
    if (name.find("quartz") != std::string_view::npos || name.find("calcite") != std::string_view::npos ||
        name.find("snow") != std::string_view::npos || name.find("diorite") != std::string_view::npos) return 5u;

    // 6. Nether, End, sand, stone & soil (check red_sand/red_nether before generic sand/red)
    if (name.find("red_sand") != std::string_view::npos) return 58u;
    if (name.find("sand") != std::string_view::npos || name.find("end_stone") != std::string_view::npos) return 12u;
    if (name.find("netherrack") != std::string_view::npos || name.find("nether_brick") != std::string_view::npos ||
        name.find("red_nether") != std::string_view::npos) return 59u;
    if (name.find("purpur") != std::string_view::npos || name.find("amethyst") != std::string_view::npos) return 14u;
    if (name.find("deepslate") != std::string_view::npos || name.find("blackstone") != std::string_view::npos ||
        name.find("obsidian") != std::string_view::npos || name.find("basalt") != std::string_view::npos) return 6u;
    if (name.find("mossy_") != std::string_view::npos) return (name.find("brick") != std::string_view::npos) ? 7u : 8u;
    if (name.find("moss") != std::string_view::npos) return 3u;
    if (name.find("dirt") != std::string_view::npos || name.find("mud") != std::string_view::npos ||
        name.find("podzol") != std::string_view::npos || name.find("mycelium") != std::string_view::npos) return 4u;
    if (name.find("stone_brick") != std::string_view::npos || name.find("tuff_brick") != std::string_view::npos) return 7u;
    if (name.find("granite") != std::string_view::npos || name.find("bricks") != std::string_view::npos ||
        name.find("brick") != std::string_view::npos) return 13u;

    // 7. Wood families (check pale_oak/dark_oak before oak)
    const bool isWoodItem =
        name.find("planks") != std::string_view::npos || name.find("chest") != std::string_view::npos ||
        name.find("barrel") != std::string_view::npos || name.find("bookshelf") != std::string_view::npos ||
        name.find("log") != std::string_view::npos || name.find("wood") != std::string_view::npos ||
        name.find("stem") != std::string_view::npos || name.find("hyphae") != std::string_view::npos ||
        name.find("stairs") != std::string_view::npos || name.find("slab") != std::string_view::npos ||
        name.find("fence") != std::string_view::npos || name.find("door") != std::string_view::npos ||
        name.find("trapdoor") != std::string_view::npos;
    if (isWoodItem) {
        const std::string_view wt = GetStateStr(states, "wood_type");
        if (name.find("pale_oak") != std::string_view::npos || wt == "pale_oak") return 53u;
        if (name.find("spruce") != std::string_view::npos || name.find("dark_oak") != std::string_view::npos ||
            wt == "spruce" || wt == "dark_oak") return 47u;
        if (name.find("jungle") != std::string_view::npos || name.find("acacia") != std::string_view::npos ||
            wt == "jungle" || wt == "acacia") return 48u;
        if (name.find("mangrove") != std::string_view::npos || wt == "mangrove") return 49u;
        if (name.find("cherry") != std::string_view::npos || wt == "cherry") return 50u;
        if (name.find("crimson") != std::string_view::npos) return 51u;
        if (name.find("warped") != std::string_view::npos) return 52u;
        if (name.find("log") != std::string_view::npos || name.find("stem") != std::string_view::npos) return 10u;
        if (name.find("oak") != std::string_view::npos || name.find("birch") != std::string_view::npos ||
            name.find("bamboo") != std::string_view::npos || name.find("planks") != std::string_view::npos ||
            name.find("chest") != std::string_view::npos || name.find("barrel") != std::string_view::npos ||
            name.find("bookshelf") != std::string_view::npos || !wt.empty()) return 9u;
    }

    // 8. Generic dye fallback (coral, glazed_terracotta, etc.) & stone
    if (uint8_t dye = ResolveDyeColorMaterialId(name); dye != 0u) return dye;
    if (name.find("cobble") != std::string_view::npos || name.find("stone") != std::string_view::npos ||
        name.find("andesite") != std::string_view::npos || name.find("gravel") != std::string_view::npos ||
        name.find("tuff") != std::string_view::npos) return 8u;
    return 8u;
}

uint8_t ResolveStainedGlassTintId(std::string_view name) noexcept {
    if (name.find("slime") != std::string_view::npos) return 18u;
    if (name.find("honey_block") != std::string_view::npos) return 19u;
    if (name.find("stained_glass") == std::string_view::npos) return 0u;
    if (name.find("light_blue") != std::string_view::npos) return 4u;
    if (name.find("light_gray") != std::string_view::npos || name.find("silver") != std::string_view::npos) return 9u;
    if (name.find("white")      != std::string_view::npos) return 1u;
    if (name.find("orange")     != std::string_view::npos) return 2u;
    if (name.find("magenta")    != std::string_view::npos) return 3u;
    if (name.find("yellow")     != std::string_view::npos) return 5u;
    if (name.find("lime")       != std::string_view::npos) return 6u;
    if (name.find("pink")       != std::string_view::npos) return 7u;
    if (name.find("gray")       != std::string_view::npos) return 8u;
    if (name.find("cyan")       != std::string_view::npos) return 10u;
    if (name.find("purple")     != std::string_view::npos) return 11u;
    if (name.find("blue")       != std::string_view::npos) return 12u;
    if (name.find("brown")      != std::string_view::npos) return 13u;
    if (name.find("green")      != std::string_view::npos) return 14u;
    if (name.find("red")        != std::string_view::npos) return 15u;
    if (name.find("black")      != std::string_view::npos) return 16u;
    return 17u;
}

uint8_t ClassifyVoxelBlock(const Block& blk) noexcept {
    if (blk.isAir()) {
        return 0u;
    }
    const BlockOcclusionType occ = blk.mCachedComponentData->mOcclusionType;
    if (occ == BlockOcclusionType::IsLiquid) {
        return 3u;
    }
    const std::string_view name = blk.getTypeName();
    if (occ == BlockOcclusionType::Leaf || IsCrossFoliageCutout(name)) {
        return 2u;
    }
    // Explicit partial shapes handled by GetOrBuildBlockShape (must not become full cubes)
    if (occ == BlockOcclusionType::HalfSlab ||
        name.find("door") != std::string_view::npos ||
        name.find("stairs") != std::string_view::npos ||
        name.find("fence") != std::string_view::npos ||
        name.find("copper_grate") != std::string_view::npos ||
        name.find("_bars") != std::string_view::npos ||
        name.find("glass_pane") != std::string_view::npos ||
        name.find("lightning_rod") != std::string_view::npos ||
        name.find("chain") != std::string_view::npos ||
        name.find("brewing_stand") != std::string_view::npos ||
        name.find("enchanting_table") != std::string_view::npos ||
        name.find("chest") != std::string_view::npos ||
        (name.find("slab") != std::string_view::npos && name.find("double_") == std::string_view::npos)) {
        return 0u;
    }
    // M4: Stained glass, slime, and honey enter RAY_MASK_WATER (3u) for RGB tinted light transmission; clear glass stays open
    if (name.find("stained_glass") != std::string_view::npos ||
        name.find("slime") != std::string_view::npos ||
        name.find("honey_block") != std::string_view::npos) {
        return 3u;
    }
    if (name.find("glass") != std::string_view::npos &&
        name.find("tinted_glass") == std::string_view::npos) {
        return 0u;
    }
    if (blk.mCachedComponentData->mIsSolid) {
        return 1u;
    }
    // Watertight full-cube opaque/emissive blocks where Bedrock reports mIsSolid == false
    if (name.find("sea_lantern") != std::string_view::npos ||
        name.find("glowstone") != std::string_view::npos ||
        name.find("froglight") != std::string_view::npos ||
        name.find("shroomlight") != std::string_view::npos ||
        name.find("redstone_lamp") != std::string_view::npos ||
        name.find("copper_bulb") != std::string_view::npos ||
        name.find("jack_o_lantern") != std::string_view::npos ||
        name.find("magma") != std::string_view::npos ||
        name.find("tinted_glass") != std::string_view::npos ||
        name.find("packed_ice") != std::string_view::npos ||
        name.find("blue_ice") != std::string_view::npos ||
        name.find("crying_obsidian") != std::string_view::npos ||
        name.find("respawn_anchor") != std::string_view::npos ||
        name.find("beacon") != std::string_view::npos ||
        name.find("piston") != std::string_view::npos ||
        name.find("observer") != std::string_view::npos ||
        name.find("redstone_block") != std::string_view::npos ||
        name.find("tnt") != std::string_view::npos) {
        return 1u;
    }
    return 0u;
}

bool TryBuildEmissiveLight(
    const Block&             blk,
    float                    wx,
    float                    wy,
    float                    wz,
    bool                     isSolidOrLiquid,
    BridgeEmissiveLight&     outLight,
    const IConstBlockSource* blockSrc = nullptr,
    int                      bx       = 0,
    int                      by       = 0,
    int                      bz       = 0
) noexcept {
    const std::string_view typeName = blk.getTypeName();
    uint8_t em = std::max(
        blk.getBlockType().getLightEmission(blk).mValue,
        blk.mCachedComponentData->mEmissiveBrightness->mValue
    );
    if (em == 0u) {
        em = ResolveBlockEmissionFallback(typeName);
        if (em > 0u && typeName.find("campfire") != std::string_view::npos &&
            GetStateInt(GetBlockStatesTag(blk), "extinguished", 0) != 0) {
            em = 0u;
        }
    }
    if (em == 0u) {
        return false;
    }
    const RevoxEmitterSpec spec     = LookupRevoxEmitter(typeName, em, isSolidOrLiquid);
    const float            bNorm    = std::clamp(spec.brightness / 22.0f, 0.15f, 1.35f);
    const float            scale    = 14.5f * bNorm * bNorm;

    float lx = 0.50f;
    float ly = spec.smallEmitter ? 0.62f : 0.50f;
    float lz = 0.50f;
    if (typeName.find("brewing") != std::string_view::npos) {
        ly = 0.88f; // Above blaze rod top so central rod casts shadows & reflects without self-occluding emitter
    } else if (typeName.find("enchanting_table") != std::string_view::npos) {
        ly = 0.90f; // Above the 0..0.75 obsidian slab
    } else if (typeName.find("ender_chest") != std::string_view::npos) {
        ly = 0.94f; // Just above chest lid
    }

    if (!isSolidOrLiquid) {
        const bool isTorch   = (typeName.find("torch") != std::string_view::npos);
        const bool isCandle  = (typeName.find("candle") != std::string_view::npos);
        const bool isLantern = (typeName.find("lantern") != std::string_view::npos) &&
                               (typeName.find("sea_lantern") == std::string_view::npos) &&
                               (typeName.find("jack_o_lantern") == std::string_view::npos);
        const bool isEndRod  = (typeName.find("end_rod") != std::string_view::npos);
        const bool isCamp    = (typeName.find("campfire") != std::string_view::npos);

        if (isEndRod) {
            lx = 0.50f;
            ly = 0.50f;
            lz = 0.50f;
        } else if (isCamp) {
            lx = 0.50f;
            ly = 0.65f;
            lz = 0.50f;
        } else if (isTorch || isCandle || isLantern) {
            AABB   buf{};
            SubBox eb{};
            bool   gotBox = false;
            if (blockSrc != nullptr) {
                gotBox = ExtractLocalAABB(
                    blk.getBlockType().getVisualShapeInWorld(blk, *blockSrc, BlockPos{ bx, by, bz }, buf),
                    bx, by, bz, eb
                );
            }
            if (!gotBox) {
                gotBox = ExtractLocalAABB(blk.getBlockType().getVisualShape(blk, buf), 0, 0, 0, eb);
            }
            if (gotBox) {
                lx = 0.5f * (eb.x0 + eb.x1);
                lz = 0.5f * (eb.z0 + eb.z1);
                if (isTorch) {
                    lx = std::clamp(lx, 0.16f, 0.84f);
                    lz = std::clamp(lz, 0.16f, 0.84f);
                    ly = std::clamp(eb.y1 - 0.04f, 0.20f, 0.88f);
                } else if (isCandle) {
                    ly = std::clamp(eb.y1 + 0.08f, 0.25f, 0.92f);
                } else {
                    // Lantern: dead center inside the open glass chamber
                    ly = std::clamp(0.5f * (eb.y0 + eb.y1), 0.15f, 0.85f);
                }
            }
        }
    }

    outLight.position[0] = wx + lx;
    outLight.position[1] = wy + ly;
    outLight.position[2] = wz + lz;
    outLight.radius      = 5.5f + 14.0f * std::clamp(spec.brightness / 24.0f, 0.20f, 1.25f);
    outLight.radiance[0] = std::pow(spec.srgb[0], 2.2f) * scale;
    outLight.radiance[1] = std::pow(spec.srgb[1], 2.2f) * scale;
    outLight.radiance[2] = std::pow(spec.srgb[2], 2.2f) * scale;
    uint32_t blGroup = 0u;
    if (typeName.find("firefly") != std::string_view::npos || typeName.find("glow_lichen") != std::string_view::npos ||
        typeName.find("eyeblossom") != std::string_view::npos) {
        blGroup = 5u; // Strictly subtle decorative plants only (default 10%)
    } else if (typeName.find("soul_") != std::string_view::npos) {
        blGroup = 2u;
    } else if (typeName.find("redstone_lamp") != std::string_view::npos || typeName.find("sea_lantern") != std::string_view::npos ||
               typeName.find("glowstone") != std::string_view::npos || typeName.find("shroomlight") != std::string_view::npos ||
               typeName.find("froglight") != std::string_view::npos || typeName.find("copper_bulb") != std::string_view::npos ||
               typeName.find("end_rod") != std::string_view::npos || typeName.find("beacon") != std::string_view::npos ||
               typeName.find("conduit") != std::string_view::npos || typeName.find("portal") != std::string_view::npos ||
               typeName.find("crying_obsidian") != std::string_view::npos || typeName.find("respawn_anchor") != std::string_view::npos ||
               typeName.find("ender_chest") != std::string_view::npos || typeName.find("amethyst") != std::string_view::npos ||
               typeName.find("sea_pickle") != std::string_view::npos || typeName.find("sculk") != std::string_view::npos ||
               typeName.find("dragon_egg") != std::string_view::npos || typeName.find("chorus_flower") != std::string_view::npos) {
        blGroup = 1u;
    } else if (typeName.find("redstone") != std::string_view::npos || typeName.find("repeater") != std::string_view::npos ||
               typeName.find("comparator") != std::string_view::npos) {
        blGroup = 4u;
    } else if (typeName.find("lava") != std::string_view::npos || typeName.find("magma") != std::string_view::npos ||
               typeName.find("furnace") != std::string_view::npos || typeName.find("smoker") != std::string_view::npos ||
               typeName.find("brewing") != std::string_view::npos) {
        blGroup = 3u;
    }
    const bool solidFlag = !spec.smallEmitter && isSolidOrLiquid;
    outLight.blockTypeId =
        (static_cast<uint32_t>(blk.getBlockItemId()) & 0x00FFFFFFu) | ((blGroup & 7u) << 24u) | (solidFlag ? 0x80000000u : 0u);
    return true;
}

uint64_t PackSubchunkId(int32_t sx, int32_t sy, int32_t sz) noexcept {
    return (static_cast<uint64_t>(static_cast<uint32_t>(sx + 0x100000)) << 40u) |
           (static_cast<uint64_t>(static_cast<uint32_t>(sz + 0x100000)) << 16u) |
           static_cast<uint64_t>(static_cast<uint16_t>(sy + 0x100));
}

struct SubchunkCoord {
    int32_t cx = 0;
    int32_t cy = 0;
    int32_t cz = 0;
};

std::mutex                   g_StreamerMutex;
std::unordered_set<uint64_t> g_StreamedSubchunks;
struct DelayedDirtySubchunk {
    SubchunkCoord coord{};
    uint32_t      framesLeft = 0u;
};
std::unordered_set<uint64_t>        g_DirtySubchunkSet;
std::deque<SubchunkCoord>           g_DirtySubchunks;
std::vector<DelayedDirtySubchunk>   g_DelayedDirtySubchunks;
std::atomic<Dimension*>      g_ClientDimension{ nullptr };
std::atomic<bool>            g_StreamerDiagLogged{ false };

void QueueDirtySubchunk(int32_t cx, int32_t cy, int32_t cz, bool highPriority) {
    std::lock_guard<std::mutex> lk(g_StreamerMutex);
    const uint64_t key = PackSubchunkId(cx, cy, cz);
    if (!g_DirtySubchunkSet.insert(key).second) {
        return;
    }
    if (highPriority) {
        g_DirtySubchunks.push_front(SubchunkCoord{ cx, cy, cz });
    } else {
        g_DirtySubchunks.push_back(SubchunkCoord{ cx, cy, cz });
    }
    while (g_DirtySubchunks.size() > 512u) {
        const SubchunkCoord dropped = g_DirtySubchunks.back();
        g_DirtySubchunks.pop_back();
        g_DirtySubchunkSet.erase(PackSubchunkId(dropped.cx, dropped.cy, dropped.cz));
    }
}
std::atomic<bool>            g_ChunkDiagLogged{ false };
std::atomic<bool>            g_EmissiveDiagLogged{ false };

struct CachedBlockMeta {
    uint8_t  voxelClass    = 0u;
    uint8_t  opaqueMatTop  = 8u;
    uint8_t  opaqueMatSide = 8u;
    uint8_t  stainedTintId = 0u;
    uint8_t  hasEmission   = 0u;
    uint8_t  needsWorldBox = 0u;
    uint8_t  _pad0         = 0u;
    uint8_t  _pad1         = 0u;
    float    localOff[3]{ 0.5f, 0.5f, 0.5f };
    float    radius        = 0.0f;
    float    radiance[3]{};
    uint32_t blockTypeId   = 0u;
};

const CachedBlockMeta& GetCachedBlockMeta(const Block& blk) {
    static thread_local std::unordered_map<const Block*, CachedBlockMeta> sBlockMetaCache;
    auto it = sBlockMetaCache.find(&blk);
    if (it != sBlockMetaCache.end()) {
        return it->second;
    }
    if (sBlockMetaCache.size() > 16384u) {
        sBlockMetaCache.clear();
    }
    CachedBlockMeta meta{};
    meta.voxelClass = ClassifyVoxelBlock(blk);
    const std::string_view typeName = blk.getTypeName();
    // Always resolve opaque material IDs for ALL non-air blocks (including doors, slabs, stairs, grates, rods)
    // so thin/partial DXR boxes carry accurate colored bounce albedos (e.g. copper_door -> orange bounce)!
    const CompoundTag* states = GetBlockStatesTag(blk);
    meta.opaqueMatTop  = ResolveOpaqueMaterialId(typeName, 0, states);
    meta.opaqueMatSide = ResolveOpaqueMaterialId(typeName, 2, states);
    if (meta.voxelClass == 3u) {
        meta.stainedTintId = ResolveStainedGlassTintId(typeName);
    }
    uint8_t em = std::max(
        blk.getBlockType().getLightEmission(blk).mValue,
        blk.mCachedComponentData->mEmissiveBrightness->mValue
    );
    if (em == 0u) {
        em = ResolveBlockEmissionFallback(typeName);
        if (em > 0u && typeName.find("campfire") != std::string_view::npos &&
            GetStateInt(GetBlockStatesTag(blk), "extinguished", 0) != 0) {
            em = 0u;
        }
    }
    if (em > 0u) {
        meta.hasEmission = 1u;
        const bool isSolidOrLiquid = (meta.voxelClass != 0u);
        if (!isSolidOrLiquid &&
            ((typeName.find("torch") != std::string_view::npos) ||
             (typeName.find("candle") != std::string_view::npos) ||
             (typeName.find("lantern") != std::string_view::npos &&
              typeName.find("sea_lantern") == std::string_view::npos &&
              typeName.find("jack_o_lantern") == std::string_view::npos))) {
            meta.needsWorldBox = 1u;
        } else {
            BridgeEmissiveLight tmp{};
            if (TryBuildEmissiveLight(blk, 0.0f, 0.0f, 0.0f, isSolidOrLiquid, tmp, nullptr, 0, 0, 0)) {
                meta.localOff[0] = tmp.position[0];
                meta.localOff[1] = tmp.position[1];
                meta.localOff[2] = tmp.position[2];
                meta.radius      = tmp.radius;
                meta.radiance[0] = tmp.radiance[0];
                meta.radiance[1] = tmp.radiance[1];
                meta.radiance[2] = tmp.radiance[2];
                meta.blockTypeId = tmp.blockTypeId;
            } else {
                meta.hasEmission = 0u;
            }
        }
    }
    return sBlockMetaCache.emplace(&blk, meta).first->second;
}

bool BuildSubchunkMeshFromChunk(
    ChunkSource*             chunkSrc,
    const IConstBlockSource* blockSrc,
    const LevelChunk&        lc,
    int32_t                  cx,
    int32_t                  cy,
    int32_t                  cz,
    BridgeSubchunkMesh&      mesh
) {
    const int minY  = lc.mMin->y;
    const int maxY  = lc.mMax->y;
    const int baseY = cy * 16;
    if (maxY <= minY || baseY >= maxY || baseY + 15 < minY) {
        return false;
    }

    mesh.cx        = cx;
    mesh.cy        = cy;
    mesh.cz        = cz;
    mesh.origin[0] = static_cast<float>(cx * 16);
    mesh.origin[1] = static_cast<float>(baseY);
    mesh.origin[2] = static_cast<float>(cz * 16);

    uint8_t                cell[16][16][16]{};
    const Block*           blockPtrs[16][16][16]{};
    const CachedBlockMeta* metaPtrs[16][16][16]{};
    bool                   anyNonAir = false;

    for (int y = 0; y < 16; ++y) {
        const int wy = baseY + y;
        if (wy < minY || wy >= maxY) {
            continue;
        }
        const ChunkLocalHeight localY{ static_cast<short>(wy - minY) };
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                const ChunkBlockPos cbp{ static_cast<uchar>(x), localY, static_cast<uchar>(z) };
                const Block&        blk = lc.getBlock(cbp);
                if (blk.isAir()) {
                    continue;
                }
                anyNonAir          = true;
                const CachedBlockMeta& meta = GetCachedBlockMeta(blk);
                const uint8_t cls  = meta.voxelClass;
                cell[x][y][z]      = cls;
                blockPtrs[x][y][z] = &blk;
                metaPtrs[x][y][z]  = &meta;
            }
        }
    }

    if (!anyNonAir) {
        return true;
    }

    std::shared_ptr<LevelChunk> lcPosX = chunkSrc ? chunkSrc->getExistingChunk(ChunkPos{ cx + 1, cz }) : nullptr;
    std::shared_ptr<LevelChunk> lcNegX = chunkSrc ? chunkSrc->getExistingChunk(ChunkPos{ cx - 1, cz }) : nullptr;
    std::shared_ptr<LevelChunk> lcPosZ = chunkSrc ? chunkSrc->getExistingChunk(ChunkPos{ cx, cz + 1 }) : nullptr;
    std::shared_ptr<LevelChunk> lcNegZ = chunkSrc ? chunkSrc->getExistingChunk(ChunkPos{ cx, cz - 1 }) : nullptr;

    auto sampleNeighborMeta = [&](int nx, int ny, int nz, uint8_t& outCls, uint8_t& outStainedTint) noexcept {
        if (nx >= 0 && nx < 16 && ny >= 0 && ny < 16 && nz >= 0 && nz < 16) {
            outCls = cell[nx][ny][nz];
            outStainedTint = (outCls == 3u && metaPtrs[nx][ny][nz] != nullptr)
                ? metaPtrs[nx][ny][nz]->stainedTintId
                : 0u;
            return;
        }
        const LevelChunk* targetLc = &lc;
        int               lx       = nx;
        int               lz       = nz;
        if (nx < 0)        { targetLc = lcNegX.get(); lx = 15; }
        else if (nx >= 16) { targetLc = lcPosX.get(); lx = 0;  }
        else if (nz < 0)   { targetLc = lcNegZ.get(); lz = 15; }
        else if (nz >= 16) { targetLc = lcPosZ.get(); lz = 0;  }
        if (targetLc == nullptr) {
            outCls = 0u;
            outStainedTint = 0u;
            return;
        }
        const int nbMinY = targetLc->mMin->y;
        const int nbMaxY = targetLc->mMax->y;
        const int wy     = baseY + ny;
        if (wy < nbMinY || wy >= nbMaxY) {
            outCls = 0u;
            outStainedTint = 0u;
            return;
        }
        const ChunkBlockPos cbp{
            static_cast<uchar>(lx),
            ChunkLocalHeight{ static_cast<short>(wy - nbMinY) },
            static_cast<uchar>(lz)
        };
        const CachedBlockMeta& nbMeta = GetCachedBlockMeta(targetLc->getBlock(cbp));
        outCls         = nbMeta.voxelClass;
        outStainedTint = nbMeta.stainedTintId;
    };

    static constexpr int kEmDx[6] = { 0,  0, 1, -1, 0,  0 };
    static constexpr int kEmDy[6] = { 1, -1, 0,  0, 0,  0 };
    static constexpr int kEmDz[6] = { 0,  0, 0,  0, 1, -1 };

    for (int y = 0; y < 16; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                const CachedBlockMeta* pMeta = metaPtrs[x][y][z];
                if (pMeta == nullptr || pMeta->hasEmission == 0u) {
                    continue;
                }
                const CachedBlockMeta& meta = *pMeta;
                const Block* pBlk = blockPtrs[x][y][z];
                const uint8_t cls = cell[x][y][z];
                // Cull 100%-enclosed interior solid/liquid emitters (e.g. buried lava lake interior blocks)
                if (cls == 1u || (cls == 3u && meta.stainedTintId == 0u)) {
                    bool allOccluded = true;
                    for (int d = 0; d < 6; ++d) {
                        uint8_t nbCls = 0u, nbTint = 0u;
                        sampleNeighborMeta(x + kEmDx[d], y + kEmDy[d], z + kEmDz[d], nbCls, nbTint);
                        const bool blocksFace = (nbCls == 1u) || (cls == 3u && nbCls == 3u && nbTint == 0u);
                        if (!blocksFace) {
                            allOccluded = false;
                            break;
                        }
                    }
                    if (allOccluded) {
                        continue;
                    }
                }
                BridgeEmissiveLight light{};
                if (meta.needsWorldBox != 0u) {
                    if (TryBuildEmissiveLight(
                            *pBlk,
                            mesh.origin[0] + static_cast<float>(x),
                            mesh.origin[1] + static_cast<float>(y),
                            mesh.origin[2] + static_cast<float>(z),
                            cls != 0u,
                            light,
                            blockSrc,
                            cx * 16 + x,
                            baseY + y,
                            cz * 16 + z
                        )) {
                        mesh.emissiveLights.push_back(light);
                    }
                } else {
                    light.position[0] = mesh.origin[0] + static_cast<float>(x) + meta.localOff[0];
                    light.position[1] = mesh.origin[1] + static_cast<float>(y) + meta.localOff[1];
                    light.position[2] = mesh.origin[2] + static_cast<float>(z) + meta.localOff[2];
                    light.radius      = meta.radius;
                    light.radiance[0] = meta.radiance[0];
                    light.radiance[1] = meta.radiance[1];
                    light.radiance[2] = meta.radiance[2];
                    light.blockTypeId = meta.blockTypeId;
                    mesh.emissiveLights.push_back(light);
                }
            }
        }
    }

    auto sampleNeighborClass = [&](int nx, int ny, int nz) noexcept -> uint8_t {
        const LevelChunk* targetLc = &lc;
        int               lx       = nx;
        int               lz       = nz;
        if (nx < 0)        { targetLc = lcNegX.get(); lx = 15; }
        else if (nx >= 16) { targetLc = lcPosX.get(); lx = 0;  }
        else if (nz < 0)   { targetLc = lcNegZ.get(); lz = 15; }
        else if (nz >= 16) { targetLc = lcPosZ.get(); lz = 0;  }
        if (targetLc == nullptr) {
            return 0u;
        }
        const int nbMinY = targetLc->mMin->y;
        const int nbMaxY = targetLc->mMax->y;
        const int wy     = baseY + ny;
        if (wy < nbMinY || wy >= nbMaxY) {
            return 0u;
        }
        const ChunkBlockPos cbp{
            static_cast<uchar>(lx),
            ChunkLocalHeight{ static_cast<short>(wy - nbMinY) },
            static_cast<uchar>(lz)
        };
        return GetCachedBlockMeta(targetLc->getBlock(cbp)).voxelClass;
    };

    auto neighborConnects = [&](int nx, int ny, int nz) noexcept -> bool {
        if (nx >= 0 && nx < 16 && ny >= 0 && ny < 16 && nz >= 0 && nz < 16) {
            if (cell[nx][ny][nz] == 1u) {
                return true;
            }
            const Block* nbBlk = blockPtrs[nx][ny][nz];
            return (nbBlk != nullptr) && CanFenceOrWallConnect(*nbBlk, cell[nx][ny][nz]);
        }
        const LevelChunk* targetLc = &lc;
        int               lx       = nx;
        int               lz       = nz;
        if (nx < 0)        { targetLc = lcNegX.get(); lx = 15; }
        else if (nx >= 16) { targetLc = lcPosX.get(); lx = 0;  }
        else if (nz < 0)   { targetLc = lcNegZ.get(); lz = 15; }
        else if (nz >= 16) { targetLc = lcPosZ.get(); lz = 0;  }
        if (targetLc == nullptr) {
            return false;
        }
        const int nbMinY = targetLc->mMin->y;
        const int nbMaxY = targetLc->mMax->y;
        const int wy     = baseY + ny;
        if (wy < nbMinY || wy >= nbMaxY) {
            return false;
        }
        const ChunkBlockPos cbp{
            static_cast<uchar>(lx),
            ChunkLocalHeight{ static_cast<short>(wy - nbMinY) },
            static_cast<uchar>(lz)
        };
        const Block& nbBlk = targetLc->getBlock(cbp);
        return CanFenceOrWallConnect(nbBlk, GetCachedBlockMeta(nbBlk).voxelClass);
    };

    static constexpr int kDx[6] = { 0,  0, 1, -1, 0,  0 };
    static constexpr int kDy[6] = { 1, -1, 0,  0, 0,  0 };
    static constexpr int kDz[6] = { 0,  0, 0,  0, 1, -1 };

    for (int y = 0; y < 16; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                const uint8_t selfType = cell[x][y][z];
                if (selfType == 0u) {
                    const Block* pBlk = blockPtrs[x][y][z];
                    if (pBlk == nullptr) {
                        continue;
                    }
                    const uint8_t           boxMat = (metaPtrs[x][y][z] != nullptr) ? metaPtrs[x][y][z]->opaqueMatSide : 8u;
                    const CachedBlockShape& shape  = GetOrBuildBlockShape(*pBlk);
                    if (shape.kind == CachedShapeKind::Fence) {
                        EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.375f, 0.0f, 0.375f, 0.625f, 1.0f, 0.625f, boxMat);
                        if (neighborConnects(x + 1, y, z)) {
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.625f, 0.375f, 0.4375f, 1.0f, 0.5625f, 0.5625f, boxMat);
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.625f, 0.750f, 0.4375f, 1.0f, 0.9375f, 0.5625f, boxMat);
                        }
                        if (neighborConnects(x - 1, y, z)) {
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.0f, 0.375f, 0.4375f, 0.375f, 0.5625f, 0.5625f, boxMat);
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.0f, 0.750f, 0.4375f, 0.375f, 0.9375f, 0.5625f, boxMat);
                        }
                        if (neighborConnects(x, y, z + 1)) {
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.4375f, 0.375f, 0.625f, 0.5625f, 0.5625f, 1.0f, boxMat);
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.4375f, 0.750f, 0.625f, 0.5625f, 0.9375f, 1.0f, boxMat);
                        }
                        if (neighborConnects(x, y, z - 1)) {
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.4375f, 0.375f, 0.0f, 0.5625f, 0.5625f, 0.375f, boxMat);
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.4375f, 0.750f, 0.0f, 0.5625f, 0.9375f, 0.375f, boxMat);
                        }
                    } else if (shape.kind == CachedShapeKind::Wall) {
                        const bool cPosX = neighborConnects(x + 1, y, z);
                        const bool cNegX = neighborConnects(x - 1, y, z);
                        const bool cPosZ = neighborConnects(x, y, z + 1);
                        const bool cNegZ = neighborConnects(x, y, z - 1);
                        const CompoundTag* wSt = GetBlockStatesTag(*pBlk);
                        const bool straightX = (cPosX && cNegX && !cPosZ && !cNegZ);
                        const bool straightZ = (cPosZ && cNegZ && !cPosX && !cNegX);
                        const bool hasPost = (GetStateInt(wSt, "wall_post_bit", (straightX || straightZ) ? 0 : 1) != 0) ||
                                             (!straightX && !straightZ);
                        if (!hasPost && straightX) {
                            // Straight connecting wall (6/16 wide, 14/16 tall): NO sticking-out 8/16 center post!
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.325f, 1.0f, 0.865f, 0.675f, boxMat);
                        } else if (!hasPost && straightZ) {
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.325f, 0.0f, 0.0f, 0.675f, 0.865f, 1.0f, boxMat);
                        } else {
                            // Corner/end/junction pillar slightly inset from visual faces so it never self-shadows
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.26f, 0.0f, 0.26f, 0.74f, 0.99f, 0.74f, boxMat);
                            if (cPosX) EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.74f, 0.0f, 0.325f, 1.0f,  0.865f, 0.675f, boxMat);
                            if (cNegX) EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.0f,  0.0f, 0.325f, 0.26f, 0.865f, 0.675f, boxMat);
                            if (cPosZ) EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.325f, 0.0f, 0.74f, 0.675f, 0.865f, 1.0f,  boxMat);
                            if (cNegZ) EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.325f, 0.0f, 0.0f,  0.675f, 0.865f, 0.26f, boxMat);
                        }
                    } else if (shape.kind == CachedShapeKind::ThinConnect) {
                        const bool isPane = (pBlk->getTypeName().find("glass_pane") != std::string_view::npos);
                        if (isPane) {
                            const size_t vBefore = mesh.waterVerts.size();
                            EmitVoxelBox(mesh.waterVerts, mesh.waterIdx, x, y, z, 0.4375f, 0.0f, 0.4375f, 0.5625f, 1.0f, 0.5625f, 2u);
                            if (neighborConnects(x + 1, y, z)) EmitVoxelBox(mesh.waterVerts, mesh.waterIdx, x, y, z, 0.5625f, 0.0f, 0.4375f, 1.0f,    1.0f, 0.5625f, 2u);
                            if (neighborConnects(x - 1, y, z)) EmitVoxelBox(mesh.waterVerts, mesh.waterIdx, x, y, z, 0.0f,    0.0f, 0.4375f, 0.4375f, 1.0f, 0.5625f, 2u);
                            if (neighborConnects(x, y, z + 1)) EmitVoxelBox(mesh.waterVerts, mesh.waterIdx, x, y, z, 0.4375f, 0.0f, 0.5625f, 0.5625f, 1.0f, 1.0f,    2u);
                            if (neighborConnects(x, y, z - 1)) EmitVoxelBox(mesh.waterVerts, mesh.waterIdx, x, y, z, 0.4375f, 0.0f, 0.0f,    0.5625f, 1.0f, 0.4375f, 2u);
                            if (metaPtrs[x][y][z] != nullptr) {
                                const uint8_t tintId = (metaPtrs[x][y][z]->stainedTintId > 0u) ? metaPtrs[x][y][z]->stainedTintId : 17u;
                                const float sentinelU = -static_cast<float>(tintId);
                                for (size_t vi = vBefore; vi < mesh.waterVerts.size(); ++vi) {
                                    mesh.waterVerts[vi].uv[0] = sentinelU;
                                    mesh.waterVerts[vi].uv[1] = -1.0f;
                                }
                            }
                        } else {
                            // Open metal bars (iron_bars, copper_bars, waxed/oxidized copper_bars): slender vertical posts + thin rails
                            // so light streams freely through the open bar gaps while casting crisp patterned shadows!
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.453125f, 0.0f, 0.453125f, 0.546875f, 1.0f, 0.546875f, boxMat);
                            if (neighborConnects(x + 1, y, z)) {
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.78125f, 0.0f,    0.453125f, 0.875f, 1.0f,    0.546875f, boxMat);
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.546875f, 0.0f,   0.453125f, 1.0f,   0.09375f, 0.546875f, boxMat);
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.546875f, 0.90625f, 0.453125f, 1.0f, 1.0f,    0.546875f, boxMat);
                            }
                            if (neighborConnects(x - 1, y, z)) {
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.125f,   0.0f,    0.453125f, 0.21875f, 1.0f,   0.546875f, boxMat);
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.0f,     0.0f,    0.453125f, 0.453125f, 0.09375f, 0.546875f, boxMat);
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.0f,     0.90625f, 0.453125f, 0.453125f, 1.0f, 0.546875f, boxMat);
                            }
                            if (neighborConnects(x, y, z + 1)) {
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.453125f, 0.0f,    0.78125f, 0.546875f, 1.0f,    0.875f, boxMat);
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.453125f, 0.0f,    0.546875f, 0.546875f, 0.09375f, 1.0f, boxMat);
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.453125f, 0.90625f, 0.546875f, 0.546875f, 1.0f,    1.0f, boxMat);
                            }
                            if (neighborConnects(x, y, z - 1)) {
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.453125f, 0.0f,    0.125f,   0.546875f, 1.0f,    0.21875f, boxMat);
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.453125f, 0.0f,    0.0f,     0.546875f, 0.09375f, 0.453125f, boxMat);
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.453125f, 0.90625f, 0.0f,    0.546875f, 1.0f,    0.453125f, boxMat);
                            }
                        }
                    } else if (shape.kind == CachedShapeKind::Chest) {
                        // Slightly inset inside the 14/16 (0.0625..0.9375 x 0..0.875) rendered chest model so chests
                        // cast clean shadows onto floors/walls without ever self-occluding their own front/top/side faces!
                        auto isSameChest = [&](int nx, int ny, int nz) noexcept -> bool {
                            if (nx < 0 || nx >= 16 || ny < 0 || ny >= 16 || nz < 0 || nz >= 16) return false;
                            const Block* nb = blockPtrs[nx][ny][nz];
                            return (nb != nullptr && nb->getTypeName() == pBlk->getTypeName());
                        };
                        const bool notEnder = (pBlk->getTypeName().find("ender_chest") == std::string_view::npos);
                        const float cx0 = (notEnder && isSameChest(x - 1, y, z)) ? 0.0f    : 0.085f;
                        const float cx1 = (notEnder && isSameChest(x + 1, y, z)) ? 1.0f    : 0.915f;
                        const float cz0 = (notEnder && isSameChest(x, y, z - 1)) ? 0.0f    : 0.085f;
                        const float cz1 = (notEnder && isSameChest(x, y, z + 1)) ? 1.0f    : 0.915f;
                        EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, cx0, 0.0f, cz0, cx1, 0.855f, cz1, boxMat);
                    } else if (shape.kind == CachedShapeKind::BrewingStand) {
                        // Opaque cobblestone base + glowing central blaze rod (matId=17) below ly=0.88 emitter
                        EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.0625f, 0.0f,   0.0625f, 0.9375f, 0.125f,  0.9375f, 8u);
                        EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.4375f, 0.125f, 0.4375f, 0.5625f, 0.8125f, 0.5625f, 17u);
                        EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.1875f, 0.50f,  0.4375f, 0.8125f, 0.75f,   0.5625f, 17u);
                    } else if (shape.kind == CachedShapeKind::Door) {
                        const int wx = cx * 16 + x;
                        const int wy = baseY + y;
                        const int wz = cz * 16 + z;
                        AABB      buf{};
                        SubBox    panel{};
                        bool      gotBox = false;
                        if (blockSrc != nullptr) {
                            const AABB& worldShape = pBlk->getBlockType().getVisualShapeInWorld(
                                *pBlk, *blockSrc, BlockPos{ wx, wy, wz }, buf
                            );
                            gotBox = ExtractLocalAABB(worldShape, wx, wy, wz, panel);
                        }
                        if (!gotBox) {
                            gotBox = ExtractLocalAABB(pBlk->getBlockType().getVisualShape(*pBlk, buf), 0, 0, 0, panel);
                        }
                        if (gotBox) {
                            const CompoundTag* st       = GetBlockStatesTag(*pBlk);
                            const bool         upper    = GetStateInt(st, "upper_block_bit", 0) != 0;
                            const bool         windowed = upper && HasWindowedDoorPattern(pBlk->getTypeName());
                            std::vector<SubBox> doorBoxes;
                            doorBoxes.reserve(6u);
                            AppendBoxesForThinPanel(doorBoxes, panel, windowed);
                            for (const SubBox& b : doorBoxes) {
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, b.x0, b.y0, b.z0, b.x1, b.y1, b.z1, boxMat);
                            }
                        }
                    } else if (shape.kind == CachedShapeKind::Stairs) {
                        // Exact Bedrock StairBlock::addAABBs (captures straight, inner-corner & outer-corner stairs!)
                        // with 0.002m internal seam overlap on 0.5 planes so grazing rays never leak between sub-boxes.
                        auto emitSealedStairBox = [&](SubBox sb) {
                            constexpr float kSeamPad = 0.002f;
                            if (sb.x0 > 0.45f && sb.x0 < 0.55f) sb.x0 -= kSeamPad;
                            if (sb.x1 > 0.45f && sb.x1 < 0.55f) sb.x1 += kSeamPad;
                            if (sb.y0 > 0.45f && sb.y0 < 0.55f) sb.y0 -= kSeamPad;
                            if (sb.y1 > 0.45f && sb.y1 < 0.55f) sb.y1 += kSeamPad;
                            if (sb.z0 > 0.45f && sb.z0 < 0.55f) sb.z0 -= kSeamPad;
                            if (sb.z1 > 0.45f && sb.z1 < 0.55f) sb.z1 += kSeamPad;
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, sb.x0, sb.y0, sb.z0, sb.x1, sb.y1, sb.z1, boxMat);
                        };
                        bool emittedExact = false;
                        if (blockSrc != nullptr) {
                            const int wx = cx * 16 + x;
                            const int wy = baseY + y;
                            const int wz = cz * 16 + z;
                            const AABB queryBox{
                                Vec3{ static_cast<float>(wx) - 0.1f, static_cast<float>(wy) - 0.1f, static_cast<float>(wz) - 0.1f },
                                Vec3{ static_cast<float>(wx) + 1.1f, static_cast<float>(wy) + 1.1f, static_cast<float>(wz) + 1.1f }
                            };
                            std::vector<AABB> stairBoxes;
                            stairBoxes.reserve(4u);
                            pBlk->getBlockType().addAABBs(*pBlk, *blockSrc, BlockPos{ wx, wy, wz }, &queryBox, stairBoxes);
                            for (const AABB& ab : stairBoxes) {
                                SubBox sb{};
                                if (ExtractLocalAABB(ab, wx, wy, wz, sb)) {
                                    emitSealedStairBox(sb);
                                    emittedExact = true;
                                }
                            }
                        }
                        if (!emittedExact) {
                            for (const SubBox& b : shape.boxes) {
                                emitSealedStairBox(b);
                            }
                        }
                    } else if (shape.kind == CachedShapeKind::SubBoxes) {
                        for (const SubBox& b : shape.boxes) {
                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, b.x0, b.y0, b.z0, b.x1, b.y1, b.z1, boxMat);
                        }
                    } else {
                        // Allowlisted procedural shadow-caster geometry for composite non-full emitters only.
                        // Full-body emitters (end_rod, portal, fire, conduit, amethyst, sea_pickle, etc.)
                        // intentionally emit NO opaque BLAS box so their blocklight never self-occludes.
                        uint8_t emVal = std::max(
                            pBlk->getBlockType().getLightEmission(*pBlk).mValue,
                            pBlk->mCachedComponentData->mEmissiveBrightness->mValue
                        );
                        if (emVal == 0u) {
                            emVal = ResolveBlockEmissionFallback(pBlk->getTypeName());
                        }
                        if (emVal > 0u) {
                            const std::string_view eName     = pBlk->getTypeName();
                            const bool             isTorch   = (eName.find("torch") != std::string_view::npos);
                            const bool             isCandle  = (eName.find("candle") != std::string_view::npos);
                            const bool             isCamp    = (eName.find("campfire") != std::string_view::npos);
                            const bool             isLantern = (eName.find("lantern") != std::string_view::npos) &&
                                                               (eName.find("sea_lantern") == std::string_view::npos) &&
                                                               (eName.find("jack_o_lantern") == std::string_view::npos);

                            if (isCamp) {
                                // Emit log base well below the y=0.65 flame origin
                                EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 1.0f, 0.375f, 1.0f, 0u);
                            } else if (isTorch || isCandle || isLantern) {
                                const int wx = cx * 16 + x;
                                const int wy = baseY + y;
                                const int wz = cz * 16 + z;
                                AABB      buf{};
                                SubBox    eb{};
                                bool      gotBox = false;
                                if (blockSrc != nullptr) {
                                    gotBox = ExtractLocalAABB(
                                        pBlk->getBlockType().getVisualShapeInWorld(*pBlk, *blockSrc, BlockPos{ wx, wy, wz }, buf),
                                        wx, wy, wz, eb
                                    );
                                }
                                if (!gotBox) {
                                    gotBox = ExtractLocalAABB(pBlk->getBlockType().getVisualShape(*pBlk, buf), 0, 0, 0, eb);
                                }
                                if (gotBox) {
                                    if (isTorch) {
                                        // Crisp 2-texel wooden stick trimmed 0.18 below the flame tip
                                        const float cxB = 0.5f * (eb.x0 + eb.x1);
                                        const float czB = 0.5f * (eb.z0 + eb.z1);
                                        const float y1  = std::max(eb.y0 + 0.08f, eb.y1 - 0.18f);
                                        EmitVoxelBox(
                                            mesh.opaqueVerts, mesh.opaqueIdx, x, y, z,
                                            std::max(0.0f, cxB - 0.0625f), eb.y0, std::max(0.0f, czB - 0.0625f),
                                            std::min(1.0f, cxB + 0.0625f), y1,    std::min(1.0f, czB + 0.0625f),
                                            0u
                                        );
                                    } else if (isCandle) {
                                        const float y1 = std::max(eb.y0 + 0.06f, eb.y1 - 0.10f);
                                        EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, eb.x0, eb.y0, eb.z0, eb.x1, y1, eb.z1, 0u);
                                    } else if (isLantern) {
                                        // Thin iron bottom base and top cap only; open glass chamber lets light escape freely
                                        constexpr float capT = 0.0625f;
                                        if ((eb.y1 - eb.y0) > 0.25f) {
                                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, eb.x0, eb.y0, eb.z0, eb.x1, eb.y0 + capT, eb.z1, 0u);
                                            EmitVoxelBox(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, eb.x0, eb.y1 - capT, eb.z0, eb.x1, eb.y1, eb.z1, 0u);
                                        }
                                    }
                                }
                            }
                        }
                    }
                    continue;
                }

                if (selfType == 2u) {
                    const Block* pCutBlk = blockPtrs[x][y][z];
                    if (pCutBlk != nullptr && IsCrossFoliageCutout(pCutBlk->getTypeName())) {
                        // Procedurally inspect Bedrock's own visual/outline AABB for this cutout block:
                        // flat ground decals (dy <= 0.19: leaf_litter, pink_petals, wildflowers, etc.) emit NO upright X-blades
                        // (handled pixel-accurately by screen-space contact shadows); upright plants size strictly to their real AABB
                        // and encode local [0..1] card UVs (+2.0 tag) for 16x16 procedural blade alpha-cutout in ray_helpers.hlsli!
                        AABB   cutBuf{};
                        SubBox eb{};
                        bool   gotCutBox = false;
                        if (blockSrc != nullptr) {
                            const int wx = cx * 16 + x;
                            const int wy = baseY + y;
                            const int wz = cz * 16 + z;
                            gotCutBox = ExtractLocalAABB(
                                pCutBlk->getBlockType().getOutline(*pCutBlk, *blockSrc, BlockPos{ wx, wy, wz }, cutBuf),
                                wx, wy, wz, eb
                            );
                        }
                        if (!gotCutBox) {
                            gotCutBox = ExtractLocalAABB(pCutBlk->getBlockType().getVisualShape(*pCutBlk, cutBuf), 0, 0, 0, eb);
                        }
                        if (gotCutBox && (eb.y1 - eb.y0) <= 0.19f) {
                            continue;
                        }
                        const std::string_view pName = pCutBlk->getTypeName();
                        auto emitBladeQuad = [&](float ax, float by0, float az, float bx, float by1, float bz, float nx, float nz) {
                            const uint32_t packedN =
                                (static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(nx * 127.0f)))) |
                                (static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(nz * 127.0f))) << 16u) |
                                (1u << 24u);
                            const uint32_t base = static_cast<uint32_t>(mesh.cutoutVerts.size());
                            // uv.x = 2.0 + localU [2.0..3.0], uv.y = localV [0.0..1.0] -> procedural 16x16 foliage blade mask
                            mesh.cutoutVerts.push_back(BridgeChunkVertex{ { ax, by0, az }, { 2.0f, 0.0f }, packedN });
                            mesh.cutoutVerts.push_back(BridgeChunkVertex{ { bx, by0, bz }, { 3.0f, 0.0f }, packedN });
                            mesh.cutoutVerts.push_back(BridgeChunkVertex{ { bx, by1, bz }, { 3.0f, 1.0f }, packedN });
                            mesh.cutoutVerts.push_back(BridgeChunkVertex{ { ax, by1, az }, { 2.0f, 1.0f }, packedN });
                            mesh.cutoutIdx.insert(mesh.cutoutIdx.end(), {
                                base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 3u,
                                base + 0u, base + 2u, base + 1u, base + 0u, base + 3u, base + 2u
                            });
                        };
                        const float fx = static_cast<float>(x);
                        const float fy = static_cast<float>(y);
                        const float fz = static_cast<float>(z);
                        const bool isTall = (pName.find("double_plant") != std::string_view::npos ||
                                             pName.find("reeds") != std::string_view::npos ||
                                             pName.find("sugar_cane") != std::string_view::npos ||
                                             pName.find("bamboo") != std::string_view::npos);
                        const bool isFlower =
                            pName.find("flower") != std::string_view::npos ||
                            pName.find("dandelion") != std::string_view::npos ||
                            pName.find("poppy") != std::string_view::npos ||
                            pName.find("tulip") != std::string_view::npos ||
                            pName.find("daisy") != std::string_view::npos ||
                            pName.find("orchid") != std::string_view::npos ||
                            pName.find("allium") != std::string_view::npos ||
                            pName.find("bluet") != std::string_view::npos ||
                            pName.find("cornflower") != std::string_view::npos ||
                            pName.find("lily") != std::string_view::npos;
                        float cx0 = 0.1875f, cx1 = 0.8125f, cz0 = 0.1875f, cz1 = 0.8125f;
                        float cy0 = 0.0f;
                        float cy1 = isTall ? 0.9375f : (isFlower ? 0.5625f : 0.6875f);
                        if (gotCutBox) {
                            cx0 = std::clamp(eb.x0, 0.0625f, 0.4375f);
                            cx1 = std::clamp(eb.x1, 0.5625f, 0.9375f);
                            cz0 = std::clamp(eb.z0, 0.0625f, 0.4375f);
                            cz1 = std::clamp(eb.z1, 0.5625f, 0.9375f);
                            cy0 = std::clamp(eb.y0, 0.0f, 0.25f);
                            cy1 = std::clamp(eb.y1, 0.3125f, 1.0f);
                        } else if (isFlower) {
                            cx0 = 0.3125f; cx1 = 0.6875f; cz0 = 0.3125f; cz1 = 0.6875f;
                        }
                        emitBladeQuad(fx + cx0, fy + cy0, fz + cz0, fx + cx1, fy + cy1, fz + cz1,  0.707f, -0.707f);
                        emitBladeQuad(fx + cx0, fy + cy0, fz + cz1, fx + cx1, fy + cy1, fz + cz0,  0.707f,  0.707f);
                        continue;
                    }
                }

                for (int d = 0; d < 6; ++d) {
                    const int nx = x + kDx[d];
                    const int ny = y + kDy[d];
                    const int nz = z + kDz[d];
                    const uint8_t nb =
                        (nx >= 0 && nx < 16 && ny >= 0 && ny < 16 && nz >= 0 && nz < 16)
                            ? cell[nx][ny][nz]
                            : sampleNeighborClass(nx, ny, nz);
                    if (nb == selfType || (selfType == 3u && nb == 1u) || (selfType == 2u && nb == 1u)) {
                        continue;
                    }
                    if (selfType == 1u) {
                        uint8_t matId = 8u;
                        if (metaPtrs[x][y][z] != nullptr) {
                            const CachedBlockMeta& om = *metaPtrs[x][y][z];
                            matId = (d == 0) ? om.opaqueMatTop : om.opaqueMatSide;
                        }
                        EmitVoxelFace(mesh.opaqueVerts, mesh.opaqueIdx, x, y, z, d, matId);
                    } else if (selfType == 2u) {
                        const size_t  vBefore = mesh.cutoutVerts.size();
                        const uint8_t leafMat = (metaPtrs[x][y][z] != nullptr) ? metaPtrs[x][y][z]->opaqueMatSide : 1u;
                        EmitVoxelFace(mesh.cutoutVerts, mesh.cutoutIdx, x, y, z, d, leafMat);
                        // Tag 3D leaf canopy faces with uv=(-3,-3) for 16x16 dappled sunlight pores in ray_helpers.hlsli
                        for (size_t vi = vBefore; vi < mesh.cutoutVerts.size(); ++vi) {
                            mesh.cutoutVerts[vi].uv[0] = -3.0f;
                            mesh.cutoutVerts[vi].uv[1] = -3.0f;
                        }
                    } else if (selfType == 3u) {
                        const uint8_t tintId = (metaPtrs[x][y][z] != nullptr) ? metaPtrs[x][y][z]->stainedTintId : 0u;
                        const size_t  vBefore = mesh.waterVerts.size();
                        EmitVoxelFace(mesh.waterVerts, mesh.waterIdx, x, y, z, d, 2u);
                        if (tintId > 0u) {
                            const float sentinelU = -static_cast<float>(tintId);
                            for (size_t vi = vBefore; vi < mesh.waterVerts.size(); ++vi) {
                                mesh.waterVerts[vi].uv[0] = sentinelU;
                                mesh.waterVerts[vi].uv[1] = -1.0f;
                            }
                        }
                    }
                }
            }
        }
    }

    return true;
}

void TickFullColumnWorldStreamer(VanillaRTMod* inst, Dimension* dim, const float camPos[3]) {
    if (inst == nullptr || inst->getRuntime() == nullptr || dim == nullptr) {
        return;
    }
    ChunkSource* chunkSrc = dim->mChunkSource.get();
    if (chunkSrc == nullptr) {
        return;
    }
    LARGE_INTEGER streamQpc0{}, streamFreq{};
    QueryPerformanceFrequency(&streamFreq);
    QueryPerformanceCounter(&streamQpc0);
    auto streamerElapsedMs = [&]() noexcept -> double {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        return (streamFreq.QuadPart > 0)
            ? (static_cast<double>(now.QuadPart - streamQpc0.QuadPart) * 1000.0 / static_cast<double>(streamFreq.QuadPart))
            : 0.0;
    };

    const int32_t pcx = static_cast<int32_t>(std::floor(camPos[0])) >> 4;
    const int32_t pcy = static_cast<int32_t>(std::floor(camPos[1])) >> 4;
    const int32_t pcz = static_cast<int32_t>(std::floor(camPos[2])) >> 4;

    static int32_t sLastCenterCx = 0x7FFFFFFF;
    static int32_t sLastCenterCy = 0x7FFFFFFF;
    static int32_t sLastCenterCz = 0x7FFFFFFF;
    static bool     sStreamerCaughtUp = false;
    static uint32_t sStreamerRecheck  = 0u;
    const bool teleported =
        (sLastCenterCx == 0x7FFFFFFF) ||
        (std::abs(pcx - sLastCenterCx) >= 14 || std::abs(pcy - sLastCenterCy) >= 14 || std::abs(pcz - sLastCenterCz) >= 14);
    static bool sReservedOnce = false;
    if (!sReservedOnce) {
        sReservedOnce = true;
        std::lock_guard<std::mutex> lk(g_StreamerMutex);
        g_StreamedSubchunks.reserve(4096u);
    }
    if (teleported) {
        sLastCenterCx     = pcx;
        sLastCenterCy     = pcy;
        sLastCenterCz     = pcz;
        sStreamerCaughtUp = false;
        std::lock_guard<std::mutex> lk(g_StreamerMutex);
        g_StreamedSubchunks.clear();
    } else if (pcx != sLastCenterCx || pcy != sLastCenterCy || pcz != sLastCenterCz) {
        sLastCenterCx     = pcx;
        sLastCenterCy     = pcy;
        sLastCenterCz     = pcz;
        sStreamerCaughtUp = false;
        std::lock_guard<std::mutex> lk(g_StreamerMutex);
        // Prune keys beyond 13 chunks 3D (208 blocks, strictly inside ASManager's 256-block 3D eviction radius)
        for (auto it = g_StreamedSubchunks.begin(); it != g_StreamedSubchunks.end();) {
            const uint64_t k  = *it;
            const int32_t  sx = static_cast<int32_t>(static_cast<uint32_t>(k >> 40u) & 0xFFFFFFu) - 0x100000;
            const int32_t  sz = static_cast<int32_t>(static_cast<uint32_t>(k >> 16u) & 0xFFFFFFu) - 0x100000;
            const int32_t  sy = static_cast<int32_t>(static_cast<uint32_t>(k & 0xFFFFu)) - 0x100;
            const int32_t  dx = sx - pcx;
            const int32_t  dy = sy - pcy;
            const int32_t  dz = sz - pcz;
            if (dx * dx + dy * dy + dz * dz > 13 * 13) {
                it = g_StreamedSubchunks.erase(it);
            } else {
                ++it;
            }
        }
    }

    const BlockSource& blockSrc = dim->getBlockSourceFromMainChunkSource();

    // 0. Tick delayed client-sync re-meshes from block breaks/places (bridges integrated-server -> client LevelChunk lag)
    {
        std::vector<SubchunkCoord> ready;
        {
            std::lock_guard<std::mutex> lk(g_StreamerMutex);
            for (auto it = g_DelayedDirtySubchunks.begin(); it != g_DelayedDirtySubchunks.end();) {
                if (it->framesLeft <= 1u) {
                    ready.push_back(it->coord);
                    it = g_DelayedDirtySubchunks.erase(it);
                } else {
                    --it->framesLeft;
                    ++it;
                }
            }
        }
        for (const SubchunkCoord& rc : ready) {
            QueueDirtySubchunk(rc.cx, rc.cy, rc.cz, true);
        }
    }

    size_t streamedCount = 0u;
    {
        std::lock_guard<std::mutex> lk(g_StreamerMutex);
        streamedCount = g_StreamedSubchunks.size();
    }
    const bool   isWarmingUp = (streamedCount < 160u) || teleported;
    const double scanCapMs   = isWarmingUp ? 2.0 : 1.5;
    const double hardCapMs   = isWarmingUp ? 2.5 : 1.8;

    // 1. High-priority drain of dirty subchunks invalidated by block break/place
    uint32_t dirtyBudget = isWarmingUp ? 4u : 3u;
    while (dirtyBudget > 0u && streamerElapsedMs() < 1.2) {
        SubchunkCoord coord{};
        {
            std::lock_guard<std::mutex> lk(g_StreamerMutex);
            if (g_DirtySubchunks.empty()) {
                break;
            }
            coord = g_DirtySubchunks.front();
            g_DirtySubchunks.pop_front();
            g_DirtySubchunkSet.erase(PackSubchunkId(coord.cx, coord.cy, coord.cz));
        }
        std::shared_ptr<LevelChunk> lc = chunkSrc->getAvailableChunk(ChunkPos{ coord.cx, coord.cz });
        if (!lc) {
            lc = chunkSrc->getExistingChunk(ChunkPos{ coord.cx, coord.cz });
        }
        if (lc != nullptr) {
            BridgeSubchunkMesh mesh{};
            if (BuildSubchunkMeshFromChunk(chunkSrc, &blockSrc, *lc, coord.cx, coord.cy, coord.cz, mesh)) {
                if (mesh.opaqueIdx.empty() && mesh.cutoutIdx.empty() &&
                    mesh.waterIdx.empty() && mesh.emissiveLights.empty()) {
                    inst->getRuntime()->RemoveSubchunk(coord.cx, coord.cy, coord.cz);
                } else {
                    mesh.urgent = true;
                    inst->getRuntime()->SubmitSubchunkMesh(std::move(mesh));
                }
                std::lock_guard<std::mutex> lk(g_StreamerMutex);
                g_StreamedSubchunks.insert(PackSubchunkId(coord.cx, coord.cy, coord.cz));
                --dirtyBudget;
            }
        }
    }

    if (streamerElapsedMs() >= scanCapMs || (sStreamerCaughtUp && (++sStreamerRecheck % 30u != 0u))) {
        inst->getRuntime()->RecordStreamerMs(streamerElapsedMs());
        return;
    }

    uint32_t budget    = isWarmingUp ? 24u : ((dirtyBudget < 3u) ? 6u : 16u);
    uint32_t submitCap = isWarmingUp ? 6u : ((dirtyBudget < 3u) ? 2u : 3u);

    // 2. Stream full vertical columns around player (radius 8 chunks = 128 blocks XZ)
    constexpr int32_t kRadiusXZ = 8;
    struct Candidate {
        int32_t cx, cy, cz;
        int32_t score;
    };
    static std::vector<Candidate> sBest;
    sBest.clear();
    if (sBest.capacity() < 24u) {
        sBest.reserve(24u);
    }

    {
        std::lock_guard<std::mutex> lk(g_StreamerMutex);
        for (int32_t dz = -kRadiusXZ; dz <= kRadiusXZ; ++dz) {
            if (streamerElapsedMs() >= scanCapMs) break;
            for (int32_t dx = -kRadiusXZ; dx <= kRadiusXZ; ++dx) {
                if (streamerElapsedMs() >= scanCapMs) break;
                const int32_t d2xz = dx * dx + dz * dz;
                if (d2xz > kRadiusXZ * kRadiusXZ + 2) {
                    continue;
                }
                const int32_t cx = pcx + dx;
                const int32_t cz = pcz + dz;
                // Always reach down to Y=48 (cy=3) even when flying at high altitude (Y=150+) so surface ground & emitters stay streamed!
                const int32_t cyMin = std::max(-4, std::min(pcy - 4, 3));
                const int32_t cyMax = std::min(19, std::max(pcy + 8, 9));
                for (int32_t cy = cyMin; cy <= cyMax; ++cy) {
                    const uint64_t key = PackSubchunkId(cx, cy, cz);
                    if (g_StreamedSubchunks.find(key) != g_StreamedSubchunks.end()) {
                        continue;
                    }
                    // Prioritize overhead subchunks above player column to seal ceilings first
                    const int32_t dy = cy - pcy;
                    const int32_t yWeight = (dy >= 0) ? (dy * dy) : (dy * dy * 2 + 4);
                    const int32_t score = d2xz * 3 + yWeight;
                    if (sBest.size() < budget) {
                        sBest.push_back(Candidate{ cx, cy, cz, score });
                    } else {
                        auto worstIt = std::max_element(
                            sBest.begin(), sBest.end(),
                            [](const Candidate& a, const Candidate& b) noexcept { return a.score < b.score; }
                        );
                        if (score < worstIt->score) {
                            *worstIt = Candidate{ cx, cy, cz, score };
                        }
                    }
                }
            }
        }
    }

    std::sort(sBest.begin(), sBest.end(), [](const Candidate& a, const Candidate& b) noexcept {
        return a.score < b.score;
    });

    uint32_t submitted = 0u;
    bool     anyUnloaded = false;
    for (const Candidate& cand : sBest) {
        if (submitted >= submitCap || streamerElapsedMs() >= hardCapMs) break;
        std::shared_ptr<LevelChunk> lc = chunkSrc->getAvailableChunk(ChunkPos{ cand.cx, cand.cz });
        if (lc == nullptr) {
            anyUnloaded = true;
            continue;
        }
        const int32_t minCy = lc->mMin->y >> 4;
        const int32_t maxCy = (lc->mMax->y - 1) >> 4;
        if (cand.cy < minCy || cand.cy > maxCy) {
            std::lock_guard<std::mutex> lk(g_StreamerMutex);
            g_StreamedSubchunks.insert(PackSubchunkId(cand.cx, cand.cy, cand.cz));
            continue;
        }

        BridgeSubchunkMesh mesh{};
        if (BuildSubchunkMeshFromChunk(chunkSrc, &blockSrc, *lc, cand.cx, cand.cy, cand.cz, mesh)) {
            const bool hasGeom = (!mesh.opaqueIdx.empty() || !mesh.cutoutIdx.empty() ||
                                  !mesh.waterIdx.empty() || !mesh.emissiveLights.empty());
            if (hasGeom) {
                inst->getRuntime()->SubmitSubchunkMesh(std::move(mesh));
                ++submitted;
                if (!g_StreamerDiagLogged.exchange(true)) {
                    char sBuf[192]{};
                    std::snprintf(
                        sBuf, sizeof(sBuf),
                        "[STREAMER] full-column active playerChunk=(%d,%d,%d) first=(%d,%d,%d)",
                        pcx, pcy, pcz, cand.cx, cand.cy, cand.cz
                    );
                    inst->getRuntime()->LogCalibrationLine(sBuf);
                }
            }
            std::lock_guard<std::mutex> lk(g_StreamerMutex);
            g_StreamedSubchunks.insert(PackSubchunkId(cand.cx, cand.cy, cand.cz));
        }
    }
    if (sBest.empty() && !anyUnloaded) {
        sStreamerCaughtUp = true;
    }
    inst->getRuntime()->RecordStreamerMs(streamerElapsedMs());
}

void SyncDynamicEntities(VanillaRTMod* inst, Dimension* dim, const float camPos[3], float partialTick, uint64_t frameSeq) {
    if (inst == nullptr || inst->getRuntime() == nullptr || dim == nullptr) {
        return;
    }

    struct PrevEntState {
        float x, y, z;
        float yaw;
        bool  hasYaw;
    };
    static std::unordered_set<uint64_t>               sActiveEntities;
    static std::unordered_map<uint64_t, PrevEntState> sPrevEntityPos;
    static uint64_t                                   sLastSyncSeq = 0u;
    static std::atomic<bool>                          sEntityDiagLogged{ false };
    static std::atomic<bool>                          sEntityMvDiagLogged{ false };

    if (frameSeq != 0u && frameSeq == sLastSyncSeq) {
        return;
    }
    sLastSyncSeq = frameSeq;

    std::unordered_set<uint64_t> seenThisFrame;
    std::unordered_set<uint64_t> seenMotionIds;
    seenThisFrame.reserve(64u);
    seenMotionIds.reserve(128u);

    struct EntCand {
        uint64_t id;
        float    distSq;
        float    xform[12];
    };
    struct MotionCand {
        float                 distSq;
        BridgeEntityMotionBox box;
    };
    std::vector<EntCand>    cands;
    std::vector<MotionCand> motionCands;
    cands.reserve(64u);
    motionCands.reserve(128u);

    const auto& actorMap = *dim->mActorIDEntityIDMap;
    for (const auto& [actorUid, weakRef] : actorMap) {
        (void)weakRef;
        Actor* actor = dim->fetchEntity(actorUid, false);
        if (actor == nullptr || actor->isInvisible()) {
            continue;
        }
        const AABB& box = actor->getAABB();
        if (!std::isfinite(box.min.x) || !std::isfinite(box.min.y) || !std::isfinite(box.min.z) ||
            !std::isfinite(box.max.x) || !std::isfinite(box.max.y) || !std::isfinite(box.max.z)) {
            continue;
        }
        const float dx = box.max.x - box.min.x;
        const float dy = box.max.y - box.min.y;
        const float dz = box.max.z - box.min.z;
        if (dx < 0.18f || dy < 0.18f || dz < 0.18f || dx > 8.0f || dy > 8.0f || dz > 8.0f) {
            continue;
        }
        const float aabbCx = 0.5f * (box.min.x + box.max.x);
        const float aabbCy = 0.5f * (box.min.y + box.max.y);
        const float aabbCz = 0.5f * (box.min.z + box.max.z);
        const float rx = aabbCx - camPos[0];
        const float ry = aabbCy - camPos[1];
        const float rz = aabbCz - camPos[2];
        const float d2 = rx * rx + ry * ry + rz * rz;
        if (d2 > 160.0f * 160.0f) {
            continue;
        }
        uint64_t eid = 0u;
        std::memcpy(&eid, &actorUid, sizeof(uint64_t));
        if (eid == 0u) {
            continue;
        }

        // Exact sub-frame interpolated render position + head/body look yaw for crisp per-entity motion vectors!
        const Vec3 interpPos = actor->getInterpolatedPosition(partialTick);
        float curX = aabbCx;
        float curY = aabbCy;
        float curZ = aabbCz;
        if (std::isfinite(interpPos.x) && std::isfinite(interpPos.y) && std::isfinite(interpPos.z)) {
            curX = interpPos.x;
            curY = interpPos.y + dy * 0.5f;
            curZ = interpPos.z;
        }
        const Vec3 lookVec = actor->getHeadLookVector(partialTick);
        bool  hasCurYaw = false;
        float curYaw    = 0.0f;
        if (std::isfinite(lookVec.x) && std::isfinite(lookVec.z) &&
            (lookVec.x * lookVec.x + lookVec.z * lookVec.z) > 1e-4f) {
            curYaw    = std::atan2(lookVec.x, lookVec.z);
            hasCurYaw = true;
        }
        seenMotionIds.insert(eid);
        auto prevIt = sPrevEntityPos.find(eid);
        if (prevIt != sPrevEntityPos.end()) {
            const float mvx = curX - prevIt->second.x;
            const float mvy = curY - prevIt->second.y;
            const float mvz = curZ - prevIt->second.z;
            const float mvLenSq = mvx * mvx + mvy * mvy + mvz * mvz;
            float yawDelta = 0.0f;
            if (hasCurYaw && prevIt->second.hasYaw) {
                yawDelta = curYaw - prevIt->second.yaw;
                constexpr float kPi = 3.14159265f;
                if (yawDelta >  kPi) yawDelta -= 2.0f * kPi;
                if (yawDelta < -kPi) yawDelta += 2.0f * kPi;
                if (std::abs(yawDelta) > 0.75f) yawDelta = 0.0f; // reject sudden snap/teleport turn
            }
            if ((mvLenSq > 1e-8f || std::abs(yawDelta) > 0.0015f) && mvLenSq < 64.0f) { // ignore teleports > 8m/frame
                BridgeEntityMotionBox mb{};
                mb.center[0]    = curX;
                mb.center[1]    = curY;
                mb.center[2]    = curZ;
                // Generous padding (+0.75m XZ, +0.50m Y) covers overhanging horse heads, necks, tails & limbs
                mb.halfExtentXZ = std::max(dx, dz) * 0.5f + 0.75f;
                mb.delta[0]     = mvx;
                mb.delta[1]     = mvy;
                mb.delta[2]     = mvz;
                mb.halfExtentY  = dy * 0.5f + 0.50f;
                mb.yawDelta     = yawDelta;
                motionCands.push_back(MotionCand{ d2, mb });
            }
            prevIt->second = PrevEntState{ curX, curY, curZ, curYaw, hasCurYaw };
        } else {
            sPrevEntityPos.emplace(eid, PrevEntState{ curX, curY, curZ, curYaw, hasCurYaw });
        }

        // Keep TLAS shadow boxes within 64 blocks; center & inset cleanly inside rotated entity torsos
        if (d2 > 64.0f * 64.0f) {
            continue;
        }
        const float sx = dx * 0.68f;
        const float sy = dy * 0.84f;
        const float sz = dz * 0.68f;
        const float tx = curX - sx * 0.5f;
        const float ty = curY - sy * 0.5f;
        const float tz = curZ - sz * 0.5f;
        EntCand c{};
        c.id        = eid;
        c.distSq    = d2;
        c.xform[0]  = sx;   c.xform[1]  = 0.0f; c.xform[2]  = 0.0f; c.xform[3]  = tx;
        c.xform[4]  = 0.0f; c.xform[5]  = sy;   c.xform[6]  = 0.0f; c.xform[7]  = ty;
        c.xform[8]  = 0.0f; c.xform[9]  = 0.0f; c.xform[10] = sz;   c.xform[11] = tz;
        cands.push_back(c);
    }

    for (auto it = sPrevEntityPos.begin(); it != sPrevEntityPos.end();) {
        if (seenMotionIds.find(it->first) == seenMotionIds.end()) {
            it = sPrevEntityPos.erase(it);
        } else {
            ++it;
        }
    }

    if (motionCands.size() > 128u) {
        std::partial_sort(
            motionCands.begin(), motionCands.begin() + 128u, motionCands.end(),
            [](const MotionCand& lhs, const MotionCand& rhs) noexcept { return lhs.distSq < rhs.distSq; }
        );
        motionCands.resize(128u);
    }
    std::vector<BridgeEntityMotionBox> uploadBoxes;
    uploadBoxes.reserve(motionCands.size());
    for (const MotionCand& mc : motionCands) {
        uploadBoxes.push_back(mc.box);
    }
    inst->getRuntime()->UpdateEntityMotionBoxes(
        uploadBoxes.empty() ? nullptr : uploadBoxes.data(),
        static_cast<uint32_t>(uploadBoxes.size())
    );
    if (!uploadBoxes.empty() && !sEntityMvDiagLogged.exchange(true)) {
        char mBuf[192]{};
        std::snprintf(
            mBuf, sizeof(mBuf),
            "[ENTITY_MV] moving=%zu total=%zu firstPos=(%.2f,%.2f,%.2f) delta=(%.4f,%.4f,%.4f) yawD=%.4f",
            uploadBoxes.size(), actorMap.size(),
            uploadBoxes[0].center[0], uploadBoxes[0].center[1], uploadBoxes[0].center[2],
            uploadBoxes[0].delta[0], uploadBoxes[0].delta[1], uploadBoxes[0].delta[2],
            uploadBoxes[0].yawDelta
        );
        inst->getRuntime()->LogCalibrationLine(mBuf);
    }

    if (cands.size() > 64u) {
        std::partial_sort(
            cands.begin(), cands.begin() + 64u, cands.end(),
            [](const EntCand& lhs, const EntCand& rhs) noexcept { return lhs.distSq < rhs.distSq; }
        );
        cands.resize(64u);
    }

    for (const EntCand& c : cands) {
        const bool isNew = (sActiveEntities.find(c.id) == sActiveEntities.end());
        inst->getRuntime()->UpdateDynamicEntity(c.id, c.xform, isNew);
        seenThisFrame.insert(c.id);
        if (isNew) {
            sActiveEntities.insert(c.id);
        }
    }

    for (auto it = sActiveEntities.begin(); it != sActiveEntities.end();) {
        if (seenThisFrame.find(*it) == seenThisFrame.end()) {
            inst->getRuntime()->RemoveDynamicEntity(*it);
            it = sActiveEntities.erase(it);
        } else {
            ++it;
        }
    }

    if (!cands.empty() && !sEntityDiagLogged.exchange(true)) {
        char eBuf[192]{};
        std::snprintf(
            eBuf, sizeof(eBuf),
            "[ENTITY_SYNC] active=%zu mapTotal=%zu first=(%.2f,%.2f,%.2f) size=(%.2f,%.2f,%.2f)",
            cands.size(), actorMap.size(),
            cands[0].xform[3], cands[0].xform[7], cands[0].xform[11],
            cands[0].xform[0], cands[0].xform[5], cands[0].xform[10]
        );
        inst->getRuntime()->LogCalibrationLine(eBuf);
    }
}

LL_TYPE_INSTANCE_HOOK(
    LocalPlayerTurnHook,
    ll::memory::HookPriority::Highest,
    LocalPlayer,
    &LocalPlayer::localPlayerTurn,
    void,
    Vec2 const& deltaRot
) {
    if (auto* inst = VanillaRTMod::tryGetInstance(); inst != nullptr && inst->getRuntime() != nullptr && inst->getRuntime()->IsOverlayMenuOpen()) {
        return; // Lock camera rotation while F8 menu is open
    }
    origin(deltaRot);
}

LL_TYPE_INSTANCE_HOOK(
    MouseDeviceFeedHook,
    ll::memory::HookPriority::Highest,
    MouseDevice,
    &MouseDevice::feed,
    void,
    char  actionButtonId,
    schar buttonData,
    short x,
    short y,
    short dx,
    short dy,
    bool  forceMotionlessPointer
) {
    if (auto* inst = VanillaRTMod::tryGetInstance(); inst != nullptr && inst->getRuntime() != nullptr && inst->getRuntime()->IsOverlayMenuOpen()) {
        return; // Suppress game mouse clicks/scroll/look while F8 menu is open
    }
    origin(actionButtonId, buttonData, x, y, dx, dy, forceMotionlessPointer);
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
    const Vec3 fallback  = *this->mCameraPos;
    const Vec3 targetPos = *this->mCameraTargetPos;
    CamEntry   entry;
    if (BuildCamEntry(camera, &fallback, entry)) {
        entry.target[0]   = targetPos.x;
        entry.target[1]   = targetPos.y;
        entry.target[2]   = targetPos.z;
        entry.partialTick = a;
        {
            std::lock_guard<std::mutex> lock(g_CamRingMutex);
            entry.seq                           = ++g_CamSeqCounter;
            g_CamRing[entry.seq % kCamRingSize] = entry;
        }
        g_SetupCameraActive.store(true, std::memory_order_relaxed);
        g_ClientDimension.store(this->mDimension, std::memory_order_relaxed);
        if (!g_RenderHookInstalled.load(std::memory_order_relaxed) &&
            !g_RenderHookSeen.load(std::memory_order_relaxed)) {
            ApplyCamEntry(inst, entry);
            SyncDynamicEntities(inst, this->mDimension, entry.pos, a, entry.seq);
        }
        PushEnvironmentToRuntime(inst, this->mDimension, a, entry.pos);
        // Feed exact eye medium (0=air, 1=water, 2=lava) for native HLSL Stage D underwater FX (decoupled from Arke!)
        if (this->mDimension != nullptr) {
            const BlockSource& bs = this->mDimension->getBlockSourceFromMainChunkSource();
            const BlockPos eyeBp{
                static_cast<int>(std::floor(entry.pos[0])),
                static_cast<int>(std::floor(entry.pos[1])),
                static_cast<int>(std::floor(entry.pos[2]))
            };
            core::SettingsStore::Instance().SetEyeMedium(DetectEyeMedium(bs, eyeBp));
        }
        TickFullColumnWorldStreamer(inst, this->mDimension, entry.pos);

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
        const float pArr[3] = { pos.x, pos.y, pos.z };
        PushEnvironmentToRuntime(inst, this->mDimension, 0.0f, pArr);
    }
}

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

            const CamEntry& chosen = (best.seq != 0u && bestCost < 4.0f) ? best : newestEntry;
            if (chosen.seq != 0u) {
                if (chosen.seq != g_LastAppliedSeq) {
                    ApplyCamEntry(inst, chosen);
                    g_LastAppliedSeq = chosen.seq;
                    // Run entity sync strictly 1:1 with main rendered frames (never twice per frame via setupCamera!)
                    SyncDynamicEntities(
                        inst, g_ClientDimension.load(std::memory_order_relaxed),
                        chosen.pos, chosen.partialTick, chosen.seq
                    );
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

    // Route rebuilt subchunks directly through the unified game-thread voxel/emitter builder
    // (skipping dead tessellator vertex/index copying on chunk builder worker threads).
    QueueDirtySubchunk(cx, cy, cz, true);
}

LL_TYPE_INSTANCE_HOOK(
    DimensionOnBlockChangedHook,
    ll::memory::HookPriority::Low,
    Dimension,
    &Dimension::$onBlockChanged,
    void,
    BlockSource&                 source,
    BlockPos const&              pos,
    uint                         layer,
    Block const&                 block,
    Block const&                 oldBlock,
    int                          updateFlags,
    ActorBlockSyncMessage const* syncMsg,
    BlockChangedEventTarget      eventTarget,
    Actor*                       blockChangeSource
) {
    origin(source, pos, layer, block, oldBlock, updateFlags, syncMsg, eventTarget, blockChangeSource);

    (void)g_ClientDimension.load(std::memory_order_relaxed);

    const int32_t cx = pos.x >> 4;
    const int32_t cy = pos.y >> 4;
    const int32_t cz = pos.z >> 4;
    auto queueNowAndDelayed = [](int32_t qx, int32_t qy, int32_t qz) {
        QueueDirtySubchunk(qx, qy, qz, true);
        std::lock_guard<std::mutex> lk(g_StreamerMutex);
        if (g_DelayedDirtySubchunks.size() < 256u) {
            g_DelayedDirtySubchunks.push_back(DelayedDirtySubchunk{ SubchunkCoord{ qx, qy, qz }, 4u });
        }
    };

    queueNowAndDelayed(cx, cy, cz);

    const int lx = pos.x & 15;
    const int ly = pos.y & 15;
    const int lz = pos.z & 15;
    if (lx == 0)  queueNowAndDelayed(cx - 1, cy, cz);
    if (lx == 15) queueNowAndDelayed(cx + 1, cy, cz);
    if (ly == 0)  queueNowAndDelayed(cx, cy - 1, cz);
    if (ly == 15) queueNowAndDelayed(cx, cy + 1, cz);
    if (lz == 0)  queueNowAndDelayed(cx, cy, cz - 1);
    if (lz == 15) queueNowAndDelayed(cx, cy, cz + 1);
}

LL_TYPE_INSTANCE_HOOK(
    RenderChunkGeometryResetHook,
    ll::memory::HookPriority::Low,
    RenderChunkGeometry,
    &RenderChunkGeometry::reset,
    void
) {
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
    const int buildHookRc    = RenderChunkBuilderBuildHook::hook(false);
    const int resetHookRc    = RenderChunkGeometryResetHook::hook(false);
    const int blkChgHookRc   = DimensionOnBlockChangedHook::hook(false);
    const int turnHookRc     = LocalPlayerTurnHook::hook(false);
    const int mouseFeedRc    = MouseDeviceFeedHook::hook(false);
    g_RenderHookInstalled.store(renderHookRc == 0, std::memory_order_relaxed);
    {
        char buf[256]{};
        std::snprintf(
            buf, sizeof(buf),
            "[VanillaRT] Hooks cam=%d setupCam=%d renderCam=%d chunkBuild=%d chunkReset=%d blkChg=%d turn=%d mouseFeed=%d",
            camHookRc, setupCamHookRc, renderHookRc, buildHookRc, resetHookRc, blkChgHookRc, turnHookRc, mouseFeedRc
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
    // Fast-path during Alt-F4 / ExitProcess: avoid FlushFileBuffers, hook thread-suspension,
    // and D3D12 COM teardown while Windows is already terminating the process.
    using RtlDllShutdownInProgressFn = BOOLEAN(NTAPI*)();
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        auto fn = reinterpret_cast<RtlDllShutdownInProgressFn>(GetProcAddress(ntdll, "RtlDllShutdownInProgress"));
        if (fn != nullptr && fn() != 0) {
            return true;
        }
    }

    WriteBootTrace("[VanillaRT] disable() enter");
    auto& logger = getSelf().getLogger();
    logger.info("VanillaRT: disabling hooks and releasing D3D12/Streamline resources");

    MouseDeviceFeedHook::unhook(false);
    LocalPlayerTurnHook::unhook(false);
    DimensionOnBlockChangedHook::unhook(false);
    RenderChunkGeometryResetHook::unhook(false);
    RenderChunkBuilderBuildHook::unhook(false);
    LevelRendererCameraRenderHook::unhook(false);
    LevelRendererPlayerSetupCameraHook::unhook(false);
    LevelRendererCameraPreRenderHook::unhook(false);

    if (mRuntime) {
        mRuntime->Disable();
    }

    {
        std::lock_guard<std::mutex> lk(g_StreamerMutex);
        g_StreamedSubchunks.clear();
        g_DirtySubchunkSet.clear();
        g_DirtySubchunks.clear();
        g_DelayedDirtySubchunks.clear();
        g_ClientDimension.store(nullptr, std::memory_order_relaxed);
    }
    {
        std::lock_guard<std::mutex> lk(g_ShapeCacheMutex);
        g_ShapeCache.clear();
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