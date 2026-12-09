#pragma once

#include "core/BiomeAtmosphere.h"
#include "core/SettingsStore.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace vanillart::core {

struct CloudShapePreset {
    std::string name{ "Classic Cumulus" };
    // Deck 1 (Lower)
    float coverage            = 0.42f; // [0.0..1.0]  (used in Preview mode & "Copy Deck to Biome")
    float altitude            = 192.0f;// [140..250]
    float thickness           = 6.0f;  // [1.0..14.0]
    float macroCumulusWeight  = 0.78f; // [0.0..1.5]
    float midClumpWeight      = 0.22f; // [0.0..1.5]
    float fineBreakupWeight   = 0.14f; // [0.0..1.5]
    float streakAnisotropy    = 0.00f; // [0.0..1.0]
    float verticalTaper       = 0.18f; // [0.0..0.6]
    float edgeBevel           = 0.55f; // [0.0..1.5]
    float selfShadowDepth     = 0.95f; // [0.2..2.0]
    float silverLiningSss     = 1.00f; // [0.0..2.5]
    float frontContrast       = 0.18f; // [0.0..0.45]
    float windSpeed           = 1.00f; // [0.0..4.0]  (blocks/sec, CPU-integrated)
    float cloudTint[3]{ 1.0f, 1.0f, 1.0f };
    // Deck 2 (Upper)
    float upperCoverage       = 0.25f; // [0.0..0.9]
    float upperAltitudeOffset = 48.0f; // [12.0..96.0]
    float upperThickness      = 8.0f;  // [2.0..24.0]
    float upperStreakWeight   = 0.65f; // [0.0..1.0]
    float upperOpacity        = 0.72f; // [0.0..1.0]
};

class CloudShapeStore {
public:
    static CloudShapeStore& Instance() noexcept;

    void Initialize(const std::filesystem::path& configDir);
    bool Load(const std::filesystem::path& path);
    bool Save(const std::filesystem::path& path) const;
    bool Save() const;
    void ResetToDefaults(bool persist = true);

    [[nodiscard]] std::vector<CloudShapePreset> Snapshot() const;
    [[nodiscard]] int Count() const noexcept;
    [[nodiscard]] CloudShapePreset GetClamped(int index) const;

    int  AddPreset(const CloudShapePreset& preset);
    int  ClonePreset(int index);
    void UpdatePreset(int index, const CloudShapePreset& preset);
    bool DeletePreset(int index);

    [[nodiscard]] uint64_t Version() const noexcept { return mVersion.load(std::memory_order_acquire); }
    [[nodiscard]] std::string JsonPathUtf8() const;

private:
    CloudShapeStore();

    mutable std::mutex            mMutex;
    std::vector<CloudShapePreset> mPresets;
    std::filesystem::path         mJsonPath;
    bool                          mInitialized = false;
    std::atomic<uint64_t>         mVersion{ 1ull };
};

bool ExportShippingDefaultsInl(
    const std::filesystem::path&                outPath,
    const VanillaRTSettings&                    s,
    const std::vector<BiomeAtmosphereProfile>&  biomes,
    const std::vector<CloudShapePreset>&        clouds,
    std::string*                                outActualPath = nullptr
);

} // namespace vanillart::core
