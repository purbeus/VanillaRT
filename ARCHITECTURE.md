# VanillaRT Architecture & Monolithic Single-AI Workflow

VanillaRT is a DXR 1.1 (`cs_6_5` inline `RayQuery`) + NVIDIA Streamline DLSS-RR companion mod for Minecraft Bedrock (`1.26.60.05`, LeviLamina `26.60.12`) with an Arke/Iris GLSL shaderpack. Multi-agent files (`.agents/`, `AGENTS.md`) have been pruned for a direct single-model workflow.

## 1. Formatting & Response Standard
- **Four-Backtick Fence Rule:** Always wrap PowerShell scripts and multi-line code blocks in four backticks (````) and never put raw triple/quadruple backticks inside here-strings.

## Orchestrator-Relay-Executor Workflow

- **Role Split:**
  - **Orchestrator (Remote AI):** Designs architecture, ABI changes, optimization waves, and low-ambiguity batched Work Orders (`WO-XXX`). Never edits local files directly.
  - **Relay (User):** Pastes Work Orders to the Executor, runs in-game verification/benchmarks once per Work Order, and pastes the Executor's Completion Packet + logs back to the Orchestrator.
  - **Executor (Local Agent):** Has full filesystem/shell access. Executes all tasks in a Work Order autonomously, resolves trivial local details (line numbers, headers, symbol spelling), runs the full offline build/compile/export/deploy gate **once per Work Order**, and returns a single **Completion Packet**.
- **Latency Rules:**
  - Batch documentation, bug fixes, and feature tasks into a single Work Order whenever they share a build.
  - Every Work Order includes a **Lookahead Prefetch** list of exact file/function slices needed for the *next* Work Order (`WO-(N+1)`), appended to the Completion Packet to eliminate read-only probe round-trips.
  - Only pause/escalate if a task would break a `CONTRACT.md` hard invariant or fails compilation after 2 local fix attempts.

## 2. Codebase Map
- `CONTRACT.md` — Authoritative C++/HLSL/GLSL ABI & formatting contract (`polish` v5.2–v5.3).
- `OPTIMIZATION_RESEARCH_HANDOFF.md` — **Start here for optimization research:** RTX 3050 Laptop 4 GB @ 1080p 60 FPS gap analysis, 3-point GPU scaling data, P0–P2 ranked research backlog, and copy-paste build/benchmark playbook.
- `PERFORMANCE_OPTIMIZATION.md` — Measured `v5.1 -> v5.2 -> v5.3` per-pass GPU frametimes, Phase 1 reliability/stability/performance evaluation, and 300-frame benchmark data.
- `DECOUPLING_INVESTIGATION.md` — Architectural analysis of LeviLamina & Arke dependency reduction options (Phase 1 implemented; Phase 2 & 3 on ice).
- `mod/src/VanillaRTMod.cpp` — LeviLamina hooks, idle-skipping time-budgeted `TickFullColumnWorldStreamer`, Bedrock `StairBlock::addAABBs` + flat-decal cutout detection, `SyncDynamicEntities` (`LevelRendererCameraRenderHook` 1:1 per-frame sync for `EntityMotionBox` + shadow boxes), eye-medium `water`/`lava` detection for native post-processing, fast `RtlDllShutdownInProgress` Alt-F4 teardown, Revox-saturated sky palette, `EmissivePalette.h`.
- `mod/src/core/` — `IBedrockWorldAdapter.h`, `IGBufferFrontend.h`, `SettingsStore.*` (live `vanillart_settings.json` persistence with one-time `shaderpack.txt` migration).
- `mod/src/overlay/` — `ImGuiOverlay.*` (vendored Dear ImGui `v1.91.8` in-game `F8` D3D12 settings & telemetry overlay, lazy DX12 init, transient backbuffer acquisition, `WM_INPUT` mouse capture).
- `mod/src/hook/D3D12ArkeHook.*` — Standalone vendored **MinHook** (`third_party/minhook/`) D3D12/DXGI hooks (zero `ll::memory::hook` dependency), GPU-flushed resize (`OnBeforeResize`), Alt-F4 Loader-Lock-safe shutdown, 13-query per-pass GPU timestamp ring (`tlas_ms`, `ds_ms`, `b0_ms`, `b1_vis_ms`, `b2_trace_ms`, `b3_res_ms`, `b4_comp_ms`, `dlss_ms`, `c2_trans_ms`, `post_ms`, `final_ms`), buffered hitch profiler (`%TEMP%\vanillart_hitch.log`) and 300-frame CSV benchmark trigger.
- `mod/src/dxr/` — `ChunkGeometryPool` (65,536 emitter pool, VRAM-budget-parameterized geometry pools), `AccelerationStructureManager` (DXGI VRAM-budget-aware sizing for `<= 5 GB` vs `> 5 GB` GPUs, linear 64 KB / 128 KB BLAS free-pool buckets with 24 MB / 48 MB byte cap), `GBufferDownsamplePass` (distant entity pixel preservation + `EntityMotionBox` motion vector patching), `RayQueryLightingPass` (Stage B0 groupshared bitonic sort + lossless 32 MB concentric 191+63 light grid), `TexelCache` (32 MB `2^20` Stage B1–B4 + C2 translucent), `FinalPostPass` (Stage D native HLSL `CSFinalPost` replacing `final.fsh`).
- `mod/src/dlss/StreamlineManager.*` — `sl.interposer.dll` loader for `sl::kFeatureDLSS_RR` (configurable Presets D/E/F, default Preset F Transformer, default `DLSS_MODE=0` Ultra Performance).
- `mod/shaders/` — `gbuffer_downsample.hlsl`, `emitter_sort.hlsl`, `light_tree_build.hlsl`, `texel_visibility.hlsl`, `texel_trace.hlsl`, `texel_resolve.hlsl`, `composite.hlsl`, `translucent_composite.hlsl`, `final_post.hlsl`, `sky.hlsli`, `ray_helpers.hlsli` (`TraceOpaqueShadowVisibility` + 3-tier procedural cutout alpha), `texel_key.hlsli`.
- `shaderpack/shaders/` — Arke G-buffers (`gbuffers_skybasic.fsh`, `gbuffers_terrain.vsh/.fsh`, `gbuffers_block.vsh/.fsh`, `gbuffers_entities.fsh`, `gbuffers_water.fsh`, `gbuffers_textured.fsh`, `lib/material.glsl`), 1-tap passthrough `final.fsh`, `lib/common.glsl`, `block.properties`, `shaders.properties`, `lang/en_US.lang`.

## 3. Build, Validate & Deploy Checklist
1. Compile changed HLSL (`gbuffer_downsample.hlsl`, `emitter_sort.hlsl`, `light_tree_build.hlsl`, `texel_visibility.hlsl`, `texel_trace.hlsl`, `texel_resolve.hlsl`, `composite.hlsl`, `translucent_composite.hlsl`, `final_post.hlsl`) with `dxc.exe -T cs_6_5 -WX -O3`.
2. Validate all `.vsh`/`.fsh` via `glslangValidator.exe -l` (plain + `-DIS_ARKE=1`); verify zero `shadow*` refs.
3. Build DLL via `xmake build -P mod -v`; verify `ll_mod_load` and `ll_memory_operator_overrided` via `dumpbin /EXPORTS`.
4. Deploy DLL + shaderpack and clear both Arke shader cache directories if GLSL changed.

## 4. Telemetry (RTX 4070 Super Reference & RTX 3050 4 GB Target)
- Live hitch log: `%TEMP%\vanillart_hitch.log` (or `E:\TMP\vanillart_hitch.log` when `TEMP` is redirected).
- On-demand CSV bench: write `<out.csv>|<frames>` to `%TEMP%\vanillart_trigger_bench.txt`.

## 5. Decoupling Roadmap & Breakage Reminder (`DECOUPLING_INVESTIGATION.md`)
- **Phase 1 (IMPLEMENTED):** `core/IBedrockWorldAdapter.h`, `core/IGBufferFrontend.h`, `core/SettingsStore.*` (`vanillart_settings.json`), vendored **MinHook** (`third_party/minhook/`) replacing `ll::memory::hook` in `D3D12ArkeHook`, native HLSL **`final_post.hlsl`** (`dxr/FinalPostPass.*`) replacing `final.fsh` (now a 1-tap passthrough), and the in-game **`F8` D3D12 ImGui settings & telemetry overlay** (`overlay/ImGuiOverlay.*`, `third_party/imgui/`).
- **Phase 2 & Phase 3 (ON ICE):**
  - *Phase 2:* Standalone pattern-scanned / `offsets.json` world adapter (removes LeviLamina dependency).
  - *Phase 3:* Native RenderDragon / Vibrant Visuals D3D12 G-buffer frontend (removes Arke dependency).
- **Mandatory Assistant Reminder:** If a future LeviLamina or Arke update breaks VanillaRT, proactively remind the user about the parked **Phase 2** (LeviLamina) and **Phase 3** (Arke) decoupling plan in `DECOUPLING_INVESTIGATION.md`.
