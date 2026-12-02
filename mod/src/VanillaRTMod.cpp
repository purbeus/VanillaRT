#include "VanillaRTMod.h"

#define LL_MEMORY_OPERATORS
#include <ll/api/memory/MemoryOperators.h>
#include <ll/api/mod/RegisterHelper.h>

namespace vanillart {

VanillaRTMod& VanillaRTMod::getInstance() {
    static VanillaRTMod instance(*ll::mod::NativeMod::current());
    return instance;
}

bool VanillaRTMod::load() {
    auto& logger = getSelf().getLogger();
    logger.info("VanillaRT: loading (DXR 1.1 + DLSS Ray Reconstruction companion for Arke)");

    mRuntime = std::make_unique<RuntimeBridge>();
    const auto diag = mRuntime->Load(getSelf().getModDir().wstring());

    if (diag.streamlineInitialized) {
        logger.info("VanillaRT: NVIDIA Streamline initialized (mode: Balanced)");
    } else {
        logger.warn("VanillaRT: sl.interposer.dll not found or Streamline init failed; running in passthrough diagnostic mode");
    }

    return true;
}

bool VanillaRTMod::enable() {
    auto& logger = getSelf().getLogger();

    if (mRuntime && mRuntime->Enable()) {
        logger.info("VanillaRT: D3D12 / Arke pipeline hooks installed");
        return true;
    }

    logger.error("VanillaRT: failed to install D3D12 / Arke pipeline hooks");
    return false;
}

bool VanillaRTMod::disable() {
    auto& logger = getSelf().getLogger();
    logger.info("VanillaRT: disabling hooks and releasing D3D12/Streamline resources");

    if (mRuntime) {
        mRuntime->Disable();
    }

    return true;
}

} // namespace vanillart

LL_REGISTER_MOD(vanillart::VanillaRTMod, vanillart::VanillaRTMod::getInstance());
