#include "standalone/StandaloneWorldAdapter.h"
#include "interop/BedrockHostApiV1.h"
#include "standalone/StandaloneChunkStreamer.h"
#include "interop/InteropHost.h"
#include "core/BiomeAtmosphere.h"
#include "core/CloudShapeStore.h"
#include "core/SettingsStore.h"
#include "hook/D3D12Runtime.h"

#include <MinHook.h>
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <array>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include "core/LogDir.h"
#include <vector>

namespace vibrantpt::standalone {

namespace {

struct HookSlot {
    void* target = nullptr;
    void* detour = nullptr;
};

std::vector<HookSlot> g_Hooks;

using FnSetupCamera     = void(__fastcall*)(void* self, void* camera, float partialTick);
using FnPreRenderUpdate = void(__fastcall*)(void* self, void* screenContext, void* params);
using FnRenderCamera    = void(__fastcall*)(void* self, void* actorCtx, const void* renderObj, void* ci);
using FnLocalPlayerTurn = void(__fastcall*)(void* self, const float* deltaRot);
using FnMouseFeed       = void(__fastcall*)(void* self, char actionId, signed char btnData, short x, short y, short dx, short dy, bool motionless);
using FnDimOnBlockChanged = void(__fastcall*)(void* self, void* src, const int32_t* pos, uint32_t layer, const void* blk, const void* oldBlk, int flags, const void* syncMsg, int evtTarget, void* changeSrc);

[[maybe_unused]] FnSetupCamera     g_OrigSetupCamera     = nullptr;
FnPreRenderUpdate g_OrigPreRenderUpdate = nullptr;
FnRenderCamera    g_OrigRenderCamera    = nullptr;
FnLocalPlayerTurn g_OrigLocalPlayerTurn = nullptr;
FnMouseFeed       g_OrigMouseFeed       = nullptr;
FnDimOnBlockChanged g_OrigDimOnBlockChanged = nullptr;
std::atomic<int32_t> g_ActorCompOff{ -1 };

RuntimeBridge*       g_Bridge  = nullptr;
BedrockStructOffsets g_Structs{};
void (*g_Log)(const char*) = nullptr;
std::atomic<bool>    g_WorldActive{ false };
std::atomic<bool>    g_SetupCameraActive{ false };
std::atomic<bool>    g_C2ProbeDone{ false };
inline unsigned long long SafeAddrToRva(uintptr_t a, uintptr_t b) noexcept { return (a > b && (a - b) < 0x20000000ull) ? static_cast<unsigned long long>(a - b) : 0ull; }
uint32_t             g_CamFrameCount = 0u;
uint32_t             g_CamFailCount  = 0u;
bool                 g_WarnedCam     = false;

struct CamDiag {
    int        reason = 0;
    const void* wsCam = nullptr;
    uint64_t   viewQ[5]{};
    uint64_t   projQ[5]{};
    float      pos[3]{};
    float      aspect = 0.0f;
    float      fov    = 0.0f;
    float      zNear  = 0.0f;
    float      zFar   = 0.0f;
    float      p0     = 0.0f;
    float      p5     = 0.0f;
    float      p10    = 0.0f;
    float      p11    = 0.0f;
    float      p14    = 0.0f;
    float      p15    = 0.0f;
};

struct CamExtract {
    float view[16]{};
    float proj[16]{};
    float pos[3]{};
    float nearP         = 0.05f;
    float farP          = 512.0f;
    float fov           = 1.22173048f;
    float aspect        = 16.0f / 9.0f;
    bool  depthInverted = false;
};

bool IsFinite3(const float* p) noexcept {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

bool TryReadMatrixStackTop(const uint8_t* stackBase, float out16[16]) noexcept {
    if (stackBase == nullptr) return false;
    __try {
        // MatrixStack::stack is std::deque<Matrix> (40 bytes, sizeof(Matrix)==64 => _DEQUESIZ==1).
        // MSVC _MD layout: _Myproxy (+0), _Map (+8), _Mapsize (+16), _Myoff (+24), _Mysize (+32).
        const auto* const* map     = *reinterpret_cast<const uint8_t* const* const*>(stackBase + 8u);
        const size_t       mapSize = *reinterpret_cast<const size_t*>(stackBase + 16u);
        const size_t       myOff   = *reinterpret_cast<const size_t*>(stackBase + 24u);
        const size_t       mySize  = *reinterpret_cast<const size_t*>(stackBase + 32u);
        if (map == nullptr || mapSize == 0u || mySize == 0u || mySize > 4096u) return false;
        const size_t idx = (myOff + mySize - 1u) % mapSize;
        const uint8_t* topPtr = map[idx];
        if (topPtr == nullptr) return false;
        std::memcpy(out16, topPtr, 64u);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryExtractCamera(
    const void*               fallbackPosPtr,
    const void*               mceCam,
    const BedrockStructOffsets& st,
    CamExtract&               out,
    CamDiag*                  diag = nullptr
) noexcept {
    if (diag != nullptr) {
        *diag = {};
        diag->wsCam = mceCam;
    }
    if (mceCam == nullptr) {
        if (diag != nullptr) diag->reason = 1;
        return false;
    }
    __try {
        const auto* cam = static_cast<const uint8_t*>(mceCam);
        if (diag != nullptr) {
            std::memcpy(diag->viewQ, cam + st.camViewMatrixStack, 40u);
            std::memcpy(diag->projQ, cam + st.camProjMatrixStack, 40u);
            std::memcpy(diag->pos, cam + st.camPosition, 12u);
            diag->aspect = *reinterpret_cast<const float*>(cam + st.camAspectRatio);
            diag->fov    = *reinterpret_cast<const float*>(cam + st.camFov);
            diag->zNear  = *reinterpret_cast<const float*>(cam + st.camZNear);
            diag->zFar   = *reinterpret_cast<const float*>(cam + st.camZFar);
        }

        if (!TryReadMatrixStackTop(cam + st.camViewMatrixStack, out.view)) {
            if (diag != nullptr) diag->reason = 2;
            return false;
        }
        if (!TryReadMatrixStackTop(cam + st.camProjMatrixStack, out.proj)) {
            if (diag != nullptr) diag->reason = 3;
            return false;
        }
        if (diag != nullptr) {
            diag->p0  = out.proj[0];
            diag->p5  = out.proj[5];
            diag->p10 = out.proj[10];
            diag->p11 = out.proj[11];
            diag->p14 = out.proj[14];
            diag->p15 = out.proj[15];
        }

        if (std::abs(out.proj[15]) > 1e-4f || std::abs(out.proj[11]) < 0.5f ||
            std::abs(out.proj[0]) < 1e-4f || std::abs(out.proj[5]) < 1e-4f) {
            if (diag != nullptr) diag->reason = 4;
            return false;
        }

        // w38: mWorldSpaceCamera stores OpenGL [-1, 1] NDC-Z (proj[14] = -2n = -0.050 for n = 0.025),
        // while RenderDragon D3D12 opaqueDepth stores [0, 1] (verified in DeferredMixedResolutionSurfaceRadiance DXIL).
        // Remap row-vector column 2 (z_clip_d3d = 0.5 * z_clip_gl + 0.5 * w_clip) so invViewProj, DLSS-RR, and nearP match [0, 1].
        out.proj[2]  = 0.5f * out.proj[2]  + 0.5f * out.proj[3];
        out.proj[6]  = 0.5f * out.proj[6]  + 0.5f * out.proj[7];
        out.proj[10] = 0.5f * out.proj[10] + 0.5f * out.proj[11];
        out.proj[14] = 0.5f * out.proj[14] + 0.5f * out.proj[15];

        const bool hasViewTrans =
            (std::abs(out.view[12]) > 1e-4f || std::abs(out.view[13]) > 1e-4f || std::abs(out.view[14]) > 1e-4f);
        if (hasViewTrans) {
            out.pos[0] = -(out.view[0] * out.view[12] + out.view[1] * out.view[13] + out.view[2] * out.view[14]);
            out.pos[1] = -(out.view[4] * out.view[12] + out.view[5] * out.view[13] + out.view[6] * out.view[14]);
            out.pos[2] = -(out.view[8] * out.view[12] + out.view[9] * out.view[13] + out.view[10] * out.view[14]);
            if (!IsFinite3(out.pos)) {
                if (diag != nullptr) diag->reason = 5;
                return false;
            }
        } else {
            const auto* cpos = reinterpret_cast<const float*>(cam + st.camPosition);
            const auto* fpos = static_cast<const float*>(fallbackPosPtr);
            if (IsFinite3(cpos) && (cpos[0] * cpos[0] + cpos[1] * cpos[1] + cpos[2] * cpos[2]) > 1e-4f) {
                std::memcpy(out.pos, cpos, 12u);
            } else if (fpos != nullptr && IsFinite3(fpos) && (fpos[0] * fpos[0] + fpos[1] * fpos[1] + fpos[2] * fpos[2]) > 1e-4f) {
                std::memcpy(out.pos, fpos, 12u);
            } else {
                if (diag != nullptr) diag->reason = 6;
                return false;
            }
            out.view[12] = -(out.pos[0] * out.view[0] + out.pos[1] * out.view[4] + out.pos[2] * out.view[8]);
            out.view[13] = -(out.pos[0] * out.view[1] + out.pos[1] * out.view[5] + out.pos[2] * out.view[9]);
            out.view[14] = -(out.pos[0] * out.view[2] + out.pos[1] * out.view[6] + out.pos[2] * out.view[10]);
        }

        out.aspect = *reinterpret_cast<const float*>(cam + st.camAspectRatio);
        out.fov    = *reinterpret_cast<const float*>(cam + st.camFov);
        out.nearP  = *reinterpret_cast<const float*>(cam + st.camZNear);
        out.farP   = *reinterpret_cast<const float*>(cam + st.camZFar);

        if (out.fov > 3.2f) out.fov *= 0.0174532925f;

        // mWorldSpaceCamera often leaves scalar mFov/mAspectRatio/mZNear/mZFar zeroed;
        // derive them directly from the validated perspective projection matrix (matching StandaloneEntry.cpp fallback).
        if (!std::isfinite(out.fov) || out.fov <= 0.15f || out.fov >= 3.1f) {
            const float derivedFov = 2.0f * std::atan(1.0f / std::max(std::abs(out.proj[5]), 1e-4f));
            out.fov = (std::isfinite(derivedFov) && derivedFov > 0.15f && derivedFov < 3.1f) ? derivedFov : 1.22173048f;
        }
        if (!std::isfinite(out.aspect) || out.aspect <= 0.1f || out.aspect > 10.0f) {
            const float derivedAsp = std::abs(out.proj[5] / out.proj[0]);
            out.aspect = (std::isfinite(derivedAsp) && derivedAsp > 0.1f && derivedAsp < 10.0f) ? derivedAsp : (16.0f / 9.0f);
        }
        out.depthInverted = (out.proj[14] > 0.0f);
        if (!std::isfinite(out.nearP) || !std::isfinite(out.farP) || out.nearP <= 0.001f || out.farP <= out.nearP) {
            float n = 0.0f;
            float f = 0.0f;
            if (out.depthInverted) {
                if (std::abs(out.proj[10]) > 1e-6f && std::abs(out.proj[10] + 1.0f) > 1e-6f) {
                    n = out.proj[14] / (out.proj[10] + 1.0f);
                    f = out.proj[14] / out.proj[10];
                }
            } else {
                if (std::abs(out.proj[10]) > 1e-6f && std::abs(out.proj[10] + 1.0f) > 1e-6f) {
                    n = out.proj[14] / out.proj[10];
                    f = out.proj[14] / (out.proj[10] + 1.0f);
                }
            }
            if (std::isfinite(n) && std::isfinite(f) && n > 0.001f && f > n) {
                out.nearP = n;
                out.farP  = f;
            } else {
                out.nearP = 0.05f;
                out.farP  = 512.0f;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (diag != nullptr) diag->reason = 9;
        return false;
    }
}

bool TryReadEnvironment(
    const void*               lrcSelf,
    const BedrockStructOffsets& st,
    int&                      outDimId,
    float&                    outRain,
    float&                    outThunder,
    float&                    outTimeOfDay,
    float&                    outMoonPhaseNorm,
    void*&                    outChunkSrc
) noexcept {
    outDimId         = 0;
    outRain          = 0.0f;
    outThunder       = 0.0f;
    outTimeOfDay     = 0.25f;
    outMoonPhaseNorm = 0.0f;
    outChunkSrc      = nullptr;
    if (lrcSelf == nullptr) return false;
    __try {
        const auto* dim = *reinterpret_cast<const uint8_t* const*>(static_cast<const uint8_t*>(lrcSelf) + st.lrcDimension);
        if (dim == nullptr) return false;

        outChunkSrc = *reinterpret_cast<void* const*>(dim + st.dimChunkSource);

        // Verified 1.26.7003.0 Dimension::vtbl[3] (+0x18): void(__fastcall*)(const void* dim, int* outDimId)
        using FnGetDimId = void(__fastcall*)(const void* dim, int* outDimId);
        void* const* dimVtbl = *reinterpret_cast<void* const* const*>(dim);
        if (dimVtbl != nullptr && g_Log != nullptr && !g_C2ProbeDone.exchange(true, std::memory_order_acq_rel)) {
            const uintptr_t mb = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const uintptr_t va = reinterpret_cast<uintptr_t>(dimVtbl);
            char c2b[384]{};
            if (va > mb && (va - mb) < 0x20000000ull) {
                std::snprintf(c2b, sizeof(c2b), "[C2_PROBE] DimVt=0x%llX s3=0x%llX s12=0x%llX s13=0x%llX s14=0x%llX s15=0x%llX",
                    static_cast<unsigned long long>(va - mb), SafeAddrToRva(reinterpret_cast<uintptr_t>(dimVtbl[3]), mb),
                    SafeAddrToRva(reinterpret_cast<uintptr_t>(dimVtbl[12]), mb), SafeAddrToRva(reinterpret_cast<uintptr_t>(dimVtbl[13]), mb),
                    SafeAddrToRva(reinterpret_cast<uintptr_t>(dimVtbl[14]), mb), SafeAddrToRva(reinterpret_cast<uintptr_t>(dimVtbl[15]), mb));
                g_Log(c2b);
            }
            for (uint32_t off = 8u; off <= 0x240u; off += 8u) {
                const uintptr_t q = *reinterpret_cast<const uintptr_t*>(dim + off);
                if (q > mb + 0x10000000ull && q < mb + 0x138C0000ull && (q & 7u) == 0u) {
                    const uintptr_t fn0 = *reinterpret_cast<const uintptr_t*>(q);
                    if (fn0 > mb + 0x1000ull && fn0 < mb + 0x100CC000ull) {
                        std::snprintf(c2b, sizeof(c2b), "[C2_PROBE] DimSubVt+0x%X = 0x%llX (s0=0x%llX)", off, static_cast<unsigned long long>(q - mb), static_cast<unsigned long long>(fn0 - mb));
                        g_Log(c2b);
                    }
                }
            }
            std::snprintf(c2b, sizeof(c2b), "[C2_PROBE] ActorMapSz: +0x210=%llu +0x218=%llu +0x220=%llu",
                static_cast<unsigned long long>(*reinterpret_cast<const uint64_t*>(dim + 0x220u)),
                static_cast<unsigned long long>(*reinterpret_cast<const uint64_t*>(dim + 0x228u)),
                static_cast<unsigned long long>(*reinterpret_cast<const uint64_t*>(dim + 0x230u)));
            g_Log(c2b);
        }
        if (dimVtbl != nullptr && dimVtbl[st.dimGetDimIdVidx] != nullptr) {
            int dimTmp = 0;
            reinterpret_cast<FnGetDimId>(dimVtbl[st.dimGetDimIdVidx])(dim, &dimTmp);
            if (dimTmp >= 0 && dimTmp <= 2) {
                outDimId = dimTmp;
            }
        }

        // Verified 1.26.7003.0 Dimension::mLevel (+0xC0) & ILevel::vtbl[133] (+0x428): int64_t(__fastcall*)(const void* level)
        const auto* level = *reinterpret_cast<const uint8_t* const*>(dim + st.dimLevel);
        if (level != nullptr) {
            // Forward client Dimension*/ILevel* to priority-5 BedrockInjector.dll host runtime (zero competing hooks)
            static const BedrockHostApiV1* sHostApi = nullptr;
            static bool sHostQueried = false;
            if (!sHostQueried) {
                sHostQueried = true;
                if (HMODULE hHost = ::GetModuleHandleW(L"BedrockInjector.dll")) {
                    if (auto fn = reinterpret_cast<PFN_BedrockInjector_QueryHostApiV1>(::GetProcAddress(hHost, "BedrockInjector_QueryHostApiV1"))) {
                        sHostApi = fn(BEDROCK_HOST_API_ABI_V1);
                    }
                }
            }
            if (sHostApi != nullptr && sHostApi->NotifyActiveDimension != nullptr) {
                static const void* sLastHostDim = nullptr;
                static const void* sLastHostLvl = nullptr;
                static int32_t     sLastHostDimId = -999;
                if (dim != sLastHostDim || level != sLastHostLvl || outDimId != sLastHostDimId) {
                    sLastHostDim   = dim;
                    sLastHostLvl   = level;
                    sLastHostDimId = outDimId;
                    sHostApi->NotifyActiveDimension(
                        const_cast<void*>(static_cast<const void*>(dim)),
                        const_cast<void*>(static_cast<const void*>(level)),
                        outDimId
                    );
                }
            }
            using FnGetTime = int64_t(__fastcall*)(const void* level);
            void* const* lvlVtbl = *reinterpret_cast<void* const* const*>(level);
            if (lvlVtbl != nullptr && lvlVtbl[st.ilevelGetTimeVidx] != nullptr) {
                const int64_t ticks = reinterpret_cast<FnGetTime>(lvlVtbl[st.ilevelGetTimeVidx])(level);
                // Bedrock Dimension::getTimeOfDay() maps tick 6000 (noon) -> 0.0 and tick 0 (sunrise) -> 0.75
                const int64_t dayTick = (((ticks - 6000) % 24000) + 24000) % 24000;
                const int64_t phase   = (((ticks / 24000) % 8) + 8) % 8;
                outTimeOfDay     = static_cast<float>(dayTick) / 24000.0f;
                outMoonPhaseNorm = static_cast<float>(phase) / 8.0f;
            }
        }

        const auto* weather = *reinterpret_cast<const uint8_t* const*>(dim + st.dimWeather);
        if (weather != nullptr) {
            const float r = *reinterpret_cast<const float*>(weather + st.weatherRainLevel);
            const float l = *reinterpret_cast<const float*>(weather + st.weatherLightningLevel);
            if (std::isfinite(r)) outRain = std::clamp(r, 0.0f, 1.0f);
            if (std::isfinite(l)) outThunder = std::clamp(l, 0.0f, 1.0f);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryReadIsShadowPass(const void* renderObj, const BedrockStructOffsets& st) noexcept {
    if (renderObj == nullptr) return false;
    __try {
        // ViewRenderData is inline at renderObj + 0 (w29 verified); do NOT dereference renderObj as a pointer.
        return (*reinterpret_cast<const uint8_t*>(static_cast<const uint8_t*>(renderObj) + st.vrdIsShadowPass)) != 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall DetourLocalPlayerTurn(void* self, const float* deltaRot) {
    if (g_Bridge != nullptr && g_Bridge->IsOverlayMenuOpen()) return;
    g_OrigLocalPlayerTurn(self, deltaRot);
}

void __fastcall DetourMouseFeed(void* self, char actionId, signed char btnData, short x, short y, short dx, short dy, bool motionless) {
    if (g_Bridge != nullptr && g_Bridge->IsOverlayMenuOpen()) return;
    g_OrigMouseFeed(self, actionId, btnData, x, y, dx, dy, motionless);
}


struct RawEntRec { uint64_t uid; void* actor; };

bool TryReadBlockPosSafe(const int32_t* pos, int32_t& bx, int32_t& by, int32_t& bz) noexcept {
    if (pos == nullptr) return false;
    __try {
        bx = pos[0]; by = pos[1]; bz = pos[2];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const void* TryReadDimPtrSafe(const void* lrcSelf, uint32_t dimOff) noexcept {
    if (lrcSelf == nullptr) return nullptr;
    __try {
        return *reinterpret_cast<const void* const*>(static_cast<const uint8_t*>(lrcSelf) + dimOff);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void __fastcall DetourDimOnBlockChanged(
    void* self, void* src, const int32_t* pos, uint32_t layer,
    const void* blk, const void* oldBlk, int flags,
    const void* syncMsg, int evtTarget, void* changeSrc
) {
    g_OrigDimOnBlockChanged(self, src, pos, layer, blk, oldBlk, flags, syncMsg, evtTarget, changeSrc);
    int32_t bx = 0, by = 0, bz = 0;
    if (TryReadBlockPosSafe(pos, bx, by, bz)) {
        StandaloneChunkStreamer::Instance().NotifyBlockChanged(bx, by, bz);
        interop::InteropHost::Instance().NotifyBlockChanged(bx, by, bz, src);
    }
}

std::atomic<uint32_t> g_ActorProbeAttempts{ 0u };
std::atomic<const void*> g_LatestLrcPtr{ nullptr };
std::atomic<float>       g_LatestCamYaw{ 0.0f };
std::atomic<bool>        g_LatestTargetValid{ false };
std::atomic<float>       g_LatestTargetX{ 0.0f };
std::atomic<float>       g_LatestTargetY{ 0.0f };
std::atomic<float>       g_LatestTargetZ{ 0.0f };
std::atomic<int32_t>     g_LrcPlayerOff{ -1 };
std::atomic<uint32_t>    g_LrcPlayerProbeTries{ 0u };

bool CheckActorAtNoSeh(const uint8_t* a, int32_t off, bool validatePages, float outAabb[6], float outPos[3], float& outYaw) noexcept {
    if (validatePages && !vibrantpt::core::IsReadableUserMemory(a + off, 24u, 7u)) return false;
    const auto* svc  = *reinterpret_cast<const float* const*>(a + off);
    const auto* aabb = *reinterpret_cast<const float* const*>(a + off + 8u);
    const auto* rot  = *reinterpret_cast<const float* const*>(a + off + 16u);
    if (!vibrantpt::core::IsLikelyUserPtr(svc, 3u) || !vibrantpt::core::IsLikelyUserPtr(aabb, 3u) || !vibrantpt::core::IsLikelyUserPtr(rot, 3u)) return false;
    if (validatePages) {
        if (!vibrantpt::core::IsReadableUserMemory(svc, 12u, 3u) ||
            !vibrantpt::core::IsReadableUserMemory(aabb, 24u, 3u) ||
            !vibrantpt::core::IsReadableUserMemory(rot, 8u, 3u)) return false;
    }
    float p[3]{ svc[0], svc[1], svc[2] };
    float b[6]{ aabb[0], aabb[1], aabb[2], aabb[3], aabb[4], aabb[5] };
    float r[2]{ rot[0], rot[1] };
    if (!IsFinite3(p) || !IsFinite3(b) || !IsFinite3(b + 3) || !std::isfinite(r[0]) || !std::isfinite(r[1])) return false;
    const float dx = b[3] - b[0], dy = b[4] - b[1], dz = b[5] - b[2];
    if (dx < 0.15f || dy < 0.15f || dz < 0.15f || dx > 8.0f || dy > 8.0f || dz > 8.0f) return false;
    const float cx = 0.5f * (b[0] + b[3]), cz = 0.5f * (b[2] + b[5]);
    if (std::fabs(cx - p[0]) > 1.25f || std::fabs(cz - p[2]) > 1.25f || std::fabs(b[1] - p[1]) > 2.5f) return false;
    if (std::fabs(r[0]) > 180.0f) return false;
    std::memcpy(outAabb, b, 24u);
    std::memcpy(outPos, p, 12u);
    outYaw = r[1] * 0.0174532925f;
    return true;
}

bool TryReadActorGeom(const void* actorPtr, const float camPos[3], float outAabb[6], float outPos[3], float& outYaw) noexcept {
    if (!vibrantpt::core::IsLikelyUserPtr(actorPtr, 7u)) return false;
    const auto* a = static_cast<const uint8_t*>(actorPtr);
    const int32_t cached = g_ActorCompOff.load(std::memory_order_acquire);
    if (cached >= 0) {
        __try {
            return CheckActorAtNoSeh(a, cached, false, outAabb, outPos, outYaw);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    if (g_ActorProbeAttempts.load(std::memory_order_relaxed) >= 64u) return false;
    g_ActorProbeAttempts.fetch_add(1u, std::memory_order_relaxed);
    if (!vibrantpt::core::IsReadableUserMemory(a + 0x100, 0x390u, 7u)) return false;
    for (int32_t off = 0x100; off <= 0x480; off += 8) {
        if (CheckActorAtNoSeh(a, off, true, outAabb, outPos, outYaw)) {
            const float rx = outPos[0] - camPos[0], rz = outPos[2] - camPos[2];
            if (rx * rx + rz * rz < 256.0f * 256.0f) {
                g_ActorCompOff.store(off, std::memory_order_release);
                if (g_Log != nullptr) {
                    char abuf[160]{};
                    std::snprintf(abuf, sizeof(abuf), "[STANDALONE_ACTOR_PROBE] Auto-discovered Actor::mBuiltInComponents at +0x%X", off);
                    g_Log(abuf);
                }
                return true;
            }
        }
    }
    return false;
}

uint32_t TryCollectRawEntities(const void* dimPtr, const BedrockStructOffsets& st, RawEntRec outList[256]) noexcept {
    uint32_t rawCount = 0u;
    if (dimPtr == nullptr) return 0u;
    __try {
        const auto* dim = static_cast<const uint8_t*>(dimPtr);
        void* const* vtbl = *reinterpret_cast<void* const* const*>(dim);
        if (vtbl == nullptr || vtbl[st.dimFetchEntityVidx] == nullptr) return 0u;
        using FnFetchEntity = void*(__fastcall*)(const void* dim, uint64_t actorUid, bool getRemoved);
        auto fnFetch = reinterpret_cast<FnFetchEntity>(vtbl[st.dimFetchEntityVidx]);

        const auto* mapBase = dim + st.dimActorMap;
        const auto* head    = *reinterpret_cast<const uint8_t* const*>(mapBase + 8u);
        const uint64_t sz   = *reinterpret_cast<const uint64_t*>(mapBase + 16u);
        if (head == nullptr || sz == 0ull || sz > 4096ull) return 0u;

        const uint8_t* node = *reinterpret_cast<const uint8_t* const*>(head);
        uint32_t steps = 0u;
        while (node != nullptr && node != head && steps < 512u && rawCount < 256u) {
            const uint64_t uid = *reinterpret_cast<const uint64_t*>(node + 16u);
            if (uid != 0ull) {
                void* act = fnFetch(dim, uid, false);
                if (act != nullptr) {
                    outList[rawCount++] = RawEntRec{ uid, act };
                }
            }
            node = *reinterpret_cast<const uint8_t* const*>(node);
            ++steps;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return rawCount;
    }
    return rawCount;
}

void SyncDynamicEntitiesStandalone(const void* dimPtr, const BedrockStructOffsets& st, const float camPos[3], int dimId) noexcept {
    if (g_Bridge == nullptr || dimPtr == nullptr || camPos == nullptr) return;
    struct PrevState { float x, y, z, yaw; };
    static std::unordered_map<uint64_t, PrevState> sGpuPrev;
    static std::unordered_map<uint64_t, PrevState> sLatest;
    static uint64_t                                sLastConsumedSeq = 0ull;
    static std::unordered_set<uint64_t>            sActive;
    static std::atomic<bool>                       sLoggedFirst{ false };

    // w81: Snapshot actor previous positions ONLY once per rendered GPU frame (when RenderDragonSplice consumes boxes),
    // preventing multi-tick preRenderUpdate calls from overwriting delta to ~0 before the GPU reads g_EntityMotionBoxes.
    const uint64_t curGpuSeq = hook::D3D12Runtime::GetEntityMotionConsumedSeq();
    if (curGpuSeq != sLastConsumedSeq) {
        sGpuPrev         = sLatest;
        sLastConsumedSeq = curGpuSeq;
    }

    RawEntRec rawList[256]{};
    const uint32_t rawCount = TryCollectRawEntities(dimPtr, st, rawList);

    struct EntCand { uint64_t id; float d2; float xf[12]; };
    struct MotCand { float d2; BridgeEntityMotionBox mb; };
    std::vector<EntCand> cands;
    std::vector<MotCand> mots;
    std::vector<BridgeEmissiveLight> dynEmitters;
    std::unordered_set<uint64_t> seen;
    cands.reserve(64u);
    mots.reserve(128u);

    for (uint32_t i = 0u; i < rawCount; ++i) {
        float box[6]{}, pos[3]{}, yaw = 0.0f;
        if (!TryReadActorGeom(rawList[i].actor, camPos, box, pos, yaw)) continue;
        const float dx = box[3] - box[0], dy = box[4] - box[1], dz = box[5] - box[2];
        const float cx = 0.5f * (box[0] + box[3]);
        const float cy = 0.5f * (box[1] + box[4]);
        const float cz = 0.5f * (box[2] + box[5]);
        const float rx = cx - camPos[0], ry = cy - camPos[1], rz = cz - camPos[2];
        const float d2 = rx * rx + ry * ry + rz * rz;
        if (d2 > 160.0f * 160.0f) continue;

        const uint64_t eid = rawList[i].uid;
        seen.insert(eid);
        auto pit = sGpuPrev.find(eid);
        if (pit != sGpuPrev.end()) {
            const float mvx = cx - pit->second.x, mvy = cy - pit->second.y, mvz = cz - pit->second.z;
            const float mv2 = mvx * mvx + mvy * mvy + mvz * mvz;
            float yd = yaw - pit->second.yaw;
            constexpr float kPi = 3.14159265f;
            if (yd >  kPi) yd -= 2.0f * kPi;
            if (yd < -kPi) yd += 2.0f * kPi;
            if (std::fabs(yd) > 0.75f) yd = 0.0f;
            const bool moved = (mv2 > 1e-8f || std::fabs(yd) > 0.0015f) && (mv2 < 64.0f);
            if (d2 <= 96.0f * 96.0f) {
                // w45: Include stationary + moving entities so gbuffer_rd_unpack sets entityMask=0.75 (stops scrolling world-locked normals on players/mobs)
                BridgeEntityMotionBox mb{};
                const float mbBot = box[1] + 0.04f, mbTop = box[4] + 0.16f;
                mb.center[0] = cx; mb.center[1] = 0.5f * (mbBot + mbTop); mb.center[2] = cz;
                mb.halfExtentXZ = std::max(dx, dz) * 0.5f + 0.16f;
                mb.delta[0] = moved ? mvx : 0.0f; mb.delta[1] = moved ? mvy : 0.0f; mb.delta[2] = moved ? mvz : 0.0f;
                mb.halfExtentY = std::max(0.5f * (mbTop - mbBot), 0.10f);
                mb.yawDelta = moved ? yd : 0.0f;
                mots.push_back(MotCand{ d2, mb });
            }
        } else {
            sGpuPrev.emplace(eid, PrevState{ cx, cy, cz, yaw });
            if (d2 <= 96.0f * 96.0f) {
                BridgeEntityMotionBox mb{};
                const float mbBot = box[1] + 0.04f, mbTop = box[4] + 0.16f;
                mb.center[0] = cx; mb.center[1] = 0.5f * (mbBot + mbTop); mb.center[2] = cz;
                mb.halfExtentXZ = std::max(dx, dz) * 0.5f + 0.16f;
                mb.halfExtentY = std::max(0.5f * (mbTop - mbBot), 0.10f);
                mots.push_back(MotCand{ d2, mb });
            }
        }
        sLatest[eid] = PrevState{ cx, cy, cz, yaw };

        if (dimId == 2 && dx >= 1.75f && dx <= 2.25f && dz >= 1.75f && dz <= 2.25f && dy >= 1.75f && dy <= 2.25f && dynEmitters.size() < 32u) {
            BridgeEmissiveLight ecl{};
            ecl.position[0] = std::floor(cx * 4.0f + 0.5f) * 0.25f;
            ecl.position[1] = std::floor((cy + 0.35f) * 4.0f + 0.5f) * 0.25f;
            ecl.position[2] = std::floor(cz * 4.0f + 0.5f) * 0.25f;
            ecl.radius      = 18.0f;
            ecl.radiance[0] = 14.0f; ecl.radiance[1] = 4.6f; ecl.radiance[2] = 17.0f;
            ecl.blockTypeId = (1u << 24u);
            dynEmitters.push_back(ecl);
        }
        if (d2 <= 64.0f * 64.0f) {
            // w55: Armor stands (0.50x1.975, baby 0.25x0.9875) used by Actions & Stuff for shelf plushies get compact shadows (no 2m human wall silhouette!)
            const bool isArmorStand =
                (std::fabs(dx - 0.50f) < 0.03f && std::fabs(dz - 0.50f) < 0.03f && dy >= 1.94f && dy <= 2.02f) ||
                (std::fabs(dx - 0.25f) < 0.03f && std::fabs(dz - 0.25f) < 0.03f && dy >= 0.95f && dy <= 1.03f);
            const bool isHumanoid = !isArmorStand && (dx >= 0.45f && dx <= 0.85f && dz >= 0.45f && dz <= 0.85f && dy >= 1.35f && dy <= 2.15f);
            if (isArmorStand) {
                const float sx = 0.30f, sy = 0.34f, sz = 0.30f;
                EntCand c{};
                c.id = eid; c.d2 = d2;
                c.xf[0] = sx; c.xf[3] = cx - sx * 0.5f;
                c.xf[5] = sy; c.xf[7] = box[1] + 0.02f;
                c.xf[10] = sz; c.xf[11] = cz - sz * 0.5f;
                cands.push_back(c);
            } else if (isHumanoid) {
                // w46: Yaw-rotated 4-part humanoid silhouette (legs, torso+arms, head) for 1st/3rd-person player and humanoid mobs
                const float cY = std::cos(yaw), sY = std::sin(yaw);
                const float feetY = box[1];
                const bool isFirstPersonSelf = (d2 < 1.25f);
                auto pushRotBox = [&](uint64_t pid, float lx, float ly, float lz, float sx, float sy, float sz) noexcept {
                    EntCand p{}; p.id = pid; p.d2 = d2;
                    const float hx = -0.5f * sx + lx, hz = -0.5f * sz + lz;
                    p.xf[0] =  cY * sx; p.xf[1] = 0.0f; p.xf[2] =  sY * sz; p.xf[3] = cx + cY * hx + sY * hz;
                    p.xf[4] =  0.0f;    p.xf[5] = sy;   p.xf[6] =  0.0f;    p.xf[7] = feetY + ly;
                    p.xf[8] = -sY * sx; p.xf[9] = 0.0f; p.xf[10] = cY * sz; p.xf[11] = cz - sY * hx + cY * hz;
                    cands.push_back(p);
                };
                const uint64_t baseId = (eid << 3u) ^ 0x48554D0000000000ull;
                const float hScale = dy / 1.80f;
                pushRotBox(baseId + 0u, -0.11f, 0.00f,          0.0f, 0.20f, 0.72f * hScale, 0.22f);
                pushRotBox(baseId + 1u,  0.11f, 0.00f,          0.0f, 0.20f, 0.72f * hScale, 0.22f);
                pushRotBox(baseId + 2u,  0.00f, 0.72f * hScale, 0.0f, 0.72f, 0.66f * hScale, 0.24f);
                pushRotBox(baseId + 3u,  0.00f, 1.38f * hScale, 0.0f, 0.42f, (isFirstPersonSelf ? 0.14f : 0.42f) * hScale, 0.42f);
            } else {
                const float sx = dx * 0.68f, sy = dy * 0.84f, sz = dz * 0.68f;
                EntCand c{};
                c.id = eid; c.d2 = d2;
                c.xf[0] = sx; c.xf[3] = cx - sx * 0.5f;
                c.xf[5] = sy; c.xf[7] = cy - sy * 0.5f;
                c.xf[10] = sz; c.xf[11] = cz - sz * 0.5f;
                cands.push_back(c);
            }
        }
    }

    for (auto it = sLatest.begin(); it != sLatest.end(); ) {
        if (seen.find(it->first) == seen.end()) it = sLatest.erase(it); else ++it;
    }
    for (auto it = sGpuPrev.begin(); it != sGpuPrev.end(); ) {
        if (seen.find(it->first) == seen.end()) it = sGpuPrev.erase(it); else ++it;
    }
    if (mots.size() > 128u) {
        std::partial_sort(mots.begin(), mots.begin() + 128u, mots.end(), [](const MotCand& a, const MotCand& b) noexcept { return a.d2 < b.d2; });
        mots.resize(128u);
    }
    std::vector<BridgeEntityMotionBox> upMots;
    upMots.reserve(mots.size() + 1u);
    for (const auto& m : mots) upMots.push_back(m.mb);

    // w47: LocalPlayer yaw-rotated 4-part humanoid shadow (1st person + 3rd person via LevelRendererCamera LocalPlayer* probe)
    {
        float lpCx = camPos[0], lpFeetY = camPos[1] - 1.62f, lpCz = camPos[2];
        if (g_LatestTargetValid.load(std::memory_order_acquire)) {
            const float tx = g_LatestTargetX.load(std::memory_order_relaxed);
            const float ty = g_LatestTargetY.load(std::memory_order_relaxed);
            const float tz = g_LatestTargetZ.load(std::memory_order_relaxed);
            const float dtx = tx - camPos[0], dty = ty - camPos[1], dtz = tz - camPos[2];
            if ((dtx * dtx + dty * dty + dtz * dtz) <= 64.0f) {
                lpCx = tx; lpFeetY = ty - 1.62f; lpCz = tz;
            }
        }
        float lpDy = 1.80f, lpYaw = g_LatestCamYaw.load(std::memory_order_relaxed);
        bool  lpFoundReal = false;
        const void* lrcP = g_LatestLrcPtr.load(std::memory_order_acquire);
        const int32_t compOff = g_ActorCompOff.load(std::memory_order_acquire);
        if (lrcP != nullptr && compOff >= 0) {
            int32_t lpOff = g_LrcPlayerOff.load(std::memory_order_acquire);
            const auto* lrcB = static_cast<const uint8_t*>(lrcP);
            auto tryPtrAsLocalPlayer = [&](const void* candPtr) noexcept -> bool {
                if (!vibrantpt::core::IsLikelyUserPtr(candPtr, 7u)) return false;
                float b[6]{}, p[3]{}, y = 0.0f;
                if (!CheckActorAtNoSeh(static_cast<const uint8_t*>(candPtr), compOff, true, b, p, y)) return false;
                const float adx = b[3] - b[0], ady = b[4] - b[1], adz = b[5] - b[2];
                if (adx < 0.40f || adx > 0.90f || adz < 0.40f || adz > 0.90f || ady < 1.20f || ady > 2.20f) return false;
                const float acx = 0.5f * (b[0] + b[3]), acz = 0.5f * (b[2] + b[5]);
                const float ddx = acx - camPos[0], ddy = b[4] - camPos[1], ddz = acz - camPos[2];
                if (ddx * ddx + ddy * ddy + ddz * ddz > 64.0f) return false;
                lpCx = acx; lpFeetY = b[1]; lpCz = acz; lpDy = ady; lpYaw = y;
                return true;
            };
            if (lpOff >= 0) {
                if (vibrantpt::core::IsReadableUserMemory(lrcB + lpOff, 8u, 7u)) {
                    lpFoundReal = tryPtrAsLocalPlayer(*reinterpret_cast<const void* const*>(lrcB + lpOff));
                }
            } else if (g_LrcPlayerProbeTries.fetch_add(1u, std::memory_order_relaxed) < 120u) {
                if (vibrantpt::core::IsReadableUserMemory(lrcB, 0x400u, 7u)) {
                    for (int32_t off = 0x08; off < 0x3F8; off += 8) {
                        const void* p0 = *reinterpret_cast<const void* const*>(lrcB + off);
                        if (tryPtrAsLocalPlayer(p0)) {
                            g_LrcPlayerOff.store(off, std::memory_order_release);
                            lpFoundReal = true;
                            if (g_Log != nullptr) {
                                char lbuf[160]{};
                                std::snprintf(lbuf, sizeof(lbuf), "[STANDALONE_PLAYER] Auto-discovered LocalPlayer* at LevelRendererCamera+0x%X", off);
                                g_Log(lbuf);
                            }
                            break;
                        }
                    }
                }
            }
        }
        bool alreadyHasSelf = false;
        for (const auto& c : cands) {
            const float ex = c.xf[3] - lpCx, ez = c.xf[11] - lpCz;
            if (ex * ex + ez * ez < 0.35f) { alreadyHasSelf = true; break; }
        }
        if (!alreadyHasSelf) {
            const float ddx = lpCx - camPos[0], ddz = lpCz - camPos[2];
            const bool isFirstPerson = (ddx * ddx + ddz * ddz) < 0.64f;
            const float cY = std::cos(lpYaw), sY = std::sin(lpYaw);
            const float hScale = lpDy / 1.80f;
            auto pushLp = [&](uint64_t pid, float lx, float ly, float lz, float sx, float sy, float sz) noexcept {
                EntCand p{}; p.id = pid; p.d2 = 0.0f;
                const float hx = -0.5f * sx + lx, hz = -0.5f * sz + lz;
                p.xf[0] =  cY * sx; p.xf[1] = 0.0f; p.xf[2] =  sY * sz; p.xf[3] = lpCx + cY * hx + sY * hz;
                p.xf[4] =  0.0f;    p.xf[5] = sy;   p.xf[6] =  0.0f;    p.xf[7] = lpFeetY + ly;
                p.xf[8] = -sY * sx; p.xf[9] = 0.0f; p.xf[10] = cY * sz; p.xf[11] = lpCz - sY * hx + cY * hz;
                cands.push_back(p);
            };
            pushLp(0xFFFFFFFE00000001ull, -0.11f, 0.00f,          0.0f, 0.20f, 0.72f * hScale, 0.22f);
            pushLp(0xFFFFFFFE00000002ull,  0.11f, 0.00f,          0.0f, 0.20f, 0.72f * hScale, 0.22f);
            pushLp(0xFFFFFFFE00000003ull,  0.00f, 0.72f * hScale, 0.0f, 0.70f, 0.66f * hScale, 0.24f);
            pushLp(0xFFFFFFFE00000004ull,  0.00f, 1.38f * hScale, 0.0f, 0.42f, (isFirstPerson ? 0.14f : 0.42f) * hScale, 0.42f);
            if (!isFirstPerson && upMots.size() < 128u) {
                // w49: Mask 3rd-person LocalPlayer in EntityMotionBoxes so 16x16 bevel normals NEVER carve across player helmet/shoulders
                BridgeEntityMotionBox lpmb{};
                const float mbBot = lpFeetY + 0.04f, mbTop = lpFeetY + lpDy + 0.22f;
                lpmb.center[0] = lpCx; lpmb.center[1] = 0.5f * (mbBot + mbTop); lpmb.center[2] = lpCz;
                lpmb.halfExtentXZ = 0.52f;
                lpmb.halfExtentY  = std::max(0.5f * (mbTop - mbBot), 0.20f);
                upMots.push_back(lpmb);
            }
            (void)lpFoundReal;
        }
    }
    g_Bridge->UpdateEntityMotionBoxes(upMots.empty() ? nullptr : upMots.data(), static_cast<uint32_t>(upMots.size()));
    g_Bridge->SetDynamicEntityEmitters(dynEmitters.empty() ? nullptr : dynEmitters.data(), static_cast<uint32_t>(dynEmitters.size()));
    if (cands.size() > 64u) {
        std::partial_sort(cands.begin(), cands.begin() + 64u, cands.end(), [](const EntCand& a, const EntCand& b) noexcept { return a.d2 < b.d2; });
        cands.resize(64u);
    }
    std::unordered_set<uint64_t> activeNow;
    for (const auto& c : cands) {
        const bool isNew = (sActive.find(c.id) == sActive.end());
        g_Bridge->UpdateDynamicEntity(c.id, c.xf, isNew);
        activeNow.insert(c.id);
        if (isNew) sActive.insert(c.id);
    }
    for (auto it = sActive.begin(); it != sActive.end(); ) {
        if (activeNow.find(*it) == activeNow.end()) {
            g_Bridge->RemoveDynamicEntity(*it);
            it = sActive.erase(it);
        } else { ++it; }
    }
    if (!cands.empty() && !sLoggedFirst.exchange(true, std::memory_order_acq_rel) && g_Log != nullptr) {
        char ebuf[160]{};
        std::snprintf(ebuf, sizeof(ebuf), "[STANDALONE_ENTITIES] Active! shadowMobs=%zu movingBoxes=%zu scanned=%u", cands.size(), upMots.size(), rawCount);
        g_Log(ebuf);
    }
}

void PushEnvironmentToBridge(int dimId, float rain, float thunder, float timeOfDay, float moonPhaseNorm, std::string_view biomeName = {}, const float* camPosOpt = nullptr) noexcept {
    if (g_Bridge == nullptr) return;
    constexpr float kPi = 3.14159265359f;
    const float celAngle = timeOfDay * 2.0f * kPi;
    const float sx = -std::sin(celAngle);
    const float sy = std::cos(celAngle);
    const float sz = 0.0f;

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
        skyZen[i] = lerpf(lerpf(kNightZen[i], kDayZen[i], dayT), kTwiZen[i], twiT);
        skyHor[i] = lerpf(lerpf(kNightHor[i], kDayHor[i], dayT), kTwiHor[i], twiT);
    }

    if (sy >= -0.06f) {
        const float sunT = smoothstepf(-0.06f, 0.28f, sy);
        const float riseFade = smoothstepf(-0.06f, 0.10f, sy);
        const float noonTrim = lerpf(1.0f, 0.82f, smoothstepf(0.32f, 0.72f, sy));
        sunRad[0] = lerpf(5.2f, 5.1f, sunT) * riseFade * noonTrim;
        sunRad[1] = lerpf(2.4f, 4.25f, sunT) * riseFade * noonTrim;
        sunRad[2] = lerpf(0.95f, 3.25f, sunT) * riseFade * noonTrim;
    } else {
        sunDir[0] = -sx;
        sunDir[1] = -sy;
        sunDir[2] = -sz;
        const auto mSnap = core::SettingsStore::Instance().Snapshot();
        const uint32_t mPh = (mSnap.moonPhaseOverride >= 0)
            ? static_cast<uint32_t>(mSnap.moonPhaseOverride & 7)
            : (static_cast<uint32_t>(std::lround(std::clamp(moonPhaseNorm, 0.0f, 1.0f) * 8.0f)) & 7u);
        static constexpr float kPhaseBright[8] = { 1.00f, 0.88f, 0.72f, 0.58f, 0.48f, 0.58f, 0.72f, 0.88f };
        const float moonFade = smoothstepf(-0.06f, -0.20f, sy) * kPhaseBright[mPh];
        sunRad[0] = 0.09f * moonFade;
        sunRad[1] = 0.11f * moonFade;
        sunRad[2] = 0.18f * moonFade;
    }

    const float rainAtten = lerpf(1.0f, 0.32f, rain);
    for (int i = 0; i < 3; ++i) sunRad[i] *= rainAtten;

    const float zenLum = 0.2126f * skyZen[0] + 0.7152f * skyZen[1] + 0.0722f * skyZen[2];
    const float horLum = 0.2126f * skyHor[0] + 0.7152f * skyHor[1] + 0.0722f * skyHor[2];
    const float skyDesat = rain * 0.65f;
    const float skyDark = lerpf(1.0f, 0.58f, rain);
    for (int i = 0; i < 3; ++i) {
        skyZen[i] = lerpf(skyZen[i], zenLum * 1.05f, skyDesat) * skyDark;
        skyHor[i] = lerpf(skyHor[i], horLum * 0.95f, skyDesat) * skyDark;
    }

    float envSunEl = sy;
    if (dimId == 1 || dimId == 2) {
        sunRad[0] = sunRad[1] = sunRad[2] = 0.0f;
        envSunEl = 0.0f;
    }
    if (dimId == 2) {
        skyZen[0] = 0.008f; skyZen[1] = 0.003f; skyZen[2] = 0.018f;
        skyHor[0] = 0.028f; skyHor[1] = 0.010f; skyHor[2] = 0.055f;
    }

    constexpr float kSunAngularRadiusRad = 0.00465f;
    g_Bridge->SetEnvironment(sunDir, kSunAngularRadiusRad, sunRad, envSunEl, skyZen, rain, skyHor, timeOfDay);

    // Push BiomeAtmosphereStore + CloudShapeStore + todKeyframes + End Light Flash
    auto& biomeStore = core::BiomeArchetypeStore::Instance();
    auto& cloudStore = core::CloudShapeStore::Instance();
    const core::VibrantPtSettings snapSettings = core::SettingsStore::Instance().Snapshot();
    const uint32_t effMoonPh = (snapSettings.moonPhaseOverride >= 0)
        ? static_cast<uint32_t>(snapSettings.moonPhaseOverride & 7)
        : (static_cast<uint32_t>(std::lround(std::clamp(moonPhaseNorm, 0.0f, 1.0f) * 8.0f)) & 7u);
    auto isColdStr = [](std::string_view bn) noexcept -> bool {
        return bn.find("snow") != std::string_view::npos || bn.find("ice") != std::string_view::npos ||
               bn.find("frozen") != std::string_view::npos || bn.find("taiga") != std::string_view::npos ||
               bn.find("grove") != std::string_view::npos || bn.find("peaks") != std::string_view::npos ||
               bn.find("tundra") != std::string_view::npos || bn.find("cold") != std::string_view::npos;
    };
    const uint32_t skySubCode =
        (static_cast<uint32_t>(std::clamp(snapSettings.skyDitherMode, 0, 2)) & 3u) |
        ((static_cast<uint32_t>(std::clamp(snapSettings.auroraMode, 0, 2)) & 3u) << 2u) |
        ((isColdStr(biomeName) ? 1u : 0u) << 4u);
    const float packedSkyMeta = (static_cast<float>(effMoonPh) / 8.0f) + (static_cast<float>(skySubCode) / 1024.0f);
    g_Bridge->SetMoonPhaseNorm(packedSkyMeta);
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

    target.cloudCoverage      = std::clamp(lerpf(target.cloudCoverage, 0.90f, rain), 0.0f, 0.95f);
    target.cloudUpperCoverage = std::clamp(lerpf(target.cloudUpperCoverage, 0.45f, rain), 0.0f, 0.65f);
    const float skyWeatherMul = lerpf(1.0f, 0.70f, rain);
    for (int i = 0; i < 3; ++i) {
        target.skyZenithTint[i]  *= skyWeatherMul;
        target.skyHorizonTint[i] *= skyWeatherMul;
        target.cloudTint[i]      *= lerpf(1.0f, 0.62f, rain);
    }
    target.fogDensityScale   = std::clamp(target.fogDensityScale * lerpf(1.0f, 1.45f, rain), 0.4f, 3.0f);
    target.groundMistDensity = std::clamp(target.groundMistDensity * lerpf(1.0f, 1.35f, rain), 0.0f, 2.5f);

    float targetScaleXZ = 1.0f, targetWispy = 0.0f;
    core::GetCloudNoiseScaleAndWispy(usingCloudPreview ? cloudPreviewIdx : target.cloudNoiseType, targetScaleXZ, targetWispy);

    // v1.3 W2b: Smooth exponential temporal biome & cloud transitions (ported from legacy StandaloneEntry.cpp)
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
    sBlended.ambientFloor = lerpf(sBlended.ambientFloor, target.ambientFloor, alpha);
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

    sCloudWindPhase = std::fmod(sCloudWindPhase + dt * sBlendedCloud.windSpeed * 0.05f, 4096.0f);

    g_Bridge->SetCloudNoiseParams(sCloudScaleXZ, sCloudWispy);
    const float cloudShape16[16] = {
        sBlendedCloud.macroCumulusWeight, sBlendedCloud.midClumpWeight, sBlendedCloud.fineBreakupWeight, sBlendedCloud.streakAnisotropy,
        sBlendedCloud.verticalTaper, sBlendedCloud.edgeBevel, sBlendedCloud.selfShadowDepth, sBlendedCloud.silverLiningSss,
        sBlendedCloud.upperAltitudeOffset, sBlendedCloud.upperThickness, sBlendedCloud.upperStreakWeight, sBlendedCloud.upperOpacity,
        sCloudWindPhase, sBlendedCloud.frontContrast, snapSettings.cloudHorizonFade, 0.0f
    };
    g_Bridge->SetCloudShape(cloudShape16);

    float effZenithTint[3]{ sBlended.skyZenithTint[0], sBlended.skyZenithTint[1], sBlended.skyZenithTint[2] };
    float effHorizonTint[3]{ sBlended.skyHorizonTint[0], sBlended.skyHorizonTint[1], sBlended.skyHorizonTint[2] };
    float effFogColor[3]{ sBlended.fogColor[0], sBlended.fogColor[1], sBlended.fogColor[2] };
    float effFogDens = sBlended.fogDensityScale;
    if (dimId == 0 && snapSettings.enableTodBiomeKeyframes) {
        const float wNoon     = smoothstepf(0.10f, 0.65f, sy);
        const float wMidnight = smoothstepf(-0.10f, -0.65f, sy);
        const float twiBand   = std::max(0.0f, 1.0f - wNoon - wMidnight);
        const float dawnFrac  = smoothstepf(-0.20f, 0.20f, sx);
        const float w[4]      = { twiBand * dawnFrac, wNoon, twiBand * (1.0f - dawnFrac), wMidnight };
        float skyM[3]{}, fogM[3]{};
        float fogDM = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const auto& kf = sBlended.todKeyframes[k];
            for (int i = 0; i < 3; ++i) {
                skyM[i] += kf.skyTint[i] * w[k];
                fogM[i] += kf.fogTint[i] * w[k];
            }
            fogDM += kf.fogDensityMult * w[k];
        }
        for (int i = 0; i < 3; ++i) {
            effZenithTint[i]  *= skyM[i];
            effHorizonTint[i] *= skyM[i];
            effFogColor[i]    *= fogM[i];
        }
        effFogDens = std::clamp(effFogDens * fogDM, 0.1f, 3.5f);
    }
    // 1.2 Biome-Adaptive 5-Act Time-of-Day Color Script (purely multiplicative over each biome's user-tweakable palette)
    if (dimId == 0 && snapSettings.renderType == 0 && snapSettings.enableTodColorScript && snapSettings.todColorScriptStr > 0.005f) {
        const float csW   = std::clamp(snapSettings.todColorScriptStr, 0.0f, 1.5f) * (1.0f - 0.55f * rain);
        const float riseW = smoothstepf(-0.15f, 0.15f, -sx);
        const float wDawn = smoothstepf(-0.12f, 0.04f, sy) * (1.0f - smoothstepf(0.08f, 0.28f, sy)) * riseW;
        const float wNoon = smoothstepf(0.22f, 0.58f, sy);
        const float wGold = smoothstepf(-0.02f, 0.12f, sy) * (1.0f - smoothstepf(0.14f, 0.34f, sy)) * (1.0f - riseW);
        const float wBlue = smoothstepf(-0.20f, -0.06f, sy) * (1.0f - smoothstepf(-0.04f, 0.08f, sy)) * (1.0f - riseW);
        const float wNite = smoothstepf(-0.14f, -0.34f, sy);
        const float wSum  = std::max(wDawn + wNoon + wGold + wBlue + wNite, 1e-4f);
        static constexpr float kActZen[5][3] = {
            { 0.88f, 1.06f, 1.12f }, { 0.98f, 1.02f, 1.04f }, { 1.16f, 0.94f, 0.84f },
            { 0.92f, 0.82f, 1.26f }, { 0.82f, 0.98f, 1.14f }
        };
        static constexpr float kActHor[5][3] = {
            { 1.08f, 1.06f, 0.96f }, { 1.00f, 1.02f, 1.00f }, { 1.24f, 0.96f, 0.78f },
            { 1.12f, 0.84f, 1.20f }, { 0.84f, 1.04f, 1.12f }
        };
        const float aw[5] = { wDawn / wSum, wNoon / wSum, wGold / wSum, wBlue / wSum, wNite / wSum };
        for (int i = 0; i < 3; ++i) {
            float zM = 0.0f, hM = 0.0f;
            for (int a = 0; a < 5; ++a) { zM += kActZen[a][i] * aw[a]; hM += kActHor[a][i] * aw[a]; }
            effZenithTint[i]  *= lerpf(1.0f, zM, std::min(csW, 1.0f));
            effHorizonTint[i] *= lerpf(1.0f, hM, std::min(csW, 1.0f));
            effFogColor[i]    *= lerpf(1.0f, 0.5f * (zM + hM), std::min(csW * 0.75f, 1.0f));
        }
    }

    auto isNoRainBiome = [](std::string_view bn) noexcept -> bool {
        return bn.find("desert") != std::string_view::npos ||
               bn.find("badlands") != std::string_view::npos ||
               bn.find("mesa") != std::string_view::npos ||
               bn.find("savanna") != std::string_view::npos ||
               bn.find("snow") != std::string_view::npos ||
               bn.find("ice") != std::string_view::npos ||
               bn.find("frozen") != std::string_view::npos ||
               bn.find("grove") != std::string_view::npos ||
               bn.find("jagged_peaks") != std::string_view::npos;
    };
    const float rainWetLevel = (dimId == 0 && !isNoRainBiome(biomeName)) ? rain : 0.0f;

    const float packed28[28] = {
        effZenithTint[0], effZenithTint[1], effZenithTint[2], rainWetLevel,
        effHorizonTint[0], effHorizonTint[1], effHorizonTint[2], static_cast<float>(dimId),
        sBlended.cloudCoverage, sBlended.cloudThickness, sBlended.cloudAltitude, sBlended.cloudUpperCoverage,
        sBlended.cloudTint[0], sBlended.cloudTint[1], sBlended.cloudTint[2], 0.0f,
        effFogColor[0], effFogColor[1], effFogColor[2], effFogDens,
        sBlended.waterTint[0], sBlended.waterTint[1], sBlended.waterTint[2], sBlended.waterClarityScale,
        sBlended.groundMistDensity, sBlended.groundMistHeight, sBlended.colorGradeTemp, sBlended.colorGradeSat
    };
    g_Bridge->SetBiomeAtmosphere(packed28);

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
    float flashIntensity = 0.0f, skyBurstGlow = 0.0f;
    if (dimId == 2 && snapSettings.enableEndLightFlash) {
        if (manualTrigger || (!sFlashActive && (sFlashCooldownSec -= dt) <= 0.0f)) {
            sFlashActive      = true;
            sFlashElapsedSec  = 0.0f;
            sFlashCooldownSec = 14.0f + nextFlashRand() * 14.0f;
            const float az    = nextFlashRand() * (2.0f * kPi);
            const float el    = (24.0f + nextFlashRand() * 38.0f) * (kPi / 180.0f);
            const float cosE  = std::cos(el);
            sFlashDir[0] = std::cos(az) * cosE;
            sFlashDir[1] = std::sin(el);
            sFlashDir[2] = std::sin(az) * cosE;
        }
        if (sFlashActive) {
            const float t = sFlashElapsedSec;
            if (t < 0.10f) {
                flashIntensity = skyBurstGlow = smoothstepf(0.0f, 0.10f, t);
            } else if (t < 0.42f) {
                const float u = t - 0.10f;
                flashIntensity = skyBurstGlow = 1.0f - 0.18f * std::sin(u * 28.0f) * std::exp(-u * 4.0f);
            } else if (t < 3.00f) {
                const float u     = t - 0.42f;
                const float taper = 1.0f - smoothstepf(1.50f, 3.00f, t);
                flashIntensity = std::exp(-u * 1.95f) * taper;
                skyBurstGlow   = std::exp(-u * 1.25f) * (taper * taper);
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
        target.ambientTint[0], target.ambientTint[1], target.ambientTint[2], target.ambientFloor
    };
    g_Bridge->SetVibrantVisualsEnv(vvEnv12);
}

struct CamRingEntry {
    CamExtract ce{};
    float      target[3]{};
    bool       hasTarget = false;
    uint64_t   seq       = 0u;
};

constexpr size_t                       kCamRingSize = 16u;
std::mutex                             g_CamRingMutex;
std::array<CamRingEntry, kCamRingSize> g_CamRing{};
uint64_t                               g_CamSeqCounter  = 0u;
uint64_t                               g_LastAppliedSeq = 0u;
std::atomic<bool>                      g_RenderMatchActive{ false };
std::atomic<int>                       g_RenderMatchLogs{ 0 };

bool TryReadVec3Safe(const void* ptr, float out3[3]) noexcept {
    if (ptr == nullptr) return false;
    __try {
        std::memcpy(out3, ptr, 12u);
        return IsFinite3(out3);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryReadViewRenderDataSafe(const void* renderObj, const BedrockStructOffsets& st, bool& outShadow, float outPos[3], float outTgt[3]) noexcept {
    outShadow = false;
    if (renderObj == nullptr) return false;
    __try {
        const auto* vd = static_cast<const uint8_t*>(renderObj);
        outShadow = (*reinterpret_cast<const uint8_t*>(vd + st.vrdIsShadowPass)) != 0u;
        std::memcpy(outPos, vd + st.vrdCameraPos, 12u);
        std::memcpy(outTgt, vd + st.vrdCameraTargetPos, 12u);
        return IsFinite3(outPos);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::atomic<int>  g_RenderRotLogs{ 0 };
float             g_LastRenderFwd[3]{ 0.0f, 0.0f, 0.0f };
std::atomic<bool> g_ProvisionalUnseenPe{ false };
std::atomic<bool> g_ProvisionalArmed{ true };

void OnRenderCameraBegin(void* lrcSelf, const void* renderObj, CamExtract& outPreCe, bool& outHasPre) noexcept {
    outHasPre = false;
    if (g_Bridge == nullptr || renderObj == nullptr) return;
    if (!g_ProvisionalArmed.load(std::memory_order_acquire)) return;
    bool isShadow = false;
    float vdPos[3]{}, vdTgt[3]{};
    if (!TryReadViewRenderDataSafe(renderObj, g_Structs, isShadow, vdPos, vdTgt) || isShadow) {
        return;
    }
    // w39c: Extract live mWorldSpaceCamera directly from LevelRendererCamera* at $render time
    // so pure camera rotations are never held back by preRenderUpdate's earlier snapshot.
    if (lrcSelf != nullptr) {
        const auto* lrc = static_cast<const uint8_t*>(lrcSelf);
        if (TryExtractCamera(vdPos, lrc + g_Structs.lrcWorldSpaceCamera, g_Structs, outPreCe)) {
            outHasPre = true;
            g_Bridge->UpdateCamera(
                outPreCe.view, outPreCe.proj, outPreCe.pos,
                outPreCe.nearP, outPreCe.farP, outPreCe.fov, outPreCe.aspect, outPreCe.depthInverted
            );
            g_LatestCamYaw.store(std::atan2(-outPreCe.view[2], -outPreCe.view[10]), std::memory_order_relaxed);
            g_RenderMatchActive.store(true, std::memory_order_release);
            return;
        }
    }
    const bool vdTgtOk = IsFinite3(vdTgt) && ((vdTgt[0] * vdTgt[0] + vdTgt[1] * vdTgt[1] + vdTgt[2] * vdTgt[2]) > 1e-4f);
    CamRingEntry best{};
    CamRingEntry newestEntry{};
    float bestCost = 1e30f;
    uint64_t newest = 0u;
    {
        std::lock_guard<std::mutex> lock(g_CamRingMutex);
        newest = g_CamSeqCounter;
        for (const CamRingEntry& e : g_CamRing) {
            if (e.seq == 0u) continue;
            if (e.seq > newestEntry.seq) newestEntry = e;
            const float dx = e.ce.pos[0] - vdPos[0];
            const float dy = e.ce.pos[1] - vdPos[1];
            const float dz = e.ce.pos[2] - vdPos[2];
            float cost = dx * dx + dy * dy + dz * dz;
            if (vdTgtOk && e.hasTarget) {
                const float tx = e.target[0] - vdTgt[0];
                const float ty = e.target[1] - vdTgt[1];
                const float tz = e.target[2] - vdTgt[2];
                cost += 0.25f * (tx * tx + ty * ty + tz * tz);
            }
            if (cost < bestCost || (cost == bestCost && e.seq > best.seq)) {
                bestCost = cost;
                best     = e;
            }
        }
    }
    const CamRingEntry& chosen = (best.seq != 0u && bestCost < 4.0f) ? best : newestEntry;
    if (chosen.seq == 0u) return;
    if (chosen.seq != g_LastAppliedSeq) {
        g_Bridge->UpdateCamera(
            chosen.ce.view, chosen.ce.proj, chosen.ce.pos,
            chosen.ce.nearP, chosen.ce.farP, chosen.ce.fov, chosen.ce.aspect, chosen.ce.depthInverted
        );
        g_LastAppliedSeq = chosen.seq;
        g_RenderMatchActive.store(true, std::memory_order_release);
    }
    if (g_Log != nullptr && g_RenderMatchLogs.fetch_add(1, std::memory_order_relaxed) < 12) {
        char rbuf[320]{};
        std::snprintf(
            rbuf, sizeof(rbuf),
            "[RD_CAM_RENDER] tid=%lu vdPos=(%.3f,%.3f,%.3f) vdTgt=(%.2f,%.2f,%.2f) ringTgt=(%.2f,%.2f,%.2f) seq=%llu/%llu lag=%lld cost=%.6f",
            static_cast<unsigned long>(GetCurrentThreadId()),
            vdPos[0], vdPos[1], vdPos[2], vdTgt[0], vdTgt[1], vdTgt[2],
            chosen.target[0], chosen.target[1], chosen.target[2],
            static_cast<unsigned long long>(chosen.seq), static_cast<unsigned long long>(newest),
            static_cast<long long>(newest) - static_cast<long long>(chosen.seq), bestCost
        );
        g_Log(rbuf);
    }
}

void HandleCameraUpdate(const char* srcTag, void* lrcSelf, const void* fallbackPtr) noexcept {
    if (g_Bridge == nullptr || lrcSelf == nullptr) return;
    const auto* lrc = static_cast<const uint8_t*>(lrcSelf);
    const void* worldCam = lrc + g_Structs.lrcWorldSpaceCamera;
    CamExtract ce{};
    CamDiag diag{};
    if (TryExtractCamera(fallbackPtr, worldCam, g_Structs, ce, g_WarnedCam ? nullptr : &diag)) {
        int dimId = 0;
        float rain = 0.0f, thunder = 0.0f, tod = 0.25f, moon = 0.0f;
        void* chunkSrc = nullptr;
        const bool envOk = TryReadEnvironment(lrcSelf, g_Structs, dimId, rain, thunder, tod, moon, chunkSrc);

        // S-03: On an unseen PE, require finite camera + plausible FOV [0.2..2.8] + dim 0..2 before arming.
        if (g_ProvisionalUnseenPe.load(std::memory_order_acquire) && !g_ProvisionalArmed.load(std::memory_order_acquire)) {
            const bool camPlausible =
                IsFinite3(ce.pos) &&
                std::isfinite(ce.fov) && ce.fov >= 0.2f && ce.fov <= 2.8f &&
                std::isfinite(ce.aspect) && ce.aspect >= 0.25f && ce.aspect <= 6.0f &&
                envOk && dimId >= 0 && dimId <= 2;
            if (!camPlausible) {
                return;
            }
            if (!g_ProvisionalArmed.exchange(true, std::memory_order_acq_rel) && g_Log != nullptr) {
                char abuf[192]{};
                std::snprintf(abuf, sizeof(abuf),
                    "[StandaloneWorldAdapter] Unseen PE sanity gate PASSED (fov=%.3f dim=%d); arming live world hooks.",
                    ce.fov, dimId);
                g_Log(abuf);
            }
        }

        CamRingEntry entry{};
        entry.ce = ce;
        float tpos[3]{};
        if (TryReadVec3Safe(lrc + g_Structs.lrpCameraTargetPos, tpos) &&
            ((tpos[0] * tpos[0] + tpos[1] * tpos[1] + tpos[2] * tpos[2]) > 1e-4f)) {
            entry.target[0] = tpos[0]; entry.target[1] = tpos[1]; entry.target[2] = tpos[2];
            entry.hasTarget = true;
            g_LatestTargetX.store(tpos[0], std::memory_order_relaxed);
            g_LatestTargetY.store(tpos[1], std::memory_order_relaxed);
            g_LatestTargetZ.store(tpos[2], std::memory_order_relaxed);
            g_LatestTargetValid.store(true, std::memory_order_release);
        }
        {
            std::lock_guard<std::mutex> lock(g_CamRingMutex);
            entry.seq = ++g_CamSeqCounter;
            g_CamRing[entry.seq % kCamRingSize] = entry;
        }
        if (!g_RenderMatchActive.load(std::memory_order_acquire)) {
            g_Bridge->UpdateCamera(ce.view, ce.proj, ce.pos, ce.nearP, ce.farP, ce.fov, ce.aspect, ce.depthInverted);
            g_LatestCamYaw.store(std::atan2(-ce.view[2], -ce.view[10]), std::memory_order_relaxed);
        }
        g_WorldActive.store(true, std::memory_order_release);

        if (chunkSrc != nullptr) {
            StandaloneChunkStreamer::Instance().SetFallbackChunkSource(chunkSrc);
        }
        static std::string sLastValidBiome;
        static int sLastBiomeDim = -999;
        if (dimId != sLastBiomeDim) { sLastValidBiome.clear(); sLastBiomeDim = dimId; }
        std::string liveBiome = StandaloneChunkStreamer::Instance().SampleBiomeName(ce.pos);
        if (!liveBiome.empty()) { sLastValidBiome = liveBiome; }
        else if (!sLastValidBiome.empty()) { liveBiome = sLastValidBiome; }
        PushEnvironmentToBridge(dimId, rain, thunder, tod, moon, liveBiome, ce.pos);
        SyncDynamicEntitiesStandalone(TryReadDimPtrSafe(lrcSelf, g_Structs.lrcDimension), g_Structs, ce.pos, dimId);

        if ((g_CamFrameCount % 600u) == 0u && g_Log != nullptr) {
            char buf[320]{};
            std::snprintf(
                buf, sizeof(buf),
                "[STANDALONE_CAM] src=%s frame=%u pos=(%.2f,%.2f,%.2f) fov=%.3f aspect=%.3f near=%.4f far=%.1f "
                "proj0=%.3f proj5=%.3f proj10=%.4f proj14=%.4f depthInv=%d dim=%d tod=%.3f",
                srcTag, g_CamFrameCount, ce.pos[0], ce.pos[1], ce.pos[2], ce.fov, ce.aspect, ce.nearP, ce.farP,
                ce.proj[0], ce.proj[5], ce.proj[10], ce.proj[14], ce.depthInverted ? 1 : 0, dimId, tod
            );
            g_Log(buf);
        }
        const int eyeMed = StandaloneChunkStreamer::Instance().SampleEyeMedium(ce.pos);
        core::SettingsStore::Instance().SetEyeMedium(eyeMed);
        StandaloneWorldAdapter::Instance().SetEyeMedium(eyeMed);

        ++g_CamFrameCount;
        StandaloneChunkStreamer::Instance().Tick(ce.pos);
    } else if (!g_WarnedCam) {
        ++g_CamFailCount;
        if (g_CamFailCount >= 5u && g_Log != nullptr) {
            g_WarnedCam = true;
            char dbuf[512]{};
            std::snprintf(
                dbuf, sizeof(dbuf),
                "[STANDALONE_CAM_DIAG] (%s) reason=%d wsCam=%p "
                "viewQ=[%llx,%llx,%llx,%llx,%llx] projQ=[%llx,%llx,%llx,%llx,%llx] "
                "pos=(%.2f,%.2f,%.2f) p=[%.3f,%.3f,%.4f,%.1f,%.4f,%.1f] fov=%.3f aspect=%.3f near=%.4f far=%.1f",
                srcTag, diag.reason, diag.wsCam,
                static_cast<unsigned long long>(diag.viewQ[0]), static_cast<unsigned long long>(diag.viewQ[1]),
                static_cast<unsigned long long>(diag.viewQ[2]), static_cast<unsigned long long>(diag.viewQ[3]),
                static_cast<unsigned long long>(diag.viewQ[4]),
                static_cast<unsigned long long>(diag.projQ[0]), static_cast<unsigned long long>(diag.projQ[1]),
                static_cast<unsigned long long>(diag.projQ[2]), static_cast<unsigned long long>(diag.projQ[3]),
                static_cast<unsigned long long>(diag.projQ[4]),
                diag.pos[0], diag.pos[1], diag.pos[2],
                diag.p0, diag.p5, diag.p10, diag.p11, diag.p14, diag.p15,
                diag.fov, diag.aspect, diag.zNear, diag.zFar
            );
            g_Log(dbuf);
        }
    }
}

[[maybe_unused]] void __fastcall DetourSetupCamera(void* self, void* camera, float partialTick) {
    g_OrigSetupCamera(self, camera, partialTick);
    if (g_Bridge == nullptr) return;

    const void* fallbackPtr = (self != nullptr) ? (static_cast<const uint8_t*>(self) + g_Structs.lrpCameraPos) : nullptr;
    CamExtract ce{};
    if (TryExtractCamera(fallbackPtr, camera, g_Structs, ce)) {
        g_Bridge->UpdateCamera(ce.view, ce.proj, ce.pos, ce.nearP, ce.farP, ce.fov, ce.aspect, ce.depthInverted);
        g_LatestCamYaw.store(std::atan2(-ce.view[2], -ce.view[10]), std::memory_order_relaxed);
        g_SetupCameraActive.store(true, std::memory_order_relaxed);
        g_WorldActive.store(true, std::memory_order_release);

        int dimId = 0;
        float rain = 0.0f, thunder = 0.0f, tod = 0.25f, moon = 0.0f;
        void* chunkSrc = nullptr;
        TryReadEnvironment(self, g_Structs, dimId, rain, thunder, tod, moon, chunkSrc);
        const std::string scBio = StandaloneChunkStreamer::Instance().SampleBiomeName(ce.pos);
        PushEnvironmentToBridge(dimId, rain, thunder, tod, moon, scBio, ce.pos);

        if ((g_CamFrameCount % 600u) == 0u && g_Log != nullptr) {
            char buf[224]{};
            std::snprintf(
                buf, sizeof(buf),
                "[STANDALONE_CAM] (setupCam) frame=%u pos=(%.2f,%.2f,%.2f) fov=%.3f near=%.3f far=%.1f dim=%d rain=%.2f",
                g_CamFrameCount, ce.pos[0], ce.pos[1], ce.pos[2], ce.fov, ce.nearP, ce.farP, dimId, rain
            );
            g_Log(buf);
        }
        ++g_CamFrameCount;
    } else if (!g_WarnedCam && g_Log != nullptr) {
        g_WarnedCam = true;
        g_Log("[STANDALONE_CAM] Warning: camera struct offset sanity check failed; skipping UpdateCamera");
    }
}

std::atomic<bool> g_PreRenderUpdateSeen{ false };

void __fastcall DetourPreRenderUpdate(void* self, void* screenContext, void* params) {
    g_OrigPreRenderUpdate(self, screenContext, params);
    g_PreRenderUpdateSeen.store(true, std::memory_order_relaxed);
    if (g_Bridge == nullptr || self == nullptr) return;
    if (!g_SetupCameraActive.load(std::memory_order_relaxed)) {
        const auto* lrc = static_cast<const uint8_t*>(self);
        g_LatestLrcPtr.store(self, std::memory_order_release);
        HandleCameraUpdate("preRenderUpdate", self, lrc + g_Structs.lrcCameraPos);
    }
}

void OnRenderCameraEnd(void* lrcSelf, const void* renderObj, const CamExtract& preCe, bool hasPre) noexcept {
    if (!hasPre || g_Log == nullptr || lrcSelf == nullptr || renderObj == nullptr) return;
    if (g_RenderRotLogs.load(std::memory_order_relaxed) >= 10) return;
    const float fx = -preCe.view[2], fy = -preCe.view[6], fz = -preCe.view[10];
    const float df = std::fabs(fx - g_LastRenderFwd[0]) + std::fabs(fy - g_LastRenderFwd[1]) + std::fabs(fz - g_LastRenderFwd[2]);
    if (df <= 0.015f) return;
    g_LastRenderFwd[0] = fx; g_LastRenderFwd[1] = fy; g_LastRenderFwd[2] = fz;
    CamExtract postCe{};
    const auto* lrc = static_cast<const uint8_t*>(lrcSelf);
    const bool postOk = TryExtractCamera(preCe.pos, lrc + g_Structs.lrcWorldSpaceCamera, g_Structs, postCe);
    CamExtract ringCe{};
    uint64_t ringSeq = 0u;
    {
        std::lock_guard<std::mutex> lock(g_CamRingMutex);
        for (const CamRingEntry& e : g_CamRing) {
            if (e.seq > ringSeq) { ringSeq = e.seq; ringCe = e.ce; }
        }
    }
    const int idx = g_RenderRotLogs.fetch_add(1, std::memory_order_relaxed);
    if (idx < 10) {
        char rbuf[320]{};
        std::snprintf(
            rbuf, sizeof(rbuf),
            "[RD_CAM_ROT] tid=%lu seq=%llu ringFwd=(%.3f,%.3f,%.3f) preFwd=(%.3f,%.3f,%.3f) postFwd=(%.3f,%.3f,%.3f) postOk=%d",
            static_cast<unsigned long>(GetCurrentThreadId()), static_cast<unsigned long long>(ringSeq),
            -ringCe.view[2], -ringCe.view[6], -ringCe.view[10],
            fx, fy, fz,
            postOk ? -postCe.view[2] : 0.0f, postOk ? -postCe.view[6] : 0.0f, postOk ? -postCe.view[10] : 0.0f,
            postOk ? 1 : 0
        );
        g_Log(rbuf);
    }
}

void __fastcall DetourRenderCamera(void* self, void* actorCtx, const void* renderObj, void* ci) {
    CamExtract preCe{};
    bool hasPre = false;
    OnRenderCameraBegin(self, renderObj, preCe, hasPre);
    g_OrigRenderCamera(self, actorCtx, renderObj, ci);
    OnRenderCameraEnd(self, renderObj, preCe, hasPre);
}

bool InstallDetour(void* target, void* detour, void** orig, const char* name, void (*logFn)(const char*)) {
    if (target == nullptr) return false;
    if (MH_CreateHook(target, detour, orig) != MH_OK || MH_EnableHook(target) != MH_OK) {
        if (logFn) {
            char buf[160]{};
            std::snprintf(buf, sizeof(buf), "[StandaloneWorldAdapter] MH_CreateHook/EnableHook failed for %s", name);
            logFn(buf);
        }
        return false;
    }
    g_Hooks.push_back(HookSlot{ target, detour });
    if (logFn) {
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "[StandaloneWorldAdapter] Hooked %s at %p", name, target);
        logFn(buf);
    }
    return true;
}

} // namespace

StandaloneWorldAdapter& StandaloneWorldAdapter::Instance() noexcept {
    static StandaloneWorldAdapter inst;
    return inst;
}

bool StandaloneWorldAdapter::Install(
    RuntimeBridge*        bridge,
    const BedrockOffsets& offsets,
    void (*logFn)(const char*)
) noexcept {
    if (mInstalled.exchange(true, std::memory_order_acq_rel)) return true;

    mBridge          = bridge;
    mStructs         = offsets.Structs();
    mOffsetsVerified = offsets.AreOffsetsVerified();
    mLogFn           = logFn;

    g_Bridge  = bridge;
    g_Structs = mStructs;
    g_Log     = logFn;

    const bool provisional = (!mOffsetsVerified && offsets.IsProvisionalUnseenPe());
    g_ProvisionalUnseenPe.store(provisional, std::memory_order_release);
    g_ProvisionalArmed.store(!provisional, std::memory_order_release);

    if (!mOffsetsVerified && !provisional) {
        if (logFn) {
            char buf[256]{};
            std::snprintf(
                buf, sizeof(buf),
                "[StandaloneWorldAdapter] Host %s offsetsVerified=false; skipping Stage 1 hooks safely (sigscan logged to vibrantpt_sigscan.log)",
                offsets.HostPeKey().c_str()
            );
            logFn(buf);
        }
        return false;
    }
    if (provisional && logFn) {
        char buf[256]{};
        std::snprintf(
            buf, sizeof(buf),
            "[StandaloneWorldAdapter] Host %s unseen PE provisional hooks installed; awaiting finite camera/FOV/dim gate before arming.",
            offsets.HostPeKey().c_str()
        );
        logFn(buf);
    }

    InstallDetour(
        reinterpret_cast<void*>(offsets.ResolveVA("LocalPlayer::localPlayerTurn")),
        reinterpret_cast<void*>(&DetourLocalPlayerTurn),
        reinterpret_cast<void**>(&g_OrigLocalPlayerTurn),
        "LocalPlayer::localPlayerTurn",
        logFn
    );
    InstallDetour(
        reinterpret_cast<void*>(offsets.ResolveVA("MouseDevice::feed")),
        reinterpret_cast<void*>(&DetourMouseFeed),
        reinterpret_cast<void**>(&g_OrigMouseFeed),
        "MouseDevice::feed",
        logFn
    );
    // Note: LevelRendererPlayer::setupCamera is intentionally disabled until its true 3-arg
    // 1.26.7003.0 RVA is resolved (the w26 heuristic matched a 4-arg render function).
    // LevelRendererCamera::$preRenderUpdate supplies mWorldSpaceCamera + mCameraPos cleanly.
    InstallDetour(
        reinterpret_cast<void*>(offsets.ResolveVA("LevelRendererCamera::$preRenderUpdate")),
        reinterpret_cast<void*>(&DetourPreRenderUpdate),
        reinterpret_cast<void**>(&g_OrigPreRenderUpdate),
        "LevelRendererCamera::$preRenderUpdate",
        logFn
    );
    InstallDetour(
        reinterpret_cast<void*>(offsets.ResolveVA("LevelRendererCamera::$render")),
        reinterpret_cast<void*>(&DetourRenderCamera),
        reinterpret_cast<void**>(&g_OrigRenderCamera),
        "LevelRendererCamera::$render",
        logFn
    );

    InstallDetour(
        reinterpret_cast<void*>(offsets.ResolveVA("Dimension::$onBlockChanged")),
        reinterpret_cast<void*>(&DetourDimOnBlockChanged),
        reinterpret_cast<void**>(&g_OrigDimOnBlockChanged),
        "Dimension::$onBlockChanged",
        logFn
    );
    StandaloneChunkStreamer::Instance().Install(bridge, offsets, logFn);

    return !g_Hooks.empty();
}

void StandaloneWorldAdapter::Uninstall() noexcept {
    if (!mInstalled.exchange(false, std::memory_order_acq_rel)) return;
    StandaloneChunkStreamer::Instance().Uninstall();
    for (auto it = g_Hooks.rbegin(); it != g_Hooks.rend(); ++it) {
        MH_DisableHook(it->target);
        MH_RemoveHook(it->target);
    }
    g_Hooks.clear();
    g_Bridge = nullptr;
    mBridge  = nullptr;
}

} // namespace vibrantpt::standalone
