#include "standalone/StandaloneChunkStreamer.h"
#include "core/SettingsStore.h"
#include "interop/BedrockHostApiV1.h"
#include "interop/InteropHost.h"
#include "dxr/CutoutAlphaAtlas.h"
#include "EmissivePalette.h"
#include "dxr/RenderDragonUnpackPass.h"
#include "dxr/AccelerationStructureManager.h"

#include <MinHook.h>
#include <Windows.h>
#include <atomic>

extern "C" std::atomic<int> g_StandaloneSehProbeDepth;
extern "C" void VibrantPtBeginSehProbe() noexcept;
extern "C" void VibrantPtEndSehProbe() noexcept;
#include "core/LogDir.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <string_view>

namespace vibrantpt::standalone {

namespace {

struct SubchunkKey {
    int32_t cx = 0;
    int32_t cy = 0;
    int32_t cz = 0;
    bool operator==(const SubchunkKey& o) const noexcept { return cx == o.cx && cy == o.cy && cz == o.cz; }
};

struct SubchunkKeyHash {
    size_t operator()(const SubchunkKey& k) const noexcept {
        uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(k.cx)) * 73856093ull;
        h ^= static_cast<uint64_t>(static_cast<uint32_t>(k.cy)) * 19349663ull;
        h ^= static_cast<uint64_t>(static_cast<uint32_t>(k.cz)) * 83492791ull;
        return static_cast<size_t>(h);
    }
};

struct CachedBlockInfo {
    uint8_t voxelClass    = 0u; // 0=air, 1=opaque-cube, 2=foliage-cutout, 3=water, 4=partial-opaque (stair/slab)
    uint8_t matIdTop      = 0u;
    uint8_t matIdSide     = 0u;
    uint8_t shapeKind     = 0u; // 0=full-cube, 1=stair, 2=half-slab
    uint8_t shapeMeta     = 0u; // stair: [0..1]=wdir (0=+X,1=-X,2=+Z,3=-Z), [2]=upsideDn; slab: [0]=top
    uint8_t isEmissive    = 0u;
    uint8_t isSmallEmit   = 0u;
    uint8_t ipbrClass     = 0u;
    uint8_t transTintId   = 0u;
    uint16_t cutoutMaskId = 0u; // w66c: 1-based CutoutAlphaAtlas 16x16 WIC bitmask ID (0=procedural fallback)
    uint32_t packTopRgb24 = 0u; // Active resource-pack RGB24 from BedrockHostApiV2 (0 = fallback to matId)
    uint32_t packSideRgb24 = 0u;
    uint8_t  packTintMode = 0u; // 0=none, 1=grass, 2=foliage, 3=water, 4=spruce, 5=birch
    float   radiance[3]{};
    float   radius        = 14.0f;
    uint32_t blockTypeId  = 0u;
};

struct LiveBiomePalette {
    uint8_t gr = 145u, gg = 189u, gb = 89u;
    uint8_t fr = 119u, fg = 171u, fb = 47u;
    uint8_t waterTintIdx = 0u; // Matches BedrockLOD LivePatchLoop kWaterTintTable[0..11]
};

bool TryReadChunk3dBiomeQuartsSafe(
    const void*                 lcPtr,
    const BedrockStructOffsets& st,
    int32_t                     sampleY,
    LiveBiomePalette            outQuarts[16]
) noexcept;

const BedrockHostApiV2* QueryHostApiV2Streamer() noexcept {
    static std::atomic<const BedrockHostApiV2*> sCached{ nullptr };
    if (const auto* p = sCached.load(std::memory_order_acquire)) return p;
    if (HMODULE hHost = ::GetModuleHandleW(L"BedrockInjector.dll")) {
        if (auto fn = reinterpret_cast<PFN_BedrockInjector_QueryHostApiV2>(::GetProcAddress(hHost, "BedrockInjector_QueryHostApiV2"))) {
            if (const BedrockHostApiV2* api = fn(BEDROCK_HOST_API_ABI_V2)) {
                sCached.store(api, std::memory_order_release);
                return api;
            }
        }
    }
    return nullptr;
}

inline float EncodePackRgb15UvPrefix(uint32_t rgb24, uint8_t tintMode, const LiveBiomePalette& bPal) noexcept {
    if (rgb24 == 0u) return 0.0f;
    uint32_t r = (rgb24 >> 16u) & 0xFFu;
    uint32_t g = (rgb24 >> 8u)  & 0xFFu;
    uint32_t b =  rgb24         & 0xFFu;
    const uint32_t maxC = std::max(r, std::max(g, b));
    const uint32_t minC = std::min(r, std::min(g, b));
    // Apply biome colormap tint ONLY when texture is grayscale (preserves pre-colored Autumn/custom resource-pack leaves!)
    if (tintMode != 0u && (maxC - minC) <= 22u) {
        uint32_t tr = 255u, tg = 255u, tb = 255u;
        if (tintMode == 1u)      { tr = bPal.gr; tg = bPal.gg; tb = bPal.gb; }
        else if (tintMode == 2u) { tr = bPal.fr; tg = bPal.fg; tb = bPal.fb; }
        else if (tintMode == 4u) { tr = 97u;     tg = 153u;    tb = 97u;     } // spruce
        else if (tintMode == 5u) { tr = 128u;    tg = 167u;    tb = 85u;     } // birch
        r = (r * tr) / 255u;
        g = (g * tg) / 255u;
        b = (b * tb) / 255u;
    }
    const uint32_t r5 = std::min<uint32_t>(31u, (r + 4u) >> 3u);
    const uint32_t g5 = std::min<uint32_t>(31u, (g + 4u) >> 3u);
    const uint32_t b5 = std::min<uint32_t>(31u, (b + 4u) >> 3u);
    const uint32_t pk = (r5 << 10u) | (g5 << 5u) | b5;
    return static_cast<float>(pk + 4u);
}

inline void TagVertsPackRgb(
    std::vector<BridgeChunkVertex>& verts,
    size_t                          startIdx,
    float                           topPrefix,
    float                           sidePrefix
) noexcept {
    if (topPrefix <= 0.0f && sidePrefix <= 0.0f) return;
    const size_t n = verts.size();
    for (size_t i = startIdx; i < n; ++i) {
        auto& v = verts[i];
        const int8_t ny = static_cast<int8_t>((v.packedNormalFlags >> 8u) & 0xFFu);
        const float pref = (ny > 64) ? topPrefix : sidePrefix;
        if (pref > 0.0f) {
            v.uv[1] = pref + std::clamp(v.uv[1], 0.01f, 0.99f);
        }
    }
}

using FnRenderChunkBuilderBuild = void(__fastcall*)(
    void* self, void* renderChunkGeometry, bool a3, int a4, bool a5, const void* a6
);
using FnGetExistingChunk = void(__fastcall*)(
    void* chunkSource, std::shared_ptr<void>* outChunk, const int32_t chunkPos[2]
);
using FnGetElement = const void*(__fastcall*)(const void* storage, uint16_t index);

using FnRenderChunkBuilderBuildAo = void(__fastcall*)(
    void* self, void* renderChunkGeometry, uint8_t transparentLeaves, int32_t lightingType, uint8_t forExport, const void* lightingModelCapabilities
);
FnRenderChunkBuilderBuild   g_OrigRenderChunkBuilderBuild   = nullptr;
FnRenderChunkBuilderBuildAo g_OrigRenderChunkBuilderBuildAo = nullptr;
void*                     g_BuildHookTarget            = nullptr;
BedrockStructOffsets      g_Structs{};
void (*g_LogFn)(const char*) = nullptr;
std::atomic<void*>        g_LatestChunkSource{ nullptr };
std::atomic<void*>        g_FallbackChunkSource{ nullptr };
std::atomic<void*>        g_ActiveDimChunkSource{ nullptr };
std::atomic<bool>         g_WorldResetPending{ false };
std::atomic<uint32_t> g_EditDiagLogs{ 0u };
bool                      g_HasSeededOnce = false;
int32_t                   g_LastSeedCy    = 0x7FFFFFFF;
std::atomic<uint32_t>     g_BuildHits{ 0u };
std::atomic<int>          g_LastBuildErr{ 0 };

std::mutex                                          g_QueueMutex;
std::deque<SubchunkKey>                             g_DirtyQueue;
std::unordered_set<SubchunkKey, SubchunkKeyHash>    g_QueuedSet;
std::unordered_set<SubchunkKey, SubchunkKeyHash>    g_BuiltSet;
std::unordered_map<SubchunkKey, uint8_t, SubchunkKeyHash> g_EmptyBuildCounts;
std::unordered_map<SubchunkKey, uint32_t, SubchunkKeyHash> g_EmptyRetryFrame;
std::unordered_set<SubchunkKey, SubchunkKeyHash>           g_SettledEmptySet;
std::unordered_set<SubchunkKey, SubchunkKeyHash>           g_BlockEditKeys;
std::unordered_set<SubchunkKey, SubchunkKeyHash>           g_NearResetRetriedSet;
struct NearResetRetryItem {
    SubchunkKey key{};
    uint32_t    dueTick = 0u;
};
std::deque<NearResetRetryItem>                             g_NearResetRetryQueue;
uint32_t                                                   g_TicksSinceWorldReset = 0u;
uint32_t                                                   g_EmptyRetryTick = 0u;

// w54: Toroidal-safe 256^3 voxel-ID cache + SubChunk storage-pointer tracker + camera block pos
struct VoxelSlice4K { uint8_t data[4096]; };
struct VoxelSlotOwner { int32_t cx = 0x7FFFFFFF, cy = 0x7FFFFFFF, cz = 0x7FFFFFFF; };
std::unordered_map<SubchunkKey, VoxelSlice4K, SubchunkKeyHash> g_VoxelSliceCache;
VoxelSlotOwner                                                  g_VoxelSlotOwners[16][16][16]{};
std::unordered_map<SubchunkKey, const void*, SubchunkKeyHash>   g_BuiltStorPtr;
std::atomic<int32_t> g_CamSubX{ 0 }, g_CamSubY{ 4 }, g_CamSubZ{ 0 };
std::atomic<float>   g_DetectedNativeChunks{ 16.0f };
std::atomic<float>   g_BuildWindowMaxChunks{ 0.0f };
uint32_t             g_NatDistProbeTicks = 0u;
std::atomic<int32_t> g_CamBlkX{ 0 }, g_CamBlkZ{ 0 };

void TrySubmitLocalVoxelSlice(const SubchunkKey& k, const uint8_t ids4096[4096], bool forceUpload = false) noexcept {
    const int32_t ccx = g_CamSubX.load(std::memory_order_relaxed);
    const int32_t ccy = g_CamSubY.load(std::memory_order_relaxed);
    const int32_t ccz = g_CamSubZ.load(std::memory_order_relaxed);
    if (std::abs(k.cx - ccx) > 7 || std::abs(k.cy - ccy) > 7 || std::abs(k.cz - ccz) > 7) {
        return; // Strictly outside +/-7 (15x15x15 < 16^3): NEVER wrap and corrupt local toroidal slots!
    }
    auto& own = g_VoxelSlotOwners[static_cast<uint32_t>(k.cx) & 15u][static_cast<uint32_t>(k.cy) & 15u][static_cast<uint32_t>(k.cz) & 15u];
    if (!forceUpload && own.cx == k.cx && own.cy == k.cy && own.cz == k.cz) {
        return;
    }
    own.cx = k.cx; own.cy = k.cy; own.cz = k.cz;
    dxr::RenderDragonUnpackPass::SubmitVoxelBlockIdSubchunk(k.cx, k.cy, k.cz, ids4096);
}

void ResetVoxelOwnershipTable() noexcept {
    for (int x = 0; x < 16; ++x)
        for (int y = 0; y < 16; ++y)
            for (int z = 0; z < 16; ++z)
                g_VoxelSlotOwners[x][y][z] = VoxelSlotOwner{};
}

void OnSubchunkEvictedFromGpu(int32_t cx, int32_t cy, int32_t cz) noexcept {
    const SubchunkKey k{ cx, cy, cz };
    std::lock_guard<std::mutex> lk(g_QueueMutex);
    g_BuiltSet.erase(k);
    g_EmptyBuildCounts.erase(k);
    g_EmptyRetryFrame.erase(k);
    g_SettledEmptySet.erase(k);
}
std::atomic<uint64_t>                                   g_BlockCacheEpoch{ 1ull };
thread_local std::unordered_map<const void*, CachedBlockInfo> g_BlockCache;
thread_local uint64_t                                   g_BlockCacheLocalEpoch = 0ull;
thread_local uint32_t                                   g_BlockCachePackEpoch  = 0u;

struct Chunk2DKey {
    int32_t cx = 0;
    int32_t cz = 0;
    bool operator==(const Chunk2DKey& o) const noexcept { return cx == o.cx && cz == o.cz; }
};
struct Chunk2DKeyHash {
    size_t operator()(const Chunk2DKey& k) const noexcept {
        return static_cast<size_t>((static_cast<uint64_t>(static_cast<uint32_t>(k.cx)) * 73856093ull) ^
                                   (static_cast<uint64_t>(static_cast<uint32_t>(k.cz)) * 83492791ull));
    }
};
std::mutex                                               g_LiveLodMutex;
std::deque<Chunk2DKey>                                   g_LiveLodQueue;
std::unordered_set<Chunk2DKey, Chunk2DKeyHash>           g_LiveLodQueuedSet;
std::unordered_map<Chunk2DKey, uint32_t, Chunk2DKeyHash> g_LiveLodSubchunkMask;

void EnqueueLiveLodChunk(int32_t cx, int32_t cz, bool urgent, int32_t hintedCy = -999) noexcept {
    if (!interop::InteropHost::Instance().WantsLiveChunkSnapshots()) return;
    const Chunk2DKey k{ cx, cz };
    const uint32_t subBit = (hintedCy >= -4 && hintedCy <= 19)
        ? (1u << static_cast<uint32_t>(hintedCy + 4))
        : 0u;
    std::lock_guard<std::mutex> lk(g_LiveLodMutex);
    if (urgent) {
        g_LiveLodSubchunkMask.erase(k);
    } else if (auto it = g_LiveLodSubchunkMask.find(k); it != g_LiveLodSubchunkMask.end()) {
        // Re-capture automatically whenever a NEW subchunk (e.g. upper airship subchunks cy=7..10 on Realms!)
        // streams in after the initial ground capture!
        if (subBit == 0u || ((it->second & subBit) != 0u)) return;
    }
    if (g_LiveLodQueuedSet.find(k) != g_LiveLodQueuedSet.end()) return;
    if (g_LiveLodQueue.size() >= 1024u) return;
    g_LiveLodQueuedSet.insert(k);
    if (urgent) g_LiveLodQueue.push_front(k);
    else        g_LiveLodQueue.push_back(k);
}

void EnqueueSubchunk(int32_t cx, int32_t cy, int32_t cz, bool urgent) noexcept {
    if (cy < -8 || cy > 24) return;
    const SubchunkKey k{ cx, cy, cz };
    std::lock_guard<std::mutex> lk(g_QueueMutex);
    g_BuiltSet.erase(k);
    g_EmptyBuildCounts.erase(k);
    g_EmptyRetryFrame.erase(k);
    g_SettledEmptySet.erase(k);
    if (g_QueuedSet.find(k) != g_QueuedSet.end()) return;
    if (g_DirtyQueue.size() >= 8192u) return;
    g_QueuedSet.insert(k);
    if (urgent) {
        g_DirtyQueue.push_front(k);
    } else {
        g_DirtyQueue.push_back(k);
    }
}

void TryCaptureBuildInfo(void* self, void* renderChunkGeometry) noexcept {
    __try {
        if (self != nullptr) {
            void* cs = *reinterpret_cast<void* const*>(
                static_cast<const uint8_t*>(self) + g_Structs.rcbLocalSource
            );
            if (cs != nullptr) {
                g_LatestChunkSource.store(cs, std::memory_order_release);
            }
            g_BuildHits.fetch_add(1u, std::memory_order_relaxed);
        }
        if (renderChunkGeometry != nullptr) {
            const auto* pos = reinterpret_cast<const int32_t*>(
                static_cast<const uint8_t*>(renderChunkGeometry) + g_Structs.rcgPosition
            );
            const int32_t cx = pos[0] >> 4;
            const int32_t cy = pos[1] >> 4;
            const int32_t cz = pos[2] >> 4;
            EnqueueSubchunk(cx, cy, cz, true);
            EnqueueLiveLodChunk(cx, cz, false, cy);
            const int32_t dx = std::abs(cx - g_CamSubX.load(std::memory_order_relaxed));
            const int32_t dz = std::abs(cz - g_CamSubZ.load(std::memory_order_relaxed));
            const float obsChunks = static_cast<float>(std::max(dx, dz) + 1);
            if (obsChunks >= 6.0f && obsChunks <= 64.0f) {
                float curMax = g_BuildWindowMaxChunks.load(std::memory_order_relaxed);
                while (obsChunks > curMax && !g_BuildWindowMaxChunks.compare_exchange_weak(curMax, obsChunks, std::memory_order_relaxed)) {}
                float curDet = g_DetectedNativeChunks.load(std::memory_order_relaxed);
                if (obsChunks > curDet) {
                    const float fastUp = std::clamp(curDet * 0.70f + obsChunks * 0.30f, 6.0f, 64.0f);
                    g_DetectedNativeChunks.store(fastUp, std::memory_order_relaxed);
                    interop::InteropHost::Instance().SetDetectedNativeDistBlocks(fastUp * 16.0f);
                }
            }
            interop::InteropHost::Instance().NotifyChunkBuilt(cx, cy, cz, g_LatestChunkSource.load(std::memory_order_acquire));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall DetourRenderChunkBuilderBuild(
    void* self, void* renderChunkGeometry, bool a3, int a4, bool a5, const void* a6
) {
    g_OrigRenderChunkBuilderBuild(self, renderChunkGeometry, a3, a4, a5, a6);
    TryCaptureBuildInfo(self, renderChunkGeometry);
}

void __fastcall DetourRenderChunkBuilderBuildAo(
    void* self, void* renderChunkGeometry, uint8_t transparentLeaves, int32_t lightingType, uint8_t forExport, const void* lightingModelCapabilities
) {
    const bool stripAo = core::SettingsStore::Instance().StripVanillaVertexAO();
    // BakedBlockLightType: 0=None, 1=Flat (no corner AO, keeps biome tint + UV1 lightmap), 2=Smooth
    const int32_t effectiveLighting = (stripAo && lightingType == 2) ? 1 : lightingType;
    static std::atomic<uint32_t> sAoLogCount{ 0u };
    if (sAoLogCount.fetch_add(1u, std::memory_order_relaxed) < 5u && g_LogFn != nullptr) {
        char abuf[224]{};
        std::snprintf(
            abuf, sizeof(abuf),
            "[STANDALONE_AO] build() observed lightingType=%d transparentLeaves=%u forExport=%u caps=%p -> override=%d",
            lightingType, static_cast<unsigned>(transparentLeaves), static_cast<unsigned>(forExport),
            lightingModelCapabilities, effectiveLighting
        );
        g_LogFn(abuf);
    }
    g_OrigRenderChunkBuilderBuildAo(self, renderChunkGeometry, transparentLeaves, effectiveLighting, forExport, lightingModelCapabilities);
}

uint32_t PackNormal24(float nx, float ny, float nz, uint8_t flags) noexcept {
    auto enc = [](float v) noexcept -> uint32_t {
        const int s = static_cast<int>(std::clamp(v, -1.0f, 1.0f) * 127.0f);
        return static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(s)));
    };
    return enc(nx) | (enc(ny) << 8u) | (enc(nz) << 16u) | (static_cast<uint32_t>(flags) << 24u);
}

void EmitCubeFace(
    std::vector<BridgeChunkVertex>& verts,
    std::vector<uint32_t>&          indices,
    int                             bx,
    int                             by,
    int                             bz,
    int                             faceDir,
    uint8_t                         flags,
    bool                            padTangent = false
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
    constexpr float kEdgePad = 0.002f;

    const uint32_t base = static_cast<uint32_t>(verts.size());
    const uint32_t pnf  = PackNormal24(
        kFaceNorms[faceDir][0], kFaceNorms[faceDir][1], kFaceNorms[faceDir][2], flags
    );

    for (int c = 0; c < 4; ++c) {
        BridgeChunkVertex v{};
        for (int a = 0; a < 3; ++a) {
            float coord = kFaceCorners[faceDir][c][a];
            if (padTangent && kFaceNorms[faceDir][a] == 0.0f) {
                coord = (coord < 0.5f) ? -kEdgePad : (1.0f + kEdgePad);
            }
            v.position[a] = static_cast<float>(a == 0 ? bx : (a == 1 ? by : bz)) + coord;
        }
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

void EmitSubBox(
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
    uint8_t                         matTop,
    uint8_t                         matSide,
    uint8_t                         cullMask
) {
    if (x1 <= x0 + 1e-4f || y1 <= y0 + 1e-4f || z1 <= z0 + 1e-4f) return;
    static constexpr float kFaceNorms[6][3] = {
        {  0.0f,  1.0f,  0.0f }, {  0.0f, -1.0f,  0.0f },
        {  1.0f,  0.0f,  0.0f }, { -1.0f,  0.0f,  0.0f },
        {  0.0f,  0.0f,  1.0f }, {  0.0f,  0.0f, -1.0f },
    };
    const float fx = static_cast<float>(bx);
    const float fy = static_cast<float>(by);
    const float fz = static_cast<float>(bz);
    const float c[6][4][3] = {
        { {x0,y1,z0}, {x0,y1,z1}, {x1,y1,z1}, {x1,y1,z0} }, // +Y
        { {x0,y0,z0}, {x1,y0,z0}, {x1,y0,z1}, {x0,y0,z1} }, // -Y
        { {x1,y0,z0}, {x1,y1,z0}, {x1,y1,z1}, {x1,y0,z1} }, // +X
        { {x0,y0,z1}, {x0,y1,z1}, {x0,y1,z0}, {x0,y0,z0} }, // -X
        { {x1,y0,z1}, {x1,y1,z1}, {x0,y1,z1}, {x0,y0,z1} }, // +Z
        { {x0,y0,z0}, {x0,y1,z0}, {x1,y1,z0}, {x1,y0,z0} }, // -Z
    };
    const bool onBoundary[6] = {
        (y1 >= 0.999f), (y0 <= 0.001f), (x1 >= 0.999f), (x0 <= 0.001f), (z1 >= 0.999f), (z0 <= 0.001f)
    };
    static constexpr float kQuadUv[4][2] = { {0,0}, {0,1}, {1,1}, {1,0} };
    for (int d = 0; d < 6; ++d) {
        if (onBoundary[d] && ((cullMask & (1u << d)) != 0u)) continue;
        const uint32_t base = static_cast<uint32_t>(verts.size());
        const uint8_t matId = static_cast<uint8_t>(((d == 0) ? matTop : matSide) & 0x3Fu);
        const uint32_t pnf  = PackNormal24(kFaceNorms[d][0], kFaceNorms[d][1], kFaceNorms[d][2], matId);
        for (int k = 0; k < 4; ++k) {
            BridgeChunkVertex v{};
            v.position[0] = fx + c[d][k][0];
            v.position[1] = fy + c[d][k][1];
            v.position[2] = fz + c[d][k][2];
            v.uv[0] = kQuadUv[k][0];
            v.uv[1] = kQuadUv[k][1];
            v.packedNormalFlags = pnf;
            verts.push_back(v);
        }
        indices.push_back(base + 0u); indices.push_back(base + 1u); indices.push_back(base + 2u);
        indices.push_back(base + 0u); indices.push_back(base + 2u); indices.push_back(base + 3u);
    }
}


void EmitCubeFaceUv(std::vector<BridgeChunkVertex>& v, std::vector<uint32_t>& idx, int bx, int by, int bz, int d, uint8_t f, float u) {
    const size_t s = v.size(); EmitCubeFace(v, idx, bx, by, bz, d, f); for (size_t i = s; i < v.size(); ++i) v[i].uv[0] = u;
}
void EmitSubBoxUv(std::vector<BridgeChunkVertex>& v, std::vector<uint32_t>& idx, int bx, int by, int bz, float x0, float y0, float z0, float x1, float y1, float z1, uint8_t mt, uint8_t ms, uint8_t cm, float u) {
    const size_t s = v.size(); EmitSubBox(v, idx, bx, by, bz, x0, y0, z0, x1, y1, z1, mt, ms, cm); for (size_t i = s; i < v.size(); ++i) v[i].uv[0] = u;
}

void GetTrapdoorBounds(uint8_t meta, float& x0, float& y0, float& z0, float& x1, float& y1, float& z1) noexcept {
    const bool open       = (meta & 8u) != 0u;
    const bool upsideDown = (meta & 4u) != 0u;
    const uint8_t dir     = meta & 3u;
    if (!open) {
        x0 = 0.0f; x1 = 1.0f; z0 = 0.0f; z1 = 1.0f;
        y0 = upsideDown ? 0.8125f : 0.0f;
        y1 = upsideDown ? 1.0f    : 0.1875f;
    } else if (dir == 0u) {
        x0 = 0.0f; x1 = 0.1875f; y0 = 0.0f; y1 = 1.0f; z0 = 0.0f; z1 = 1.0f;
    } else if (dir == 1u) {
        x0 = 0.8125f; x1 = 1.0f; y0 = 0.0f; y1 = 1.0f; z0 = 0.0f; z1 = 1.0f;
    } else if (dir == 2u) {
        x0 = 0.0f; x1 = 1.0f; y0 = 0.0f; y1 = 1.0f; z0 = 0.0f; z1 = 0.1875f;
    } else {
        x0 = 0.0f; x1 = 1.0f; y0 = 0.0f; y1 = 1.0f; z0 = 0.8125f; z1 = 1.0f;
    }
}

void EmitOrientedTrapdoorCutout(
    std::vector<BridgeChunkVertex>& v,
    std::vector<uint32_t>&          idx,
    int bx, int by, int bz,
    uint8_t meta, uint8_t mt, uint8_t ms, float uBase
) {
    float x0, y0, z0, x1, y1, z1;
    GetTrapdoorBounds(meta, x0, y0, z0, x1, y1, z1);
    const size_t s = v.size();
    EmitSubBox(v, idx, bx, by, bz, x0, y0, z0, x1, y1, z1, mt, ms, 0u);
    const bool open   = (meta & 8u) != 0u;
    const uint8_t dir = meta & 3u;
    const size_t broadStart = !open ? 0u : ((dir <= 1u) ? 8u : 16u);
    const size_t broadEnd   = broadStart + 8u;
    for (size_t i = 0u; i < 24u && (s + i) < v.size(); ++i) {
        auto& vert = v[s + i];
        if (i >= broadStart && i < broadEnd) {
            const float lx = vert.position[0] - static_cast<float>(bx);
            const float ly = vert.position[1] - static_cast<float>(by);
            const float lz = vert.position[2] - static_cast<float>(bz);
            if (!open) {
                vert.uv[0] = uBase + std::clamp(lx, 0.004f, 0.996f);
                vert.uv[1] = std::clamp(lz, 0.004f, 0.996f);
            } else if (dir <= 1u) {
                vert.uv[0] = uBase + std::clamp(lz, 0.004f, 0.996f);
                vert.uv[1] = std::clamp(ly, 0.004f, 0.996f);
            } else {
                vert.uv[0] = uBase + std::clamp(lx, 0.004f, 0.996f);
                vert.uv[1] = std::clamp(ly, 0.004f, 0.996f);
            }
        } else {
            vert.uv[0] = 0.0f;
            vert.uv[1] = 0.0f;
        }
    }
}

void EmitCrossQuadFlora(
    std::vector<BridgeChunkVertex>& v,
    std::vector<uint32_t>&          idx,
    int                             bx,
    int                             by,
    int                             bz,
    float                           height,
    uint8_t                         matId,
    float                           uBase
) noexcept {
    constexpr float kLo = 0.15f;
    constexpr float kHi = 0.85f;
    const float fx = static_cast<float>(bx);
    const float fy = static_cast<float>(by);
    const float fz = static_cast<float>(bz);
    const uint8_t m = static_cast<uint8_t>(matId & 0x3Fu);

    auto emitQuad = [&](float x0, float z0, float x1, float z1, float nx, float nz) {
        const uint32_t base = static_cast<uint32_t>(v.size());
        const uint32_t pnf  = PackNormal24(nx, 0.0f, nz, m);
        const float pos[4][3] = {
            { fx + x0, fy,          fz + z0 },
            { fx + x1, fy,          fz + z1 },
            { fx + x1, fy + height, fz + z1 },
            { fx + x0, fy + height, fz + z0 },
        };
        const float uvs[4][2] = {
            { uBase + 0.004f, 0.0f },
            { uBase + 0.996f, 0.0f },
            { uBase + 0.996f, 1.0f },
            { uBase + 0.004f, 1.0f },
        };
        for (int k = 0; k < 4; ++k) {
            BridgeChunkVertex vert{};
            vert.position[0]       = pos[k][0];
            vert.position[1]       = pos[k][1];
            vert.position[2]       = pos[k][2];
            vert.uv[0]             = uvs[k][0];
            vert.uv[1]             = uvs[k][1];
            vert.packedNormalFlags = pnf;
            v.push_back(vert);
        }
        // Double-sided indices so TraceShadowVisibility (back-face culling enabled) never skips reverse-lit grass/flowers
        idx.push_back(base + 0u); idx.push_back(base + 1u); idx.push_back(base + 2u);
        idx.push_back(base + 0u); idx.push_back(base + 2u); idx.push_back(base + 3u);
        idx.push_back(base + 0u); idx.push_back(base + 2u); idx.push_back(base + 1u);
        idx.push_back(base + 0u); idx.push_back(base + 3u); idx.push_back(base + 2u);
    };

    emitQuad(kLo, kLo, kHi, kHi, 0.70710678f, -0.70710678f);
    emitQuad(kLo, kHi, kHi, kLo, 0.70710678f,  0.70710678f);
}
bool ReadStdStringRawNoSeh(const uint8_t* base, char* outBuf, size_t outCap, size_t& outLen) noexcept {
    outLen = 0u;
    if (base == nullptr || outBuf == nullptr || outCap == 0u) return false;
    const size_t size = *reinterpret_cast<const size_t*>(base + 16u);
    const size_t res  = *reinterpret_cast<const size_t*>(base + 24u);
    if (size == 0u || size >= outCap || res < size) return false;
    const char* chars = (res >= 16u) ? *reinterpret_cast<const char* const*>(base) : reinterpret_cast<const char*>(base);
    if (!vibrantpt::core::IsLikelyUserPtr(chars, 0u)) return false;
    std::memcpy(outBuf, chars, size);
    outBuf[size] = '\0';
    outLen = size;
    return true;
}

const uint8_t* FindCompoundMapValueNoSeh(const uint8_t* compoundTag, const char* keyName) noexcept {
    if (compoundTag == nullptr || keyName == nullptr) return nullptr;
    // CompoundTag: +0 vptr (8B), +8 std::map._Myhead (8B), +16 std::map._Mysize (8B)
    if (!vibrantpt::core::IsLikelyUserPtr(compoundTag, 7u)) return nullptr;
    const auto* head   = *reinterpret_cast<const uint8_t* const*>(compoundTag + 8u);
    const size_t mSize = *reinterpret_cast<const size_t*>(compoundTag + 16u);
    if (!vibrantpt::core::IsLikelyUserPtr(head, 7u) || mSize == 0u || mSize > 64u) return nullptr;
    if (*(head + 25u) != 1u) return nullptr; // MSVC _Tree_node::_Isnil must be 1 on sentinel head
    const uint8_t* node = *reinterpret_cast<const uint8_t* const*>(head + 8u); // _Parent == root
    char kbuf[128]{};
    for (int step = 0; step < 64 && vibrantpt::core::IsLikelyUserPtr(node, 7u) && node != head; ++step) {
        if (*(node + 25u) != 0u) break;
        size_t klen = 0u;
        if (!ReadStdStringRawNoSeh(node + 32u, kbuf, sizeof(kbuf), klen)) return nullptr;
        const int cmp = std::strcmp(keyName, kbuf);
        if (cmp == 0) return node + 64u; // CompoundTagVariant starts at _Myval.second (+64)
        node = *reinterpret_cast<const uint8_t* const*>(node + ((cmp < 0) ? 0u : 16u));
    }
    return nullptr;
}

struct DecodedBlockStates {
    int     weirdoDir      = 0;
    int     direction      = 0;
    bool    hasDirection   = false;
    uint8_t cardinalDir    = 0u; // 0=north, 1=south, 2=west, 3=east
    bool    hasCardinalDir = false;
    bool    openBit        = false;
    bool    doorHingeBit   = false;
    bool    upperBlock     = false;
    uint8_t snowHeight      = 0u;
    uint8_t growth          = 7u;
    uint8_t doublePlantKind = 0u; // 0=grass, 1=fern, 2=sunflower, 3=syringa(lilac), 4=rose, 5=paeonia(peony)
    bool    upsideDown      = false;
    bool    topSlab        = false;
    bool    wallPost       = true;
    bool    validStates    = false;
    bool    extinguished   = false;
    bool    litBit         = false;
    uint8_t torchFacing    = 0u;
    bool    hanging        = false;
};

void DumpCompoundMapStatesNoSeh(const uint8_t* compoundTag, const char* blockName, const DecodedBlockStates& ds) noexcept {
    if (compoundTag == nullptr || g_LogFn == nullptr) return;
    if (!vibrantpt::core::IsLikelyUserPtr(compoundTag, 7u)) return;
    const auto* head   = *reinterpret_cast<const uint8_t* const*>(compoundTag + 8u);
    const size_t mSize = *reinterpret_cast<const size_t*>(compoundTag + 16u);
    if (!vibrantpt::core::IsLikelyUserPtr(head, 7u) || mSize == 0u || mSize > 64u || *(head + 25u) != 1u) return;

    char msg[512]{};
    int pos = std::snprintf(msg, sizeof(msg), "[STANDALONE_NBT_STATE] name=%s dir=%d(%d) card=%u(%d) open=%d hinge=%d upper=%d raw=[",
        blockName ? blockName : "?", ds.direction, ds.hasDirection ? 1 : 0,
        static_cast<unsigned>(ds.cardinalDir), ds.hasCardinalDir ? 1 : 0,
        ds.openBit ? 1 : 0, ds.doorHingeBit ? 1 : 0, ds.upperBlock ? 1 : 0);

    const uint8_t* stack[32]{};
    int sp = 0;
    const uint8_t* cur = *reinterpret_cast<const uint8_t* const*>(head + 8u);
    int visited = 0;
    while ((vibrantpt::core::IsLikelyUserPtr(cur, 7u) && cur != head && *(cur + 25u) == 0u) || sp > 0) {
        while (vibrantpt::core::IsLikelyUserPtr(cur, 7u) && cur != head && *(cur + 25u) == 0u && sp < 32) {
            stack[sp++] = cur;
            cur = *reinterpret_cast<const uint8_t* const*>(cur + 0u);
        }
        if (sp <= 0) break;
        const uint8_t* node = stack[--sp];
        if (++visited > 24 || pos >= static_cast<int>(sizeof(msg)) - 64) break;
        char kbuf[64]{};
        size_t klen = 0u;
        if (ReadStdStringRawNoSeh(node + 32u, kbuf, sizeof(kbuf), klen)) {
            const uint8_t* v = node + 64u;
            char sbuf[40]{};
            size_t slen = 0u;
            if (ReadStdStringRawNoSeh(v + 8u, sbuf, sizeof(sbuf), slen)) {
                pos += std::snprintf(msg + pos, sizeof(msg) - pos, "%s=\"%s\" ", kbuf, sbuf);
            } else {
                const int32_t iv = *reinterpret_cast<const int32_t*>(v + 8u);
                const uint8_t bv = *reinterpret_cast<const uint8_t*>(v + 8u);
                pos += std::snprintf(msg + pos, sizeof(msg) - pos, "%s=i:%d/b:%u ", kbuf, iv, static_cast<unsigned>(bv));
            }
        }
        cur = *reinterpret_cast<const uint8_t* const*>(node + 16u);
    }
    if (pos > 0 && pos < static_cast<int>(sizeof(msg)) - 2) {
        msg[pos++] = ']';
        msg[pos] = '\0';
    }
    g_LogFn(msg);
}

std::atomic<int32_t>  g_DiscoveredSerIdOff{ -1 };
std::atomic<uint32_t> g_SerIdProbeTries{ 0u };
std::atomic<bool>     g_SerIdDiagLogged{ false };

void TryDumpCompoundMapStatesSafe(const void* blkPtr, const char* blockName, const DecodedBlockStates& ds) noexcept {
    if (blkPtr == nullptr || g_LogFn == nullptr) return;
    const int32_t serOff = g_DiscoveredSerIdOff.load(std::memory_order_acquire);
    if (serOff < 0) return;
    __try {
        const uint8_t* sv = FindCompoundMapValueNoSeh(static_cast<const uint8_t*>(blkPtr) + serOff, "states");
        DumpCompoundMapStatesNoSeh(sv, blockName, ds);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool ProbeCompoundTagAtNoSeh(const uint8_t* base, size_t mapOff, const uint8_t*& outStatesVar) noexcept {
    outStatesVar = nullptr;
    const uint8_t* ct = base + mapOff - 8u;
    const uint8_t* sv = FindCompoundMapValueNoSeh(ct, "states");
    if (sv == nullptr) return false;
    if (FindCompoundMapValueNoSeh(ct, "name") == nullptr) return false;
    outStatesVar = sv;
    return true;
}

int32_t DiscoverSerIdOffsetSafe(const void* blkPtr, int32_t& outFirstHitOff, uint32_t& outBestMapCount) noexcept {
    outFirstHitOff  = -1;
    outBestMapCount = 0u;
    if (blkPtr == nullptr) return -1;
    ::VibrantPtBeginSehProbe();
    const auto* blk = static_cast<const uint8_t*>(blkPtr);
    for (uint32_t off = 120u; off <= 448u; off += 8u) {
        __try {
            const uint8_t* sv = nullptr;
            if (ProbeCompoundTagAtNoSeh(blk + off, 8u, sv)) {
                ::VibrantPtEndSehProbe();
                return static_cast<int32_t>(off);
            }
            // Track any plausible MSVC std::map header for diagnostics if exact match fails
            const auto* head = *reinterpret_cast<const uint8_t* const*>(blk + off);
            const size_t sz  = *reinterpret_cast<const size_t*>(blk + off + 8u);
            if (head != nullptr && sz >= 2u && sz <= 16u && *(head + 25u) == 1u) {
                if (outFirstHitOff < 0) {
                    outFirstHitOff  = static_cast<int32_t>(off);
                    outBestMapCount = static_cast<uint32_t>(sz);
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    ::VibrantPtEndSehProbe();
    return -1;
}

bool TryReadBlockStatesSafe(const void* blkPtr, DecodedBlockStates& out) noexcept {
    out = {};
    if (blkPtr == nullptr) return false;
    int32_t serOff = g_DiscoveredSerIdOff.load(std::memory_order_acquire);
    if (serOff < 0) {
        if (g_SerIdProbeTries.fetch_add(1u, std::memory_order_relaxed) < 32u) {
            int32_t candMap = -1;
            uint32_t candSz = 0u;
            const int32_t found = DiscoverSerIdOffsetSafe(blkPtr, candMap, candSz);
            if (found >= 0) {
                g_DiscoveredSerIdOff.store(found, std::memory_order_release);
                serOff = found;
                if (g_LogFn != nullptr) {
                    char dbuf[192]{};
                    std::snprintf(dbuf, sizeof(dbuf), "[STANDALONE_BLOCK_PROBE] Auto-discovered Block::mSerializationId at +%d", found);
                    g_LogFn(dbuf);
                }
            } else if (!g_SerIdDiagLogged.exchange(true, std::memory_order_acq_rel) && g_LogFn != nullptr) {
                char dbuf[192]{};
                std::snprintf(dbuf, sizeof(dbuf), "[STANDALONE_BLOCK_PROBE] mSerializationId not found in +120..+448 (candMapOff=%d candSz=%u)", candMap, candSz);
                g_LogFn(dbuf);
            }
        }
    }
    if (serOff < 0) return false;
    __try {
        const auto* serCt = static_cast<const uint8_t*>(blkPtr) + static_cast<size_t>(serOff);
        const uint8_t* statesVar = FindCompoundMapValueNoSeh(serCt, "states");
        if (statesVar == nullptr) return false;
        if (const uint8_t* wd = FindCompoundMapValueNoSeh(statesVar, "weirdo_direction"); wd != nullptr) {
            const int32_t v = *reinterpret_cast<const int32_t*>(wd + 8u);
            if (v >= 0 && v <= 3) { out.weirdoDir = v; out.validStates = true; }
        }
        if (const uint8_t* dr = FindCompoundMapValueNoSeh(statesVar, "direction"); dr != nullptr) {
            const int32_t v = *reinterpret_cast<const int32_t*>(dr + 8u);
            if (v >= 0 && v <= 3) { out.direction = v; out.hasDirection = true; out.validStates = true; }
        }
        if (const uint8_t* ob = FindCompoundMapValueNoSeh(statesVar, "open_bit"); ob != nullptr) {
            out.openBit     = (*reinterpret_cast<const uint8_t*>(ob + 8u)) != 0u;
            out.validStates = true;
        }
        if (const uint8_t* dh = FindCompoundMapValueNoSeh(statesVar, "door_hinge_bit"); dh != nullptr) {
            out.doorHingeBit = (*reinterpret_cast<const uint8_t*>(dh + 8u)) != 0u;
            out.validStates  = true;
        }
        if (const uint8_t* ub = FindCompoundMapValueNoSeh(statesVar, "upper_block_bit"); ub != nullptr) {
            out.upperBlock  = (*reinterpret_cast<const uint8_t*>(ub + 8u)) != 0u;
            out.validStates = true;
        }
        if (const uint8_t* sh = FindCompoundMapValueNoSeh(statesVar, "height"); sh != nullptr) {
            const int32_t v = *reinterpret_cast<const int32_t*>(sh + 8u);
            if (v >= 0 && v <= 7) { out.snowHeight = static_cast<uint8_t>(v); out.validStates = true; }
        }
        if (const uint8_t* gr = FindCompoundMapValueNoSeh(statesVar, "growth"); gr != nullptr) {
            const int32_t v = *reinterpret_cast<const int32_t*>(gr + 8u);
            if (v >= 0 && v <= 7) { out.growth = static_cast<uint8_t>(v); out.validStates = true; }
        }
        if (const uint8_t* dp = FindCompoundMapValueNoSeh(statesVar, "double_plant_type"); dp != nullptr) {
            char dbuf[32]{};
            size_t dlen = 0u;
            if (ReadStdStringRawNoSeh(dp + 8u, dbuf, sizeof(dbuf), dlen)) {
                if (std::strcmp(dbuf, "fern") == 0)           out.doublePlantKind = 1u;
                else if (std::strcmp(dbuf, "sunflower") == 0) out.doublePlantKind = 2u;
                else if (std::strcmp(dbuf, "syringa") == 0)   out.doublePlantKind = 3u;
                else if (std::strcmp(dbuf, "rose") == 0)      out.doublePlantKind = 4u;
                else if (std::strcmp(dbuf, "paeonia") == 0)   out.doublePlantKind = 5u;
                else                                          out.doublePlantKind = 0u;
                out.validStates = true;
            }
        }
        if (const uint8_t* cd = FindCompoundMapValueNoSeh(statesVar, "minecraft:cardinal_direction"); cd != nullptr) {
            char cbuf[32]{};
            size_t clen = 0u;
            if (ReadStdStringRawNoSeh(cd + 8u, cbuf, sizeof(cbuf), clen)) {
                if (std::strcmp(cbuf, "south") == 0)      out.cardinalDir = 1u;
                else if (std::strcmp(cbuf, "west") == 0)  out.cardinalDir = 2u;
                else if (std::strcmp(cbuf, "east") == 0)  out.cardinalDir = 3u;
                else                                      out.cardinalDir = 0u;
                out.hasCardinalDir = true;
                out.validStates = true;
            }
        }
        if (const uint8_t* ud = FindCompoundMapValueNoSeh(statesVar, "upside_down_bit"); ud != nullptr) {
            out.upsideDown  = (*reinterpret_cast<const uint8_t*>(ud + 8u)) != 0u;
            out.validStates = true;
        }
        if (const uint8_t* vh = FindCompoundMapValueNoSeh(statesVar, "minecraft:vertical_half"); vh != nullptr) {
            char vbuf[32]{};
            size_t vlen = 0u;
            if (ReadStdStringRawNoSeh(vh + 8u, vbuf, sizeof(vbuf), vlen)) {
                out.topSlab     = (std::strcmp(vbuf, "top") == 0);
                out.validStates = true;
            }
        } else if (const uint8_t* ts = FindCompoundMapValueNoSeh(statesVar, "top_slot_bit"); ts != nullptr) {
            out.topSlab     = (*reinterpret_cast<const uint8_t*>(ts + 8u)) != 0u;
            out.validStates = true;
        }
        if (const uint8_t* wp = FindCompoundMapValueNoSeh(statesVar, "wall_post_bit"); wp != nullptr) {
            out.wallPost    = (*reinterpret_cast<const uint8_t*>(wp + 8u)) != 0u;
            out.validStates = true;
        }
        if (const uint8_t* exTag = FindCompoundMapValueNoSeh(statesVar, "extinguished"); exTag != nullptr) {
            out.extinguished = (*reinterpret_cast<const uint8_t*>(exTag + 8u)) != 0u;
            out.validStates  = true;
        }
        if (const uint8_t* tf = FindCompoundMapValueNoSeh(statesVar, "torch_facing_direction"); tf != nullptr) {
            char tbuf[32]{};
            size_t tlen = 0u;
            if (ReadStdStringRawNoSeh(tf + 8u, tbuf, sizeof(tbuf), tlen)) {
                // w51: Bedrock torch_facing_direction = supporting wall side (east=+X, west=-X, south=+Z, north=-Z)
                if (std::strcmp(tbuf, "east") == 0)       out.torchFacing = 1u;
                else if (std::strcmp(tbuf, "west") == 0)  out.torchFacing = 2u;
                else if (std::strcmp(tbuf, "south") == 0) out.torchFacing = 3u;
                else if (std::strcmp(tbuf, "north") == 0) out.torchFacing = 4u;
                else                                              out.torchFacing = 0u;
                out.validStates = true;
            }
        }
        if (const uint8_t* hg = FindCompoundMapValueNoSeh(statesVar, "hanging"); hg != nullptr) {
            out.hanging     = (*reinterpret_cast<const uint8_t*>(hg + 8u)) != 0u;
            out.validStates = true;
        }
        if (const uint8_t* litV = FindCompoundMapValueNoSeh(statesVar, "lit"); litV != nullptr) {
            out.litBit      = (*reinterpret_cast<const uint8_t*>(litV + 8u)) != 0u;
            out.validStates = true;
        }
        return out.validStates;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryReadStdStringToBuf(const void* stdStrPtr, char* outBuf, size_t outCap, size_t& outLen) noexcept {
    outLen = 0u;
    if (stdStrPtr == nullptr || outBuf == nullptr || outCap == 0u) return false;
    __try {
        // MSVC x64 std::string (32 bytes): _Bx (16 bytes), _Mysize (+16, 8 bytes), _Myres (+24, 8 bytes).
        const auto* base  = static_cast<const uint8_t*>(stdStrPtr);
        const size_t size = *reinterpret_cast<const size_t*>(base + 16u);
        const size_t res  = *reinterpret_cast<const size_t*>(base + 24u);
        if (size == 0u || size >= outCap || res < size) return false;
        const char* chars = (res >= 16u)
            ? *reinterpret_cast<const char* const*>(base)
            : reinterpret_cast<const char*>(base);
        if (chars == nullptr) return false;
        std::memcpy(outBuf, chars, size);
        outBuf[size] = '\0';
        outLen = size;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outLen = 0u;
        return false;
    }
}

bool TryReadBlockRawFields(
    const void*               blkPtr,
    const BedrockStructOffsets& st,
    bool&                     outIsFull,
    bool&                     outIsOpaqueFull,
    uint8_t&                  outLightEmission,
    char*                     nameBuf,
    size_t                    nameCap,
    size_t&                   nameLen
) noexcept {
    outIsFull        = false;
    outIsOpaqueFull  = false;
    outLightEmission = 0u;
    nameLen          = 0u;
    if (blkPtr == nullptr) return false;
    __try {
        const auto* blk = static_cast<const uint8_t*>(blkPtr);
        const auto* bt  = *reinterpret_cast<const uint8_t* const*>(blk + st.blkBlockType);
        // w39b: CachedComponentData is 8B at +112; BlockComponentDirectData (mDirectData) begins at +120.
        const auto* dd  = blk + st.blkCachedCompData + 8u;
        outIsFull        = (*reinterpret_cast<const uint8_t*>(dd + st.bcddIsFullBlock)) != 0u;
        outIsOpaqueFull  = (*reinterpret_cast<const uint8_t*>(dd + st.bcddIsOpaqueFullBlock)) != 0u;
        outLightEmission = (*reinterpret_cast<const uint8_t*>(dd + st.bcddLightEmission)) & 0x0Fu;
        if (bt != nullptr) {
            TryReadStdStringToBuf(bt + st.btNameInfo + st.btFullNameStrOffset, nameBuf, nameCap, nameLen);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

CachedBlockInfo ClassifyBlockRaw(const void* blkPtr, const BedrockStructOffsets& st) noexcept {
    if (blkPtr == nullptr) return {};
    const BedrockHostApiV2* hostV2 = QueryHostApiV2Streamer();
    const uint32_t curPackEp = (hostV2 != nullptr && hostV2->GetBlockVisualEpoch != nullptr) ? hostV2->GetBlockVisualEpoch() : 0u;
    const uint64_t curBcEp = g_BlockCacheEpoch.load(std::memory_order_acquire);
    if (g_BlockCacheLocalEpoch != curBcEp || g_BlockCachePackEpoch != curPackEp) {
        g_BlockCache.clear();
        g_BlockCacheLocalEpoch = curBcEp;
        g_BlockCachePackEpoch  = curPackEp;
    }
    if (auto it = g_BlockCache.find(blkPtr); it != g_BlockCache.end()) {
        return it->second;
    }

    CachedBlockInfo info{};
    char nameBuf[256]{};
    size_t nameLen = 0u;
    bool isFull = false;
    bool isOpaqueFull = false;
    uint8_t lightEmission = 0u;

    if (!TryReadBlockRawFields(blkPtr, st, isFull, isOpaqueFull, lightEmission, nameBuf, sizeof(nameBuf), nameLen)) {
        return {};
    }
    const std::string_view typeName(nameBuf, nameLen);

    auto has = [&](std::string_view needle) noexcept {
        return typeName.find(needle) != std::string::npos;
    };

    if (typeName == "minecraft:air" || typeName == "minecraft:cave_air" ||
        typeName == "minecraft:void_air" || typeName == "minecraft:structure_void" ||
        typeName == "minecraft:client_request_placeholder_block" ||
        typeName == "minecraft:unknown" || typeName == "minecraft:reserved6" ||
        typeName == "minecraft:info_update" || typeName == "minecraft:info_update2" ||
        typeName == "minecraft:invisible_bedrock" || typeName == "minecraft:border_block" ||
        typeName == "minecraft:moving_block" || typeName == "minecraft:movingblock" ||
        has("placeholder") ||
        (typeName.empty() && !isFull && !isOpaqueFull && lightEmission == 0u)) {
        info.voxelClass = 0u;
        g_BlockCache.emplace(blkPtr, info);
        return info;
    }

    auto resolveDyeMat = [has]() noexcept -> uint8_t {
        if (has("light_gray") || has("silver")) return 27u;
        if (has("light_blue")) return 37u;
        if (has("white"))   return 26u;
        if (has("gray"))    return 28u;
        if (has("black"))   return 29u;
        if (has("brown"))   return 30u;
        if (has("red"))     return 31u;
        if (has("orange"))  return 32u;
        if (has("yellow"))  return 33u;
        if (has("lime"))    return 34u;
        if (has("green"))   return 35u;
        if (has("cyan"))    return 36u;
        if (has("blue"))    return 38u;
        if (has("purple"))  return 39u;
        if (has("magenta")) return 40u;
        if (has("pink"))    return 41u;
        return 0u;
    };
    auto resolveMat64 = [has, resolveDyeMat](int faceDir) noexcept -> uint8_t {
        if (has("sea_lantern") || has("end_rod") || has("beacon")) return 15u;
        if (has("soul_sand") || has("soul_soil")) return 4u;
        if (has("soul_")) return 18u;
        if (has("lava") || has("magma") || has("brewing") || has("shroomlight")) return 17u;
        if (has("end_portal_frame")) return 12u;
        if (has("portal") || has("crying_obsidian") || has("respawn_anchor")) return 19u;
        if (has("unlit_redstone_torch")) return 10u;
        if (has("lit_redstone_lamp")) return 16u;
        if (has("redstone_lamp")) return 10u;
        if (has("redstone_block") || has("redstone_torch")) return 20u;
        if (has("verdant_froglight")) return 34u;
        if (has("pearlescent_froglight")) return 41u;
        if (has("glowstone") || has("lantern") || has("froglight") || has("lit_pumpkin") || has("jack_o_lantern")) return 16u;
        if (has("pale_moss")) return 27u;
        if (has("moss_carpet") || has("moss_block")) return 3u;
        if (has("grass_block")) return (faceDir == 0) ? 3u : 4u;
        if (has("weeping_vines")) return 51u;
        if (has("twisting_vines")) return 52u;
        if (has("bamboo")) {
            const bool isBambooWood = has("planks") || has("mosaic") || has("slab") || has("stairs") ||
                                      has("fence") || has("door") || has("trapdoor") || has("shelf") ||
                                      has("sign") || has("button") || has("pressure_plate") || has("stripped");
            if (isBambooWood) return 60u;
            if (has("bamboo_block")) return (faceDir <= 1) ? 60u : 1u;
            return 1u;
        }
        if (has("leaves") || has("azalea") || has("vine")) {
            if (has("cherry")) return 44u;
            if (has("pale_oak")) return 45u;
            if (has("mangrove")) return 46u;
            if (has("spruce") || has("dark_oak")) return 42u;
            if (has("birch")) return 43u;
            return 1u;
        }
        if (has("wool") || has("carpet") || has("concrete") || has("terracotta") || has("stained_glass") || has("bed") || has("shulker_box") || has("banner") || has("candle")) {
            if (const uint8_t d = resolveDyeMat(); d != 0u) return d;
            if (has("shulker_box")) return 39u;
            if (has("terracotta")) return 13u;
            if (has("wool") || has("carpet")) return 26u;
        }
        if (has("_ore")) {
            if (has("deepslate")) return 6u;
            if (has("nether")) return 59u;
            return 8u;
        }
        if (has("oxidized_")) return 55u;
        if (has("weathered_")) return 21u;
        if (has("exposed_")) return 54u;
        if (has("copper") || has("lightning_rod")) return 11u;
        if (has("dark_prismarine") || has("sculk")) return 63u;
        if (has("gold") || has("honey")) return 24u;
        if (has("diamond") || has("prismarine")) return 56u;
        if (has("emerald") || has("slime")) return 57u;
        if (has("lapis")) return 23u;
        if (has("grate")) return 28u;
        if (has("iron_block") || has("iron_door") || has("iron_bars") || has("iron_trapdoor")) return 25u;
        if (has("quartz") || has("calcite") || has("snow") || has("diorite") || has("ice")) return 5u;
        if (has("red_sand")) return 58u;
        if (has("sand") || has("end_stone")) return 12u;
        if (has("netherrack") || has("nether_brick") || has("red_nether")) return 59u;
        if (has("purpur") || has("amethyst")) return 14u;
        if (has("deepslate") || has("blackstone") || has("obsidian") || has("basalt")) return 6u;
        if (has("resin") || has("pumpkin")) return 32u;
        if (has("melon")) return 34u;
        if (has("cactus")) return 35u;
        if (has("hay_block") || has("sponge")) return 60u;
        if (has("packed_mud") || has("mud_brick")) return 62u;
        if (has("mossy_")) return has("brick") ? 7u : 8u;
        if (has("moss")) return 3u;
        if (has("dirt") || has("mud") || has("podzol") || has("mycelium") || has("farmland")) return 4u;
        if (has("stone_brick") || has("tuff_brick")) return 7u;
        if (has("granite") || has("brick")) return 13u;
        if (has("stone") || has("cobble") || has("andesite") || has("tuff") || has("gravel") || has("clay") || has("bedrock")) return 8u;
        if (has("planks") || has("chest") || has("barrel") || has("bookshelf") || has("log") || has("wood") || has("stem") || has("hyphae") || has("stairs") || has("slab") || has("fence") || has("door") || has("trapdoor") || has("shelf") || has("mosaic")) {
            if (has("pale_oak")) return 53u;
            if (has("birch")) return 61u;
            if (has("spruce") || has("dark_oak")) return 47u;
            if (has("jungle") || has("acacia")) return 48u;
            if (has("mangrove")) return 49u;
            if (has("cherry")) return 50u;
            if (has("crimson")) return 51u;
            if (has("warped")) return 52u;
            if (has("log") || has("stem")) return 10u;
            return 9u;
        }
        if (const uint8_t d = resolveDyeMat(); d != 0u) return d;
        return 8u;
    };

    const bool isWaterBlk = (typeName == "minecraft:water" || typeName == "minecraft:flowing_water" || typeName == "minecraft:bubble_column");
    const bool isSolidEmitter =
        has("sea_lantern") || has("glowstone") || has("shroomlight") || has("froglight") ||
        has("lit_redstone_lamp") || has("redstone_lamp") || has("copper_bulb") ||
        has("jack_o_lantern") || has("lit_pumpkin") || has("beacon") || has("lava") ||
        has("magma") || has("crying_obsidian") || has("respawn_anchor") || has("creaking_heart") ||
        has("redstone_block");
    const bool isSolidGround = has("grass_block") ||
                               has("podzol") || has("mycelium") || has("moss_block") ||
                               has("mud") || has("packed_ice") || has("blue_ice");
    // w39: Non-occluding flora, decals, glass, and thin/grated panels (trapdoors/grates/bars/fences/doors/hanging lanterns)
    // stay off full-cube BLAS & cutoutVerts so skylight sea lanterns are never sealed off or tinted foliage-green.
    const bool isNonOccludingOrThin =
        has("short_grass") || has("tall_grass") || has("tallgrass") || has("fern") ||
        has("flower") || has("dandelion") || has("poppy") || has("orchid") || has("allium") ||
        has("bluet") || has("tulip") || has("daisy") || has("cornflower") || has("wither_rose") ||
        has("pink_petals") || has("wildflowers") || has("leaf_litter") || has("bush") ||
        has("mushroom") || has("fungus") || has("roots") || has("sprouts") || has("seagrass") ||
        has("kelp") || has("coral_fan") || has("rail") || has("torch") || has("candle") ||
        has("sea_pickle") || has("glow_lichen") || has("with_berries") || has("glow_berries") ||
        has("snow_layer") || has("carpet") || has("pressure_plate") || has("button") ||
        has("lever") || has("redstone_wire") || has("repeater") || has("comparator") ||
        has("tripwire") || has("sign") || has("banner") || has("waterlily") ||
        has("lily_pad") || has("moss_carpet") ||
        has("chain") || has("ladder") || has("invisible_bedrock") ||
        has("web") || has("crop") || has("wheat") || has("cane") ||
        has("reeds") || has("sapling") || has("portal") ||
        has("amethyst_bud") || has("amethyst_cluster") || has("lantern");
    const bool isTrueFoliageCutout =
        has("leaves") || has("vine") || has("azalea") || has("cactus") || has("mangrove_roots");
    const bool isBambooStalk =
        has("bamboo") && !has("shelf") && !has("planks") && !has("block") && !has("mosaic") && !has("slab") &&
        !has("stairs") && !has("fence") && !has("door") && !has("trapdoor") && !has("sign") &&
        !has("button") && !has("pressure_plate") && !has("sapling");
    const bool isTrapdoorBlk  = has("trapdoor");
    const bool isShelfBlk     = has("_shelf") && !has("bookshelf");
    const bool isDoorBlk      = (has("_door") || std::strcmp(nameBuf, "minecraft:wooden_door") == 0) && !has("trapdoor");
    const bool isFenceGateBlk = has("fence_gate");
    const bool isScaffoldBlk  = has("scaffolding");
    const bool isChestPropBlk = has("chest") || has("decorated_pot");
    const bool isBedPropBlk   = (typeName == "minecraft:bed") || (has("_bed") && !has("bedrock"));
    const bool isCampfireBlk  = has("campfire");
    const bool isLowPropBlk   = has("enchanting_table") || has("daylight_detector") || has("stonecutter") ||
                                has("sculk_sensor") || has("sculk_shrieker") || has("end_portal_frame") ||
                                has("cake") || has("snow_layer") || has("dirt_path") || has("grass_path") || has("farmland");
    const bool isMidPropBlk   = has("hopper") || has("cauldron") || has("composter") || has("anvil") ||
                                has("grindstone") || has("lectern") || has("brewing_stand") || has("bell") ||
                                has("heavy_core") || has("flower_pot") || has("skull") || (has("_head") && !has("cave_vines")) ||
                                has("conduit") || has("copper_golem_statue") || has("pointed_dripstone") ||
                                has("chorus_plant") || has("chorus_flower") || has("sniffer_egg") ||
                                has("turtle_egg") || has("dragon_egg");
    const bool isStairBlk    = has("stairs");
    const bool isHalfSlabBlk = has("slab") && !has("double_");
    const bool isWallBlk     = has("wall") && !has("sign") && !has("torch") && !has("banner") && !has("fan") && !has("coral");
    const bool isFenceBlk    = has("fence") && !has("fence_gate");
    const bool isBarsBlk     = has("_bars");
    const bool isChainBlk    = has("chain") || has("lightning_rod");
    const bool isGrateBlk    = has("grate");

    const bool isTorchShadowBlk   = has("torch") && !has("redstone_torch") && !has("unlit_redstone_torch") && !has("torchflower");
    const bool isLanternShadowBlk = has("lantern") && !has("sea_lantern") && !has("jack_o_lantern");
    const bool isGlassPaneBlk = has("glass_pane");
    const bool isGlassCubeBlk = (has("glass") && !has("glass_pane")) || (has("ice") && !has("packed_ice") && !has("blue_ice") && !has("frosted_ice")) || has("slime") || has("honey_block");
    auto resolveGlassTint = [has]() noexcept -> uint8_t {
        if (has("slime")) return 18u; if (has("honey_block")) return 19u; if (has("tinted_glass")) return 16u; if (has("ice")) return 4u;
        if (!has("stained_glass")) return 17u;
        if (has("light_gray") || has("silver")) return 9u; if (has("light_blue")) return 4u;
        if (has("white")) return 1u; if (has("orange")) return 2u; if (has("magenta")) return 3u;
        if (has("yellow")) return 5u; if (has("lime")) return 6u; if (has("pink")) return 7u;
        if (has("gray")) return 8u; if (has("cyan")) return 10u; if (has("purple")) return 11u;
        if (has("blue")) return 12u; if (has("brown")) return 13u; if (has("green")) return 14u;
        if (has("red")) return 15u; if (has("black")) return 16u; return 17u;
    };
    if (isWaterBlk) {
        info.voxelClass = 3u; info.matIdTop = 2u; info.matIdSide = 2u; info.transTintId = 0u;
    } else if (isGlassPaneBlk) {
        info.voxelClass = 5u; info.matIdTop = resolveMat64(0); info.matIdSide = resolveMat64(2); info.transTintId = resolveGlassTint();
    } else if (isGlassCubeBlk) {
        info.voxelClass = 3u; info.matIdTop = resolveMat64(0); info.matIdSide = resolveMat64(2); info.transTintId = resolveGlassTint();
    } else if (isTorchShadowBlk) {
        DecodedBlockStates tds{}; TryReadBlockStatesSafe(blkPtr, tds);
        // w82: Restore torch stick shadow proxy in BLAS (shapeKind=8 handles wall clearance so walls never self-shadow).
        info.voxelClass = 4u; info.shapeKind = 8u; info.shapeMeta = tds.torchFacing; info.matIdTop = 3u; info.matIdSide = 3u;
        static std::atomic<uint32_t> sTorchLogs{ 0u };
        if (sTorchLogs.fetch_add(1u, std::memory_order_relaxed) < 4u && g_LogFn != nullptr) {
            char tbuf[192]{};
            std::snprintf(tbuf, sizeof(tbuf), "[STANDALONE_TORCH] name=%s facing=%u valid=%d", nameBuf, static_cast<unsigned>(tds.torchFacing), tds.validStates ? 1 : 0);
            g_LogFn(tbuf);
        }
    } else if (isLanternShadowBlk) {
        DecodedBlockStates lds{}; TryReadBlockStatesSafe(blkPtr, lds);
        info.voxelClass = 4u; info.shapeKind = 9u; info.shapeMeta = lds.hanging ? 1u : 0u; info.matIdTop = 4u; info.matIdSide = 4u;
    } else if (isShelfBlk) {
        DecodedBlockStates sds{}; TryReadBlockStatesSafe(blkPtr, sds);
        info.voxelClass = 4u;
        info.shapeKind  = 12u; // Oriented 5/16-deep wall-mounted shelf
        info.shapeMeta  = sds.cardinalDir & 3u;
        info.matIdTop   = resolveMat64(0);
        info.matIdSide  = resolveMat64(2);
        static std::atomic<uint32_t> sShelfLogs{ 0u };
        if (sShelfLogs.fetch_add(1u, std::memory_order_relaxed) < 4u && g_LogFn != nullptr) {
            char sbuf[192]{};
            std::snprintf(sbuf, sizeof(sbuf), "[STANDALONE_SHELF] name=%s cardinal=%u valid=%d", nameBuf, static_cast<unsigned>(sds.cardinalDir), sds.validStates ? 1 : 0);
            g_LogFn(sbuf);
        }
    } else if (isBambooStalk) {
        info.voxelClass = 4u;
        info.shapeKind  = 10u; // Slim 3-texel centered bamboo stalk
        info.matIdTop   = resolveMat64(0);
        info.matIdSide  = info.matIdTop;
    } else if (isTrapdoorBlk) {
        DecodedBlockStates trds{}; TryReadBlockStatesSafe(blkPtr, trds);
        static std::atomic<uint32_t> sTrapNbtLogs{ 0u };
        if (sTrapNbtLogs.fetch_add(1u, std::memory_order_relaxed) < 4u) {
            TryDumpCompoundMapStatesSafe(blkPtr, nameBuf, trds);
        }
        const char* shortName = (std::strncmp(nameBuf, "minecraft:", 10) == 0) ? (nameBuf + 10) : nameBuf;
        const uint32_t wicMask = dxr::CutoutAlphaAtlas::Instance().LookupMaskId(shortName);
        info.cutoutMaskId = static_cast<uint16_t>(wicMask);
        info.matIdTop     = resolveMat64(0);
        info.matIdSide    = resolveMat64(2);
        info.shapeMeta    = static_cast<uint8_t>((trds.openBit ? 8u : 0u) | (trds.upsideDown ? 4u : 0u) | (trds.direction & 3));
        if (wicMask > 0u) {
            info.voxelClass = 7u; // Perforated cutout trapdoor (automatic WIC 16x16 bitmask)
            info.shapeKind  = 1u;
        } else {
            info.voxelClass = 4u;
            info.shapeKind  = 11u;
        }
    } else if (isDoorBlk) {
        DecodedBlockStates dds{}; TryReadBlockStatesSafe(blkPtr, dds);
        static std::atomic<uint32_t> sDoorNbtLogs{ 0u };
        if (sDoorNbtLogs.fetch_add(1u, std::memory_order_relaxed) < 8u) {
            TryDumpCompoundMapStatesSafe(blkPtr, nameBuf, dds);
        }
        info.matIdTop  = resolveMat64(0);
        info.matIdSide = resolveMat64(2);
        int effDir = dds.direction & 3;
        if (!dds.hasDirection && dds.hasCardinalDir) {
            // w69: Verified 1:1 against Minecraft.Windows.exe 1.26.7003.0 DoorBlock::getVisualShapeInWorld (0x14884D370)
            // & MinecraftCardinalDirection (0x144DC186D):
            // cardinalDir {0=north, 1=south, 2=west, 3=east} -> closed cw {2(E), 0(W), 1(N), 3(S)}
            static constexpr int kCardToCw[4] = { 2, 0, 1, 3 };
            effDir = kCardToCw[dds.cardinalDir & 3u];
        }
        // Raw door bits synced with companion upper/lower half in BuildSubchunkMesh (kind=21):
        // [0..1]=dir, [2]=openBit, [3]=doorHingeBit, [4]=upperBlock
        info.shapeMeta = static_cast<uint8_t>(
            (effDir & 3) |
            (dds.openBit ? 4u : 0u) |
            (dds.doorHingeBit ? 8u : 0u) |
            (dds.upperBlock ? 16u : 0u)
        );
        const char* shortName = (std::strncmp(nameBuf, "minecraft:", 10) == 0) ? (nameBuf + 10) : nameBuf;
        std::string halfKey(shortName);
        halfKey += dds.upperBlock ? "_top" : "_bottom";
        uint32_t wicMask = dxr::CutoutAlphaAtlas::Instance().LookupMaskId(halfKey);
        if (wicMask == 0u && dds.upperBlock) {
            wicMask = dxr::CutoutAlphaAtlas::Instance().LookupMaskId(shortName);
        }
        info.cutoutMaskId = static_cast<uint16_t>(wicMask);
        if (wicMask > 0u) {
            info.voxelClass = 7u;
            info.shapeKind  = 21u;
        } else {
            info.voxelClass = 4u;
            info.shapeKind  = 21u; // Solid vertical door panel (synced with upper/lower companion half)
        }
    } else if (isFenceGateBlk) {
        DecodedBlockStates fgds{}; TryReadBlockStatesSafe(blkPtr, fgds);
        int effDir = fgds.direction & 3;
        if (!fgds.hasDirection && fgds.hasCardinalDir) {
            static constexpr int kCardToCw[4] = { 2, 0, 1, 3 };
            effDir = kCardToCw[fgds.cardinalDir & 3u];
        }
        info.voxelClass = 4u;
        info.shapeKind  = 13u;
        info.shapeMeta  = static_cast<uint8_t>((fgds.openBit ? 4u : 0u) | (effDir & 3));
        info.matIdTop   = resolveMat64(0);
        info.matIdSide  = resolveMat64(2);
    } else if (isGrateBlk) {
        const char* shortName = (std::strncmp(nameBuf, "minecraft:", 10) == 0) ? (nameBuf + 10) : nameBuf;
        info.voxelClass   = 7u;
        info.shapeKind    = 3u; // Full-cube copper grate (WIC 16x16 bitmask or uBase=12.0 lattice fallback)
        info.shapeMeta    = 0u;
        info.cutoutMaskId = static_cast<uint16_t>(dxr::CutoutAlphaAtlas::Instance().LookupMaskId(shortName));
        info.matIdTop     = resolveMat64(0);
        info.matIdSide    = resolveMat64(2);
    } else if (isScaffoldBlk) {
        info.voxelClass = 4u;
        info.shapeKind  = 14u;
        info.matIdTop   = resolveMat64(0);
        info.matIdSide  = resolveMat64(2);
    } else if (isChestPropBlk || isBedPropBlk || isCampfireBlk || isLowPropBlk || isMidPropBlk) {
        DecodedBlockStates pds{};
        if (has("snow_layer")) TryReadBlockStatesSafe(blkPtr, pds);
        info.voxelClass = 4u;
        info.matIdTop   = resolveMat64(0);
        info.matIdSide  = resolveMat64(2);
        if (isChestPropBlk)      { info.shapeKind = 15u; info.shapeMeta = 0u; }
        else if (isBedPropBlk)   { info.shapeKind = 16u; info.shapeMeta = 0u; }
        else if (isCampfireBlk)  { info.shapeKind = 17u; info.shapeMeta = 0u; }
        else if (has("snow_layer")) { info.shapeKind = 18u; info.shapeMeta = pds.snowHeight; }
        else if (isLowPropBlk)   {
            info.shapeKind = 19u;
            info.shapeMeta = (has("dirt_path") || has("grass_path") || has("farmland")) ? 3u
                : (has("daylight_detector") ? 1u : (has("enchanting_table") || has("end_portal_frame") ? 2u : 0u));
        }
        else                     { info.shapeKind = 20u; info.shapeMeta = has("hopper") ? 1u : ((has("cauldron") || has("composter")) ? 2u : 0u); }
    } else if (isStairBlk || isHalfSlabBlk || isWallBlk || isFenceBlk || isBarsBlk || isChainBlk) {
        DecodedBlockStates ds{};
        if (isStairBlk || isHalfSlabBlk || isWallBlk) {
            TryReadBlockStatesSafe(blkPtr, ds);
        }
        info.voxelClass = 4u; // Partial opaque (keeps adjacent full-cube faces sealed)
        info.matIdTop   = resolveMat64(0);
        info.matIdSide  = resolveMat64(2);
        if (isStairBlk) {
            info.shapeKind = 1u;
            info.shapeMeta = static_cast<uint8_t>((ds.weirdoDir & 3) | (ds.upsideDown ? 4u : 0u));
        } else if (isHalfSlabBlk) {
            info.shapeKind = 2u;
            info.shapeMeta = ds.topSlab ? 1u : 0u;
        } else if (isWallBlk) {
            info.shapeKind = 3u;
            info.shapeMeta = ds.wallPost ? 1u : 0u;
        } else if (isFenceBlk) {
            info.shapeKind = 4u;
            info.shapeMeta = 0u;
        } else if (isBarsBlk) {
            info.shapeKind = 5u; info.shapeMeta = 0u;
        } else if (isChainBlk) {
            info.shapeKind = 6u; info.shapeMeta = 0u;
        } else {
            info.shapeKind = 7u; info.shapeMeta = 0u;
        }
        static std::atomic<uint32_t> s_ShapeLogs{ 0u };
        if (s_ShapeLogs.fetch_add(1u, std::memory_order_relaxed) < 8u && g_LogFn != nullptr) {
            char sbuf[256]{};
            std::snprintf(sbuf, sizeof(sbuf), "[STANDALONE_SHAPE] name=\"%s\" kind=%u meta=%u valid=%d", nameBuf, static_cast<unsigned>(info.shapeKind), static_cast<unsigned>(info.shapeMeta), ds.validStates ? 1 : 0);
            g_LogFn(sbuf);
        }
    } else if (isSolidEmitter || isSolidGround) {
        info.voxelClass = 1u;
        info.matIdTop   = resolveMat64(0);
        info.matIdSide  = resolveMat64(2);
    } else if (
        !has("wildflowers") &&
        (has("flower") || has("dandelion") || has("poppy") || has("orchid") || has("allium") ||
         has("bluet") || has("tulip") || has("daisy") || has("cornflower") || has("wither_rose") ||
         has("lily_of_the_valley") || has("torchflower") || has("pitcher_plant") || has("eyeblossom") ||
         has("sunflower") || has("lilac") || has("rose_bush") || has("peony"))
    ) {
        info.voxelClass = 6u;
        info.shapeKind  = 2u; // Flowers / Stems (uBase = 4.0)
        info.shapeMeta  = (has("sunflower") || has("lilac") || has("rose_bush") || has("peony") || has("pitcher_plant")) ? 1u : 0u;
        const char* shortName = (std::strncmp(nameBuf, "minecraft:", 10) == 0) ? (nameBuf + 10) : nameBuf;
        DecodedBlockStates fds{};
        if (info.shapeMeta != 0u) TryReadBlockStatesSafe(blkPtr, fds);
        std::string fKey(shortName);
        if (info.shapeMeta != 0u) fKey += fds.upperBlock ? "_top" : "_bottom";
        uint32_t fMask = dxr::CutoutAlphaAtlas::Instance().LookupMaskId(fKey);
        if (fMask == 0u) fMask = dxr::CutoutAlphaAtlas::Instance().LookupMaskId(shortName);
        info.cutoutMaskId = static_cast<uint16_t>(fMask);
        const uint8_t m = resolveMat64(0);
        info.matIdTop   = (m != 0u && m != 8u) ? m : 1u;
        info.matIdSide  = info.matIdTop;
    } else if (
        has("crop") || has("wheat") || has("carrots") || has("potatoes") || has("beetroot") ||
        has("sapling") || has("cane") || has("reeds") || has("sugar_cane") || has("nether_wart")
    ) {
        info.voxelClass = 6u;
        info.shapeKind  = 3u; // Crops / Saplings / Reeds
        info.shapeMeta  = 1u;
        const char* shortName = (std::strncmp(nameBuf, "minecraft:", 10) == 0) ? (nameBuf + 10) : nameBuf;
        DecodedBlockStates cds{};
        TryReadBlockStatesSafe(blkPtr, cds);
        uint32_t cMask = dxr::CutoutAlphaAtlas::Instance().LookupMaskId(std::string(shortName) + "_stage_" + std::to_string(cds.growth));
        if (cMask == 0u) cMask = dxr::CutoutAlphaAtlas::Instance().LookupMaskId(shortName);
        info.cutoutMaskId = static_cast<uint16_t>(cMask);
        const uint8_t m = resolveMat64(0);
        info.matIdTop   = (m != 0u && m != 8u) ? m : 1u;
        info.matIdSide  = info.matIdTop;
    } else if (
        has("short_grass") || has("tall_grass") || has("tallgrass") || has("fern") ||
        has("double_plant") || has("dead_bush") || has("sweet_berry_bush") || has("firefly_bush") ||
        has("bush") || has("sprouts") || has("roots") || has("seagrass")
    ) {
        info.voxelClass = 6u;
        info.shapeKind  = 1u; // Grass / Ferns / Bushes / Legacy double_plant
        info.shapeMeta  = (has("double_plant") || has("tall_grass") || has("tallgrass") || has("large_fern") || has("sweet_berry_bush") || has("firefly_bush")) ? 1u : 0u;
        const char* shortName = (std::strncmp(nameBuf, "minecraft:", 10) == 0) ? (nameBuf + 10) : nameBuf;
        std::string floraKey(shortName);
        DecodedBlockStates gds{};
        if (info.shapeMeta != 0u) TryReadBlockStatesSafe(blkPtr, gds);
        if (has("double_plant")) {
            static constexpr const char* kDoublePlantNames[6] = {
                "tall_grass", "large_fern", "sunflower", "lilac", "rose_bush", "peony"
            };
            floraKey = kDoublePlantNames[gds.doublePlantKind < 6u ? gds.doublePlantKind : 0u];
            if (gds.doublePlantKind >= 2u) info.shapeKind = 2u;
        }
        uint32_t gMask = (info.shapeMeta != 0u)
            ? dxr::CutoutAlphaAtlas::Instance().LookupMaskId(floraKey + (gds.upperBlock ? "_top" : "_bottom"))
            : 0u;
        if (gMask == 0u) gMask = dxr::CutoutAlphaAtlas::Instance().LookupMaskId(floraKey);
        info.cutoutMaskId = static_cast<uint16_t>(gMask);
        const uint8_t m = resolveMat64(0);
        info.matIdTop   = (m != 0u && m != 8u) ? m : 1u;
        info.matIdSide  = info.matIdTop;
    } else if (isNonOccludingOrThin) {
        info.voxelClass = 0u;
        info.matIdTop   = 0u;
        info.matIdSide  = 0u;
    } else if (isTrueFoliageCutout) {
        const char* shortName = (std::strncmp(nameBuf, "minecraft:", 10) == 0) ? (nameBuf + 10) : nameBuf;
        info.voxelClass   = 2u;
        info.cutoutMaskId = static_cast<uint16_t>(dxr::CutoutAlphaAtlas::Instance().LookupMaskId(shortName));
        info.matIdTop     = resolveMat64(0);
        info.matIdSide    = info.matIdTop;
    } else if (isOpaqueFull || isFull || has("double_") || has("stone") || has("dirt") || has("sand") || has("log") ||
               has("planks") || has("ore") || has("brick") || has("deepslate") || has("netherrack") ||
               has("obsidian") || has("wood") || has("terracotta") || has("concrete") || has("wool") ||
               has("ice") || has("snow") || has("clay") || has("gravel") || has("bedrock") ||
               has("copper") || has("quartz") || has("prismarine") || has("blackstone") || has("basalt") ||
               has("tuff") || has("calcite") || has("diorite") || has("granite") || has("andesite") ||
               has("purpur") || has("amethyst") || has("iron_block") || has("gold_block") || has("diamond_block") ||
               has("emerald_block") || has("lapis_block") || has("netherite") || has("end_stone") ||
               has("barrel") || has("bookshelf") || has("chest") || has("shulker_box") ||
               has("furnace") || has("smoker") ||
               has("dispenser") || has("dropper") || has("observer") || has("piston") || has("crafter")) {
        info.voxelClass = 1u;
        info.matIdTop   = resolveMat64(0);
        info.matIdSide  = resolveMat64(2);
    } else {
        info.voxelClass = 0u;
        info.matIdTop   = 0u;
        info.matIdSide  = 0u;
    }

    const bool isUnlitRedstoneTorch = has("unlit_redstone_torch");
    bool isExtinguishedCampfire = false;
    if (has("campfire")) {
        DecodedBlockStates cds{};
        if (TryReadBlockStatesSafe(blkPtr, cds) && cds.extinguished) isExtinguishedCampfire = true;
    }
    const bool isCopperBulb = has("copper_bulb");
    bool isLitCopperBulb = false;
    if (isCopperBulb) {
        DecodedBlockStates bulbStates{};
        if (TryReadBlockStatesSafe(blkPtr, bulbStates)) {
            isLitCopperBulb = bulbStates.litBit;
        } else {
            isLitCopperBulb = (lightEmission > 0u);
        }
    }
    const bool isFireBlk = (typeName == "minecraft:fire") || (typeName == "minecraft:soul_fire");
    const bool isKnownEmitter =
        isFireBlk || (!isUnlitRedstoneTorch && has("torch")) || has("lantern") || has("glowstone") ||
        has("sea_lantern") || has("lava") || has("magma") || has("shroomlight") ||
        has("froglight") || (!isExtinguishedCampfire && has("campfire")) || has("soul_fire") || has("beacon") ||
        has("end_rod") || has("portal") || has("crying_obsidian") || has("lit_redstone_lamp") ||
        has("candle") || has("jack_o_lantern") || has("lit_pumpkin") || has("conduit") ||
        has("brewing_stand") || has("ender_chest") || has("dragon_egg") || has("enchanting_table") || has("amethyst_cluster") || has("end_portal_frame") || has("with_berries") ||
        has("respawn_anchor") || has("sea_pickle") || has("glow_lichen") ||
        has("with_berries") || has("glow_berries") || has("lit_furnace") || has("lit_smoker") ||
        has("lit_blast_furnace") || has("creaking_heart") || has("eyeblossom") || has("firefly_bush") || isLitCopperBulb ||
        has("powered_repeater") || has("powered_comparator") || has("redstone_block") ||
        has("lit_redstone_ore") || has("lit_deepslate_redstone_ore");

    if (isKnownEmitter) {
        static std::atomic<uint32_t> s_EmitLogCount{ 0u };
        if (s_EmitLogCount.fetch_add(1u, std::memory_order_relaxed) < 5u && g_LogFn != nullptr) {
            char ebuf[320]{};
            std::snprintf(ebuf, sizeof(ebuf), "[STANDALONE_EMIT] name=\"%s\" rawEmit=%u vcls=%u", nameBuf, static_cast<unsigned>(lightEmission), static_cast<unsigned>(info.voxelClass));
            g_LogFn(ebuf);
        }
        const uint8_t effEmit = (lightEmission > 0u) ? lightEmission : 15u;
        const bool isSolidOrLiq = (info.voxelClass == 1u || info.voxelClass == 3u);
        const RevoxEmitterSpec spec = LookupRevoxEmitter(typeName, effEmit, isSolidOrLiq);
        info.isEmissive  = 1u;
        info.isSmallEmit = spec.smallEmitter ? 1u : 0u;
        const bool isBeaconBeamSrc = has("beacon");
        auto srgbToLin = [](float c) noexcept {
            const float cl = std::clamp(c, 0.0f, 1.0f);
            return std::pow(cl, 2.2f);
        };
        // w39: Exact StandaloneEntry.cpp Revox radiance, radius, and CONTRACT.md bit-31 solid-emitter packing.
        const float bNorm = std::clamp(spec.brightness / 22.0f, 0.15f, 1.35f);
        const float scale = 14.5f * bNorm * bNorm;
        info.radiance[0] = srgbToLin(spec.srgb[0]) * scale;
        info.radiance[1] = srgbToLin(spec.srgb[1]) * scale;
        info.radiance[2] = srgbToLin(spec.srgb[2]) * scale;
        info.radius      = 5.5f + 14.0f * std::clamp(spec.brightness / 24.0f, 0.20f, 1.25f);
        uint32_t group = 0u; // 0=Torch/Lantern/Glowstone/Lamp, 1=Sea/Frog/Beacon, 2=Soul, 3=Lava/Magma, 4=Redstone, 5=Subtle/Misc
        if (has("soul_")) {
            group = 2u;
        } else if (has("lava") || has("magma")) {
            group = 3u;
        } else if ((has("redstone") && !has("redstone_lamp")) || has("powered_repeater") || has("powered_comparator")) {
            group = 4u;
        } else if (has("sea_lantern") || has("froglight") || has("beacon") || has("conduit") || has("end_rod") || has("sea_pickle")) {
            group = 1u;
        } else if (has("portal") || has("crying_obsidian") || has("respawn_anchor")) {
            group = 1u; // w42: Bucket-0 1.0x deterministic portal light
        } else if (has("glow_lichen") || has("firefly_bush") || has("eyeblossom")) {
            group = 5u;
        }
        const bool solidClearance = (!spec.smallEmitter) && (isSolidOrLiq || has("ender_chest"));
        info.blockTypeId =
            (solidClearance ? 0x80000000u : 0u) |
            (isBeaconBeamSrc ? 0x08000000u : 0u) |
            ((group & 7u) << 24u);
    }

    auto classifyIpbr = [&]() noexcept -> uint8_t {         if (isWaterBlk) return 2u; if ((has("end_portal") && !has("end_portal_frame")) || has("end_gateway")) return 56u; if (has("portal")) return 4u; if (has("tinted_glass")) return 52u; if (has("slime") || has("honey_block")) return 53u; if (has("glass") || has("ice")) return 3u; if (has("frog_spawn") || ((isTrueFoliageCutout || has("leaves") || has("azalea") || has("fern") || has("flower") || has("sapling") || has("kelp") || has("seagrass") || has("moss_carpet")) && !has("with_berries") && !has("glow_berries"))) return 1u;         if (has("rail")) return 29u;         if (has("iron_ore")) return 40u; if (has("nether_gold_ore")) return 48u; if (has("gold_ore")) return 41u;         if (has("copper_ore")) return 42u; if (has("redstone_ore")) return 43u; if (has("lapis_ore")) return 44u;         if (has("emerald_ore")) return 45u; if (has("diamond_ore")) return 46u; if (has("quartz_ore")) return 47u;         if (has("gilded_blackstone")) return 49u; if (has("ancient_debris")) return 50u;         if (has("redstone_block")) return 33u; if (has("lapis_block")) return 34u; if (has("emerald_block")) return 35u;         if (has("amethyst_cluster") || has("amethyst_bud")) return 36u; if (has("glow_lichen")) return 37u;         if (has("enchanting_table") || has("sculk")) return 11u; if (has("dragon_egg")) return 59u; if (has("chorus_flower")) return 12u;         if (has("end_portal_frame") || has("ender_chest") || has("firefly_bush") || has("eyeblossom")) return 13u;         if (has("candle")) return 14u; if (has("crying_obsidian") || has("respawn_anchor")) return 15u;         if (has("brewing_stand")) return 26u; if (has("magma") || has("lava_cauldron") || has("with_berries") || has("glow_berries")) return 16u;         if (has("redstone_torch") || has("powered_repeater") || has("powered_comparator")) return 17u;         if (has("lit_furnace") || has("lit_blast_furnace") || has("lit_smoker") || has("end_rod")) return 18u;         if (isExtinguishedCampfire) return 38u; if (typeName == "minecraft:soul_fire") return 58u; if (typeName == "minecraft:fire") return 57u; if (has("soul_torch") || has("soul_lantern") || has("soul_campfire")) return 19u;         if (has("torch") || has("campfire") || has("jack_o_lantern") || has("lit_pumpkin")) return 20u;         if (has("sea_lantern") || has("conduit") || has("sea_pickle")) return 24u;         if (isCopperBulb) { if (!isLitCopperBulb) return 30u; return (has("weathered_copper_bulb") || has("oxidized_copper_bulb")) ? 54u : 55u; }         if (has("lantern") || has("ochre_froglight") || has("creaking_heart")) return 21u;         if (has("glowstone") || has("redstone_lamp") || has("shroomlight")) return 22u;         if (has("verdant_froglight") || has("pearlescent_froglight")) return 23u; if (has("lava") || has("beacon")) return 25u;         if (has("grate") || has("mob_spawner") || has("trial_spawner") || has("vault")) return 28u;         if (has("iron_block") || has("gold_block") || has("netherite") || has("copper") || has("lightning_rod") || has("raw_iron") || has("raw_gold") || has("anvil") || has("cauldron") || has("hopper") || has("chain") || has("_bars") || has("iron_door") || has("iron_trapdoor") || has("pressure_plate") || has("rail") || has("bell") || has("lodestone") || has("heavy_core") || has("smithing_table") || has("blast_furnace")) return 30u;         if (has("diamond_block") || has("quartz") || has("prismarine") || has("amethyst_block") || has("budding_amethyst")) return 31u;         if (has("polished_") || has("smooth_stone") || has("chiseled_") || has("deepslate_brick") || has("deepslate_tile") || has("reinforced_deepslate") || has("blackstone") || has("smooth_basalt") || has("tuff_brick") || has("obsidian") || has("purpur") || has("glazed_terracotta") || has("stone_block_slab")) return 32u;         if (has("planks") || has("_log") || has("_wood") || has("wooden_") || has("barrel") || has("bookshelf") || has("crafting_table") || has("lectern") || has("composter") || has("note_block") || has("jukebox") || has("chest") || has("oak_") || has("spruce_") || has("birch_") || has("jungle_") || has("acacia_") || has("mangrove_") || has("cherry_") || has("bamboo_") || has("crimson_") || has("warped_")) return 38u;         if (has("grass_block")) return 60u;         if (has("wool") || has("carpet") || has("concrete") || has("terracotta") || has("hardened_clay") || has("dirt") || has("podzol") || has("mycelium") || has("_path") || has("farmland") || has("mud") || has("moss_block") || has("sand") || has("gravel") || has("clay") || has("snow") || has("hay_block") || has("sponge") || has("netherrack") || has("end_stone")) return 39u;         if (has("banner")) return 0u;         if (has("grass")) return 1u;         return (info.voxelClass != 0u) ? 51u : 0u;     };     info.ipbrClass = classifyIpbr();
    // Query active resource-pack RGB24 once per unique Block* so DXR TLAS GI bounces & reflections match custom packs 1:1!
    if (info.voxelClass != 0u && info.voxelClass != 3u && info.voxelClass != 5u &&
        hostV2 != nullptr && hostV2->QueryBlockVisualByName != nullptr && nameLen > 0u) {
        BedrockHostBlockVisualV2 packVis{};
        if (hostV2->QueryBlockVisualByName(nameBuf, &packVis) != 0 && packVis.valid != 0u) {
            info.packTopRgb24  = packVis.topRgb24;
            info.packSideRgb24 = packVis.sideRgb24 ? packVis.sideRgb24 : packVis.topRgb24;
            info.packTintMode  = packVis.tintMode;
        }
    }
    if (has("egg")) {
        static std::atomic<uint32_t> sEggDiag{ 0u };
        if (sEggDiag.fetch_add(1u, std::memory_order_relaxed) < 4u && g_LogFn != nullptr) {
            char egb[256]{};
            std::snprintf(egb, sizeof(egb), "[EGG_DIAG] name=\"%s\" ipbr=%u vcls=%u emit=%u", nameBuf, static_cast<unsigned>(info.ipbrClass), static_cast<unsigned>(info.voxelClass), static_cast<unsigned>(info.isEmissive));
            g_LogFn(egb);
        }
    }     if (g_BlockCache.size() > 8192u) {
        g_BlockCache.clear();
    }
    g_BlockCache.emplace(blkPtr, info);
    return info;
}

bool TryCallGetExistingChunkRaw(void* chunkSrc, std::shared_ptr<void>* outPtr, int32_t cx, int32_t cz, uint32_t vidx) noexcept {
    if (chunkSrc == nullptr || outPtr == nullptr) return false;
    ::VibrantPtBeginSehProbe();
    bool ok = false;
    __try {
        void* const* vtbl = *reinterpret_cast<void* const* const*>(chunkSrc);
        if (vtbl != nullptr) {
            auto fn = reinterpret_cast<FnGetExistingChunk>(vtbl[vidx]);
            if (fn != nullptr) {
                const int32_t cp[2]{ cx, cz };
                fn(chunkSrc, outPtr, cp);
                ok = true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    ::VibrantPtEndSehProbe();
    return ok;
}

std::shared_ptr<void> SafeGetExistingChunk(void* chunkSrc, int32_t cx, int32_t cz, uint32_t vidx) noexcept {
    std::shared_ptr<void> out;
    if (!TryCallGetExistingChunkRaw(chunkSrc, &out, cx, cz, vidx)) {
        out.reset();
    }
    return out;
}

const void* ResolveSubChunkStorage(
    const void*               lcPtr,
    int32_t                   cy,
    const BedrockStructOffsets& st,
    int32_t&                  outMinY,
    uint32_t                  layer = 0u
) noexcept {
    if (lcPtr == nullptr || layer > 1u) return nullptr;
    __try {
        const auto* lc   = static_cast<const uint8_t*>(lcPtr);
        const int32_t minY = *reinterpret_cast<const int32_t*>(lc + st.lcMin + 4u);
        const int32_t maxY = *reinterpret_cast<const int32_t*>(lc + st.lcMax + 4u);
        if (minY < -128 || maxY > 512 || maxY <= minY) return nullptr;
        outMinY = minY;

        const int32_t worldY = cy * 16;
        if (worldY < minY || worldY >= maxY) return nullptr;
        const int32_t subIdx = (worldY - minY) >> 4;
        if (subIdx < 0) return nullptr;

        const auto* begin = *reinterpret_cast<const uint8_t* const*>(lc + st.lcSubChunks);
        const auto* end   = *reinterpret_cast<const uint8_t* const*>(lc + st.lcSubChunks + 8u);
        if (begin == nullptr || end <= begin) return nullptr;
        const size_t count = static_cast<size_t>(end - begin) / st.lcSubChunkSize;
        if (static_cast<size_t>(subIdx) >= count) return nullptr;

        const uint8_t* sc = begin + static_cast<size_t>(subIdx) * st.lcSubChunkSize;
        const void* readPtr = *reinterpret_cast<const void* const*>(sc + st.scBlocksReadPtr + static_cast<size_t>(layer) * 8u);
        if (readPtr == nullptr && st.scBlocksReadPtr >= 16u) {
            // w53: Fallback to SubChunk::mBlocks[layer] (unique_ptr at scBlocksReadPtr - 0x10) if mBlocksReadPtr not yet mirrored
            readPtr = *reinterpret_cast<const void* const*>(sc + (st.scBlocksReadPtr - 16u) + static_cast<size_t>(layer) * 8u);
        }
        return readPtr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

const void* SafeGetElement(const void* storage, uint16_t idx, uint32_t vidx) noexcept {
    if (storage == nullptr) return nullptr;
    __try {
        void* const* vtbl = *reinterpret_cast<void* const* const*>(storage);
        if (vtbl == nullptr) return nullptr;
        auto fn = reinterpret_cast<FnGetElement>(vtbl[vidx]);
        return (fn != nullptr) ? fn(storage, idx) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool BuildSubchunkMesh(
    void*                       chunkSrc,
    const SubchunkKey&          key,
    const BedrockStructOffsets& st,
    BridgeSubchunkMesh&         outMesh
) noexcept {
    std::shared_ptr<void> lcC  = SafeGetExistingChunk(chunkSrc, key.cx, key.cz, st.csGetExistingChunkVidx);
    if (!lcC) return false;

    int32_t minY = -64;
    const void* storC       = ResolveSubChunkStorage(lcC.get(), key.cy, st, minY, 0u);
    const void* storCExtra  = ResolveSubChunkStorage(lcC.get(), key.cy, st, minY, 1u);
    if (storC == nullptr && storCExtra == nullptr) return true;

    std::shared_ptr<void> lcPX = SafeGetExistingChunk(chunkSrc, key.cx + 1, key.cz, st.csGetExistingChunkVidx);
    std::shared_ptr<void> lcNX = SafeGetExistingChunk(chunkSrc, key.cx - 1, key.cz, st.csGetExistingChunkVidx);
    std::shared_ptr<void> lcPZ = SafeGetExistingChunk(chunkSrc, key.cx, key.cz + 1, st.csGetExistingChunkVidx);
    std::shared_ptr<void> lcNZ = SafeGetExistingChunk(chunkSrc, key.cx, key.cz - 1, st.csGetExistingChunkVidx);

    int32_t dummyMin = 0;
    const void* storPY = ResolveSubChunkStorage(lcC.get(),  key.cy + 1, st, dummyMin);
    const void* storNY = ResolveSubChunkStorage(lcC.get(),  key.cy - 1, st, dummyMin);
    const void* storPX = ResolveSubChunkStorage(lcPX.get(), key.cy,     st, dummyMin);
    const void* storNX = ResolveSubChunkStorage(lcNX.get(), key.cy,     st, dummyMin);
    const void* storPZ = ResolveSubChunkStorage(lcPZ.get(), key.cy,     st, dummyMin);
    const void* storNZ = ResolveSubChunkStorage(lcNZ.get(), key.cy,     st, dummyMin);

    outMesh.cx        = key.cx;
    outMesh.cy        = key.cy;
    outMesh.cz        = key.cz;
    outMesh.origin[0] = static_cast<float>(key.cx * 16);
    outMesh.origin[1] = static_cast<float>(key.cy * 16);
    outMesh.origin[2] = static_cast<float>(key.cz * 16);
    outMesh.urgent    = true;

    CachedBlockInfo grid[16][16][16]{};
    uint8_t ipbrSlice[4096]{};
    bool waterloggedGrid[16][16][16]{};
    struct PendingEmitterVoxel {
        int             x;
        int             y;
        int             z;
        CachedBlockInfo info;
    };
    std::vector<PendingEmitterVoxel> pendingEmitters;
    bool anySolid = false;

    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 0; y < 16; ++y) {
                const uint16_t idx = static_cast<uint16_t>((x << 8) | (z << 4) | y);
                const void* blk = (storC != nullptr) ? SafeGetElement(storC, idx, st.scsGetElementVidx) : nullptr;
                if (blk != nullptr) {
                    const CachedBlockInfo info = ClassifyBlockRaw(blk, st);
                    grid[x][y][z] = info;
                    ipbrSlice[(z << 8) | (y << 4) | x] = info.ipbrClass;
                    if (info.voxelClass != 0u) anySolid = true;
                    if (info.isEmissive != 0u) {
                        pendingEmitters.push_back(PendingEmitterVoxel{ x, y, z, info });
                    }
                }
                if (storCExtra != nullptr && grid[x][y][z].voxelClass != 3u) {
                    const void* blk1 = SafeGetElement(storCExtra, idx, st.scsGetElementVidx);
                    if (blk1 != nullptr && ClassifyBlockRaw(blk1, st).voxelClass == 3u) {
                        waterloggedGrid[x][y][z] = true;
                        anySolid = true;
                    }
                }
            }
        }
    }

    {
        // w54: Cache slice on CPU and only upload to 256^3 GPU texture if within strict +/-7 local window
        VoxelSlice4K& vs = g_VoxelSliceCache[key];
        std::memcpy(vs.data, ipbrSlice, 4096u);
        TrySubmitLocalVoxelSlice(key, vs.data, true);
        g_BuiltStorPtr[key] = storC;
    }

    auto sampleNeighborInfo = [&](int nx, int ny, int nz) noexcept -> CachedBlockInfo {
        if (nx >= 0 && nx < 16 && ny >= 0 && ny < 16 && nz >= 0 && nz < 16) {
            return grid[nx][ny][nz];
        }
        const void* targetStor = nullptr;
        int lx = nx, ly = ny, lz = nz;
        if (nx < 0)       { targetStor = storNX; lx = 15; }
        else if (nx >= 16){ targetStor = storPX; lx = 0; }
        else if (ny < 0)  { targetStor = storNY; ly = 15; }
        else if (ny >= 16){ targetStor = storPY; ly = 0; }
        else if (nz < 0)  { targetStor = storNZ; lz = 15; }
        else if (nz >= 16){ targetStor = storPZ; lz = 0; }
        if (targetStor == nullptr) {
            // w39j2: Treat horizontal boundary as solid ONLY when the neighbor LevelChunk is actually unloaded.
            // Loaded all-air neighbor subchunks (lc* != nullptr, stor* == nullptr) return air so chunk-border walls stay intact.
            const bool nbChunkUnloaded =
                (nx < 0 && !lcNX) || (nx >= 16 && !lcPX) ||
                (nz < 0 && !lcNZ) || (nz >= 16 && !lcPZ);
            if (nbChunkUnloaded) {
                CachedBlockInfo solidBorder{};
                solidBorder.voxelClass = 1u;
                return solidBorder;
            }
            return {};
        }
        const uint16_t idx = static_cast<uint16_t>((lx << 8) | (lz << 4) | ly);
        return ClassifyBlockRaw(SafeGetElement(targetStor, idx, st.scsGetElementVidx), st);
    };
    auto sampleNeighborClass = [&](int nx, int ny, int nz) noexcept -> uint8_t {
        return sampleNeighborInfo(nx, ny, nz).voxelClass;
    };

    static constexpr int kDirs[6][3] = {
        { 0,  1,  0 }, { 0, -1,  0 },
        { 1,  0,  0 }, {-1,  0,  0 },
        { 0,  0,  1 }, { 0,  0, -1 },
    };
    static constexpr int kStairBack[4][2] = { {1, 0}, {-1, 0}, {0, 1}, {0, -1} };

    if (pendingEmitters.size() > 1u) std::stable_partition(pendingEmitters.begin(), pendingEmitters.end(), [](const PendingEmitterVoxel& pe) noexcept { return ((pe.info.blockTypeId >> 24u) & 7u) != 3u; });
    for (const auto& pe : pendingEmitters) {
        const int x = pe.x, y = pe.y, z = pe.z;
        const CachedBlockInfo& info = pe.info;
        uint32_t packedId = info.blockTypeId;
        if ((packedId & abi::kEmitterFlagSolidCube) != 0u) {
            uint8_t openFaceMask = 0u;
            for (int d = 0; d < 6; ++d) {
                if (sampleNeighborClass(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]) != 1u) {
                    openFaceMask |= static_cast<uint8_t>(1u << d);
                }
            }
            if (openFaceMask == 0u) {
                continue; // Skip completely encased solid emitter (zero corner leaks + fewer wasted emitters)
            }
            packedId = (packedId & ~abi::kEmitterOpenFaceMaskBits) | static_cast<uint32_t>(openFaceMask & 0x3Fu);
        }
        BridgeEmissiveLight l{};
        float ox = 0.5f, oy = info.isSmallEmit ? 0.62f : 0.50f, oz = 0.5f;
        if (info.shapeKind == 8u && info.shapeMeta >= 1u && info.shapeMeta <= 4u) {
            oy = 0.76f;
            if (info.shapeMeta == 1u) ox = 0.72f;
            else if (info.shapeMeta == 2u) ox = 0.28f;
            else if (info.shapeMeta == 3u) oz = 0.72f;
            else if (info.shapeMeta == 4u) oz = 0.28f;
        } else if (info.shapeKind == 9u) {
            oy = (info.shapeMeta != 0u) ? 0.4375f : 0.3125f;
        }
        l.position[0] = outMesh.origin[0] + static_cast<float>(x) + ox;
        l.position[1] = outMesh.origin[1] + static_cast<float>(y) + oy;
        l.position[2] = outMesh.origin[2] + static_cast<float>(z) + oz;
        l.radius      = info.radius;
        l.radiance[0] = info.radiance[0];
        l.radiance[1] = info.radiance[1];
        l.radiance[2] = info.radiance[2];
        l.blockTypeId = packedId;
        outMesh.emissiveLights.push_back(l);
    }
    if (!anySolid && outMesh.emissiveLights.empty()) {
        return true; // Empty subchunk (still valid, clears stale mesh if any)
    }

    // Read real 3D biomes across the 4x4 biome quarts once per subchunk for live pack+biome-tinted TLAS GI bounce!
    LiveBiomePalette subBiomeQuarts[16]{};
    TryReadChunk3dBiomeQuartsSafe(lcC.get(), st, key.cy * 16 + 8, subBiomeQuarts);

    auto resolveDoorBoundsMeta = [&](int x, int y, int z, uint8_t rawMeta) noexcept -> uint8_t {
        const bool isUpper = (rawMeta & 16u) != 0u;
        const CachedBlockInfo comp = sampleNeighborInfo(x, isUpper ? (y - 1) : (y + 1), z);
        const bool hasComp = (comp.shapeKind == 21u) && (comp.voxelClass == 4u || comp.voxelClass == 7u);
        // Lower half carries authoritative dir + open_bit; upper half carries door_hinge_bit (combine safely).
        const uint8_t lowerMeta = isUpper ? (hasComp ? comp.shapeMeta : rawMeta) : rawMeta;
        const uint8_t upperMeta = isUpper ? rawMeta : (hasComp ? comp.shapeMeta : rawMeta);
        uint8_t cw = static_cast<uint8_t>(lowerMeta & 3u);
        const bool open  = (lowerMeta & 4u) != 0u;
        const bool hinge = ((lowerMeta | upperMeta) & 8u) != 0u;
        if (open) {
            cw = static_cast<uint8_t>((cw + (hinge ? 3u : 1u)) & 3u);
        }
        static constexpr uint8_t kCwToBounds[4] = { 0u, 2u, 1u, 3u };
        return static_cast<uint8_t>(8u | kCwToBounds[cw]);
    };

    for (int x = 0; x < 16; ++x) {
        for (int y = 0; y < 16; ++y) {
            for (int z = 0; z < 16; ++z) {
                const CachedBlockInfo& c = grid[x][y][z];
                if (c.voxelClass == 0u) continue;
                const LiveBiomePalette& bPal = subBiomeQuarts[((z >> 2) * 4) + (x >> 2)];
                const float packTopPref  = (c.voxelClass != 3u && c.voxelClass != 5u) ? EncodePackRgb15UvPrefix(c.packTopRgb24, c.packTintMode, bPal) : 0.0f;
                const float packSidePref = (c.voxelClass != 3u && c.voxelClass != 5u)
                    ? EncodePackRgb15UvPrefix(c.packSideRgb24, (c.packTintMode == 1u) ? 0u : c.packTintMode, bPal)
                    : 0.0f;
                const size_t opqStart = outMesh.opaqueVerts.size();
                const size_t cutStart = outMesh.cutoutVerts.size();
                auto tagBlockVerts = [&]() noexcept {
                    if (outMesh.opaqueVerts.size() > opqStart) TagVertsPackRgb(outMesh.opaqueVerts, opqStart, packTopPref, packSidePref);
                    if (outMesh.cutoutVerts.size() > cutStart) TagVertsPackRgb(outMesh.cutoutVerts, cutStart, packTopPref, packSidePref);
                };
                if (c.voxelClass == 7u) {
                    if (c.shapeKind == 3u) {
                        // w66c/w76: Full-cube copper grate (Band 4: 6144+id, fallback 12.0 lattice; isolated from doors/trapdoors!)
                        const float gBase = (c.cutoutMaskId > 0u) ? (6144.0f + static_cast<float>(c.cutoutMaskId)) : 12.0f;
                        const size_t s = outMesh.cutoutVerts.size();
                        EmitSubBox(outMesh.cutoutVerts, outMesh.cutoutIdx, x, y, z, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                        for (size_t i = 0u; i < 24u && (s + i) < outMesh.cutoutVerts.size(); ++i) {
                            auto& vert = outMesh.cutoutVerts[s + i];
                            const float lx = std::clamp(vert.position[0] - static_cast<float>(x), 0.004f, 0.996f);
                            const float ly = std::clamp(vert.position[1] - static_cast<float>(y), 0.004f, 0.996f);
                            const float lz = std::clamp(vert.position[2] - static_cast<float>(z), 0.004f, 0.996f);
                            if (i < 8u)       { vert.uv[0] = gBase + lx; vert.uv[1] = lz; }
                            else if (i < 16u) { vert.uv[0] = gBase + lz; vert.uv[1] = ly; }
                            else              { vert.uv[0] = gBase + lx; vert.uv[1] = ly; }
                        }
                    } else {
                        const uint8_t panelMeta = (c.shapeKind == 21u) ? resolveDoorBoundsMeta(x, y, z, c.shapeMeta) : c.shapeMeta;
                        const float uBase = (c.cutoutMaskId > 0u)
                            ? (4096.0f + static_cast<float>(c.cutoutMaskId))
                            : 10.0f;
                        EmitOrientedTrapdoorCutout(outMesh.cutoutVerts, outMesh.cutoutIdx, x, y, z, panelMeta, c.matIdTop, c.matIdSide, uBase);
                    }
                    tagBlockVerts();
                    if (waterloggedGrid[x][y][z]) {
                        for (int d = 0; d < 6; ++d) {
                            const CachedBlockInfo nbI = sampleNeighborInfo(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]);
                            if (nbI.voxelClass == 0u) EmitCubeFace(outMesh.waterVerts, outMesh.waterIdx, x, y, z, d, 2u);
                        }
                    }
                    continue;
                }
                if (c.voxelClass == 6u) {
                    const float uBase = (c.cutoutMaskId > 0u)
                        ? (100.0f + static_cast<float>(c.cutoutMaskId))
                        : 2.0f;
                    const float fHeight = (c.cutoutMaskId > 0u) ? 1.0f : ((c.shapeMeta != 0u) ? 0.95f : 0.65f);
                    const uint8_t fMat = (c.matIdSide != 0u) ? c.matIdSide : 1u;
                    EmitCrossQuadFlora(outMesh.cutoutVerts, outMesh.cutoutIdx, x, y, z, fHeight, fMat, uBase);
                    tagBlockVerts();
                    if (waterloggedGrid[x][y][z]) {
                        for (int d = 0; d < 6; ++d) {
                            const CachedBlockInfo nbI = sampleNeighborInfo(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]);
                            if (nbI.voxelClass == 0u) EmitCubeFace(outMesh.waterVerts, outMesh.waterIdx, x, y, z, d, 2u);
                        }
                    }
                    continue;
                }
                if (c.voxelClass == 4u) {
                    uint8_t cullMask = 0u;
                    for (int d = 0; d < 6; ++d) {
                        const uint8_t nb = sampleNeighborClass(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]);
                        if (nb == 1u) cullMask |= static_cast<uint8_t>(1u << d);
                        if (waterloggedGrid[x][y][z] && nb == 0u) {
                            EmitCubeFace(outMesh.waterVerts, outMesh.waterIdx, x, y, z, d, 2u);
                        }
                    }
                    if (c.shapeKind == 2u) {
                        const bool top = (c.shapeMeta & 1u) != 0u;
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z,
                            0.0f, top ? 0.5f : 0.0f, 0.0f, 1.0f, top ? 1.0f : 0.5f, 1.0f,
                            c.matIdTop, c.matIdSide, cullMask);
                    } else if (c.shapeKind == 1u) {
                        const int  wdir     = static_cast<int>(c.shapeMeta & 3u);
                        const bool upsideDn = (c.shapeMeta & 4u) != 0u;
                        const float by0 = upsideDn ? 0.5f : 0.0f;
                        const float by1 = upsideDn ? 1.0f : 0.5f;
                        const float sy0 = upsideDn ? 0.0f : 0.5f;
                        const float sy1 = upsideDn ? 0.5f : 1.0f;
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z,
                            0.0f, by0, 0.0f, 1.0f, by1, 1.0f, c.matIdTop, c.matIdSide, cullMask);

                        float sx0 = (wdir == 0) ? 0.5f : 0.0f;
                        float sx1 = (wdir == 1) ? 0.5f : 1.0f;
                        float sz0 = (wdir == 2) ? 0.5f : 0.0f;
                        float sz1 = (wdir == 3) ? 0.5f : 1.0f;

                        auto isMatchingStair = [&](int qx, int qy, int qz, int dir, bool ud) noexcept {
                            const CachedBlockInfo ni = sampleNeighborInfo(qx, qy, qz);
                            return (ni.voxelClass == 4u && ni.shapeKind == 1u &&
                                    static_cast<int>(ni.shapeMeta & 3u) == dir &&
                                    ((ni.shapeMeta & 4u) != 0u) == ud);
                        };
                        const int bdx = kStairBack[wdir][0], bdz = kStairBack[wdir][1];
                        const CachedBlockInfo backNb = sampleNeighborInfo(x + bdx, y, z + bdz);
                        bool didOuter = false;
                        if (backNb.voxelClass == 4u && backNb.shapeKind == 1u && (((backNb.shapeMeta & 4u) != 0u) == upsideDn)) {
                            const int nw = static_cast<int>(backNb.shapeMeta & 3u);
                            if ((nw >> 1) != (wdir >> 1)) {
                                const int sdx = -kStairBack[nw][0], sdz = -kStairBack[nw][1];
                                if (!isMatchingStair(x + sdx, y, z + sdz, wdir, upsideDn)) {
                                    if (nw == 0) sx0 = 0.5f;
                                    else if (nw == 1) sx1 = 0.5f;
                                    else if (nw == 2) sz0 = 0.5f;
                                    else sz1 = 0.5f;
                                    didOuter = true;
                                }
                            }
                        }
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z,
                            sx0, sy0, sz0, sx1, sy1, sz1, c.matIdTop, c.matIdSide, cullMask);

                        if (!didOuter) {
                            const CachedBlockInfo frontNb = sampleNeighborInfo(x - bdx, y, z - bdz);
                            if (frontNb.voxelClass == 4u && frontNb.shapeKind == 1u && (((frontNb.shapeMeta & 4u) != 0u) == upsideDn)) {
                                const int nw = static_cast<int>(frontNb.shapeMeta & 3u);
                                if ((nw >> 1) != (wdir >> 1)) {
                                    const int sdx = kStairBack[nw][0], sdz = kStairBack[nw][1];
                                    if (!isMatchingStair(x + sdx, y, z + sdz, wdir, upsideDn)) {
                                        float ix0 = (wdir == 0) ? 0.0f : ((wdir == 1) ? 0.5f : ((nw == 0) ? 0.5f : 0.0f));
                                        float ix1 = (wdir == 0) ? 0.5f : ((wdir == 1) ? 1.0f : ((nw == 1) ? 0.5f : 1.0f));
                                        float iz0 = (wdir == 2) ? 0.0f : ((wdir == 3) ? 0.5f : ((nw == 2) ? 0.5f : 0.0f));
                                        float iz1 = (wdir == 2) ? 0.5f : ((wdir == 3) ? 1.0f : ((nw == 3) ? 0.5f : 1.0f));
                                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z,
                                            ix0, sy0, iz0, ix1, sy1, iz1, c.matIdTop, c.matIdSide, cullMask);
                                    }
                                }
                            }
                        }
                    } else if (c.shapeKind == 3u) {
                        // w39d: Exact Stone Wall posts (0.26..0.74) + neighbor-connected arms (0.325..0.675)
                        auto wallConn = [&](int qx, int qy, int qz) noexcept {
                            const CachedBlockInfo ni = sampleNeighborInfo(qx, qy, qz);
                            return (ni.voxelClass == 1u) || (ni.voxelClass == 4u && (ni.shapeKind == 3u || ni.shapeKind == 4u || ni.shapeKind == 5u));
                        };
                        const bool cPX = wallConn(x + 1, y, z), cNX = wallConn(x - 1, y, z);
                        const bool cPZ = wallConn(x, y, z + 1), cNZ = wallConn(x, y, z - 1);
                        const bool straightX = (cPX && cNX && !cPZ && !cNZ);
                        const bool straightZ = (cPZ && cNZ && !cPX && !cNX);
                        const bool hasPost = ((c.shapeMeta & 1u) != 0u) || (!straightX && !straightZ);
                        if (!hasPost && straightX) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.325f, 1.0f, 0.865f, 0.675f, c.matIdTop, c.matIdSide, cullMask);
                        } else if (!hasPost && straightZ) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.325f, 0.0f, 0.0f, 0.675f, 0.865f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                        } else {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.26f, 0.0f, 0.26f, 0.74f, 0.99f, 0.74f, c.matIdTop, c.matIdSide, cullMask);
                            if (cPX) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.74f, 0.0f, 0.325f, 1.0f, 0.865f, 0.675f, c.matIdTop, c.matIdSide, cullMask);
                            if (cNX) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.325f, 0.26f, 0.865f, 0.675f, c.matIdTop, c.matIdSide, cullMask);
                            if (cPZ) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.325f, 0.0f, 0.74f, 0.675f, 0.865f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                            if (cNZ) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.325f, 0.0f, 0.0f, 0.675f, 0.865f, 0.26f, c.matIdTop, c.matIdSide, cullMask);
                        }
                    } else if (c.shapeKind == 4u) {
                        // Wooden fence post + dual horizontal rails
                        auto fenConn = [&](int qx, int qy, int qz) noexcept {
                            const CachedBlockInfo ni = sampleNeighborInfo(qx, qy, qz);
                            return (ni.voxelClass == 1u) || (ni.voxelClass == 4u && (ni.shapeKind == 4u || ni.shapeKind == 3u));
                        };
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.375f, 0.0f, 0.375f, 0.625f, 1.0f, 0.625f, c.matIdTop, c.matIdSide, cullMask);
                        if (fenConn(x + 1, y, z)) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.625f, 0.375f, 0.4375f, 1.0f, 0.5625f, 0.5625f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.625f, 0.750f, 0.4375f, 1.0f, 0.9375f, 0.5625f, c.matIdTop, c.matIdSide, cullMask);
                        }
                        if (fenConn(x - 1, y, z)) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.375f, 0.4375f, 0.375f, 0.5625f, 0.5625f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.750f, 0.4375f, 0.375f, 0.9375f, 0.5625f, c.matIdTop, c.matIdSide, cullMask);
                        }
                        if (fenConn(x, y, z + 1)) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.375f, 0.625f, 0.5625f, 0.5625f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.750f, 0.625f, 0.5625f, 0.9375f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                        }
                        if (fenConn(x, y, z - 1)) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.375f, 0.0f, 0.5625f, 0.5625f, 0.375f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.750f, 0.0f, 0.5625f, 0.9375f, 0.375f, c.matIdTop, c.matIdSide, cullMask);
                        }
                    } else if (c.shapeKind == 5u) {
                        // Open iron/copper bars (slender posts + thin rails matching StandaloneEntry.cpp)
                        auto barConn = [&](int qx, int qy, int qz) noexcept {
                            const CachedBlockInfo ni = sampleNeighborInfo(qx, qy, qz);
                            return (ni.voxelClass == 1u) || (ni.voxelClass == 4u && (ni.shapeKind == 5u || ni.shapeKind == 3u));
                        };
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.453125f, 0.0f, 0.453125f, 0.546875f, 1.0f, 0.546875f, c.matIdTop, c.matIdSide, cullMask);
                        if (barConn(x + 1, y, z)) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.78125f, 0.0f, 0.453125f, 0.875f, 1.0f, 0.546875f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.546875f, 0.0f, 0.453125f, 1.0f, 0.09375f, 0.546875f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.546875f, 0.90625f, 0.453125f, 1.0f, 1.0f, 0.546875f, c.matIdTop, c.matIdSide, cullMask);
                        }
                        if (barConn(x - 1, y, z)) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.125f, 0.0f, 0.453125f, 0.21875f, 1.0f, 0.546875f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.453125f, 0.453125f, 0.09375f, 0.546875f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.90625f, 0.453125f, 0.453125f, 1.0f, 0.546875f, c.matIdTop, c.matIdSide, cullMask);
                        }
                        if (barConn(x, y, z + 1)) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.453125f, 0.0f, 0.78125f, 0.546875f, 1.0f, 0.875f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.453125f, 0.0f, 0.546875f, 0.546875f, 0.09375f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.453125f, 0.90625f, 0.546875f, 0.546875f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                        }
                        if (barConn(x, y, z - 1)) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.453125f, 0.0f, 0.125f, 0.546875f, 1.0f, 0.21875f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.453125f, 0.0f, 0.0f, 0.546875f, 0.09375f, 0.453125f, c.matIdTop, c.matIdSide, cullMask);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.453125f, 0.90625f, 0.0f, 0.546875f, 1.0f, 0.453125f, c.matIdTop, c.matIdSide, cullMask);
                        }
                    } else if (c.shapeKind == 6u) {
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.40625f, 0.0f, 0.40625f, 0.59375f, 1.0f, 0.59375f, c.matIdTop, c.matIdSide, cullMask);
                    } else if (c.shapeKind == 7u) {
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 0.125f, 1.0f, 0.125f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.875f, 0.0f, 0.0f, 1.0f, 1.0f, 0.125f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.875f, 0.125f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.875f, 0.0f, 0.875f, 1.0f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.125f, 0.0f, 0.0f, 0.875f, 0.125f, 0.125f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.125f, 0.875f, 0.0f, 0.875f, 1.0f, 0.125f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.125f, 0.0f, 0.875f, 0.875f, 0.125f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.125f, 0.875f, 0.875f, 0.875f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.125f, 0.125f, 0.125f, 0.875f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.875f, 0.125f, 0.125f, 1.0f, 0.875f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.875f, 0.0f, 0.125f, 1.0f, 0.125f, 0.875f, c.matIdTop, c.matIdSide, cullMask);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.875f, 0.875f, 0.125f, 1.0f, 1.0f, 0.875f, c.matIdTop, c.matIdSide, cullMask);
                    } else if (c.shapeKind == 8u) {
                    // w50B: Wall-torch stick pulled 0.08m off wall so wall rayOrigin starts strictly outside box (front-face hit!)
                    if (c.shapeMeta == 0u)      EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.42f, 0.02f, 0.42f, 0.58f, 0.50f, 0.58f, c.matIdTop, c.matIdSide, 0u);
                    else if (c.shapeMeta == 1u) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.72f, 0.24f, 0.43f, 0.92f, 0.62f, 0.57f, c.matIdTop, c.matIdSide, 0u);
                    else if (c.shapeMeta == 2u) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.08f, 0.24f, 0.43f, 0.28f, 0.62f, 0.57f, c.matIdTop, c.matIdSide, 0u);
                    else if (c.shapeMeta == 3u) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.43f, 0.24f, 0.72f, 0.57f, 0.62f, 0.92f, c.matIdTop, c.matIdSide, 0u);
                    else if (c.shapeMeta == 4u) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.43f, 0.24f, 0.08f, 0.57f, 0.62f, 0.28f, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 9u) {
                    // w50: Standing vs hanging lantern iron base + top cap (emitter at y=0.28 / 0.34 casts ceiling and floor shadows!)
                    const float yOff = (c.shapeMeta != 0u) ? 0.0625f : 0.0f;
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.3125f, yOff + 0.00f, 0.3125f, 0.6875f, yOff + 0.125f, 0.6875f, c.matIdTop, c.matIdSide, 0u);
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.34375f, yOff + 0.4375f, 0.34375f, 0.65625f, yOff + 0.5625f, 0.65625f, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 10u) {
                    // w64: Slim 3-texel centered bamboo stalk
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.40625f, 0.0f, 0.40625f, 0.59375f, 1.0f, 0.59375f, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 11u || c.shapeKind == 21u) {
                    // w64/w65/w68: Solid oriented 3/16-thick trapdoor or synced door panel
                    const uint8_t panelMeta = (c.shapeKind == 21u) ? resolveDoorBoundsMeta(x, y, z, c.shapeMeta) : c.shapeMeta;
                    float x0, y0, z0, x1, y1, z1;
                    GetTrapdoorBounds(panelMeta, x0, y0, z0, x1, y1, z1);
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, x0, y0, z0, x1, y1, z1, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 12u) {
                    // w65: Oriented 5/16-deep wall-mounted shelf (0=north->z[0.6875..1], 1=south->z[0..0.3125], 2=west->x[0.6875..1], 3=east->x[0..0.3125])
                    const uint8_t cd = c.shapeMeta & 3u;
                    if (cd == 0u)      EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.6875f, 1.0f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                    else if (cd == 1u) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.3125f, c.matIdTop, c.matIdSide, 0u);
                    else if (cd == 2u) EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.6875f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                    else               EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 0.3125f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 13u) {
                    // w65/w82: Fence gate (posts + rails + center stile with twin open window gaps when closed; side posts when open)
                    const bool open = (c.shapeMeta & 4u) != 0u;
                    const bool zAxis = ((c.shapeMeta & 1u) != 0u);
                    if (!open) {
                        if (zAxis) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.3125f, 0.0f,    0.5625f, 1.0f,    0.125f,  c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.3125f, 0.875f,  0.5625f, 1.0f,    1.0f,    c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.375f,  0.375f,  0.5625f, 0.9375f, 0.625f,  c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.375f,  0.125f,  0.5625f, 0.5625f, 0.875f,  c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.750f,  0.125f,  0.5625f, 0.9375f, 0.875f,  c.matIdTop, c.matIdSide, 0u);
                        } else {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f,    0.3125f, 0.4375f, 0.125f,  1.0f,    0.5625f, c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.875f,  0.3125f, 0.4375f, 1.0f,    1.0f,    0.5625f, c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.375f,  0.375f,  0.4375f, 0.625f,  0.9375f, 0.5625f, c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.125f,  0.375f,  0.4375f, 0.875f,  0.5625f, 0.5625f, c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.125f,  0.750f,  0.4375f, 0.875f,  0.9375f, 0.5625f, c.matIdTop, c.matIdSide, 0u);
                        }
                    } else {
                        if (zAxis) {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.3125f, 0.0f,    0.5625f, 1.0f, 0.125f, c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.4375f, 0.3125f, 0.875f,  0.5625f, 1.0f, 1.0f,   c.matIdTop, c.matIdSide, 0u);
                        } else {
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f,    0.3125f, 0.4375f, 0.125f,  1.0f, 0.5625f, c.matIdTop, c.matIdSide, 0u);
                            EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.875f,  0.3125f, 0.4375f, 1.0f,    1.0f, 0.5625f, c.matIdTop, c.matIdSide, 0u);
                        }
                    }
                } else if (c.shapeKind == 14u) {
                    // w65: Scaffolding top deck + 4 corner posts
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.875f, 0.0f, 1.0f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 0.125f, 0.875f, 0.125f, c.matIdTop, c.matIdSide, 0u);
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.875f, 0.0f, 0.0f, 1.0f, 0.875f, 0.125f, c.matIdTop, c.matIdSide, 0u);
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.875f, 0.125f, 0.875f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.875f, 0.0f, 0.875f, 1.0f, 0.875f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 15u) {
                    // w66: Expand chests slightly (+0.004m) and connect adjacent double-chests seamlessly (zero Z-fighting with ActorPrepass!)
                    auto isAdjChest = [&](int qx, int qy, int qz) noexcept {
                        const CachedBlockInfo ni = sampleNeighborInfo(qx, qy, qz);
                        return ni.voxelClass == 4u && ni.shapeKind == 15u;
                    };
                    const float x0 = isAdjChest(x - 1, y, z) ? 0.0f : 0.0585f;
                    const float x1 = isAdjChest(x + 1, y, z) ? 1.0f : 0.9415f;
                    const float z0 = isAdjChest(x, y, z - 1) ? 0.0f : 0.0585f;
                    const float z1 = isAdjChest(x, y, z + 1) ? 1.0f : 0.9415f;
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, x0, 0.0f, z0, x1, 0.879f, z1, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 16u) {
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 1.0f, 0.5625f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 17u) {
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 1.0f, 0.4375f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 18u) {
                    if (c.shapeMeta > 0u) {
                        const float h = std::min(1.0f, static_cast<float>(c.shapeMeta + 1u) * 0.125f);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 1.0f, h, 1.0f, c.matIdTop, c.matIdSide, 0u);
                    }
                } else if (c.shapeKind == 19u) {
                    const float h = (c.shapeMeta == 3u) ? 0.9375f : ((c.shapeMeta == 1u) ? 0.375f : ((c.shapeMeta == 2u) ? 0.75f : 0.50f));
                    EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 1.0f, h, 1.0f, c.matIdTop, c.matIdSide, 0u);
                } else if (c.shapeKind == 20u) {
                    if (c.shapeMeta == 1u) {
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.625f, 0.0f, 1.0f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.25f, 0.25f, 0.25f, 0.75f, 0.625f, 0.75f, c.matIdTop, c.matIdSide, 0u);
                    } else if (c.shapeMeta == 2u) {
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.0f, 0.0f, 1.0f, 0.25f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.25f, 0.0f, 1.0f, 1.0f, 0.125f, c.matIdTop, c.matIdSide, 0u);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.25f, 0.875f, 1.0f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, 0u);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.0f, 0.25f, 0.125f, 0.125f, 1.0f, 0.875f, c.matIdTop, c.matIdSide, 0u);
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.875f, 0.25f, 0.125f, 1.0f, 1.0f, 0.875f, c.matIdTop, c.matIdSide, 0u);
                    } else {
                        EmitSubBox(outMesh.opaqueVerts, outMesh.opaqueIdx, x, y, z, 0.1875f, 0.0f, 0.1875f, 0.8125f, 0.75f, 0.8125f, c.matIdTop, c.matIdSide, 0u);
                    }
                }
                    tagBlockVerts();
                    continue;
                }
                if (c.voxelClass == 5u) {
                    auto pConn = [&](int qx, int qy, int qz) noexcept {
                        const CachedBlockInfo ni = sampleNeighborInfo(qx, qy, qz);
                        return (ni.voxelClass != 0u);
                    };
                    uint8_t pCull = 0u;
                    for (int d = 0; d < 6; ++d) {
                        const CachedBlockInfo ni = sampleNeighborInfo(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]);
                        if (ni.voxelClass == 1u || (ni.voxelClass == 5u && ni.transTintId == c.transTintId)) pCull |= static_cast<uint8_t>(1u << d);
                        if (waterloggedGrid[x][y][z] && ni.voxelClass == 0u) EmitCubeFace(outMesh.waterVerts, outMesh.waterIdx, x, y, z, d, 2u);
                    }
                    const float uT = -static_cast<float>(c.transTintId);
                    EmitSubBoxUv(outMesh.waterVerts, outMesh.waterIdx, x, y, z, 0.4375f, 0.0f, 0.4375f, 0.5625f, 1.0f, 0.5625f, c.matIdTop, c.matIdSide, pCull, uT);
                    if (pConn(x+1,y,z)) EmitSubBoxUv(outMesh.waterVerts, outMesh.waterIdx, x, y, z, 0.5625f, 0.0f, 0.4375f, 1.0f, 1.0f, 0.5625f, c.matIdTop, c.matIdSide, pCull, uT);
                    if (pConn(x-1,y,z)) EmitSubBoxUv(outMesh.waterVerts, outMesh.waterIdx, x, y, z, 0.0f, 0.0f, 0.4375f, 0.4375f, 1.0f, 0.5625f, c.matIdTop, c.matIdSide, pCull, uT);
                    if (pConn(x,y,z+1)) EmitSubBoxUv(outMesh.waterVerts, outMesh.waterIdx, x, y, z, 0.4375f, 0.0f, 0.5625f, 0.5625f, 1.0f, 1.0f, c.matIdTop, c.matIdSide, pCull, uT);
                    if (pConn(x,y,z-1)) EmitSubBoxUv(outMesh.waterVerts, outMesh.waterIdx, x, y, z, 0.4375f, 0.0f, 0.0f, 0.5625f, 1.0f, 0.4375f, c.matIdTop, c.matIdSide, pCull, uT);
                    continue;
                }
                auto& verts   = (c.voxelClass == 1u) ? outMesh.opaqueVerts : ((c.voxelClass == 2u) ? outMesh.cutoutVerts : outMesh.waterVerts);
                auto& indices = (c.voxelClass == 1u) ? outMesh.opaqueIdx   : ((c.voxelClass == 2u) ? outMesh.cutoutIdx   : outMesh.waterIdx);
                for (int d = 0; d < 6; ++d) {
                    const CachedBlockInfo nbI = sampleNeighborInfo(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]);
                    const uint8_t nb = nbI.voxelClass;
                    bool emit = false;
                    if (c.voxelClass == 1u)      emit = (nb != 1u);
                    else if (c.voxelClass == 2u) emit = (nb == 0u || nb == 3u || nb == 4u || nb == 5u || nb == 6u);
                    else if (c.transTintId > 0u) emit = (nb != 1u && !(nb == 3u && nbI.transTintId == c.transTintId));
                    else                         emit = (nb == 0u);
                    if (emit) {
                        const uint8_t faceMatId = static_cast<uint8_t>(((d == 0) ? c.matIdTop : c.matIdSide) & 0x3Fu);
                        if (c.voxelClass == 3u && c.transTintId > 0u) EmitCubeFaceUv(verts, indices, x, y, z, d, faceMatId, -static_cast<float>(c.transTintId));
                        else EmitCubeFace(verts, indices, x, y, z, d, faceMatId, c.voxelClass == 1u);
                    }
                    if (waterloggedGrid[x][y][z] && nb == 0u) EmitCubeFace(outMesh.waterVerts, outMesh.waterIdx, x, y, z, d, 2u);
                }
                tagBlockVerts();
            }
        }
    }
    if ((outMesh.waterIdx.size() % 3u) != 0u) {
        outMesh.waterIdx.clear();
        outMesh.waterVerts.clear();
    } else {
        const size_t wVertCount = outMesh.waterVerts.size();
        for (uint32_t idx : outMesh.waterIdx) {
            if (idx >= wVertCount) {
                outMesh.waterIdx.clear();
                outMesh.waterVerts.clear();
                break;
            }
        }
    }
    return true;
}

} // namespace

StandaloneChunkStreamer& StandaloneChunkStreamer::Instance() noexcept {
    static StandaloneChunkStreamer inst;
    return inst;
}

bool StandaloneChunkStreamer::Install(
    RuntimeBridge*        bridge,
    const BedrockOffsets& offsets,
    void (*logFn)(const char*)
) noexcept {
    if (mInstalled.exchange(true, std::memory_order_acq_rel)) return !mDisabledByEnv.load(std::memory_order_relaxed);

    mBridge  = bridge;
    mStructs = offsets.Structs();
    mLogFn   = logFn;
    g_LogFn  = logFn;
    g_Structs = mStructs;

    char envBuf[16]{};
    const DWORD envN = GetEnvironmentVariableA("VIBRANTPT_STANDALONE_CHUNKS", envBuf, sizeof(envBuf));
    if (envN > 0u && envBuf[0] == '0') {
        mDisabledByEnv.store(true, std::memory_order_release);
        if (logFn) logFn("[STANDALONE_CHUNKS] Disabled via VIBRANTPT_STANDALONE_CHUNKS=0");
        return false;
    }

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    mQpcToMs = (freq.QuadPart > 0) ? (1000.0 / static_cast<double>(freq.QuadPart)) : 0.0;

    void* target = reinterpret_cast<void*>(offsets.ResolveVA("RenderChunkBuilder::build"));
    if (target == nullptr) {
        if (logFn) logFn("[STANDALONE_CHUNKS] RenderChunkBuilder::build RVA missing; Stage 2 disabled");
        return false;
    }

    if (MH_CreateHook(target, reinterpret_cast<void*>(&DetourRenderChunkBuilderBuild),
                      reinterpret_cast<void**>(&g_OrigRenderChunkBuilderBuild)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        if (logFn) logFn("[STANDALONE_CHUNKS] Failed to hook RenderChunkBuilder::build");
        return false;
    }
    g_BuildHookTarget = target;

    if (logFn) {
        char buf[160]{};
        std::snprintf(buf, sizeof(buf), "[STANDALONE_CHUNKS] Stage 2 active; hooked RenderChunkBuilder::build at %p", target);
        logFn(buf);
    }
    dxr::CutoutAlphaAtlas::Instance().InitializeFromHostExe(logFn);

    // w66-ao: Install verified Smooth Lighting AO strip detour on RenderChunkBuilder::build_ao (RVA 0x77BB600)
    if (void* aoTarget = reinterpret_cast<void*>(offsets.ResolveVA("RenderChunkBuilder::build_ao")); aoTarget != nullptr) {
        if (MH_CreateHook(aoTarget, reinterpret_cast<void*>(&DetourRenderChunkBuilderBuildAo),
                          reinterpret_cast<void**>(&g_OrigRenderChunkBuilderBuildAo)) == MH_OK &&
            MH_EnableHook(aoTarget) == MH_OK) {
            if (logFn) {
                char abuf[192]{};
                std::snprintf(abuf, sizeof(abuf), "[STANDALONE_AO] Hooked RenderChunkBuilder::build_ao at %p (active=%d)",
                    aoTarget, core::SettingsStore::Instance().StripVanillaVertexAO() ? 1 : 0);
                logFn(abuf);
            }
        }
    }
    return true;
}

void StandaloneChunkStreamer::Uninstall() noexcept {
    if (!mInstalled.exchange(false, std::memory_order_acq_rel)) return;
    if (g_BuildHookTarget != nullptr) {
        MH_DisableHook(g_BuildHookTarget);
        MH_RemoveHook(g_BuildHookTarget);
        g_BuildHookTarget = nullptr;
    }
    g_LatestChunkSource.store(nullptr, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_QueueMutex);
    g_DirtyQueue.clear();
    g_QueuedSet.clear();
    g_BuiltSet.clear();
    g_BlockCacheEpoch.fetch_add(1ull, std::memory_order_acq_rel);
}

void StandaloneChunkStreamer::SetFallbackChunkSource(void* chunkSrc) noexcept {
    if (chunkSrc != nullptr) {
        g_FallbackChunkSource.store(chunkSrc, std::memory_order_release);
        void* prev = g_ActiveDimChunkSource.exchange(chunkSrc, std::memory_order_acq_rel);
        if (prev != nullptr && prev != chunkSrc) {
            g_LatestChunkSource.store(nullptr, std::memory_order_release);
            g_WorldResetPending.store(true, std::memory_order_release);
        }
    }
}

int StandaloneChunkStreamer::SampleEyeMedium(const float camPos[3]) noexcept {
    if (mDisabledByEnv.load(std::memory_order_relaxed) || camPos == nullptr) return 0;
    // w49: Prefer Dimension::mChunkSource (full world) over RenderChunkBuilder::mLocalSource (tiny worker window)
    void* chunkSrc = g_ActiveDimChunkSource.load(std::memory_order_acquire);
    if (chunkSrc == nullptr) chunkSrc = g_FallbackChunkSource.load(std::memory_order_acquire);
    if (chunkSrc == nullptr) chunkSrc = g_LatestChunkSource.load(std::memory_order_acquire);
    if (chunkSrc == nullptr) return 0;

    const int32_t bx = static_cast<int32_t>(std::floor(camPos[0]));
    const int32_t by = static_cast<int32_t>(std::floor(camPos[1] + 0.08f));
    const int32_t bz = static_cast<int32_t>(std::floor(camPos[2]));
    const int32_t cx = bx >> 4;
    const int32_t cy = by >> 4;
    const int32_t cz = bz >> 4;

    std::shared_ptr<void> lc = SafeGetExistingChunk(chunkSrc, cx, cz, mStructs.csGetExistingChunkVidx);
    if (!lc) return 0;

    const uint16_t idx = static_cast<uint16_t>(((bx & 15) << 8) | ((bz & 15) << 4) | (by & 15));
    int32_t dummyMin = 0;
    for (uint32_t layer = 0u; layer < 2u; ++layer) {
        const void* stor = ResolveSubChunkStorage(lc.get(), cy, mStructs, dummyMin, layer);
        if (stor == nullptr) continue;
        const void* blk = SafeGetElement(stor, idx, mStructs.scsGetElementVidx);
        if (blk == nullptr) continue;
        char nameBuf[256]{};
        size_t nameLen = 0u;
        bool isFull = false, isOpaque = false;
        uint8_t emit = 0u;
        if (!TryReadBlockRawFields(blk, mStructs, isFull, isOpaque, emit, nameBuf, sizeof(nameBuf), nameLen)) continue;
        const std::string_view tn(nameBuf, nameLen);
        if (tn.find("lava") != std::string_view::npos) return 2;
        if (tn.find("water") != std::string_view::npos ||
            tn.find("kelp") != std::string_view::npos ||
            tn.find("seagrass") != std::string_view::npos ||
            tn.find("bubble_column") != std::string_view::npos) {
            return 1;
        }
    }
    return 0;
}


void StandaloneChunkStreamer::NotifyBlockChanged(int32_t bx, int32_t by, int32_t bz) noexcept {
    if (mDisabledByEnv.load(std::memory_order_relaxed)) return;
    const int32_t cx = bx >> 4;
    const int32_t cy = by >> 4;
    const int32_t cz = bz >> 4;
    const uint32_t curStreamed = mStreamedCount.load(std::memory_order_relaxed);
    const bool nearPlayerEdit =
        (std::abs(bx - g_CamBlkX.load(std::memory_order_relaxed)) <= 10 &&
         std::abs(bz - g_CamBlkZ.load(std::memory_order_relaxed)) <= 10);
    auto markDirty = [curStreamed, nearPlayerEdit](int32_t qx, int32_t qy, int32_t qz) noexcept {
        if (qy < -8 || qy > 24) return;
        const SubchunkKey k{ qx, qy, qz };
        std::lock_guard<std::mutex> lk(g_QueueMutex);
        if (nearPlayerEdit && g_HasSeededOnce && curStreamed >= 200u && g_EditDiagLogs.fetch_add(1u, std::memory_order_relaxed) < 12u && g_LogFn != nullptr) {
            const bool wb = (g_BuiltSet.find(k) != g_BuiltSet.end());
            const bool wq = (g_QueuedSet.find(k) != g_QueuedSet.end());
            auto eit = g_EmptyBuildCounts.find(k);
            const uint32_t ec = (eit != g_EmptyBuildCounts.end()) ? eit->second : 0u;
            char ebuf[192]{};
            std::snprintf(ebuf, sizeof(ebuf), "[CHUNK_EDIT_DIAG] key=(%d,%d,%d) wasBuilt=%d wasQueued=%d emptyCnt=%u dirtySz=%zu builtSz=%zu",
                qx, qy, qz, wb ? 1 : 0, wq ? 1 : 0, ec, g_DirtyQueue.size(), g_BuiltSet.size());
            g_LogFn(ebuf);
        }
        g_BuiltSet.erase(k);
        g_EmptyBuildCounts.erase(k);
        g_EmptyRetryFrame.erase(k);
        g_SettledEmptySet.erase(k);
        g_BlockEditKeys.insert(k);
        if (g_QueuedSet.find(k) == g_QueuedSet.end() && g_DirtyQueue.size() < 8192u) {
            g_QueuedSet.insert(k);
            g_DirtyQueue.push_front(k);
        }
    };
    markDirty(cx, cy, cz);
    const int32_t lx = bx & 15;
    const int32_t ly = by & 15;
    const int32_t lz = bz & 15;
    if (lx == 0)  markDirty(cx - 1, cy, cz);
    if (lx == 15) markDirty(cx + 1, cy, cz);
    if (ly == 0)  markDirty(cx, cy - 1, cz);
    if (ly == 15) markDirty(cx, cy + 1, cz);
    if (lz == 0)  markDirty(cx, cy, cz - 1);
    if (lz == 15) markDirty(cx, cy, cz + 1);
    EnqueueLiveLodChunk(cx, cz, true);
}

namespace {
std::atomic<int32_t> g_BiomeHashOff{ -1 };
std::atomic<int32_t> g_BiomeSubVecOff{ -1 };

bool IsValidBiomeIdent(const char* s, size_t n) noexcept {
    if (n < 3u || n > 40u) return false;
    bool hasAlpha = false;
    for (size_t i = 0u; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 97u && c <= 122u) { hasAlpha = true; continue; }
        if (c == 95u || (c >= 48u && c <= 57u)) continue;
        return false;
    }
    return hasAlpha;
}

std::atomic<uint32_t> g_BiomeProbeAttempts{ 0u };
std::atomic<int32_t>  g_BiomePtrDeref{ 0 };

inline bool MatchesBedrockFnv64(const char* s, size_t n, uint64_t stored) noexcept {
    if (n == 0u || stored == 0ull) return false;
    uint64_t h1a = 0xCBF29CE484222325ull;
    uint64_t h1  = 0xCBF29CE484222325ull;
    for (size_t i = 0u; i < n; ++i) {
        const uint64_t c = static_cast<uint64_t>(static_cast<unsigned char>(s[i]));
        h1a = (h1a ^ c) * 0x100000001B3ull;
        h1  = (h1 * 0x100000001B3ull) ^ c;
    }
    return (stored == h1a) || (stored == h1);
}

bool SafeReadHashedStringChecked(const uint8_t* hsBase, char* outBuf, size_t outCap, size_t& outLen) noexcept {
    outLen = 0u;
    if (!vibrantpt::core::IsReadableUserMemory(hsBase, 40u, 7u)) return false;
    const uint64_t storedHash = *reinterpret_cast<const uint64_t*>(hsBase);
    if (storedHash == 0ull) return false;
    const uint8_t* strBase = hsBase + 8u;
    const size_t size = *reinterpret_cast<const size_t*>(strBase + 16u);
    const size_t res  = *reinterpret_cast<const size_t*>(strBase + 24u);
    if (size < 3u || size >= outCap || size > 48u || res < size || res > 256u) return false;
    const char* chars = (res >= 16u) ? *reinterpret_cast<const char* const*>(strBase) : reinterpret_cast<const char*>(strBase);
    if (!vibrantpt::core::IsReadableUserMemory(chars, size, 0u)) return false;
    std::memcpy(outBuf, chars, size);
    outBuf[size] = static_cast<char>(0);
    if (!IsValidBiomeIdent(outBuf, size)) return false;
    if (!MatchesBedrockFnv64(outBuf, size, storedHash)) return false;
    outLen = size;
    return true;
}

bool TryReadBiomeNameFromChunk(
    const void* lcPtr, int32_t bx, int32_t by, int32_t bz,
    const BedrockStructOffsets& st, char* outBuf, size_t outCap, size_t& outLen
) noexcept {
    outLen = 0u;
    if (!vibrantpt::core::IsLikelyUserPtr(lcPtr, 7u)) return false;
    const int32_t cachedHash = g_BiomeHashOff.load(std::memory_order_acquire);
    __try {
        const auto* lc = static_cast<const uint8_t*>(lcPtr);
        const int32_t minY = *reinterpret_cast<const int32_t*>(lc + st.lcMin + 4u);
        const int32_t maxY = *reinterpret_cast<const int32_t*>(lc + st.lcMax + 4u);
        if (minY < -128 || maxY > 512 || maxY <= minY) return false;
        const int32_t clampedY = (by < minY) ? minY : ((by >= maxY) ? (maxY - 1) : by);
        const int32_t rawSubIdx = (clampedY - minY) >> 4;
        if (rawSubIdx < 0) return false;

        // Verified on 1.26.7003.0 (0x3D8C6C0): LevelChunk::mBiomes.mBiomeSubchunks is at +0x440,
        // and pruneBiomesAboveHeightmap trims its length to the highest non-air subchunk!
        const int32_t vecOff = static_cast<int32_t>(st.lcBiomeSubchunks);
        if (!vibrantpt::core::IsReadableUserMemory(lc + vecOff, 16u, 7u)) return false;
        const auto* beg = *reinterpret_cast<const void* const* const*>(lc + vecOff);
        const auto* end = *reinterpret_cast<const void* const* const*>(lc + vecOff + 8u);
        if (!vibrantpt::core::IsLikelyUserPtr(beg, 7u) || end <= beg) return false;
        const size_t cnt = static_cast<size_t>(end - beg);
        if (cnt == 0u || cnt > 48u) return false;

        // Clamp to pruned biome stack height and walk down to highest non-null SubChunkStorage<Biome>
        size_t useSub = (static_cast<size_t>(rawSubIdx) < cnt) ? static_cast<size_t>(rawSubIdx) : (cnt - 1u);
        const void* biomeStor = nullptr;
        for (size_t s = useSub + 1u; s-- > 0u; ) {
            if (vibrantpt::core::IsReadableUserMemory(beg + s, 8u, 7u) && vibrantpt::core::IsLikelyUserPtr(beg[s], 7u)) {
                biomeStor = beg[s];
                break;
            }
        }
        if (biomeStor == nullptr) return false;
        const uint16_t idx = static_cast<uint16_t>(((bx & 15) << 8) | ((bz & 15) << 4) | (clampedY & 15));
        const void* elemPtr = SafeGetElement(biomeStor, idx, st.scsGetElementVidx);
        if (!vibrantpt::core::IsLikelyUserPtr(elemPtr, 7u)) return false;

        if (cachedHash >= 0) {
            const uint8_t* bp = static_cast<const uint8_t*>(elemPtr);
            if (g_BiomePtrDeref.load(std::memory_order_acquire) != 0) {
                if (!vibrantpt::core::IsReadableUserMemory(elemPtr, 8u, 7u)) return false;
                const void* inner = *reinterpret_cast<const void* const*>(elemPtr);
                if (!vibrantpt::core::IsLikelyUserPtr(inner, 7u)) return false;
                bp = static_cast<const uint8_t*>(inner);
            }
            size_t len = 0u;
            if (ReadStdStringRawNoSeh(bp + cachedHash + 8u, outBuf, outCap, len) && IsValidBiomeIdent(outBuf, len)) {
                outLen = len;
                return true;
            }
            return false;
        }
        const void* candBases[2] = { elemPtr, nullptr };
        if (vibrantpt::core::IsReadableUserMemory(elemPtr, 8u, 7u)) {
            const void* inner = *reinterpret_cast<const void* const*>(elemPtr);
            if (vibrantpt::core::IsLikelyUserPtr(inner, 7u)) candBases[1] = inner;
        }
        // w47: Exact Biome name std::string at +0x198 (verified via 1.26.7003.0 Biome dtor RVA 0xC52B40)
        if (vibrantpt::core::IsReadableUserMemory(elemPtr, st.biomeNameDirect + 0x28u, 7u)) {
            const auto* bpDirect = static_cast<const uint8_t*>(elemPtr) + st.biomeNameDirect;
            const size_t bSize = *reinterpret_cast<const size_t*>(bpDirect + 16u);
            const size_t bRes  = *reinterpret_cast<const size_t*>(bpDirect + 24u);
            if (bSize >= 3u && bSize <= 48u && bRes >= bSize && bRes <= 256u) {
                const char* bChars = (bRes >= 16u) ? *reinterpret_cast<const char* const*>(bpDirect) : reinterpret_cast<const char*>(bpDirect);
                if (vibrantpt::core::IsReadableUserMemory(bChars, bSize, 0u)) {
                    char rawBio[64]{};
                    std::memcpy(rawBio, bChars, bSize);
                    rawBio[bSize] = 0;
                    bool validName = true;
                    for (size_t ci = 0u; ci < bSize; ++ci) {
                        const char ch = rawBio[ci];
                        const bool ok = (ch >= 97 && ch <= 122) || (ch >= 48 && ch <= 57) || (ch == 95) || (ch == 58);
                        if (!ok) { validName = false; break; }
                    }
                    if (validName) {
                        const char* clean = rawBio;
                        size_t cleanLen = bSize;
                        if (cleanLen > 10u && std::strncmp(rawBio, "minecraft:", 10u) == 0) {
                            clean += 10u;
                            cleanLen -= 10u;
                        }
                        if (cleanLen > 0u && cleanLen < outCap) {
                            std::memcpy(outBuf, clean, cleanLen + 1u);
                            outLen = cleanLen;
                            static std::atomic<bool> sBioLockedLog{ false };
                            if (!sBioLockedLog.exchange(true, std::memory_order_acq_rel) && g_LogFn != nullptr) {
                                char lbuf[160]{};
                                std::snprintf(lbuf, sizeof(lbuf), "[STANDALONE_BIOME] Locked Biome+0x198 direct name=(%s)", outBuf);
                                g_LogFn(lbuf);
                            }
                            return true;
                        }
                    }
                }
            }
        }
        if (g_BiomeProbeAttempts.load(std::memory_order_relaxed) < 64u) { g_BiomeProbeAttempts.fetch_add(1u, std::memory_order_relaxed);
        for (int deref = 0; deref < 2; ++deref) {
            if (candBases[deref] == nullptr) continue;
            const auto* bp = static_cast<const uint8_t*>(candBases[deref]);
            for (int32_t off = 0x08; off <= 0x600; off += 4) {
                size_t len = 0u;
                if (SafeReadHashedStringChecked(bp + off, outBuf, outCap, len)) {
                    g_BiomePtrDeref.store(deref, std::memory_order_release);
                    g_BiomeHashOff.store(off, std::memory_order_release);
                    outLen = len;
                    if (g_LogFn != nullptr) {
                        char lbuf[160]{};
                        std::snprintf(lbuf, sizeof(lbuf), "[STANDALONE_BIOME_PROBE] Auto-discovered Biome::mHash at +0x%X deref=%d (%s)", off, deref, outBuf);
                        g_LogFn(lbuf);
                    }
                    return true;
                }
            }
        }
        }
        // Fallback: LevelChunk::mBiomes.m2DBiomes[256] (uint16_t BiomeIdType at LevelChunk + 0x240)
        const uint16_t bId2d = *reinterpret_cast<const uint16_t*>(lc + st.lc2dBiomes + static_cast<size_t>(((bz & 15) << 4) | (bx & 15)) * 2u);
        static std::atomic<bool> sBioDiagLogged{ false };
        if (!sBioDiagLogged.exchange(true, std::memory_order_acq_rel) && g_LogFn != nullptr) {
            char dbuf[192]{};
            uint64_t eq[4]{}; if (vibrantpt::core::IsReadableUserMemory(elemPtr, 32u, 7u)) { std::memcpy(eq, elemPtr, 32u); } std::snprintf(dbuf, sizeof(dbuf), "[STANDALONE_BIOME_DIAG] cnt=%zu stor=%p elem=%p bId2d=%u q0=%llX q1=%llX q2=%llX q3=%llX", cnt, biomeStor, elemPtr, static_cast<unsigned>(bId2d), (unsigned long long)eq[0], (unsigned long long)eq[1], (unsigned long long)eq[2], (unsigned long long)eq[3]);
            g_LogFn(dbuf);
        }
        const char* mapped = nullptr;
        switch (bId2d) {
        case 0u: case 24u: case 42u: case 43u: case 44u: case 45u: case 46u: case 47u: case 48u: case 49u: mapped = "ocean"; break;
        case 1u: case 129u: mapped = "plains"; break;
        case 2u: case 17u: case 130u: mapped = "desert"; break;
        case 3u: case 34u: case 131u: mapped = "extreme_hills"; break;
        case 4u: case 18u: case 132u: mapped = "forest"; break;
        case 5u: case 19u: case 30u: case 31u: case 32u: case 33u: case 133u: case 158u: mapped = "taiga"; break;
        case 6u: case 134u: mapped = "swampland"; break;
        case 7u: case 11u: mapped = "river"; break;
        case 8u: mapped = "hell"; break;
        case 9u: mapped = "the_end"; break;
        case 12u: case 13u: case 140u: mapped = "ice_plains"; break;
        case 14u: case 15u: mapped = "mushroom_island"; break;
        case 16u: case 25u: case 26u: mapped = "beach"; break;
        case 21u: case 22u: case 23u: case 148u: case 149u: case 168u: case 169u: mapped = "jungle"; break;
        case 27u: case 28u: case 155u: mapped = "birch_forest"; break;
        case 29u: case 157u: mapped = "roofed_forest"; break;
        case 35u: case 36u: case 163u: case 164u: mapped = "savanna"; break;
        case 37u: case 38u: case 39u: case 165u: case 166u: case 167u: mapped = "mesa"; break;
        case 178u: mapped = "soulsand_valley"; break;
        case 179u: mapped = "crimson_forest"; break;
        case 180u: mapped = "warped_forest"; break;
        case 181u: mapped = "basalt_deltas"; break;
        case 182u: mapped = "meadow"; break;
        case 183u: mapped = "grove"; break;
        case 184u: mapped = "snowy_slopes"; break;
        case 185u: mapped = "jagged_peaks"; break;
        case 186u: mapped = "frozen_peaks"; break;
        case 187u: mapped = "stony_peaks"; break;
        case 188u: mapped = "lush_caves"; break;
        case 189u: mapped = "dripstone_caves"; break;
        case 190u: mapped = "deep_dark"; break;
        case 191u: mapped = "mangrove_swamp"; break;
        case 192u: mapped = "cherry_grove"; break;
        case 193u: mapped = "pale_garden"; break;
        default: break;
        }
        if (mapped != nullptr) {
            const size_t ml = std::strlen(mapped);
            if (ml < outCap) { std::memcpy(outBuf, mapped, ml + 1u); outLen = ml; return true; }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
struct LiveLodBlockVisual {
    uint8_t r           = 0u;
    uint8_t g           = 0u;
    uint8_t b           = 0u;
    uint8_t flags       = 0u; // BEDROCK_LOD_LIVE_COL_FLAG_*
    uint8_t tintMode    = 0u; // 0=none, 1=grass, 2=foliage, 3=spruce, 4=birch
    uint8_t blockLight4 = 0u; // 0..15
    uint8_t specialKind = 0u; // 0=normal, 1=thinWarmEmitter, 2=thinCoolEmitter, 3=pinkPetals, 4=clientPlaceholder
};

thread_local std::unordered_map<const void*, LiveLodBlockVisual> g_LiveLodBlockCache;
thread_local uint64_t                                            g_LiveLodBlockCacheEpoch = 0ull;
thread_local uint32_t                                            g_LiveLodBlockPackEpoch  = 0u;

LiveLodBlockVisual ClassifyBlockForLiveLod(const void* blkPtr, const BedrockStructOffsets& st) noexcept {
    if (blkPtr == nullptr) return {};
    const BedrockHostApiV2* hostV2 = QueryHostApiV2Streamer();
    const uint32_t curPackEp = (hostV2 != nullptr && hostV2->GetBlockVisualEpoch != nullptr) ? hostV2->GetBlockVisualEpoch() : 0u;
    const uint64_t ep = g_BlockCacheEpoch.load(std::memory_order_acquire);
    if (g_LiveLodBlockCacheEpoch != ep || g_LiveLodBlockPackEpoch != curPackEp) {
        g_LiveLodBlockCache.clear();
        g_LiveLodBlockCacheEpoch = ep;
        g_LiveLodBlockPackEpoch  = curPackEp;
    }
    if (auto it = g_LiveLodBlockCache.find(blkPtr); it != g_LiveLodBlockCache.end()) {
        return it->second;
    }

    char nameBuf[256]{};
    size_t nameLen = 0u;
    bool isFull = false, isOpaque = false;
    uint8_t rawEmit = 0u;
    if (!TryReadBlockRawFields(blkPtr, st, isFull, isOpaque, rawEmit, nameBuf, sizeof(nameBuf), nameLen)) {
        return {};
    }
    std::string_view fn(nameBuf, nameLen);
    if (fn.size() > 10u && fn.substr(0u, 10u) == "minecraft:") fn.remove_prefix(10u);

    LiveLodBlockVisual v{};
    constexpr uint8_t S = BEDROCK_LOD_LIVE_COL_FLAG_SOLID;
    constexpr uint8_t W = BEDROCK_LOD_LIVE_COL_FLAG_WATER;
    constexpr uint8_t F = BEDROCK_LOD_LIVE_COL_FLAG_FOLIAGE;
    constexpr uint8_t E = BEDROCK_LOD_LIVE_COL_FLAG_DIRECT_EMISSIVE;
    constexpr uint8_t C = BEDROCK_LOD_LIVE_COL_FLAG_COOL_LIGHT;
    constexpr uint8_t G = BEDROCK_LOD_LIVE_COL_FLAG_GRASS_SIDE;

    auto has = [&](std::string_view sub) noexcept { return fn.find(sub) != std::string_view::npos; };
    auto storeAndReturn = [&](LiveLodBlockVisual res) noexcept {
        // Layer active resource-pack RGB24 & pre-colored leaf/block textures from BedrockInjector BlockVisualRegistry!
        // Preserves pre-colored textures (e.g. Autumn Forest red/orange/gold leaves, custom terracotta/stone/wood)
        // in live chunk capture so LivePatchLoop never overwrites custom pack colors with vanilla green!
        if (res.specialKind == 0u && (res.flags & S) != 0u && (res.flags & W) == 0u &&
            hostV2 != nullptr && hostV2->QueryBlockVisualByName != nullptr && nameLen > 0u) {
            BedrockHostBlockVisualV2 packVis{};
            if (hostV2->QueryBlockVisualByName(nameBuf, &packVis) != 0 && packVis.valid != 0u && packVis.topRgb24 != 0u) {
                const uint8_t pr = static_cast<uint8_t>((packVis.topRgb24 >> 16u) & 0xFFu);
                const uint8_t pg = static_cast<uint8_t>((packVis.topRgb24 >> 8u)  & 0xFFu);
                const uint8_t pb = static_cast<uint8_t>( packVis.topRgb24         & 0xFFu);
                if (packVis.tintMode == 0u) {
                    res.r        = pr;
                    res.g        = pg;
                    res.b        = pb;
                    res.tintMode = 0u; // Pre-colored pack texture: do NOT overwrite with vanilla biome colormap!
                } else if (res.tintMode == 0u) {
                    res.r = pr;
                    res.g = pg;
                    res.b = pb;
                }
            }
        }
        if (g_LiveLodBlockCache.size() > 8192u) g_LiveLodBlockCache.clear();
        g_LiveLodBlockCache.emplace(blkPtr, res);
        return res;
    };

    if (fn == "pink_petals") {
        return storeAndReturn(LiveLodBlockVisual{ 244u, 167u, 193u, 0u, 0u, 0u, 3u });
    }
    // Thin emitters: keep ground height, stamp blockLight4 (14..15) + warm/cool tint + 3x3 halo
    if (fn == "soul_torch" || fn == "soul_wall_torch" || fn == "soul_lantern" ||
        fn == "soul_campfire" || fn == "end_rod") {
        bool ext = false;
        if (has("campfire")) {
            DecodedBlockStates ds{};
            if (TryReadBlockStatesSafe(blkPtr, ds) && ds.extinguished) ext = true;
        }
        return storeAndReturn(ext ? LiveLodBlockVisual{} : LiveLodBlockVisual{ 115u, 224u, 255u, C, 0u, 14u, 2u });
    }
    if (fn == "torch" || fn == "wall_torch" || fn == "lantern" || fn == "campfire") {
        bool ext = false;
        if (has("campfire")) {
            DecodedBlockStates ds{};
            if (TryReadBlockStatesSafe(blkPtr, ds) && ds.extinguished) ext = true;
        }
        const uint8_t lvl = (fn == "lantern" || fn == "campfire") ? 15u : 14u;
        return storeAndReturn(ext ? LiveLodBlockVisual{} : LiveLodBlockVisual{ 255u, 186u, 86u, 0u, 0u, lvl, 1u });
    }
    // Unreceived client subchunk placeholders (Bedrock 1.26 SubChunkRequestMode):
    // MUST NEVER be treated as solid (136,134,128) cubes! Mark specialKind=4 so CaptureLiveLodChunkSnapshot skips/retries.
    if (fn == "client_request_placeholder_block" || fn == "unknown" || fn == "reserved6" ||
        fn == "info_update" || fn == "info_update2" || fn == "moving_block" || fn == "movingblock" ||
        has("placeholder")) {
        return storeAndReturn(LiveLodBlockVisual{ 0u, 0u, 0u, 0u, 0u, 0u, 4u });
    }
    // Air, invisible admin blocks & tiny non-structural flora
    if (fn.empty() || fn == "air" || fn == "cave_air" || fn == "void_air" || fn == "structure_void" ||
        fn == "barrier" || fn == "invisible_bedrock" || fn == "border_block" ||
        fn == "structure_block" || fn == "jigsaw" || fn == "allow" || fn == "deny" ||
        fn == "light_block" || fn.find("light_block_") == 0u ||
        fn == "short_grass" || fn == "tall_grass" || fn == "tallgrass" || fn == "fern" ||
        fn == "large_fern" || fn == "deadbush" || fn == "seagrass" || fn == "kelp" ||
        fn == "snow_layer" || fn == "vine" || fn == "glow_lichen" || fn == "rail" ||
        fn == "redstone_wire" || fn == "carpet" || has("_flower") || fn == "dandelion" ||
        fn == "poppy" || fn == "double_plant" || fn == "sapling" || fn == "sugar_cane" ||
        fn == "reeds" || fn == "wheat" || fn == "carrots" || fn == "potatoes") {
        return storeAndReturn(LiveLodBlockVisual{});
    }
    // Water
    if (fn == "water" || fn == "flowing_water" || fn == "bubble_column") {
        return storeAndReturn(LiveLodBlockVisual{ 45u, 115u, 210u, W, 0u, 0u, 0u });
    }
    // Full-block emitters
    if (fn == "lava" || fn == "flowing_lava") {
        return storeAndReturn(LiveLodBlockVisual{ 244u, 112u, 28u, static_cast<uint8_t>(S | E), 0u, 15u, 0u });
    }
    if (fn == "sea_lantern" || fn == "beacon" || fn == "pearlescent_froglight") {
        return storeAndReturn(LiveLodBlockVisual{ 176u, 232u, 240u, static_cast<uint8_t>(S | E | C), 0u, 15u, 0u });
    }
    if (fn == "crying_obsidian") {
        return storeAndReturn(LiveLodBlockVisual{ 112u, 54u, 198u, static_cast<uint8_t>(S | E | C), 0u, 15u, 0u });
    }
    if (fn == "glowstone" || fn == "shroomlight" || fn == "ochre_froglight" || fn == "verdant_froglight" ||
        fn == "lit_redstone_lamp" || fn == "jack_o_lantern" || fn == "lit_pumpkin") {
        return storeAndReturn(LiveLodBlockVisual{ 244u, 206u, 120u, static_cast<uint8_t>(S | E), 0u, 15u, 0u });
    }
    if (fn == "redstone_lamp") {
        const bool lit = (rawEmit > 0u);
        return storeAndReturn(lit
            ? LiveLodBlockVisual{ 244u, 206u, 120u, static_cast<uint8_t>(S | E), 0u, 15u, 0u }
            : LiveLodBlockVisual{ 108u, 74u, 48u, S, 0u, 0u, 0u });
    }
    if (has("copper_bulb")) {
        DecodedBlockStates ds{};
        const bool lit = TryReadBlockStatesSafe(blkPtr, ds) ? ds.litBit : (rawEmit > 0u);
        if (lit) return storeAndReturn(LiveLodBlockVisual{ 244u, 188u, 96u, static_cast<uint8_t>(S | E), 0u, 15u, 0u });
        return storeAndReturn(LiveLodBlockVisual{ 168u, 108u, 82u, S, 0u, 0u, 0u });
    }
    if (fn == "magma") {
        return storeAndReturn(LiveLodBlockVisual{ 210u, 84u, 30u, static_cast<uint8_t>(S | E), 0u, 15u, 0u });
    }

    // Terrain & foliage
    if (fn == "grass_block" || fn == "grass") return storeAndReturn(LiveLodBlockVisual{ 145u, 189u, 89u, static_cast<uint8_t>(S | G), 1u, 0u, 0u });
    if (has("leaves")) {
        if (has("cherry"))   return storeAndReturn(LiveLodBlockVisual{ 244u, 167u, 193u, static_cast<uint8_t>(S | F), 0u, 0u, 0u });
        if (has("pale_oak")) return storeAndReturn(LiveLodBlockVisual{ 135u, 141u, 118u, static_cast<uint8_t>(S | F), 0u, 0u, 0u });
        if (has("spruce"))   return storeAndReturn(LiveLodBlockVisual{ 97u, 153u, 97u, static_cast<uint8_t>(S | F), 3u, 0u, 0u });
        if (has("birch"))    return storeAndReturn(LiveLodBlockVisual{ 128u, 167u, 85u, static_cast<uint8_t>(S | F), 4u, 0u, 0u });
        return storeAndReturn(LiveLodBlockVisual{ 119u, 171u, 47u, static_cast<uint8_t>(S | F), 2u, 0u, 0u });
    }
    if (fn == "dirt" || fn == "coarse_dirt" || fn == "rooted_dirt") return storeAndReturn(LiveLodBlockVisual{ 134u, 96u, 67u, S, 0u, 0u, 0u });
    if (fn == "podzol") return storeAndReturn(LiveLodBlockVisual{ 116u, 86u, 46u, S, 0u, 0u, 0u });
    if (fn == "mycelium") return storeAndReturn(LiveLodBlockVisual{ 111u, 99u, 105u, S, 0u, 0u, 0u });
    if (fn == "sand" || fn == "suspicious_sand" || has("sandstone")) return storeAndReturn(LiveLodBlockVisual{ 219u, 207u, 163u, S, 0u, 0u, 0u });
    if (fn == "red_sand" || has("red_sandstone")) return storeAndReturn(LiveLodBlockVisual{ 190u, 102u, 33u, S, 0u, 0u, 0u });
    if (fn == "snow" || fn == "powder_snow") return storeAndReturn(LiveLodBlockVisual{ 244u, 250u, 252u, S, 0u, 0u, 0u });
    if (has("ice")) return storeAndReturn(LiveLodBlockVisual{ 141u, 180u, 250u, S, 0u, 0u, 0u });
    if (fn == "gravel") return storeAndReturn(LiveLodBlockVisual{ 131u, 127u, 126u, S, 0u, 0u, 0u });
    if (fn == "clay") return storeAndReturn(LiveLodBlockVisual{ 158u, 164u, 176u, S, 0u, 0u, 0u });
    if (has("deepslate") || fn == "bedrock") return storeAndReturn(LiveLodBlockVisual{ 72u, 72u, 76u, S, 0u, 0u, 0u });
    if (has("granite")) return storeAndReturn(LiveLodBlockVisual{ 149u, 103u, 85u, S, 0u, 0u, 0u });
    if (has("diorite") || fn == "calcite" || has("quartz")) return storeAndReturn(LiveLodBlockVisual{ 220u, 218u, 214u, S, 0u, 0u, 0u });
    if (has("stone") || has("cobble") || has("andesite") || has("tuff")) return storeAndReturn(LiveLodBlockVisual{ 126u, 126u, 126u, S, 0u, 0u, 0u });
    if (fn == "netherrack" || fn == "crimson_nylium") return storeAndReturn(LiveLodBlockVisual{ 112u, 40u, 42u, S, 0u, 0u, 0u });
    if (fn == "warped_nylium") return storeAndReturn(LiveLodBlockVisual{ 42u, 114u, 102u, S, 0u, 0u, 0u });
    if (fn == "end_stone" || fn == "end_bricks") return storeAndReturn(LiveLodBlockVisual{ 218u, 222u, 158u, S, 0u, 0u, 0u });
    if (has("cherry"))   return storeAndReturn(LiveLodBlockVisual{ 224u, 174u, 170u, S, 0u, 0u, 0u });
    if (has("birch"))    return storeAndReturn(LiveLodBlockVisual{ 204u, 192u, 152u, S, 0u, 0u, 0u });
    if (has("spruce"))   return storeAndReturn(LiveLodBlockVisual{ 106u, 78u, 48u, S, 0u, 0u, 0u });
    if (has("dark_oak")) return storeAndReturn(LiveLodBlockVisual{ 68u, 46u, 26u, S, 0u, 0u, 0u });
    if (has("acacia"))   return storeAndReturn(LiveLodBlockVisual{ 168u, 92u, 52u, S, 0u, 0u, 0u });
    if (has("brick"))    return storeAndReturn(LiveLodBlockVisual{ 150u, 96u, 82u, S, 0u, 0u, 0u });
    if (has("planks") || has("log") || has("wood") || has("oak")) return storeAndReturn(LiveLodBlockVisual{ 162u, 130u, 78u, S, 0u, 0u, 0u });
    if (has("terracotta") || has("concrete") || has("wool")) {
        if (has("white")) return storeAndReturn(LiveLodBlockVisual{ 226u, 228u, 230u, S, 0u, 0u, 0u });
        if (has("black")) return storeAndReturn(LiveLodBlockVisual{ 34u, 36u, 40u, S, 0u, 0u, 0u });
        if (has("red"))   return storeAndReturn(LiveLodBlockVisual{ 162u, 52u, 46u, S, 0u, 0u, 0u });
        if (has("blue"))  return storeAndReturn(LiveLodBlockVisual{ 54u, 68u, 156u, S, 0u, 0u, 0u });
        if (has("pink"))  return storeAndReturn(LiveLodBlockVisual{ 224u, 134u, 164u, S, 0u, 0u, 0u });
        return storeAndReturn(LiveLodBlockVisual{ 168u, 156u, 144u, S, 0u, 0u, 0u });
    }
    if (isOpaque || isFull) {
        static std::atomic<uint32_t> sUnknownLogCount{ 0u };
        if (sUnknownLogCount.fetch_add(1u, std::memory_order_relaxed) < 8u && g_LogFn != nullptr) {
            char ubuf[192]{};
            std::snprintf(ubuf, sizeof(ubuf), "[LIVE_LOD_UNKNOWN_BLK] name=\"%.*s\" full=%d opq=%d",
                          static_cast<int>(fn.size()), fn.data(), isFull ? 1 : 0, isOpaque ? 1 : 0);
            g_LogFn(ubuf);
        }
        return storeAndReturn(LiveLodBlockVisual{ 136u, 134u, 128u, S, 0u, 0u, 0u });
    }
    return storeAndReturn(v);
}

thread_local std::unordered_map<const void*, LiveBiomePalette> g_LiveBiomePtrCache;
thread_local uint64_t                                          g_LiveBiomePtrCacheEpoch = 0ull;
thread_local uint32_t                                          g_LiveBiomePackEpoch     = 0u;

LiveBiomePalette ResolveBiomePaletteFromName(std::string_view bn) noexcept {
    auto has = [&](std::string_view sub) noexcept { return bn.find(sub) != std::string_view::npos; };
    if (has("savanna"))                           return { 191u, 183u,  85u, 174u, 164u,  42u, 10u };
    if (has("desert"))                            return { 191u, 183u,  85u, 174u, 164u,  42u, 10u };
    if (has("badlands") || has("mesa"))           return { 144u, 129u,  77u, 158u, 129u,  77u,  0u };
    if (has("swamp") || has("mangrove"))          return { 106u, 112u,  57u, 106u, 112u,  57u,  1u };
    if (has("jungle") || has("bamboo"))           return {  89u, 201u,  60u,  48u, 187u,  11u, 11u };
    if (has("snow") || has("frozen") || has("ice") || has("cold_taiga") || has("cold_beach") ||
        has("grove") || has("jagged_peaks"))      return { 128u, 180u, 151u,  96u, 161u, 123u,  9u };
    if (has("taiga") || has("spruce") || has("redwood") || has("pine"))
                                                  return { 134u, 183u, 131u, 104u, 164u, 100u,  8u };
    if (has("extreme_hills") || has("windswept")) return { 138u, 182u, 137u, 109u, 163u, 107u,  0u };
    if (has("dark_forest") || has("roofed"))      return {  80u, 122u,  50u,  89u, 174u,  48u,  0u };
    if (has("birch"))                             return { 136u, 187u, 103u, 106u, 173u,  65u,  0u };
    if (has("cherry"))                            return { 182u, 219u,  97u, 182u, 219u,  97u,  6u };
    if (has("pale_garden"))                       return { 119u, 130u, 114u, 135u, 141u, 118u,  7u };
    if (has("meadow"))                            return { 131u, 187u, 109u,  99u, 169u,  72u,  5u };
    if (has("forest"))                            return { 121u, 192u,  90u,  89u, 174u,  48u,  0u };
    if (has("warm_ocean"))                        return { 142u, 185u, 113u, 113u, 167u,  77u,  2u };
    if (has("lukewarm_ocean"))                    return { 142u, 185u, 113u, 113u, 167u,  77u,  3u };
    if (has("cold_ocean"))                        return { 142u, 185u, 113u, 113u, 167u,  77u,  4u };
    return LiveBiomePalette{};
}

LiveBiomePalette ResolveBiomePaletteFromPtrSafe(const void* biomePtr, const BedrockStructOffsets& st) noexcept {
    if (!vibrantpt::core::IsLikelyUserPtr(biomePtr, 7u)) return LiveBiomePalette{};
    const BedrockHostApiV2* hostV2 = QueryHostApiV2Streamer();
    const uint32_t curPackEp = (hostV2 != nullptr && hostV2->GetBlockVisualEpoch != nullptr) ? hostV2->GetBlockVisualEpoch() : 0u;
    const uint64_t ep = g_BlockCacheEpoch.load(std::memory_order_acquire);
    if (g_LiveBiomePtrCacheEpoch != ep || g_LiveBiomePackEpoch != curPackEp) {
        g_LiveBiomePtrCache.clear();
        g_LiveBiomePtrCacheEpoch = ep;
        g_LiveBiomePackEpoch     = curPackEp;
    }
    if (auto it = g_LiveBiomePtrCache.find(biomePtr); it != g_LiveBiomePtrCache.end()) {
        return it->second;
    }

    LiveBiomePalette pal{};
    uint16_t biomeId = 0xFFFFu;
    __try {
        if (vibrantpt::core::IsReadableUserMemory(biomePtr, st.biomeNameDirect + 0x20u, 7u)) {
            biomeId = *reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(biomePtr) + 0x168u);
            const auto* bpDirect = static_cast<const uint8_t*>(biomePtr) + st.biomeNameDirect;
            const size_t bSize = *reinterpret_cast<const size_t*>(bpDirect + 16u);
            const size_t bRes  = *reinterpret_cast<const size_t*>(bpDirect + 24u);
            if (bSize >= 3u && bSize <= 64u && bRes >= bSize && bRes <= 256u) {
                const char* bChars = (bRes >= 16u)
                    ? *reinterpret_cast<const char* const*>(bpDirect)
                    : reinterpret_cast<const char*>(bpDirect);
                if (vibrantpt::core::IsReadableUserMemory(bChars, bSize, 0u)) {
                    char nameBuf[72]{};
                    std::memcpy(nameBuf, bChars, bSize);
                    nameBuf[bSize] = '\0';
                    std::string_view sv(nameBuf, bSize);
                    if (sv.size() > 10u && sv.substr(0u, 10u) == "minecraft:") sv.remove_prefix(10u);
                    pal = ResolveBiomePaletteFromName(sv);
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        pal = LiveBiomePalette{};
    }
    // Layer active resource-pack biome grass/foliage colormap from BedrockInjector BlockVisualRegistry!
    if (biomeId != 0xFFFFu && hostV2 != nullptr && hostV2->QueryBiomeVisualById != nullptr) {
        BedrockHostBiomeVisualV2 bv{};
        if (hostV2->QueryBiomeVisualById(biomeId, &bv) != 0) {
            if (bv.grassRgb24 != 0u) {
                pal.gr = static_cast<uint8_t>((bv.grassRgb24 >> 16u) & 0xFFu);
                pal.gg = static_cast<uint8_t>((bv.grassRgb24 >> 8u)  & 0xFFu);
                pal.gb = static_cast<uint8_t>( bv.grassRgb24         & 0xFFu);
            }
            if (bv.foliageRgb24 != 0u) {
                pal.fr = static_cast<uint8_t>((bv.foliageRgb24 >> 16u) & 0xFFu);
                pal.fg = static_cast<uint8_t>((bv.foliageRgb24 >> 8u)  & 0xFFu);
                pal.fb = static_cast<uint8_t>( bv.foliageRgb24         & 0xFFu);
            }
        }
    }
    if (g_LiveBiomePtrCache.size() > 512u) g_LiveBiomePtrCache.clear();
    g_LiveBiomePtrCache.emplace(biomePtr, pal);
    return pal;
}

// Reads real 3D Biome subchunk pointers from LevelChunk::mBiomes.mBiomeSubchunks (+0x440, verified on 1.26.7101.0)
// across the 4x4 biome quarts of a chunk (only 16 SafeGetElement lookups/chunk; replaces broken legacy 2D +0x240!).
bool TryReadChunk3dBiomeQuartsSafe(
    const void*                 lcPtr,
    const BedrockStructOffsets& st,
    int32_t                     sampleY,
    LiveBiomePalette            outQuarts[16]
) noexcept {
    if (!vibrantpt::core::IsLikelyUserPtr(lcPtr, 7u)) return false;
    __try {
        const auto* lc = static_cast<const uint8_t*>(lcPtr);
        const int32_t minY = *reinterpret_cast<const int32_t*>(lc + st.lcMin + 4u);
        const int32_t maxY = *reinterpret_cast<const int32_t*>(lc + st.lcMax + 4u);
        if (minY < -128 || maxY > 512 || maxY <= minY) return false;
        const int32_t clampedY  = std::clamp(sampleY, minY, maxY - 1);
        const int32_t rawSubIdx = (clampedY - minY) >> 4;
        if (rawSubIdx < 0) return false;

        const auto* vecPtr = lc + st.lcBiomeSubchunks;
        if (!vibrantpt::core::IsReadableUserMemory(vecPtr, 16u, 7u)) return false;
        const auto* beg = *reinterpret_cast<const void* const* const*>(vecPtr);
        const auto* end = *reinterpret_cast<const void* const* const*>(vecPtr + 8u);
        if (!vibrantpt::core::IsLikelyUserPtr(beg, 7u) || end <= beg) return false;
        const size_t cnt = static_cast<size_t>(end - beg);
        if (cnt == 0u || cnt > 48u) return false;

        size_t useSub = (static_cast<size_t>(rawSubIdx) < cnt) ? static_cast<size_t>(rawSubIdx) : (cnt - 1u);
        const void* biomeStor = nullptr;
        for (size_t s = useSub + 1u; s-- > 0u; ) {
            if (vibrantpt::core::IsReadableUserMemory(beg + s, 8u, 7u) && vibrantpt::core::IsLikelyUserPtr(beg[s], 7u)) {
                biomeStor = beg[s];
                break;
            }
        }
        if (biomeStor == nullptr) return false;

        const uint32_t ly = static_cast<uint32_t>(clampedY & 15);
        for (uint32_t qz = 0u; qz < 4u; ++qz) {
            const uint32_t lz = qz * 4u + 2u;
            for (uint32_t qx = 0u; qx < 4u; ++qx) {
                const uint32_t lx  = qx * 4u + 2u;
                const uint16_t idx = static_cast<uint16_t>((lx << 8u) | (lz << 4u) | ly);
                const void* elem   = SafeGetElement(biomeStor, idx, st.scsGetElementVidx);
                outQuarts[qz * 4u + qx] = ResolveBiomePaletteFromPtrSafe(elem, st);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void ApplyLiveBiomeTint(const LiveBiomePalette& pal, uint8_t tintMode, uint8_t& r, uint8_t& g, uint8_t& b) noexcept {
    if (tintMode == 3u) { r = 97u;  g = 153u; b = 97u;  return; } // spruce
    if (tintMode == 4u) { r = 128u; g = 167u; b = 85u;  return; } // birch
    if (tintMode == 1u) { r = pal.gr; g = pal.gg; b = pal.gb; }
    else if (tintMode == 2u) { r = pal.fr; g = pal.fg; b = pal.fb; }
}

bool CaptureLiveLodChunkSnapshot(
    void*                       chunkSrc,
    int32_t                     cx,
    int32_t                     cz,
    int32_t                     dimId,
    const BedrockStructOffsets& st,
    BedrockLodLiveChunkV1&      outSnap
) noexcept {
    std::shared_ptr<void> lc = SafeGetExistingChunk(chunkSrc, cx, cz, st.csGetExistingChunkVidx);
    if (!lc) return false;

    constexpr int32_t kMinSub = -4;
    constexpr int32_t kMaxSub = 19;
    constexpr int32_t kNumSub = kMaxSub - kMinSub + 1;
    const void* stor0[kNumSub]{};
    const void* stor1[kNumSub]{};
    int32_t minSub = kMaxSub;
    int32_t maxSub = kMinSub;
    int32_t dummyMin = -64;
    uint32_t subchunkMask = 0u;
    bool sawPlaceholderSubchunk = false;
    for (int32_t sy = kMinSub; sy <= kMaxSub; ++sy) {
        const void* s0 = ResolveSubChunkStorage(lc.get(), sy, st, dummyMin, 0u);
        const void* s1 = ResolveSubChunkStorage(lc.get(), sy, st, dummyMin, 1u);
        if (s0 != nullptr) {
            // Probe two opposite corners for Bedrock's unreceived client_request_placeholder_block subchunks
            const void* pA = SafeGetElement(s0, 0u, st.scsGetElementVidx);
            const void* pB = SafeGetElement(s0, static_cast<uint16_t>((15u << 8u) | (15u << 4u) | 15u), st.scsGetElementVidx);
            if ((pA != nullptr && ClassifyBlockForLiveLod(pA, st).specialKind == 4u) ||
                (pB != nullptr && ClassifyBlockForLiveLod(pB, st).specialKind == 4u)) {
                sawPlaceholderSubchunk = true;
                s0 = nullptr;
            }
        }
        if (s0 != nullptr || s1 != nullptr) {
            stor0[sy - kMinSub] = s0;
            stor1[sy - kMinSub] = s1;
            subchunkMask |= (1u << static_cast<uint32_t>(sy - kMinSub));
            if (sy < minSub) minSub = sy;
            if (sy > maxSub) maxSub = sy;
        }
    }
    // If any subchunk in this chunk is still a client placeholder (unreceived from server), abort without
    // poisoning dim_0.sqlite or g_LiveLodSubchunkMask so the chunk retries cleanly once delivered!
    if (sawPlaceholderSubchunk || minSub > maxSub || subchunkMask == 0u) return false;

    // Read real 3D biomes from LevelChunk::mBiomes.mBiomeSubchunks (+0x440) across the chunk's 4x4 biome quarts
    LiveBiomePalette biomeQuarts[16]{};
    const int32_t bioSampleY = std::clamp(maxSub * 16, -64, 319);
    TryReadChunk3dBiomeQuartsSafe(lc.get(), st, bioSampleY, biomeQuarts);

    // Universal Encrypted-Pack Fallback: sample live GPU-rendered grass & foliage sRGB from RenderDragonUnpackPass
    // (works even for AES-encrypted Marketplace packs like Actions & Stuff on Realms!).
    uint32_t livePackGrassRgb = 0u, livePackFolRgb = 0u;
    dxr::RenderDragonUnpackPass::TryGetLivePackColors(livePackGrassRgb, livePackFolRgb);

    outSnap.structSize   = sizeof(BedrockLodLiveChunkV1);
    outSnap.chunkX       = cx;
    outSnap.chunkZ       = cz;
    outSnap.dimId        = dimId;
    outSnap.subchunkMask = subchunkMask;
    outSnap.spanCount    = 0u;
    outSnap._pad0        = 0u;

    const bool isNether = (dimId == 1);
    const int32_t yMax  = std::min(maxSub * 16 + 15, isNether ? 121 : 319);
    const int32_t yMin  = minSub * 16;

    uint8_t torchLight[256]{};
    uint8_t torchCool[256]{};
    int16_t torchY[256]{};
    uint8_t pinkPetals[256]{};
    uint32_t validCols = 0u;

    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const uint32_t colIdx = static_cast<uint32_t>(z * 16 + x);
            outSnap.colOffsets[colIdx] = static_cast<uint16_t>(outSnap.spanCount);
            const LiveBiomePalette& bPal = biomeQuarts[((z >> 2) * 4) + (x >> 2)];

            BedrockLodLiveSpanV1 colSpans[12]{};
            uint32_t colSpanCount = 0u;
            bool     inSpan       = false;
            bool     inWater      = false;
            int32_t  curTop       = -64;
            int32_t  curBot       = -64;
            uint8_t  curFlags     = 0u;
            uint8_t  curBlk       = 0u;
            uint8_t  curMeta7     = 0u;
            uint8_t  curRes       = 0u;
            uint32_t curRgb24     = 0u;

            auto flushSpan = [&]() noexcept {
                if (!inSpan) return;
                inSpan = false;
                if (colSpanCount >= 12u) return;
                const int32_t cTop = std::clamp(curTop, -64, 384);
                const int32_t cBot = std::clamp(curBot, -64, cTop);
                BedrockLodLiveSpanV1 sp{};
                sp.yTop        = static_cast<int16_t>(cTop);
                sp.yBottom     = static_cast<int16_t>(cBot);
                sp.rgb24       = curRgb24;
                sp.flags       = curFlags;
                sp.blockLight4 = curBlk;
                sp.meta7       = inWater
                    ? static_cast<uint8_t>(std::clamp(cTop - cBot + 1, 1, 127))
                    : curMeta7;
                sp.reserved    = inWater ? static_cast<uint8_t>(bPal.waterTintIdx & 0x0Fu) : curRes;
                colSpans[colSpanCount++] = sp;
            };

            for (int32_t wy = yMax; wy >= yMin; --wy) {
                const int32_t si = (wy >> 4) - kMinSub;
                const void* s0 = (si >= 0 && si < kNumSub) ? stor0[si] : nullptr;
                const void* s1 = (si >= 0 && si < kNumSub) ? stor1[si] : nullptr;
                if (s0 == nullptr && s1 == nullptr) {
                    flushSpan();
                    wy = (wy & ~15); // Jump directly to bottom of empty subchunk
                    continue;
                }
                const uint16_t idx = static_cast<uint16_t>((x << 8) | (z << 4) | (wy & 15));
                const void* blk0 = (s0 != nullptr) ? SafeGetElement(s0, idx, st.scsGetElementVidx) : nullptr;
                LiveLodBlockVisual bv = ClassifyBlockForLiveLod(blk0, st);
                if (bv.specialKind == 4u) {
                    return false; // Unreceived client placeholder block encountered mid-chunk -> retry later!
                }

                // Thin emitters (torch/lantern/campfire/end_rod) stamp blockLight4 onto supporting span + 3x3 halo, NEVER directEmissive!
                if (bv.specialKind == 1u || bv.specialKind == 2u) {
                    flushSpan();
                    if (bv.blockLight4 > torchLight[colIdx]) {
                        torchLight[colIdx] = bv.blockLight4;
                        torchCool[colIdx]  = (bv.specialKind == 2u) ? 1u : 0u;
                        torchY[colIdx]     = static_cast<int16_t>(std::clamp(wy, -64, 384));
                    }
                    continue;
                }
                if (bv.specialKind == 3u) {
                    flushSpan();
                    pinkPetals[colIdx] = 1u;
                    continue;
                }
                if (bv.flags == 0u && s1 != nullptr) {
                    const void* blk1 = SafeGetElement(s1, idx, st.scsGetElementVidx);
                    if (blk1 != nullptr && (ClassifyBlockForLiveLod(blk1, st).flags & BEDROCK_LOD_LIVE_COL_FLAG_WATER) != 0u) {
                        bv.flags = BEDROCK_LOD_LIVE_COL_FLAG_WATER;
                    }
                }
                if (bv.flags == 0u) {
                    flushSpan();
                    continue;
                }

                const bool isW = (bv.flags & BEDROCK_LOD_LIVE_COL_FLAG_WATER) != 0u;
                if (isW) {
                    if (inSpan && inWater) {
                        curBot = wy;
                    } else {
                        flushSpan();
                        inSpan   = true;
                        inWater  = true;
                        curTop   = wy;
                        curBot   = wy;
                        curFlags = BEDROCK_LOD_LIVE_COL_FLAG_WATER;
                        curBlk   = 0u;
                        curMeta7 = 1u;
                        curRes   = static_cast<uint8_t>(bPal.waterTintIdx & 0x0Fu);
                        curRgb24 = 0x2D73D2u;
                    }
                    continue;
                }

                // Solid / foliage / emissive block
                if (inSpan && !inWater) {
                    curBot = wy;
                    if (bv.blockLight4 > curBlk) curBlk = bv.blockLight4;
                    // Once we hit deep solid bedrock/ground physically below sea level (curBot <= 64, >= 12 contiguous blocks),
                    // anchor foundation to -64 and stop scanning buried caves! NEVER anchor high sky structures (curBot > 64)!
                    if (dimId == 0 && curBot <= 64 && (curTop - curBot + 1) >= 12 &&
                        (curFlags & BEDROCK_LOD_LIVE_COL_FLAG_FOLIAGE) == 0u) {
                        curBot = -64;
                        flushSpan();
                        break;
                    }
                } else {
                    flushSpan();
                    uint8_t sr = bv.r, sg = bv.g, sb = bv.b;
                    if (bv.tintMode != 0u) {
                        ApplyLiveBiomeTint(bPal, bv.tintMode, sr, sg, sb);
                        // Universal Encrypted-Pack Override: if live GPU-rendered grass/foliage deviates significantly
                        // from vanilla biome tint (e.g. encrypted Actions & Stuff lime-yellow grass), match live pack!
                        const uint32_t liveRgb = (bv.tintMode == 1u) ? livePackGrassRgb
                                               : ((bv.tintMode == 2u) ? livePackFolRgb : 0u);
                        if (liveRgb != 0u) {
                            const int lr = static_cast<int>((liveRgb >> 16u) & 0xFFu);
                            const int lg = static_cast<int>((liveRgb >> 8u)  & 0xFFu);
                            const int lb = static_cast<int>( liveRgb         & 0xFFu);
                            const int diff = std::abs(lr - static_cast<int>(sr)) +
                                             std::abs(lg - static_cast<int>(sg)) +
                                             std::abs(lb - static_cast<int>(sb));
                            if (diff > 24) {
                                sr = static_cast<uint8_t>((lr * 17 + static_cast<int>(sr) * 3 + 10) / 20);
                                sg = static_cast<uint8_t>((lg * 17 + static_cast<int>(sg) * 3 + 10) / 20);
                                sb = static_cast<uint8_t>((lb * 17 + static_cast<int>(sb) * 3 + 10) / 20);
                            }
                        }
                    }
                    inSpan   = true;
                    inWater  = false;
                    curTop   = wy;
                    curBot   = wy;
                    curFlags = bv.flags;
                    curBlk   = bv.blockLight4;
                    curMeta7 = ((bv.flags & BEDROCK_LOD_LIVE_COL_FLAG_GRASS_SIDE) != 0u) ? 2u : 0u;
                    curRes   = 0u;
                    curRgb24 = (static_cast<uint32_t>(sr) << 16u) | (static_cast<uint32_t>(sg) << 8u) | static_cast<uint32_t>(sb);
                }
            }
            flushSpan();

            // Enforce Grounded Foundation Invariant (Overworld dim == 0):
            // Anchor a span to yBottom = -64 STRICTLY when physically touching sea-level/underground terrain (yBottom <= 64)!
            // Any sky structure, airship hull, bridge, or canopy with yBottom > 64 ALWAYS retains its exact [yBottom, yTop]!
            if (dimId == 0 && colSpanCount > 0u) {
                uint32_t foundationIdx = colSpanCount;
                for (uint32_t si = 0u; si < colSpanCount; ++si) {
                    const auto& sp = colSpans[si];
                    const bool isW = (sp.flags & BEDROCK_LOD_LIVE_COL_FLAG_WATER) != 0u;
                    const bool isF = (sp.flags & BEDROCK_LOD_LIVE_COL_FLAG_FOLIAGE) != 0u;
                    if (!isW && !isF && sp.yBottom <= 64) {
                        foundationIdx = si;
                        break;
                    }
                }
                if (foundationIdx < colSpanCount) {
                    colSpans[foundationIdx].yBottom = -64;
                    colSpanCount = foundationIdx + 1u; // Collapse invisible buried caves beneath primary ground foundation
                }
            }

            if (colSpanCount > 0u) {
                ++validCols;
                // Always reserve 1 span slot per remaining column so multi-deck airships NEVER exhaust the
                // 1536-span chunk cap and drop the grounded foundation of later columns!
                const uint32_t remainingCols = 255u - colIdx;
                const uint32_t availForCol   = (outSnap.spanCount + remainingCols < BEDROCK_LOD_LIVE_MAX_SPANS)
                    ? (BEDROCK_LOD_LIVE_MAX_SPANS - outSnap.spanCount - remainingCols)
                    : 1u;
                const uint32_t maxKeep = std::min<uint32_t>(colSpanCount, std::min<uint32_t>((dimId == 0) ? 6u : 8u, availForCol));
                for (uint32_t si = 0u; si < maxKeep && outSnap.spanCount < BEDROCK_LOD_LIVE_MAX_SPANS; ++si) {
                    outSnap.spans[outSnap.spanCount++] = colSpans[si];
                }
            }
        }
    }
    outSnap.colOffsets[256] = static_cast<uint16_t>(outSnap.spanCount);

    // Require at least half the 16x16 chunk to have valid non-placeholder terrain/water before publishing
    if (validCols < 128u || outSnap.spanCount == 0u) return false;

    // Stamp thin emitters (14..15) + soft 3x3 neighbor halo (12 cardinal / 10 diagonal) + pink_petals onto supporting solid spans
    // (NEVER setting BEDROCK_LOD_LIVE_COL_FLAG_DIRECT_EMISSIVE on thin point lights!)
    uint8_t haloL[256]{};
    uint8_t haloC[256]{};
    int16_t haloY[256]{};
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const uint32_t c = static_cast<uint32_t>(z * 16 + x);
            const uint8_t sl = torchLight[c];
            if (sl == 0u) continue;
            const uint8_t sc = torchCool[c];
            const int16_t sy = torchY[c];
            for (int dz = -1; dz <= 1; ++dz) {
                const int nz = z + dz;
                if (nz < 0 || nz >= 16) continue;
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = x + dx;
                    if (nx < 0 || nx >= 16) continue;
                    const uint32_t nc = static_cast<uint32_t>(nz * 16 + nx);
                    const uint8_t lvl = (dx == 0 && dz == 0) ? sl : ((dx == 0 || dz == 0) ? 12u : 10u);
                    if (lvl > haloL[nc]) { haloL[nc] = lvl; haloC[nc] = sc; haloY[nc] = sy; }
                }
            }
        }
    }
    for (uint32_t c = 0u; c < 256u; ++c) {
        const uint16_t beg = outSnap.colOffsets[c];
        const uint16_t end = outSnap.colOffsets[c + 1u];
        if (beg >= end) continue;
        if (pinkPetals[c] != 0u) {
            for (uint16_t si = beg; si < end; ++si) {
                auto& sp = outSnap.spans[si];
                if ((sp.flags & BEDROCK_LOD_LIVE_COL_FLAG_SOLID) == 0u) continue;
                uint8_t r = static_cast<uint8_t>((sp.rgb24 >> 16u) & 0xFFu);
                uint8_t g = static_cast<uint8_t>((sp.rgb24 >> 8u)  & 0xFFu);
                uint8_t b = static_cast<uint8_t>( sp.rgb24         & 0xFFu);
                r = static_cast<uint8_t>((int(r) * 35 + 244 * 65) / 100);
                g = static_cast<uint8_t>((int(g) * 35 + 167 * 65) / 100);
                b = static_cast<uint8_t>((int(b) * 35 + 193 * 65) / 100);
                sp.rgb24 = (static_cast<uint32_t>(r) << 16u) | (static_cast<uint32_t>(g) << 8u) | static_cast<uint32_t>(b);
                break;
            }
        }
        if (haloL[c] > 0u) {
            // Prefer the solid span directly supporting the torch/lantern Y; fall back to topmost solid span
            uint16_t targetIdx = end;
            int32_t  bestDist  = 9999;
            for (uint16_t si = beg; si < end; ++si) {
                const auto& sp = outSnap.spans[si];
                if ((sp.flags & BEDROCK_LOD_LIVE_COL_FLAG_SOLID) == 0u) continue;
                const int32_t d = std::abs(static_cast<int32_t>(haloY[c]) - static_cast<int32_t>(sp.yTop) - 1);
                if (d < bestDist) { bestDist = d; targetIdx = si; }
            }
            if (targetIdx < end && haloL[c] > outSnap.spans[targetIdx].blockLight4) {
                outSnap.spans[targetIdx].blockLight4 = haloL[c];
                if (haloC[c] != 0u) outSnap.spans[targetIdx].flags |= BEDROCK_LOD_LIVE_COL_FLAG_COOL_LIGHT;
                else                outSnap.spans[targetIdx].flags &= ~BEDROCK_LOD_LIVE_COL_FLAG_COOL_LIGHT;
            }
        }
    }
    return true;
}

} // namespace

std::string StandaloneChunkStreamer::SampleBiomeName(const float camPos[3]) noexcept {
    if (mDisabledByEnv.load(std::memory_order_relaxed) || camPos == nullptr) return {};
    if (!std::isfinite(camPos[0]) || !std::isfinite(camPos[1]) || !std::isfinite(camPos[2])) return {};
    // w49: Prefer Dimension::mChunkSource (full world) over RenderChunkBuilder::mLocalSource (tiny worker window)
    void* chunkSrc = g_ActiveDimChunkSource.load(std::memory_order_acquire);
    if (chunkSrc == nullptr) chunkSrc = g_FallbackChunkSource.load(std::memory_order_acquire);
    if (chunkSrc == nullptr) chunkSrc = g_LatestChunkSource.load(std::memory_order_acquire);
    if (chunkSrc == nullptr) return {};

    const int32_t bx = static_cast<int32_t>(std::floor(std::clamp(camPos[0], -30000000.0f, 30000000.0f)));
    const int32_t by = static_cast<int32_t>(std::floor(std::clamp(camPos[1], -512.0f, 4096.0f)));
    const int32_t bz = static_cast<int32_t>(std::floor(std::clamp(camPos[2], -30000000.0f, 30000000.0f)));
    std::shared_ptr<void> lc = SafeGetExistingChunk(chunkSrc, bx >> 4, bz >> 4, mStructs.csGetExistingChunkVidx);
    if (!lc) return {};

    char nameBuf[64]{};
    size_t nameLen = 0u;
    const int32_t clampedNethY = std::clamp(by, 8, 118);
    const int32_t tryYs[4] = { by, clampedNethY, 64, 36 };
    for (int yi = 0; yi < 4; ++yi) {
        if (TryReadBiomeNameFromChunk(lc.get(), bx, tryYs[yi], bz, mStructs, nameBuf, sizeof(nameBuf), nameLen) && nameLen > 0u) {
            return std::string(nameBuf, nameLen);
        }
    }
    return {};
}

void StandaloneChunkStreamer::Tick(const float camPos[3]) noexcept {
    static std::atomic<bool> sEvictCbRegistered{ false };
    if (!sEvictCbRegistered.exchange(true, std::memory_order_acq_rel)) {
        dxr::AccelerationStructureManager::SetSubchunkEvictedCallback(&OnSubchunkEvictedFromGpu);
    }
    if (mDisabledByEnv.load(std::memory_order_relaxed) || mBridge == nullptr || camPos == nullptr || vibrantpt::core::IsBypassToVibrantVisuals()) {
        return;
    }
    if (!std::isfinite(camPos[0]) || !std::isfinite(camPos[1]) || !std::isfinite(camPos[2])) {
        return;
    }
    // w49: Always prefer Dimension::mChunkSource (full dimension) so distant valley chunks stream lights without placing a block
    void* chunkSrc = g_FallbackChunkSource.load(std::memory_order_acquire);
    if (chunkSrc == nullptr) {
        chunkSrc = g_LatestChunkSource.load(std::memory_order_acquire);
    }
    if (chunkSrc == nullptr) {
        ++mZeroTickCount;
        if (mZeroTickCount >= 10u && !mLoggedDiag && mLogFn != nullptr) {
            mLoggedDiag = true;
            char dbuf[192]{};
            std::snprintf(
                dbuf, sizeof(dbuf),
                "[STANDALONE_CHUNKS_DIAG] chunkSrc=0000000000000000 dirty=0 buildHits=%u lastErr=-1",
                g_BuildHits.load(std::memory_order_relaxed)
            );
            mLogFn(dbuf);
        }
        return;
    }

    const float clampedX = std::clamp(camPos[0], -30000000.0f, 30000000.0f);
    const float clampedY = std::clamp(camPos[1], -512.0f, 4096.0f);
    const float clampedZ = std::clamp(camPos[2], -30000000.0f, 30000000.0f);
    const int32_t camCx = static_cast<int32_t>(std::floor(clampedX / 16.0f));
    const int32_t camCy = static_cast<int32_t>(std::floor(clampedY / 16.0f));
    const int32_t camCz = static_cast<int32_t>(std::floor(clampedZ / 16.0f));
    g_CamSubX.store(camCx, std::memory_order_relaxed);
    g_CamSubY.store(camCy, std::memory_order_relaxed);
    g_CamSubZ.store(camCz, std::memory_order_relaxed);
    g_CamBlkX.store(static_cast<int32_t>(std::floor(clampedX)), std::memory_order_relaxed);
    g_CamBlkZ.store(static_cast<int32_t>(std::floor(clampedZ)), std::memory_order_relaxed);

    // w39/w73: Reset stale subchunks from prior world/dimension immediately on menu exit, chunkSource change, or long teleport.
    const uint64_t hookResetEpoch = mBridge->WorldResetEpoch();
    const bool     epochReset     = (hookResetEpoch != mLastWorldResetEpoch);
    if (epochReset) {
        mLastWorldResetEpoch = hookResetEpoch;
    }
    const bool bigJump = g_HasSeededOnce &&
        (std::llabs(static_cast<int64_t>(camCx) - static_cast<int64_t>(mLastSeedCx)) > 16 ||
         std::llabs(static_cast<int64_t>(camCz) - static_cast<int64_t>(mLastSeedCz)) > 16);
    const bool streamerReset = g_WorldResetPending.exchange(false, std::memory_order_acq_rel) || bigJump;
    if (epochReset || streamerReset) {
        std::vector<SubchunkKey> stale;
        {
            std::lock_guard<std::mutex> lk(g_QueueMutex);
            stale.reserve(g_BuiltSet.size());
            for (const auto& sk : g_BuiltSet) stale.push_back(sk);
            g_DirtyQueue.clear();
            g_QueuedSet.clear();
            g_BuiltSet.clear();
            g_EmptyBuildCounts.clear();
            g_EmptyRetryFrame.clear();
            g_SettledEmptySet.clear();
            g_BlockEditKeys.clear();
            g_NearResetRetriedSet.clear();
            g_NearResetRetryQueue.clear();
            g_TicksSinceWorldReset = 0u;
            g_DetectedNativeChunks.store(16.0f, std::memory_order_relaxed);
            g_BuildWindowMaxChunks.store(0.0f, std::memory_order_relaxed);
            g_NatDistProbeTicks = 0u;
            interop::InteropHost::Instance().SetDetectedNativeDistBlocks(256.0f);
        }
        {
            std::lock_guard<std::mutex> llk(g_LiveLodMutex);
            g_LiveLodQueue.clear();
            g_LiveLodQueuedSet.clear();
            g_LiveLodSubchunkMask.clear();
        }
        g_BlockCacheEpoch.fetch_add(1ull, std::memory_order_acq_rel);
        g_VoxelSliceCache.clear();
        g_BuiltStorPtr.clear();
        ResetVoxelOwnershipTable();
        dxr::RenderDragonUnpackPass::ClearVoxelBlockIdVolume();
        for (const auto& sk : stale) {
            mBridge->RemoveSubchunk(sk.cx, sk.cy, sk.cz);
        }
        if (streamerReset && !epochReset) {
            mBridge->ResetWorldRenderState(bigJump ? "teleport_jump" : "dimension_or_world_change");
            mLastWorldResetEpoch = mBridge->WorldResetEpoch();
        }
        g_HasSeededOnce = false;
        g_LastSeedCy    = 0x7FFFFFFF;
        mStreamedCount.store(0u, std::memory_order_relaxed);
        g_EditDiagLogs.store(0u, std::memory_order_relaxed);
        if (mLogFn != nullptr && !stale.empty()) {
            char rbuf[160]{};
            std::snprintf(rbuf, sizeof(rbuf), "[STANDALONE_CHUNKS] World/dimension reset: evicted %zu stale subchunks", stale.size());
            mLogFn(rbuf);
        }
    }

    ++g_TicksSinceWorldReset;
    // Live R_native tracking: probe 4 cardinal ChunkSource rays every ~0.5s + combine with build peak window
    if (chunkSrc != nullptr && (++g_NatDistProbeTicks >= 30u || g_TicksSinceWorldReset == 5u)) {
        g_NatDistProbeTicks = 0u;
        auto probeRay = [&](int ddx, int ddz) noexcept -> int {
            int furthest = 0;
            for (int r = 6; r <= 64; r += 4) {
                if (SafeGetExistingChunk(chunkSrc, camCx + ddx * r, camCz + ddz * r, mStructs.csGetExistingChunkVidx)) {
                    furthest = r;
                } else if (furthest > 0) {
                    break;
                }
            }
            if (furthest > 0) {
                for (int r = furthest + 1; r <= std::min(furthest + 3, 64); ++r) {
                    if (SafeGetExistingChunk(chunkSrc, camCx + ddx * r, camCz + ddz * r, mStructs.csGetExistingChunkVidx)) {
                        furthest = r;
                    } else {
                        break;
                    }
                }
            }
            return furthest;
        };
        int rays[4] = {
            probeRay(1, 0), probeRay(-1, 0),
            probeRay(0, 1), probeRay(0, -1)
        };
        int validRays[4]{};
        int validCount = 0;
        for (int ri = 0; ri < 4; ++ri) {
            if (rays[ri] >= 5) validRays[validCount++] = rays[ri];
        }
        int baseRay = 0;
        if (validCount > 0) {
            std::sort(validRays, validRays + validCount);
            // Use minimum (or 2nd-smallest if 1 cardinal ray hits an unexplored void/border)
            // so lazily unloaded trailing chunks behind the player during flight never inflate rNat!
            int picked = (validCount >= 3 && validRays[0] < 6) ? validRays[1] : validRays[0];
            // Subtract 1 chunk for Bedrock's unmeshed ChunkSource border ring
            baseRay = std::max(6, picked - 1);
        }
        const float buildPeak = g_BuildWindowMaxChunks.exchange(0.0f, std::memory_order_relaxed);
        float obs = static_cast<float>(baseRay);
        if (obs < 6.0f && buildPeak >= 6.0f) {
            obs = buildPeak;
        } else if (obs >= 6.0f && buildPeak >= 6.0f) {
            obs = std::min(std::max(obs, buildPeak), static_cast<float>(baseRay) + 1.0f);
        }
        if (obs >= 6.0f && obs <= 64.0f) {
            const float prev = g_DetectedNativeChunks.load(std::memory_order_relaxed);
            const float next = (obs > prev)
                ? (prev * 0.72f + obs * 0.28f)
                : (prev * 0.80f + obs * 0.20f);
            const float clamped = std::clamp(next, 6.0f, 64.0f);
            g_DetectedNativeChunks.store(clamped, std::memory_order_relaxed);
            interop::InteropHost::Instance().SetDetectedNativeDistBlocks(clamped * 16.0f);
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_QueueMutex);
        while (!g_NearResetRetryQueue.empty() && g_NearResetRetryQueue.front().dueTick <= g_TicksSinceWorldReset) {
            const SubchunkKey rk = g_NearResetRetryQueue.front().key;
            g_NearResetRetryQueue.pop_front();
            if (g_BuiltSet.find(rk) == g_BuiltSet.end() && g_QueuedSet.find(rk) == g_QueuedSet.end() &&
                g_DirtyQueue.size() < 8192u) {
                g_QueuedSet.insert(rk);
                g_DirtyQueue.push_front(rk);
            }
        }
    }

    const auto rtCfg = core::SettingsStore::Instance().Snapshot();
    const bool isLowVramTier = rtCfg.simulate4GbVram || (interop::InteropHost::Instance().VramTier() != 0u);
    const int kRad = (rtCfg.rtChunkDistance > 0) ? std::clamp(rtCfg.rtChunkDistance, 8, 32) : (isLowVramTier ? 9 : 11);
    const int kEvictRad = kRad + 2;
    const int kSwapRad  = std::min(kRad, 10);
    static int sPrevRtRad = -1;
    const bool radChanged = (sPrevRtRad != kRad);
    if (radChanged) sPrevRtRad = kRad;
    static uint32_t sReseedTickCounter = 0u;
    const bool movedChunk = (radChanged || !g_HasSeededOnce || camCx != mLastSeedCx || camCy != g_LastSeedCy || camCz != mLastSeedCz);
    bool periodicRetry = false;
    if (!movedChunk && (++sReseedTickCounter >= 90u)) {
        sReseedTickCounter = 0u;
        std::lock_guard<std::mutex> lk(g_QueueMutex);
        periodicRetry = (g_DirtyQueue.size() < 64u);
    }
    if (movedChunk || periodicRetry) {
        if (movedChunk) {
            sReseedTickCounter = 0u;
            g_HasSeededOnce = true;
            mLastSeedCx     = camCx;
            g_LastSeedCy    = camCy;
            mLastSeedCz     = camCz;
            std::vector<SubchunkKey> farEvict;
            {
                std::lock_guard<std::mutex> lk(g_QueueMutex);
                for (auto it = g_BuiltSet.begin(); it != g_BuiltSet.end(); ) {
                    if (std::llabs(static_cast<int64_t>(it->cx) - static_cast<int64_t>(camCx)) > kEvictRad ||
                        std::llabs(static_cast<int64_t>(it->cz) - static_cast<int64_t>(camCz)) > kEvictRad) {
                        farEvict.push_back(*it); g_EmptyBuildCounts.erase(*it); g_EmptyRetryFrame.erase(*it);
                        it = g_BuiltSet.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (const auto& sk : farEvict) {
                g_VoxelSliceCache.erase(sk);
                g_BuiltStorPtr.erase(sk);
                mBridge->RemoveSubchunk(sk.cx, sk.cy, sk.cz);
            }
            // w56: O(1) slot-owner check over local +/-7 (only hashes on actual toroidal slot miss, zero full-cache scan!)
            for (int vx = -7; vx <= 7; ++vx) {
                const int32_t cx = camCx + vx;
                const uint32_t sx = static_cast<uint32_t>(cx) & 15u;
                for (int vz = -7; vz <= 7; ++vz) {
                    const int32_t cz = camCz + vz;
                    const uint32_t sz = static_cast<uint32_t>(cz) & 15u;
                    for (int vy = -3; vy <= 3; ++vy) {
                        const int32_t cy = camCy + vy;
                        if (cy < -4 || cy > 19) continue;
                        const auto& own = g_VoxelSlotOwners[sx][static_cast<uint32_t>(cy) & 15u][sz];
                        if (own.cx == cx && own.cy == cy && own.cz == cz) continue;
                        auto vit = g_VoxelSliceCache.find(SubchunkKey{ cx, cy, cz });
                        if (vit != g_VoxelSliceCache.end()) {
                            TrySubmitLocalVoxelSlice(vit->first, vit->second.data, false);
                        }
                    }
                }
            }
            // A2: Evict distant sent live-LOD entries and enqueue r<=8 spiral for live client RAM capture (Realms + local)
            if (interop::InteropHost::Instance().WantsLiveChunkSnapshots()) {
                {
                    std::lock_guard<std::mutex> llk(g_LiveLodMutex);
                    for (auto it = g_LiveLodSubchunkMask.begin(); it != g_LiveLodSubchunkMask.end(); ) {
                        if (std::llabs(static_cast<int64_t>(it->first.cx) - static_cast<int64_t>(camCx)) > 20 ||
                            std::llabs(static_cast<int64_t>(it->first.cz) - static_cast<int64_t>(camCz)) > 20) {
                            it = g_LiveLodSubchunkMask.erase(it);
                        } else {
                            ++it;
                        }
                    }
                }
                for (int r = 0; r <= 8; ++r) {
                    for (int dx = -r; dx <= r; ++dx) {
                        for (int dz = -r; dz <= r; ++dz) {
                            if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                            EnqueueLiveLodChunk(camCx + dx, camCz + dz, false);
                        }
                    }
                }
            }
        }
        if (periodicRetry) {
            // w56: Lightweight 1/8-striped r<=10 storage-swap sweep (low CPU, still catches far deserialized chunks)
            static uint32_t sSwapStripe = 0u;
            const uint32_t stripe = (sSwapStripe++) & 7u;
            int32_t dummyMinY = -64;
            for (int dx = -kSwapRad; dx <= kSwapRad; ++dx) {
                if ((static_cast<uint32_t>(dx + 16) & 7u) != stripe) continue;
                for (int dz = -kSwapRad; dz <= kSwapRad; ++dz) {
                    std::shared_ptr<void> lcChk = SafeGetExistingChunk(chunkSrc, camCx + dx, camCz + dz, mStructs.csGetExistingChunkVidx);
                    if (!lcChk) continue;
                    for (int dy = -3; dy <= 2; ++dy) {
                        const int32_t sy = camCy + dy;
                        if (sy < -4 || sy > 19) continue;
                        const SubchunkKey ck{ camCx + dx, sy, camCz + dz };
                        auto sit = g_BuiltStorPtr.find(ck);
                        if (sit == g_BuiltStorPtr.end()) continue;
                        const void* liveStor = ResolveSubChunkStorage(lcChk.get(), sy, mStructs, dummyMinY, 0u);
                        if (liveStor != nullptr && liveStor != sit->second) {
                            EnqueueSubchunk(ck.cx, ck.cy, ck.cz, true);
                        }
                    }
                }
            }
        }
        const int32_t minSy = std::max(-4, std::min(camCy - 6, 2));
        const int32_t maxSy = std::min(19, camCy + 4);
        std::lock_guard<std::mutex> lk(g_QueueMutex);
        ++g_EmptyRetryTick;
        auto canQueue = [&](const SubchunkKey& sk) noexcept -> bool {
            if (g_BuiltSet.find(sk) != g_BuiltSet.end() || g_QueuedSet.find(sk) != g_QueuedSet.end() ||
                g_SettledEmptySet.find(sk) != g_SettledEmptySet.end()) return false;
            auto eit = g_EmptyBuildCounts.find(sk);
            if (eit != g_EmptyBuildCounts.end() && eit->second >= 4u) return false;
            auto rit = g_EmptyRetryFrame.find(sk);
            if (rit != g_EmptyRetryFrame.end() && g_EmptyRetryTick < rit->second) return false;
            return g_DirtyQueue.size() < 8192u;
        };
        for (int r = 2; r >= 0; --r) {
            for (int dx = -r; dx <= r; ++dx) {
                for (int dz = -r; dz <= r; ++dz) {
                    if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                    for (int dy = -5; dy <= 2; ++dy) {
                        const int32_t sy = camCy + dy;
                        if (sy < -8 || sy > 24) continue;
                        const SubchunkKey k{ camCx + dx, sy, camCz + dz };
                        if (canQueue(k)) {
                            g_QueuedSet.insert(k);
                            g_DirtyQueue.push_front(k);
                        }
                    }
                    // w85: Ensure bedrock-floor subchunks (Y=-64..-1, e.g. beacons buried at Y=-58) stream right below player
                    for (int32_t sy = -4; sy <= -1; ++sy) {
                        const SubchunkKey k{ camCx + dx, sy, camCz + dz };
                        if (canQueue(k)) {
                            g_QueuedSet.insert(k);
                            g_DirtyQueue.push_back(k);
                        }
                    }
                }
            }
        }
        for (int r = 0; r <= kRad; ++r) {
            for (int dx = -r; dx <= r; ++dx) {
                for (int dz = -r; dz <= r; ++dz) {
                    if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                    for (int32_t sy = minSy; sy <= maxSy; ++sy) {
                        const SubchunkKey k{ camCx + dx, sy, camCz + dz };
                        if (canQueue(k)) {
                            g_QueuedSet.insert(k);
                            g_DirtyQueue.push_back(k);
                        }
                    }
                }
            }
        }
    }

    LARGE_INTEGER t0{};
    QueryPerformanceCounter(&t0);

    size_t pendingDirty = 0u;
    {
        std::lock_guard<std::mutex> lk(g_QueueMutex);
        pendingDirty = g_DirtyQueue.size();
    }
    const uint32_t maxPerTick = (pendingDirty > 48u) ? 96u : 24u;
    uint32_t processed = 0u;

    while (processed < maxPerTick) {
        SubchunkKey key{};
        bool        isBlockEdit = false;
        {
            std::lock_guard<std::mutex> lk(g_QueueMutex);
            if (g_DirtyQueue.empty()) break;
            key = g_DirtyQueue.front();
            g_DirtyQueue.pop_front();
            g_QueuedSet.erase(key);
            isBlockEdit = (g_BlockEditKeys.erase(key) > 0u);
        }

        BridgeSubchunkMesh mesh{};
        if (BuildSubchunkMesh(chunkSrc, key, mStructs, mesh)) {
            mesh.fromBlockEdit = isBlockEdit;
            const bool hasData = !mesh.opaqueVerts.empty() || !mesh.cutoutVerts.empty() ||
                                 !mesh.waterVerts.empty() || !mesh.emissiveLights.empty();
            {
                std::lock_guard<std::mutex> lk(g_QueueMutex);
                if (hasData) {
                    g_BuiltSet.insert(key);
                    g_EmptyBuildCounts.erase(key);
                    g_EmptyRetryFrame.erase(key);
                } else {
                    const bool nearCam = (std::abs(key.cx - camCx) <= 2 && std::abs(key.cz - camCz) <= 2);
                    if (nearCam && g_TicksSinceWorldReset <= 120u && g_NearResetRetriedSet.insert(key).second) {
                        // w84: Allow one deferred retry (~15 ticks later) for near-camera subchunks during initial world load
                        g_NearResetRetryQueue.push_back(NearResetRetryItem{ key, g_TicksSinceWorldReset + 15u });
                    } else {
                        // w47/w64: Exponential cooldown for empty subchunks (prevents 3.6ms idle CPU burn while keeping flight streaming instant).
                        uint8_t& cnt = g_EmptyBuildCounts[key];
                        if (cnt < 250u) ++cnt;
                        if (cnt >= 4u) g_SettledEmptySet.insert(key);
                        const uint32_t jitter = (static_cast<uint32_t>(key.cx * 73856093 ^ key.cy * 19349663 ^ key.cz * 83492791)) & 63u;
                        g_EmptyRetryFrame[key] = g_EmptyRetryTick + std::min<uint32_t>(600u, 30u << std::min<uint8_t>(cnt, 4u)) + jitter;
                    }
                }
            }
            if (hasData) {
                if (!mLoggedFirstMesh.load(std::memory_order_relaxed) &&
                    !mLoggedFirstMesh.exchange(true, std::memory_order_acq_rel) && mLogFn != nullptr) {
                    char buf[224]{};
                    std::snprintf(
                        buf, sizeof(buf),
                        "[STANDALONE_CHUNKS] First subchunk streamed! (%d,%d,%d) opqV=%zu cutV=%zu watV=%zu emit=%zu",
                        mesh.cx, mesh.cy, mesh.cz,
                        mesh.opaqueVerts.size(), mesh.cutoutVerts.size(),
                        mesh.waterVerts.size(), mesh.emissiveLights.size()
                    );
                    mLogFn(buf);
                }
                mBridge->SubmitSubchunkMesh(std::move(mesh));
                mStreamedCount.fetch_add(1u, std::memory_order_relaxed);
                // Notify live-LOD subchunk-bitmask tracker so newly streamed upper airship/tree subchunks trigger re-capture!
                EnqueueLiveLodChunk(key.cx, key.cz, isBlockEdit, key.cy);
            } else if (isBlockEdit) {
                mBridge->RemoveSubchunk(key.cx, key.cy, key.cz, true);
            }
        } else {
            g_LastBuildErr.store(1, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lk(g_QueueMutex);
            uint8_t& cnt = g_EmptyBuildCounts[key];
            if (cnt < 250u) ++cnt;
            const uint32_t jitter = (static_cast<uint32_t>(key.cx * 73856093 ^ key.cy * 19349663 ^ key.cz * 83492791)) & 63u;
            g_EmptyRetryFrame[key] = g_EmptyRetryTick + std::min<uint32_t>(600u, 30u << std::min<uint8_t>(cnt, 4u)) + jitter;
        }

        ++processed;
        LARGE_INTEGER tNow{};
        QueryPerformanceCounter(&tNow);
        const double elapsedMs = static_cast<double>(tNow.QuadPart - t0.QuadPart) * mQpcToMs;
        // w65: Tighter steady-state CPU budget (1.2ms) with 3.6ms initial-load burst
        if (elapsedMs >= ((pendingDirty > 96u) ? 3.6 : 1.2)) break;
    }

    // A1: Throttled live client LevelChunk RAM capture for BedrockLOD (Realms + local, <=6 chunks, <0.25ms/tick)
    // Reusable thread_local buffer prevents stack overflow and eliminates per-chunk heap allocations.
    if (chunkSrc != nullptr && interop::InteropHost::Instance().WantsLiveChunkSnapshots()) {
        // One-shot per world: once live GPU-rendered encrypted-pack grass/foliage albedo arrives (~1s after world load),
        // re-queue any chunks captured during the first second so spawn chunks match encrypted packs 1:1 too!
        const uint64_t curRecapEpoch = mLastWorldResetEpoch + 1ull;
        if (mLastLivePackRecapEpoch != curRecapEpoch) {
            uint32_t liveG = 0u, liveF = 0u;
            if (dxr::RenderDragonUnpackPass::TryGetLivePackColors(liveG, liveF) && (liveG != 0u || liveF != 0u)) {
                mLastLivePackRecapEpoch = curRecapEpoch;
                size_t requeued = 0u;
                {
                    std::lock_guard<std::mutex> llk(g_LiveLodMutex);
                    for (const auto& [ck, _] : g_LiveLodSubchunkMask) {
                        if (requeued >= 192u) break;
                        if (g_LiveLodQueuedSet.insert(ck).second) {
                            g_LiveLodQueue.push_back(ck);
                            ++requeued;
                        }
                    }
                }
                if (mLogFn != nullptr) {
                    char lpbuf[192]{};
                    std::snprintf(lpbuf, sizeof(lpbuf),
                                  "[LIVE_PACK_COLOR] Locked GPU pack grass=0x%06X foliage=0x%06X (re-queued %zu spawn chunks)",
                                  liveG, liveF, requeued);
                    mLogFn(lpbuf);
                }
            }
        }
        LARGE_INTEGER tLod0{};
        QueryPerformanceCounter(&tLod0);
        const int32_t dimId = static_cast<int32_t>(core::SettingsStore::Instance().Telemetry().activeDimensionId);
        static thread_local std::unique_ptr<BedrockLodLiveChunkV1> tlSnap;
        if (!tlSnap) tlSnap = std::make_unique<BedrockLodLiveChunkV1>();
        for (uint32_t lodDone = 0u; lodDone < 6u; ++lodDone) {
            Chunk2DKey ck{};
            {
                std::lock_guard<std::mutex> llk(g_LiveLodMutex);
                if (g_LiveLodQueue.empty()) break;
                ck = g_LiveLodQueue.front();
                g_LiveLodQueue.pop_front();
                g_LiveLodQueuedSet.erase(ck);
            }
            if (CaptureLiveLodChunkSnapshot(chunkSrc, ck.cx, ck.cz, dimId, mStructs, *tlSnap)) {
                interop::InteropHost::Instance().NotifyLiveChunkSnapshot(*tlSnap);
                std::lock_guard<std::mutex> llk(g_LiveLodMutex);
                g_LiveLodSubchunkMask[ck] = tlSnap->subchunkMask;
            }
            LARGE_INTEGER tLodNow{};
            QueryPerformanceCounter(&tLodNow);
            if (static_cast<double>(tLodNow.QuadPart - tLod0.QuadPart) * mQpcToMs >= 0.22) break;
        }
    }

    if (mStreamedCount.load(std::memory_order_relaxed) == 0u) {
        ++mZeroTickCount;
        if (mZeroTickCount >= 10u && !mLoggedDiag && mLogFn != nullptr) {
            mLoggedDiag = true;
            size_t dirtySz = 0u;
            {
                std::lock_guard<std::mutex> lk(g_QueueMutex);
                dirtySz = g_DirtyQueue.size();
            }
            char dbuf[192]{};
            std::snprintf(
                dbuf, sizeof(dbuf),
                "[STANDALONE_CHUNKS_DIAG] chunkSrc=%p dirty=%zu buildHits=%u lastErr=%d",
                chunkSrc, dirtySz, g_BuildHits.load(std::memory_order_relaxed),
                g_LastBuildErr.load(std::memory_order_relaxed)
            );
            mLogFn(dbuf);
        }
    }

    LARGE_INTEGER tEnd{};
    QueryPerformanceCounter(&tEnd);
    const double totalMs = static_cast<double>(tEnd.QuadPart - t0.QuadPart) * mQpcToMs;
    mBridge->RecordStreamerMs(totalMs);
}

} // namespace vibrantpt::standalone
