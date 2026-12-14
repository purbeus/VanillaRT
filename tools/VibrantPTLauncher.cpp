// VibrantPT 1.0 — Compact Native Win32 Launcher (tools/VibrantPTLauncher.cpp)
// Zero external runtime dependencies: standard Windows system DLLs only.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <AclAPI.h>
#include <CommCtrl.h>
#include <sddl.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr int kIdComboPack   = 101;
constexpr int kIdBtnLaunch   = 102;
constexpr int kIdBtnFixAcl   = 103;
constexpr int kIdBtnPacks    = 104;
constexpr int kIdBtnLogs     = 105;
constexpr int kIdBtnRescan   = 106;
constexpr int kIdLblPeStatus = 201;
constexpr int kIdLblAclStat  = 202;
constexpr int kIdLblPackDesc = 203;
constexpr int kIdLblStatus   = 204;

struct PackEntry {
    std::string id;
    std::string name;
    std::string version;
    std::string author;
    std::string description;
    bool        texelLocked = false;
};

struct LauncherState {
    std::filesystem::path  exeDir;
    std::filesystem::path  packsDir;
    std::filesystem::path  logsDir;
    std::filesystem::path  settingsPath;
    std::vector<PackEntry> packs;
    std::string            activePackId = "dithertracer";
    std::wstring           peStatusText;
    bool                   aclOk = false;
    HWND                   hwnd = nullptr;
    HFONT                  fontTitle = nullptr;
    HFONT                  fontUi    = nullptr;
};

LauncherState g_State;

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string ReadTextFile(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return {};
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

bool ExtractJsonStr(const std::string& text, const std::string& key, std::string& out) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    pos = text.find('"', pos + 1);
    if (pos == std::string::npos) return false;
    ++pos;
    size_t end = text.find('"', pos);
    if (end == std::string::npos) return false;
    out = text.substr(pos, end - pos);
    return true;
}

bool ExtractJsonBool(const std::string& text, const std::string& key, bool& out) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) ++pos;
    if (text.compare(pos, 4, "true") == 0) { out = true; return true; }
    if (text.compare(pos, 5, "false") == 0) { out = false; return true; }
    return false;
}

std::string DetectBedrockPeKey() {
    std::vector<std::filesystem::path> cands;
    std::error_code ec;
    const std::filesystem::path wa(L"C:\\Program Files\\WindowsApps");
    if (std::filesystem::is_directory(wa, ec)) {
        for (const auto& e : std::filesystem::directory_iterator(wa, ec)) {
            const std::wstring fn = e.path().filename().wstring();
            if (fn.rfind(L"Microsoft.MinecraftUWP_", 0) == 0) {
                const auto exe = e.path() / L"Minecraft.Windows.exe";
                if (std::filesystem::is_regular_file(exe, ec)) cands.push_back(exe);
            }
        }
    }
    const std::filesystem::path xb(L"C:\\XboxGames\\Minecraft for Windows\\Content\\Minecraft.Windows.exe");
    if (std::filesystem::is_regular_file(xb, ec)) cands.push_back(xb);
    if (cands.empty()) return {};

    std::ifstream f(cands[0], std::ios::binary);
    if (!f.is_open()) return {};
    IMAGE_DOS_HEADER dos{};
    f.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE) return {};
    f.seekg(dos.e_lfanew, std::ios::beg);
    IMAGE_NT_HEADERS64 nt{};
    f.read(reinterpret_cast<char*>(&nt), sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE) return {};
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%08X_%08X",
        static_cast<unsigned>(nt.FileHeader.TimeDateStamp),
        static_cast<unsigned>(nt.OptionalHeader.SizeOfImage));
    return buf;
}

bool CheckAppContainerAcl(const std::filesystem::path& dirPath) {
    PSID acSid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-15-2-1", &acSid) || acSid == nullptr) return false;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    bool found = false;
    if (GetNamedSecurityInfoW(dirPath.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, &dacl, nullptr, &sd) == ERROR_SUCCESS && dacl != nullptr) {
        for (DWORD i = 0; i < dacl->AceCount; ++i) {
            void* acePtr = nullptr;
            if (GetAce(dacl, i, &acePtr) && acePtr != nullptr) {
                auto* hdr = static_cast<ACE_HEADER*>(acePtr);
                if (hdr->AceType == ACCESS_ALLOWED_ACE_TYPE) {
                    auto* allow = static_cast<ACCESS_ALLOWED_ACE*>(acePtr);
                    if (EqualSid(&allow->SidStart, acSid)) { found = true; break; }
                }
            }
        }
    }
    if (sd != nullptr) LocalFree(sd);
    LocalFree(acSid);
    return found;
}

void RunFixPermissionsElevated() {
    std::wstring args = L"/c icacls \"" + g_State.exeDir.wstring() +
                        L"\" /grant \"*S-1-15-2-1:(OI)(CI)(RX)\" /T & icacls \"" +
                        g_State.logsDir.wstring() +
                        L"\" /grant \"*S-1-15-2-1:(OI)(CI)(M)\" /T";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize       = sizeof(sei);
    sei.fMask        = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb       = L"runas";
    sei.lpFile       = L"cmd.exe";
    sei.lpParameters = args.c_str();
    sei.nShow        = SW_HIDE;
    if (ShellExecuteExW(&sei) && sei.hProcess != nullptr) {
        WaitForSingleObject(sei.hProcess, 15000u);
        CloseHandle(sei.hProcess);
    }
}

void ScanState() {
    g_State.packs.clear();
    g_State.packs.push_back(PackEntry{
        "vibrantpt_core",
        "VibrantPT (Pure PT — No Style Pack)",
        "1.0.0",
        "VibrantPT",
        "Pure physically based DXR 1.1 path tracing.",
        false
    });

    std::error_code ec;
    if (std::filesystem::is_directory(g_State.packsDir, ec)) {
        std::vector<PackEntry> found;
        for (const auto& e : std::filesystem::directory_iterator(g_State.packsDir, ec)) {
            if (!e.is_directory(ec)) continue;
            const auto jp = e.path() / L"pack.json";
            if (!std::filesystem::is_regular_file(jp, ec)) continue;
            const std::string txt = ReadTextFile(jp);
            PackEntry pe{};
            pe.id = e.path().filename().string();
            ExtractJsonStr(txt, "id", pe.id);
            pe.name = pe.id;
            ExtractJsonStr(txt, "name", pe.name);
            ExtractJsonStr(txt, "version", pe.version);
            ExtractJsonStr(txt, "author", pe.author);
            ExtractJsonStr(txt, "description", pe.description);
            ExtractJsonBool(txt, "texelLocked", pe.texelLocked);
            found.push_back(std::move(pe));
        }
        std::sort(found.begin(), found.end(), [](const PackEntry& a, const PackEntry& b) {
            if (a.id == "dithertracer" && b.id != "dithertracer") return true;
            if (b.id == "dithertracer" && a.id != "dithertracer") return false;
            return a.name < b.name;
        });
        for (auto& f : found) g_State.packs.push_back(std::move(f));
    }

    const std::string settingsTxt = ReadTextFile(g_State.settingsPath);
    if (!ExtractJsonStr(settingsTxt, "activeStylePack", g_State.activePackId)) {
        g_State.activePackId = "dithertracer";
    }

    const std::string peKey = DetectBedrockPeKey();
    if (peKey.empty()) {
        g_State.peStatusText = L"Bedrock PE: Minecraft Bedrock not found";
    } else {
        const std::string offTxt   = ReadTextFile(g_State.exeDir / L"offsets.json");
        const std::string cacheTxt = ReadTextFile(g_State.logsDir / L"offsets_cache.json");
        const bool verified = (offTxt.find("\"" + peKey + "\"") != std::string::npos);
        const bool cached   = (cacheTxt.find("\"" + peKey + "\"") != std::string::npos);
        if (verified)      g_State.peStatusText = L"Bedrock PE: " + Utf8ToWide(peKey) + L" (Verified)";
        else if (cached)   g_State.peStatusText = L"Bedrock PE: " + Utf8ToWide(peKey) + L" (Tier-2 Cached)";
        else               g_State.peStatusText = L"Bedrock PE: " + Utf8ToWide(peKey) + L" (New Build — Auto-AOB Ready)";
    }

    std::filesystem::create_directories(g_State.logsDir, ec);
    g_State.aclOk = CheckAppContainerAcl(g_State.exeDir) && CheckAppContainerAcl(g_State.logsDir);
}

void PersistActivePack(const PackEntry& pack) {
    std::string txt = ReadTextFile(g_State.settingsPath);
    if (txt.empty()) {
        txt = "{\n  \"renderType\": " + std::string(pack.texelLocked ? "0" : "1") +
              ",\n  \"activeStylePack\": \"" + pack.id + "\"\n}\n";
    } else {
        auto replaceOrInsert = [&](const std::string& key, const std::string& rawVal) {
            const std::string needle = "\"" + key + "\"";
            size_t pos = txt.find(needle);
            if (pos != std::string::npos) {
                size_t col = txt.find(':', pos + needle.size());
                if (col != std::string::npos) {
                    size_t end = txt.find_first_of(",\r\n}", col + 1);
                    if (end != std::string::npos) {
                        txt.replace(col + 1, end - (col + 1), " " + rawVal);
                        return;
                    }
                }
            }
            size_t closeBrace = txt.rfind('}');
            if (closeBrace != std::string::npos) {
                txt.insert(closeBrace, ",\n  \"" + key + "\": " + rawVal + "\n");
            }
        };
        replaceOrInsert("activeStylePack", "\"" + pack.id + "\"");
        replaceOrInsert("renderType", pack.texelLocked ? "0" : "1");
    }
    std::ofstream ofs(g_State.settingsPath, std::ios::out | std::ios::trunc | std::ios::binary);
    if (ofs.is_open()) ofs.write(txt.data(), static_cast<std::streamsize>(txt.size()));
}

bool LaunchAndMonitor(bool silentMode, std::wstring& outMsg) {
    const auto dllPath = g_State.exeDir / L"vanillart-standalone.dll";
    const auto injPath = g_State.exeDir / L"vanillart-inject.exe";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(dllPath, ec) || !std::filesystem::is_regular_file(injPath, ec)) {
        outMsg = L"Missing vanillart-standalone.dll or vanillart-inject.exe in launcher directory.";
        return false;
    }

    if (!g_State.aclOk) {
        if (silentMode || MessageBoxW(g_State.hwnd, L"AppContainer permissions need to be granted for Minecraft to load VibrantPT. Fix now?", L"VibrantPT Launcher", MB_YESNO | MB_ICONQUESTION) == IDYES) {
            RunFixPermissionsElevated();
            g_State.aclOk = CheckAppContainerAcl(g_State.exeDir) && CheckAppContainerAcl(g_State.logsDir);
        }
    }

    std::wstring cmd = L"\"" + injPath.wstring() + L"\" --launch";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, g_State.exeDir.c_str(), &si, &pi)) {
        outMsg = L"Failed to start vanillart-inject.exe.";
        return false;
    }
    WaitForSingleObject(pi.hProcess, 12000u);
    DWORD exitCode = 0u;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exitCode != 0u && exitCode != STILL_ACTIVE) {
        outMsg = L"Injector exited with code " + std::to_wstring(exitCode) + L". Check logs\\vanillart_standalone.log.";
        return false;
    }
    outMsg = L"Launched & Injected!";
    return true;
}

void RefreshUiControls() {
    if (g_State.hwnd == nullptr) return;
    SetDlgItemTextW(g_State.hwnd, kIdLblPeStatus, g_State.peStatusText.c_str());
    SetDlgItemTextW(g_State.hwnd, kIdLblAclStat, g_State.aclOk ? L"Permissions: OK (AppContainer S-1-15-2-1)" : L"Permissions: Needs Fix");

    HWND combo = GetDlgItem(g_State.hwnd, kIdComboPack);
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    int selIdx = 0;
    for (int i = 0; i < static_cast<int>(g_State.packs.size()); ++i) {
        const std::wstring wname = Utf8ToWide(g_State.packs[static_cast<size_t>(i)].name);
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wname.c_str()));
        if (g_State.packs[static_cast<size_t>(i)].id == g_State.activePackId) selIdx = i;
    }
    SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(selIdx), 0);
    if (!g_State.packs.empty()) {
        const auto& p = g_State.packs[static_cast<size_t>(selIdx)];
        const std::string line = (p.author.empty() ? "Unknown" : p.author) + " • v" +
                                 (p.version.empty() ? "1.0" : p.version) + " — " + p.description;
        SetDlgItemTextW(g_State.hwnd, kIdLblPackDesc, Utf8ToWide(line).c_str());
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_State.hwnd = hwnd;
        g_State.fontTitle = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_State.fontUi    = CreateFontW(-14, 0, 0, 0, FW_NORMAL,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

        auto addCtrl = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id, HFONT f) {
            HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, hwnd, reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), nullptr, nullptr);
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            return c;
        };

        addCtrl(L"STATIC", L"VibrantPT 1.0", 0, 18, 14, 410, 26, 0, g_State.fontTitle);
        addCtrl(L"STATIC", L"Standalone Native DXR 1.1 Path-Tracing Engine for Minecraft Bedrock", 0, 18, 42, 420, 20, 0, g_State.fontUi);
        addCtrl(L"STATIC", L"", 0, 18, 72, 420, 20, kIdLblPeStatus, g_State.fontUi);
        addCtrl(L"STATIC", L"", 0, 18, 96, 290, 20, kIdLblAclStat, g_State.fontUi);
        addCtrl(L"BUTTON", L"Fix Permissions", BS_PUSHBUTTON, 320, 92, 118, 26, kIdBtnFixAcl, g_State.fontUi);

        addCtrl(L"STATIC", L"Style Pack:", 0, 18, 132, 80, 20, 0, g_State.fontUi);
        addCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 100, 128, 338, 160, kIdComboPack, g_State.fontUi);
        addCtrl(L"STATIC", L"", 0, 18, 162, 420, 38, kIdLblPackDesc, g_State.fontUi);

        addCtrl(L"BUTTON", L"Launch VibrantPT", BS_DEFPUSHBUTTON, 18, 214, 420, 38, kIdBtnLaunch, g_State.fontUi);
        addCtrl(L"BUTTON", L"Open Packs", BS_PUSHBUTTON, 18, 262, 134, 28, kIdBtnPacks, g_State.fontUi);
        addCtrl(L"BUTTON", L"Open Logs",  BS_PUSHBUTTON, 161, 262, 134, 28, kIdBtnLogs, g_State.fontUi);
        addCtrl(L"BUTTON", L"Rescan",     BS_PUSHBUTTON, 304, 262, 134, 28, kIdBtnRescan, g_State.fontUi);
        addCtrl(L"STATIC", L"Ready.", 0, 18, 300, 420, 20, kIdLblStatus, g_State.fontUi);

        RefreshUiControls();
        return 0;
    }
    case WM_COMMAND: {
        const int id   = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == kIdComboPack && code == CBN_SELCHANGE) {
            const int sel = static_cast<int>(SendMessageW(GetDlgItem(hwnd, kIdComboPack), CB_GETCURSEL, 0, 0));
            if (sel >= 0 && sel < static_cast<int>(g_State.packs.size())) {
                const auto& p = g_State.packs[static_cast<size_t>(sel)];
                g_State.activePackId = p.id;
                PersistActivePack(p);
                const std::string line = (p.author.empty() ? "Unknown" : p.author) + " • v" +
                                         (p.version.empty() ? "1.0" : p.version) + " — " + p.description;
                SetDlgItemTextW(hwnd, kIdLblPackDesc, Utf8ToWide(line).c_str());
            }
        } else if (id == kIdBtnFixAcl) {
            RunFixPermissionsElevated();
            ScanState();
            RefreshUiControls();
        } else if (id == kIdBtnRescan) {
            ScanState();
            RefreshUiControls();
            SetDlgItemTextW(hwnd, kIdLblStatus, L"Rescanned packs, PE key, and permissions.");
        } else if (id == kIdBtnPacks) {
            ShellExecuteW(hwnd, L"open", g_State.packsDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (id == kIdBtnLogs) {
            ShellExecuteW(hwnd, L"open", g_State.logsDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (id == kIdBtnLaunch) {
            const int sel = static_cast<int>(SendMessageW(GetDlgItem(hwnd, kIdComboPack), CB_GETCURSEL, 0, 0));
            if (sel >= 0 && sel < static_cast<int>(g_State.packs.size())) {
                PersistActivePack(g_State.packs[static_cast<size_t>(sel)]);
            }
            SetDlgItemTextW(hwnd, kIdLblStatus, L"Launching Minecraft Bedrock & injecting VibrantPT...");
            std::wstring status;
            if (LaunchAndMonitor(false, status)) {
                SetDlgItemTextW(hwnd, kIdLblStatus, status.c_str());
                PostQuitMessage(0);
            } else {
                SetDlgItemTextW(hwnd, kIdLblStatus, status.c_str());
                MessageBoxW(hwnd, status.c_str(), L"VibrantPT Launcher", MB_OK | MB_ICONERROR);
            }
        }
        return 0;
    }
    case WM_DESTROY:
        if (g_State.fontTitle) DeleteObject(g_State.fontTitle);
        if (g_State.fontUi)    DeleteObject(g_State.fontUi);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int nCmdShow) {
    SetProcessDPIAware();
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    g_State.exeDir       = std::filesystem::path(exePath).parent_path();
    g_State.packsDir     = g_State.exeDir / L"packs";
    g_State.logsDir      = g_State.exeDir / L"logs";
    std::error_code ecLog;
    std::filesystem::create_directories(g_State.exeDir / L"logs", ecLog);
    g_State.settingsPath = g_State.exeDir / L"logs" / L"vanillart_settings.json";
    if (!std::filesystem::exists(g_State.settingsPath, ecLog) &&
        std::filesystem::exists(g_State.exeDir / L"vanillart_settings.json", ecLog)) {
        std::filesystem::copy_file(g_State.exeDir / L"vanillart_settings.json", g_State.settingsPath, ecLog);
    }

    ScanState();

    const bool silent = (cmdLine != nullptr && std::wcsstr(cmdLine, L"--silent") != nullptr);
    if (silent) {
        std::wstring status;
        if (!LaunchAndMonitor(true, status)) {
            MessageBoxW(nullptr, status.c_str(), L"VibrantPT Launcher", MB_OK | MB_ICONERROR);
            return 1;
        }
        return 0;
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = L"VibrantPTLauncherWnd";
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"VibrantPT 1.0 Launcher",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 468, 368,
        nullptr, nullptr, hInst, nullptr
    );
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
