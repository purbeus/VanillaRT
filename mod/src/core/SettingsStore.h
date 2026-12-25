#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

namespace vibrantpt::core {

/// Unified live settings owned by VibrantPT (persisted to vibrantpt_settings.json).
/// Decouples all DXR, DLSS-RR, lighting, sky/fog, water/glass, and Stage D post-processing
/// settings from RenderDragon's shaderpack.txt so changes in the in-game F8 overlay apply immediately
/// with zero shader recompilation.
struct VibrantPtSettings {
    // --- Performance & Upscaling ---
    bool  enableDlssRr        = true;
    int   lightingPipeline    = 0; // 0=Path Traced (DLSS-RR), 1=Ray Traced (World-Texel + SR/Native)
    int   worldTexelRes       = 1; // 0=8x8 (Perf/Retro), 1=16x16 (Exact MC), 2=32x32 (Ultra)
    bool  enableRtDlssSr      = true;  // Ray Traced mode: use DLSS-SR (false = pure 1:1 Native)
    bool  worldTexelSmooth    = false; // Ray Traced mode: coplanar 4-tap bilinear texel blend
    int   dlssMode            = 1; // 0=UltraPerf, 1=Perf, 2=Balanced, 3=Quality, 4=DLAA
    int   dlssRrPreset        = 1; // 0=PresetD, 1=PresetE (Balanced), 2=PresetF (Transformer HQ), 3=eDefault
    int   reflexMode          = 1; // w88: 0=Off, 1=On (Low Latency), 2=On + Boost
    int   postAaMode          = 1; // w89: 0=Off, 1=Silhouette (DitherTracer), 2=Full FXAA
    bool  subpixelUnpackJitter = false; // w89f: Opt-in experimental 2x2/3x3 unpack jitter (default OFF for rock-steady 4K final)
    int   selectionOutlineMode = 0; // w89: 0=Dynamic Contrast, 1=White, 2=Classic Black, 3=Off
    int   skyDitherMode        = 0; // 1.2: 0=Subtle Screen-Space, 1=Crisp Pixel-Art, 2=Off
    int   moonPhaseOverride    = -1;// 1.2: -1=Auto (World), 0..7=Full..Waxing Gibbous
    int   auroraMode           = 0; // 1.2: 0=Auto (Cold/Full Moon), 1=Always, 2=Off
    bool  enableHueShift       = true; // 1.2: Stage-D pixel-art warm-highlight/cool-shadow hue shift
    float hueShiftStrength     = 1.00f;// 1.2: Hue shift intensity [0.0..2.0]
    bool  enableHyperChromaGi  = true; // 1.2: Painterly hyper-chromatic GI bounce
    float giBounceChroma       = 1.35f;// [1.0..2.2]
    bool  enableCompShadowTint = true; // 1.2: Complementary shadow tinting vs sun color
    float compShadowTintStr    = 0.65f;// [0.0..2.0]
    bool  enableShadowTerm     = true; // 1.2: Saturated shadow terminators
    float shadowTermChroma     = 0.75f;// [0.0..2.0]
    bool  enableDualToneSpec   = true; // 1.2: Warm stylized direct specular sheen
    float dualToneSpecStr      = 0.65f;// [0.0..2.0]
    bool  enableTodColorScript = true; // 1.2: Biome-adaptive 5-act ToD color script
    float todColorScriptStr    = 0.65f;// [0.0..1.5]
    bool  enableBiomeSplitTone = true; // 1.2: Biome-coordinated illustrative split-toning
    float biomeSplitToneStr    = 0.75f;// [0.0..2.0]
    bool  enableShadowHueRamp  = true; // 1.2: Curated harmonic shadow-hue quantization
    float shadowHueRampStr     = 0.55f;// [0.0..2.0]
    bool  enableAerialPersp    = true; // 1.2: Painterly aerial color perspective
    float aerialColorPerspStr  = 0.55f;// [0.0..2.0]
    // --- 1.2 Wave 3: Rain, Water, Crystals & 1.0 Surface Refinements ---
    bool  enableRainDripSheen   = true; // 1.2 W3: Rainy bottom-overhang drip edge glint
    float rainDripSheenStr      = 0.75f;// [0.0..2.0]
    bool  enableFlipbookRipples = true; // 1.2 W3: Flipbook rain-puddle ripples + dark damp border
    float flipbookRippleStr     = 0.85f;// [0.0..2.0]
    bool  enableCausticLattice  = true; // 1.2 W3: 16x16 underwater caustic lattice + wave-lap foam
    float causticLatticeStr     = 0.80f;// [0.0..2.0]
    bool  enableCrystalArtStyle = true; // 1.2 W3: Moonlit snow/sand twinkle + pastel-stepped iridescence
    float crystalArtStyleStr    = 0.85f;// [0.0..2.0]
    bool  enableMatAwareBevels  = true; // 1.2 W3: Material-aware extruded bevel normals
    float matAwareBevelStr      = 0.80f;// [0.0..2.0]
    bool  enablePixelHeatShimmer = true;// 1.2 W3: Quantized pixel-column lava heat shimmer
    float pixelHeatShimmerStr   = 0.85f;// [0.0..2.0]
    bool  enableHybridBloom     = true; // 1.2 W3: Hybrid crisp-core / smooth-glow bloom
    float hybridBloomCoreStr    = 0.75f;// [0.0..2.0]
    bool  halfRateGi          = false; // w75: Checkerboard 0.5 spp quad-shared 1-bounce GI under DLSS-RR (default off for v1.0.0 fidelity)
    int   directLightSamples  = 1; // 0=Low(2+2), 1=Balanced(4+2), 2=High(8+4)
    int   volumetricQuality   = 1; // 0=Off, 1=Performance, 2=High
    int   reflectionQuality   = 1; // 0=SpecOnly, 1=Performance(48m/56m), 2=High(72m/96m)
    int   sharcUpdateRate     = 1; // 0=1/8, 1=1/4, 2=1/2
    int   bloomQuality        = 1; // 0=Off, 1=Fast Dual, 2=Full
    bool  entityMotionVectors = true;
    bool  gpuActorShadows     = true;  // w60: pixel-perfect GPU ActorPrepass entity shadows
    bool  entitySelfShadow    = true;  // w60: allow dynamic actors to self-shadow (limbs/hats/capes)
    bool  skipNativeShadows   = true;  // w39h: omit Mojang's redundant RenderDragon shadow-map worker lists by default
    bool  skipNativeVolumetrics = true; // w62: skip Mojang CS:Volumetrics* (CMD[53..55])
    bool  skipDuplicateWaterPrepass = true; // w62: skip redundant post-listA2 WaterPrepass (CMD[59..62], 1,230 draws)
    bool  stripVanillaVertexAO = true; // w66-ao: Strip Bedrock Vibrant Visuals Smooth Lighting vertex AO (preserves biome tint)
    bool  unlockVsync          = false; // w76: Override Present SyncInterval=1 -> 0 for uncapped FPS & benchmarking
    int   maxFrameLatency      = 2;     // 1.2 W3f: DXGI waitable swapchain frame latency (1=Serial, 2=Pipelined, 3=Max)
    int   rtChunkDistance      = 0;     // 0=Auto (VRAM Tier), or 8/12/16/20/26/32 chunks
    bool  simulate4GbVram      = false; // Forces LowVram4GB tier limits on desktop GPUs for budget testing
    // --- Direct & Indirect Lighting ---
    float sunBrightness       = 1.00f;
    float moonBrightness      = 0.35f;
    float giBounceStrength    = 1.00f;
    bool  tintedShadows       = true;
    float shadowSoftness      = 1.00f;
    bool  bayerCrush          = true;
    bool  preDlssShadowSnap   = false; // WO-020: opt-in pre-DLSS 16x16 shadow snap (default OFF: continuous shadows for DLSS-RR)
    float bayerLevels         = 31.0f; // 32 levels (stored as N-1 for shader)

    // --- Blocklights ---
    float blocklightBrightness = 1.00f;
    float blocklightR          = 1.00f;
    float blocklightG          = 1.00f;
    float blocklightB          = 1.00f;
    float groupScale[6]        = { 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 0.10f };

    // --- Sky, Clouds & Fog ---
    float skySteps            = 32.0f;
    float skyDitherSize       = 560.0f;
    float sunsetWarmth        = 1.60f;
    float cloudSss            = 1.00f;
    bool  distanceFog         = true;
    float distFogStart        = 96.0f;
    float distFogDensity      = 1.25f;
    bool  groundFog           = true;
    float groundFogStart      = 32.0f;
    float groundFogDensity    = 0.15f;

    // --- Water, Glass & Underwater FX ---
    float waterClarity         = 1.00f;
    float waterReflectivity    = 1.00f;
    float glassOpacity         = 1.00f;
    bool  enableUnderwaterFx   = true;
    float underwaterFogDensity = 1.00f;
    float underwaterDistortion = 0.50f;

    // --- Stage D Native HLSL Post-Processing (decoupled from final.fsh) ---
    bool  enablePostDlssSnap      = true;
    bool  enableGeneratedNormals  = true;
    float generatedNormalMult     = 1.00f;
    bool  enableBloom             = true;
    float bloomStrength           = 1.25f;
    float exposurePct             = 1.00f;
    float saturationPct           = 0.98f;
    bool  showVersionBadge        = true;
    int   renderType              = 0; // 0=DitherTracer (Texel-Locked PT), 1=VibrantPT (Non-Texel-Locked PT)
    char  activeStylePack[64]     = "dithertracer";
    int   debugView               = 0; // 0=Final, 1=Raw HDR, 2=No Snap, 3=MotionVec, 4=Normals, 5=Albedo, 6=F0/Rough, 7=SpecAlbedo

    // --- Direct, Indirect & Emissive Tuning (WO-019) ---
    float foliageSssStrength      = 1.00f; // [0.0..2.5]
    float emissiveCoreDesat       = 0.00f; // [0.0..1.0]
    float ambientFloorScale       = 1.00f; // [0.0..2.5]

    // --- Sky, Volumetrics & Atmosphere (WO-019) ---
    float volumetricSunStrength   = 1.00f; // [0.0..3.0]
    float volumetricBlockMist     = 1.00f; // [0.0..2.5]
    float starBrightness          = 1.00f; // [0.0..3.0]
    float moonGlowScale           = 1.00f; // [0.0..3.0]
    float sunDiskScale            = 1.00f; // [0.25..2.5]
    float cloudHorizonFade        = 1.00f; // [0.25..2.0]

    // --- Water, Caustics & Weather (WO-019) ---
    float causticIntensity        = 1.00f; // [0.0..3.0]
    float underwaterCausticGain   = 1.00f; // [0.0..3.0]
    float waveSpeed               = 1.00f; // [0.0..3.0]
    float waveHeight              = 1.00f; // [0.0..2.5]
    float snellsWindowStrength    = 1.00f; // [0.0..2.0]
    float waterScatterStrength    = 1.00f; // [0.0..2.5]
    float rainWetnessStrength     = 1.00f; // [0.0..2.5]
    float underwaterTintStrength  = 1.00f; // [0.0..2.0]

    // --- Post-Processing & AgX Grading (WO-019) ---
    float contrastPct             = 1.00f; // [0.70..1.40]
    float agxPunch                = 1.00f; // [0.50..1.60]
    float bloomThreshold          = 1.00f; // [0.20..3.00]
    float shadowLift              = 0.008f; // [-0.08..0.08]
    float highlightRolloff        = 1.00f;  // [0.50..2.00]
    float vignetteStrength        = 0.05f;  // [0.00..0.60]
    // w66: Vibrant Reimagined & Complementary Color Grading Suite
    float vibrance                = 0.20f;  // [-0.50..0.80]
    float lowerCurve              = 0.98f;  // [0.60..1.50]
    float upperCurve              = 1.00f;  // [0.60..1.50]
    float colorTint               = 0.00f;  // [-0.30..0.30]
    float colorTemp               = 0.00f;  // [-0.30..0.30]
    float highlightDesat          = 0.26f;  // [0.00..0.80]
    int   toneMapMode             = 1;      // 0=Khronos PBR-Neutral, 1=Soft Filmic Reimagined, 2=AgX Filmic

    // --- WO-021 Vibrant Visuals Parity ---
    bool  enableEndLightFlash     = true;
    float cloudShadowStrength     = 0.65f; // [0.0..1.0] (0 disables analytical cloud shadows)
    float mersSssStrength         = 1.00f; // [0.0..2.0] (snow/ice/wax/honey/coral/skin SSS)
    float underwaterShaftStrength = 1.15f; // [0.0..2.5] (submerged volumetric sun shafts)
    float aboveWaterCausticBounce = 1.00f; // [0.0..2.0] (reflected water caustics on blocks above water)
    bool  enableTodBiomeKeyframes = true;
    float auroraStrength          = 1.00f; // [0.0..2.5] (WO-022: End + Full-Moon Overworld aurora)

    // --- w39k-1/w39k-3 IntegratedPBR+ Precedence, Extruded 3D Bevels & Stylized Optics ---
    float packPbrBlend             = 0.00f; // [0.0..1.0] 0=VibrantPT IntegratedPBR+ precedence, 1=raw pack MERS/normals
    float metalReflectivityBoost   = 1.00f; // [0.5..1.5]
    float dielectricGlossBoost     = 1.00f; // [0.5..1.5]
    float generatedNormalSharpness = 0.85f; // [0.0..1.0] 0=soft pillowy, 1=extruded flat-top tiny blocks
    float generatedNormalCrevice   = 0.35f; // [0.0..1.0] recessed base seam darkening
    float rainbowStrength          = 1.00f; // [0.0..2.0]
    float beltOfVenusStrength      = 1.00f; // [0.0..2.0]
    float iceHaloStrength          = 1.00f; // [0.0..2.0]
    float cloudLightningStrength   = 1.00f; // [0.0..2.0]
    float rainPuddleCoverage       = 0.55f; // [0.0..1.0]
    float rainRippleStrength       = 1.00f; // [0.0..2.0]
    float rainRippleSpeed          = 1.00f; // [0.0..3.0]
    float snowSandSparkleStrength  = 1.00f; // [0.0..2.0]
    float sparkleDensity           = 1.00f; // [0.25..2.0]
    float shorelineFoamStrength    = 1.00f; // [0.0..2.0]
    float shorelineFoamWidth       = 0.30f; // [0.05..0.80]
    float waterDispersionStrength  = 1.00f; // [0.0..2.0]
    float iridescenceStrength      = 0.65f; // [0.0..2.0]
    float purkinjeStrength         = 0.75f; // [0.0..2.0]
    float purkinjeThreshold        = 0.06f; // [0.01..0.25]
    float heatShimmerStrength      = 0.80f; // [0.0..2.0]
    float heatShimmerSpeed         = 1.00f; // [0.0..3.0]
    float starGlareStrength        = 0.65f; // [0.0..2.0]
    float starGlareThreshold       = 3.50f; // [1.0..12.0]

    // --- Atmosphere & Horizon Cohesion (all live-toggleable in F8, atomically persisted) ---
    bool  lodEdgeDecontaminate               = true;
    bool  enablePhysicalAtmosphere           = true;
    bool  enableValleyMist                   = true;
    float valleyMistStrength                 = 1.00f; // [0.0..2.5]
    bool  enableAlpenglow                    = true;
    bool  enableCloudShadows                 = true;
    bool  enableLodGodrays                   = true;
    bool  enableLodWaterReflections          = true;
    bool  enableDistantTerrainShadowsOnNative = true;

    // --- Transient Session Overrides (never persisted to JSON) ---
    int   biomePreviewOverride    = -1; // -1=Auto (World), 0..N-1=Biome Archetype Preview
    int   cloudPreviewOverride    = -1; // -1=Auto (Biome's Cloud Preset), 0..N-1=Force Preview Preset
    bool  triggerEndFlashNow      = false; // WO-021: transient trigger from F8 button
    bool  bypassToVibrantVisuals  = false; // w88: A/B benchmark passthrough to native Mojang Vibrant Visuals
};

inline std::atomic<bool> g_BypassToVibrantVisuals{ false };
[[nodiscard]] inline bool IsBypassToVibrantVisuals() noexcept {
    return g_BypassToVibrantVisuals.load(std::memory_order_relaxed);
}

/// Live GPU/CPU frametime & VRAM telemetry snapshot displayed in the F8 overlay.
struct TelemetrySnapshot {
    double   fps           = 0.0;
    double   presentMs     = 0.0;
    double   totalVptGpuMs = 0.0;
    double   unpackMs      = 0.0;
    double   actorSkinMs   = 0.0;
    double   tlasMs        = 0.0;
    double   transUnpackMs = 0.0;
    double   dsMs          = 0.0;
    double   b0Ms          = 0.0;
    double   b1B3Ms        = 0.0;
    double   b1VisMs       = 0.0;
    double   b2TraceMs     = 0.0;
    double   b3ResMs       = 0.0;
    double   b4vMs         = 0.0;
    double   b4aMs         = 0.0;
    double   b4bMs         = 0.0;
    double   b4CompMs      = 0.0;
    double   rayqueryMs    = 0.0;
    double   dlssMs        = 0.0;
    double   c2TransMs     = 0.0;
    double   hdrBlitMs     = 0.0;
    double   glassMs       = 0.0;
    double   postMs        = 0.0;
    double   prehudMs      = 0.0;
    double   finalMs       = 0.0;
    double   mojangPreMs   = 0.0;
    double   mojangMidMs   = 0.0;
    double   mojangFwdMs   = 0.0;
    double   mojangPostMs  = 0.0;
    double   presentWaitMs = 0.0;
    double   cpuPreDxrMs    = 0.0;
    double   cpuDxrMs       = 0.0;
    double   cpuPresentMs   = 0.0;
    float    detectedNativeChunks     = 16.0f;
    bool     lodProviderConnected     = false;
    bool     simpleFancyModeDetected  = false;
    double   streamerMs     = 0.0;
    double   cpuReflexMs    = 0.0;
    double   cpuHooksMs     = 0.0;
    double   cpuGameLogicMs = 0.0;
    double   p50Ms         = 0.0;
    double   p95Ms         = 0.0;
    double   p99Ms         = 0.0;
    double   onePctLowFps  = 0.0;
    uint32_t vramUsageMb   = 0u;
    uint32_t vramBudgetMb  = 0u;
    uint32_t renderW       = 0u;
    uint32_t renderH       = 0u;
    uint32_t outputW       = 0u;
    uint32_t outputH       = 0u;
    uint32_t swapW         = 0u;
    uint32_t swapH         = 0u;
    uint32_t activeTlas    = 0u;
    uint32_t activeEmit    = 0u;
    uint32_t actorDraws    = 0u;
    uint32_t actorTris     = 0u;
    uint32_t entityMvCount = 0u;
    int      eyeMedium     = 0;
    char     activeBiomeName[64]{ "unknown" };
    int      activeDimensionId  = 0;
    float    activeRainLevel    = 0.0f;
    float    activeThunderLevel = 0.0f;
};

/// Applies one of the 4 curated quality presets (0=RTX 3050 60fps, 1=Balanced, 2=Quality, 3=Ultra).
void ApplyQualityPreset(VibrantPtSettings& s, int presetIndex) noexcept;

/// Returns 0..3 if all 7 performance knobs match a preset, or -1 for Custom.
[[nodiscard]] int MatchQualityPreset(const VibrantPtSettings& s) noexcept;

class SettingsStore {
public:
    static SettingsStore& Instance() noexcept;

    /// Initializes persistence paths (vibrantpt_settings.json next to VibrantPT.dll),
    /// loading existing JSON or migrating legacy shaderpack.txt values once on first boot.
    void Initialize(const std::filesystem::path& modDirectory);

    [[nodiscard]] VibrantPtSettings Snapshot() const noexcept;
    void Update(const VibrantPtSettings& next, bool persistToDisk = true);
    void ResetDefaults(bool persistToDisk = true);

    /// Incremented on every Update/ResetDefaults so DLSS/renderer consumers detect changes cheaply.
    [[nodiscard]] uint64_t Revision() const noexcept { return mRevision.load(std::memory_order_acquire); }

    [[nodiscard]] bool IsFirstRun() const noexcept { return mFirstRun.load(std::memory_order_acquire); }
    void ApplyLowVramDefaultsIfFirstRun(uint32_t vramBudgetMb);

    /// Saves current settings immediately to vibrantpt_settings.json.
    bool Save() const;

    /// Returns path of vibrantpt_settings.json for display in the F8 overlay.
    [[nodiscard]] std::string SettingsPathUtf8() const;

    /// Telemetry bridge updated by D3D12Runtime and read by ImGuiOverlay.
    void UpdateTelemetry(const TelemetrySnapshot& snap) noexcept;
    void SetBiomeTelemetry(std::string_view biomeName, int dimId, float rain, float thunder) noexcept;
    [[nodiscard]] TelemetrySnapshot Telemetry() const noexcept;

    /// Lock-free mirror for worker-thread RenderChunkBuilder::build_ao detour.
    [[nodiscard]] bool StripVanillaVertexAO() const noexcept { return mStripVanillaVertexAO.load(std::memory_order_relaxed); }

    /// Eye medium (0=air, 1=water, 2=lava) fed by the world adapter.
    void SetEyeMedium(int medium) noexcept { mEyeMedium.store(medium, std::memory_order_relaxed); }
    [[nodiscard]] int EyeMedium() const noexcept { return mEyeMedium.load(std::memory_order_relaxed); }

    /// Set when world camera is active for >=60 frames without Vibrant Visuals MRTs (Simple/Fancy mode).
    void SetSimpleFancyModeDetected(bool v) noexcept { mSimpleFancyModeDetected.store(v, std::memory_order_relaxed); }
    [[nodiscard]] bool SimpleFancyModeDetected() const noexcept { return mSimpleFancyModeDetected.load(std::memory_order_relaxed); }

    /// One-click CSV benchmark trigger from the F8 overlay.
    void RequestBenchmark(uint32_t frames = 300u, float delaySec = 0.0f) noexcept {
        mBenchRequestDelayMs.store(
            static_cast<uint32_t>(std::max(delaySec, 0.0f) * 1000.0f + 0.5f),
            std::memory_order_relaxed
        );
        mBenchRequestFrames.store(frames, std::memory_order_release);
    }
    uint32_t ConsumeBenchmarkRequest(float* outDelaySec = nullptr) noexcept {
        const uint32_t frames = mBenchRequestFrames.exchange(0u, std::memory_order_acq_rel);
        if (frames > 0u && outDelaySec != nullptr) {
            *outDelaySec = static_cast<float>(mBenchRequestDelayMs.load(std::memory_order_relaxed)) * 0.001f;
        }
        return frames;
    }

    /// One-click End Light Flash trigger from the F8 overlay.
    void RequestEndFlash() noexcept { mEndFlashRequest.store(true, std::memory_order_release); }
    bool ConsumeEndFlashRequest() noexcept { return mEndFlashRequest.exchange(false, std::memory_order_acq_rel); }

private:
    SettingsStore() = default;

    bool LoadFromJsonFile(const std::filesystem::path& path, VibrantPtSettings& out) const;
    bool ImportLegacyShaderpackTxt(const std::filesystem::path& path, VibrantPtSettings& out) const;

    mutable std::mutex    mMutex;
    VibrantPtSettings     mSettings{};
    TelemetrySnapshot     mTelemetry{};
    std::filesystem::path mJsonPath;
    bool                  mInitialized = false;
    std::atomic<bool>     mFirstRun{ false };
    std::atomic<bool>     mLowVramChecked{ false };
    std::atomic<uint64_t> mRevision{ 1ull };
    std::atomic<int>      mEyeMedium{ 0 };
    std::atomic<uint32_t> mBenchRequestFrames{ 0u };
    std::atomic<uint32_t> mBenchRequestDelayMs{ 0u };
    std::atomic<bool>     mStripVanillaVertexAO{ true };
    std::atomic<bool>     mEndFlashRequest{ false };
    std::atomic<bool>     mSimpleFancyModeDetected{ false };
    char                  mBiomeName[64]{ "unknown" };
    int                   mDimensionId  = 0;
    float                 mRainLevel    = 0.0f;
    float                 mThunderLevel = 0.0f;
};

} // namespace vibrantpt::core
