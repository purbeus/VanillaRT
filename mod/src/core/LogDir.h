#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace vibrantpt::core {

inline bool EnsureDirWritableW(const wchar_t* dir) noexcept {
    if (dir == nullptr || dir[0] == static_cast<wchar_t>(0)) return false;
    DWORD attr = ::GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        ::CreateDirectoryW(dir, nullptr);
        attr = ::GetFileAttributesW(dir);
    }
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0u) {
        return false;
    }
    // Verify write permission (critical under UWP AppContainer where parent dirs are RX-only)
    wchar_t probe[MAX_PATH]{};
    const size_t len = std::wcslen(dir);
    if (len + 20u >= MAX_PATH) return true;
    std::memcpy(probe, dir, len * sizeof(wchar_t));
    if (len > 0u && probe[len - 1u] != L'\\' && probe[len - 1u] != L'/') {
        probe[len] = L'\\';
        std::memcpy(probe + len + 1u, L".vpt_probe", 11u * sizeof(wchar_t));
    } else {
        std::memcpy(probe + len, L".vpt_probe", 11u * sizeof(wchar_t));
    }
    HANDLE h = ::CreateFileW(probe, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        ::CloseHandle(h);
        return true;
    }
    return false;
}

inline DWORD GetLogDirW(DWORD cap, wchar_t* out) noexcept {
    if (out == nullptr || cap == 0u) return 0u;
    static std::once_flag sInitOnce;
    static wchar_t sCached[MAX_PATH]{};
    static DWORD   sCachedLen = 0u;
    std::call_once(sInitOnce, []() noexcept {
        wchar_t cand[MAX_PATH]{};
        DWORD envLen = ::GetEnvironmentVariableW(L"VIBRANTPT_LOG_DIR", cand, MAX_PATH - 2u);
        if (envLen > 0u && envLen < MAX_PATH - 2u) {
            if (cand[envLen - 1u] != static_cast<wchar_t>(92) && cand[envLen - 1u] != static_cast<wchar_t>(47)) {
                cand[envLen++] = static_cast<wchar_t>(92);
                cand[envLen] = static_cast<wchar_t>(0);
            }
            if (EnsureDirWritableW(cand)) {
                std::memcpy(sCached, cand, (envLen + 1u) * sizeof(wchar_t));
                sCachedLen = envLen;
            }
        }
        if (sCachedLen == 0u) {
            HMODULE hSelf = nullptr;
            if (::GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(&GetLogDirW), &hSelf) && hSelf != nullptr) {
                wchar_t modPath[MAX_PATH]{};
                DWORD mLen = ::GetModuleFileNameW(hSelf, modPath, MAX_PATH);
                if (mLen > 0u && mLen < MAX_PATH - 16u) {
                    wchar_t* slash = nullptr;
                    for (DWORD i = 0u; i < mLen; ++i) {
                        if (modPath[i] == static_cast<wchar_t>(92) || modPath[i] == static_cast<wchar_t>(47)) slash = modPath + i;
                    }
                    if (slash != nullptr) {
                        *(slash + 1) = static_cast<wchar_t>(0);
                        // 1. Prefer ../logs/ when staged inside BedrockRuntime/VibrantPT/
                        wchar_t* parentSlash = nullptr;
                        for (wchar_t* p = modPath; p < slash; ++p) {
                            if (*p == static_cast<wchar_t>(92) || *p == static_cast<wchar_t>(47)) parentSlash = p;
                        }
                        if (parentSlash != nullptr) {
                            wchar_t parentLogs[MAX_PATH]{};
                            const size_t pLen = static_cast<size_t>((parentSlash + 1) - modPath);
                            if (pLen + 6u < MAX_PATH) {
                                std::memcpy(parentLogs, modPath, pLen * sizeof(wchar_t));
                                std::memcpy(parentLogs + pLen, L"logs\\", 6u * sizeof(wchar_t));
                                DWORD pattr = ::GetFileAttributesW(parentLogs);
                                if (pattr != INVALID_FILE_ATTRIBUTES && (pattr & FILE_ATTRIBUTE_DIRECTORY) != 0u &&
                                    EnsureDirWritableW(parentLogs)) {
                                    sCachedLen = static_cast<DWORD>(pLen + 5u);
                                    std::memcpy(sCached, parentLogs, (sCachedLen + 1u) * sizeof(wchar_t));
                                }
                            }
                        }
                        // 2. Fallback: <dll_dir>/logs/
                        if (sCachedLen == 0u) {
                            const size_t baseLen = static_cast<size_t>((slash + 1) - modPath);
                            if (baseLen + 6u < MAX_PATH) {
                                std::memcpy(modPath + baseLen, L"logs\\", 6u * sizeof(wchar_t));
                                if (EnsureDirWritableW(modPath)) {
                                    sCachedLen = static_cast<DWORD>(baseLen + 5u);
                                    std::memcpy(sCached, modPath, (sCachedLen + 1u) * sizeof(wchar_t));
                                }
                            }
                        }
                    }
                }
            }
        }
        if (sCachedLen == 0u) {
            sCachedLen = ::GetTempPathW(MAX_PATH, sCached);
        }
    });
    if (sCachedLen == 0u || sCachedLen >= cap) return ::GetTempPathW(cap, out);
    std::memcpy(out, sCached, (sCachedLen + 1u) * sizeof(wchar_t));
    return sCachedLen;
}

inline DWORD GetLogDirA(DWORD cap, char* out) noexcept {
    if (out == nullptr || cap == 0u) return 0u;
    wchar_t wdir[MAX_PATH]{};
    DWORD wlen = GetLogDirW(MAX_PATH, wdir);
    if (wlen == 0u) return ::GetTempPathA(cap, out);
    int n = ::WideCharToMultiByte(CP_UTF8, 0, wdir, static_cast<int>(wlen), out, static_cast<int>(cap - 1u), nullptr, nullptr);
    if (n <= 0) return ::GetTempPathA(cap, out);
    out[n] = static_cast<char>(0);
    return static_cast<DWORD>(n);
}

inline bool IsLikelyUserPtr(const void* p, uintptr_t alignMask = 7u) noexcept {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return (a >= 0x100000ull) && (a <= 0x00007FFFFFFEFFFFull) && ((a & alignMask) == 0u);
}

inline bool IsReadableUserMemory(const void* p, size_t bytes, uintptr_t alignMask = 7u) noexcept {
    if (!IsLikelyUserPtr(p, alignMask)) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQuery(p, &mbi, sizeof(mbi)) == 0u) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD prot = mbi.Protect & 0xFFu;
    if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) return false;
    const bool readable =
        prot == PAGE_READONLY || prot == PAGE_READWRITE || prot == PAGE_WRITECOPY ||
        prot == PAGE_EXECUTE_READ || prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY;
    if (!readable) return false;
    const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    const uintptr_t addr = reinterpret_cast<uintptr_t>(p);
    return (addr >= base) && ((addr - base) + bytes <= mbi.RegionSize);
}

} // namespace vibrantpt::core
