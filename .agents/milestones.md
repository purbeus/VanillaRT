# VibrantPT Milestones & Release 1.0 Roadmap (`.agents/milestones.md`)

**Branch:** `feat/renderdragon-native` | **Target Host:** Retail Minecraft Bedrock `1.26.7003.0` (`6AFF85C6_149C6000`)
**Last Verified Build:** **w57** (2026-12-13) - Delayed MRT resize flicker fixed, F1 + day/night/indoor/outdoor forward rails fixed, Khronos PBR-Neutral tonemapper, native-MERS 5-tier model, 89 actor shadow draws skipped.

## Completed Milestones
- [x] **M1-M4 (Legacy Arke 1.26.60.05):** DXR 1.1 + SHaRC GI + ReSTIR DI + DLSS-RR 15.19 ms 4K DLSS-RR Perf baseline.
- [x] **w28-w57 (Standalone Native RenderDragon 1.26.7003.0 Core):** Zero-LeviLamina DLL, 5-point splice, 0 untracked PSOs, live 3D biome/weather/ToD, 256^3 toroidal voxel-ID volume, kRad=11 streaming, resize flush recovery, F1 parity, held item shading, Khronos PBR-Neutral tonemapper, unified forward rails.

## Active Release 1.0 Waves (See `docs/MASTER_EXECUTION_PLAN_W58_TO_1_0.md`)
- [ ] **w58a (Foundation):** Gate `vanillart-mod` (`--with-legacy=y`), xmake HLSL -> `build/generated/dxil/`, `tools/check_abi.py`, split `D3D12ArkeHook.cpp`, `FrameSnapshot`, sharded cmd-list map, `AsyncLogger`, 24-query telemetry + live F8 graphs + `tools/plot_bench.py`.
- [ ] **w59 (Phase A1 [P1]):** 3-class cutout cross-quad flora shadows (26 m cutoff) + `dithertracer.hlsli` + 16x16 snapped glass reflections & Fresnel.
- [ ] **w60 (Phase A2 [P0]):** GPU `ActorPrepass` skinning (`ActorGeometryCapture` + `CSActorSkin`) -> per-frame dynamic entity BLAS + F8 Entity Self-Shadow toggle.
- [ ] **w61 (Phase B1 Ecosystem):** `StylePackManager` + `packs/dithertracer/` built-in drop-in Style Pack + creator SDK.
- [ ] **w62 (Phase B2 [P2]):** Strip VV-locked Smooth Lighting vertex AO + reclaim `CS:Volumetrics*`/`WaterPrepass` + 4K benchmark beating 15.19 ms.
- [ ] **w63 (Phase C Release 1.0):** Automatic Tier 2 runtime AOB, `legacy/` archival, final docs sync, compact Win32 `VibrantPT-Launcher.exe`.
