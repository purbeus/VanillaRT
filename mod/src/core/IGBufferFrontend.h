#pragma once

#include "ContractABI.h"
#include <cstdint>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct IDXGISwapChain;

namespace vanillart::core {

/// Phase 1 Decoupling Boundary (DECOUPLING_INVESTIGATION.md):
/// Isolates the DXR lighting, DLSS-RR, HLSL post-processing, and F8 overlay core from
/// the G-buffer rasterizer frontend (currently Arke/Iris via D3D12ArkeHook; swappable
/// to a native RenderDragon / Vibrant Visuals D3D12 frontend in Phase 3).
class IGBufferFrontend {
public:
    virtual ~IGBufferFrontend() = default;

    /// Returns a short diagnostic name for the active frontend (e.g. "Arke-D3D12").
    [[nodiscard]] virtual const char* FrontendName() const noexcept = 0;

    [[nodiscard]] virtual bool IsInstalled() const noexcept = 0;
    [[nodiscard]] virtual ID3D12Device* Device() const noexcept = 0;
    [[nodiscard]] virtual const abi::ArkeFrameResources& FrameResources() const noexcept = 0;
    [[nodiscard]] virtual uint32_t FrameIndex() const noexcept = 0;
};

} // namespace vanillart::core
