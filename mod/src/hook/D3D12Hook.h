#pragma once

#include "hook/D3D12ArkeHook.h"

#include <d3d12.h>
#include <deque>
#include <atomic>

namespace vanillart::hook {

/// Internal shared helpers between D3D12ArkeHook.cpp, D3D12Hook.cpp, and RenderDragonSplice.cpp.
extern thread_local int g_InternalCallDepth;

struct ScopedInternalGuard {
    ScopedInternalGuard() noexcept { ++g_InternalCallDepth; }
    ~ScopedInternalGuard() noexcept { --g_InternalCallDepth; }
};

bool IsProcessTerminating() noexcept;
void FlushCommandQueueIdle(ID3D12Device* device, ID3D12CommandQueue* queue) noexcept;
void WriteCalibrationLine(const char* line) noexcept;
bool SyncSettingsStoreToStreamline(dlss::StreamlineManager* slMgr) noexcept;

} // namespace vanillart::hook
