#pragma once

#include <memory>
#include <string>

namespace vanillart {

struct RuntimeDiagnostics {
    bool streamlineInitialized = false;
    bool hooksInstalled        = false;
};

/// Isolates D3D12 / Streamline / DXR headers from LeviLamina's mc/_HeaderOutputPredefine.h.
class RuntimeBridge {
public:
    RuntimeBridge();
    ~RuntimeBridge();

    RuntimeBridge(const RuntimeBridge&)            = delete;
    RuntimeBridge& operator=(const RuntimeBridge&) = delete;

    RuntimeDiagnostics Load(const std::wstring& modDirectory);
    bool               Enable();
    void               Disable();

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace vanillart
