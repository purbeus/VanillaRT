#include "interop/InteropHost.h"
#include "interop/BedrockHostApiV1.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace vibrantpt::interop {

static_assert(sizeof(BedrockLodLiveSpanV1) == 12u, "BedrockLodLiveSpanV1 must be exactly 12 bytes");
static_assert(sizeof(BedrockLodLiveChunkV1) == 540u + BEDROCK_LOD_LIVE_MAX_SPANS * 12u, "BedrockLodLiveChunkV1 size mismatch");

InteropHost& InteropHost::Instance() noexcept {
    static InteropHost* sInst = new InteropHost();
    return *sInst;
}

bool InteropHost::RegisterProvider(const BedrockLodProviderV1* provider) noexcept {
    constexpr size_t kMinProviderSize = offsetof(BedrockLodProviderV1, OnLiveChunkSnapshot);
    if (provider == nullptr ||
        provider->abiVersion != BEDROCK_MOD_INTEROP_ABI_V1 ||
        provider->structSize < kMinProviderSize) {
        return false;
    }
    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* q = nullptr;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mProvider = {};
        const size_t copyBytes = std::min<size_t>(provider->structSize, sizeof(BedrockLodProviderV1));
        std::memcpy(&mProvider, provider, copyBytes);
        const bool hasLiveCb = (provider->structSize >= sizeof(BedrockLodProviderV1)) &&
                               (mProvider.OnLiveChunkSnapshot != nullptr);
        mHasLiveChunkCb.store(hasLiveCb, std::memory_order_release);
        mHasProvider.store(true, std::memory_order_release);
        dev = mDevice;
        q   = mQueue;
    }
    if (dev != nullptr && provider->OnDeviceReady != nullptr) {
        provider->OnDeviceReady(provider->userData, dev, q);
    }
    return true;
}

void InteropHost::UnregisterProvider(const BedrockLodProviderV1* provider) noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mHasProvider.load(std::memory_order_acquire)) return;
    if (provider == nullptr || mProvider.userData == provider->userData) {
        mHasProvider.store(false, std::memory_order_release);
        mHasLiveChunkCb.store(false, std::memory_order_release);
        mLodActive.store(false, std::memory_order_release);
        mLodMaxDistBlocks.store(0.0f, std::memory_order_relaxed);
        mLodFogDensity.store(0.0f, std::memory_order_relaxed);
        mLodFadeStartBlocks.store(0.0f, std::memory_order_relaxed);
        mLastLodOutputs = {};
        mHasLastLodOutputs = false;
        mProvider = {};
    }
}

void InteropHost::NotifyDeviceReady(ID3D12Device* device, ID3D12CommandQueue* queue) noexcept {
    BedrockLodProviderV1 snap{};
    bool has = false;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mDevice = device;
        mQueue  = queue;
        has = mHasProvider.load(std::memory_order_acquire);
        if (has) snap = mProvider;
    }
    if (has && snap.OnDeviceReady != nullptr && device != nullptr) {
        snap.OnDeviceReady(snap.userData, device, queue);
    }
}

void InteropHost::NotifyCameraAndEnv(const BedrockLodFrameInputV1& input) noexcept {
    if (!mHasProvider.load(std::memory_order_acquire)) return;
    BedrockLodProviderV1 snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasProvider.load(std::memory_order_acquire)) return;
        snap = mProvider;
    }
    if (snap.OnCameraAndEnv != nullptr) {
        snap.OnCameraAndEnv(snap.userData, &input);
    }
}

void InteropHost::NotifyChunkBuilt(int32_t cx, int32_t cy, int32_t cz, void* chunkSource) noexcept {
    if (!mHasProvider.load(std::memory_order_acquire)) return;
    BedrockLodProviderV1 snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasProvider.load(std::memory_order_acquire)) return;
        snap = mProvider;
    }
    if (snap.OnChunkBuilt != nullptr) {
        snap.OnChunkBuilt(snap.userData, cx, cy, cz, chunkSource);
    }
}

void InteropHost::NotifyBlockChanged(int32_t bx, int32_t by, int32_t bz, void* chunkSource) noexcept {
    if (!mHasProvider.load(std::memory_order_acquire)) return;
    BedrockLodProviderV1 snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasProvider.load(std::memory_order_acquire)) return;
        snap = mProvider;
    }
    if (snap.OnBlockChanged != nullptr) {
        snap.OnBlockChanged(snap.userData, bx, by, bz, chunkSource);
    }
}

void InteropHost::NotifyLiveChunkSnapshot(const BedrockLodLiveChunkV1& snapshot) noexcept {
    if (!mHasLiveChunkCb.load(std::memory_order_acquire)) return;
    if (snapshot.structSize != sizeof(BedrockLodLiveChunkV1) || snapshot.spanCount > BEDROCK_LOD_LIVE_MAX_SPANS) return;
    void (*fn)(const BedrockLodLiveChunkV1*) = nullptr;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasProvider.load(std::memory_order_acquire)) return;
        if (mProvider.structSize >= sizeof(BedrockLodProviderV1)) {
            fn = mProvider.OnLiveChunkSnapshot;
        }
    }
    if (fn != nullptr) {
        fn(&snapshot);
    }
}

void InteropHost::NotifyWorldReset(int32_t newDimensionId) noexcept {
    mLodActive.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mLastLodOutputs    = {};
        mHasLastLodOutputs = false;
    }
    if (HMODULE hHost = ::GetModuleHandleW(L"BedrockInjector.dll")) {
        if (auto fn = reinterpret_cast<PFN_BedrockInjector_QueryHostApiV1>(::GetProcAddress(hHost, "BedrockInjector_QueryHostApiV1"))) {
            if (const BedrockHostApiV1* hostApi = fn(BEDROCK_HOST_API_ABI_V1); hostApi && hostApi->NotifyWorldReset) {
                hostApi->NotifyWorldReset(newDimensionId);
            }
        }
    }
    if (!mHasProvider.load(std::memory_order_acquire)) return;
    BedrockLodProviderV1 snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasProvider.load(std::memory_order_acquire)) return;
        snap = mProvider;
    }
    if (snap.OnWorldReset != nullptr) {
        snap.OnWorldReset(snap.userData, newDimensionId);
    }
}

bool InteropHost::RecordLodPasses(
    ID3D12Device*                    device,
    ID3D12GraphicsCommandList*       cmdList,
    const BedrockLodRenderContextV1& ctx,
    BedrockLodOutputsV1&             out
) noexcept {
    out = {};
    out.structSize = sizeof(BedrockLodOutputsV1);
    out.abiVersion = BEDROCK_MOD_INTEROP_ABI_V1;
    if (!mHasProvider.load(std::memory_order_acquire) || device == nullptr || cmdList == nullptr) {
        return false;
    }
    BedrockLodProviderV1 snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasProvider.load(std::memory_order_acquire)) return false;
        snap = mProvider;
    }
    if (snap.RecordLodPasses == nullptr) {
        mLodActive.store(false, std::memory_order_release);
        return false;
    }
    snap.RecordLodPasses(snap.userData, device, cmdList, &ctx, &out);
    const bool ok = (out.hasValidOutput != 0u && out.lodColor != nullptr && out.lodLinearDepth != nullptr);
    mLodActive.store(ok, std::memory_order_release);
    if (ok) {
        mLodFadeStartBlocks.store(out.fadeStartBlocks, std::memory_order_relaxed);
        mLodMaxDistBlocks.store(out.maxLodDistBlocks, std::memory_order_relaxed);
        mLodFogDensity.store(out.fogDensity, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(mMutex);
        mLastLodOutputs    = out;
        mHasLastLodOutputs = true;
    } else {
        std::lock_guard<std::mutex> lock(mMutex);
        mLastLodOutputs    = {};
        mHasLastLodOutputs = false;
    }
    return ok;
}

bool InteropHost::CopyLastLodOutputs(BedrockLodOutputsV1& out) const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mHasLastLodOutputs || mLastLodOutputs.hasValidOutput == 0u) {
        out = {};
        return false;
    }
    out = mLastLodOutputs;
    return true;
}

void InteropHost::DrawLodImGuiSection(const BedrockLodUiApiV1* ui) noexcept {
    if (!mHasProvider.load(std::memory_order_acquire) || ui == nullptr) return;
    BedrockLodProviderV1 snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasProvider.load(std::memory_order_acquire)) return;
        snap = mProvider;
    }
    if (snap.OnDrawImGuiSection != nullptr) {
        snap.OnDrawImGuiSection(snap.userData, ui);
    }
}

void InteropHost::NotifyBeforeResize() noexcept {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mLastLodOutputs    = {};
        mHasLastLodOutputs = false;
    }
    if (!mHasProvider.load(std::memory_order_acquire)) return;
    BedrockLodProviderV1 snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasProvider.load(std::memory_order_acquire)) return;
        snap = mProvider;
    }
    if (snap.OnBeforeResize != nullptr) {
        snap.OnBeforeResize(snap.userData);
    }
}

void InteropHost::NotifyShutdown(bool processTerminating) noexcept {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mLastLodOutputs    = {};
        mHasLastLodOutputs = false;
    }
    if (!mHasProvider.load(std::memory_order_acquire)) return;
    BedrockLodProviderV1 snap{};
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasProvider.load(std::memory_order_acquire)) return;
        snap = mProvider;
    }
    if (snap.OnShutdown != nullptr) {
        snap.OnShutdown(snap.userData, processTerminating ? 1u : 0u);
    }
}

ID3D12Device* InteropHost::Device() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mDevice;
}

ID3D12CommandQueue* InteropHost::CommandQueue() const noexcept {
    std::lock_guard<std::mutex> lock(mMutex);
    return mQueue;
}

namespace {

uint32_t HostIsReady() { return InteropHost::Instance().IsHostReady() ? 1u : 0u; }
int      HostRegister(const BedrockLodProviderV1* p) { return InteropHost::Instance().RegisterProvider(p) ? 1 : 0; }
void     HostUnregister(const BedrockLodProviderV1* p) { InteropHost::Instance().UnregisterProvider(p); }
ID3D12Device*       HostGetDevice() { return InteropHost::Instance().Device(); }
ID3D12CommandQueue* HostGetQueue()  { return InteropHost::Instance().CommandQueue(); }
uint32_t HostGetVramTier() { return InteropHost::Instance().VramTier(); }

const VibrantPtInteropHostV1 g_HostTable{
    sizeof(VibrantPtInteropHostV1),
    BEDROCK_MOD_INTEROP_ABI_V1,
    &HostIsReady,
    &HostRegister,
    &HostUnregister,
    &HostGetDevice,
    &HostGetQueue,
    &HostGetVramTier
};

} // namespace
} // namespace vibrantpt::interop

extern "C" __declspec(dllexport) const VibrantPtInteropHostV1* VibrantPT_QueryInteropV1(uint32_t requestedAbiVersion) {
    if (requestedAbiVersion != BEDROCK_MOD_INTEROP_ABI_V1) {
        return nullptr;
    }
    return &vibrantpt::interop::g_HostTable;
}
