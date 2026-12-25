#include "overlay/ImGuiOverlay.h"
#include "core/FrameTelemetry.h"
#include "interop/InteropHost.h"
#include "style/StylePackManager.h"

#include "core/BiomeAtmosphere.h"
#include "core/CloudShapeStore.h"
#include "core/SettingsStore.h"
#include "hook/RenderDragonFrontend.h"
#include "hook/RenderDragonDumper.h"
#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace vibrantpt::overlay {

namespace {

void ApplyDarkGlassStyle(float scale) {
    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle();
    ImGui::StyleColorsDark(&st);
    st.WindowRounding    = 8.0f;
    st.FrameRounding     = 4.0f;
    st.PopupRounding     = 5.0f;
    st.GrabRounding      = 4.0f;
    st.TabRounding       = 5.0f;
    st.ScrollbarRounding = 6.0f;
    st.WindowBorderSize  = 1.0f;
    st.FrameBorderSize   = 0.0f;
    st.WindowPadding     = ImVec2(12.0f, 10.0f);
    st.ItemSpacing       = ImVec2(8.0f, 6.0f);

    ImVec4* c = st.Colors;
    c[ImGuiCol_WindowBg]        = ImVec4(0.06f, 0.07f, 0.10f, 0.90f);
    c[ImGuiCol_TitleBg]         = ImVec4(0.08f, 0.10f, 0.15f, 0.96f);
    c[ImGuiCol_TitleBgActive]   = ImVec4(0.11f, 0.16f, 0.25f, 0.98f);
    c[ImGuiCol_Border]          = ImVec4(0.24f, 0.34f, 0.50f, 0.45f);
    c[ImGuiCol_FrameBg]         = ImVec4(0.12f, 0.14f, 0.20f, 0.85f);
    c[ImGuiCol_FrameBgHovered]  = ImVec4(0.18f, 0.24f, 0.35f, 0.92f);
    c[ImGuiCol_FrameBgActive]   = ImVec4(0.22f, 0.32f, 0.48f, 1.00f);
    c[ImGuiCol_SliderGrab]      = ImVec4(0.32f, 0.68f, 0.96f, 0.90f);
    c[ImGuiCol_SliderGrabActive]= ImVec4(0.46f, 0.78f, 1.00f, 1.00f);
    c[ImGuiCol_CheckMark]       = ImVec4(0.40f, 0.80f, 1.00f, 1.00f);
    c[ImGuiCol_Button]          = ImVec4(0.16f, 0.24f, 0.38f, 0.85f);
    c[ImGuiCol_ButtonHovered]   = ImVec4(0.22f, 0.36f, 0.56f, 0.95f);
    c[ImGuiCol_ButtonActive]    = ImVec4(0.26f, 0.44f, 0.68f, 1.00f);
    c[ImGuiCol_Tab]             = ImVec4(0.10f, 0.13f, 0.19f, 0.90f);
    c[ImGuiCol_TabHovered]      = ImVec4(0.22f, 0.36f, 0.56f, 0.95f);
    c[ImGuiCol_TabSelected]     = ImVec4(0.18f, 0.34f, 0.56f, 1.00f);
    c[ImGuiCol_Header]          = ImVec4(0.16f, 0.26f, 0.42f, 0.80f);
    c[ImGuiCol_HeaderHovered]   = ImVec4(0.22f, 0.36f, 0.56f, 0.92f);

    st.ScaleAllSizes(scale);
}

void UiText(const char* text) { if (text) ImGui::TextUnformatted(text); }
void UiTextColored(float r, float g, float b, float a, const char* text) { if (text) ImGui::TextColored(ImVec4(r, g, b, a), "%s", text); }
void UiTextDisabled(const char* text) { if (text) ImGui::TextDisabled("%s", text); }
void UiSeparator() { ImGui::Separator(); }
void UiSameLine() { ImGui::SameLine(); }
void UiProgressBar(float frac, const char* overlay) { ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f), overlay); }
int  UiCheckbox(const char* label, int* v) {
    if (!label || !v) return 0;
    bool b = (*v != 0);
    const bool ch = ImGui::Checkbox(label, &b);
    *v = b ? 1 : 0;
    return ch ? 1 : 0;
}
int UiSliderInt(const char* label, int* v, int vMin, int vMax) {
    return (label && v && ImGui::SliderInt(label, v, vMin, vMax)) ? 1 : 0;
}
int UiSliderFloat(const char* label, float* v, float vMin, float vMax, const char* fmt) {
    return (label && v && ImGui::SliderFloat(label, v, vMin, vMax, fmt ? fmt : "%.2f")) ? 1 : 0;
}
int UiCombo(const char* label, int* cur, const char* const* items, int count) {
    return (label && cur && items && count > 0 && ImGui::Combo(label, cur, items, count)) ? 1 : 0;
}
int UiButton(const char* label) { return (label && ImGui::Button(label)) ? 1 : 0; }
int UiCollapsingHeader(const char* label) { return (label && ImGui::CollapsingHeader(label)) ? 1 : 0; }

const BedrockLodUiApiV1 kLodUiApi{
    sizeof(BedrockLodUiApiV1),
    BEDROCK_MOD_INTEROP_ABI_V1,
    &UiText, &UiTextColored, &UiTextDisabled, &UiSeparator, &UiSameLine, &UiProgressBar,
    &UiCheckbox, &UiSliderInt, &UiSliderFloat, &UiCombo, &UiButton, &UiCollapsingHeader
};

} // namespace

ImGuiOverlay& ImGuiOverlay::Instance() noexcept {
    // Immortal singleton so D3D12 ComPtrs never destruct under Windows Loader Lock on Alt-F4.
    static ImGuiOverlay* inst = new ImGuiOverlay();
    return *inst;
}

void ImGuiOverlay::SetVisible(bool visible) noexcept {
    const bool wasAny = IsVisible();
    mVisible.store(visible, std::memory_order_release);
    const bool nowAny = IsVisible();
    if (nowAny == wasAny) {
        return;
    }
    if (nowAny) {
        ClipCursor(nullptr);
        while (mAddedCursorShows < 8) {
            const int cnt = ShowCursor(TRUE);
            ++mAddedCursorShows;
            if (cnt >= 0) {
                break;
            }
        }
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    } else {
        while (mAddedCursorShows > 0) {
            ShowCursor(FALSE);
            --mAddedCursorShows;
        }
    }
}

void ImGuiOverlay::SetLodVisible(bool visible) noexcept {
    const bool wasAny = IsVisible();
    mLodVisible.store(visible, std::memory_order_release);
    const bool nowAny = IsVisible();
    if (nowAny == wasAny) {
        return;
    }
    if (nowAny) {
        ClipCursor(nullptr);
        while (mAddedCursorShows < 8) {
            const int cnt = ShowCursor(TRUE);
            ++mAddedCursorShows;
            if (cnt >= 0) break;
        }
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    } else {
        while (mAddedCursorShows > 0) {
            ShowCursor(FALSE);
            --mAddedCursorShows;
        }
    }
}

LRESULT CALLBACK ImGuiOverlay::HookWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto& self = Instance();

    if (!self.IsVisible() && self.mAddedCursorShows > 0) {
        while (self.mAddedCursorShows > 0) {
            ShowCursor(FALSE);
            --self.mAddedCursorShows;
        }
    }

    if (msg == WM_KEYDOWN && wParam == VK_F8 && ((lParam & (1LL << 30)) == 0)) {
        self.SetVisible(!self.mVisible.load(std::memory_order_acquire));
        return 0;
    }
    if (msg == WM_KEYDOWN && wParam == VK_F9 && ((lParam & (1LL << 30)) == 0) &&
        interop::InteropHost::Instance().HasProvider()) {
        self.SetLodVisible(!self.mLodVisible.load(std::memory_order_acquire));
        return 0;
    }

    const bool open = self.IsVisible();
    if (open) {
        if (msg == WM_KEYDOWN && wParam == VK_ESCAPE && ((lParam & (1LL << 30)) == 0)) {
            self.SetVisible(false);
            self.SetLodVisible(false);
            return 0;
        }
        if (msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT) {
            while (self.mAddedCursorShows < 8) {
                CURSORINFO ci{};
                ci.cbSize = sizeof(ci);
                if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) != 0) {
                    break;
                }
                const int cnt = ShowCursor(TRUE);
                ++self.mAddedCursorShows;
                if (cnt >= 0) {
                    break;
                }
            }
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }

        {
            std::lock_guard<std::mutex> lk(self.mImGuiMutex);
            if (self.mInitialized && ImGui::GetCurrentContext() != nullptr) {
                ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
            }
        }

        // Swallow mouse, raw-mouse (Bedrock camera look!), and keyboard input while overlay is open
        switch (msg) {
        case WM_INPUT:
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_CHAR:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
            return 0;
        default:
            break;
        }
    }

    const WNDPROC origProc = self.mOrigWndProc.load(std::memory_order_acquire);
    return origProc
        ? CallWindowProcW(origProc, hwnd, msg, wParam, lParam)
        : DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool ImGuiOverlay::WaitForFenceValue(uint64_t val, DWORD timeoutMs) noexcept {
    if (!mFence || val == 0ull || mFence->GetCompletedValue() >= val) {
        return true;
    }
    if (mFenceEvent == nullptr) {
        return false;
    }
    if (FAILED(mFence->SetEventOnCompletion(val, mFenceEvent))) {
        return false;
    }
    WaitForSingleObject(mFenceEvent, timeoutMs);
    return (mFence->GetCompletedValue() >= val);
}

bool ImGuiOverlay::EnsureWndProcLocked(IDXGISwapChain* swapChain) {
    if (mOrigWndProc.load(std::memory_order_acquire) != nullptr && mHwnd != nullptr) {
        return true;
    }
    if (swapChain == nullptr) {
        return false;
    }
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) || desc.OutputWindow == nullptr) {
        return false;
    }
    mHwnd = desc.OutputWindow;
    WNDPROC prev = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(mHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ImGuiOverlay::HookWndProc))
    );
    mOrigWndProc.store(prev, std::memory_order_release);
    return (prev != nullptr);
}

bool ImGuiOverlay::EnsureAllocatorsLocked(IDXGISwapChain* swapChain) {
    if (!mDevice || swapChain == nullptr) {
        return false;
    }
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) || desc.BufferCount == 0u) {
        return false;
    }

    const UINT bufCount = std::min<UINT>(desc.BufferCount, 8u);
    mLastWidth  = desc.BufferDesc.Width;
    mLastHeight = desc.BufferDesc.Height;
    if (mFrames.size() == bufCount) {
        return true;
    }

    if (!WaitForFenceValue(mFenceCounter, 2000u)) {
        return false;
    }
    mFrames.clear();
    mFrames.resize(bufCount);

    const UINT rtvStep = mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE rtvH = mRtvHeap->GetCPUDescriptorHandleForHeapStart();

    for (UINT i = 0u; i < bufCount; ++i) {
        if (FAILED(mDevice->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&mFrames[i].allocator)))) {
            mFrames.clear();
            return false;
        }
        mFrames[i].rtv = rtvH;
        rtvH.ptr += rtvStep;
    }
    return true;
}

bool ImGuiOverlay::InitializeDx12Locked(ID3D12Device* device, ID3D12CommandQueue* cmdQueue, IDXGISwapChain* swapChain) {
    if (mInitialized) {
        return true;
    }
    if (device == nullptr || cmdQueue == nullptr || swapChain == nullptr || mHwnd == nullptr) {
        return false;
    }

    auto cleanupPartial = [&]() noexcept {
        mFrames.clear();
        mCmdList.Reset();
        mFence.Reset();
        if (mFenceEvent != nullptr) {
            CloseHandle(mFenceEvent);
            mFenceEvent = nullptr;
        }
        mRtvHeap.Reset();
        mSrvHeap.Reset();
        mQueue.Reset();
        mDevice.Reset();
    };

    DXGI_SWAP_CHAIN_DESC scDesc{};
    if (FAILED(swapChain->GetDesc(&scDesc))) {
        return false;
    }

    mDevice = device;
    mQueue  = cmdQueue;

    // Query backbuffer format transiently (never retain long-lived backbuffer ComPtrs across ResizeBuffers!)
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> tmpBb;
        if (SUCCEEDED(swapChain->GetBuffer(0u, IID_PPV_ARGS(&tmpBb))) && tmpBb) {
            mRtvFormat = tmpBb->GetDesc().Format;
        } else {
            mRtvFormat = scDesc.BufferDesc.Format;
        }
    }

    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = 4u;
    srvDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(mDevice->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&mSrvHeap)))) {
        cleanupPartial();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = 8u;
    rtvDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(mDevice->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&mRtvHeap)))) {
        cleanupPartial();
        return false;
    }

    if (FAILED(mDevice->CreateFence(0ull, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&mFence)))) {
        cleanupPartial();
        return false;
    }
    if (mFenceEvent == nullptr) {
        mFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    if (mFenceEvent == nullptr) {
        cleanupPartial();
        return false;
    }

    if (!EnsureAllocatorsLocked(swapChain) || mFrames.empty()) {
        cleanupPartial();
        return false;
    }

    if (FAILED(mDevice->CreateCommandList(
            0u, D3D12_COMMAND_LIST_TYPE_DIRECT, mFrames[0].allocator.Get(), nullptr, IID_PPV_ARGS(&mCmdList)))) {
        cleanupPartial();
        return false;
    }
    mCmdList->Close();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NoMouseCursorChange;

    const float dpiScale = std::clamp(static_cast<float>(scDesc.BufferDesc.Height) / 1080.0f, 0.90f, 1.85f);
    ApplyDarkGlassStyle(dpiScale);
    io.FontGlobalScale = dpiScale;
    mAppliedScale      = dpiScale;

    if (!ImGui_ImplWin32_Init(mHwnd)) {
        ImGui::DestroyContext();
        cleanupPartial();
        return false;
    }

    ImGui_ImplDX12_InitInfo initInfo{};
    initInfo.Device                       = mDevice.Get();
    initInfo.CommandQueue                 = mQueue.Get();
    initInfo.NumFramesInFlight            = static_cast<int>(mFrames.size());
    initInfo.RTVFormat                    = mRtvFormat;
    initInfo.DSVFormat                    = DXGI_FORMAT_UNKNOWN;
    initInfo.SrvDescriptorHeap            = mSrvHeap.Get();
    initInfo.LegacySingleSrvCpuDescriptor = mSrvHeap->GetCPUDescriptorHandleForHeapStart();
    initInfo.LegacySingleSrvGpuDescriptor = mSrvHeap->GetGPUDescriptorHandleForHeapStart();
    if (!ImGui_ImplDX12_Init(&initInfo)) {
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        cleanupPartial();
        return false;
    }

    mInitialized = true;
    return true;
}

void ImGuiOverlay::DrawSettingsWindow() {
    auto& store = core::SettingsStore::Instance();
    core::VibrantPtSettings s = store.Snapshot();
    const core::TelemetrySnapshot t = store.Telemetry();
    bool changed = false;

    const float scale = std::max(mAppliedScale, 1.0f);
    ImGui::SetNextWindowSize(ImVec2(560.0f * scale, 610.0f * scale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(24.0f * scale, 24.0f * scale), ImGuiCond_FirstUseEver);

    bool open = true;
    if (ImGui::Begin("VibrantPT v1.3  |  Settings & Live Telemetry  [F8]", &open, ImGuiWindowFlags_NoCollapse)) {
        // Compact live status header
        const float vramFrac = (t.vramBudgetMb > 0u)
            ? std::clamp(static_cast<float>(t.vramUsageMb) / static_cast<float>(t.vramBudgetMb), 0.0f, 1.0f)
            : 0.0f;
        ImGui::Text("FPS: %.1f (%.2f ms)  |  Internal: %ux%u -> %ux%u  |  TLAS: %u  Emit: %u",
            t.fps, t.presentMs, t.renderW, t.renderH, t.outputW, t.outputH, t.activeTlas, t.activeEmit);
        if (t.swapW > 0u && t.outputW > 0u && (t.outputW < t.swapW || t.outputH < t.swapH)) {
            ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f),
                "Output: %ux%u -> %ux%u (Set Bedrock VV Resolution to 100%% for Native %s)",
                t.outputW, t.outputH, t.swapW, t.swapH, (t.swapH >= 2160u) ? "4K" : "Resolution");
        }
        if (core::SettingsStore::Instance().SimpleFancyModeDetected()) {
            ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f),
                "Vibrant Visuals MRTs absent (Simple/Fancy graphics mode — check Video Settings or World Resource Packs)");
        }
        char vramLbl[96]{};
        std::snprintf(vramLbl, sizeof(vramLbl), "VRAM: %u / %u MB", t.vramUsageMb, t.vramBudgetMb);
        ImGui::ProgressBar(vramFrac, ImVec2(-1.0f, 0.0f), vramLbl);
        ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.36f, 1.0f), "v1.2 Art Pass complete  |  v1.3 Dimensions (Nether & End) WIP / not final");
        ImGui::Separator();

        {
            auto& spm = style::StylePackManager::Instance();
            if (spm.PackGeneration() == 0ull) {
                spm.ScanPacks();
                spm.ActivatePack(s.activeStylePack, s);
            }
            const auto packs = spm.Packs();
            const std::string activeId = spm.ActivePackId();
            int curIdx = 0;
            for (int i = 0; i < static_cast<int>(packs.size()); ++i) {
                if (packs[static_cast<size_t>(i)].id == activeId) { curIdx = i; break; }
            }
            const char* preview = packs.empty() ? "VibrantPT (Pure PT)" : packs[static_cast<size_t>(curIdx)].name.c_str();
            ImGui::SetNextItemWidth(270.0f);
            if (ImGui::BeginCombo("Style Pack", preview)) {
                for (int i = 0; i < static_cast<int>(packs.size()); ++i) {
                    const bool isSel = (i == curIdx);
                    if (ImGui::Selectable(packs[static_cast<size_t>(i)].name.c_str(), isSel)) {
                        if (spm.ActivatePack(packs[static_cast<size_t>(i)].id, s)) {
                            changed = true;
                        }
                    }
                    if (isSel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("Rescan Packs")) {
                spm.ScanPacks();
            }
            ImGui::SameLine();
            if (ImGui::Button("Reload Pack")) {
                if (spm.ReloadActivePack(s)) changed = true;
            }
            if (!packs.empty()) {
                const auto& ap = packs[static_cast<size_t>(curIdx)];
                const char* tierStr = (ap.tier == style::StylePackTier::Core) ? "Core"
                    : ((ap.tier == style::StylePackTier::ShaderPack) ? "Shader Pack" : "Data Pack");
                ImGui::TextDisabled("%s | v%s | [%s] — %s",
                    ap.author.empty() ? "Unknown" : ap.author.c_str(),
                    ap.version.empty() ? "1.0" : ap.version.c_str(),
                    tierStr,
                    ap.description.c_str());
            }
            const std::string spErr = spm.LastError();
            if (!spErr.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "[StylePack] %s", spErr.c_str());
            }
        }
        if (ImGui::BeginTabBar("##vrt_tabs")) {
            if (ImGui::BeginTabItem("Performance")) {
                const int activePreset = core::MatchQualityPreset(s);
                const char* presetNames[4] = { "RTX 3050 60fps", "Balanced", "Quality", "Ultra" };
                ImGui::TextUnformatted("Quality Preset:");
                for (int p = 0; p < 4; ++p) {
                    if (p > 0) ImGui::SameLine();
                    const bool isActive = (activePreset == p);
                    if (isActive) {
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.56f, 0.88f, 0.90f));
                    }
                    if (ImGui::Button(presetNames[p])) {
                        core::ApplyQualityPreset(s, p);
                        changed = true;
                    }
                    if (isActive) {
                        ImGui::PopStyleColor();
                    }
                }
                if (activePreset < 0) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("(Custom)");
                }
                ImGui::Separator();

                const char* pipeModes[] = { "Path Traced (DLSS-RR)", "Ray Traced (World-Texel + SR/Native)" };
                changed |= ImGui::Combo("Lighting Pipeline", &s.lightingPipeline, pipeModes, 2);
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Path Traced: per-pixel Monte Carlo + DLSS-RR.\nRay Traced: deduplicated world-space texel rays + hybrid denoiser + DLSS-SR or 1:1 Native."); }
                if (s.lightingPipeline == 1) {
                    const char* wtRes[] = { "8x8 / Block (Fastest / Chunky Retro)", "16x16 / Block (Balanced / Exact MC)", "32x32 / Block (Ultra / Sub-Texel)" };
                    changed |= ImGui::Combo("World Texel Resolution", &s.worldTexelRes, wtRes, 3);
                    changed |= ImGui::Checkbox("Enable DLSS Super Resolution (OFF = 1:1 Native)", &s.enableRtDlssSr);
                    changed |= ImGui::Checkbox("Smooth Coplanar Texel Blend", &s.worldTexelSmooth);
                }
                const char* dlssModes[] = { "Ultra Performance", "Performance (1080p 3050)", "Balanced", "Quality", "DLAA (Native)" };
                changed |= ImGui::Combo("DLSS Upscaling Mode", &s.dlssMode, dlssModes, 5);
                changed |= ImGui::Checkbox("Enable DLSS Ray Reconstruction", &s.enableDlssRr);

                const char* rrPresets[] = { "Preset D (Fast Transformer)", "Preset E (Balanced Transformer)", "Preset F (HQ Transformer)", "Default (Driver Auto)" };
                changed |= ImGui::Combo("DLSS-RR Preset", &s.dlssRrPreset, rrPresets, 4);
                const char* reflexModes[] = { "Off", "On (Low Latency)", "On + Boost" };
                changed |= ImGui::Combo("NVIDIA Reflex Low Latency", &s.reflexMode, reflexModes, 3);
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Eliminates CPU-to-GPU render queue latency via Streamline Reflex/PCL."); }
                const char* postAaModes[] = { "Off", "Silhouette (DitherTracer)", "Full FXAA (VibrantPT)" };
                changed |= ImGui::Combo("Post-Pass Anti-Aliasing", &s.postAaMode, postAaModes, 3);
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Smooths post-DLSS 4K edges (glass, grates, water, forward items, silhouettes) in ~0.2ms without a second DLSS pass."); }
                changed |= ImGui::Checkbox("Sub-Pixel 4K Unpack Jitter (DLSS-RR AA)", &s.subpixelUnpackJitter);
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Cycles exact 3x3 (Ultra Perf) / 2x2 (Perf) native-4K G-buffer taps with matching DLSS-RR jitterOffset for ~0.00ms temporal AA."); }

                changed |= ImGui::Checkbox("Half-Rate GI (DLSS-RR)", &s.halfRateGi);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Checkerboard 0.5 spp 1-bounce GI reconstructed by DLSS-RR + SHaRC fallback (near-identical quality, big 4K speedup).");
                }

                static constexpr int kRtDistVals[] = { 0, 8, 12, 16, 20, 26, 32 };
                const char* rtDistLabels[] = { "Auto (VRAM Tier)", "8 Chunks (4GB Laptop)", "12 Chunks", "16 Chunks", "20 Chunks", "26 Chunks", "32 Chunks" };
                int rtDistIdx = 0;
                for (int ri = 0; ri < 7; ++ri) { if (kRtDistVals[ri] == s.rtChunkDistance) { rtDistIdx = ri; break; } }
                if (ImGui::Combo("RT Chunk Distance", &rtDistIdx, rtDistLabels, 7)) {
                    s.rtChunkDistance = kRtDistVals[rtDistIdx];
                    changed = true;
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Controls VibrantPT DXR BLAS/TLAS chunk streaming radius. Combine 8-12 chunks RT with BedrockLOD for huge horizons on 4 GB GPUs.");
                }
                if (ImGui::Checkbox("4 GB Laptop Simulation Mode (LowVram4GB Tier)", &s.simulate4GbVram)) {
                    interop::InteropHost::Instance().SetVramTier(s.simulate4GbVram ? 1u : 0u);
                    changed = true;
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Forces LowVram4GB limits (and notifies BedrockLOD) for testing RTX 3050 4 GB budgets on desktop GPUs.");
                }

                const char* dlQual[] = { "Low (2+2 Lights)", "Balanced (4+2 Lights)", "High (8+4 Lights)" };
                changed |= ImGui::Combo("Direct Light Samples", &s.directLightSamples, dlQual, 3);

                const char* volQual[] = { "Off", "Performance (2-3 steps)", "High (4-6 steps)" };
                changed |= ImGui::Combo("Volumetric Fog & Godrays", &s.volumetricQuality, volQual, 3);

                const char* reflQual[] = { "Specular Highlights Only", "Performance (48m / 56m)", "High (72m / 96m)" };
                changed |= ImGui::Combo("Glossy & Water Reflections", &s.reflectionQuality, reflQual, 3);

                const char* sharcRates[] = { "1/8 Rate (Fastest)", "1/4 Rate (Balanced)", "1/2 Rate (Fastest GI)" };
                changed |= ImGui::Combo("SHaRC GI Update Rate", &s.sharcUpdateRate, sharcRates, 3);

                const char* bloomQual[] = { "Off", "Fast Dual", "Full Quality" };
                changed |= ImGui::Combo("Bloom Quality", &s.bloomQuality, bloomQual, 3);

                changed |= ImGui::Checkbox("Distant Entity Motion Vectors", &s.entityMotionVectors);
                changed |= ImGui::Checkbox("GPU ActorPrepass Entity Shadows", &s.gpuActorShadows);
                changed |= ImGui::Checkbox("Entity Self-Shadowing (Limbs/Hats/Capes)", &s.entitySelfShadow);
                changed |= ImGui::Checkbox("Skip Mojang CS:Volumetrics* (CMD[53..55])", &s.skipNativeVolumetrics);
                changed |= ImGui::Checkbox("Skip Redundant Mojang WaterPrepass (1,230 draws)", &s.skipDuplicateWaterPrepass);
                changed |= ImGui::Checkbox("Strip Bedrock Smooth Lighting AO", &s.stripVanillaVertexAO);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Strips Bedrock's baked corner vertex AO from terrain COLOR0 (keeps biome tint).\nToggle requires chunk remesh (place/break a block or reload world).");
                }

                if (hook::RenderDragonFrontend::Instance().IsRenderDragonPrimary()) {
                    changed |= ImGui::Checkbox("Skip Native RenderDragon Shadows (Perf Boost)", &s.skipNativeShadows);
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Omits Mojang's redundant 2048x2048x6 shadow-map worker lists\nto reclaim ~1.5-2.5 ms (VibrantPT traces its own DXR shadows).");
                    }
                }
                changed |= ImGui::Checkbox("Unlock VSync (Uncapped FPS)", &s.unlockVsync);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Overrides Bedrock's Present(SyncInterval=1) to SyncInterval=0 for uncapped FPS & true frametime benchmarking.");
                }
                {
                    static const char* kLatLabels[] = { "1 - Serial (Bedrock Default)", "2 - Pipelined (Recommended)", "3 - Max Throughput" };
                    int latIdx = std::clamp(s.maxFrameLatency, 1, 3) - 1;
                    if (ImGui::Combo("Frame Pipelining (DXGI Latency)", &latIdx, kLatLabels, 3)) { s.maxFrameLatency = latIdx + 1; changed = true; }
                    if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Sets IDXGISwapChain2::SetMaximumFrameLatency (2 unlocks CPU-GPU overlap while Reflex caps latency)."); }
                }
                changed |= ImGui::Checkbox("Bypass to Native Vibrant Visuals (A/B Bench)", &s.bypassToVibrantVisuals);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Passes Mojang's native Vibrant Visuals through untouched for same-camera 600-frame CSV A/B benchmarks.");
                }

                ImGui::Spacing();
                if (ImGui::CollapsingHeader("Live GPU Per-Pass Timings & Graphs (24-Query)", ImGuiTreeNodeFlags_DefaultOpen)) {
                    // 1. Rolling Statistics Row
                    ImGui::Text(
                        "P50: %.2fms | P95: %.2fms | P99: %.2fms | 1%% Low: %.1f FPS | VRAM: %u/%u MB | TLAS: %u | Emit: %u",
                        t.p50Ms, t.p95Ms, t.p99Ms, t.onePctLowFps,
                        t.vramUsageMb, t.vramBudgetMb, t.activeTlas, t.activeEmit
                    );

                    // 2. Stacked Horizontal Stage Bar proportional to present_ms
                    {
                        const double denom = std::max(t.presentMs, 0.01);
                        struct BarSeg { const char* name; double ms; ImU32 col; };
                        const BarSeg segs[] = {
                            { "RayQuery (B0..B4b)", t.rayqueryMs,                                    IM_COL32(235, 110, 60, 255) },
                            { "DLSS-RR",            t.dlssMs,                                        IM_COL32(90, 195, 95, 255) },
                            { "Water+Glass+Post",   t.c2TransMs + t.hdrBlitMs + t.glassMs + t.postMs + t.prehudMs, IM_COL32(80, 165, 235, 255) },
                            { "TLAS+Unpack+Skin",   t.unpackMs + t.actorSkinMs + t.tlasMs + t.transUnpackMs,       IM_COL32(225, 190, 65, 255) },
                            { "Mojang Pre/Mid/Fwd/Post", t.mojangPreMs + t.mojangMidMs + t.mojangFwdMs + t.mojangPostMs, IM_COL32(180, 110, 220, 255) },
                            { "Present Wait",       t.presentWaitMs,                                 IM_COL32(110, 115, 125, 255) },
                        };
                        const ImVec2 p0 = ImGui::GetCursorScreenPos();
                        const float barW = std::max(ImGui::GetContentRegionAvail().x, 120.0f);
                        const float barH = 18.0f;
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        dl->AddRectFilled(p0, ImVec2(p0.x + barW, p0.y + barH), IM_COL32(35, 38, 44, 255), 3.0f);
                        float xCur = p0.x;
                        const ImVec2 mouse = ImGui::GetIO().MousePos;
                        for (const auto& seg : segs) {
                            const float frac = static_cast<float>(std::clamp(seg.ms / denom, 0.0, 1.0));
                            const float w = frac * barW;
                            if (w >= 1.0f) {
                                const float xNext = std::min(p0.x + barW, xCur + w);
                                dl->AddRectFilled(ImVec2(xCur, p0.y), ImVec2(xNext, p0.y + barH), seg.col);
                                if (mouse.x >= xCur && mouse.x <= xNext && mouse.y >= p0.y && mouse.y <= p0.y + barH) {
                                    ImGui::SetTooltip("%s: %.2f ms (%.1f%%)", seg.name, seg.ms, (seg.ms / denom) * 100.0);
                                }
                                xCur = xNext;
                            }
                        }
                        ImGui::Dummy(ImVec2(barW, barH + 4.0f));
                    }

                    // 3. Per-Pass Breakdown Table
                    ImGui::Columns(2, "gpu_cols", false);
                    ImGui::Text("Unpack (A1):    %.2f ms", t.unpackMs);
                    ImGui::Text("Actor Skin:     %.2f ms", t.actorSkinMs);
                    ImGui::Text("TLAS / BLAS:    %.2f ms", t.tlasMs);
                    ImGui::Text("Trans Unpack:   %.2f ms", t.transUnpackMs);
                    ImGui::Text("B0 Light Grid:  %.2f ms", t.b0Ms);
                    ImGui::Text("B1-B3 SHaRC:    %.2f ms", t.b1B3Ms);
                    ImGui::Text("B4v/B4a/B4b:    %.2f / %.2f / %.2f", t.b4vMs, t.b4aMs, t.b4bMs);
                    ImGui::NextColumn();
                    ImGui::Text("DLSS-RR:        %.2f ms", t.dlssMs);
                    ImGui::Text("C2 Water:       %.2f ms", t.c2TransMs);
                    ImGui::Text("HDR Blit:       %.2f ms", t.hdrBlitMs);
                    ImGui::Text("Glass / Post:   %.2f / %.2f ms", t.glassMs, t.postMs);
                    ImGui::Text("PreHUD Copy:    %.2f ms", t.prehudMs);
                    ImGui::Text("Mojang Pre/Mid/Fwd/Post: %.2f / %.2f / %.2f / %.2f ms", t.mojangPreMs, t.mojangMidMs, t.mojangFwdMs, t.mojangPostMs);
                    ImGui::Text("CPU Hooks/Strm: %.2f / %.2f ms", t.cpuHooksMs, t.streamerMs);
                    ImGui::Text("CPU Game/Reflx: %.2f / %.2f ms", t.cpuGameLogicMs, t.cpuReflexMs);
                    ImGui::Columns(1);

                    // 4. 240-Frame Rolling Sparklines
                    const auto hist = core::FrameTelemetry::Instance().GetHistory();
                    if (hist.count > 0u) {
                        const int n = static_cast<int>(hist.count);
                        const int off = static_cast<int>(hist.count < core::FrameTelemetry::kHistorySize ? 0u : hist.offset);
                        ImGui::Columns(2, "spark_cols", false);
                        ImGui::TextUnformatted("Present (ms)");
                        ImGui::PlotLines("##spark_present",  hist.presentMs.data(),     n, off, nullptr, 0.0f, 33.3f, ImVec2(-FLT_MIN, 34));
                        ImGui::TextUnformatted("VPT GPU (ms)");
                        ImGui::PlotLines("##spark_vptgpu",   hist.totalVptGpuMs.data(), n, off, nullptr, 0.0f, 25.0f, ImVec2(-FLT_MIN, 34));
                        ImGui::TextUnformatted("RayQuery (ms)");
                        ImGui::PlotLines("##spark_rayquery", hist.rayqueryMs.data(),    n, off, nullptr, 0.0f, 16.0f, ImVec2(-FLT_MIN, 34));
                        ImGui::NextColumn();
                        ImGui::TextUnformatted("DLSS-RR (ms)");
                        ImGui::PlotLines("##spark_dlssrr",   hist.dlssRrMs.data(),      n, off, nullptr, 0.0f, 10.0f, ImVec2(-FLT_MIN, 34));
                        ImGui::TextUnformatted("MojangFwd (ms)");
                        ImGui::PlotLines("##spark_mojang",   hist.mojangFwdMs.data(),   n, off, nullptr, 0.0f, 10.0f, ImVec2(-FLT_MIN, 34));
                        ImGui::TextUnformatted("Streamer (ms)");
                        ImGui::PlotLines("##spark_streamer", hist.cpuStreamerMs.data(), n, off, nullptr, 0.0f, 10.0f, ImVec2(-FLT_MIN, 34));
                        ImGui::Columns(1);
                    }

                    if (ImGui::Button("Capture 600-Frame CSV Benchmark")) {
                        store.RequestBenchmark(600u, 0.0f);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Capture 600 Frames (3s Delay)")) {
                        store.RequestBenchmark(600u, 3.0f);
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Waits 3 seconds so you can press F8 to close the menu and walk/fly/pan during the 600-frame capture.");
                    }
                    ImGui::SameLine();
                    {
                        const auto& ft = core::FrameTelemetry::Instance();
                        const float delayRem = ft.GetBenchDelayRemainingSec();
                        if (delayRem > 0.01f) {
                            ImGui::Text("Starting in %.1fs...", delayRem);
                        } else if (ft.IsBenchCapturing()) {
                            ImGui::Text("Capturing %u / %u...", ft.GetBenchCapturedCount(), ft.GetBenchTargetFrames());
                        } else if (ft.HasBenchCompleted()) {
                            ImGui::TextDisabled("Saved -> build\\standalone\\logs\\vibrantpt_bench.csv");
                        } else {
                            ImGui::TextDisabled("-> build\\standalone\\logs\\vibrantpt_bench.csv");
                        }
                    }
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Art Style")) {
                ImGui::SeparatorText("1.2 Sky & Pixel-Art Atmosphere");
                const char* skyDithModes[] = { "Subtle Screen-Space (FOV-Safe)", "Crisp Pixel-Art (270p)", "Off (Smooth Sky)" };
                changed |= ImGui::Combo("Sky Dither Style", &s.skyDitherMode, skyDithModes, 3);
                const char* moonPhases[] = {
                    "Auto (Bedrock World)", "0: Full Moon", "1: Waning Gibbous", "2: Third Quarter",
                    "3: Waning Crescent", "4: New Moon", "5: Waxing Crescent", "6: First Quarter", "7: Waxing Gibbous"
                };
                int mpUi = std::clamp(s.moonPhaseOverride + 1, 0, 8);
                if (ImGui::Combo("Moon Phase", &mpUi, moonPhases, 9)) { s.moonPhaseOverride = mpUi - 1; changed = true; }
                const char* aurModes[] = { "Auto (Cold Biomes / Full Moon)", "Always (Every Night)", "Off" };
                changed |= ImGui::Combo("Overworld Auroras", &s.auroraMode, aurModes, 3);
                changed |= ImGui::Checkbox("Pixel-Art Hue Shifting (Warm Hi / Cool Shadow)", &s.enableHueShift);
                if (s.enableHueShift) {
                    changed |= ImGui::SliderFloat("Hue Shift Intensity", &s.hueShiftStrength, 0.00f, 2.00f, "%.2fx");
                }
                if (ImGui::CollapsingHeader("1.2 Path-Traced Color Bending", ImGuiTreeNodeFlags_DefaultOpen)) {
                    changed |= ImGui::Checkbox("Hyper-Chromatic GI Bounce", &s.enableHyperChromaGi);
                    if (s.enableHyperChromaGi) changed |= ImGui::SliderFloat("GI Bounce Chroma", &s.giBounceChroma, 1.00f, 2.20f, "%.2fx");
                    changed |= ImGui::Checkbox("Complementary Shadow Tinting", &s.enableCompShadowTint);
                    if (s.enableCompShadowTint) changed |= ImGui::SliderFloat("Shadow Tint Strength", &s.compShadowTintStr, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::Checkbox("Saturated Shadow Terminators", &s.enableShadowTerm);
                    if (s.enableShadowTerm) changed |= ImGui::SliderFloat("Terminator Chroma", &s.shadowTermChroma, 0.00f, 2.00f, "%.2fx");
                }
                if (ImGui::CollapsingHeader("1.2 Stylized Highlights, Palette & Atmosphere")) {
                    changed |= ImGui::Checkbox("Dual-Tone Stylized Specular", &s.enableDualToneSpec);
                    if (s.enableDualToneSpec) changed |= ImGui::SliderFloat("Specular Sheen Strength", &s.dualToneSpecStr, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::Checkbox("Biome-Adaptive 5-Act ToD Script", &s.enableTodColorScript);
                    if (s.enableTodColorScript) changed |= ImGui::SliderFloat("ToD Script Strength", &s.todColorScriptStr, 0.00f, 1.50f, "%.2fx");
                    changed |= ImGui::Checkbox("Biome-Coordinated Split-Toning", &s.enableBiomeSplitTone);
                    if (s.enableBiomeSplitTone) changed |= ImGui::SliderFloat("Split-Tone Strength", &s.biomeSplitToneStr, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::Checkbox("Curated Shadow-Hue Quantization", &s.enableShadowHueRamp);
                    if (s.enableShadowHueRamp) changed |= ImGui::SliderFloat("Shadow-Hue Ramp Strength", &s.shadowHueRampStr, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::Checkbox("Painterly Aerial Color Perspective", &s.enableAerialPersp);
                    if (s.enableAerialPersp) changed |= ImGui::SliderFloat("Aerial Perspective Strength", &s.aerialColorPerspStr, 0.00f, 2.00f, "%.2fx");
                }
                if (ImGui::CollapsingHeader("1.2 Water, Rain & Puddles")) {
                    changed |= ImGui::Checkbox("Rainy Bottom-Overhang Drip Edge", &s.enableRainDripSheen);
                    if (s.enableRainDripSheen) changed |= ImGui::SliderFloat("Rain Drip/Sheen Strength", &s.rainDripSheenStr, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::Checkbox("Flipbook Puddle Ripples & Damp Border", &s.enableFlipbookRipples);
                    if (s.enableFlipbookRipples) changed |= ImGui::SliderFloat("Puddle Flipbook Strength", &s.flipbookRippleStr, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::Checkbox("16x16 Caustic Lattice & Wave-Lap Foam", &s.enableCausticLattice);
                    if (s.enableCausticLattice) changed |= ImGui::SliderFloat("Caustic/Foam Art Strength", &s.causticLatticeStr, 0.00f, 2.00f, "%.2fx");
                }
                if (ImGui::CollapsingHeader("1.2 Surface, Shimmer, Crystals & Bloom")) {
                    changed |= ImGui::Checkbox("Moonlit Twinkle & Pastel Iridescence", &s.enableCrystalArtStyle);
                    if (s.enableCrystalArtStyle) changed |= ImGui::SliderFloat("Crystal Art Strength", &s.crystalArtStyleStr, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::Checkbox("Material-Aware Extruded Bevels", &s.enableMatAwareBevels);
                    if (s.enableMatAwareBevels) changed |= ImGui::SliderFloat("Material Bevel Strength", &s.matAwareBevelStr, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::Checkbox("Pixel-Column Lava Heat Shimmer", &s.enablePixelHeatShimmer);
                    if (s.enablePixelHeatShimmer) changed |= ImGui::SliderFloat("Pixel Shimmer Strength", &s.pixelHeatShimmerStr, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::Checkbox("Hybrid Crisp-Core / Smooth-Glow Bloom", &s.enableHybridBloom);
                    if (s.enableHybridBloom) changed |= ImGui::SliderFloat("Hybrid Bloom Core Strength", &s.hybridBloomCoreStr, 0.00f, 2.00f, "%.2fx");
                }
                ImGui::SeparatorText("Texel-Locked Stylization & Surface Bevels");
                changed |= ImGui::Checkbox("Post-DLSS 16x16 Texel Snap", &s.enablePostDlssSnap);
                changed |= ImGui::Checkbox("Native 1/8-Texel Normal Relief", &s.enableGeneratedNormals);
                if (s.enableGeneratedNormals) {
                    changed |= ImGui::SliderFloat("Normal Relief Strength", &s.generatedNormalMult, 0.25f, 2.50f, "%.2fx");
                    changed |= ImGui::SliderFloat("Bevel Sharpness (Tiny Blocks)", &s.generatedNormalSharpness, 0.00f, 1.00f, "%.2f");
                    changed |= ImGui::SliderFloat("Bevel Crevice Depth", &s.generatedNormalCrevice, 0.00f, 1.00f, "%.2f");
                }
                ImGui::Separator();
                changed |= ImGui::Checkbox("Pre-DLSS Shadow Snap", &s.preDlssShadowSnap);
        changed |= ImGui::Checkbox("16x16 Bayer Lighting Crush", &s.bayerCrush);
                if (s.bayerCrush) {
                    int levels = static_cast<int>(std::round(s.bayerLevels)) + 1;
                    if (ImGui::SliderInt("Bayer Crush Levels", &levels, 3, 64)) {
                        s.bayerLevels = static_cast<float>(levels - 1);
                        changed = true;
                    }
                }
                ImGui::SeparatorText("HUD & Selection Outline");
                const char* selModes[] = { "Dynamic Contrast", "White", "Classic Black", "Off" };
                changed |= ImGui::Combo("Block Selection Outline", &s.selectionOutlineMode, selModes, 4);
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Dynamic Contrast auto-switches between crisp white on dark blocks and charcoal on bright blocks."); }
                changed |= ImGui::Checkbox("Top-Right Build Badge", &s.showVersionBadge);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Lighting & Materials")) {
                ImGui::SeparatorText("Direct & Indirect Lighting");
                changed |= ImGui::SliderFloat("Sun Brightness", &s.sunBrightness, 0.25f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Moon Brightness", &s.moonBrightness, 0.05f, 1.50f, "%.2fx");
                changed |= ImGui::SliderFloat("GI Bounce Strength", &s.giBounceStrength, 0.00f, 2.50f, "%.2fx");
                changed |= ImGui::Checkbox("Tinted Stained-Glass / Water Shadows", &s.tintedShadows);
                changed |= ImGui::SliderFloat("Sun Shadow Softness", &s.shadowSoftness, 0.00f, 2.50f, "%.2fx");
                ImGui::Separator();
                changed |= ImGui::SliderFloat("Foliage Rim SSS", &s.foliageSssStrength, 0.00f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("MERS SSS Strength", &s.mersSssStrength, 0.00f, 2.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Nether/End Ambient Floor", &s.ambientFloorScale, 0.00f, 2.50f, "%.2fx");
                if (ImGui::CollapsingHeader("IntegratedPBR+ & Surface Optics")) {
                    {
                        int matMode = (s.packPbrBlend <= 0.05f) ? 0 : ((s.packPbrBlend >= 0.95f) ? 2 : 1);
                        const char* matModes[] = { "IntegratedPBR+ (RenderDragon)", "Hybrid (IPBR+ + Pack)", "Pack MERS (Actions & Stuff)" };
                        if (ImGui::Combo("Material Source", &matMode, matModes, 3)) { s.packPbrBlend = (matMode == 0) ? 0.0f : ((matMode == 2) ? 1.0f : 0.5f); changed = true; }
                    }
                    changed |= ImGui::SliderFloat("Pack PBR/Normal Blend (0=VRT)", &s.packPbrBlend, 0.00f, 1.00f, "%.2f");
                    changed |= ImGui::SliderFloat("Metal Reflectivity Boost", &s.metalReflectivityBoost, 0.50f, 1.50f, "%.2fx");
                    changed |= ImGui::SliderFloat("Dielectric Gloss Boost", &s.dielectricGlossBoost, 0.50f, 1.50f, "%.2fx");
                    changed |= ImGui::SliderFloat("Thin-Film Iridescence", &s.iridescenceStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Snow/Sand Crystal Sparkle", &s.snowSandSparkleStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Sparkle Density", &s.sparkleDensity, 0.25f, 2.00f, "%.2fx");
                }
                ImGui::SeparatorText("Blocklights & Emissives");
                changed |= ImGui::SliderFloat("Global Blocklight", &s.blocklightBrightness, 0.25f, 3.00f, "%.2fx");
                float tint[3] = { s.blocklightR, s.blocklightG, s.blocklightB };
                if (ImGui::SliderFloat3("Blocklight Tint RGB", tint, 0.50f, 1.50f, "%.2f")) {
                    s.blocklightR = tint[0];
                    s.blocklightG = tint[1];
                    s.blocklightB = tint[2];
                    changed = true;
                }
                ImGui::Separator();
                changed |= ImGui::SliderFloat("Torches / Lanterns / Candles", &s.groupScale[0], 0.10f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Sea Lantern / Glowstone", &s.groupScale[1], 0.10f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Soul Emitters", &s.groupScale[2], 0.10f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Lava / Magma / Blaze", &s.groupScale[3], 0.10f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Redstone Emitters", &s.groupScale[4], 0.10f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Firefly / Subtle Glows", &s.groupScale[5], 0.05f, 1.50f, "%.2fx");
                ImGui::Separator();
                changed |= ImGui::SliderFloat("Emissive Core Desaturation", &s.emissiveCoreDesat, 0.00f, 1.00f, "%.2f");
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Sky, Weather & Water")) {
                if (ImGui::CollapsingHeader("Sky, Celestial & Fog", ImGuiTreeNodeFlags_DefaultOpen)) { ImGui::PushID("sky_sec");
                const auto profiles = core::BiomeArchetypeStore::Instance().Snapshot();
                const char* dimLabel = (t.activeDimensionId == 1) ? "Nether" : ((t.activeDimensionId == 2) ? "The End" : "Overworld");
                ImGui::Text("World Biome: %s | Dim: %s | Rain: %.0f%%",
                    t.activeBiomeName, dimLabel, t.activeRainLevel * 100.0f);
                if (s.biomePreviewOverride >= static_cast<int>(profiles.size())) {
                    s.biomePreviewOverride = -1;
                }
                const char* previewName = (s.biomePreviewOverride >= 0 && s.biomePreviewOverride < static_cast<int>(profiles.size()))
                    ? profiles[s.biomePreviewOverride].name.c_str()
                    : "Auto (World)";
                if (ImGui::BeginCombo("Biome Preview", previewName)) {
                    if (ImGui::Selectable("Auto (World)", s.biomePreviewOverride == -1)) {
                        s.biomePreviewOverride = -1;
                        changed = true;
                    }
                    for (int pi = 0; pi < static_cast<int>(profiles.size()); ++pi) {
                        const bool sel = (s.biomePreviewOverride == pi);
                        ImGui::PushID(pi);
                        if (ImGui::Selectable(profiles[pi].name.c_str(), sel)) {
                            s.biomePreviewOverride = pi;
                            changed = true;
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
                ImGui::Separator();
                changed |= ImGui::SliderFloat("Sky Bit-Crush Steps (0=Off)", &s.skySteps, 0.0f, 64.0f, "%.0f");
                changed |= ImGui::SliderFloat("Sky Dither Ring Density", &s.skyDitherSize, 64.0f, 640.0f, "%.0f");
                changed |= ImGui::SliderFloat("Sunset Warmth", &s.sunsetWarmth, 0.50f, 2.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Cloud Subsurface Scattering", &s.cloudSss, 0.00f, 2.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Cloud Horizon Fade", &s.cloudHorizonFade, 0.25f, 2.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Star Brightness", &s.starBrightness, 0.00f, 3.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Moon Glow Scale", &s.moonGlowScale, 0.00f, 3.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Sun Disk Scale", &s.sunDiskScale, 0.25f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Aurora Strength", &s.auroraStrength, 0.00f, 2.50f, "%.2fx");
                if (ImGui::CollapsingHeader("Atmospheric Sky Optics")) {
                    changed |= ImGui::SliderFloat("Stepped Rainbow Strength", &s.rainbowStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Belt of Venus & Earth Shadow", &s.beltOfVenusStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("22-Deg Ice Halo & Lunar Corona", &s.iceHaloStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Storm Cloud Sheet Lightning", &s.cloudLightningStrength, 0.00f, 2.00f, "%.2fx");
                }
                changed |= ImGui::Checkbox("Enable ToD Biome Keyframes", &s.enableTodBiomeKeyframes);
                changed |= ImGui::Checkbox("Enable End Light Flash", &s.enableEndLightFlash);
                if (s.enableEndLightFlash) {
                    ImGui::SameLine();
                    if (ImGui::Button("Trigger End Flash")) {
                        core::SettingsStore::Instance().RequestEndFlash();
                    }
                }
                ImGui::Separator();
                changed |= ImGui::SliderFloat("Volumetric Sun Shafts", &s.volumetricSunStrength, 0.00f, 3.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Volumetric Blocklight Mist", &s.volumetricBlockMist, 0.00f, 2.50f, "%.2fx");
                ImGui::Separator();
                changed |= ImGui::Checkbox("Distance Aerial Fog", &s.distanceFog);
                if (s.distanceFog) {
                    changed |= ImGui::SliderFloat("Distance Fog Start (m)", &s.distFogStart, 32.0f, 224.0f, "%.0f m");
                    changed |= ImGui::SliderFloat("Distance Fog Density", &s.distFogDensity, 0.10f, 2.00f, "%.2fx");
                }
                changed |= ImGui::Checkbox("Lowland Ground Mist", &s.groundFog);
                if (s.groundFog) {
                    changed |= ImGui::SliderFloat("Ground Mist Start (m)", &s.groundFogStart, 8.0f, 96.0f, "%.0f m");
                    changed |= ImGui::SliderFloat("Ground Mist Density", &s.groundFogDensity, 0.05f, 1.20f, "%.2fx");
                }
                if (ImGui::CollapsingHeader("Atmosphere & Horizon Cohesion")) {
                    changed |= ImGui::Checkbox("Silhouette Fringe Decontamination (LOD Edge)", &s.lodEdgeDecontaminate);
                    changed |= ImGui::Checkbox("Shared Physical Atmosphere (Rayleigh + Mie)", &s.enablePhysicalAtmosphere);
                    changed |= ImGui::Checkbox("Height-Stratified Valley Ground Mist", &s.enableValleyMist);
                    if (s.enableValleyMist) {
                        changed |= ImGui::SliderFloat("Valley Mist Strength", &s.valleyMistStrength, 0.00f, 2.50f, "%.2fx");
                    }
                    changed |= ImGui::Checkbox("Sunrise/Sunset Ridge Alpenglow", &s.enableAlpenglow);
                    changed |= ImGui::Checkbox("Synchronized Cloud Shadows (Native + LOD)", &s.enableCloudShadows);
                    if (s.enableCloudShadows) {
                        changed |= ImGui::SliderFloat("Cloud Shadow Strength", &s.cloudShadowStrength, 0.00f, 1.00f, "%.2f");
                    }
                    changed |= ImGui::Checkbox("Volumetric Sun Shafts Over Distant LODs", &s.enableLodGodrays);
                    changed |= ImGui::Checkbox("Distant LOD Reflections in Native Water", &s.enableLodWaterReflections);
                    changed |= ImGui::Checkbox("Distant Mountains Cast Shadows on Native", &s.enableDistantTerrainShadowsOnNative);
                }
                ImGui::PopID(); }
                if (ImGui::CollapsingHeader("Water, Glass & Underwater")) { ImGui::PushID("wat_sec");
                changed |= ImGui::SliderFloat("Water Clarity", &s.waterClarity, 0.25f, 2.25f, "%.2fx");
                changed |= ImGui::SliderFloat("Water Reflectivity", &s.waterReflectivity, 0.10f, 1.75f, "%.2fx");
                changed |= ImGui::SliderFloat("Water Scatter Strength", &s.waterScatterStrength, 0.00f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Glass Opacity", &s.glassOpacity, 0.20f, 1.60f, "%.2fx");
                ImGui::Separator();
                changed |= ImGui::SliderFloat("Wave Speed", &s.waveSpeed, 0.00f, 3.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Wave Height", &s.waveHeight, 0.00f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Caustic Intensity", &s.causticIntensity, 0.00f, 3.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Rain Wetness Strength", &s.rainWetnessStrength, 0.00f, 2.50f, "%.2fx");
                if (ImGui::CollapsingHeader("Puddles, Foam & Dispersion")) {
                    changed |= ImGui::SliderFloat("Rain Puddle Coverage", &s.rainPuddleCoverage, 0.00f, 1.00f, "%.2f");
                    changed |= ImGui::SliderFloat("Rain Ripple Strength", &s.rainRippleStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Rain Ripple Speed", &s.rainRippleSpeed, 0.00f, 3.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Shoreline Foam Strength", &s.shorelineFoamStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Shoreline Foam Width", &s.shorelineFoamWidth, 0.05f, 0.80f, "%.2f m");
                    changed |= ImGui::SliderFloat("Water Chromatic Dispersion", &s.waterDispersionStrength, 0.00f, 2.00f, "%.2fx");
                }
                ImGui::Separator();
                changed |= ImGui::Checkbox("Underwater FX & Caustics", &s.enableUnderwaterFx);
                if (s.enableUnderwaterFx) {
                    changed |= ImGui::SliderFloat("Underwater Fog Density", &s.underwaterFogDensity, 0.20f, 2.25f, "%.2fx");
                    changed |= ImGui::SliderFloat("Underwater Tint Strength", &s.underwaterTintStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Underwater Distortion", &s.underwaterDistortion, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Underwater Caustic Gain", &s.underwaterCausticGain, 0.00f, 3.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Underwater Light Shafts", &s.underwaterShaftStrength, 0.00f, 2.50f, "%.2fx");
                    changed |= ImGui::SliderFloat("Snell's Window Strength", &s.snellsWindowStrength, 0.00f, 2.00f, "%.2fx");
                }
                changed |= ImGui::SliderFloat("Above-Water Caustic Bounce", &s.aboveWaterCausticBounce, 0.00f, 2.00f, "%.2fx");
                ImGui::PopID(); }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Color & Post")) {
                changed |= ImGui::Checkbox("Enable Bloom", &s.enableBloom);
                if (s.enableBloom) {
                    changed |= ImGui::SliderFloat("Bloom Strength", &s.bloomStrength, 0.00f, 2.50f, "%.2fx");
                    changed |= ImGui::SliderFloat("Bloom Threshold", &s.bloomThreshold, 0.20f, 3.00f, "%.2fx");
                }
                ImGui::Separator();
                ImGui::TextUnformatted("Color Grading Presets:");
                if (ImGui::Button("Vibrant Reimagined")) {
                    s.toneMapMode = 1; s.exposurePct = 1.00f; s.contrastPct = 0.98f; s.lowerCurve = 0.98f; s.upperCurve = 1.00f;
                    s.shadowLift = 0.008f; s.highlightDesat = 0.26f; s.saturationPct = 0.98f; s.vibrance = 0.20f;
                    s.colorTemp = 0.00f; s.colorTint = 0.00f; s.vignetteStrength = 0.05f; changed = true;
                }
                ImGui::SameLine();
                if (ImGui::Button("Complementary")) {
                    s.toneMapMode = 1; s.exposurePct = 1.00f; s.contrastPct = 0.95f; s.lowerCurve = 0.94f; s.upperCurve = 1.02f;
                    s.shadowLift = 0.014f; s.highlightDesat = 0.30f; s.saturationPct = 0.94f; s.vibrance = 0.22f;
                    s.colorTemp = 0.02f; s.colorTint = 0.00f; s.vignetteStrength = 0.05f; changed = true;
                }
                ImGui::SameLine();
                if (ImGui::Button("Vibrant Visuals")) {
                    s.toneMapMode = 0; s.exposurePct = 1.00f; s.contrastPct = 1.04f; s.lowerCurve = 1.02f; s.upperCurve = 0.98f;
                    s.shadowLift = 0.004f; s.highlightDesat = 0.18f; s.saturationPct = 1.04f; s.vibrance = 0.15f;
                    s.colorTemp = 0.03f; s.colorTint = 0.00f; s.vignetteStrength = 0.04f; changed = true;
                }
                ImGui::SameLine();
                if (ImGui::Button("Neutral Filmic")) {
                    s.toneMapMode = 2; s.exposurePct = 1.00f; s.contrastPct = 1.00f; s.lowerCurve = 1.00f; s.upperCurve = 1.00f;
                    s.shadowLift = 0.005f; s.highlightDesat = 0.22f; s.saturationPct = 0.96f; s.vibrance = 0.08f;
                    s.colorTemp = 0.00f; s.colorTint = 0.00f; s.vignetteStrength = 0.04f; changed = true;
                }
                const char* tmModes[] = { "0: Khronos PBR-Neutral", "1: Soft Filmic Reimagined", "2: AgX Filmic" };
                changed |= ImGui::Combo("Tonemapper", &s.toneMapMode, tmModes, 3);
                changed |= ImGui::SliderFloat("Exposure", &s.exposurePct, 0.50f, 1.80f, "%.2fx");
                changed |= ImGui::SliderFloat("Contrast", &s.contrastPct, 0.70f, 1.40f, "%.2fx");
                changed |= ImGui::SliderFloat("Shadow Curve (Lower)", &s.lowerCurve, 0.60f, 1.50f, "%.2f");
                changed |= ImGui::SliderFloat("Highlight Curve (Upper)", &s.upperCurve, 0.60f, 1.50f, "%.2f");
                changed |= ImGui::SliderFloat("Shadow Lift", &s.shadowLift, -0.08f, 0.08f, "%.3f");
                changed |= ImGui::SliderFloat("Highlight Desat", &s.highlightDesat, 0.00f, 0.80f, "%.2f");
                changed |= ImGui::SliderFloat("Saturation", &s.saturationPct, 0.60f, 1.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Vibrance (Selective)", &s.vibrance, -0.50f, 0.80f, "%.2f");
                changed |= ImGui::SliderFloat("Temperature", &s.colorTemp, -0.30f, 0.30f, "%.2f");
                changed |= ImGui::SliderFloat("Tint (G/M)", &s.colorTint, -0.30f, 0.30f, "%.2f");
                changed |= ImGui::SliderFloat("Vignette Strength", &s.vignetteStrength, 0.00f, 0.60f, "%.2f");
                if (ImGui::CollapsingHeader("Perceptual & Camera Optics")) {
                    changed |= ImGui::SliderFloat("Purkinje Night Shift", &s.purkinjeStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Purkinje Luminance Onset", &s.purkinjeThreshold, 0.01f, 0.25f, "%.3f");
                    changed |= ImGui::SliderFloat("Heat Shimmer Strength", &s.heatShimmerStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Heat Shimmer Speed", &s.heatShimmerSpeed, 0.00f, 3.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Cross-Star Glare Strength", &s.starGlareStrength, 0.00f, 2.00f, "%.2fx");
                    changed |= ImGui::SliderFloat("Cross-Star Glare Threshold", &s.starGlareThreshold, 1.00f, 12.00f, "%.1f");
                }

                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("World Tools & Debug")) {
                if (ImGui::CollapsingHeader("Biome Archetype Editor")) { ImGui::PushID("bio_ed");
                auto& biomeStore = core::BiomeArchetypeStore::Instance();
                auto profiles = biomeStore.Snapshot();
                const int pCount = static_cast<int>(profiles.size());
                static int sEditIdx = 0;
                static int sLastPreviewForEdit = -999;
                static std::string sExportStatus;

                if (s.biomePreviewOverride != sLastPreviewForEdit) {
                    sLastPreviewForEdit = s.biomePreviewOverride;
                    if (s.biomePreviewOverride >= 0 && s.biomePreviewOverride < pCount) {
                        sEditIdx = s.biomePreviewOverride;
                    }
                }
                if (pCount > 0) sEditIdx = std::clamp(sEditIdx, 0, pCount - 1);

                const char* dimLabel = (t.activeDimensionId == 1) ? "Nether" : ((t.activeDimensionId == 2) ? "The End" : "Overworld");
                ImGui::Text("World Biome: %s | Dim: %s | Rain: %.0f%%",
                    t.activeBiomeName, dimLabel, t.activeRainLevel * 100.0f);

                const char* previewName = (s.biomePreviewOverride >= 0 && s.biomePreviewOverride < pCount)
                    ? profiles[s.biomePreviewOverride].name.c_str()
                    : "Auto (World)";
                if (ImGui::BeginCombo("Biome Preview##b", previewName)) {
                    if (ImGui::Selectable("Auto (World)", s.biomePreviewOverride == -1)) {
                        s.biomePreviewOverride = -1;
                        changed = true;
                    }
                    for (int pi = 0; pi < pCount; ++pi) {
                        ImGui::PushID(pi);
                        if (ImGui::Selectable(profiles[pi].name.c_str(), s.biomePreviewOverride == pi)) {
                            s.biomePreviewOverride = pi;
                            sEditIdx = pi;
                            changed = true;
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }

                if (pCount > 0) {
                    if (ImGui::BeginCombo("Edit Archetype", profiles[sEditIdx].name.c_str())) {
                        for (int pi = 0; pi < pCount; ++pi) {
                            ImGui::PushID(1000 + pi);
                            if (ImGui::Selectable(profiles[pi].name.c_str(), sEditIdx == pi)) {
                                sEditIdx = pi;
                            }
                            ImGui::PopID();
                        }
                        ImGui::EndCombo();
                    }

                    if (ImGui::Button("+ Add")) {
                        sEditIdx = biomeStore.AddArchetype(sEditIdx);
                        profiles = biomeStore.Snapshot();
                    }
                    ImGui::SameLine();
                    ImGui::BeginDisabled(sEditIdx == 0);
                    if (ImGui::Button("Delete")) {
                        if (biomeStore.RemoveArchetype(sEditIdx)) {
                            profiles = biomeStore.Snapshot();
                            sEditIdx = std::clamp(sEditIdx - 1, 0, std::max(0, static_cast<int>(profiles.size()) - 1));
                            if (s.biomePreviewOverride >= static_cast<int>(profiles.size())) {
                                s.biomePreviewOverride = -1;
                                changed = true;
                            }
                        }
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    char assignLbl[96]{};
                    std::snprintf(assignLbl, sizeof(assignLbl), "Assign '%s' Here", t.activeBiomeName);
                    if (ImGui::Button(assignLbl)) {
                        biomeStore.AssignBiomeToArchetype(t.activeBiomeName, sEditIdx);
                        profiles = biomeStore.Snapshot();
                    }

                    if (sEditIdx >= 0 && sEditIdx < static_cast<int>(profiles.size())) {
                        core::BiomeAtmosphereProfile p = profiles[sEditIdx];
                        bool pChanged = false;

                        char nameBuf[128]{};
                        std::snprintf(nameBuf, sizeof(nameBuf), "%s", p.name.c_str());
                        if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf))) {
                            p.name = nameBuf;
                            pChanged = true;
                        }
                        char tokBuf[512]{};
                        std::snprintf(tokBuf, sizeof(tokBuf), "%s", p.matchTokens.c_str());
                        if (ImGui::InputText("Assigned Biomes", tokBuf, sizeof(tokBuf))) {
                            p.matchTokens = tokBuf;
                            pChanged = true;
                        }
                        static constexpr const char* kDimNames[4] = { "Any", "Overworld", "Nether", "End" };
                        int dimUi = std::clamp(p.dimensionFilter + 1, 0, 3);
                        if (ImGui::Combo("Dimension", &dimUi, kDimNames, 4)) {
                            p.dimensionFilter = dimUi - 1;
                            pChanged = true;
                        }

                        ImGui::SeparatorText("Sky");
                        pChanged |= ImGui::ColorEdit3("Sky Zenith Tint", p.skyZenithTint, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                        pChanged |= ImGui::ColorEdit3("Sky Horizon Tint", p.skyHorizonTint, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);

                        ImGui::SeparatorText("Clouds");
                        {
                            const auto cloudPresets = core::CloudShapeStore::Instance().Snapshot();
                            const int cpCount = static_cast<int>(cloudPresets.size());
                            const int safeCt = (cpCount > 0) ? std::clamp(p.cloudNoiseType, 0, cpCount - 1) : 0;
                            const char* curCloudName = (cpCount > 0) ? cloudPresets[safeCt].name.c_str() : "Classic Cumulus";
                            if (ImGui::BeginCombo("Cloud Noise Type", curCloudName)) {
                                for (int ci = 0; ci < cpCount; ++ci) {
                                    ImGui::PushID(4000 + ci);
                                    if (ImGui::Selectable(cloudPresets[ci].name.c_str(), safeCt == ci)) {
                                        p.cloudNoiseType = ci;
                                        pChanged = true;
                                    }
                                    ImGui::PopID();
                                }
                                ImGui::EndCombo();
                            }
                            if (cpCount > 0 && ImGui::Button("Copy Deck From Cloud Preset")) {
                                const auto& cp = cloudPresets[safeCt];
                                p.cloudCoverage      = cp.coverage;
                                p.cloudAltitude      = cp.altitude;
                                p.cloudThickness     = cp.thickness;
                                p.cloudUpperCoverage = std::clamp(cp.upperCoverage, 0.0f, 0.8f);
                                p.cloudTint[0]       = cp.cloudTint[0];
                                p.cloudTint[1]       = cp.cloudTint[1];
                                p.cloudTint[2]       = cp.cloudTint[2];
                                pChanged = true;
                            }
                        }
                        pChanged |= ImGui::SliderFloat("Coverage", &p.cloudCoverage, 0.0f, 1.0f, "%.2f");
                        pChanged |= ImGui::SliderFloat("Thickness", &p.cloudThickness, 1.0f, 14.0f, "%.1f");
                        pChanged |= ImGui::SliderFloat("Altitude", &p.cloudAltitude, 140.0f, 250.0f, "%.0f");
                        pChanged |= ImGui::SliderFloat("Upper Deck", &p.cloudUpperCoverage, 0.0f, 0.8f, "%.2f");
                        pChanged |= ImGui::ColorEdit3("Cloud Tint", p.cloudTint, ImGuiColorEditFlags_Float);

                        ImGui::SeparatorText("Fog & Mist");
                        pChanged |= ImGui::ColorEdit3("Fog Color", p.fogColor, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                        pChanged |= ImGui::SliderFloat("Fog Density", &p.fogDensityScale, 0.0f, 3.0f, "%.2fx");
                        pChanged |= ImGui::SliderFloat("Ground Mist Density", &p.groundMistDensity, 0.0f, 3.0f, "%.2fx");
                        pChanged |= ImGui::SliderFloat("Ground Mist Height", &p.groundMistHeight, 2.0f, 40.0f, "%.0f m");

                        ImGui::SeparatorText("Water & Grading");
                        pChanged |= ImGui::ColorEdit3("Water Tint", p.waterTint, ImGuiColorEditFlags_Float);
                        pChanged |= ImGui::SliderFloat("Water Clarity", &p.waterClarityScale, 0.2f, 2.0f, "%.2fx");
                        pChanged |= ImGui::SliderFloat("Color Temp", &p.colorGradeTemp, -0.25f, 0.25f, "%.2f");
                        pChanged |= ImGui::SliderFloat("Color Sat", &p.colorGradeSat, 0.60f, 1.25f, "%.2f");

                        if (ImGui::TreeNode("Biome Ambient Fill")) {
                            pChanged |= ImGui::ColorEdit3("Ambient Tint", p.ambientTint, ImGuiColorEditFlags_Float);
                            pChanged |= ImGui::SliderFloat("Ambient Floor", &p.ambientFloor, 0.00f, 3.00f, "%.2fx");
                            ImGui::TreePop();
                        }
                        if (ImGui::TreeNode("Time-of-Day Keyframes (Dawn / Noon / Dusk / Midnight)")) {
                            static constexpr const char* kTodNames[4] = { "Dawn", "Noon", "Dusk", "Midnight" };
                            for (int k = 0; k < 4; ++k) {
                                ImGui::PushID(k);
                                if (ImGui::TreeNode(kTodNames[k])) {
                                    auto& kf = p.todKeyframes[k];
                                    pChanged |= ImGui::ColorEdit3("Sky Tint", kf.skyTint, ImGuiColorEditFlags_Float);
                                    pChanged |= ImGui::ColorEdit3("Fog Tint", kf.fogTint, ImGuiColorEditFlags_Float);
                                    pChanged |= ImGui::ColorEdit3("Sun Tint", kf.sunTint, ImGuiColorEditFlags_Float);
                                    pChanged |= ImGui::SliderFloat("Fog Density Mult", &kf.fogDensityMult, 0.10f, 3.00f, "%.2fx");
                                    pChanged |= ImGui::SliderFloat("Sun Intensity Mult", &kf.sunIntensityMult, 0.00f, 3.00f, "%.2fx");
                                    ImGui::TreePop();
                                }
                                ImGui::PopID();
                            }
                            ImGui::TreePop();
                        }

                        if (pChanged) {
                            biomeStore.UpdateProfile(sEditIdx, p);
                        }
                    }
                }

                ImGui::Separator();
                if (ImGui::Button("Save Biomes")) {
                    biomeStore.Save();
                }
                ImGui::SameLine();
                if (ImGui::Button("Export C++ Defaults")) {
                    std::string actualPath;
                    if (biomeStore.ExportCppDefaults(std::filesystem::path(L"E:\\TMP\\vibrantpt_biome_defaults.h"), &actualPath)) {
                        sExportStatus = "Exported: " + actualPath;
                    } else {
                        sExportStatus = "Export failed!";
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Reset Defaults")) {
                    biomeStore.ResetDefaults(true);
                }
                if (!sExportStatus.empty()) {
                    ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.45f, 1.0f), "%s", sExportStatus.c_str());
                }
                ImGui::PopID(); }
                if (ImGui::CollapsingHeader("Cloud Shape Preset Editor")) { ImGui::PushID("cld_ed");
                auto& cloudStore = core::CloudShapeStore::Instance();
                auto presets = cloudStore.Snapshot();
                const int cCount = static_cast<int>(presets.size());
                static int sCloudEditIdx = 0;
                static int sLastCloudPreview = -999;

                if (s.cloudPreviewOverride != sLastCloudPreview) {
                    sLastCloudPreview = s.cloudPreviewOverride;
                    if (s.cloudPreviewOverride >= 0 && s.cloudPreviewOverride < cCount) {
                        sCloudEditIdx = s.cloudPreviewOverride;
                    }
                }
                if (cCount > 0) sCloudEditIdx = std::clamp(sCloudEditIdx, 0, cCount - 1);
                if (s.cloudPreviewOverride >= cCount) s.cloudPreviewOverride = -1;

                const char* previewLbl = (s.cloudPreviewOverride >= 0 && s.cloudPreviewOverride < cCount)
                    ? presets[s.cloudPreviewOverride].name.c_str()
                    : "Auto (Current Biome)";
                if (ImGui::BeginCombo("Cloud Preview Override", previewLbl)) {
                    if (ImGui::Selectable("Auto (Current Biome)", s.cloudPreviewOverride == -1)) {
                        s.cloudPreviewOverride = -1;
                        changed = true;
                    }
                    for (int ci = 0; ci < cCount; ++ci) {
                        ImGui::PushID(2000 + ci);
                        if (ImGui::Selectable(presets[ci].name.c_str(), s.cloudPreviewOverride == ci)) {
                            s.cloudPreviewOverride = ci;
                            sCloudEditIdx = ci;
                            changed = true;
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }

                if (cCount > 0) {
                    if (ImGui::BeginCombo("Edit Cloud Preset", presets[sCloudEditIdx].name.c_str())) {
                        for (int ci = 0; ci < cCount; ++ci) {
                            ImGui::PushID(3000 + ci);
                            if (ImGui::Selectable(presets[ci].name.c_str(), sCloudEditIdx == ci)) {
                                sCloudEditIdx = ci;
                            }
                            ImGui::PopID();
                        }
                        ImGui::EndCombo();
                    }

                    if (ImGui::Button("Add")) {
                        core::CloudShapePreset np{};
                        np.name = "Custom Cloud " + std::to_string(cCount + 1);
                        sCloudEditIdx = cloudStore.AddPreset(np);
                        presets = cloudStore.Snapshot();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Clone")) {
                        sCloudEditIdx = cloudStore.ClonePreset(sCloudEditIdx);
                        presets = cloudStore.Snapshot();
                    }
                    ImGui::SameLine();
                    ImGui::BeginDisabled(cCount <= 1);
                    if (ImGui::Button("Delete##cloud")) {
                        if (cloudStore.DeletePreset(sCloudEditIdx)) {
                            presets = cloudStore.Snapshot();
                            sCloudEditIdx = std::clamp(sCloudEditIdx - 1, 0, std::max(0, static_cast<int>(presets.size()) - 1));
                            if (s.cloudPreviewOverride >= static_cast<int>(presets.size())) {
                                s.cloudPreviewOverride = -1;
                                changed = true;
                            }
                        }
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    if (ImGui::Button("Reset Defaults##cloud")) {
                        cloudStore.ResetToDefaults(true);
                        presets = cloudStore.Snapshot();
                        sCloudEditIdx = 0;
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Save##cloud")) {
                        cloudStore.Save();
                    }

                    if (sCloudEditIdx >= 0 && sCloudEditIdx < static_cast<int>(presets.size())) {
                        core::CloudShapePreset c = presets[sCloudEditIdx];
                        bool cChanged = false;

                        char cnameBuf[128]{};
                        std::snprintf(cnameBuf, sizeof(cnameBuf), "%s", c.name.c_str());
                        if (ImGui::InputText("Preset Name", cnameBuf, sizeof(cnameBuf))) {
                            c.name = cnameBuf;
                            cChanged = true;
                        }

                        if (ImGui::CollapsingHeader("Lower Volumetric Deck", ImGuiTreeNodeFlags_DefaultOpen)) {
                            cChanged |= ImGui::SliderFloat("Macro Cumulus Weight", &c.macroCumulusWeight, 0.00f, 1.50f, "%.2f");
                            cChanged |= ImGui::SliderFloat("Mid Clump Weight", &c.midClumpWeight, 0.00f, 1.50f, "%.2f");
                            cChanged |= ImGui::SliderFloat("Fine Breakup Weight", &c.fineBreakupWeight, 0.00f, 1.50f, "%.2f");
                            cChanged |= ImGui::SliderFloat("Streak Anisotropy", &c.streakAnisotropy, 0.00f, 1.00f, "%.2f");
                            cChanged |= ImGui::SliderFloat("Vertical Taper", &c.verticalTaper, 0.00f, 0.60f, "%.2f");
                            cChanged |= ImGui::SliderFloat("Edge Bevel", &c.edgeBevel, 0.00f, 1.50f, "%.2f");
                            cChanged |= ImGui::SliderFloat("Self-Shadow Depth", &c.selfShadowDepth, 0.20f, 2.00f, "%.2fx");
                            cChanged |= ImGui::SliderFloat("Silver Lining SSS", &c.silverLiningSss, 0.00f, 2.50f, "%.2fx");
                            cChanged |= ImGui::SliderFloat("Front Contrast", &c.frontContrast, 0.00f, 0.45f, "%.2f");
                        }
                        if (ImGui::CollapsingHeader("Upper Volumetric Deck", ImGuiTreeNodeFlags_DefaultOpen)) {
                            cChanged |= ImGui::SliderFloat("Upper Altitude Offset", &c.upperAltitudeOffset, 12.0f, 96.0f, "%.0f m");
                            cChanged |= ImGui::SliderFloat("Upper Thickness", &c.upperThickness, 2.0f, 24.0f, "%.1f m");
                            cChanged |= ImGui::SliderFloat("Upper Streak Weight", &c.upperStreakWeight, 0.00f, 1.00f, "%.2f");
                            cChanged |= ImGui::SliderFloat("Upper Opacity", &c.upperOpacity, 0.00f, 1.00f, "%.2f");
                        }
                        if (ImGui::CollapsingHeader("Motion & Preview Deck Override", ImGuiTreeNodeFlags_DefaultOpen)) {
                            cChanged |= ImGui::SliderFloat("Wind Speed (blk/s)", &c.windSpeed, 0.00f, 4.00f, "%.2f");
                            cChanged |= ImGui::SliderFloat("Preview Coverage", &c.coverage, 0.00f, 1.00f, "%.2f");
                            cChanged |= ImGui::SliderFloat("Preview Altitude", &c.altitude, 140.0f, 250.0f, "%.0f m");
                            cChanged |= ImGui::SliderFloat("Preview Thickness", &c.thickness, 1.0f, 14.0f, "%.1f");
                            cChanged |= ImGui::SliderFloat("Preview Upper Cov", &c.upperCoverage, 0.00f, 0.90f, "%.2f");
                            cChanged |= ImGui::ColorEdit3("Preview Cloud Tint", c.cloudTint, ImGuiColorEditFlags_Float);
                        }

                        if (cChanged) {
                            cloudStore.UpdatePreset(sCloudEditIdx, c);
                        }
                    }
                }
                ImGui::PopID(); }
                ImGui::SeparatorText("Diagnostics & Debug Views");
                const char* dbgViews[] = {
                    "0: Final Graded", "1: Raw HDR (No DLSS)", "2: No Texel Snap", "3: Motion Vectors",
                    "4: World Normals", "5: Albedo", "6: F0/Rough (c2)", "7: SpecAlbedo (EnvBRDF)"
                };
                changed |= ImGui::Combo("Debug View", &s.debugView, dbgViews, 8);
                if (ImGui::Button("Dump 1:1 Frame Graph")) { hook::RenderDragonDumper::Instance().RequestDump(); }
                ImGui::EndTabItem();
            }
            if (interop::InteropHost::Instance().HasProvider()) {
                if (ImGui::BeginTabItem("BedrockLOD")) {
                    if (t.swapW > 0u && t.outputW > 0u && (t.outputW < t.swapW || t.outputH < t.swapH)) {
                        ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f),
                            "Output: %ux%u -> %ux%u (Set Bedrock VV Resolution to 100%% for Native %s)",
                            t.outputW, t.outputH, t.swapW, t.swapH, (t.swapH >= 2160u) ? "4K" : "Resolution");
                    }
                    interop::InteropHost::Instance().DrawLodImGuiSection(&kLodUiApi);
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }

        ImGui::Separator();
        static std::string sFooterStatus;
        if (ImGui::Button("Save All")) {
            store.Save();
            core::BiomeArchetypeStore::Instance().Save();
            core::CloudShapeStore::Instance().Save();
            sFooterStatus = "Saved settings, biomes & clouds JSON.";
        }
        ImGui::SameLine();
        if (ImGui::Button("Export Shipping Defaults")) {
            std::string actualPath;
            if (core::ExportShippingDefaultsInl(
                    std::filesystem::path(L"E:\\TMP\\ShippingDefaults.inl"),
                    s,
                    core::BiomeArchetypeStore::Instance().Snapshot(),
                    core::CloudShapeStore::Instance().Snapshot(),
                    &actualPath)) {
                sFooterStatus = "Exported: " + actualPath;
            } else {
                sFooterStatus = "Export ShippingDefaults.inl failed!";
            }
        }
        ImGui::SameLine();
        const std::filesystem::path repoInlPath(L"C:\\Users\\kaize\\Documents\\Projects\\VibrantPT\\mod\\src\\core\\ShippingDefaults.inl");
        std::error_code repoEc;
        const bool repoExists = std::filesystem::exists(repoInlPath.parent_path(), repoEc);
        ImGui::BeginDisabled(!repoExists);
        if (ImGui::Button("Bake Into Repo Defaults")) {
            std::string actualPath;
            if (core::ExportShippingDefaultsInl(
                    repoInlPath,
                    s,
                    core::BiomeArchetypeStore::Instance().Snapshot(),
                    core::CloudShapeStore::Instance().Snapshot(),
                    &actualPath)) {
                sFooterStatus = "Baked: " + actualPath;
            } else {
                sFooterStatus = "Bake failed!";
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Reset Defaults")) {
            store.ResetDefaults(true);
            changed = false;
            sFooterStatus = "Reset settings to shipping defaults.";
        }
        ImGui::SameLine();
        if (ImGui::Button("Close (F8)")) {
            open = false;
        }
        if (!sFooterStatus.empty()) {
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.45f, 1.0f), "%s", sFooterStatus.c_str());
        }
    }
    ImGui::End();

    if (!open) {
        mVisible.store(false, std::memory_order_release);
    }
    if (changed) {
        store.Update(s, true);
    }
}

void ImGuiOverlay::RenderOnPresent(
    ID3D12Device*       device,
    ID3D12CommandQueue* cmdQueue,
    IDXGISwapChain*     swapChain
) {
    // Only hook WndProc on startup (zero D3D12/GetBuffer allocations until F8 is actually pressed!)
    if (!EnsureWndProcLocked(swapChain)) {
        return;
    }

    if (!IsVisible()) {
        return;
    }

    if (!mInitialized) {
        if (!InitializeDx12Locked(device, cmdQueue, swapChain)) {
            return;
        }
    }

    if (!EnsureAllocatorsLocked(swapChain) || mFrames.empty()) {
        return;
    }

    // Keep Win32 cursor unlocked while overlay is open
    ClipCursor(nullptr);

    Microsoft::WRL::ComPtr<IDXGISwapChain3> sc3;
    UINT bbIdx = 0u;
    if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&sc3)))) {
        bbIdx = sc3->GetCurrentBackBufferIndex();
    }
    if (bbIdx >= mFrames.size()) {
        return;
    }

    // Acquire backbuffer transiently for this frame only (released immediately after ExecuteCommandLists
    // so ResizeBuffers / ResizeBuffers1 can NEVER fail with DXGI_ERROR_INVALID_CALL!)
    Microsoft::WRL::ComPtr<ID3D12Resource> backbuffer;
    if (FAILED(swapChain->GetBuffer(bbIdx, IID_PPV_ARGS(&backbuffer))) || !backbuffer) {
        return;
    }

    FrameCtx& f = mFrames[bbIdx];
    if (!WaitForFenceValue(f.fenceValue, 250u)) {
        return;
    }

    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format        = backbuffer->GetDesc().Format;
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    mDevice->CreateRenderTargetView(backbuffer.Get(), &rtvDesc, f.rtv);

    std::lock_guard<std::mutex> imguiLk(mImGuiMutex);
    if (!mInitialized) {
        return;
    }

    const float targetScale = std::clamp(static_cast<float>(mLastHeight) / 1080.0f, 0.90f, 1.85f);
    if (std::abs(targetScale - mAppliedScale) > 0.08f) {
        ApplyDarkGlassStyle(targetScale);
        ImGui::GetIO().FontGlobalScale = targetScale;
        mAppliedScale = targetScale;
    }

    ImGui::GetIO().MouseDrawCursor = true;
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    if (mVisible.load(std::memory_order_relaxed)) {
        DrawSettingsWindow();
    }
    if (mLodVisible.load(std::memory_order_relaxed) && interop::InteropHost::Instance().HasProvider()) {
        const float scale = (mAppliedScale > 0.1f) ? mAppliedScale : 1.0f;
        ImGui::SetNextWindowSize(ImVec2(480.0f * scale, 480.0f * scale), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(600.0f * scale, 24.0f * scale), ImGuiCond_FirstUseEver);
        bool lodOpen = true;
        if (ImGui::Begin("BedrockLOD  |  Far-Horizon LOD & Telemetry  [F9]", &lodOpen, ImGuiWindowFlags_NoCollapse)) {
            const auto tLod = core::SettingsStore::Instance().Telemetry();
            if (tLod.swapW > 0u && tLod.outputW > 0u && (tLod.outputW < tLod.swapW || tLod.outputH < tLod.swapH)) {
                ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f),
                    "Output: %ux%u -> %ux%u (Set Bedrock VV Resolution to 100%% for Native %s)",
                    tLod.outputW, tLod.outputH, tLod.swapW, tLod.swapH, (tLod.swapH >= 2160u) ? "4K" : "Resolution");
            }
            interop::InteropHost::Instance().DrawLodImGuiSection(&kLodUiApi);
        }
        ImGui::End();
        if (!lodOpen) {
            mLodVisible.store(false, std::memory_order_release);
        }
    }
    ImGui::Render();

    if (FAILED(f.allocator->Reset()) || FAILED(mCmdList->Reset(f.allocator.Get(), nullptr))) {
        return;
    }

    D3D12_RESOURCE_BARRIER toRt{};
    toRt.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    toRt.Transition.pResource   = backbuffer.Get();
    toRt.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    toRt.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    toRt.Transition.StateAfter  = D3D12_RESOURCE_STATE_RENDER_TARGET;
    mCmdList->ResourceBarrier(1u, &toRt);

    mCmdList->OMSetRenderTargets(1u, &f.rtv, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = { mSrvHeap.Get() };
    mCmdList->SetDescriptorHeaps(1u, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), mCmdList.Get());

    D3D12_RESOURCE_BARRIER toPres = toRt;
    toPres.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    toPres.Transition.StateAfter  = D3D12_RESOURCE_STATE_PRESENT;
    mCmdList->ResourceBarrier(1u, &toPres);

    if (SUCCEEDED(mCmdList->Close())) {
        ID3D12CommandList* lists[] = { mCmdList.Get() };
        mQueue->ExecuteCommandLists(1u, lists);
        const uint64_t nextVal = ++mFenceCounter;
        if (SUCCEEDED(mQueue->Signal(mFence.Get(), nextVal))) {
            f.fenceValue = nextVal;
        }
    }
}

void ImGuiOverlay::OnBeforeResize() noexcept {
    if (!mInitialized) {
        return;
    }
    WaitForFenceValue(mFenceCounter, 2000u);
    mLastWidth  = 0u;
    mLastHeight = 0u;
}

void ImGuiOverlay::Shutdown(bool processTerminating) noexcept {
    if (processTerminating) {
        mVisible.store(false, std::memory_order_relaxed);
        mLodVisible.store(false, std::memory_order_relaxed);
        mInitialized = false;
        return;
    }
    mVisible.store(false, std::memory_order_relaxed);
    mLodVisible.store(false, std::memory_order_relaxed);
    const WNDPROC origProc = mOrigWndProc.exchange(nullptr, std::memory_order_acq_rel);
    if (mHwnd != nullptr && origProc != nullptr) {
        SetWindowLongPtrW(mHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(origProc));
    }
    std::lock_guard<std::mutex> imguiLk(mImGuiMutex);
    if (!mInitialized) {
        mHwnd = nullptr;
        return;
    }
    WaitForFenceValue(mFenceCounter, 2000u);
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    mFrames.clear();
    mCmdList.Reset();
    mFence.Reset();
    if (mFenceEvent != nullptr) {
        CloseHandle(mFenceEvent);
        mFenceEvent = nullptr;
    }
    mRtvHeap.Reset();
    mSrvHeap.Reset();
    mQueue.Reset();
    mDevice.Reset();
    mHwnd        = nullptr;
    mInitialized = false;
}

} // namespace vibrantpt::overlay
