# VibrantPT / DitherTracer Architecture (`docs/ARCHITECTURE.md`)

**VibrantPT `v1.0.0` (`w85`)** is a standalone native **DXR 1.1 (`cs_6_5` inline `RayQuery`) + 2-Bounce SHaRC GI + ReSTIR DI + NVIDIA Streamline DLSS Ray Reconstruction** path-tracing engine for retail **Minecraft Bedrock `1.26.7003.0`** (PE key `6AFF85C6_149C6000`) on branch `feat/renderdragon-native` with **zero legacy-loader and zero RenderDragon dependencies**.

**DitherTracer** ships as a built-in **drop-in Style Pack** (`packs/dithertracer/`) layered post-DLSS via Style Pack ABI v1 (`sdk/vibrantpt_style_sdk.hlsli`).

---

## 1. Standalone RenderDragon 1.26.7003.0 Engine Pipeline
- **Mojang Stage A G-Buffers (`RenderChunkPrepass`, `ActorPrepass`, `ParticlePrepass`, `WaterPrepass`):**
  - `gbuf0Uint16` (`R16G16B16A16_UINT`): `.x` lo=Emissive, hi=LinearRoughness; `.yz`=RGBM voxel blocklight; `.w` lo=skylight, bits `9..11`=quantized cardinal normal.
  - `gbuf1Unorm8` (`R8G8B8A8_UNORM`): `.rgb`=albedo * biome tint; `.a`=dual metalness/subsurface.
  - `gbuf2Fp16` (`R16G16B16A16_FLOAT`): `.xy`=octahedral normal; `.zw`=screen-space motion vectors (including native per-bone entity MVs).
- **PSO Classification & Companion PSO Swaps (`RenderDragonFrontend` + `D3D12Hook`):**
  - Eagerly initializes on `LazyHookDevice` and before every `OnCreate*PipelineState` hook so even startup-cached materials are classified immediately.
  - Exact ABI-matched `D3D12_PIPELINE_STATE_STREAM_DESC` (`GetFeSubobjLayout()` covering subobjects `0..28`) & `D3D12_GRAPHICS_PIPELINE_STATE_DESC` classification.
  - Reclaims Mojang shadow cascades, sky/clouds/bloom/deferred water, `CS:Volumetrics*`, and duplicate `WaterPrepass`.
  - Swaps `VolumeScattering` & `LuminanceHistogram` final passes to Companion Neutral PSOs (`0.90f` at `0.20x` pre-exposure), and swaps `BeaconBeam` (`Opaque` / `Transparent`) to HDR Companion PSs bypassing `TileLightColor`/`FogColor` washout.
- **5-Point `ExecuteCommandLists` Splice (`RenderDragonSplice`):**
  1. **`listA1`:** Copy `opaqueDepth` + `RenderDragonUnpackPass` (`256^3` toroidal `g_VoxelBlockIdTex`, `543`-mask `CutoutAlphaAtlas`, beacon core emission, rail tagging).
  2. **`listA2`:** `CSActorSkin` dynamic entity BLAS -> chunk BLAS/TLAS -> Translucent unpack -> Stage B0 (Morton/LightTree/Grid) -> B1–B3 (SHaRC `2^20` cache) -> B4v (Volumetrics) -> B4a (`CSComposite` ReSTIR DI) -> B4b (`CSIndirectAndSpec` 1-bounce GI + reflections w/ `indoorSkyGate`) -> Stage C (DLSS-RR) -> Stage C2 (`CSTranslucent` w/ native-4K interior-sky bypass + water/rain).
  3. **`listCPre`:** Blit `mHdrTarget` -> `deferredHdr` before Mojang forward draws (`BeaconBeam`, glass, portals, particles, hand).
  4. **`listC`:** `CSGlassComposite` (glass + Band-4 copper grates) -> `CSBloomPrefilter`/`Downsample`/`Upsample` + `CSFinalPost` (max-channel `beaconW`, `R11G11B10_FLOAT` Blue `qEps`, post-DLSS DitherTracer 16x16 snap & Bayer crush or Pure VibrantPT smooth output, tonemapper).
  5. **`listB`:** Blit LDR -> `preHudLdr`; `ImGuiOverlay` (`F8`) draws onto swapchain backbuffer on Present.

---

## 2. Repository & Runtime Layout
- **`mod/src/hook/`:** `D3D12Hook.cpp`, `D3D12Runtime.{h,cpp}`, `RenderDragonSplice.{h,cpp}`, `RenderDragonFrontend.{h,cpp}`, `ResourceStateTracker.{h,cpp}`, `RenderDragonDumper.{h,cpp}`.
- **`mod/src/dxr/`:** `RayQueryLightingPass`, `AccelerationStructureManager`, `ChunkGeometryPool`, `TexelCache`, `FinalPostPass`, `ActorGeometryCapture`, `CutoutAlphaAtlas`, `RenderDragonUnpackPass`, `EmissivePalette.h`.
- **`mod/src/standalone/`:** `StandaloneEntry.cpp`, `BedrockOffsets.{h,cpp}` (`offsets.json` + Tier-2 AOB -> `logs/offsets_cache.json` + graceful fallback), `StandaloneWorldAdapter.cpp`, `StandaloneChunkStreamer.cpp` (`kRad=11`, `sy=-4..-1` near-player bedrock-floor streaming, `543` masks, post-reset deferred near retry).
- **`mod/src/core/` & `style/` & `overlay/`:** `SettingsStore`, `ShippingDefaults.inl`, `FrameTelemetry` (24-query GPU timer ring), `AsyncLogger` (`build\standalone\logs\`), `StylePackManager`, `ImGuiOverlay`.
- **`mod/shaders/` (`30` DXIL shaders):** `26 cs_6_5` compute passes, `hdr_blit.hlsl` (`vs_6_0`/`ps_6_0`), `beacon_beam_{opaque,transparent}_ps.hlsl` (`ps_6_3`).
- **`tools/`:** `VibrantPTLauncher.cpp` (`VibrantPT-Launcher.exe`), `BedrockInjector.cpp`, `check_abi.py`, `port_bedrock_offsets.py`, `plot_bench.py`, `audit_blocks.py`.
- **`packs/` & `sdk/`:** `packs/dithertracer/`, `packs/retro_amber/`, `sdk/vibrantpt_style_sdk.hlsli`.
- **`docs/`:** [AUDIT_v1.0.0.md](AUDIT_v1.0.0.md), [CONTRACT.md](CONTRACT.md), [ARCHITECTURE.md](ARCHITECTURE.md), [BLOCK_COVERAGE_AUDIT.md](BLOCK_COVERAGE_AUDIT.md), [STYLE_PACK_SDK.md](STYLE_PACK_SDK.md), [WORKFLOW.md](WORKFLOW.md).
- **`legacy/`:** Archived RenderDragon / legacy-loader `1.26.60.05` integration (gated behind `--with_legacy=y`).
