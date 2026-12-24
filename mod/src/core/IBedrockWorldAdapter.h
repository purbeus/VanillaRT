#pragma once

#include "RuntimeBridge.h"
#include <cstdint>

namespace vibrantpt::core {

/// Phase 1 Decoupling Boundary (DECOUPLING_INVESTIGATION.md):
/// Isolates the engine-agnostic DXR/SHaRC/ReSTIR/DLSS-RR/Post/Overlay core from
/// Minecraft Bedrock world access (currently legacy-loader in StandaloneEntry.cpp;
/// swappable to a standalone pattern-scanned/offsets.json backend in Phase 2).
class IBedrockWorldAdapter {
public:
    virtual ~IBedrockWorldAdapter() = default;

    /// Returns a short diagnostic name for the active world adapter (e.g. "Bedrock-26.60").
    [[nodiscard]] virtual const char* AdapterName() const noexcept = 0;

    /// Returns the camera eye medium for the current frame (0 = air, 1 = water, 2 = lava).
    [[nodiscard]] virtual int CurrentEyeMedium() const noexcept = 0;

    /// Returns true once the world camera & chunk streamer have produced at least one valid frame.
    [[nodiscard]] virtual bool IsWorldActive() const noexcept = 0;
};

} // namespace vibrantpt::core
