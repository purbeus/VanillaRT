#pragma once

#include <cstddef>
#include <cstdint>
#include <d3d12.h>
#include <dxgi1_6.h>

namespace vibrantpt::abi {

inline constexpr uint32_t kAbiVersion = 2u;

// ============================================================================
// colortex1.a Material & Emissive Bitfield (8-bit UNORM)
// ============================================================================
inline constexpr uint32_t kMatEmissiveTierMask     = 0x0Fu;
inline constexpr uint32_t kMatFlagFoliageCutout     = 0x10u;
inline constexpr uint32_t kMatFlagWaterTransmissive = 0x20u;
inline constexpr uint32_t kMatFlagFirstPersonHand   = 0x40u;
inline constexpr uint32_t kMatFlagSkyUnlit          = 0x80u;

// ============================================================================
// DXR 1.1 Instance Masks
// ============================================================================
inline constexpr uint32_t kRayMaskOpaque = 0x01u;
inline constexpr uint32_t kRayMaskCutout = 0x02u;
inline constexpr uint32_t kRayMaskWater  = 0x04u;
inline constexpr uint32_t kRayMaskEntity = 0x08u;

// ============================================================================
// Feature Toggles (FrameConstants::flags)
// ============================================================================
inline constexpr uint32_t kFeatureFlagGI              = 1u << 0;
inline constexpr uint32_t kFeatureFlagReSTIR          = 1u << 1;
inline constexpr uint32_t kFeatureFlagSpecular        = 1u << 2;
inline constexpr uint32_t kFeatureFlagTexelSnap       = 1u << 3;
inline constexpr uint32_t kFeatureFlagLightGrid       = 1u << 4;
inline constexpr uint32_t kFeatureFlagResetReservoirs = 1u << 5;
inline constexpr uint32_t kFeatureFlagTexelCache      = 1u << 6;

// ============================================================================
// M3a World-Space Texel Irradiance Cache Constants (CONTRACT.md §10)
// ============================================================================
inline constexpr uint32_t kTexelCacheCapacity         = 1u << 20; // 1,048,576 entries (32 MB, 2x faster CSResolve)
inline constexpr uint32_t kTexelCacheMask             = kTexelCacheCapacity - 1u;
inline constexpr uint32_t kTexelCacheMaxProbes        = 32u;
inline constexpr uint32_t kTexelMaxSamplesPerFrame    = 4096u;
inline constexpr float    kTexelMaxSampleRadiance     = 48.0f;
inline constexpr float    kTexelAccumFixedScale       = 16384.0f;
inline constexpr uint32_t kEmitterSortCapacity        = 16384u; // 2^14

inline constexpr uint32_t kTexelCacheFlagLodEnabled   = 1u << 0; // Approved default ON
inline constexpr uint32_t kTexelCacheFlagBayerBlend   = 1u << 1;
inline constexpr uint32_t kTexelCacheFlagSunChanged   = 1u << 2;
inline constexpr uint32_t kTexelCacheFlagForceReset   = 1u << 3;
constexpr uint32_t kTexelCacheFlagDistFog    = 1u << 4u;
constexpr uint32_t kTexelCacheFlagGroundFog  = 1u << 5u;
constexpr uint32_t kTexelCacheFlagTintedShadows = 1u << 6u;
constexpr uint32_t kTexelCacheFlagSteppedSky    = 1u << 7u;
constexpr uint32_t kTexelCacheFlagResetVolumetric = 1u << 8u;
constexpr uint32_t kTexelCacheFlagEyeInWater      = 1u << 9u;
inline constexpr uint32_t kTexelCacheFlagSmoothPt      = 1u << 15u;
inline constexpr uint32_t kTexelCacheFlagEntitySelfShadow = 1u << 16u;
inline constexpr uint32_t kTexelCacheFlagHalfRateGi      = 1u << 17u;
inline constexpr uint32_t kTexelCacheFlagHasForwardHdr   = 1u << 18u;
inline constexpr uint32_t kTexelCacheFlagFreezeSharcWrites = 1u << 19u;
inline constexpr uint32_t kTexelCacheFlagPhysicalAtmo      = 1u << 20u;
inline constexpr uint32_t kTexelCacheFlagValleyMist        = 1u << 21u;
inline constexpr uint32_t kTexelCacheFlagAlpenglow         = 1u << 22u;
inline constexpr uint32_t kTexelCacheFlagCloudShadows      = 1u << 23u;
inline constexpr uint32_t kTexelCacheFlagLodWaterRefl      = 1u << 24u;
inline constexpr uint32_t kTexelCacheFlagDistantTerrainShd = 1u << 25u;
inline constexpr uint32_t kTexelCacheFlagPreDlssSkyPad     = 1u << 26u;
constexpr uint32_t kTexelCacheFlagPreDlssShadowSnap = 1u << 10u; // WO-020: opt-in pre-DLSS 16x16 shadow snap (default OFF)
constexpr uint32_t kTexelCacheFlagD3D12YDown         = 1u << 11u; // w32: native RenderDragon D3D12 top-down UV convention
constexpr uint32_t kFinalPostFlagD3D12YDown          = 1u << 6u;  // w32: native RenderDragon D3D12 top-down UV + badge flip
constexpr uint32_t kFinalPostFlagLodEdgeDecontam     = 1u << 24u; // Silhouette fringe decontamination on native->LOD edge
constexpr uint32_t kFinalPostFlagPhysicalAtmo        = 1u << 25u; // Shared Rayleigh + Mie physical atmosphere
constexpr uint32_t kFinalPostFlagValleyMist          = 1u << 26u; // Height-stratified exponential valley ground mist
constexpr uint32_t kFinalPostFlagAlpenglow           = 1u << 27u; // Sunrise/sunset elevated ridge alpenglow
constexpr uint32_t kFinalPostFlagLodGodrays          = 1u << 28u; // Volumetric sun-shaft march over distant LODs

enum class SrMode : uint32_t {
    Off      = 0u,
    Dlaa     = 1u,
    Quality  = 2u,
    Balanced = 3u
};

// ============================================================================
// C++ / HLSL Shared Structs (Row-Major Matrices, CONTRACT.md §4.2)
// ============================================================================
struct alignas(16) FrameConstants {
    float    viewProj[16];          // Unjittered camera-relative world -> clip (row-major)
    float    invViewProj[16];       // Unjittered clip -> camera-relative world (row-major)
    float    prevViewProj[16];      // Previous frame unjittered camera-relative world -> clip
    float    cameraPos[4];          // xyz = absolute world camera position, w = nearPlane
    float    prevCameraPos[4];      // xyz = previous absolute world camera position, w = farPlane
    float    sunDir[4];             // xyz = unit vector toward sun/moon, w = sunAngularRadiusRad
    float    sunRadiance[4];        // rgb = linear direct solar/lunar radiance, w = sunElevationSin
    float    skyZenith[4];          // rgb = linear zenith radiance, w = rainStrength
    float    skyHorizon[4];         // rgb = linear horizon radiance, w = timeOfDayNorm
    uint32_t renderSize[2];         // Internal render width, height
    uint32_t outputSize[2];         // Native swapchain width, height
    float    jitterPx[2];           // Halton (2,3) offset in pixels [-0.5, +0.5)
    uint32_t frameIndex;            // Monotonic frame counter
    uint32_t emissiveLightCount;    // Active entries in g_EmissiveLights
    uint32_t depthInverted;         // 1 = reverse-Z (1 near, 0 far), 0 = standard-Z (0 near, 1 far)
    uint32_t flags;                 // Bit 0: GI, 1: ReSTIR, 2: Spec, 3: TexelSnap, 4: LightGrid, 5: ResetReservoirs
    uint32_t texelGridDensity;      // Texels per block for §7 snapping (default 16; 0 = disabled)
    uint32_t lightGridCellSize;     // World blocks per Light Grid cell (default 8)
    int32_t  lightGridOrigin[3];    // World min corner of cell (0,0,0), snapped to multiples of lightGridCellSize
    uint32_t lightGridIndexCount;   // Active entries in g_LightGridIndices (<= 524,288)
    uint32_t lightGridDims[3];      // Grid cell dimensions (default 32, 32, 32)
    uint32_t _pad0;                 // Pad to 16-byte multiple (total 368 bytes)
};
static_assert(sizeof(FrameConstants) == 368, "FrameConstants ABI mismatch with CONTRACT.md §4.2");
static_assert(offsetof(FrameConstants, renderSize) == 288, "FrameConstants renderSize offset mismatch");
static_assert(offsetof(FrameConstants, jitterPx) == 304, "FrameConstants jitterPx offset mismatch");

struct InstanceMetadata {           // 32 bytes (indexed by InstanceID())
    uint32_t vertexByteOffset;      // Byte offset into g_ChunkVertices
    uint32_t indexByteOffset;       // Byte offset into g_ChunkIndices
    uint32_t vertexStrideBytes;     // Vertex stride (e.g., 24 bytes: pos3f, uv2f, normal_flags4u8)
    uint32_t instanceFlags;         // Bit 0: cutout foliage, Bit 1: water, Bit 2: entity
    float    chunkOrigin[3];        // World-space origin of subchunk / entity
    uint32_t _pad;
};
static_assert(sizeof(InstanceMetadata) == 32, "InstanceMetadata ABI mismatch with CONTRACT.md §4.2");

struct EmissiveLight {              // 32 bytes
    float    position[3];           // World-space block center
    float    radius;                // Effective attenuation radius in blocks
    float    radiance[3];           // Linear HDR emission color * power
    uint32_t blockTypeId;           // Material / emitter classification
};
inline constexpr uint32_t kEmitterFlagSolidCube    = 0x80000000u;
inline constexpr uint32_t kEmitterFlagBeaconBeam   = 0x08000000u;
inline constexpr uint32_t kEmitterOpenFaceMaskBits = 0x0000003Fu; // kDirs[0..5]: +Y,-Y,+X,-X,+Z,-Z
static_assert(sizeof(EmissiveLight) == 32, "EmissiveLight ABI mismatch with CONTRACT.md §4.2");

struct alignas(16) LightTreeNode {
    float    bboxMin[3]{};
    float    totalFlux  = 0.0f;
    float    bboxMax[3]{};
    uint32_t lightIndex = 0xFFFFFFFFu;
};
static_assert(sizeof(LightTreeNode) == 32u, "LightTreeNode must be 32 bytes");

struct alignas(16) IrradianceCacheEntry {
    uint32_t keyLo       = 0u;
    uint32_t keyHi       = 0u;
    uint32_t lastFrame   = 0u;
    uint32_t sampleCount = 0u;
    float    irradiance[3]{};
    float    _pad        = 0.0f;
};
static_assert(sizeof(IrradianceCacheEntry) == 32u, "IrradianceCacheEntry must be 32 bytes");

struct alignas(16) TexelCacheEntry {
    uint32_t keyLo             = 0u; // 0 = empty; non-zero 32-bit atomic hash tag
    uint32_t keyHi             = 0u; // Packed world block coords (X11 | Y10<<11 | Z11<<21)
    uint32_t accumR            = 0u; // Fixed-point atomic accumulator (scale 16384.0)
    uint32_t accumG            = 0u;
    uint32_t accumB            = 0u;
    uint32_t sampleCount       = 0u; // Atomic sample counter (cap 4096)
    uint32_t historyRGB9E5     = 0u; // Converged linear HDR irradiance (RGB9E5)
    uint32_t age16_lastFrame16 = 0u; // Low 16: age, High 16: frameIndex & 0xFFFF
};
static_assert(sizeof(TexelCacheEntry) == 32u, "TexelCacheEntry ABI mismatch with CONTRACT.md §10");

struct alignas(16) TexelCacheParams {
    uint32_t tableMask       = kTexelCacheMask;
    uint32_t maxProbes       = kTexelCacheMaxProbes;
    uint32_t ageMax          = 64u;
    uint32_t evictFrames     = 120u;
    float    alphaMin        = 0.02f;
    float    lodFootprintPx  = 1.5f;
    float    bayerLevels     = 31.0f;
    float    shadowSoftness  = 1.0f;
    uint32_t flags           = kTexelCacheFlagLodEnabled | kTexelCacheFlagDistFog | kTexelCacheFlagGroundFog |
                               kTexelCacheFlagTintedShadows | kTexelCacheFlagSteppedSky;
    uint32_t srMode          = static_cast<uint32_t>(SrMode::Dlaa);
    uint32_t dirtyAabbCount  = 0u;
    // Perf flags: [0..1]=directLightQual(0=Fast,1=Bal,2=Ultra), [2..3]=volQual(0=Off,1=Perf,2=High),
    // [4..5]=reflQual(0=SpecOnly,1=Perf48m,2=High72m), [6..7]=sharcRate(0=1/8,1=1/4,2=1/2), [8]=entityMv
    uint32_t perfFlags       = (1u << 0u) | (1u << 2u) | (1u << 4u) | (1u << 6u) | (1u << 8u);
    float    blocklightTint[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
    float    blocklightGroupScale[8]{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.10f, 1.0f, 0.35f };
    float    skyCloudParams[4]{ 32.0f, 1.60f, 560.0f, 1.0f };
    float    fogParams[4]{ 96.0f, 1.25f, 32.0f, 0.15f };
    float    materialParams[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
    float    dirtyAabbs[32][4]{};
    float    biomeSkyZenithTint[4]{ 1.0f, 1.0f, 1.0f, 0.0f };   // rgb = zenith tint, w = rainWetness
    float    biomeSkyHorizonTint[4]{ 1.0f, 1.0f, 1.0f, 0.0f };  // rgb = horizon tint, w = dimensionId (0/1/2)
    float    biomeCloudParams[4]{ 0.42f, 6.0f, 192.0f, 0.25f }; // x=coverage, y=thickness, z=altitude, w=upperCov
    float    biomeCloudTint[4]{ 1.0f, 1.0f, 1.0f, 0.0f };       // rgb = cloud tint, w = thunderLevel
    float    biomeFogParams[4]{ 1.0f, 1.0f, 1.0f, 1.0f };       // rgb = fog color tint, w = fogDensityScale
    float    biomeWaterMistParams[4]{ 1.0f, 1.0f, 1.0f, 1.0f }; // rgb = water tint, w = waterClarityScale
    float    biomeMistGradeParams[4]{ 1.0f, 12.0f, 0.0f, 1.0f };// x=groundMistDens, y=groundMistH, z=gradeTemp, w=gradeSat
    // --- WO-019 Creative Freedom & Dynamic Cloud Shape Parameters (+128 B => 896 B total) ---
    float    cloudShapeLowerA[4]{ 0.78f, 0.22f, 0.14f, 0.00f }; // x=macroCumulusW, y=midClumpW, z=fineBreakupW, w=streakAnisotropy
    float    cloudShapeLowerB[4]{ 0.18f, 0.55f, 0.95f, 1.00f }; // x=verticalTaper, y=edgeBevel, z=selfShadowDepth, w=silverLiningSss
    float    cloudShapeUpperA[4]{ 48.0f, 8.0f,  0.65f, 0.72f }; // x=upperAltOffset, y=upperThickness, z=upperStreakW, w=upperOpacity
    float    cloudShapeMotion[4]{ 0.0f,  0.18f, 1.00f, 1.00f }; // x=cpuWindPhaseBlk, y=frontContrast, z=cloudHorizonFade, w=0.0f
    float    lightingTuningA[4] { 1.00f, 0.00f, 1.00f, 1.00f }; // x=foliageSssStr, y=emissiveCoreDesat, z=volSunStr, w=volBlocklightMist
    float    waterTuningA[4]    { 1.00f, 1.00f, 1.00f, 1.00f }; // x=causticInt, y=waveSpeed, z=waveHeight, w=snellsWindowStr
    float    waterTuningB[4]    { 1.00f, 1.00f, 1.00f, 1.00f }; // x=waterScatterStr, y=uwCausticGain, z=rainWetnessStr, w=ambientFloorScale
    float    skyTuningA[4]      { 1.00f, 1.00f, 1.00f, 0.00f }; // x=starBrightness, y=moonGlowScale, z=sunDiskScale, w=0.0f
    // --- WO-021 Vibrant Visuals Parity (+64 B => 960 B total, <= 1024 B slot) ---
    float    endFlashDirAndIntensity[4]{ 0.0f, 1.0f, 0.0f, 0.0f };  // xyz = unit flash dir, w = flash intensity [0..1]
    float    endFlashColorAndPhase[4]  { 0.92f, 0.72f, 1.40f, 0.0f };// rgb = flash color,    w = sky burst glow [0..1]
    float    vvParityParamsA[4]        { 0.65f, 1.00f, 1.15f, 1.00f };// x=cloudShadowStr, y=mersSssStr, z=uwShaftStr, w=aboveCausticBounce
    float    biomeAmbientParams[4]     { 1.00f, 1.00f, 1.00f, 1.00f };// rgb = per-biome ambient tint, w = per-biome ambient floor mult
    // --- w39k-1/w39k-3 Stylized Real-Life Optics & IntegratedPBR+ Precedence (+64 B => 1024 B exact ring slot) ---
    float    skyOpticsA[4]             { 1.00f, 1.00f, 1.00f, 1.00f };// x=rainbowStr, y=beltOfVenusStr, z=iceHaloStr, w=cloudLightningStr
    float    weatherOpticsA[4]         { 0.55f, 1.00f, 1.00f, 1.00f };// x=rainPuddleCov, y=rainRippleStr, z=rainRippleSpd, w=snowSandSparkleStr
    float    waterOpticsA[4]           { 1.00f, 0.30f, 1.00f, 0.65f };// x=shoreFoamStr, y=shoreFoamWidth, z=waterDispStr, w=iridescenceStr
    float    pbrOpticsA[4]             { 0.00f, 1.00f, 1.00f, 1.00f };// x=packPbrBlend, y=metalReflBoost, z=dielecGlossBoost, w=sparkleDensity
    // --- 1.2 Art Pass Color Bending & Stylization (+64 B => 1088 B, <= 1280 B ring slot) ---
    float    artColorA[4]              { 1.35f, 0.65f, 0.75f, 0.70f };// x=giBounceChroma, y=compShadowTintStr, z=shadowTermChroma, w=ditherPenumbraStr
    float    artColorB[4]              { 0.70f, 0.65f, 0.55f, 0.55f };// x=warmCoolSepStr, y=dualToneSpecStr, z=grazingRimStr, w=aerialColorPerspStr
    float    artStyleC[4]              { 0.00f, 0.00f, 0.00f, 0.00f };// Wave 3: dioramaFog, mistStrata, backlitFoliage, pointHalos
    float    artStyleD[4]              { 0.00f, 0.00f, 0.00f, 0.00f };// Wave 3: matBevel, rainDrip, flipbookRipple, causticLattice
    // --- Atmosphere & Horizon Cohesion (+112 B => 1200 B, fits cleanly inside existing 1280 B ring slot) ---
    float    lodClipParams[4]          { 0.00f, 0.00f, 4096.0f, 1280.0f };// x=clipOriginX, y=clipOriginZ, z=clipSizeBlocks, w=shadowRadiusBlocks
    float    lodAtmoParams[4]          { 1.00f, 0.50f, 0.00f, 0.00f };    // x=valleyMistStrength, y=biomeHumidity, z=hasClipmaps, w=hasShadowMap
    float    lodSunViewProj[16]{};                                         // Row-major shadow-origin-relative world -> LOD Tier-1 ortho shadow NDC
    float    lodShadowOrigin[4]        { 0.00f, 0.00f, 0.00f, 0.00f };    // xyz=world shadow origin locked to lodSunViewProj, w=0
};
static_assert(sizeof(TexelCacheParams) == 1200u, "TexelCacheParams ABI mismatch with CONTRACT.md");

struct EmitterSortKey {
    uint32_t mortonKey   = 0xFFFFFFFFu;
    uint32_t emitterSlot = 0xFFFFFFFFu;
};
static_assert(sizeof(EmitterSortKey) == 8u, "EmitterSortKey ABI mismatch with CONTRACT.md §10");

struct LightGridCell {              // 8 bytes (CONTRACT.md §4.2 v2.1)
    uint32_t offset;                // Start index in g_LightGridIndices
    uint32_t count;                 // Overlapping emitter count in this cell (<= 32)
};
static_assert(sizeof(LightGridCell) == 8, "LightGridCell ABI mismatch with CONTRACT.md §4.2");

struct alignas(16) EntityMotionBox { // 48 bytes: per-frame dynamic entity translation + yaw motion vector patching
    float center[3];       // Interpolated current world-space center
    float halfExtentXZ;    // Expanded XZ half-extent (includes horse head/neck/limb padding)
    float delta[3];        // World displacement (currCenter - prevCenter) this frame
    float halfExtentY;     // Expanded Y half-extent
    float yawDelta;        // Radians rotated around +Y this frame (head/body turn motion)
    float _pad0[3];
};
static_assert(sizeof(EntityMotionBox) == 48u, "EntityMotionBox must be 48 bytes");
inline constexpr uint32_t kMaxEntityMotionBoxes = 128u;

struct DIReservoir {                // 32 bytes per pixel
    uint32_t lightIndex;            // Index into g_EmissiveLights (0xFFFFFFFF = invalid)
    float    targetPdf;             // Selected sample target luminance p_hat
    float    weightSum;             // Reservoir W_sum / final unbiased weight W
    float    M;                     // Confidence weight (capped at M_max = 20)
    float    hitPos[3];             // World-space sample point for visibility/Jacobian check
    uint32_t rngState;              // Per-pixel PCG/XORShift seed
};
static_assert(sizeof(DIReservoir) == 32, "DIReservoir ABI mismatch with CONTRACT.md §4.2");

// ============================================================================
// RenderDragon / Iris Render Targets Discovered via D3D12 Hooking
// ============================================================================
enum class FrameBufferSlot : uint32_t {
    Colortex0 = 0, // RGBA16F internal - Noisy HDR radiance (written by DXR CS)
    Colortex1,     // RGBA8   internal - Diffuse albedo + material flags
    Colortex2,     // RGBA8   internal - Specular F0 + linear perceptual roughness
    Colortex3,     // RGBA16F internal - Read-only world normal (.rgb)
    Colortex4,     // RG16F   internal - Unjittered D3D12 UV motion vectors
    Colortex5,     // RGBA16F native   - DLSS-RR denoised HDR output
    Depthtex0,     // R32_TYPELESS / D32_FLOAT internal - Hardware depth
    Count
};

struct VibrantPtFrameResources {
    ID3D12Resource* colortex0 = nullptr;
    ID3D12Resource* colortex1 = nullptr;
    ID3D12Resource* colortex2 = nullptr;
    ID3D12Resource* colortex3 = nullptr;
    ID3D12Resource* colortex4 = nullptr;
    ID3D12Resource* colortex5 = nullptr;
    ID3D12Resource* colortex6 = nullptr;
    ID3D12Resource* colortex7 = nullptr;
    ID3D12Resource* depthtex0 = nullptr;

    uint32_t renderWidth  = 0;
    uint32_t renderHeight = 0;
    uint32_t outputWidth  = 0;
    uint32_t outputHeight = 0;

    [[nodiscard]] bool IsComplete() const noexcept {
        return colortex0 != nullptr && colortex1 != nullptr && colortex2 != nullptr &&
               colortex3 != nullptr && colortex4 != nullptr && colortex5 != nullptr &&
               depthtex0 != nullptr && renderWidth > 0 && renderHeight > 0 &&
               outputWidth > 0 && outputHeight > 0;
    }

    [[nodiscard]] bool HasGBuffersReady() const noexcept {
        return colortex1 != nullptr && colortex2 != nullptr && colortex3 != nullptr &&
               colortex4 != nullptr && depthtex0 != nullptr && renderWidth > 0 &&
               renderHeight > 0;
    }
};

} // namespace vibrantpt::abi
