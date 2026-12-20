#include <Windows.h>
#include <TlHelp32.h>
#include <objbase.h>
#include <shellapi.h>
#include <ShObjIdl.h>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kMinecraftAumid[] = L"Microsoft.MinecraftUWP_8wekyb3d8bbwe!Game";
constexpr wchar_t kFallbackExePath[] = L"C:\\XboxGames\\Minecraft for Windows\\Content\\Minecraft.Windows.exe";

bool IsMinecraftProcessPid(DWORD pid) {
    if (pid == 0u) return false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0u);
    if (snap == INVALID_HANDLE_VALUE) return false;

    bool match = false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == pid && _wcsicmp(pe.szExeFile, L"Minecraft.Windows.exe") == 0) {
                match = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return match;
}

std::vector<DWORD> FindMinecraftPids() {
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0u);
    if (snap == INVALID_HANDLE_VALUE) return pids;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"Minecraft.Windows.exe") == 0) {
                pids.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

bool ContainsPid(const std::vector<DWORD>& list, DWORD pid) {
    for (DWORD p : list) {
        if (p == pid) return true;
    }
    return false;
}

std::wstring DefaultDllPath() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir(exePath);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        dir.resize(slash + 1u);
    } else {
        dir.clear();
    }
    return dir + L"vanillart-standalone.dll";
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    bool waitMode   = false;
    bool nowaitMode = false;
    bool launchMode = false;
    std::wstring dllArg;

    for (int i = 1; i < argc; ++i) {
        if (std::wcscmp(argv[i], L"--wait") == 0) {
            waitMode = true;
        } else if (std::wcscmp(argv[i], L"--nowait") == 0) {
            nowaitMode = true;
        } else if (std::wcscmp(argv[i], L"--launch") == 0) {
            launchMode = true;
            waitMode   = true;
        } else {
            dllArg = argv[i];
        }
    }

    if (dllArg.empty()) {
        dllArg = DefaultDllPath();
    }

    wchar_t fullDllPath[MAX_PATH]{};
    const DWORD fullLen = GetFullPathNameW(dllArg.c_str(), MAX_PATH, fullDllPath, nullptr);
    if (fullLen == 0u || fullLen >= MAX_PATH) {
        std::fwprintf(stderr, L"[vanillart-inject] Failed to resolve DLL path: %s (err=%lu)\n", dllArg.c_str(), GetLastError());
        return 1;
    }

    if (GetFileAttributesW(fullDllPath) == INVALID_FILE_ATTRIBUTES) {
        std::fwprintf(stderr, L"[vanillart-inject] DLL not found: %s\n", fullDllPath);
        return 1;
    }

    DWORD targetPid = 0u;
    if (launchMode || (waitMode && !nowaitMode)) {
        const std::vector<DWORD> initialPids = FindMinecraftPids();
        if (launchMode) {
            const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const bool comInitOk = SUCCEEDED(comHr);
            std::wprintf(L"[vanillart-inject] Launching Minecraft for Windows (AUMID=%s)...\n", kMinecraftAumid);

            bool launched = false;
            DWORD launchedPid = 0u;

            // Primary: IApplicationActivationManager::ActivateApplication
            IApplicationActivationManager* pAam = nullptr;
            HRESULT hr = CoCreateInstance(
                CLSID_ApplicationActivationManager,
                nullptr,
                CLSCTX_INPROC_SERVER,
                IID_IApplicationActivationManager,
                reinterpret_cast<void**>(&pAam)
            );
            if (SUCCEEDED(hr) && pAam != nullptr) {
                hr = pAam->ActivateApplication(kMinecraftAumid, nullptr, AO_NONE, &launchedPid);
                pAam->Release();
                if (SUCCEEDED(hr)) {
                    launched = true;
                    std::wprintf(
                        L"[vanillart-inject] Launch method succeeded: IApplicationActivationManager::ActivateApplication (AUMID=%s, pid=%lu)\n",
                        kMinecraftAumid,
                        launchedPid
                    );
                } else {
                    std::fwprintf(stderr, L"[vanillart-inject] ActivateApplication failed (hr=0x%08lX), trying explorer.exe fallback...\n", hr);
                }
            } else {
                std::fwprintf(stderr, L"[vanillart-inject] CoCreateInstance(ApplicationActivationManager) failed (hr=0x%08lX), trying explorer.exe fallback...\n", hr);
            }

            // Fallback 1: explorer.exe shell:AppsFolder\<AUMID>
            if (!launched) {
                const std::wstring appsFolderArg = std::wstring(L"shell:AppsFolder\\") + kMinecraftAumid;
                HINSTANCE shRes = ShellExecuteW(
                    nullptr,
                    L"open",
                    L"explorer.exe",
                    appsFolderArg.c_str(),
                    nullptr,
                    SW_SHOWNORMAL
                );
                if (reinterpret_cast<INT_PTR>(shRes) > 32) {
                    launched = true;
                    std::wprintf(
                        L"[vanillart-inject] Launch method succeeded: ShellExecuteW(explorer.exe shell:AppsFolder) (AUMID=%s)\n",
                        kMinecraftAumid
                    );
                } else {
                    std::fwprintf(
                        stderr,
                        L"[vanillart-inject] Fallback 1 (explorer.exe shell:AppsFolder) failed (code=%Id), trying CreateProcessW fallback...\n",
                        reinterpret_cast<INT_PTR>(shRes)
                    );
                }
            }

            // Fallback 2: CreateProcessW on XboxGames binary
            if (!launched && GetFileAttributesW(kFallbackExePath) != INVALID_FILE_ATTRIBUTES) {
                STARTUPINFOW si{};
                si.cb = sizeof(si);
                PROCESS_INFORMATION pi{};
                if (CreateProcessW(
                        kFallbackExePath,
                        nullptr,
                        nullptr,
                        nullptr,
                        FALSE,
                        0,
                        nullptr,
                        L"C:\\XboxGames\\Minecraft for Windows\\Content",
                        &si,
                        &pi)) {
                    launched = true;
                    launchedPid = pi.dwProcessId;
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                    std::wprintf(
                        L"[vanillart-inject] Launch method succeeded: CreateProcessW(%s) (pid=%lu)\n",
                        kFallbackExePath,
                        launchedPid
                    );
                } else {
                    std::fwprintf(stderr, L"[vanillart-inject] Fallback 2 (CreateProcessW) failed (err=%lu)\n", GetLastError());
                }
            }

            if (comInitOk) {
                CoUninitialize();
            }

            if (!launched) {
                std::fwprintf(stderr, L"[vanillart-inject] All launch methods failed for AUMID=%s\n", kMinecraftAumid);
                return 10;
            }

            if (launchedPid != 0u && IsMinecraftProcessPid(launchedPid)) {
                targetPid = launchedPid;
            }
        }
        if (targetPid == 0u) {
            std::wprintf(L"[vanillart-inject] Waiting for Minecraft.Windows.exe (initial count=%zu)...\n", initialPids.size());
        }
        while (targetPid == 0u) {
            const std::vector<DWORD> curPids = FindMinecraftPids();
            for (DWORD p : curPids) {
                if (!ContainsPid(initialPids, p)) {
                    targetPid = p;
                    break;
                }
            }
            if (targetPid == 0u && initialPids.empty() && !curPids.empty()) {
                targetPid = curPids.front();
                break;
            }
            if (targetPid == 0u) {
                Sleep(5u);
            }
        }
    } else {
        const std::vector<DWORD> curPids = FindMinecraftPids();
        if (curPids.empty()) {
            std::fwprintf(stderr, L"[vanillart-inject] Minecraft.Windows.exe is not running (pass --wait to wait for launch).\n");
            return 2;
        }
        targetPid = curPids.front();
    }

    std::wprintf(L"[vanillart-inject] Target PID=%lu, DLL=%s\n", targetPid, fullDllPath);

    HANDLE hProc = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE,
        targetPid
    );
    if (hProc == nullptr) {
        const DWORD err = GetLastError();
        std::fwprintf(
            stderr,
            L"[vanillart-inject] OpenProcess failed (err=%lu).%s\n",
            err,
            (err == ERROR_ACCESS_DENIED) ? L" Try running from an elevated Administrator prompt." : L""
        );
        return 3;
    }

    const size_t bytes = (std::wcslen(fullDllPath) + 1u) * sizeof(wchar_t);
    void* remoteBuf = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (remoteBuf == nullptr) {
        std::fwprintf(stderr, L"[vanillart-inject] VirtualAllocEx failed (err=%lu)\n", GetLastError());
        CloseHandle(hProc);
        return 4;
    }

    if (!WriteProcessMemory(hProc, remoteBuf, fullDllPath, bytes, nullptr)) {
        std::fwprintf(stderr, L"[vanillart-inject] WriteProcessMemory failed (err=%lu)\n", GetLastError());
        VirtualFreeEx(hProc, remoteBuf, 0u, MEM_RELEASE);
        CloseHandle(hProc);
        return 5;
    }

    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto loadLibW = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(hKernel32, "LoadLibraryW"));
    if (loadLibW == nullptr) {
        std::fwprintf(stderr, L"[vanillart-inject] Failed to resolve LoadLibraryW\n");
        VirtualFreeEx(hProc, remoteBuf, 0u, MEM_RELEASE);
        CloseHandle(hProc);
        return 6;
    }

    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0u, loadLibW, remoteBuf, 0u, nullptr);
    if (hThread == nullptr) {
        std::fwprintf(stderr, L"[vanillart-inject] CreateRemoteThread failed (err=%lu)\n", GetLastError());
        VirtualFreeEx(hProc, remoteBuf, 0u, MEM_RELEASE);
        CloseHandle(hProc);
        return 7;
    }

    const DWORD waitRes = WaitForSingleObject(hThread, 15000u);
    DWORD exitCode = 0u;
    GetExitCodeThread(hThread, &exitCode);

    CloseHandle(hThread);
    if (waitRes == WAIT_OBJECT_0) VirtualFreeEx(hProc, remoteBuf, 0u, MEM_RELEASE);
    CloseHandle(hProc);

    if (waitRes != WAIT_OBJECT_0) {
        std::fwprintf(stderr, L"[vanillart-inject] Remote LoadLibraryW timed out or failed (waitRes=%lu)\n", waitRes);
        return 8;
    }
    if (exitCode == 0u) {
        std::fwprintf(
            stderr,
            L"[vanillart-inject] Remote LoadLibraryW returned NULL (check ACLs / %TEMP%\\vanillart_standalone.log).\n"
        );
        return 9;
    }

    std::wprintf(L"[vanillart-inject] Injected successfully! Remote HMODULE (low32)=0x%08lX\n", exitCode);
    return 0;
}
