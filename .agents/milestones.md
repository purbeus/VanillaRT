# VibrantPT Milestones & Release 1.0 Roadmap (`.agents/milestones.md`)

**Branch:** `feat/renderdragon-native` | **Target Host:** Retail Minecraft Bedrock `1.26.7003.0` (`6AFF85C6_149C6000`)
**Last Verified Build:** **w65** (2026-12-14) - Per-cmdlist `ActorGeometryCapture` + anti-stretch guard, round-trip resize target guard, exhaustive Bedrock `1.26.7003.0` 1,551-block audit & shelves/doors/grates/partial geometry, F8 perf UI readout fix, and streamer plateau fix.

## Completed Milestones
- [x] **M1-M4 (Legacy Arke 1.26.60.05):** DXR 1.1 + SHaRC GI + ReSTIR DI + DLSS-RR 15.19 ms 4K DLSS-RR Perf baseline.
- [x] **w28-w57 (Standalone Native RenderDragon 1.26.7003.0 Core):** Zero-LeviLamina DLL, 5-point splice, 0 untracked PSOs, live 3D biome/weather/ToD, 256^3 toroidal voxel-ID volume, kRad=11 streaming, resize flush recovery, F1 parity, held item shading, Khronos PBR-Neutral tonemapper, unified forward rails.
- [x] **w58a (Foundation):** Gated `vanillart-mod`, xmake HLSL -> `build/generated/dxil/`, `tools/check_abi.py`, split `D3D12ArkeHook.cpp`, `FrameSnapshot`, sharded cmd-list map, `AsyncLogger`, 24-query telemetry + live F8 graphs + `tools/plot_bench.py`.
- [x] **w59 (Phase A1):** 3-class cutout cross-quad flora shadows (26 m cutoff) + `dithertracer.hlsli` + 16x16 snapped glass reflections & Fresnel.
- [x] **w60 (Phase A2):** GPU `ActorPrepass` skinning (`ActorGeometryCapture` + `CSActorSkin`) -> per-frame dynamic entity BLAS + F8 Entity Self-Shadow toggle.
- [x] **w61 (Phase B1 Ecosystem):** `StylePackManager` + `packs/dithertracer/` & `packs/retro_amber/` drop-in Style Packs + `sdk/`.
- [x] **w62 (Phase B2):** Reclaimed `CS:Volumetrics*`/`WaterPrepass` + 4K benchmark + `mojang_pre_ms + mojang_fwd_ms ~0.34-0.46 ms`.
- [x] **w63 (Phase C Release 1.0):** Automatic Tier 2 runtime AOB, `legacy/` archival, compact Win32 `VibrantPT-Launcher.exe`.
- [x] **w64 (Stabilization Wave):** World-reload RTV/DSV preservation, resize 4-frame DLSS-RR reset, `OnCreatePipelineStateStream` InputLayout fix + `listA0`/`mPreActorDepth` hardware entity mask, copper/wood trapdoor cutout occlusion, slim bamboo stalks, flora blocklight shadows, stationary sky flicker fix, and idle streamer cooldown.
- [x] **w65 (Pre-1.0 Final Polish):** Per-cmdlist `ActorGeometryCapture` (1024 draws / 196,608 tris) + 16 m anti-stretch guard, round-trip resize dimension guard (6-frame reset), exhaustive 1,551-block `1.26.7003.0` audit (`tools/audit_blocks.py`, `docs/BLOCK_COVERAGE_AUDIT.md`) + shelves/doors/fence gates/grates/props, F8 perf UI readout & sparkline label fix, staggered streamer retries, and dead AO checkbox cleanup.
