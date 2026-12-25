#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace vibrantpt::standalone {

struct BedrockStructOffsets {
    // LevelRendererPlayer (1.26.7003.0+ defaults)
    uint32_t lrpCameraPos       = 1620u;
    uint32_t lrpCameraTargetPos = 1632u;
    uint32_t lrpDimension       = 2448u;

    // LevelRendererCamera (1.26.7003.0+ defaults)
    uint32_t lrcCameraPos         = 1620u;
    uint32_t lrcWorldSpaceCamera  = 1856u;
    uint32_t lrcDimension         = 2448u;

    // ViewRenderObject / ViewRenderData
    uint32_t vroViewData          = 0u;
    uint32_t vrdCameraPos         = 0u;
    uint32_t vrdCameraTargetPos   = 12u;
    uint32_t vrdIsShadowPass      = 135u;

    // mce::Camera
    uint32_t camViewMatrixStack   = 0u;
    uint32_t camProjMatrixStack   = 128u;
    uint32_t camPosition          = 292u;
    uint32_t camAspectRatio       = 304u;
    uint32_t camFov               = 308u;
    uint32_t camZNear             = 312u;
    uint32_t camZFar              = 316u;

    // Dimension / Weather / Level
    uint32_t dimLevel              = 192u;
    uint32_t dimChunkSource        = 472u;
    uint32_t dimWeather            = 488u;
    uint32_t dimActorMap           = 528u;
    uint32_t dimGetDimIdVidx       = 3u;
    uint32_t dimFetchEntityVidx    = 12u;
    uint32_t ilevelGetTimeVidx     = 133u;
    uint32_t weatherRainLevel      = 56u;
    uint32_t weatherLightningLevel = 68u;

    // Stage 2: Chunk / SubChunk / Block
    uint32_t rcbLocalSource        = 40u;
    uint32_t rcgPosition           = 52u;
    uint32_t csGetExistingChunkVidx = 3u;
    uint32_t lcMin                 = 96u;
    uint32_t lcMax                 = 108u;
    uint32_t lcSubChunks           = 552u;
    uint32_t lcSubChunkSize        = 104u;
    uint32_t scBlocksReadPtr       = 48u;
    uint32_t scsGetElementVidx     = 3u;
    uint32_t blkBlockType          = 104u;
    uint32_t blkCachedCompData     = 112u;
    uint32_t bcddIsFullBlock       = 40u;
    uint32_t bcddIsOpaqueFullBlock = 43u;
    uint32_t bcddLightEmission     = 44u;
    uint32_t btNameInfo            = 152u;
    uint32_t btFullNameStrOffset   = 88u;
    uint32_t lcBiomeSubchunks      = 0x440u;
    uint32_t lc2dBiomes            = 0x240u;
    uint32_t biomeNameDirect       = 0x198u;
};

class BedrockOffsets {
public:
    bool LoadAndScan(const std::filesystem::path& modDir) noexcept;

    [[nodiscard]] uintptr_t ModuleBase() const noexcept { return mModuleBase; }
    [[nodiscard]] const std::string& HostPeKey() const noexcept { return mHostPeKey; }
    [[nodiscard]] bool AreOffsetsVerified() const noexcept { return mOffsetsVerified; }
    [[nodiscard]] bool IsProvisionalUnseenPe() const noexcept { return mProvisionalUnseenPe; }
    [[nodiscard]] bool HasMinimumRequiredHooks() const noexcept;
    [[nodiscard]] const BedrockStructOffsets& Structs() const noexcept { return mStructs; }

    /// Returns resolved absolute VA for `symbolName` if matched uniquely (or verified in offsets.json), else 0.
    [[nodiscard]] uintptr_t ResolveVA(const char* symbolName) const noexcept;

private:
    uintptr_t                              mModuleBase          = 0u;
    std::string                            mHostPeKey;
    bool                                   mOffsetsVerified     = false;
    bool                                   mProvisionalUnseenPe = false;
    BedrockStructOffsets                   mStructs{};
    std::unordered_map<std::string, uintptr_t> mResolvedRvas;
};

} // namespace vibrantpt::standalone
