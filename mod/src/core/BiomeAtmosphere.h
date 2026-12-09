#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace vanillart::core {

inline constexpr int kCloudNoiseTypeCount = 5;
inline constexpr const char* kCloudNoiseTypeLabels[kCloudNoiseTypeCount] = {
    "Classic Cumulus",
    "Wispy Stratus",
    "Tall Puffy Tropical",
    "Heavy Overcast",
    "Sparse Desert Wisps"
};

struct BiomeTodKeyframe {
    float skyTint[3]{ 1.0f, 1.0f, 1.0f };
    float fogTint[3]{ 1.0f, 1.0f, 1.0f };
    float sunTint[3]{ 1.0f, 1.0f, 1.0f };
    float fogDensityMult   = 1.0f;
    float sunIntensityMult = 1.0f;
};

struct BiomeAtmosphereProfile {
    std::string name{ "Temperate (Default)" };
    std::string matchTokens{ "plains, meadow" };
    int   dimensionFilter    = 0;     // -1=Any, 0=Overworld, 1=Nether, 2=End
    int   cloudNoiseType     = 0;     // 0..4
    float skyZenithTint[3]{ 0.38f, 0.68f, 1.12f };
    float skyHorizonTint[3]{ 0.72f, 0.90f, 1.12f };
    float cloudCoverage      = 0.42f; // [0..1]
    float cloudThickness     = 6.0f;  // [1..14]
    float cloudAltitude      = 192.0f;// [140..250]
    float cloudUpperCoverage = 0.25f; // [0..0.8]
    float cloudTint[3]{ 1.0f, 1.0f, 1.0f };
    float fogColor[3]{ 0.64f, 0.86f, 1.14f };
    float fogDensityScale    = 1.0f;  // [0..3.0]
    float groundMistDensity  = 0.45f; // [0..3.0]
    float groundMistHeight   = 12.0f; // [2..40]
    float waterTint[3]{ 0.92f, 0.98f, 1.05f };
    float waterClarityScale  = 1.0f;  // [0.2..2.0]
    float colorGradeTemp     = 0.02f; // [-0.25..+0.25]
    float colorGradeSat      = 1.0f;  // [0.6..1.25]
    // --- WO-021: Per-biome ambient & 4-phase Time-of-Day keyframes ---
    float ambientTint[3]{ 1.0f, 1.0f, 1.0f };
    float ambientFloor       = 1.0f;  // [0.0..3.0]
    BiomeTodKeyframe todKeyframes[4]{}; // 0=Dawn, 1=Noon, 2=Dusk, 3=Midnight
};

inline void GetCloudNoiseScaleAndWispy(int cloudNoiseType, float& outScaleXZ, float& outWispyMix) noexcept {
    switch (cloudNoiseType) {
    case 1:  outScaleXZ = 0.62f; outWispyMix = 0.85f; break; // Wispy Stratus
    case 2:  outScaleXZ = 1.35f; outWispyMix = 0.15f; break; // Tall Puffy Tropical
    case 3:  outScaleXZ = 0.50f; outWispyMix = 0.55f; break; // Heavy Overcast
    case 4:  outScaleXZ = 0.78f; outWispyMix = 0.95f; break; // Sparse Desert Wisps
    default: outScaleXZ = 1.00f; outWispyMix = 0.00f; break; // Classic Cumulus
    }
}

class BiomeArchetypeStore {
public:
    static BiomeArchetypeStore& Instance() noexcept;

    void Initialize(const std::filesystem::path& modDirectory);
    bool Load(const std::filesystem::path& path);
    bool Save(const std::filesystem::path& path) const;
    bool Save() const;
    void ResetDefaults(bool persist = true);

    [[nodiscard]] std::vector<BiomeAtmosphereProfile> Snapshot() const;
    [[nodiscard]] int Count() const noexcept;
    [[nodiscard]] BiomeAtmosphereProfile GetProfile(int idx) const;
    void UpdateProfile(int idx, const BiomeAtmosphereProfile& profile);

    int AddArchetype(int cloneFromIdx);
    bool RemoveArchetype(int idx);
    bool AssignBiomeToArchetype(std::string_view biomeName, int targetIdx);

    [[nodiscard]] BiomeAtmosphereProfile ResolveProfile(std::string_view biomeName, int dimId) const;
    bool ExportCppDefaults(const std::filesystem::path& outPath, std::string* outActualPath = nullptr) const;

    [[nodiscard]] uint64_t Version() const noexcept { return mVersion.load(std::memory_order_acquire); }
    [[nodiscard]] std::string JsonPathUtf8() const;

private:
    BiomeArchetypeStore();

    mutable std::mutex                  mMutex;
    std::vector<BiomeAtmosphereProfile> mProfiles;
    std::filesystem::path               mJsonPath;
    bool                                mInitialized = false;
    std::atomic<uint64_t>               mVersion{ 1ull };
};

[[nodiscard]] inline BiomeAtmosphereProfile ResolveBiomeAtmosphereProfile(std::string_view name, int dimensionId) noexcept {
    return BiomeArchetypeStore::Instance().ResolveProfile(name, dimensionId);
}

[[nodiscard]] inline BiomeAtmosphereProfile GetBiomeAtmosphereProfileByIndex(int idx) noexcept {
    return BiomeArchetypeStore::Instance().GetProfile(idx);
}

} // namespace vanillart::core
