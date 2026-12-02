#pragma once

#include "RuntimeBridge.h"

#include <ll/api/mod/NativeMod.h>
#include <memory>

namespace vanillart {

class VanillaRTMod {
public:
    explicit VanillaRTMod(ll::mod::NativeMod& self) : mSelf(self) {}
    ~VanillaRTMod() = default;

    [[nodiscard]] static VanillaRTMod& getInstance();

    [[nodiscard]] ll::mod::NativeMod& getSelf() const noexcept { return mSelf; }

    bool load();
    bool enable();
    bool disable();

private:
    ll::mod::NativeMod&            mSelf;
    std::unique_ptr<RuntimeBridge> mRuntime;
};

} // namespace vanillart
