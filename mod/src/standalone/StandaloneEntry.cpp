#include "RuntimeBridge.h"
#include "core/LogDir.h"
#include "interop/BedrockHostApiV1.h"
#include "interop/InteropHost.h"
#include "standalone/BedrockOffsets.h"
#include "standalone/StandaloneWorldAdapter.h"

#include <Windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>

extern "C" std::atomic<int> g_StandaloneSehProbeDepth{ 0 };

namespace {

HMODULE                        g_SelfModule = nullptr;
PVOID                          g_VehHandle  = nullptr;
std::mutex                     g_LogMutex;
std::filesystem::path          g_LogPathW;
wchar_t                        g_CrashLogPathW[MAX_PATH]{};
vibrantpt::RuntimeBridge*      g_RuntimeBridge = nullptr;

// S-05: Lock-free startup-cached module address ranges so StandaloneVehHandler NEVER calls
// GetModuleHandleExA/GetModuleFileNameA (which acquire the Windows Loader Lock).
struct VehModRange {
    uintptr_t base;
    uintptr_t end;
    char      name[48];
};
constexpr size_t    kMaxVehModRanges = 8u;
VehModRange         g_VehModRanges[kMaxVehModRanges]{};
std::atomic<size_t> g_VehModRangeCount{ 0u };

void CacheVehModuleRange(HMODULE mod, const char* label) noexcept {
    if (mod == nullptr || label == nullptr) return;
    const auto* base = reinterpret_cast<const uint8_t*>(mod);
    const auto* dos  = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage == 0u) return;
    const size_t idx = g_VehModRangeCount.load(std::memory_order_relaxed);
    if (idx >= kMaxVehModRanges) return;
    g_VehModRanges[idx].base = reinterpret_cast<uintptr_t>(base);
    g_VehModRanges[idx].end  = g_VehModRanges[idx].base + static_cast<uintptr_t>(nt->OptionalHeader.SizeOfImage);
    std::snprintf(g_VehModRanges[idx].name, sizeof(g_VehModRanges[idx].name), "%s", label);
    g_VehModRangeCount.store(idx + 1u, std::memory_order_release);
}

void InitVehModuleRanges(HMODULE selfMod) noexcept {
    g_VehModRangeCount.store(0u, std::memory_order_relaxed);
    CacheVehModuleRange(selfMod, "VibrantPT.dll");
    CacheVehModuleRange(GetModuleHandleW(nullptr), "Minecraft.Windows.exe");
    CacheVehModuleRange(GetModuleHandleW(L"BedrockInjector.dll"), "BedrockInjector.dll");
    CacheVehModuleRange(GetModuleHandleW(L"BedrockLOD.dll"), "BedrockLOD.dll");
}

const BedrockHostApiV1* QueryHostApiV1() noexcept {
    static std::atomic<const BedrockHostApiV1*> sCached{ nullptr };
    const BedrockHostApiV1* p = sCached.load(std::memory_order_acquire);
    if (p != nullptr) return p;
    HMODULE hHost = GetModuleHandleW(L"BedrockInjector.dll");
    if (hHost == nullptr) return nullptr;
    auto fn = reinterpret_cast<PFN_BedrockInjector_QueryHostApiV1>(GetProcAddress(hHost, "BedrockInjector_QueryHostApiV1"));
    if (fn == nullptr) return nullptr;
    p = fn(BEDROCK_HOST_API_ABI_V1);
    if (p != nullptr && p->abiVersion == BEDROCK_HOST_API_ABI_V1) {
        sCached.store(p, std::memory_order_release);
        return p;
    }
    return nullptr;
}

bool IsProcessTerminatingStandalone() noexcept {
    using RtlDllShutdownInProgressFn = BOOLEAN(NTAPI*)();
    static RtlDllShutdownInProgressFn sFn = []() noexcept -> RtlDllShutdownInProgressFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<RtlDllShutdownInProgressFn>(GetProcAddress(ntdll, "RtlDllShutdownInProgress")) : nullptr;
    }();
    return (sFn != nullptr) && (sFn() != 0);
}

void EnsureLogPath() noexcept {
    if (!g_LogPathW.empty()) return;
    wchar_t tmpW[MAX_PATH]{};
    const DWORD n = vibrantpt::core::GetLogDirW(MAX_PATH, tmpW);
    if (n > 0u && n < MAX_PATH - 32u) {
        const std::filesystem::path dir(std::wstring(tmpW, n));
        g_LogPathW = dir / L"vibrantpt_standalone.log";
        const std::wstring crashW = (dir / L"vibrantpt_crash.log").wstring();
        if (crashW.size() < MAX_PATH) {
            std::wmemcpy(g_CrashLogPathW, crashW.c_str(), crashW.size() + 1u);
        }
    }
}

LONG CALLBACK StandaloneVehHandler(PEXCEPTION_POINTERS info) noexcept {
    if (info == nullptr || info->ExceptionRecord == nullptr) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    // w39e: Never block on disk I/O when an intentional SEH struct probe is active.
    if (g_StandaloneSehProbeDepth.load(std::memory_order_relaxed) > 0) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code == 0xE06D7363u || code == 0x406D1388u || code == 0x80000003u) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (code != EXCEPTION_ACCESS_VIOLATION &&
        code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != 0xC0000409u) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    const uintptr_t addrVal = reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const char*     modNameA = "<unknown>";
    uintptr_t       rva      = 0u;
    const size_t    nRanges  = g_VehModRangeCount.load(std::memory_order_acquire);
    for (size_t i = 0u; i < nRanges && i < kMaxVehModRanges; ++i) {
        if (addrVal >= g_VehModRanges[i].base && addrVal < g_VehModRanges[i].end) {
            modNameA = g_VehModRanges[i].name;
            rva      = addrVal - g_VehModRanges[i].base;
            break;
        }
    }

    uintptr_t rip = 0u, rsp = 0u, rax = 0u, rcx = 0u, rdx = 0u, r8 = 0u, r9 = 0u;
    if (info->ContextRecord != nullptr) {
        rip = info->ContextRecord->Rip;
        rsp = info->ContextRecord->Rsp;
        rax = info->ContextRecord->Rax;
        rcx = info->ContextRecord->Rcx;
        rdx = info->ContextRecord->Rdx;
        r8  = info->ContextRecord->R8;
        r9  = info->ContextRecord->R9;
    }
    const ULONG_PTR info0 = (info->ExceptionRecord->NumberParameters > 0u) ? info->ExceptionRecord->ExceptionInformation[0] : 0u;
    const ULONG_PTR info1 = (info->ExceptionRecord->NumberParameters > 1u) ? info->ExceptionRecord->ExceptionInformation[1] : 0u;

    if (g_CrashLogPathW[0] != L'\0') {
        HANDLE hFile = CreateFileW(
            g_CrashLogPathW,
            FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        if (hFile != INVALID_HANDLE_VALUE) {
            char buf[1024]{};
            const int len = std::snprintf(
                buf, sizeof(buf),
                "CRASH code=0x%08lX rip=0x%llX mod=\"%s\"+0x%llX "
                "rcx=0x%llX rdx=0x%llX r8=0x%llX r9=0x%llX rax=0x%llX rsp=0x%llX "
                "info0=0x%llX info1=0x%llX\r\n",
                static_cast<unsigned long>(code),
                static_cast<unsigned long long>(rip),
                modNameA,
                static_cast<unsigned long long>(rva),
                static_cast<unsigned long long>(rcx),
                static_cast<unsigned long long>(rdx),
                static_cast<unsigned long long>(r8),
                static_cast<unsigned long long>(r9),
                static_cast<unsigned long long>(rax),
                static_cast<unsigned long long>(rsp),
                static_cast<unsigned long long>(info0),
                static_cast<unsigned long long>(info1)
            );
            if (len > 0) {
                DWORD written = 0u;
                WriteFile(hFile, buf, static_cast<DWORD>(len), &written, nullptr);
                FlushFileBuffers(hFile);
            }
            CloseHandle(hFile);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void WriteStandaloneLog(const char* level, const char* msg) noexcept {
    if (const BedrockHostApiV1* host = QueryHostApiV1(); host != nullptr && host->LogMessage != nullptr) {
        host->LogMessage("VPT", level ? level : "INFO", msg ? msg : "");
        return;
    }
    std::lock_guard<std::mutex> lock(g_LogMutex);
    EnsureLogPath();
    if (g_LogPathW.empty()) return;
    HANDLE hFile = CreateFileW(
        g_LogPathW.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char hdr[96]{};
    const int hdrLen = std::snprintf(
        hdr, sizeof(hdr),
        "[%04u-%02u-%02u %02u:%02u:%02u.%03u] [%s] ",
        st.wYear, st.wMonth, st.wDay,
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        level ? level : "INFO"
    );
    DWORD written = 0u;
    if (hdrLen > 0) {
        WriteFile(hFile, hdr, static_cast<DWORD>(hdrLen), &written, nullptr);
    }
    if (msg != nullptr) {
        WriteFile(hFile, msg, static_cast<DWORD>(std::strlen(msg)), &written, nullptr);
    }
    const char crlf[] = "\r\n";
    WriteFile(hFile, crlf, 2u, &written, nullptr);
    CloseHandle(hFile);
}

void LogInfoCb(const char* msg) { WriteStandaloneLog("INFO", msg); }
void LogWarnCb(const char* msg) { WriteStandaloneLog("WARN", msg); }
void LogErrorCb(const char* msg) { WriteStandaloneLog("ERROR", msg); }

void LogHostPeMetadata() noexcept {
    HMODULE hostMod = GetModuleHandleW(nullptr);
    if (hostMod == nullptr) {
        WriteStandaloneLog("WARN", "Host GetModuleHandleW(nullptr) returned null");
        return;
    }

    wchar_t exePathW[MAX_PATH]{};
    GetModuleFileNameW(hostMod, exePathW, MAX_PATH);
    char exePathA[MAX_PATH * 2]{};
    WideCharToMultiByte(CP_UTF8, 0, exePathW, -1, exePathA, sizeof(exePathA), nullptr, nullptr);

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(hostMod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        WriteStandaloneLog("WARN", "Host executable missing MZ signature");
        return;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        reinterpret_cast<const uint8_t*>(hostMod) + dos->e_lfanew
    );
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        WriteStandaloneLog("WARN", "Host executable missing PE signature");
        return;
    }

    char buf[768]{};
    std::snprintf(
        buf, sizeof(buf),
        "Host PE: path=\"%s\" base=0x%p TimeDateStamp=0x%08lX SizeOfImage=0x%08lX",
        exePathA,
        static_cast<const void*>(hostMod),
        static_cast<unsigned long>(nt->FileHeader.TimeDateStamp),
        static_cast<unsigned long>(nt->OptionalHeader.SizeOfImage)
    );
    WriteStandaloneLog("INFO", buf);
}

DWORD WINAPI StandaloneInitThread(LPVOID param) {
    HMODULE hMod = static_cast<HMODULE>(param);

    if (const BedrockHostApiV1* host = QueryHostApiV1(); host == nullptr || host->LogMessage == nullptr) {
        std::lock_guard<std::mutex> lock(g_LogMutex);
        EnsureLogPath();
        if (!g_LogPathW.empty()) {
            HANDLE hTrunc = CreateFileW(
                g_LogPathW.c_str(),
                GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );
            if (hTrunc != INVALID_HANDLE_VALUE) CloseHandle(hTrunc);
        }
    }

    WriteStandaloneLog("INFO", "VibrantPT StandaloneInitThread started");
    LogHostPeMetadata();

    wchar_t modPathW[MAX_PATH]{};
    GetModuleFileNameW(hMod, modPathW, MAX_PATH);
    std::filesystem::path modDir = std::filesystem::path(modPathW).parent_path();

    char modDirA[MAX_PATH * 2]{};
    WideCharToMultiByte(CP_UTF8, 0, modDir.c_str(), -1, modDirA, sizeof(modDirA), nullptr, nullptr);

    vibrantpt::PlatformServices services{};
    services.logInfo  = &LogInfoCb;
    services.logWarn  = &LogWarnCb;
    services.logError = &LogErrorCb;

    g_RuntimeBridge = new vibrantpt::RuntimeBridge();
    const vibrantpt::RuntimeDiagnostics diag = g_RuntimeBridge->Load(modDir.wstring(), services);
    const bool enabled = g_RuntimeBridge->Enable();

    vibrantpt::standalone::BedrockOffsets offsets;
    offsets.LoadAndScan(modDir);
    const bool worldHooked = vibrantpt::standalone::StandaloneWorldAdapter::Instance().Install(
        g_RuntimeBridge, offsets, &LogInfoCb
    );
    vibrantpt::interop::InteropHost::Instance().SetHostReady(true);

    char resBuf[768]{};
    std::snprintf(
        resBuf, sizeof(resBuf),
        "RuntimeBridge init complete: modDir=\"%s\" loadHooks=%d streamlineInit=%d enableHooks=%d peKey=%s worldHooked=%d",
        modDirA,
        diag.hooksInstalled ? 1 : 0,
        diag.streamlineInitialized ? 1 : 0,
        enabled ? 1 : 0,
        offsets.HostPeKey().c_str(),
        worldHooked ? 1 : 0
    );
    WriteStandaloneLog("INFO", resBuf);
    return 0u;
}

} // namespace

extern "C" void VibrantPtBeginSehProbe() noexcept {
    g_StandaloneSehProbeDepth.fetch_add(1, std::memory_order_relaxed);
    if (const BedrockHostApiV1* h = QueryHostApiV1(); h != nullptr && h->BeginSehProbe != nullptr) {
        h->BeginSehProbe();
    }
}

extern "C" void VibrantPtEndSehProbe() noexcept {
    if (const BedrockHostApiV1* h = QueryHostApiV1(); h != nullptr && h->EndSehProbe != nullptr) {
        h->EndSehProbe();
    }
    g_StandaloneSehProbeDepth.fetch_sub(1, std::memory_order_relaxed);
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReasonForCall, LPVOID lpReserved) {
    switch (ulReasonForCall) {
    case DLL_PROCESS_ATTACH: {
        DisableThreadLibraryCalls(hModule);
        g_SelfModule = hModule;
        // S-06: Pin VibrantPT.dll in-process so FreeLibrary can never unload code under live hooks/threads.
        HMODULE pinned = nullptr;
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(hModule),
            &pinned
        );
        EnsureLogPath();
        InitVehModuleRanges(hModule);
        // Skip duplicate VEH when priority-5 BedrockInjector.dll owns the unified VEH crash logger
        if (GetModuleHandleW(L"BedrockInjector.dll") == nullptr) {
            g_VehHandle = AddVectoredExceptionHandler(1u, &StandaloneVehHandler);
        }
        HANDLE hThread = CreateThread(nullptr, 0u, &StandaloneInitThread, hModule, 0u, nullptr);
        if (hThread != nullptr) {
            CloseHandle(hThread);
        }
        break;
    }
    case DLL_PROCESS_DETACH: {
        vibrantpt::interop::InteropHost::Instance().NotifyShutdown(lpReserved != nullptr || IsProcessTerminatingStandalone());
        if (g_VehHandle != nullptr) {
            RemoveVectoredExceptionHandler(g_VehHandle);
            g_VehHandle = nullptr;
        }
        if (lpReserved == nullptr && !IsProcessTerminatingStandalone() && g_RuntimeBridge != nullptr) {
            vibrantpt::standalone::StandaloneWorldAdapter::Instance().Uninstall();
            g_RuntimeBridge->Disable();
            delete g_RuntimeBridge;
            g_RuntimeBridge = nullptr;
        }
        break;
    }
    default:
        break;
    }
    return TRUE;
}
