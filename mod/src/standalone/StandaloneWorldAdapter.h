#pragma once

#include "RuntimeBridge.h"
#include "core/IBedrockWorldAdapter.h"
#include "standalone/BedrockOffsets.h"

#include <atomic>
#include <cstdint>

namespace vibrantpt::standalone {

/// Phase 2 Stage 1 Standalone World Adapter (w26):
/// Uses MinHook + BedrockOffsets (AOB-scanned RVAs & verified struct offsets)
/// to feed live camera, environment, and F8 input lock into RuntimeBridge
/// with zero legacy-loader dependency.
class StandaloneWorldAdapter final : public core::IBedrockWorldAdapter {
public:
    static StandaloneWorldAdapter& Instance() noexcept;

    bool Install(
        RuntimeBridge*        bridge,
        const BedrockOffsets& offsets,
        void (*logFn)(const char*) = nullptr
    ) noexcept;
    void Uninstall() noexcept;

    // core::IBedrockWorldAdapter
    [[nodiscard]] const char* AdapterName() const noexcept override { return "Standalone-AOB-1.26"; }
    [[nodiscard]] int CurrentEyeMedium() const noexcept override { return mEyeMedium.load(std::memory_order_relaxed); }
    [[nodiscard]] bool IsWorldActive() const noexcept override { return mWorldActive.load(std::memory_order_acquire); }
    void SetEyeMedium(int med) noexcept { mEyeMedium.store(med, std::memory_order_relaxed); }

private:
    StandaloneWorldAdapter() = default;

    RuntimeBridge*       mBridge  = nullptr;
    BedrockStructOffsets mStructs{};
    bool                 mOffsetsVerified = false;
    void (*mLogFn)(const char*) = nullptr;

    std::atomic<bool> mInstalled{ false };
    std::atomic<bool> mWorldActive{ false };
    std::atomic<int>  mEyeMedium{ 0 };
    uint32_t          mCamLogCounter = 0u;
    bool              mLoggedBadCam  = false;
};

} // namespace vibrantpt::standalone
