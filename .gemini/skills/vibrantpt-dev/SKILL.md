---
name: vibrantpt-dev
description: Enforces VibrantPT's architecture, C++/HLSL/GLSL ABI contract, D3D12 barriers, 16x16 texel-snapped visual identity, and milestone roadmap (M3 clouds/sky/cave GI and M4 water/tinted shadows) when modifying code or planning shaders in this Minecraft Bedrock DXR 1.1 + DLSS-RR project. Use whenever the user asks to edit mod C++, HLSL cs_6_5 RayQuery shaders, RenderDragon/Iris GLSL shaders, or verify/benchmark VibrantPT builds.
---

# VibrantPT Developer & Architect Guide

VibrantPT is a hybrid ray-traced lighting companion for **Minecraft Bedrock (`1.26.60.05`, legacy-loader `26.60.12`)** combining an **RenderDragon/Iris GLSL G-buffer shaderpack** with a **C++20 D3D12 mod**, **HLSL `cs_6_5` `RayQuery` compute lighting**, and **NVIDIA Streamline DLSS Ray Reconstruction (`sl::kFeatureDLSS_RR`)**.

## Progressive Reference Loading

Read the bundled reference files in `references/` on demand rather than guessing details:

| File | Read When |
| :--- | :--- |
| `references/architecture.md` | Orienting on the codebase map, frame pipeline (Stage A–D), M1–M2 resolved pitfalls, or build/deploy/verify commands. |
| `references/contract.md` | Touching any struct (`FrameConstants`, `InstanceMetadata`, `EmissiveLight`, `DIReservoir`), buffer channel (`colortex0..5`, `depthtex0`, `mod_dlss_*`), root parameter (`b0`, `t0..t11`, `u0..u3`), D3D12 barrier, §7 texel-snap math, or §8–§9 gates. |
| `references/milestones.md` | Checking completed exit criteria (M1 & M2) or implementing remaining deliverables for **Milestone 3** and **Milestone 4**. |
| `references/baselines.json` | Comparing new candidate `rayquery_ms`, GPU total, or `present_ms` numbers against locked `M1` / `M2` baselines. |

## Non-Negotiable Invariants

1. **Contract-First ABI Symmetry:** Never change a constant buffer offset, buffer format, channel semantic, root signature slot, or D3D12 barrier without updating `references/contract.md` / repo `CONTRACT.md` first and mirroring across:
   - C++: `mod/src/ContractABI.h`
   - HLSL: `mod/shaders/contract_abi.hlsli`
   - GLSL: `shaderpack/shaders/lib/common.glsl` & `shaders/shaders.properties`
2. **Universal 16×16 Texel-Snap Look (`CONTRACT.md` §7):** Direct sun shadows, ReSTIR DI blocklight, 1-bounce diffuse GI, and upcoming water/tinted-shadow effects must stay world-locked to the 16×16 block texel grid (`SnapToTexel`). Dynamic moving entities mark `colortex3.a = 1.0` in `gbuffers_entities.fsh` to suppress world-grid snapping and avoid swimming.
3. **Exact `../Revox` Emissive Palette:** Keep the 15-tier linear Rec.709 palette (`mod/shaders/emissive_palette.hlsli`) synchronized with C++ `LookupRevoxEmitter` (`mod/src/EmissivePalette.h`) and GLSL `block.properties` (`10011..10025`).
4. **No GLSL Shadow Pass / No GLSL Denoiser:** `shadow*` uniforms/samplers in GLSL must stay `0`. `colortex0` must remain noisy linear HDR so DLSS-RR (`colortex5`) reconstructs crisp 16×16 light edges cleanly.
5. **HLSL `cs_6_5` Performance Rules:** Avoid transcendentals (`pow`/`sqrt`/divisions where `rsqrt`/`rcp`/algebraic powers work) in per-pixel loops, never hold two live `RayQuery` objects simultaneously, keep `RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES` on shadow rays, and keep `WaveActiveAllTrue` sky early-out intact.

## Current Milestone Status & Active Work

- **Milestone 1 (Complete):** Zero-flicker/dropout stability, 9-column GPU/CPU benchmark telemetry (`present_ms` med `7.5624 ms`, `vibrantpt_stall_16ms_count = 0`).
- **Milestone 2 (Complete):** `../Revox` 15-tier palette, branchless `SnapToTexel`, analytical unit-cube solid-emitter clearance, `final.fsh` sparse auto-exposure & calibrated AgX (`present_ms` med `7.4109 ms`, `rayquery_ms = 0.6881 ms` [`-35.76%` vs M1], static `p99 = 0.026279`, `flicker = 0.27%`, `0` NaNs/dropouts).
- **Next — Milestone 3 (Clouds, Sky & Cave GI):**
  - Upgrade `mod/shaders/sky.hlsli` (`EvaluateBlockyClouds`) from a single deck (`y=[192,197]`) to **two Complementary Reimagined–style cube cloud layers** (lower cumulus deck + upper thin blocky deck) with beveled sun lighting, subtle self-shadow depth, and clean horizon fade (`shaderpack/shaders/gbuffers_clouds.fsh` currently `discard`s).
  - Upgrade sky zenith/horizon/twilight curves and synchronize `FrameConstants` (`skyZenith`, `skyHorizon`, `sunRadiance`) so missed GI/reflection rays match the sky accurately.
  - Polish 1-bounce cave GI and `RAY_MASK_CUTOUT` (`0x02`) foliage translucency while strictly maintaining the 16×16 texel grid.
- **After M3 — Milestone 4:** Universal 16×16 water grid quantization (`gbuffers_water.*` + `RayQuery` CS) plus an A/B `rayquery_ms` bake-off between DXR Mask `0x04` transmissive traversal vs analytical tinted-shadow approximation.

## Implementation & Local Verification Checklist

Whenever outputting code patches for the user, also provide the exact PowerShell build/validation commands from `references/architecture.md` §5:
1. Compile HLSL DXIL header (`dxc.exe -T cs_6_5 -E CSMain -WX -O3 -Fh mod\src\dxr\RayQueryLightingDXIL.h -Vn kRayQueryLightingDXIL mod\shaders\rayquery_lighting.hlsl`).
2. Validate all 36 GLSL passes (`glslangValidator.exe -l -S vert/-S frag`, plain + `-DIS_RENDERDRAGON=1`, verify `0` `shadow*` refs).
3. Build C++20 mod (`xmake build -P mod -v`, verify `ll_mod_load` & `ll_memory_operator_overrided` via `dumpbin /EXPORTS`).
4. Deploy DLL + shaderpack and clear `mods\renderdragon\cache\shaders\*`.
5. Run `python tools/verify_capture.py` on static/pan bursts (with HDR `.f16` & calibration log checks) and 600-frame capture-disabled benchmarks against `references/baselines.json`.
