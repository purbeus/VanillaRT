#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace vanillart::core {

/// Unified live settings owned by VanillaRT (persisted to vanillart_settings.json).
/// Decouples all DXR, DLSS-RR, lighting, sky/fog, water/glass, and Stage D post-processing
/// settings from Arke's shaderpack.txt so changes in the in-game F8 overlay apply immediately
/// with zero shader recompilation.
struct VanillaRTSettings {
    // --- Performance & Upscaling ---
    bool  enableDlssRr        = true;
    int   dlssMode            = 1; // 0=UltraPerf, 1=Perf, 2=Balanced, 3=Quality, 4=DLAA
    int   dlssRrPreset        = 1; // 0=PresetD, 1=PresetE (Optimal), 2=PresetF (Transformer)
    int   directLightSamples  = 1; // 0=Low(2+2), 1=Balanced(4+2), 2=High(8+4)
    int   volumetricQuality   = 1; // 0=Off, 1=Performance, 2=High
    int   reflectionQuality   = 1; // 0=SpecOnly, 1=Performance(48m/56m), 2=High(72m/96m)
    int   sharcUpdateRate     = 1; // 0=1/8, 1=1/4, 2=1/2
    int   bloomQuality        = 1; // 0=Off, 1=Fast Dual, 2=Full
    bool  entityMotionVectors = true;

    // --- Direct & Indirect Lighting ---
    float sunBrightness       = 1.00f;
    float moonBrightness      = 0.35f;
    float giBounceStrength    = 1.00f;
    bool  tintedShadows       = true;
    float shadowSoftness      = 1.00f;
    bool  bayerCrush          = true;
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
    float saturationPct           = 1.15f;
    bool  showVersionBadge        = true;
    int   debugView               = 0; // 0=Final, 1=Raw HDR, 2=No Snap, 3=MotionVec, 4=Normals, 5=Albedo
};

/// Live GPU/CPU frametime & VRAM telemetry snapshot displayed in the F8 overlay.
struct TelemetrySnapshot {
    double   fps           = 0.0;
    double   presentMs     = 0.0;
    double   tlasMs        = 0.0;
    double   dsMs          = 0.0;
    double   b0Ms          = 0.0;
    double   b1VisMs       = 0.0;
    double   b2TraceMs     = 0.0;
    double   b3ResMs       = 0.0;
    double   b4CompMs      = 0.0;
    double   dlssMs        = 0.0;
    double   c2TransMs     = 0.0;
    double   postMs        = 0.0;
    double   finalMs       = 0.0;
    double   streamerMs    = 0.0;
    uint32_t vramUsageMb   = 0u;
    uint32_t vramBudgetMb  = 0u;
    uint32_t renderW       = 0u;
    uint32_t renderH       = 0u;
    uint32_t outputW       = 0u;
    uint32_t outputH       = 0u;
    uint32_t activeTlas    = 0u;
    uint32_t activeEmit    = 0u;
    uint32_t entityMvCount = 0u;
    int      eyeMedium     = 0;
};

/// Applies one of the 4 curated quality presets (0=RTX 3050 60fps, 1=Balanced, 2=Quality, 3=Ultra).
void ApplyQualityPreset(VanillaRTSettings& s, int presetIndex) noexcept;

/// Returns 0..3 if all 7 performance knobs match a preset, or -1 for Custom.
[[nodiscard]] int MatchQualityPreset(const VanillaRTSettings& s) noexcept;

class SettingsStore {
public:
    static SettingsStore& Instance() noexcept;

    /// Initializes persistence paths (vanillart_settings.json next to vanillart-mod.dll),
    /// loading existing JSON or migrating legacy shaderpack.txt values once on first boot.
    void Initialize(const std::filesystem::path& modDirectory);

    [[nodiscard]] VanillaRTSettings Snapshot() const noexcept;
    void Update(const VanillaRTSettings& next, bool persistToDisk = true);
    void ResetDefaults(bool persistToDisk = true);

    /// Incremented on every Update/ResetDefaults so DLSS/renderer consumers detect changes cheaply.
    [[nodiscard]] uint64_t Revision() const noexcept { return mRevision.load(std::memory_order_acquire); }

    [[nodiscard]] bool IsFirstRun() const noexcept { return mFirstRun.load(std::memory_order_acquire); }
    void ApplyLowVramDefaultsIfFirstRun(uint32_t vramBudgetMb);

    /// Saves current settings immediately to vanillart_settings.json.
    bool Save() const;

    /// Returns path of vanillart_settings.json for display in the F8 overlay.
    [[nodiscard]] std::string SettingsPathUtf8() const;

    /// Telemetry bridge updated by D3D12ArkeHook and read by ImGuiOverlay.
    void UpdateTelemetry(const TelemetrySnapshot& snap) noexcept;
    [[nodiscard]] TelemetrySnapshot Telemetry() const noexcept;

    /// Eye medium (0=air, 1=water, 2=lava) fed by the world adapter.
    void SetEyeMedium(int medium) noexcept { mEyeMedium.store(medium, std::memory_order_relaxed); }
    [[nodiscard]] int EyeMedium() const noexcept { return mEyeMedium.load(std::memory_order_relaxed); }

    /// One-click CSV benchmark trigger from the F8 overlay.
    void RequestBenchmark(uint32_t frames = 300u) noexcept { mBenchRequestFrames.store(frames, std::memory_order_release); }
    uint32_t ConsumeBenchmarkRequest() noexcept { return mBenchRequestFrames.exchange(0u, std::memory_order_acq_rel); }

private:
    SettingsStore() = default;

    bool LoadFromJsonFile(const std::filesystem::path& path, VanillaRTSettings& out) const;
    bool ImportLegacyShaderpackTxt(const std::filesystem::path& path, VanillaRTSettings& out) const;

    mutable std::mutex    mMutex;
    VanillaRTSettings     mSettings{};
    TelemetrySnapshot     mTelemetry{};
    std::filesystem::path mJsonPath;
    bool                  mInitialized = false;
    std::atomic<bool>     mFirstRun{ false };
    std::atomic<bool>     mLowVramChecked{ false };
    std::atomic<uint64_t> mRevision{ 1ull };
    std::atomic<int>      mEyeMedium{ 0 };
    std::atomic<uint32_t> mBenchRequestFrames{ 0u };
};

} // namespace vanillart::core
