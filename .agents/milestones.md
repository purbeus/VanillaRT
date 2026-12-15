# VibrantPT Milestones & Release `v1.0.0` Roadmap (`.agents/milestones.md`)

**Branch:** `feat/renderdragon-native` | **Target Host:** Retail Minecraft Bedrock `1.26.7003.0` (`6AFF85C6_149C6000`)
**Current Wave:** **`w84` (`v1.0.0` Release Candidate)** — Pending final live check before `git tag v1.0.0`.

## Completed Milestones
- [x] **M1-M4 (Legacy Arke 1.26.60.05):** DXR 1.1 + SHaRC GI + ReSTIR DI + DLSS-RR `15.19 ms` 4K DLSS-RR Perf baseline.
- [x] **w28-w57 (Standalone Native RenderDragon 1.26.7003.0 Core):** Zero-LeviLamina DLL, 5-point splice, 0 untracked PSOs, live 3D biome/weather/ToD, `256^3` toroidal voxel-ID volume, `kRad=11` streaming, resize flush recovery, F1 parity, held item shading, Khronos PBR-Neutral tonemapper, unified forward rails.
- [x] **w58a-w65 (Foundation -> Phase C RC):** Gated `vanillart-mod`, xmake DXIL codegen, `tools/check_abi.py`, GPU `ActorPrepass` entity shadows (`CSActorSkin`), 3-class cutout cross-quad flora shadows, `StylePackManager` (`packs/dithertracer/`, `packs/retro_amber/`), `WaterPrepass`/`CS:Volumetrics*` reclamation, runtime AOB, `VibrantPT-Launcher.exe`, 1,551-block `1.26.7003.0` audit.
- [x] **w66-w76 (`CutoutAlphaAtlas` & Stability):** `543`-mask 16x16 WIC `CutoutAlphaAtlas`, Band-4 copper grates, atomic `[WORLD_RESET]`, balanced `F8` `ShowCursor`, `Unlock VSync`, GPU tuning (`13.32 ms` VPT / `13.92 ms` GPU total, `5.21 ms` DLSS-RR floor in `w76`).
- [x] **w79-w81 (Companion Neutral PSOs, Exposure & Native MVs):** Deterministic Companion Neutral `VolumeScattering` & `LuminanceHistogram` PSOs (`CSNeutralExposure = 0.90`, `0.20x` forward calibration), secondary GI firefly clamp, motion-adaptive Half-Rate GI (`halfRateGi = false` shipping default), native `gbuf2.zw` entity MVs + `NotifyEntityMotionConsumed()`.
- [x] **w82 / `03c3f68` / `d7961b9` (Post-DLSS Texel Snap & World Polish):** Continuous pre-DLSS inputs + restored post-DLSS 16x16 texel snapping & `ApplyStageDBayerCrush`, Ender Chest `ActorPrepass` glow & solid-cube emitter clearance, fence gate `cardinal_direction` alignment, torch/lantern BLAS self-shadowing.
- [x] **w83 (`03d7420` — Native 4K Analytical Sky & Beacon Forensics):** Native 4K interior-sky `EvaluateSkyEx` + smooth sky volumetrics bypass in `translucent_composite.hlsl`, `volumetrics.hlsl` high-elevation damping, `final_post.hlsl` `R11G11B10_FLOAT` 5-bit Blue `qEps` (`0.035`), forensic `BeaconBeam.material.bin` (`Opaque`/`Transparent`) companion PSO integration & beacon block core/glass fixes.
- [x] **w84 (Final `v1.0.0` Wrap-Up):**
  - Fixed `CD3DX12_PIPELINE_STATE_STREAM_SUBOBJECT` alignment (`GetFeSubobjLayout` + `DEPTH_STENCIL2`/`RASTERIZER1`/`RASTERIZER2`) in `RenderDragonFrontend.cpp` so graphics streams reliably classify `BeaconBeam` PSOs and log `[RD_BEACON_PSO]`.
  - Updated `beacon_beam_opaque_ps.hlsl` & `beacon_beam_transparent_ps.hlsl` (removed `COLOR1` tile-light & `COLOR2` fog attenuation; peak-normalized vivid HDR) and smooth max-channel `beaconW` (`1.85..3.20`) in `final_post.hlsl`.
  - Guarded indoor specular reflection sky bleed (`indoorSkyGate` for `skyVis < 0.20`) in `indirect_spec.hlsl` + near-camera post-reset empty-subchunk deferred retry in `StandaloneChunkStreamer.cpp`.
  - Completed 6-pillar pre-`v1.0.0` audit ([docs/AUDIT_v1.0.0.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/AUDIT_v1.0.0.md)) and synced all project docs + Desktop shortcut.
