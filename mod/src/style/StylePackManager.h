#pragma once

#include "core/SettingsStore.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace vanillart::style {

enum class StylePackTier : uint8_t {
    Core       = 0u,
    DataPack   = 1u,
    ShaderPack = 2u,
};

enum class StyleShaderSlot : uint32_t {
    FinalPost      = 0u,
    GlassComposite = 1u,
    Translucent    = 2u,
    Composite      = 3u,
    Count          = 4u,
};

struct StylePackStylization {
    bool  texelLocked              = false;
    bool  preDlssShadowSnap        = false;
    bool  postDlssTexelSnap        = false;
    bool  generatedNormals         = false;
    float generatedNormalMult      = 1.00f;
    float generatedNormalSharpness = 0.85f;
    float generatedNormalCrevice   = 0.35f;
    bool  bayerCrush               = false;
    float bayerLevels              = 31.0f;
    float skySteps                 = 0.0f;
    float skyDitherSize            = 0.0f;
};

struct StylePackInfo {
    std::string          id;
    std::string          name;
    std::string          version;
    std::string          author;
    std::string          description;
    std::filesystem::path folderPath;
    StylePackTier        tier          = StylePackTier::DataPack;
    bool                 isBuiltinCore = false;
    StylePackStylization stylization{};
    std::unordered_map<std::string, float> overrides;
    std::array<std::string, static_cast<size_t>(StyleShaderSlot::Count)> shaderRelPaths{};
};

/// Discovers, validates, activates, and hot-reloads drop-in Style Packs from <dll_dir>\packs\.
/// Index 0 is always "vibrantpt_core" (Pure VibrantPT — No Style Pack).
/// Deleting packs/dithertracer/ never breaks VibrantPT: it boots cleanly into vibrantpt_core.
class StylePackManager {
public:
    static StylePackManager& Instance() noexcept;

    /// Scans <dll_dir>\packs\*\pack.json. Safe to call live from F8 UI.
    void ScanPacks() noexcept;

    /// Activates packId (or falls back to vibrantpt_core if missing) and applies its
    /// stylization + overrides to `settings`, plus loads/compiles any Tier 2 shader hooks.
    bool ActivatePack(const std::string& packId, core::VanillaRTSettings& settings) noexcept;

    /// Re-reads the active pack's pack.json and reloads/recompiles its shaders live.
    bool ReloadActivePack(core::VanillaRTSettings& settings) noexcept;

    [[nodiscard]] std::vector<StylePackInfo> Packs() const noexcept;
    [[nodiscard]] std::string ActivePackId() const noexcept;
    [[nodiscard]] std::string LastError() const noexcept;
    void SetSlotError(const std::string& err) noexcept;

    [[nodiscard]] uint64_t PackGeneration() const noexcept { return mPackGeneration.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t ShaderGeneration() const noexcept { return mShaderGeneration.load(std::memory_order_acquire); }

    /// Copies compiled DXIL bytecode for a shader slot (empty if using VibrantPT core PSO).
    [[nodiscard]] std::vector<uint8_t> GetShaderBytecode(StyleShaderSlot slot) const noexcept;

    [[nodiscard]] std::filesystem::path PacksDirectory() const noexcept;
    [[nodiscard]] std::filesystem::path SdkDirectory() const noexcept;

private:
    StylePackManager() = default;

    void ResolveDirectoriesLocked() noexcept;
    bool ParsePackJson(const std::filesystem::path& jsonPath, StylePackInfo& outInfo, std::string& outErr) const noexcept;
    bool LoadSlotShader(const StylePackInfo& pack, StyleShaderSlot slot, std::vector<uint8_t>& outBytes, std::string& outErr) const noexcept;

    mutable std::mutex         mMutex;
    std::filesystem::path      mDllDir;
    std::filesystem::path      mPacksDir;
    std::filesystem::path      mSdkDir;
    bool                       mDirsResolved = false;

    std::vector<StylePackInfo> mPacks;
    std::string                mActivePackId = "vibrantpt_core";
    std::string                mLastError;
    std::array<std::vector<uint8_t>, static_cast<size_t>(StyleShaderSlot::Count)> mSlotBytecodes;
    std::atomic<uint64_t>      mPackGeneration{ 0ull };
    std::atomic<uint64_t>      mShaderGeneration{ 0ull };
};

} // namespace vanillart::style
