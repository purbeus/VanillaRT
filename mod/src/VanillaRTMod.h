#pragma once

#include "RuntimeBridge.h"

#include <ll/api/mod/NativeMod.h>
#include <memory>

namespace vanillart {

class VanillaRTMod {
public:
    explicit VanillaRTMod(ll::mod::NativeMod& self) : mSelf(&self) {}
    ~VanillaRTMod() = default;

    [[nodiscard]] static VanillaRTMod& initInstance(ll::mod::NativeMod& self);
    [[nodiscard]] static VanillaRTMod* tryGetInstance() noexcept;

    [[nodiscard]] ll::mod::NativeMod& getSelf() const noexcept { return *mSelf; }
    [[nodiscard]] RuntimeBridge*      getRuntime() const noexcept { return mRuntime.get(); }

    bool load();
    bool enable();
    bool disable();

private:
    ll::mod::NativeMod*            mSelf = nullptr;
    std::unique_ptr<RuntimeBridge> mRuntime;
};

} // namespace vanillart
