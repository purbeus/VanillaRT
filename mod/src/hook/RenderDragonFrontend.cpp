#include "hook/RenderDragonFrontend.h"
#include "core/SettingsStore.h"
#include "dxr/ActorGeometryCapture.h"
#include "dxr/RdNeutralExposureDXIL.h"
#include "dxr/RdNeutralVolumeDXIL.h"
#include "dxr/RdSelectionOutlinePsDXIL.h"
#include "hook/D3D12Runtime.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace vibrantpt::hook {

namespace {

uint32_t HashPtr(uintptr_t p) noexcept {
    uint64_t x = static_cast<uint64_t>(p);
    x ^= x >> 33u;
    x *= 0xFF51AFD7ED558CCDull;
    x ^= x >> 33u;
    return static_cast<uint32_t>(x);
}

bool IsDeadVvFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
        return true;
    default:
        return false;
    }
}

thread_local ID3D12GraphicsCommandList* tl_LastCmd     = nullptr;
thread_local uintptr_t                  tl_OrigPso     = 0u;
thread_local uint8_t                    tl_OmSkip      = 0u;
thread_local uint8_t                    tl_PsoSkip     = 0u;
thread_local uint8_t                    tl_IsOpaqueMrt = 0u;
ID3D12GraphicsCommandList*              g_HandForwardCmdList = nullptr;
std::unordered_set<std::string>         g_SkipMatDigests;
std::unordered_set<std::string>         g_ActorPrepassDigests;
std::unordered_set<std::string>         g_WaterPrepassDigests;
std::unordered_set<std::string>         g_SkipComputeDigests;
std::unordered_set<std::string>         g_NeutralVolumeDigests;
std::unordered_set<std::string>         g_NeutralExposureDigests;
std::unordered_set<std::string>         g_KeepUiDigests;
std::unordered_set<std::string>         g_SelOutlineDigests;
std::atomic<bool>                       g_SkipDigestsLoaded{ false };
bool IsComputeDxbc(const uint8_t* b, size_t len) noexcept {
    if (b == nullptr || len < 36u) return false;
    if (b[0] != 'D' || b[1] != 'X' || b[2] != 'B' || b[3] != 'C') return false;
    uint32_t chunkCount = 0u;
    std::memcpy(&chunkCount, b + 28u, 4u);
    if (chunkCount == 0u || chunkCount > 32u || 32u + static_cast<size_t>(chunkCount) * 4u > len) {
        return false;
    }
    for (uint32_t c = 0u; c < chunkCount; ++c) {
        uint32_t co = 0u;
        std::memcpy(&co, b + 32u + static_cast<size_t>(c) * 4u, 4u);
        if (static_cast<size_t>(co) + 12u > len) continue;
        const uint8_t* ch = b + co;
        if ((ch[0] == 'D' && ch[1] == 'X' && ch[2] == 'I' && ch[3] == 'L') ||
            (ch[0] == 'S' && ch[1] == 'H' && ch[2] == 'E' && ch[3] == 'X') ||
            (ch[0] == 'S' && ch[1] == 'H' && ch[2] == 'D' && ch[3] == 'R')) {
            uint32_t ver = 0u;
            std::memcpy(&ver, ch + 8u, 4u);
            if ((ver >> 16u) == 5u) { // D3D11/12 SM5 & DXIL Compute Shader program type
                return true;
            }
        }
    }
    return false;
}
std::string ExtractDxbcHex16(const void* bc, size_t len) {
    if (bc == nullptr || len < 32u) return {};
    const auto* b = static_cast<const uint8_t*>(bc);
    if (b[0] != 0x44u || b[1] != 0x58u || b[2] != 0x42u || b[3] != 0x43u) return {};
    char hex[33]{}; static constexpr char kH[] = "0123456789ABCDEF";
    for (int i = 0; i < 16; ++i) { hex[i * 2] = kH[(b[4 + i] >> 4u) & 0xFu]; hex[i * 2 + 1] = kH[b[4 + i] & 0xFu]; }
    return std::string(hex, 32u);
}
void EnsureSkipMaterialDigestsLoaded() noexcept {
    if (g_SkipDigestsLoaded.exchange(true, std::memory_order_acq_rel)) return;
    wchar_t exePath[MAX_PATH]{}; GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path matDir = std::filesystem::path(exePath).parent_path() / L"data" / L"renderer" / L"materials";
    std::error_code ec;
    if (!std::filesystem::exists(matDir, ec)) matDir = L"C:\\XboxGames\\Minecraft for Windows\\Content\\data\\renderer\\materials";
    if (!std::filesystem::exists(matDir, ec)) return;
    static const std::unordered_set<std::string> kSkipSet = {
        "Clouds.material.bin", "CloudsForwardPBR.material.bin",
        "SunMoonForwardPBR.material.bin", "StarsForwardPBR.material.bin",
        "Sky.material.bin", "SkyForwardPBR.material.bin", "EndSky.material.bin", "EndSkyForwardPBR.material.bin", "Cubemap.material.bin",
        "Bloom.material.bin",
        "DeferredMixedResolutionSurfaceRadiance.material.bin",
        "WaterExtinction.material.bin", "DeferredWater.material.bin"
    };
    // w79: Skip redundant volumetric prep + histogram clear/accumulate + BilateralGrid compute passes,
    // and swap VolumeScattering + LuminanceHistogram final adaptation output pass to companion Neutral PSOs
    // writing deterministic float4(0,0,0,1) and 0.18f every spliced frame (zero warmup/ping-pong bugs).
    static const std::unordered_set<std::string> kSkipComputeSet = {
        "BilateralGrid.material.bin", "ClearVolume.material.bin",
        "PopulateVolume.material.bin", "VolumetricsShadows.material.bin"
    };
    // Exact final output CS blobs (u2: RWTexture2D<float> s_AdaptedFrameAverageLuminanceTexture, [numthreads(1,1,1)])
    // across SM5.0 (0FE942D1...), SM6.3 (29FCC237...), and SM6.5 (1E15B940...) in LuminanceHistogram.material.bin.
    static const std::unordered_set<std::string> kNeutralExposureOutputDigests = {
        "0FE942D13768EC0CDD990A3F9F39DA5E",
        "29FCC2371D797FA4B5B05EDB949EAF53",
        "1E15B94083889649954946276A9A3CE4"
    };
    static const std::unordered_set<std::string> kUiKeepSet = {
        "UIBase.material.bin", "UIBlit.material.bin", "UIFill.material.bin",
        "UIGlint.material.bin", "UISprite.material.bin", "UIText.material.bin",
        "ImGui.material.bin", "GamefaceTexturesWithColorMix.material.bin",
        "BeaconBeam.material.bin"
    };
    static const std::unordered_set<std::string> kActorPrepassSet = {
        "ActorPrepass.material.bin", "ActorBannerPrepass.material.bin",
        "ActorGlintPrepass.material.bin", "ActorMultiTexturePrepass.material.bin",
        "ActorPatternGlintPrepass.material.bin", "ActorPatternPrepass.material.bin",
        "ActorTintPrepass.material.bin"
    };
    std::unordered_set<std::string> skipCand, keepUsed, actorCand, nonActorUsed, waterCand, nonWaterUsed, selCand, nonSelUsed;
    std::unordered_set<std::string> csSkipCand, csNeutVolCand, csNeutExpCand, csKeepUsed;
    for (const auto& ent : std::filesystem::directory_iterator(matDir, ec)) {
        if (!ent.is_regular_file()) continue;
        const std::string fn = ent.path().filename().string();
        if (fn.size() <= 13u || fn.substr(fn.size() - 13u) != ".material.bin") continue;
        const bool isSkip    = (kSkipSet.find(fn) != kSkipSet.end());
        const bool isCsSkip  = (kSkipComputeSet.find(fn) != kSkipComputeSet.end());
        const bool isVolScat = (fn == "VolumeScattering.material.bin");
        const bool isLumHist = (fn == "LuminanceHistogram.material.bin");
        const bool isUiKeep  = (kUiKeepSet.find(fn) != kUiKeepSet.end());
        const bool isActor   = (kActorPrepassSet.find(fn) != kActorPrepassSet.end());
        const bool isWater   = (fn == "WaterPrepass.material.bin");
        const bool isSelMat  = (fn == "BlockSelectionOutline.material.bin" || fn == "BlockOutlineSelection.material.bin" ||
                                fn == "BlockSelectionOverlay.material.bin" || fn == "BlockSelectionOverlayBlockEntity.material.bin" ||
                                fn == "CameraAimAssistHighlight.material.bin");
        std::ifstream mf(ent.path(), std::ios::binary); if (!mf.is_open()) continue;
        std::vector<uint8_t> buf((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
        for (size_t o = 0u; o + 32u <= buf.size(); ++o) {
            if (buf[o] == 0x44u && buf[o+1] == 0x58u && buf[o+2] == 0x42u && buf[o+3] == 0x43u) {
                uint32_t sz = 0u; std::memcpy(&sz, buf.data() + o + 24u, 4u);
                if (sz >= 64u && o + sz <= buf.size()) {
                    std::string d = ExtractDxbcHex16(buf.data() + o, sz);
                    if (!d.empty()) {
                        if (IsComputeDxbc(buf.data() + o, sz)) {
                            if (isVolScat) {
                                csNeutVolCand.insert(d);
                            } else if (isLumHist) {
                                if (kNeutralExposureOutputDigests.find(d) != kNeutralExposureOutputDigests.end()) {
                                    csNeutExpCand.insert(d);
                                } else {
                                    csSkipCand.insert(d);
                                }
                            } else if (isCsSkip) {
                                csSkipCand.insert(d);
                            } else {
                                csKeepUsed.insert(d);
                            }
                        }
                        if (isUiKeep) g_KeepUiDigests.insert(d);
                        if (isSkip) skipCand.insert(d); else keepUsed.insert(d);
                        if (isWater) waterCand.insert(d); else nonWaterUsed.insert(d);
                        if (isSelMat) selCand.insert(d); else nonSelUsed.insert(d);
                        if (isActor) actorCand.insert(std::move(d)); else nonActorUsed.insert(std::move(d));
                    }
                    o += sz - 1u;
                }
            }
        }
    }
    for (const auto& d : skipCand)      { if (keepUsed.find(d) == keepUsed.end()) g_SkipMatDigests.insert(d); }
    for (const auto& d : actorCand)     { if (nonActorUsed.find(d) == nonActorUsed.end()) g_ActorPrepassDigests.insert(d); }
    for (const auto& d : waterCand)     { if (nonWaterUsed.find(d) == nonWaterUsed.end()) g_WaterPrepassDigests.insert(d); }
    for (const auto& d : selCand)       { if (nonSelUsed.find(d) == nonSelUsed.end()) g_SelOutlineDigests.insert(d); }
    for (const auto& d : csSkipCand)    { if (csKeepUsed.find(d) == csKeepUsed.end()) g_SkipComputeDigests.insert(d); }
    for (const auto& d : csNeutVolCand) { if (csKeepUsed.find(d) == csKeepUsed.end()) g_NeutralVolumeDigests.insert(d); }
    for (const auto& d : csNeutExpCand) { if (csKeepUsed.find(d) == csKeepUsed.end()) g_NeutralExposureDigests.insert(d); }
    char mdbuf[224]{};
    std::snprintf(mdbuf, sizeof(mdbuf),
        "[RD_PSO_DIGESTS] matDir=\"%s\" actor=%zu sel=%zu vol=%zu exp=%zu",
        matDir.string().c_str(),
        g_ActorPrepassDigests.size(), g_SelOutlineDigests.size(), g_NeutralVolumeDigests.size(), g_NeutralExposureDigests.size());
    D3D12Runtime::LogInfoLine(mdbuf);
}
bool IsUiKeepShader(const D3D12_SHADER_BYTECODE& vs, const D3D12_SHADER_BYTECODE& ps) noexcept {
    if (g_KeepUiDigests.empty()) return false;
    if (ps.pShaderBytecode && ps.BytecodeLength >= 32u && g_KeepUiDigests.count(ExtractDxbcHex16(ps.pShaderBytecode, ps.BytecodeLength))) return true;
    if (vs.pShaderBytecode && vs.BytecodeLength >= 32u && g_KeepUiDigests.count(ExtractDxbcHex16(vs.pShaderBytecode, vs.BytecodeLength))) return true;
    return false;
}
uint8_t ClassifySkipComputeShader(const D3D12_SHADER_BYTECODE& cs) noexcept {
    if (cs.pShaderBytecode && cs.BytecodeLength >= 32u) {
        const std::string hex = ExtractDxbcHex16(cs.pShaderBytecode, cs.BytecodeLength);
        if (g_NeutralVolumeDigests.count(hex) > 0u)   return 2u;
        if (g_NeutralExposureDigests.count(hex) > 0u) return 3u;
        if (g_SkipComputeDigests.count(hex) > 0u)     return 1u;
    }
    return 0u;
}
bool IsExactSkipShader(const D3D12_SHADER_BYTECODE& vs, const D3D12_SHADER_BYTECODE& ps) noexcept {
    if (g_SkipMatDigests.empty()) return false;
    if (ps.pShaderBytecode && ps.BytecodeLength >= 32u && g_SkipMatDigests.count(ExtractDxbcHex16(ps.pShaderBytecode, ps.BytecodeLength))) return true;
    if (vs.pShaderBytecode && vs.BytecodeLength >= 32u && g_SkipMatDigests.count(ExtractDxbcHex16(vs.pShaderBytecode, vs.BytecodeLength))) return true;
    return false;
}
bool IsActorPrepassShader(const D3D12_SHADER_BYTECODE& vs, const D3D12_SHADER_BYTECODE& ps) noexcept {
    if (g_ActorPrepassDigests.empty()) return false;
    if (ps.pShaderBytecode && ps.BytecodeLength >= 32u && g_ActorPrepassDigests.count(ExtractDxbcHex16(ps.pShaderBytecode, ps.BytecodeLength))) return true;
    if (vs.pShaderBytecode && vs.BytecodeLength >= 32u && g_ActorPrepassDigests.count(ExtractDxbcHex16(vs.pShaderBytecode, vs.BytecodeLength))) return true;
    return false;
}
bool IsWaterPrepassShader(const D3D12_SHADER_BYTECODE& vs, const D3D12_SHADER_BYTECODE& ps) noexcept {
    if (g_WaterPrepassDigests.empty()) return false;
    if (ps.pShaderBytecode && ps.BytecodeLength >= 32u && g_WaterPrepassDigests.count(ExtractDxbcHex16(ps.pShaderBytecode, ps.BytecodeLength))) return true;
    if (vs.pShaderBytecode && vs.BytecodeLength >= 32u && g_WaterPrepassDigests.count(ExtractDxbcHex16(vs.pShaderBytecode, vs.BytecodeLength))) return true;
    return false;
}
bool IsSelectionOutlineShader(const D3D12_SHADER_BYTECODE& vs, const D3D12_SHADER_BYTECODE& ps) noexcept {
    // w89: Exact unique BlockSelectionOutline.material.bin VS/PS digests (0 collisions across all 158 retail materials)
    static const std::unordered_set<std::string> kSelDigests = {
        "494DF6244A03E43F2E151EB32125D702",
        "1C5D9A4FF319239B2021F75A85011F2A",
        "EFF19279E3C162EC4DA066FCD5DB193D",
        "BC05F730FD5EF0C90D1974E9BD429CC6",
        "72EAA9C8E6AEA26216710E12FA746FBE",
        "F437942F51FE28405ED14E3B1DE59303",
        "08FEB0D27746ED92E633314D60FF5591",
        "361314966D720FCD8ABACDBAE80472B2",
        "3809CF344F02D7C270E27CAC56E4D8D3",
        "496C3DE6FEE40E4B59C440001A78E4F5",
    };
    if (vs.pShaderBytecode && vs.BytecodeLength >= 32u) { const auto h = ExtractDxbcHex16(vs.pShaderBytecode, vs.BytecodeLength); if (kSelDigests.count(h) || g_SelOutlineDigests.count(h)) return true; }
    if (ps.pShaderBytecode && ps.BytecodeLength >= 32u) { const auto h = ExtractDxbcHex16(ps.pShaderBytecode, ps.BytecodeLength); if (kSelDigests.count(h) || g_SelOutlineDigests.count(h)) return true; }
    return false;
}
struct FeSubobjLayout {
    size_t innerOff  = 0u;
    size_t innerSize = 0u;
    size_t stride    = 0u;
};
template <typename T>
constexpr FeSubobjLayout MakeFeSubobjLayout() noexcept {
    struct alignas(void*) StreamSubobjProbe {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
        T                                   inner;
    };
    return FeSubobjLayout{
        offsetof(StreamSubobjProbe, inner),
        sizeof(T),
        sizeof(StreamSubobjProbe)
    };
}
FeSubobjLayout GetFeSubobjLayout(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE st) noexcept {
    switch (st) {
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:        return MakeFeSubobjLayout<ID3D12RootSignature*>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:                    return MakeFeSubobjLayout<D3D12_SHADER_BYTECODE>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:         return MakeFeSubobjLayout<D3D12_STREAM_OUTPUT_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:                 return MakeFeSubobjLayout<D3D12_BLEND_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK:             return MakeFeSubobjLayout<UINT>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER:            return MakeFeSubobjLayout<D3D12_RASTERIZER_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1:           return MakeFeSubobjLayout<D3D12_RASTERIZER_DESC1>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2:           return MakeFeSubobjLayout<D3D12_RASTERIZER_DESC2>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:         return MakeFeSubobjLayout<D3D12_DEPTH_STENCIL_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1:        return MakeFeSubobjLayout<D3D12_DEPTH_STENCIL_DESC1>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2:        return MakeFeSubobjLayout<D3D12_DEPTH_STENCIL_DESC2>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:          return MakeFeSubobjLayout<D3D12_INPUT_LAYOUT_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:    return MakeFeSubobjLayout<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:    return MakeFeSubobjLayout<D3D12_PRIMITIVE_TOPOLOGY_TYPE>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: return MakeFeSubobjLayout<D3D12_RT_FORMAT_ARRAY>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:  return MakeFeSubobjLayout<DXGI_FORMAT>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:           return MakeFeSubobjLayout<DXGI_SAMPLE_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:            return MakeFeSubobjLayout<D3D12_CACHED_PIPELINE_STATE>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:                 return MakeFeSubobjLayout<D3D12_PIPELINE_STATE_FLAGS>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:       return MakeFeSubobjLayout<D3D12_VIEW_INSTANCING_DESC>();
    default: return {};
    }
}

} // namespace

RenderDragonFrontend& RenderDragonFrontend::Instance() noexcept {
    static RenderDragonFrontend inst;
    return inst;
}

void RenderDragonFrontend::InitializeOnce() noexcept {
    if (mInitialized.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
#if defined(VIBRANTPT_STANDALONE)
    mEnabled     = true;
    mPrimaryMode = true;
#endif
    if (const char* v = std::getenv("VIBRANTPT_FRONTEND"); v != nullptr && std::strcmp(v, "renderdragon") == 0) {
        mEnabled     = true;
        mPrimaryMode = true;
    }
    if (const char* v = std::getenv("VIBRANTPT_DISABLE_LEGACY_PATH"); v != nullptr && v[0] == '1') {
        mEnabled = true;
    }
    if (const char* v = std::getenv("VIBRANTPT_SKIP_VV_COMPUTE"); v != nullptr && v[0] == '0') {
        mSkipVvComputeEnabled = false;
    }
}

RenderDragonFrontend::CmdSkipEntry* RenderDragonFrontend::FindOrInsertCmdEntry(ID3D12GraphicsCommandList* cmdList) noexcept {
    const uintptr_t key = reinterpret_cast<uintptr_t>(cmdList);
    if (key == 0u) return nullptr;
    const uint32_t base = HashPtr(key) & kCmdSkipTableMask;
    for (uint32_t probe = 0u; probe < 16u; ++probe) {
        auto& slot = mCmdSkipTable[(base + probe) & kCmdSkipTableMask];
        uintptr_t cur = slot.cmdPtr.load(std::memory_order_acquire);
        if (cur == key) return &slot;
        if (cur == 0u) {
            uintptr_t expected = 0u;
            if (slot.cmdPtr.compare_exchange_strong(expected, key, std::memory_order_acq_rel, std::memory_order_acquire) ||
                expected == key) {
                return &slot;
            }
        }
    }
    return nullptr;
}

const RenderDragonFrontend::CmdSkipEntry* RenderDragonFrontend::FindCmdEntry(ID3D12GraphicsCommandList* cmdList) const noexcept {
    const uintptr_t key = reinterpret_cast<uintptr_t>(cmdList);
    if (key == 0u) return nullptr;
    const uint32_t base = HashPtr(key) & kCmdSkipTableMask;
    for (uint32_t probe = 0u; probe < 16u; ++probe) {
        const auto& slot = mCmdSkipTable[(base + probe) & kCmdSkipTableMask];
        const uintptr_t cur = slot.cmdPtr.load(std::memory_order_acquire);
        if (cur == key) return &slot;
        if (cur == 0u) return nullptr;
    }
    return nullptr;
}

void RenderDragonFrontend::ClearCmdSkipTable() noexcept {
    for (auto& slot : mCmdSkipTable) {
        slot.omSkip.store(0u, std::memory_order_relaxed);
        slot.psoSkip.store(0u, std::memory_order_relaxed);
        slot.isOpaqueMrt.store(0u, std::memory_order_relaxed);
        slot.origPso.store(0u, std::memory_order_relaxed);
        slot.cmdPtr.store(0u, std::memory_order_release);
    }
}

void RenderDragonFrontend::OnCreateGraphicsPipelineState(ID3D12Device* device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, ID3D12PipelineState* pso, const D3D12_PIPELINE_STATE_STREAM_DESC* streamDesc) noexcept {
    static thread_local bool tl_CreatingSelPso = false;
    InitializeOnce();
    if (tl_CreatingSelPso || !mEnabled || desc == nullptr || pso == nullptr) return;
    EnsureSkipMaterialDigestsLoaded();
    PsoClass cls = PsoClass::Unknown;
    if (desc->PrimitiveTopologyType == D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE && device != nullptr) {
        static std::atomic<uint32_t> sLinePsoLog{ 0u };
        if (sLinePsoLog.fetch_add(1u, std::memory_order_relaxed) < 12u) {
            const std::string vh = (desc->VS.pShaderBytecode && desc->VS.BytecodeLength >= 32u) ? ExtractDxbcHex16(desc->VS.pShaderBytecode, desc->VS.BytecodeLength) : std::string("none");
            const std::string ph = (desc->PS.pShaderBytecode && desc->PS.BytecodeLength >= 32u) ? ExtractDxbcHex16(desc->PS.pShaderBytecode, desc->PS.BytecodeLength) : std::string("none");
            char lbuf[256]{};
            std::snprintf(lbuf, sizeof(lbuf), "[RD_LINE_PSO] via=%s nRT=%u rtv0=%u dsv=%u vs=%.12s ps=%.12s",
                (streamDesc != nullptr) ? "stream" : "gfxDesc", static_cast<unsigned>(desc->NumRenderTargets),
                (desc->NumRenderTargets > 0u) ? static_cast<unsigned>(desc->RTVFormats[0]) : 0u,
                static_cast<unsigned>(desc->DSVFormat), vh.c_str(), ph.c_str());
            D3D12Runtime::LogInfoLine(lbuf);
        }
    }
    const bool isLineWorldPso = (desc->PrimitiveTopologyType == D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE &&
                                 desc->DSVFormat != DXGI_FORMAT_UNKNOWN && desc->NumRenderTargets == 1u &&
                                 (desc->RTVFormats[0] == DXGI_FORMAT_R11G11B10_FLOAT || desc->RTVFormats[0] == DXGI_FORMAT_R16G16B16A16_FLOAT));
    if (IsUiKeepShader(desc->VS, desc->PS)) {
        cls = PsoClass::UiKeep;
    } else if (IsSelectionOutlineShader(desc->VS, desc->PS) || isLineWorldPso) {
        cls = PsoClass::SelectionOutline;
    } else if (IsExactSkipShader(desc->VS, desc->PS)) {
        cls = PsoClass::ExactSkip;
    } else if (desc->NumRenderTargets == 0u &&
               (desc->DSVFormat == DXGI_FORMAT_D16_UNORM || desc->DSVFormat == DXGI_FORMAT_R16_TYPELESS)) {
        // w56: Classify ShadowMap BEFORE ActorPrepass so 89 actor shadow-cascade draws/frame are skipped!
        cls = PsoClass::ShadowMap;
    } else if (IsActorPrepassShader(desc->VS, desc->PS)) {
        cls = PsoClass::ActorPrepass;
        mClassifiedActorPsos.fetch_add(1u, std::memory_order_relaxed);
        dxr::ActorGeometryCapture::Instance().RegisterActorPso(pso, desc->InputLayout, desc->VS);
    } else if (IsWaterPrepassShader(desc->VS, desc->PS)) {
        cls = PsoClass::WaterPrepass;
    } else if (desc->NumRenderTargets == 3u &&
               desc->RTVFormats[0] == DXGI_FORMAT_R16G16B16A16_UINT &&
               desc->RTVFormats[1] == DXGI_FORMAT_R8G8B8A8_UNORM &&
               desc->RTVFormats[2] == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        cls = PsoClass::AllowGeom;
    } else if ((desc->NumRenderTargets == 1u || desc->NumRenderTargets == 2u) &&
               desc->RTVFormats[0] == DXGI_FORMAT_R11G11B10_FLOAT &&
               desc->DSVFormat != DXGI_FORMAT_UNKNOWN) {
        // RenderChunkForwardPBR (portals/stained glass) & ItemInHandForwardPBR (held/offhand item)
        cls = PsoClass::AllowGeom;
    } else if (desc->DSVFormat == DXGI_FORMAT_UNKNOWN && desc->NumRenderTargets >= 1u && desc->NumRenderTargets <= 4u) {
        bool allDead = true;
        for (UINT i = 0u; i < desc->NumRenderTargets; ++i) {
            if (!IsDeadVvFormat(desc->RTVFormats[i])) {
                allDead = false;
                break;
            }
        }
        if (allDead) {
            cls = PsoClass::DeadVvPost;
        }
    }

    Microsoft::WRL::ComPtr<ID3D12PipelineState> selCompPso;
    if (cls == PsoClass::SelectionOutline && device != nullptr) {
        static std::atomic<uint32_t> sSelSeenCnt{ 0u };
        if (sSelSeenCnt.fetch_add(1u, std::memory_order_relaxed) < 8u) {
            char sb[224]{}; std::snprintf(sb, sizeof(sb), "[RD_SEL_SEEN] via=%s orig=%p nRT=%u rtv0=%u dsv=%u", (streamDesc != nullptr) ? "stream" : "gfxDesc", static_cast<void*>(pso), static_cast<unsigned>(desc->NumRenderTargets), (desc->NumRenderTargets > 0u) ? static_cast<unsigned>(desc->RTVFormats[0]) : 0u, static_cast<unsigned>(desc->DSVFormat));
            D3D12Runtime::LogInfoLine(sb); D3D12Runtime::LogCalibrationLine(sb);
        }
    }
    if (cls == PsoClass::SelectionOutline && device != nullptr && desc->NumRenderTargets >= 1u &&
        (desc->RTVFormats[0] == DXGI_FORMAT_R11G11B10_FLOAT || desc->RTVFormats[0] == DXGI_FORMAT_R16G16B16A16_FLOAT)) {
        const D3D12_SHADER_BYTECODE newPs{ kRdSelectionOutlinePsDXIL, sizeof(kRdSelectionOutlinePsDXIL) };
        HRESULT hr = E_FAIL;
        if (streamDesc != nullptr && streamDesc->pPipelineStateSubobjectStream != nullptr && streamDesc->SizeInBytes >= 8u) {
            Microsoft::WRL::ComPtr<ID3D12Device2> dev2;
            if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dev2))) && dev2 != nullptr) {
                std::vector<uint8_t> streamCopy(
                    static_cast<const uint8_t*>(streamDesc->pPipelineStateSubobjectStream),
                    static_cast<const uint8_t*>(streamDesc->pPipelineStateSubobjectStream) + streamDesc->SizeInBytes
                );
                bool patchedPs = false;
                size_t off = 0u;
                while (off + sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE) <= streamCopy.size()) {
                    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE st{};
                    std::memcpy(&st, streamCopy.data() + off, sizeof(st));
                    const FeSubobjLayout lay = GetFeSubobjLayout(st);
                    if (lay.stride == 0u || off + lay.innerOff + lay.innerSize > streamCopy.size()) break;
                    if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS) {
                        std::memcpy(streamCopy.data() + off + lay.innerOff, &newPs, sizeof(newPs));
                        patchedPs = true;
                    } else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND) {
                        D3D12_BLEND_DESC bd{};
                        std::memcpy(&bd, streamCopy.data() + off + lay.innerOff, sizeof(bd));
                        bd.RenderTarget[0].BlendEnable           = FALSE;
                        bd.RenderTarget[0].LogicOpEnable         = FALSE;
                        bd.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
                        std::memcpy(streamCopy.data() + off + lay.innerOff, &bd, sizeof(bd));
                    }
                    off += lay.stride;
                }
                if (patchedPs) {
                    D3D12_PIPELINE_STATE_STREAM_DESC modStream{};
                    modStream.SizeInBytes                   = streamCopy.size();
                    modStream.pPipelineStateSubobjectStream = streamCopy.data();
                    tl_CreatingSelPso = true;
                    hr = dev2->CreatePipelineState(&modStream, IID_PPV_ARGS(&selCompPso));
                    tl_CreatingSelPso = false;
                }
            }
        } else if (desc->pRootSignature != nullptr) {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC gd = *desc;
            gd.PS = newPs;
            gd.BlendState.RenderTarget[0].BlendEnable           = FALSE;
            gd.BlendState.RenderTarget[0].LogicOpEnable         = FALSE;
            gd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            gd.CachedPSO = {};
            tl_CreatingSelPso = true;
            hr = device->CreateGraphicsPipelineState(&gd, IID_PPV_ARGS(&selCompPso));
            tl_CreatingSelPso = false;
        }
        if (FAILED(hr)) selCompPso.Reset();
        static std::atomic<uint32_t> sSelLogCnt{ 0u };
        if (sSelLogCnt.fetch_add(1u, std::memory_order_relaxed) < 4u) {
            char sbuf[224]{};
            std::snprintf(sbuf, sizeof(sbuf), "[RD_SEL_PSO] via=%s orig=%p comp=%p rtv0=%u dsv=%u hr=0x%08X",
                (streamDesc != nullptr) ? "stream" : "gfxDesc", static_cast<void*>(pso), static_cast<void*>(selCompPso.Get()),
                static_cast<unsigned>(desc->RTVFormats[0]), static_cast<unsigned>(desc->DSVFormat), static_cast<unsigned>(hr));
            D3D12Runtime::LogInfoLine(sbuf);
            D3D12Runtime::LogCalibrationLine(sbuf);
        }
    }
    if (cls != PsoClass::Unknown) {
        std::unique_lock<std::shared_mutex> lk(mPsoMutex);
        mPsoClasses[pso] = cls;
        if (selCompPso != nullptr) {
            mSelectionPsoMap[pso] = std::move(selCompPso);
        }
        mPsoMapVersion.fetch_add(1ull, std::memory_order_release);
        mClassifiedGfxPsos.fetch_add(1u, std::memory_order_relaxed);
    }
}

void RenderDragonFrontend::OnCreateComputePipelineState(ID3D12Device* device, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, ID3D12PipelineState* pso) noexcept {
    static thread_local bool tl_CreatingNeutralPso = false;
    InitializeOnce();
    if (tl_CreatingNeutralPso || !mEnabled || desc == nullptr || pso == nullptr) return;
    EnsureSkipMaterialDigestsLoaded();
    const uint8_t clsCode = ClassifySkipComputeShader(desc->CS);
    if (clsCode == 0u) return; // Spare Mip/FSR1/UI/atlas compute shaders across resize
    const PsoClass cls = (clsCode == 2u) ? PsoClass::VvNeutralVolume
                       : (clsCode == 3u) ? PsoClass::VvNeutralExposure
                       : PsoClass::VvCompute;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> neutralPso;
    if (cls == PsoClass::VvNeutralVolume || cls == PsoClass::VvNeutralExposure) {
        const char* passName = (cls == PsoClass::VvNeutralVolume) ? "VolumeScattering" : "LuminanceHistogram";
        if (device != nullptr && desc->pRootSignature != nullptr) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC nd{};
            nd.pRootSignature = desc->pRootSignature;
            nd.NodeMask       = desc->NodeMask;
            nd.CS             = (cls == PsoClass::VvNeutralVolume)
                                    ? D3D12_SHADER_BYTECODE{ kRdNeutralVolumeDXIL, sizeof(kRdNeutralVolumeDXIL) }
                                    : D3D12_SHADER_BYTECODE{ kRdNeutralExposureDXIL, sizeof(kRdNeutralExposureDXIL) };
            tl_CreatingNeutralPso = true;
            const HRESULT hr = device->CreateComputePipelineState(&nd, IID_PPV_ARGS(&neutralPso));
            tl_CreatingNeutralPso = false;
            char lbuf[224]{};
            if (SUCCEEDED(hr) && neutralPso != nullptr) {
                std::snprintf(lbuf, sizeof(lbuf),
                    "[RD_NEUTRAL_PSO] Created companion neutral PSO for %s (orig=%p neutral=%p rootSig=%p)",
                    passName, static_cast<void*>(pso), static_cast<void*>(neutralPso.Get()),
                    static_cast<void*>(desc->pRootSignature));
            } else {
                neutralPso.Reset();
                std::snprintf(lbuf, sizeof(lbuf),
                    "[RD_NEUTRAL_PSO] WARN: CreateComputePipelineState failed for %s (hr=0x%08X orig=%p rootSig=%p); falling back cleanly",
                    passName, static_cast<unsigned>(hr), static_cast<void*>(pso),
                    static_cast<void*>(desc->pRootSignature));
            }
            D3D12Runtime::LogCalibrationLine(lbuf);
        } else {
            char lbuf[192]{};
            std::snprintf(lbuf, sizeof(lbuf),
                "[RD_NEUTRAL_PSO] WARN: Missing device/rootSig for %s (dev=%p rootSig=%p); falling back cleanly",
                passName, static_cast<void*>(device), static_cast<void*>(desc->pRootSignature));
            D3D12Runtime::LogCalibrationLine(lbuf);
        }
    }
    std::unique_lock<std::shared_mutex> lk(mPsoMutex);
    mPsoClasses[pso] = cls;
    mPsoMapVersion.fetch_add(1ull, std::memory_order_release);
    if (neutralPso != nullptr) {
        mNeutralPsoMap[pso] = std::move(neutralPso);
    }
    mClassifiedCsPsos.fetch_add(1u, std::memory_order_relaxed);
}
void RenderDragonFrontend::OnCreatePipelineStateStream(ID3D12Device* device, const D3D12_PIPELINE_STATE_STREAM_DESC* desc, ID3D12PipelineState* pso) noexcept {
    InitializeOnce();
    if (!mEnabled || desc == nullptr || desc->pPipelineStateSubobjectStream == nullptr || desc->SizeInBytes < 8u || pso == nullptr) return;
    D3D12_SHADER_BYTECODE vs{}, ps{}, cs{}; bool isCs = false; D3D12_RT_FORMAT_ARRAY rta{}; DXGI_FORMAT dsv = DXGI_FORMAT_UNKNOWN;
    D3D12_INPUT_LAYOUT_DESC il{}; ID3D12RootSignature* rootSig = nullptr; UINT nodeMask = 0u;
    const auto* cur = static_cast<const uint8_t*>(desc->pPipelineStateSubobjectStream); const auto* end = cur + desc->SizeInBytes;
    while (cur + sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE) <= end) {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE st{}; std::memcpy(&st, cur, sizeof(st));
        const FeSubobjLayout lay = GetFeSubobjLayout(st);
        if (lay.stride == 0u) break;
        const uint8_t* pay = cur + lay.innerOff;
        if (pay + lay.innerSize > end) break;
        if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE) std::memcpy(&rootSig, pay, lay.innerSize);
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK) std::memcpy(&nodeMask, pay, lay.innerSize);
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS) std::memcpy(&vs, pay, lay.innerSize);
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS) std::memcpy(&ps, pay, lay.innerSize);
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS) { std::memcpy(&cs, pay, lay.innerSize); isCs = true; }
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT) std::memcpy(&il, pay, lay.innerSize);
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS) std::memcpy(&rta, pay, lay.innerSize);
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT) std::memcpy(&dsv, pay, lay.innerSize);
        cur += lay.stride;
    }
    if (isCs) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC csDesc{};
        csDesc.pRootSignature = rootSig;
        csDesc.CS             = cs;
        csDesc.NodeMask       = nodeMask;
        OnCreateComputePipelineState(device, &csDesc, pso);
        return;
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC synth{}; synth.pRootSignature = rootSig; synth.VS = vs; synth.PS = ps; synth.InputLayout = il;
    synth.NumRenderTargets = (rta.NumRenderTargets <= 8u) ? rta.NumRenderTargets : 8u;
    for (UINT i = 0u; i < synth.NumRenderTargets; ++i) synth.RTVFormats[i] = rta.RTFormats[i];
    synth.DSVFormat = dsv; OnCreateGraphicsPipelineState(device, &synth, pso, desc);
}

void RenderDragonFrontend::OnCommandListReset(ID3D12GraphicsCommandList* cmdList) noexcept {
    if (!mEnabled || cmdList == nullptr) return;
    if (tl_LastCmd == cmdList) {
        tl_OmSkip      = 0u;
        tl_PsoSkip     = 0u;
        tl_IsOpaqueMrt = 0u;
        tl_OrigPso     = 0u;
    }
    if (auto* e = FindOrInsertCmdEntry(cmdList)) {
        e->omSkip.store(0u, std::memory_order_relaxed);
        e->psoSkip.store(0u, std::memory_order_relaxed);
        e->isOpaqueMrt.store(0u, std::memory_order_relaxed); e->hasBarrierOrDispatch.store(0u, std::memory_order_relaxed);
        e->origPso.store(0u, std::memory_order_relaxed);
    }
}

void RenderDragonFrontend::OnSetPipelineState(ID3D12GraphicsCommandList* cmdList, ID3D12PipelineState* pso) noexcept {
    if (!mEnabled || cmdList == nullptr) return;
    uint8_t pSkip = 0u;
    if (pso != nullptr && (mClassifiedGfxPsos.load(std::memory_order_relaxed) > 0u || mClassifiedCsPsos.load(std::memory_order_relaxed) > 0u)) {
        struct PsoLru { ID3D12PipelineState* k; uint8_t v; };
        static thread_local uint64_t tl_PsoCacheVer = 0ull;
        static thread_local PsoLru   tl_PsoCache[8]{};
        static thread_local uint32_t tl_PsoCursor = 0u;
        const uint64_t curVer = mPsoMapVersion.load(std::memory_order_acquire);
        if (tl_PsoCacheVer != curVer) { std::memset(tl_PsoCache, 0, sizeof(tl_PsoCache)); tl_PsoCacheVer = curVer; tl_PsoCursor = 0u; }
        bool hit = false;
        for (uint32_t ci = 0u; ci < 8u; ++ci) {
            if (tl_PsoCache[ci].k == pso) { pSkip = tl_PsoCache[ci].v; hit = true; break; }
        }
        if (!hit) {
            std::shared_lock<std::shared_mutex> lk(mPsoMutex);
            auto it = mPsoClasses.find(pso);
            if (it != mPsoClasses.end()) pSkip = static_cast<uint8_t>(it->second);
            tl_PsoCache[tl_PsoCursor & 7u] = { pso, pSkip };
            ++tl_PsoCursor;
        }
    }
    const uintptr_t psoPtr = reinterpret_cast<uintptr_t>(pso);
    uint8_t isOpq = 0u;
    if (tl_LastCmd == cmdList) {
        tl_PsoSkip = pSkip;
        tl_OrigPso = psoPtr;
        isOpq      = tl_IsOpaqueMrt;
    }
    if (auto* e = FindOrInsertCmdEntry(cmdList)) {
        e->psoSkip.store(pSkip, std::memory_order_relaxed);
        e->origPso.store(psoPtr, std::memory_order_relaxed);
        isOpq = e->isOpaqueMrt.load(std::memory_order_relaxed);
    }
    if (pSkip == static_cast<uint8_t>(PsoClass::ActorPrepass) && isOpq != 0u) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mTargets.firstActorPrepassCmdList == nullptr) {
            mTargets.firstActorPrepassCmdList = cmdList;
        }
    } else if (pSkip == static_cast<uint8_t>(PsoClass::SelectionOutline) && mLocked) {
        std::lock_guard<std::mutex> lock(mMutex);
        mTargets.selectionOutlineCmdList = cmdList;
    }
}

void RenderDragonFrontend::OnOMSetRenderTargets(
    ID3D12GraphicsCommandList* cmdList,
    uint32_t                   numRTVs,
    ID3D12Resource* const*     rtvs,
    ID3D12Resource*            dsv,
    uint32_t                   swapW,
    uint32_t                   swapH,
    bool                       firstRtvIsBackbuffer
) noexcept {
    if (!mEnabled) {
        return;
    }

    std::lock_guard<std::mutex> lock(mMutex);

    bool isShadowDsv = false;
    if (cmdList != nullptr) {
        if (numRTVs == 0u && dsv != nullptr) {
            const D3D12_RESOURCE_DESC dd = dsv->GetDesc();
            isShadowDsv = (dd.Width >= 1024u && dd.Height >= 1024u &&
                (dd.Format == DXGI_FORMAT_R16_TYPELESS || dd.Format == DXGI_FORMAT_D16_UNORM));
            if (isShadowDsv) {
                if (mDisqualifiedShadowCmdLists.find(cmdList) == mDisqualifiedShadowCmdLists.end()) {
                    mShadowCandidateCmdLists.insert(cmdList);
                }
            } else {
                mDisqualifiedShadowCmdLists.insert(cmdList);
                mShadowCandidateCmdLists.erase(cmdList);
            }
        } else {
            mDisqualifiedShadowCmdLists.insert(cmdList);
            mShadowCandidateCmdLists.erase(cmdList);
        }
    }

    if (cmdList != nullptr && mLocked && mLastFrameSpliced.load(std::memory_order_relaxed)) {
        uint8_t skipKind = 0u;
        if (firstRtvIsBackbuffer) {
            skipKind = 4u; // Swapchain HUD/Pause/EXP bar unconditionally allowed
        } else if (numRTVs == 0u && dsv != nullptr) {
            if (isShadowDsv && mSkipShadowsActive.load(std::memory_order_relaxed)) {
                skipKind = 1u;
            }
        } else if (mSkipVvActive.load(std::memory_order_relaxed) && !firstRtvIsBackbuffer && numRTVs >= 1u && rtvs != nullptr) {
            const bool isGbufMrt = (numRTVs == 3u && rtvs[0] != nullptr &&
                                    rtvs[0]->GetDesc().Format == DXGI_FORMAT_R16G16B16A16_UINT);
            if (!isGbufMrt) {
                const bool fwdActive = mForwardSpliceActive.load(std::memory_order_relaxed);
                const bool isForwardGeomPass = fwdActive && (dsv != nullptr) && (rtvs[0] == mTargets.deferredHdr);
                const bool isPostDeferredPair = !fwdActive && (numRTVs >= 2u && rtvs[0] == mTargets.deferredHdr);
                bool allDeadVv = !isForwardGeomPass;
                bool hasSmallProbeRt = false;
                for (uint32_t ri = 0u; ri < numRTVs; ++ri) {
                    ID3D12Resource* r = rtvs[ri];
                    if (r == nullptr) { allDeadVv = false; continue; }
                    const D3D12_RESOURCE_DESC rd = r->GetDesc();
                    const bool isSmallNoDsv = ((rd.Width < 320u || rd.Height < 180u) && (dsv == nullptr));
                    const bool isSquareProbe = ((rd.Width == rd.Height && rd.Width <= 256u) || (rd.DepthOrArraySize >= 6u) || isSmallNoDsv);
                    if (isSquareProbe) {
                        // w40-B2: Spare square/cubemap SkyProbe & IBL targets (128x128), while reclaiming 240x135 R16G16F & bloom mips!
                        hasSmallProbeRt = true;
                        allDeadVv = false;
                        break;
                    }
                    if (!allDeadVv) continue;
                    if (r == mTargets.gbuf0Uint16 || r == mTargets.gbuf1Unorm8 ||
                        (r == mTargets.gbuf2Fp16 && !isPostDeferredPair) ||
                        (fwdActive && r == mTargets.linearDepthR32)) {
                        allDeadVv = false;
                        continue;
                    }
                    const bool isDeadTarget =
                        (r == mTargets.deferredHdr && dsv == nullptr) ||
                        (!fwdActive && r == mTargets.deferredHdr) ||
                        (!fwdActive && r == mTargets.linearDepthR32) ||
                        (r == mTargets.preHudLdr && dsv == nullptr) ||
                        (rd.Format == DXGI_FORMAT_R11G11B10_FLOAT && r != mTargets.deferredHdr) ||
                        (rd.Format == DXGI_FORMAT_R16_FLOAT) ||
                        (rd.Format == DXGI_FORMAT_R16G16_FLOAT) ||
                        (rd.Format == DXGI_FORMAT_R16G16B16A16_UNORM) ||
                        (rd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && dsv == nullptr);
                    if (!isDeadTarget) {
                        allDeadVv = false;
                    }
                }
                if (isForwardGeomPass || hasSmallProbeRt) {
                    skipKind = 3u; // Force-allow (overrides PsoClass::DeadVvPost)
                } else if (allDeadVv) {
                    skipKind = 2u;
                }
            }
        }
        if (auto* e = FindOrInsertCmdEntry(cmdList)) {
            e->omSkip.store(skipKind, std::memory_order_relaxed);
            tl_LastCmd = cmdList;
            tl_OmSkip  = skipKind;
            tl_PsoSkip = e->psoSkip.load(std::memory_order_relaxed);
            tl_OrigPso = e->origPso.load(std::memory_order_relaxed);
        }
    }

    if (cmdList != nullptr && mLocked) {
        bool allDeadVvTargets = (numRTVs >= 1u && rtvs != nullptr && !firstRtvIsBackbuffer && dsv == nullptr);
        if (allDeadVvTargets) {
            for (uint32_t ri = 0u; ri < numRTVs; ++ri) {
                ID3D12Resource* r = rtvs[ri];
                if (r == nullptr || r == mTargets.gbuf0Uint16 || r == mTargets.gbuf1Unorm8 ||
                    r == mTargets.gbuf2Fp16 || r == mTargets.preHudLdr) {
                    allDeadVvTargets = false;
                    break;
                }
                const D3D12_RESOURCE_DESC rd = r->GetDesc();
                const bool isVvHdrOrBloom = (r == mTargets.deferredHdr || r == mTargets.linearDepthR32 ||
                                             rd.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
                                             rd.Format == DXGI_FORMAT_R16_FLOAT);
                if (!isVvHdrOrBloom) {
                    allDeadVvTargets = false;
                    break;
                }
            }
        }
        if (allDeadVvTargets) {
            if (mDisqualifiedDeadVvCmdLists.find(cmdList) == mDisqualifiedDeadVvCmdLists.end()) {
                mDeadVvCandidateCmdLists.insert(cmdList);
            }
        } else {
            mDisqualifiedDeadVvCmdLists.insert(cmdList);
            mDeadVvCandidateCmdLists.erase(cmdList);
        }
    }

    if (cmdList != nullptr) {
        if (auto* e = FindOrInsertCmdEntry(cmdList)) {
            e->isOpaqueMrt.store(0u, std::memory_order_relaxed);
            if (tl_LastCmd == cmdList) tl_IsOpaqueMrt = 0u;
        }
    }
    if (rtvs == nullptr) {
        return;
    }

    // 1. w39k-1: Resolution-independent 3-RT Vibrant Visuals G-buffer lock (works at any Bedrock resolution scale!).
    if (numRTVs == 3u && rtvs[0] != nullptr && rtvs[1] != nullptr && rtvs[2] != nullptr && dsv != nullptr) {
        const D3D12_RESOURCE_DESC d0 = rtvs[0]->GetDesc();
        const D3D12_RESOURCE_DESC d1 = rtvs[1]->GetDesc();
        const D3D12_RESOURCE_DESC d2 = rtvs[2]->GetDesc();
        if (d0.Width >= 320u && d0.Height >= 180u &&
            d1.Width == d0.Width && d1.Height == d0.Height &&
            d2.Width == d0.Width && d2.Height == d0.Height &&
            d0.Format == DXGI_FORMAT_R16G16B16A16_UINT &&
            d1.Format == DXGI_FORMAT_R8G8B8A8_UNORM &&
            d2.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
            const uint32_t gW = static_cast<uint32_t>(d0.Width);
            const uint32_t gH = d0.Height;
            if (mTargets.width != 0u && (mTargets.width != gW || mTargets.height != gH)) {
                // w49/w77: Full per-frame target/latch reset on resolution change so all MRTs + forward/hand
                // latches re-lock cleanly at the new size in the very same frame without stale pointers.
                mTargets                   = {};
                g_HandForwardCmdList       = nullptr;
                mOpaqueDsvLockedThisFrame  = false;
                mDepthRolesLockedByBarrier = false; mAtomDepthRolesLocked.store(false, std::memory_order_relaxed); mAtomOpaqueDepth.store(nullptr, std::memory_order_relaxed); mAtomTranslucentDepth.store(nullptr, std::memory_order_relaxed); mAtomGbuf0.store(nullptr, std::memory_order_relaxed); mAtomPreHudLdr.store(nullptr, std::memory_order_relaxed); mAtomDeferredHdr.store(nullptr, std::memory_order_relaxed);
                mGbufDoneCmdLists.clear();
                mSsrCompositeCmdLists.clear();
                mForwardBeginCmdLists.clear();
                mForwardEndCmdLists.clear();
                mShadowCandidateCmdLists.clear();
                mDisqualifiedShadowCmdLists.clear();
                mDeadVvCandidateCmdLists.clear();
                mDisqualifiedDeadVvCmdLists.clear();
                mLocked                    = false;
                mLastFrameSpliced.store(false, std::memory_order_relaxed);
                mSkipShadowsActive.store(false, std::memory_order_relaxed);
                mSkipVvActive.store(false, std::memory_order_relaxed);
                mForwardSpliceActive.store(false, std::memory_order_relaxed);
                ClearCmdSkipTable();
                tl_LastCmd     = nullptr;
                tl_OrigPso     = 0u;
                tl_OmSkip      = 0u;
                tl_PsoSkip     = 0u;
                tl_IsOpaqueMrt = 0u;
            }
            mTargets.gbuf0Uint16 = rtvs[0];
            mTargets.gbuf1Unorm8 = rtvs[1];
            mTargets.gbuf2Fp16   = rtvs[2];
            mAtomGbuf0.store(rtvs[0], std::memory_order_relaxed);
            mTargets.width       = gW;
            mTargets.height      = gH;
            const D3D12_RESOURCE_DESC dsvDesc = dsv->GetDesc();
            const bool dsvMatchesGbuf = (dsvDesc.Width == gW && dsvDesc.Height == gH);
            if (!mDepthRolesLockedByBarrier && dsvMatchesGbuf) {
                if (!mOpaqueDsvLockedThisFrame) {
                    mTargets.opaqueDepth      = dsv;
                    mAtomOpaqueDepth.store(dsv, std::memory_order_relaxed);
                    mOpaqueDsvLockedThisFrame = true;
                } else if (dsv != mTargets.opaqueDepth) {
                    mTargets.translucentDepth = dsv; mAtomTranslucentDepth.store(dsv, std::memory_order_relaxed);
                    mTargets.translucentSeenThisFrame = true;
                }
            } else if (dsvMatchesGbuf && dsv != mTargets.opaqueDepth) {
                if (mTargets.translucentDepth == nullptr) {
                    mTargets.translucentDepth = dsv; mAtomTranslucentDepth.store(dsv, std::memory_order_relaxed);
                }
                if (dsv == mTargets.translucentDepth) {
                    mTargets.translucentSeenThisFrame = true;
                }
            }
            if (dsvMatchesGbuf && mTargets.opaqueDepth != nullptr && dsv == mTargets.opaqueDepth) {
                mTargets.gbufSeenThisFrame = true;
            }
            if (mTargets.HasOpaqueGBuffer()) {
                mLocked = true;
            }
            const bool isMainOpaque = dsvMatchesGbuf && (dsv == mTargets.opaqueDepth);
            if (cmdList != nullptr) {
                if (auto* e = FindOrInsertCmdEntry(cmdList)) {
                    const uint8_t opqFlag = isMainOpaque ? 1u : 0u;
                    e->isOpaqueMrt.store(opqFlag, std::memory_order_relaxed);
                    tl_LastCmd     = cmdList;
                    tl_IsOpaqueMrt = opqFlag;
                    tl_OmSkip      = e->omSkip.load(std::memory_order_relaxed);
                    tl_PsoSkip     = e->psoSkip.load(std::memory_order_relaxed);
                    tl_OrigPso     = e->origPso.load(std::memory_order_relaxed);
                }
            }
            return;
        }
    }

    // 2. Secondary single-RT markers matched against G-buffer resolution (fallback to swapW/H before first G-buffer lock)
    const uint32_t refW = (mTargets.width > 0u) ? mTargets.width : swapW;
    const uint32_t refH = (mTargets.height > 0u) ? mTargets.height : swapH;
    if (numRTVs == 1u && rtvs[0] != nullptr && refW > 0u && refH > 0u) {
        const D3D12_RESOURCE_DESC d0 = rtvs[0]->GetDesc();
        if (d0.Width == refW && d0.Height == refH) {
            if (d0.Format == DXGI_FORMAT_R32_FLOAT && dsv == nullptr) {
                mTargets.linearDepthR32 = rtvs[0];
            } else if (d0.Format == DXGI_FORMAT_R11G11B10_FLOAT && dsv != nullptr && (dsv == mTargets.opaqueDepth || dsv == mTargets.translucentDepth)) {
                mTargets.deferredHdr = rtvs[0];
                mTargets.deferredHdrSeenThisFrame = true;
                mAtomDeferredHdr.store(rtvs[0], std::memory_order_relaxed);
            } else if (d0.Format == DXGI_FORMAT_R8G8B8A8_UNORM && dsv == nullptr && !firstRtvIsBackbuffer) {
                mTargets.preHudLdr = rtvs[0];
                mTargets.preHudSeenThisFrame = true;
                mAtomPreHudLdr.store(rtvs[0], std::memory_order_relaxed);
            } else if (mLocked && rtvs[0] == mTargets.deferredHdr && dsv == nullptr && cmdList != nullptr) {
                mSsrCompositeCmdLists.insert(cmdList);
                mTargets.ssrCompositeCmdList = cmdList;
            }
        }
    }
    if (mLocked && numRTVs >= 1u && rtvs[0] != nullptr && rtvs[0] == mTargets.deferredHdr &&
        dsv != nullptr && dsv != mTargets.opaqueDepth && dsv != mTargets.translucentDepth) {
        const D3D12_RESOURCE_DESC dd = dsv->GetDesc();
        if (dd.Width == mTargets.width && dd.Height == mTargets.height) {
            mTargets.handDepth   = dsv;
            g_HandForwardCmdList = cmdList;
        }
    }

    if (mLocked && !firstRtvIsBackbuffer && numRTVs >= 1u && rtvs[0] != nullptr && mPostRtLogCount < 24u && refW > 0u && refH > 0u) {
        const D3D12_RESOURCE_DESC d0 = rtvs[0]->GetDesc();
        if (d0.Width == refW && d0.Height == refH) {
            const uint32_t f0 = static_cast<uint32_t>(d0.Format);
            const uint32_t f1 = (numRTVs >= 2u && rtvs[1] != nullptr) ? static_cast<uint32_t>(rtvs[1]->GetDesc().Format) : 0u;
            const uint32_t df = (dsv != nullptr) ? static_cast<uint32_t>(dsv->GetDesc().Format) : 0u;
            const uint64_t sig = (static_cast<uint64_t>(numRTVs) << 48u) | (static_cast<uint64_t>(f0) << 32u) | (static_cast<uint64_t>(f1) << 16u) | df;
            if (mLoggedPostRtKeys.insert(sig).second) {
                ++mPostRtLogCount;
                char pbuf[256]{};
                std::snprintf(
                    pbuf, sizeof(pbuf),
                    "[RD_POST_RT] nRT=%u rt0=%p(f=%u) rt1=%p(f=%u) dsv=%p(f=%u isOpq=%d isTr=%d)",
                    numRTVs, static_cast<void*>(rtvs[0]), f0,
                    (numRTVs >= 2u) ? static_cast<void*>(rtvs[1]) : nullptr, f1,
                    static_cast<void*>(dsv), df,
                    (dsv != nullptr && dsv == mTargets.opaqueDepth) ? 1 : 0,
                    (dsv != nullptr && dsv == mTargets.translucentDepth) ? 1 : 0
                );
                D3D12Runtime::LogCalibrationLine(pbuf);
            }
        }
    }
}

void RenderDragonFrontend::OnResourceBarrier(
    ID3D12GraphicsCommandList* cmdList,
    ID3D12Resource*            res,
    D3D12_RESOURCE_STATES      beforeState,
    D3D12_RESOURCE_STATES      afterState
) noexcept {
    if (!mEnabled || cmdList == nullptr || res == nullptr) {
        return;
    }
    if (auto* e = FindOrInsertCmdEntry(cmdList)) e->hasBarrierOrDispatch.store(1u, std::memory_order_relaxed);
    const bool isWatched = (res == mAtomGbuf0.load(std::memory_order_relaxed)) || (res == mAtomPreHudLdr.load(std::memory_order_relaxed)) || (res == mAtomDeferredHdr.load(std::memory_order_relaxed)) || (res == mAtomOpaqueDepth.load(std::memory_order_relaxed)) || (res == mAtomTranslucentDepth.load(std::memory_order_relaxed));
    const bool mayLockD = !mAtomDepthRolesLocked.load(std::memory_order_relaxed) && ((((beforeState & D3D12_RESOURCE_STATE_DEPTH_WRITE) != 0) && ((afterState & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0)) || ((afterState & D3D12_RESOURCE_STATE_COPY_DEST) != 0));
    if (!isWatched && !mayLockD) return;
    std::lock_guard<std::mutex> lock(mMutex);

    if (mTargets.width > 0u && mTargets.height > 0u) {
        const bool isCopySrc = ((beforeState & D3D12_RESOURCE_STATE_DEPTH_WRITE) != 0) &&
                               ((afterState & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0);
        const bool isCopyDst = ((afterState & D3D12_RESOURCE_STATE_COPY_DEST) != 0);
        if (isCopySrc || isCopyDst) {
            const D3D12_RESOURCE_DESC rd = res->GetDesc();
            if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                rd.Width == mTargets.width && rd.Height == mTargets.height &&
                (rd.Format == DXGI_FORMAT_R24G8_TYPELESS || rd.Format == DXGI_FORMAT_D24_UNORM_S8_UINT || rd.Format == DXGI_FORMAT_R32_TYPELESS)) {
                if (isCopySrc) {
                    mTargets.opaqueDepth       = res;
                    mDepthRolesLockedByBarrier = true; mAtomDepthRolesLocked.store(true, std::memory_order_relaxed); mAtomOpaqueDepth.store(mTargets.opaqueDepth, std::memory_order_relaxed); mAtomTranslucentDepth.store(mTargets.translucentDepth, std::memory_order_relaxed);
                    if (mTargets.translucentDepth == res) mTargets.translucentDepth = nullptr;
                } else if (isCopyDst && res != mTargets.opaqueDepth) {
                    mTargets.translucentDepth  = res;
                    mDepthRolesLockedByBarrier = true; mAtomDepthRolesLocked.store(true, std::memory_order_relaxed); mAtomOpaqueDepth.store(mTargets.opaqueDepth, std::memory_order_relaxed); mAtomTranslucentDepth.store(mTargets.translucentDepth, std::memory_order_relaxed);
                }
            }
        }
    }

    if ((beforeState & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0 &&
        (afterState & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0) {
        if (res == mTargets.gbuf1Unorm8 || res == mTargets.gbuf0Uint16) {
            mGbufDoneCmdLists.insert(cmdList);
            if (mTargets.opaqueGbufDoneCmdList == nullptr) {
                mTargets.opaqueGbufDoneCmdList = cmdList;
            } else if (cmdList != mTargets.opaqueGbufDoneCmdList &&
                       mTargets.translucentGbufDoneCmdList == nullptr) {
                mTargets.translucentGbufDoneCmdList = cmdList;
            mTranslucentGbufReadyThisFrame.store(true, std::memory_order_release);
            }
        } else if (res == mTargets.preHudLdr &&
                   mTargets.preHudDoneCmdList == nullptr) {
            mTargets.preHudDoneCmdList = cmdList;
        }
    }

    if (mTargets.deferredHdr != nullptr && res == mTargets.deferredHdr) {
        constexpr D3D12_RESOURCE_STATES kForwardPreState =
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
            D3D12_RESOURCE_STATE_COPY_SOURCE; // 0x8C0
        if (beforeState == kForwardPreState &&
            (afterState & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0) {
            mForwardBeginCmdLists.insert(cmdList);
            mTargets.forwardBeginCmdList     = cmdList;
            mTargets.forwardBeginBeforeState = static_cast<uint32_t>(beforeState);
        } else if ((beforeState & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0 &&
                   (afterState & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0) {
            // v1.3 W2: Record all deferredHdr RT->SRV transitions unconditionally and resolve in ExecuteCommandLists submission order
            // so worker-thread recording order never drops World Forward (banners, cauldron water, firefly particles, portals, hand).
            mForwardEndCmdLists[cmdList] = static_cast<uint32_t>(afterState);
            if (cmdList == mTargets.selectionOutlineCmdList) mTargets.selectionOutlineEndAfterState = static_cast<uint32_t>(afterState);
            if (cmdList == g_HandForwardCmdList || mTargets.forwardEndCmdList == nullptr ||
                (mTargets.forwardEndCmdList != g_HandForwardCmdList && afterState != kForwardPreState)) {
                mTargets.forwardEndCmdList    = cmdList;
                mTargets.forwardEndAfterState = static_cast<uint32_t>(afterState);
            }
        }
    }
}

void RenderDragonFrontend::OnDispatch(ID3D12GraphicsCommandList* cmdList) noexcept {
    if (!mEnabled || cmdList == nullptr) return;
    if (auto* e = FindOrInsertCmdEntry(cmdList)) e->hasBarrierOrDispatch.store(1u, std::memory_order_relaxed);
}

bool RenderDragonFrontend::IsShadowOnlyCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    if (const auto* e = FindCmdEntry(cmdList); e != nullptr && e->hasBarrierOrDispatch.load(std::memory_order_relaxed) != 0u) return false;
    std::lock_guard<std::mutex> lock(mMutex);
    return mShadowCandidateCmdLists.find(cmdList) != mShadowCandidateCmdLists.end() &&
           mDisqualifiedShadowCmdLists.find(cmdList) == mDisqualifiedShadowCmdLists.end();
}

bool RenderDragonFrontend::IsDeadVvOnlyCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    if (const auto* e = FindCmdEntry(cmdList); e != nullptr && e->hasBarrierOrDispatch.load(std::memory_order_relaxed) != 0u) return false;
    std::lock_guard<std::mutex> lock(mMutex);
    return mDeadVvCandidateCmdLists.find(cmdList) != mDeadVvCandidateCmdLists.end() &&
           mDisqualifiedDeadVvCmdLists.find(cmdList) == mDisqualifiedDeadVvCmdLists.end();
}

void RenderDragonFrontend::SetLastFrameSpliced(bool spliced, bool skipShadows, bool skipVv, bool forwardSplice) noexcept {
    mLastFrameSpliced.store(spliced, std::memory_order_relaxed);
    mSkipShadowsActive.store(spliced && skipShadows, std::memory_order_relaxed);
    mSkipVvActive.store(spliced && skipVv, std::memory_order_relaxed);
    mForwardSpliceActive.store(spliced && forwardSplice, std::memory_order_relaxed);
}

bool RenderDragonFrontend::ShouldSkipDraw(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) {
        return false;
    }
    uint8_t om  = 0u;
    uint8_t pso = 0u;
    if (tl_LastCmd == cmdList) {
        om  = tl_OmSkip;
        pso = tl_PsoSkip;
    } else {
        const auto* e = FindCmdEntry(cmdList);
        if (e == nullptr) return false;
        om  = e->omSkip.load(std::memory_order_relaxed);
        pso = e->psoSkip.load(std::memory_order_relaxed);
    }
    // w67b: Count opaque prepass draws UNCONDITIONALLY before !mLastFrameSpliced early return
    // (fixes frame-0 chicken-and-egg deadlock while keeping menu-flicker suppression intact!).
    if (om == 3u || pso == static_cast<uint8_t>(PsoClass::AllowGeom)) {
        mOpaquePrepassDraws.fetch_add(1u, std::memory_order_relaxed);
    }
    if (!mLastFrameSpliced.load(std::memory_order_relaxed)) {
        return false;
    }
    if (pso == static_cast<uint8_t>(PsoClass::UiKeep) ||
        pso == static_cast<uint8_t>(PsoClass::SelectionOutline) ||
        om == 4u) {
        return false;
    }
    if (pso == static_cast<uint8_t>(PsoClass::ExactSkip) && mSkipVvActive.load(std::memory_order_relaxed)) {
        mSkippedVvDraws.fetch_add(1u, std::memory_order_relaxed); return true;
    }
    // w56: Always skip ShadowMap/om==1 BEFORE allowing ActorPrepass (cuts 89 wasted CPU/GPU actor shadow draws/frame)
    if ((pso == static_cast<uint8_t>(PsoClass::ShadowMap) || om == 1u) && mSkipShadowsActive.load(std::memory_order_relaxed)) {
        mSkippedShadowDraws.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }
    if (pso == static_cast<uint8_t>(PsoClass::WaterPrepass) &&
        mSkipDupWaterActive.load(std::memory_order_relaxed) &&
        mTranslucentGbufReadyThisFrame.load(std::memory_order_relaxed) &&
        mSkipVvActive.load(std::memory_order_relaxed)) {
        mSkippedVvDraws.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }
    if (om == 3u || pso == static_cast<uint8_t>(PsoClass::AllowGeom) || pso == static_cast<uint8_t>(PsoClass::ActorPrepass)) {
        return false;
    }
    if ((pso == static_cast<uint8_t>(PsoClass::DeadVvPost) || om == 2u) && mSkipVvActive.load(std::memory_order_relaxed)) {
        mSkippedVvDraws.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }
    return false;
}

bool RenderDragonFrontend::IsCommandListMainOpaqueGbuf(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    if (tl_LastCmd == cmdList) {
        return tl_IsOpaqueMrt != 0u;
    }
    if (const auto* e = FindCmdEntry(cmdList)) {
        return e->isOpaqueMrt.load(std::memory_order_relaxed) != 0u;
    }
    return false;
}

bool RenderDragonFrontend::IsCommandListActorPrepassOnOpaque(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    if (tl_LastCmd == cmdList) return tl_IsOpaqueMrt != 0u && tl_PsoSkip == static_cast<uint8_t>(PsoClass::ActorPrepass);
    const auto* e = FindCmdEntry(cmdList);
    return (e != nullptr) && (e->isOpaqueMrt.load(std::memory_order_relaxed) != 0u) && (e->psoSkip.load(std::memory_order_relaxed) == static_cast<uint8_t>(PsoClass::ActorPrepass));
}

bool RenderDragonFrontend::IsCommandListSelectionOutline(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    if (tl_LastCmd == cmdList) return tl_PsoSkip == static_cast<uint8_t>(PsoClass::SelectionOutline);
    const auto* e = FindCmdEntry(cmdList);
    return (e != nullptr) && (e->psoSkip.load(std::memory_order_relaxed) == static_cast<uint8_t>(PsoClass::SelectionOutline));
}

bool RenderDragonFrontend::ShouldSkipDispatch(ID3D12GraphicsCommandList* cmdList, uint32_t gx, uint32_t gy, uint32_t gz) noexcept {
    if (!mEnabled || !mSkipVvComputeEnabled || cmdList == nullptr ||
        !mLastFrameSpliced.load(std::memory_order_relaxed) ||
        !mSkipVvActive.load(std::memory_order_relaxed)) {
        return false;
    }
    uint8_t pso = 0u;
    if (tl_LastCmd == cmdList) {
        pso = tl_PsoSkip;
    } else if (const auto* e = FindCmdEntry(cmdList)) {
        pso = e->psoSkip.load(std::memory_order_relaxed);
    }
    if (gx == 0u || gy == 0u || gz == 0u || pso != static_cast<uint8_t>(PsoClass::VvCompute)) {
        return false;
    }
    if (!mSkipVolumetricsActive.load(std::memory_order_relaxed) && gx <= 64u && gy <= 64u) {
        return false;
    }
    if (mLoggedDispatchShapeCount.load(std::memory_order_relaxed) < 32u) {
        const uint64_t key = (static_cast<uint64_t>(gx & 0xFFFFFu) << 40u) |
                             (static_cast<uint64_t>(gy & 0xFFFFFu) << 20u) |
                             static_cast<uint64_t>(gz & 0xFFFFFu);
        std::lock_guard<std::mutex> lock(mMutex);
        if (mLoggedDispatchShapeCount.load(std::memory_order_relaxed) < 32u && mLoggedDispatchShapes.insert(key).second) {
            mLoggedDispatchShapeCount.fetch_add(1u, std::memory_order_relaxed);
            char dbuf[128]{};
            std::snprintf(dbuf, sizeof(dbuf), "[RD_VV_DISPATCH] gx=%u gy=%u gz=%u skipped=1", gx, gy, gz);
            D3D12Runtime::LogCalibrationLine(dbuf);
        }
    }
    mSkippedVvDispatches.fetch_add(1u, std::memory_order_relaxed);
    return true;
}

ID3D12PipelineState* RenderDragonFrontend::ResolveNeutralPsoForDispatch(ID3D12GraphicsCommandList* cmdList, ID3D12PipelineState** outOrigPso) noexcept {
    if (outOrigPso != nullptr) {
        *outOrigPso = nullptr;
    }
    if (!mEnabled || !mSkipVvComputeEnabled || cmdList == nullptr ||
        !mLastFrameSpliced.load(std::memory_order_relaxed) ||
        !mSkipVvActive.load(std::memory_order_relaxed)) {
        return nullptr;
    }
    uint8_t   pso     = 0u;
    uintptr_t origPtr = 0u;
    if (tl_LastCmd == cmdList) {
        pso     = tl_PsoSkip;
        origPtr = tl_OrigPso;
    } else if (const auto* e = FindCmdEntry(cmdList)) {
        pso     = e->psoSkip.load(std::memory_order_relaxed);
        origPtr = e->origPso.load(std::memory_order_relaxed);
    }
    if (origPtr == 0u) {
        return nullptr;
    }
    if (pso == static_cast<uint8_t>(PsoClass::VvNeutralVolume)) {
        if (!mSkipVolumetricsActive.load(std::memory_order_relaxed)) {
            return nullptr;
        }
    } else if (pso != static_cast<uint8_t>(PsoClass::VvNeutralExposure)) {
        return nullptr;
    }
    auto* origPso = reinterpret_cast<ID3D12PipelineState*>(origPtr);
    ID3D12PipelineState* neutralPso = nullptr;
    {
        std::shared_lock<std::shared_mutex> lk(mPsoMutex);
        auto it = mNeutralPsoMap.find(origPso);
        if (it != mNeutralPsoMap.end()) {
            neutralPso = it->second.Get();
        }
    }
    if (neutralPso != nullptr) {
        if (outOrigPso != nullptr) {
            *outOrigPso = origPso;
        }
        if (pso == static_cast<uint8_t>(PsoClass::VvNeutralVolume)) {
            mNeutralVolumeSwaps.fetch_add(1u, std::memory_order_relaxed);
        } else {
            mNeutralExposureSwaps.fetch_add(1u, std::memory_order_relaxed);
        }
    }
    return neutralPso;
}

ID3D12PipelineState* RenderDragonFrontend::ResolveSelectionOutlinePso(ID3D12PipelineState* origPso) const noexcept {
    if (tl_PsoSkip != static_cast<uint8_t>(PsoClass::SelectionOutline) ||
        !mEnabled || origPso == nullptr || !mLastFrameSpliced.load(std::memory_order_relaxed)) {
        return nullptr;
    }
    ID3D12PipelineState* comp = nullptr;
    {
        std::shared_lock<std::shared_mutex> lk(mPsoMutex);
        auto it = mSelectionPsoMap.find(origPso);
        if (it == mSelectionPsoMap.end()) {
            return nullptr;
        }
        comp = it->second.Get();
    }
    static std::atomic<uint32_t> sSelBindCnt{ 0u };
    if (mForwardSpliceActive.load(std::memory_order_relaxed) && sSelBindCnt.fetch_add(1u, std::memory_order_relaxed) < 6u) {
        RenderDragonFrameTargets tSnap{};
        {
            std::lock_guard<std::mutex> mLk(mMutex);
            tSnap = mTargets;
        }
        char sdb[256]{};
        std::snprintf(sdb, sizeof(sdb), "[RD_SEL_BIND_LIVE] cmd=%p omSkip=%u psoSkip=%u fwdBeg=%p fwdEnd=%p preHud=%p hand=%p",
            static_cast<void*>(tl_LastCmd), static_cast<unsigned>(tl_OmSkip), static_cast<unsigned>(tl_PsoSkip),
            static_cast<void*>(tSnap.forwardBeginCmdList), static_cast<void*>(tSnap.forwardEndCmdList),
            static_cast<void*>(tSnap.preHudDoneCmdList), static_cast<void*>(g_HandForwardCmdList));
        D3D12Runtime::LogInfoLine(sdb);
    }
    return comp;
}

bool RenderDragonFrontend::IsGbufDoneCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    std::lock_guard<std::mutex> lock(mMutex);
    return mGbufDoneCmdLists.find(cmdList) != mGbufDoneCmdLists.end();
}

bool RenderDragonFrontend::IsSsrCompositeCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    std::lock_guard<std::mutex> lock(mMutex);
    return mSsrCompositeCmdLists.find(cmdList) != mSsrCompositeCmdLists.end();
}

bool RenderDragonFrontend::IsForwardBeginCmdList(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return false;
    std::lock_guard<std::mutex> lock(mMutex);
    return mForwardBeginCmdLists.find(cmdList) != mForwardBeginCmdLists.end();
}

uint32_t RenderDragonFrontend::GetForwardEndAfterState(ID3D12GraphicsCommandList* cmdList) const noexcept {
    if (!mEnabled || cmdList == nullptr) return 0u;
    std::lock_guard<std::mutex> lock(mMutex);
    const auto it = mForwardEndCmdLists.find(cmdList);
    return (it != mForwardEndCmdLists.end()) ? it->second : 0u;
}

void RenderDragonFrontend::OnPresent(uint32_t frameIndex) noexcept {
    if (!mEnabled) {
        return;
    }

    bool                     shouldLog = false;
    RenderDragonFrameTargets snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mFrameIndex = frameIndex;
        if (mTargets.HasOpaqueGBuffer()) {
            mLocked = true;
            if (mTargets.width != mLoggedW || mTargets.height != mLoggedH) {
                mLoggedW  = mTargets.width;
                mLoggedH  = mTargets.height;
                shouldLog = true;
                snap      = mTargets;
            }
        }
        mOpaqueDsvLockedThisFrame           = false;
        mTargets.gbufSeenThisFrame          = false;
        mTargets.translucentSeenThisFrame   = false;
        mTargets.deferredHdrSeenThisFrame   = false;
        mTargets.preHudSeenThisFrame        = false;
        mTargets.firstActorPrepassCmdList   = nullptr;
        mTargets.selectionOutlineCmdList    = nullptr;
        mTargets.selectionOutlineEndAfterState = 0u;
        mTargets.opaqueGbufDoneCmdList      = nullptr;
        mTargets.translucentGbufDoneCmdList = nullptr;
        mTranslucentGbufReadyThisFrame.store(false, std::memory_order_release);
        const auto curS = core::SettingsStore::Instance().Snapshot();
        mSkipVolumetricsActive.store(curS.skipNativeVolumetrics, std::memory_order_relaxed);
        mSkipDupWaterActive.store(curS.skipDuplicateWaterPrepass, std::memory_order_relaxed);
        mTargets.preHudDoneCmdList          = nullptr;
        mTargets.forwardBeginCmdList        = nullptr;
        mTargets.forwardEndCmdList          = nullptr;
        mTargets.ssrCompositeCmdList        = nullptr;
        mTargets.handDepth                  = nullptr;
        g_HandForwardCmdList                = nullptr;
        mTargets.forwardBeginBeforeState    = 0u;
        mTargets.forwardEndAfterState       = 0u;
        mGbufDoneCmdLists.clear();
        mSsrCompositeCmdLists.clear();
        mForwardBeginCmdLists.clear();
        mForwardEndCmdLists.clear();
        mShadowCandidateCmdLists.clear();
        mDisqualifiedShadowCmdLists.clear();
        mDeadVvCandidateCmdLists.clear();
        mDisqualifiedDeadVvCmdLists.clear();
    }
    ClearCmdSkipTable();
    tl_LastCmd     = nullptr;
    tl_OrigPso     = 0u;
    tl_OmSkip      = 0u;
    tl_PsoSkip     = 0u;
    tl_IsOpaqueMrt = 0u;

    const uint32_t sd  = mSkippedShadowDraws.exchange(0u, std::memory_order_relaxed);
    const uint32_t vd  = mSkippedVvDraws.exchange(0u, std::memory_order_relaxed);
    const uint32_t vc  = mSkippedVvDispatches.exchange(0u, std::memory_order_relaxed);
    const uint32_t nvs = mNeutralVolumeSwaps.exchange(0u, std::memory_order_relaxed);
    const uint32_t nes = mNeutralExposureSwaps.exchange(0u, std::memory_order_relaxed);
    mOpaquePrepassDraws.store(0u, std::memory_order_relaxed);
    static bool sLoggedDrawSkip = false;
    if (!sLoggedDrawSkip && (sd > 0u || vd > 0u || vc > 0u)) {
        sLoggedDrawSkip = true;
        char dsBuf[224]{};
        std::snprintf(dsBuf, sizeof(dsBuf), "[RD_VV_DRAW_SKIP] skippedShadowDraws=%u skippedVvDraws=%u skippedVvDispatches=%u gfxPso=%u csPso=%u actorPso=%u",
            sd, vd, vc, mClassifiedGfxPsos.load(std::memory_order_relaxed), mClassifiedCsPsos.load(std::memory_order_relaxed), mClassifiedActorPsos.load(std::memory_order_relaxed));
        D3D12Runtime::LogCalibrationLine(dsBuf);
    }
    static bool sLoggedNeutralSwap = false;
    if (!sLoggedNeutralSwap && (nvs > 0u || nes > 0u)) {
        sLoggedNeutralSwap = true;
        char nsBuf[160]{};
        std::snprintf(nsBuf, sizeof(nsBuf), "[RD_NEUTRAL_PSO] Swaps active on frame: volSwaps=%u expSwaps=%u", nvs, nes);
        D3D12Runtime::LogCalibrationLine(nsBuf);
    }
    if (shouldLog) {
        char buf[320]{};
        std::snprintf(
            buf, sizeof(buf),
            "[RD_FRONTEND] Locked Vibrant Visuals MRT (%ux%u) gbuf0=%p gbuf1=%p gbuf2=%p depth=%p transDepth=%p linZ=%p hdr=%p preHud=%p",
            snap.width, snap.height,
            static_cast<void*>(snap.gbuf0Uint16),
            static_cast<void*>(snap.gbuf1Unorm8),
            static_cast<void*>(snap.gbuf2Fp16),
            static_cast<void*>(snap.opaqueDepth),
            static_cast<void*>(snap.translucentDepth),
            static_cast<void*>(snap.linearDepthR32),
            static_cast<void*>(snap.deferredHdr),
            static_cast<void*>(snap.preHudLdr)
        );
        D3D12Runtime::LogCalibrationLine(buf);
    }
}

void RenderDragonFrontend::OnBeforeResize() noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    mTargets = {}; g_HandForwardCmdList = nullptr; mAtomDepthRolesLocked.store(false, std::memory_order_relaxed); mAtomOpaqueDepth.store(nullptr, std::memory_order_relaxed); mAtomTranslucentDepth.store(nullptr, std::memory_order_relaxed); mAtomGbuf0.store(nullptr, std::memory_order_relaxed); mAtomPreHudLdr.store(nullptr, std::memory_order_relaxed); mAtomDeferredHdr.store(nullptr, std::memory_order_relaxed);
    mOpaqueDsvLockedThisFrame  = false;
    mDepthRolesLockedByBarrier = false;
    mPostRtLogCount            = 0u;
    mLoggedPostRtKeys.clear();
    mLoggedDispatchShapes.clear();
    mLoggedDispatchShapeCount.store(0u, std::memory_order_relaxed);
    mGbufDoneCmdLists.clear();
    mSsrCompositeCmdLists.clear();
    mForwardBeginCmdLists.clear();
    mForwardEndCmdLists.clear();
    mShadowCandidateCmdLists.clear();
    mDisqualifiedShadowCmdLists.clear();
    mDeadVvCandidateCmdLists.clear();
    mDisqualifiedDeadVvCmdLists.clear();
    mLastFrameSpliced.store(false, std::memory_order_relaxed);
    mSkipShadowsActive.store(false, std::memory_order_relaxed);
    mSkipVvActive.store(false, std::memory_order_relaxed);
    mForwardSpliceActive.store(false, std::memory_order_relaxed);
    mCurrentFrameHasForwardSplice.store(false, std::memory_order_relaxed);
    ClearCmdSkipTable();
    tl_LastCmd     = nullptr;
    tl_OrigPso     = 0u;
    tl_OmSkip      = 0u;
    tl_PsoSkip     = 0u;
    tl_IsOpaqueMrt = 0u;
    mLocked    = false;
    mLoggedW   = 0u;
    mLoggedH   = 0u;
}

void RenderDragonFrontend::ResetForMenuExit() noexcept {
    // w64/w79: Clear per-frame cmdlist latches and cached frame-target pointers without
    // wiping D3D12Runtime's RTV/DSV descriptor maps (Bedrock reuses MRT heaps on reload).
    OnBeforeResize();
}

} // namespace vibrantpt::hook