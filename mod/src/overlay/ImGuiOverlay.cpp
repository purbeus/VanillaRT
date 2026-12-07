#include "overlay/ImGuiOverlay.h"

#include "core/SettingsStore.h"
#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace vanillart::overlay {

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

} // namespace

ImGuiOverlay& ImGuiOverlay::Instance() noexcept {
    // Immortal singleton so D3D12 ComPtrs never destruct under Windows Loader Lock on Alt-F4.
    static ImGuiOverlay* inst = new ImGuiOverlay();
    return *inst;
}

LRESULT CALLBACK ImGuiOverlay::HookWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto& self = Instance();

    if (msg == WM_KEYDOWN && wParam == VK_F8 && ((lParam & (1LL << 30)) == 0)) {
        const bool nextVis = !self.mVisible.load(std::memory_order_relaxed);
        self.mVisible.store(nextVis, std::memory_order_relaxed);
        if (nextVis) {
            ClipCursor(nullptr);
        }
        return 0;
    }

    const bool open = self.mVisible.load(std::memory_order_relaxed);
    if (open) {
        if (msg == WM_KEYDOWN && wParam == VK_ESCAPE && ((lParam & (1LL << 30)) == 0)) {
            self.mVisible.store(false, std::memory_order_relaxed);
            return 0;
        }

        if (ImGui::GetCurrentContext() != nullptr) {
            ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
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

    return self.mOrigWndProc
        ? CallWindowProcW(self.mOrigWndProc, hwnd, msg, wParam, lParam)
        : DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ImGuiOverlay::WaitForFenceValue(uint64_t val) noexcept {
    if (!mFence || val == 0ull || mFence->GetCompletedValue() >= val) {
        return;
    }
    if (mFenceEvent != nullptr) {
        if (SUCCEEDED(mFence->SetEventOnCompletion(val, mFenceEvent))) {
            WaitForSingleObject(mFenceEvent, 250u);
        }
    }
}

bool ImGuiOverlay::EnsureWndProcLocked(IDXGISwapChain* swapChain) {
    if (mOrigWndProc != nullptr && mHwnd != nullptr) {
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
    mOrigWndProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(mHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ImGuiOverlay::HookWndProc))
    );
    return (mOrigWndProc != nullptr);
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

    WaitForFenceValue(mFenceCounter);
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
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = 8u;
    rtvDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(mDevice->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&mRtvHeap)))) {
        return false;
    }

    if (FAILED(mDevice->CreateFence(0ull, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&mFence)))) {
        return false;
    }
    mFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    if (!EnsureAllocatorsLocked(swapChain) || mFrames.empty()) {
        return false;
    }

    if (FAILED(mDevice->CreateCommandList(
            0u, D3D12_COMMAND_LIST_TYPE_DIRECT, mFrames[0].allocator.Get(), nullptr, IID_PPV_ARGS(&mCmdList)))) {
        return false;
    }
    mCmdList->Close();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    const float dpiScale = std::clamp(static_cast<float>(scDesc.BufferDesc.Height) / 1080.0f, 0.90f, 1.85f);
    ApplyDarkGlassStyle(dpiScale);
    io.FontGlobalScale = dpiScale;
    mAppliedScale      = dpiScale;

    if (!ImGui_ImplWin32_Init(mHwnd)) {
        ImGui::DestroyContext();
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
        return false;
    }

    mInitialized = true;
    return true;
}

void ImGuiOverlay::DrawSettingsWindow() {
    auto& store = core::SettingsStore::Instance();
    core::VanillaRTSettings s = store.Snapshot();
    const core::TelemetrySnapshot t = store.Telemetry();
    bool changed = false;

    const float scale = std::max(mAppliedScale, 1.0f);
    ImGui::SetNextWindowSize(ImVec2(560.0f * scale, 610.0f * scale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(24.0f * scale, 24.0f * scale), ImGuiCond_FirstUseEver);

    bool open = true;
    if (ImGui::Begin("VanillaRT v5.2  |  Settings & Live Telemetry  [F8]", &open, ImGuiWindowFlags_NoCollapse)) {
        // Compact live status header
        const float vramFrac = (t.vramBudgetMb > 0u)
            ? std::clamp(static_cast<float>(t.vramUsageMb) / static_cast<float>(t.vramBudgetMb), 0.0f, 1.0f)
            : 0.0f;
        ImGui::Text("FPS: %.1f (%.2f ms)  |  Internal: %ux%u -> %ux%u  |  TLAS: %u  Emit: %u",
            t.fps, t.presentMs, t.renderW, t.renderH, t.outputW, t.outputH, t.activeTlas, t.activeEmit);
        char vramLbl[96]{};
        std::snprintf(vramLbl, sizeof(vramLbl), "VRAM: %u / %u MB", t.vramUsageMb, t.vramBudgetMb);
        ImGui::ProgressBar(vramFrac, ImVec2(-1.0f, 0.0f), vramLbl);
        ImGui::Separator();

        if (ImGui::BeginTabBar("##vrt_tabs")) {
            // ---------------- PERFORMANCE ----------------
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

                const char* dlssModes[] = { "Ultra Performance", "Performance (1080p 3050)", "Balanced", "Quality", "DLAA (Native)" };
                changed |= ImGui::Combo("DLSS Upscaling Mode", &s.dlssMode, dlssModes, 5);
                changed |= ImGui::Checkbox("Enable DLSS Ray Reconstruction", &s.enableDlssRr);

                const char* rrPresets[] = { "Preset D (Fastest)", "Preset E (Balanced)", "Preset F (Transformer HQ)" };
                changed |= ImGui::Combo("DLSS-RR Preset", &s.dlssRrPreset, rrPresets, 3);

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

                ImGui::Spacing();
                if (ImGui::CollapsingHeader("Live GPU Per-Pass Timings (ms)", ImGuiTreeNodeFlags_DefaultOpen)) {
                    ImGui::Columns(2, "gpu_cols", false);
                    ImGui::Text("TLAS / BLAS:    %.2f ms", t.tlasMs);
                    ImGui::Text("Downsample+MV:  %.2f ms", t.dsMs);
                    ImGui::Text("B0 Light Grid:  %.2f ms", t.b0Ms);
                    ImGui::Text("B1 SHaRC Vis:   %.2f ms", t.b1VisMs);
                    ImGui::Text("B2 SHaRC Trace: %.2f ms", t.b2TraceMs);
                    ImGui::Text("B3 SHaRC Res:   %.2f ms", t.b3ResMs);
                    ImGui::NextColumn();
                    ImGui::Text("B4 Composite:   %.2f ms", t.b4CompMs);
                    ImGui::Text("DLSS-RR:        %.2f ms", t.dlssMs);
                    ImGui::Text("C2 Translucent: %.2f ms", t.c2TransMs);
                    ImGui::Text("D HLSL Post:    %.2f ms", t.postMs);
                    ImGui::Text("Arke Final:     %.2f ms", t.finalMs);
                    ImGui::Text("CPU Streamer:   %.2f ms", t.streamerMs);
                    ImGui::Columns(1);
                    if (ImGui::Button("Capture 300-Frame CSV Benchmark")) {
                        store.RequestBenchmark(300u);
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("-> %%TEMP%%\\vanillart_bench.csv");
                }
                ImGui::EndTabItem();
            }

            // ---------------- LIGHTING ----------------
            if (ImGui::BeginTabItem("Lighting")) {
                changed |= ImGui::SliderFloat("Sun Brightness", &s.sunBrightness, 0.25f, 2.50f, "%.2fx");
                changed |= ImGui::SliderFloat("Moon Brightness", &s.moonBrightness, 0.05f, 1.50f, "%.2fx");
                changed |= ImGui::SliderFloat("GI Bounce Strength", &s.giBounceStrength, 0.00f, 2.50f, "%.2fx");
                changed |= ImGui::Checkbox("Tinted Stained-Glass / Water Shadows", &s.tintedShadows);
                changed |= ImGui::SliderFloat("Sun Shadow Softness", &s.shadowSoftness, 0.00f, 2.50f, "%.2fx");
                changed |= ImGui::Checkbox("16x16 Bayer Lighting Crush", &s.bayerCrush);
                if (s.bayerCrush) {
                    int levels = static_cast<int>(std::round(s.bayerLevels)) + 1;
                    if (ImGui::SliderInt("Bayer Crush Levels", &levels, 3, 64)) {
                        s.bayerLevels = static_cast<float>(levels - 1);
                        changed = true;
                    }
                }
                ImGui::EndTabItem();
            }

            // ---------------- BLOCKLIGHT ----------------
            if (ImGui::BeginTabItem("Blocklight")) {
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
                ImGui::EndTabItem();
            }

            // ---------------- SKY & FOG ----------------
            if (ImGui::BeginTabItem("Sky & Fog")) {
                changed |= ImGui::SliderFloat("Sky Bit-Crush Steps (0=Off)", &s.skySteps, 0.0f, 64.0f, "%.0f");
                changed |= ImGui::SliderFloat("Sky Dither Ring Density", &s.skyDitherSize, 64.0f, 640.0f, "%.0f");
                changed |= ImGui::SliderFloat("Sunset Warmth", &s.sunsetWarmth, 0.50f, 2.00f, "%.2fx");
                changed |= ImGui::SliderFloat("Cloud Subsurface Scattering", &s.cloudSss, 0.00f, 2.00f, "%.2fx");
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
                ImGui::EndTabItem();
            }

            // ---------------- WATER & GLASS ----------------
            if (ImGui::BeginTabItem("Water & Glass")) {
                changed |= ImGui::SliderFloat("Water Clarity", &s.waterClarity, 0.25f, 2.25f, "%.2fx");
                changed |= ImGui::SliderFloat("Water Reflectivity", &s.waterReflectivity, 0.10f, 1.75f, "%.2fx");
                changed |= ImGui::SliderFloat("Glass Opacity", &s.glassOpacity, 0.20f, 1.60f, "%.2fx");
                ImGui::Separator();
                changed |= ImGui::Checkbox("Underwater FX & Caustics", &s.enableUnderwaterFx);
                if (s.enableUnderwaterFx) {
                    changed |= ImGui::SliderFloat("Underwater Fog Density", &s.underwaterFogDensity, 0.20f, 2.25f, "%.2fx");
                    changed |= ImGui::SliderFloat("Underwater Distortion", &s.underwaterDistortion, 0.00f, 2.00f, "%.2fx");
                }
                ImGui::EndTabItem();
            }

            // ---------------- POST & DEBUG ----------------
            if (ImGui::BeginTabItem("Post & Debug")) {
                changed |= ImGui::Checkbox("Post-DLSS 16x16 Texel Snap", &s.enablePostDlssSnap);
                changed |= ImGui::Checkbox("Native 1/8-Texel Normal Relief", &s.enableGeneratedNormals);
                if (s.enableGeneratedNormals) {
                    changed |= ImGui::SliderFloat("Normal Relief Strength", &s.generatedNormalMult, 0.25f, 2.50f, "%.2fx");
                }
                ImGui::Separator();
                changed |= ImGui::Checkbox("Enable Bloom", &s.enableBloom);
                if (s.enableBloom) {
                    changed |= ImGui::SliderFloat("Bloom Strength", &s.bloomStrength, 0.00f, 2.50f, "%.2fx");
                }
                changed |= ImGui::SliderFloat("Exposure", &s.exposurePct, 0.50f, 1.80f, "%.2fx");
                changed |= ImGui::SliderFloat("Saturation / Vibrance", &s.saturationPct, 0.60f, 1.50f, "%.2fx");
                changed |= ImGui::Checkbox("Top-Right Build Badge", &s.showVersionBadge);
                ImGui::Separator();
                const char* dbgViews[] = { "0: Final Graded", "1: Raw HDR (No DLSS)", "2: No Texel Snap", "3: Motion Vectors", "4: World Normals", "5: Albedo" };
                changed |= ImGui::Combo("Debug View", &s.debugView, dbgViews, 6);
                ImGui::TextDisabled("G-buffer PBR/Glowing Ore toggles stay in Arke menu until Phase 3.");
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }

        ImGui::Separator();
        if (ImGui::Button("Reset Defaults")) {
            store.ResetDefaults(true);
            changed = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Save JSON")) {
            store.Save();
        }
        ImGui::SameLine();
        if (ImGui::Button("Close (F8)")) {
            open = false;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Auto-saves to vanillart_settings.json");
    }
    ImGui::End();

    if (!open) {
        mVisible.store(false, std::memory_order_relaxed);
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

    if (!mVisible.load(std::memory_order_relaxed)) {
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
    WaitForFenceValue(f.fenceValue);

    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format        = backbuffer->GetDesc().Format;
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    mDevice->CreateRenderTargetView(backbuffer.Get(), &rtvDesc, f.rtv);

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
    DrawSettingsWindow();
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
    WaitForFenceValue(mFenceCounter);
    mLastWidth  = 0u;
    mLastHeight = 0u;
}

void ImGuiOverlay::Shutdown(bool processTerminating) noexcept {
    if (processTerminating) {
        mVisible.store(false, std::memory_order_relaxed);
        mInitialized = false;
        return;
    }
    mVisible.store(false, std::memory_order_relaxed);
    if (mHwnd != nullptr && mOrigWndProc != nullptr) {
        SetWindowLongPtrW(mHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(mOrigWndProc));
        mOrigWndProc = nullptr;
    }
    if (!mInitialized) {
        mHwnd = nullptr;
        return;
    }
    WaitForFenceValue(mFenceCounter);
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

} // namespace vanillart::overlay
