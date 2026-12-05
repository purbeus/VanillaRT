# VanillaRT Architecture & Monolithic Single-AI Workflow

VanillaRT is a DXR 1.1 (`cs_6_5` inline `RayQuery`) + NVIDIA Streamline DLSS-RR companion mod for Minecraft Bedrock (`1.26.60.05`, LeviLamina `26.60.12`) with an Arke/Iris GLSL shaderpack. Multi-agent files (`.agents/`, `AGENTS.md`) have been pruned for a direct single-model workflow.

## 1. Formatting & Response Standard
- **Four-Backtick Fence Rule:** Always wrap PowerShell scripts and multi-line code blocks in four backticks (````) and never put raw triple/quadruple backticks inside here-strings.

## 2. Codebase Map
- `CONTRACT.md` — Authoritative C++/HLSL/GLSL ABI & formatting contract.
- `mod/src/VanillaRTMod.cpp` — LeviLamina hooks, time-budgeted `TickFullColumnWorldStreamer` (1.5 ms streaming / 2.0 ms dirty), block/entity sync, `EmissivePalette.h`.
- `mod/src/hook/D3D12ArkeHook.*` — D3D12/DXGI hooks, live `shaderpack.txt` poller (39 options), GPU timestamps, embedded hitch profiler (`%TEMP%\vanillart_hitch.log`, logs frames > 16.67 ms).
- `mod/src/dxr/` — `ChunkGeometryPool`, `AccelerationStructureManager` (4 BLAS builds + 4 retirements/frame), `RayQueryLightingPass` (Stage B0), `TexelCache` (Stage B1-B4).
- `mod/src/dlss/StreamlineManager.*` — `sl.interposer.dll` loader for `sl::kFeatureDLSS_RR` (Preset F Transformer).
- `mod/shaders/` — `texel_visibility.hlsl`, `texel_trace.hlsl`, `texel_resolve.hlsl`, `composite.hlsl`, `sky.hlsli`, `ray_helpers.hlsli`, `texel_key.hlsli`.
- `shaderpack/shaders/` — Arke G-buffers, `final.fsh` (underwater FX + bloom + AgX), `lib/common.glsl`, `shaders.properties`, `lang/en_US.lang`.

## 3. Build, Validate & Deploy Checklist
1. Compile B1-B4 HLSL with `dxc.exe -T cs_6_5 -WX -O3`.
2. Validate all `.vsh`/`.fsh` via `glslangValidator.exe -l` (plain + `-DIS_ARKE=1`); verify zero `shadow*` refs.
3. Build DLL via `xmake build -P mod -v`; verify `ll_mod_load` and `ll_memory_operator_overrided` via `dumpbin /EXPORTS`.
4. Deploy DLL + shaderpack and clear both Arke shader cache directories.

## 4. Telemetry (RTX 4070 Super Reference)
- Live hitch log: `%TEMP%\vanillart_hitch.log`.
- On-demand CSV bench: write `<out.csv>|<frames>` to `%TEMP%\vanillart_trigger_bench.txt`.