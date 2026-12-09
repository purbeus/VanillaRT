#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vanillart::standalone {

/// Runtime IDA-style AOB pattern scanner over the host executable's .text section.
class PatternScanner {
public:
    static bool GetHostTextSection(
        uintptr_t& outModuleBase,
        uintptr_t& outTextStart,
        size_t&    outTextSize,
        uint32_t&  outTimeDateStamp,
        uint32_t&  outSizeOfImage
    ) noexcept;

    /// Scans the host .text section for `pattern` (e.g. "48 89 5C ? ? 57").
    /// Appends matching RVAs (matchAddr - moduleBase) to `outRvas` up to `maxMatches`.
    /// Returns total matches found (capped at `maxMatches`).
    static size_t ScanTextUnique(
        const char*             pattern,
        std::vector<uintptr_t>& outRvas,
        size_t                  maxMatches = 4u
    ) noexcept;

    /// Resolves any address inside a function body to its true .pdata function entry RVA.
    static uintptr_t ResolveFunctionStartRva(uintptr_t hitAddr, uintptr_t moduleBase) noexcept;
};

} // namespace vanillart::standalone
