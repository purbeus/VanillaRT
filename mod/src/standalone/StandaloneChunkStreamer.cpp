#include "standalone/StandaloneChunkStreamer.h"
#include "EmissivePalette.h"

#include <MinHook.h>
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <string_view>

namespace vanillart::standalone {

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
    uint8_t voxelClass    = 0u; // 0=air, 1=opaque, 2=cutout, 3=water
    uint8_t matId         = 0u;
    uint8_t isEmissive    = 0u;
    uint8_t isSmallEmit   = 0u;
    float   radiance[3]{};
    float   radius        = 12.0f;
    uint32_t blockTypeId  = 0u;
};

using FnRenderChunkBuilderBuild = void(__fastcall*)(
    void* self, void* renderChunkGeometry, bool a3, int a4, bool a5, const void* a6
);
using FnGetExistingChunk = void(__fastcall*)(
    void* chunkSource, std::shared_ptr<void>* outChunk, const int32_t chunkPos[2]
);
using FnGetElement = const void*(__fastcall*)(const void* storage, uint16_t index);

FnRenderChunkBuilderBuild g_OrigRenderChunkBuilderBuild = nullptr;
void*                     g_BuildHookTarget            = nullptr;
BedrockStructOffsets      g_Structs{};
void (*g_LogFn)(const char*) = nullptr;
std::atomic<void*>        g_LatestChunkSource{ nullptr };
std::atomic<void*>        g_FallbackChunkSource{ nullptr };
std::atomic<uint32_t>     g_BuildHits{ 0u };
std::atomic<int>          g_LastBuildErr{ 0 };

std::mutex                                          g_QueueMutex;
std::deque<SubchunkKey>                             g_DirtyQueue;
std::unordered_set<SubchunkKey, SubchunkKeyHash>    g_QueuedSet;
std::unordered_set<SubchunkKey, SubchunkKeyHash>    g_BuiltSet;
std::unordered_map<const void*, CachedBlockInfo>    g_BlockCache;

void EnqueueSubchunk(int32_t cx, int32_t cy, int32_t cz, bool urgent) noexcept {
    if (cy < -8 || cy > 24) return;
    const SubchunkKey k{ cx, cy, cz };
    std::lock_guard<std::mutex> lk(g_QueueMutex);
    if (g_QueuedSet.find(k) != g_QueuedSet.end()) return;
    if (g_DirtyQueue.size() >= 2048u) return;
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
        const auto* cd  = blk + st.blkCachedCompData;
        outIsFull        = (*reinterpret_cast<const uint8_t*>(cd + st.bcddIsFullBlock)) != 0u;
        outIsOpaqueFull  = (*reinterpret_cast<const uint8_t*>(cd + st.bcddIsOpaqueFullBlock)) != 0u;
        outLightEmission = (*reinterpret_cast<const uint8_t*>(cd + st.bcddLightEmission)) & 0x0Fu;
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
        (typeName.empty() && !isFull && !isOpaqueFull && lightEmission == 0u)) {
        info.voxelClass = 0u;
        g_BlockCache.emplace(blkPtr, info);
        return info;
    }

    const bool isWaterBlk = has("water") && !has("waterlily") && !has("lily_pad");
    const bool isSolidGround = has("grass_block") || has("grass_path") || has("dirt_path") ||
                               has("podzol") || has("mycelium") || has("moss_block") ||
                               has("farmland") || has("mud") || has("packed_ice") || has("blue_ice");
    const bool isTinyNonOccluding =
        has("short_grass") || has("tall_grass") || has("tallgrass") || has("fern") ||
        has("flower") || has("dandelion") || has("poppy") || has("orchid") || has("allium") ||
        has("bluet") || has("tulip") || has("daisy") || has("cornflower") || has("wither_rose") ||
        has("pink_petals") || has("wildflowers") || has("leaf_litter") || has("bush") ||
        has("mushroom") || has("fungus") || has("roots") || has("sprouts") || has("seagrass") ||
        has("kelp") || has("coral_fan") || has("rail") || has("torch") || has("candle") ||
        has("sea_pickle") || has("glow_lichen") || has("snow_layer") || has("carpet") ||
        has("pressure_plate") || has("button") || has("lever") || has("redstone_wire") ||
        has("tripwire") || has("glass") || has("sign") || has("banner") || has("waterlily") ||
        has("lily_pad") || has("moss_carpet");

    if (isWaterBlk) {
        info.voxelClass = 3u;
        info.matId      = 2u;
    } else if (isSolidGround) {
        info.voxelClass = 1u;
        info.matId      = (has("grass_block") || has("moss_block")) ? 3u : (has("ice") ? 15u : 7u);
    } else if (isTinyNonOccluding) {
        // Non-occluding ground flora/decals/glass: skip 1x1x1 shadow box; emissives still register below.
        info.voxelClass = 0u;
        info.matId      = 0u;
    } else if (has("leaves") || has("vine") || has("sapling") || has("fence") || has("bars") ||
               has("door") || has("trapdoor") || has("bamboo") || has("azalea") || has("lantern") ||
               has("crop") || has("wheat") || has("cane") || has("reeds") || has("chain") ||
               has("web") || has("ladder") || has("campfire") || has("cactus")) {
        info.voxelClass = 2u;
        info.matId      = (has("leaves") || has("vine") || has("azalea") || has("bamboo")) ? 1u : 0u;
    } else if (isOpaqueFull || isFull || has("stone") || has("dirt") || has("sand") || has("log") ||
               has("planks") || has("ore") || has("brick") || has("deepslate") || has("netherrack") ||
               has("obsidian") || has("wood") || has("terracotta") || has("concrete") || has("wool") ||
               has("ice") || has("snow") || has("clay") || has("gravel") || has("bedrock")) {
        info.voxelClass = 1u;
        info.matId      = has("sand") ? 12u : (has("deepslate") ? 6u : (has("snow") ? 15u : (has("log") || has("planks") || has("wood") ? 4u : 8u)));
    } else {
        info.voxelClass = 0u;
        info.matId      = 0u;
    }

    if (has("torch") || has("lantern") || has("glowstone") ||
        has("sea_lantern") || has("lava") || has("magma") || has("shroomlight") ||
        has("froglight") || has("campfire") || has("soul_fire") || has("beacon") ||
        has("end_rod") || has("portal") || has("crying_obsidian") || has("redstone_lamp") ||
        has("candle") || has("jack_o_lantern") || has("lit_pumpkin") || has("conduit") ||
        has("respawn_anchor") || has("sea_pickle") || has("glow_lichen") ||
        has("cave_vines") || has("glow_berries") || has("copper_bulb") ||
        has("creaking_heart") || has("eyeblossom") || has("firefly_bush")) {
        static std::atomic<uint32_t> s_EmitLogCount{ 0u };
        if (s_EmitLogCount.fetch_add(1u, std::memory_order_relaxed) < 5u && g_LogFn != nullptr) {
            char ebuf[320]{};
            std::snprintf(ebuf, sizeof(ebuf), "[STANDALONE_EMIT] name=\"%s\" rawEmit=%u", nameBuf, static_cast<unsigned>(lightEmission));
            g_LogFn(ebuf);
        }
        const RevoxEmitterSpec spec = LookupRevoxEmitter(typeName, lightEmission, isOpaqueFull || info.voxelClass == 3u);
        info.isEmissive  = 1u;
        info.isSmallEmit = spec.smallEmitter ? 1u : 0u;
        auto srgbToLin = [](float c) noexcept {
            const float cl = std::clamp(c, 0.0f, 1.0f);
            return std::pow(cl, 2.2f);
        };
        const float scale = spec.brightness * 0.14f;
        info.radiance[0] = srgbToLin(spec.srgb[0]) * scale;
        info.radiance[1] = srgbToLin(spec.srgb[1]) * scale;
        info.radiance[2] = srgbToLin(spec.srgb[2]) * scale;
        info.radius      = spec.smallEmitter ? 11.0f : 14.0f;
        if (has("soul_"))       info.blockTypeId = 4u;
        else if (has("redstone")) info.blockTypeId = 5u;
        else if (has("lava") || has("magma")) info.blockTypeId = 2u;
        else if (has("torch") || has("lantern") || has("campfire")) info.blockTypeId = 1u;
        else info.blockTypeId = 3u;
    }

    if (g_BlockCache.size() > 8192u) {
        g_BlockCache.clear();
    }
    g_BlockCache.emplace(blkPtr, info);
    return info;
}

bool TryCallGetExistingChunkRaw(void* chunkSrc, std::shared_ptr<void>* outPtr, int32_t cx, int32_t cz, uint32_t vidx) noexcept {
    if (chunkSrc == nullptr || outPtr == nullptr) return false;
    __try {
        void* const* vtbl = *reinterpret_cast<void* const* const*>(chunkSrc);
        if (vtbl == nullptr) return false;
        auto fn = reinterpret_cast<FnGetExistingChunk>(vtbl[vidx]);
        if (fn == nullptr) return false;
        const int32_t cp[2]{ cx, cz };
        fn(chunkSrc, outPtr, cp);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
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
        return *reinterpret_cast<const void* const*>(sc + st.scBlocksReadPtr + static_cast<size_t>(layer) * 8u);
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
    if (storC == nullptr && storCExtra == nullptr) return false;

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
    bool waterloggedGrid[16][16][16]{};
    bool anySolid = false;

    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 0; y < 16; ++y) {
                const uint16_t idx = static_cast<uint16_t>((x << 8) | (z << 4) | y);
                const void* blk = (storC != nullptr) ? SafeGetElement(storC, idx, st.scsGetElementVidx) : nullptr;
                if (blk != nullptr) {
                    const CachedBlockInfo info = ClassifyBlockRaw(blk, st);
                    grid[x][y][z] = info;
                    if (info.voxelClass != 0u) anySolid = true;
                    if (info.isEmissive != 0u) {
                        BridgeEmissiveLight l{};
                        l.position[0] = outMesh.origin[0] + static_cast<float>(x) + 0.5f;
                        l.position[1] = outMesh.origin[1] + static_cast<float>(y) + (info.isSmallEmit ? 0.35f : 0.5f);
                        l.position[2] = outMesh.origin[2] + static_cast<float>(z) + 0.5f;
                        l.radius      = info.radius;
                        l.radiance[0] = info.radiance[0];
                        l.radiance[1] = info.radiance[1];
                        l.radiance[2] = info.radiance[2];
                        l.blockTypeId = info.blockTypeId;
                        outMesh.emissiveLights.push_back(l);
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

    if (!anySolid && outMesh.emissiveLights.empty()) {
        return true; // Empty subchunk (still valid, clears stale mesh if any)
    }

    auto sampleNeighborClass = [&](int nx, int ny, int nz) noexcept -> uint8_t {
        if (nx >= 0 && nx < 16 && ny >= 0 && ny < 16 && nz >= 0 && nz < 16) {
            return grid[nx][ny][nz].voxelClass;
        }
        const void* targetStor = nullptr;
        int lx = nx, ly = ny, lz = nz;
        if (nx < 0)       { targetStor = storNX; lx = 15; }
        else if (nx >= 16){ targetStor = storPX; lx = 0; }
        else if (ny < 0)  { targetStor = storNY; ly = 15; }
        else if (ny >= 16){ targetStor = storPY; ly = 0; }
        else if (nz < 0)  { targetStor = storNZ; lz = 15; }
        else if (nz >= 16){ targetStor = storPZ; lz = 0; }
        if (targetStor == nullptr) return 0u;
        const uint16_t idx = static_cast<uint16_t>((lx << 8) | (lz << 4) | ly);
        return ClassifyBlockRaw(SafeGetElement(targetStor, idx, st.scsGetElementVidx), st).voxelClass;
    };

    static constexpr int kDirs[6][3] = {
        { 0,  1,  0 }, { 0, -1,  0 },
        { 1,  0,  0 }, {-1,  0,  0 },
        { 0,  0,  1 }, { 0,  0, -1 },
    };

    for (int x = 0; x < 16; ++x) {
        for (int y = 0; y < 16; ++y) {
            for (int z = 0; z < 16; ++z) {
                const CachedBlockInfo& c = grid[x][y][z];
                if (c.voxelClass == 0u) continue;
                auto& verts   = (c.voxelClass == 1u) ? outMesh.opaqueVerts : ((c.voxelClass == 2u) ? outMesh.cutoutVerts : outMesh.waterVerts);
                auto& indices = (c.voxelClass == 1u) ? outMesh.opaqueIdx   : ((c.voxelClass == 2u) ? outMesh.cutoutIdx   : outMesh.waterIdx);
                const uint8_t flags = static_cast<uint8_t>((c.matId & 0x3Fu) | (c.isEmissive ? 0x80u : 0u));

                for (int d = 0; d < 6; ++d) {
                    const uint8_t nb = sampleNeighborClass(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]);
                    bool emit = false;
                    if (c.voxelClass == 1u)      emit = (nb != 1u);
                    else if (c.voxelClass == 2u) emit = (nb == 0u || nb == 3u);
                    else                         emit = (nb == 0u);
                    if (emit) {
                        EmitCubeFace(verts, indices, x, y, z, d, flags);
                    }
                    if (waterloggedGrid[x][y][z] && nb == 0u) {
                        EmitCubeFace(outMesh.waterVerts, outMesh.waterIdx, x, y, z, d, 2u);
                    }
                }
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
    const DWORD envN = GetEnvironmentVariableA("VANILLART_STANDALONE_CHUNKS", envBuf, sizeof(envBuf));
    if (envN > 0u && envBuf[0] == '0') {
        mDisabledByEnv.store(true, std::memory_order_release);
        if (logFn) logFn("[STANDALONE_CHUNKS] Disabled via VANILLART_STANDALONE_CHUNKS=0");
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
    g_BlockCache.clear();
}

void StandaloneChunkStreamer::SetFallbackChunkSource(void* chunkSrc) noexcept {
    if (chunkSrc != nullptr) {
        g_FallbackChunkSource.store(chunkSrc, std::memory_order_release);
    }
}

int StandaloneChunkStreamer::SampleEyeMedium(const float camPos[3]) noexcept {
    if (mDisabledByEnv.load(std::memory_order_relaxed) || camPos == nullptr) return 0;
    void* chunkSrc = g_LatestChunkSource.load(std::memory_order_acquire);
    if (chunkSrc == nullptr) chunkSrc = g_FallbackChunkSource.load(std::memory_order_acquire);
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

void StandaloneChunkStreamer::Tick(const float camPos[3]) noexcept {
    if (mDisabledByEnv.load(std::memory_order_relaxed) || mBridge == nullptr || camPos == nullptr) {
        return;
    }
    void* chunkSrc = g_LatestChunkSource.load(std::memory_order_acquire);
    if (chunkSrc == nullptr) {
        chunkSrc = g_FallbackChunkSource.load(std::memory_order_acquire);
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

    const int32_t camCx = static_cast<int32_t>(std::floor(camPos[0] / 16.0f));
    const int32_t camCy = static_cast<int32_t>(std::floor(camPos[1] / 16.0f));
    const int32_t camCz = static_cast<int32_t>(std::floor(camPos[2] / 16.0f));

    // Seed spiral neighborhood when camera moves to a new chunk
    if (camCx != mLastSeedCx || camCz != mLastSeedCz) {
        mLastSeedCx = camCx;
        mLastSeedCz = camCz;
        constexpr int kRad = 4;
        for (int r = 0; r <= kRad; ++r) {
            for (int dx = -r; dx <= r; ++dx) {
                for (int dz = -r; dz <= r; ++dz) {
                    if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                    for (int dy = -2; dy <= 2; ++dy) {
                        const SubchunkKey k{ camCx + dx, camCy + dy, camCz + dz };
                        std::lock_guard<std::mutex> lk(g_QueueMutex);
                        if (g_BuiltSet.find(k) == g_BuiltSet.end() && g_QueuedSet.find(k) == g_QueuedSet.end() &&
                            g_DirtyQueue.size() < 2048u) {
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

    const uint32_t maxPerTick = (mStreamedCount.load(std::memory_order_relaxed) < 160u) ? 12u : 4u;
    uint32_t processed = 0u;

    while (processed < maxPerTick) {
        SubchunkKey key{};
        {
            std::lock_guard<std::mutex> lk(g_QueueMutex);
            if (g_DirtyQueue.empty()) break;
            key = g_DirtyQueue.front();
            g_DirtyQueue.pop_front();
            g_QueuedSet.erase(key);
        }

        BridgeSubchunkMesh mesh{};
        if (BuildSubchunkMesh(chunkSrc, key, mStructs, mesh)) {
            {
                std::lock_guard<std::mutex> lk(g_QueueMutex);
                g_BuiltSet.insert(key);
            }
            const bool hasData = !mesh.opaqueVerts.empty() || !mesh.cutoutVerts.empty() ||
                                 !mesh.waterVerts.empty() || !mesh.emissiveLights.empty();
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
            }
        } else {
            g_LastBuildErr.store(1, std::memory_order_relaxed);
        }

        ++processed;
        LARGE_INTEGER tNow{};
        QueryPerformanceCounter(&tNow);
        const double elapsedMs = static_cast<double>(tNow.QuadPart - t0.QuadPart) * mQpcToMs;
        if (elapsedMs >= 1.8) break;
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

} // namespace vanillart::standalone
