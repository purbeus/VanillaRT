# VanillaRT Architecture & Monolithic Single-AI Workflow

VanillaRT is a DXR 1.1 (`cs_6_5` inline `RayQuery`) + NVIDIA Streamline DLSS-RR companion mod for Minecraft Bedrock (`1.26.60.05`, LeviLamina `26.60.12`) with an Arke/Iris GLSL shaderpack. Multi-agent files (`.agents/`, `AGENTS.md`) have been pruned for a direct single-model workflow.

## 1. Formatting & Response Standard
- **Four-Backtick Fence Rule:** Always wrap PowerShell scripts and multi-line code blocks in four backticks (````) and never put raw triple/quadruple backticks inside here-strings.

## 2. Codebase Map
- `CONTRACT.md` — Authoritative C++/HLSL/GLSL ABI & formatting contract (v5.2 `polish`).
- `DECOUPLING_INVESTIGATION.md` — Architectural analysis of LeviLamina & Arke dependency reduction options.
- `PERFORMANCE_OPTIMIZATION.md` — Baseline hitch-log GPU frametime profile, RTX 3050 4 GB optimization breakdown, and post-change benchmarking guide.
- `mod/src/VanillaRTMod.cpp` — LeviLamina hooks, idle-skipping time-budgeted `TickFullColumnWorldStreamer` (`0.75 ms` streaming / `1.2 ms` dirty, `cyMin <= 3`, `metaPtrs` per-subchunk cache, open metal bars, inset double chests, post-aware `CachedShapeKind::Wall`, `RAY_MASK_WATER` tinted transmission for water + stained glass + slime + honey, 6-neighbor enclosed emitter culling), `SyncDynamicEntities` (`Actor::getInterpolatedPosition(partialTick)` up to `160m` generating up to 128 `EntityMotionBox` entries + 64m shadow boxes), fast `RtlDllShutdownInProgress` Alt-F4 teardown, Revox-saturated sky palette, `EmissivePalette.h`.
- `mod/src/hook/D3D12ArkeHook.*` — D3D12/DXGI hooks, burst-start shaderpack reload reset + GPU-flushed resize, Alt-F4 Loader-Lock-safe shutdown, live `shaderpack.txt` poller (45-frame cadence including `DIRECT_LIGHT_SAMPLES`, `VOLUMETRIC_QUALITY`, `REFLECTION_QUALITY`, `SHARC_UPDATE_RATE`, `DLSS_RR_PRESET`, `ENTITY_MOTION_VECTORS`), cached Streamline optimal-resolution queries, 12-query per-pass GPU timestamp ring (`tlas_ms`, `ds_ms`, `b0_ms`, `b1_vis_ms`, `b2_trace_ms`, `b3_res_ms`, `b4_comp_ms`, `dlss_ms`, `c2_trans_ms`, `final_ms`), buffered hitch profiler (`%TEMP%\vanillart_hitch.log`, logs frames > 16.67 ms).
- `mod/src/dxr/` — `ChunkGeometryPool` (65,536 emitter pool, VRAM-budget-parameterized geometry pools, dead CPU light grid removed), `AccelerationStructureManager` (DXGI VRAM-budget-aware sizing for `<= 5 GB` vs `> 5 GB` GPUs, linear 64 KB / 128 KB BLAS free-pool buckets with 24 MB / 48 MB byte cap, 6 BLAS builds/frame, `TlasGeometryGeneration` tracking), `GBufferDownsamplePass` (distant entity pixel preservation + `EntityMotionBox` motion vector patching), `RayQueryLightingPass` (Stage B0 groupshared bitonic sort + lossless 8-pass concentric 191+63 light grid; dead `mIrradianceCacheBuffer` removed), `TexelCache` (32 MB `2^20` Stage B1-B4 + C2 translucent with per-pass GPU timestamps).
- `mod/src/dlss/StreamlineManager.*` — `sl.interposer.dll` loader for `sl::kFeatureDLSS_RR` (configurable Presets D/E/F, default Preset F Transformer, default `DLSS_MODE=0` Ultra Performance).
- `mod/shaders/` — `gbuffer_downsample.hlsl`, `emitter_sort.hlsl`, `light_tree_build.hlsl`, `texel_visibility.hlsl`, `texel_trace.hlsl`, `texel_resolve.hlsl`, `composite.hlsl`, `translucent_composite.hlsl`, `sky.hlsli`, `ray_helpers.hlsli` (including hardware-only `TraceOpaqueShadowVisibility`), `texel_key.hlsli`.
- `shaderpack/shaders/` — Arke G-buffers (`gbuffers_skybasic.fsh`, `gbuffers_terrain.vsh/.fsh`, `gbuffers_block.vsh/.fsh`, `gbuffers_entities.fsh` with `colortex3.a = 0.75` and `ENTITY_GENERATED_NORMALS = 1` default, `gbuffers_water.fsh`, `gbuffers_textured.fsh`, `lib/material.glsl`), `final.fsh` (motion-invariant unified texel snap + 1/8-texel normal relief with 4-tap analytic tangent projection, unified `BLOOM_QUALITY` Karis/dual-radius bloom with zero daytime depth fetches, neutral-shadow AgX + underwater FX), `lib/common.glsl`, `block.properties`, `shaders.properties` (upfront performance options + 7 categorized submenus), `lang/en_US.lang`.

## 3. Build, Validate & Deploy Checklist
1. Compile Downsample + B0-B4 + C2 HLSL (`gbuffer_downsample.hlsl`, `emitter_sort.hlsl`, `light_tree_build.hlsl`, `texel_visibility.hlsl`, `texel_trace.hlsl`, `texel_resolve.hlsl`, `composite.hlsl`, `translucent_composite.hlsl`) with `dxc.exe -T cs_6_5 -WX -O3`.
2. Validate all `.vsh`/`.fsh` via `glslangValidator.exe -l` (plain + `-DIS_ARKE=1`); verify zero `shadow*` refs.
3. Build DLL via `xmake build -P mod -v`; verify `ll_mod_load` and `ll_memory_operator_overrided` via `dumpbin /EXPORTS`.
4. Deploy DLL + shaderpack and clear both Arke shader cache directories.

## 4. Telemetry (RTX 4070 Super Reference & RTX 3050 4 GB Target)
- Live hitch log: `%TEMP%\vanillart_hitch.log` (or `E:\TMP\vanillart_hitch.log` when `TEMP` is redirected).
- On-demand CSV bench: write `<out.csv>|<frames>` to `%TEMP%\vanillart_trigger_bench.txt`.

## 5. Decoupling Roadmap & Breakage Reminder (`DECOUPLING_INVESTIGATION.md`)
- **Phase 1 (IMPLEMENTED):** `core/IBedrockWorldAdapter.h`, `core/IGBufferFrontend.h`, `core/SettingsStore.*` (`vanillart_settings.json`), vendored **MinHook** (`third_party/minhook/`) replacing `ll::memory::hook` in `D3D12ArkeHook`, native HLSL **`final_post.hlsl`** (`dxr/FinalPostPass.*`) replacing `final.fsh` (now a 1-tap passthrough), and the in-game **`F8` D3D12 ImGui settings & telemetry overlay** (`overlay/ImGuiOverlay.*`, `third_party/imgui/`).
- **Phase 2 & Phase 3 (ON ICE):**
  - *Phase 2:* Standalone pattern-scanned / `offsets.json` world adapter (removes LeviLamina dependency).
  - *Phase 3:* Native RenderDragon / Vibrant Visuals D3D12 G-buffer frontend (removes Arke dependency).
- **Mandatory Assistant Reminder:** If a future LeviLamina or Arke update breaks VanillaRT, proactively remind the user about the parked **Phase 2** (LeviLamina) and **Phase 3** (Arke) decoupling plan in `DECOUPLING_INVESTIGATION.md`.
