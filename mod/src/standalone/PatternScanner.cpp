#include "standalone/PatternScanner.h"

#include <Windows.h>
#include <cctype>
#include <cstring>

namespace vanillart::standalone {

namespace {

struct PatternByte {
    uint8_t value    = 0u;
    bool    wildcard = false;
};

bool ParsePattern(const char* pattern, std::vector<PatternByte>& out) noexcept {
    out.clear();
    if (pattern == nullptr) return false;
    const char* p = pattern;
    while (*p != '\0') {
        while (*p != '\0' && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (*p == '\0') break;
        if (*p == '?') {
            out.push_back(PatternByte{ 0u, true });
            while (*p == '?') ++p;
            continue;
        }
        auto hexVal = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        const int hi = hexVal(p[0]);
        const int lo = (p[1] != '\0') ? hexVal(p[1]) : -1;
        if (hi < 0 || lo < 0) return false;
        out.push_back(PatternByte{ static_cast<uint8_t>((hi << 4) | lo), false });
        p += 2;
    }
    return !out.empty();
}

} // namespace

bool PatternScanner::GetHostTextSection(
    uintptr_t& outModuleBase,
    uintptr_t& outTextStart,
    size_t&    outTextSize,
    uint32_t&  outTimeDateStamp,
    uint32_t&  outSizeOfImage
) noexcept {
    HMODULE hMod = GetModuleHandleW(nullptr);
    if (hMod == nullptr) return false;

    const auto base = reinterpret_cast<uintptr_t>(hMod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

    if (dos->e_lfanew < 0 || dos->e_lfanew > 0x10000) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    outModuleBase    = base;
    outTimeDateStamp = nt->FileHeader.TimeDateStamp;
    outSizeOfImage   = nt->OptionalHeader.SizeOfImage;
    if (outSizeOfImage < 0x1000u) return false;

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0u; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::strncmp(reinterpret_cast<const char*>(sec[i].Name), ".text", 5u) == 0) {
            const uint64_t va = sec[i].VirtualAddress;
            const uint64_t vs = sec[i].Misc.VirtualSize;
            if (va >= outSizeOfImage || vs == 0u) return false;
            const uint64_t maxVs = static_cast<uint64_t>(outSizeOfImage) - va;
            const uint64_t secEnd = va + (vs < maxVs ? vs : maxVs);
            if (secEnd <= outSizeOfImage) {
                outTextStart = base + static_cast<uintptr_t>(va);
                outTextSize  = static_cast<size_t>(secEnd - va);
                return outTextSize > 0u;
            }
        }
    }
    return false;
}

size_t PatternScanner::ScanTextUnique(
    const char*             pattern,
    std::vector<uintptr_t>& outRvas,
    size_t                  maxMatches
) noexcept {
    outRvas.clear();
    std::vector<PatternByte> pat;
    if (!ParsePattern(pattern, pat) || maxMatches == 0u) return 0u;

    uintptr_t base = 0u, textStart = 0u;
    size_t textSize = 0u;
    uint32_t ts = 0u, soi = 0u;
    if (!GetHostTextSection(base, textStart, textSize, ts, soi)) return 0u;
    if (textSize < pat.size()) return 0u;

    // Pick first non-wildcard byte as anchor for fast skip
    size_t anchorIdx = 0u;
    while (anchorIdx < pat.size() && pat[anchorIdx].wildcard) ++anchorIdx;

    const auto* text = reinterpret_cast<const uint8_t*>(textStart);
    const size_t limit = textSize - pat.size();

    if (anchorIdx == pat.size()) {
        // All wildcards (degenerate)
        outRvas.push_back(textStart - base);
        return 1u;
    }

    const uint8_t anchorVal = pat[anchorIdx].value;
    for (size_t i = 0u; i <= limit; ++i) {
        if (text[i + anchorIdx] != anchorVal) continue;
        bool match = true;
        for (size_t j = 0u; j < pat.size(); ++j) {
            if (!pat[j].wildcard && text[i + j] != pat[j].value) {
                match = false;
                break;
            }
        }
        if (match) {
            outRvas.push_back((textStart + i) - base);
            if (outRvas.size() >= maxMatches) break;
        }
    }
    return outRvas.size();
}

uintptr_t PatternScanner::ResolveFunctionStartRva(uintptr_t hitAddr, uintptr_t moduleBase) noexcept {
    DWORD64 imgBase = 0u;
    PRUNTIME_FUNCTION rtFn = RtlLookupFunctionEntry(static_cast<DWORD64>(hitAddr), &imgBase, nullptr);
    if (rtFn != nullptr) {
        return static_cast<uintptr_t>(rtFn->BeginAddress);
    }
    return (hitAddr >= moduleBase) ? (hitAddr - moduleBase) : 0u;
}

} // namespace vanillart::standalone
