# VibrantPT / DitherTracer Architecture (`docs/ARCHITECTURE.md`)

**VibrantPT** is a standalone native **DXR 1.1 (`cs_6_5` inline `RayQuery`) + 2-Bounce SHaRC GI + ReSTIR DI + NVIDIA Streamline DLSS Ray Reconstruction** path-tracing engine for retail **Minecraft Bedrock `1.26.7101.0`** (PE key `6B1C57C1_149EE000`) on branch `refactor/vibrantpt-interop`, built with `clang-cl` C++20 (`/MD`, `/EHa`, release `.pdb`s; requires **Microsoft Visual C++ 2015–2022 x64 Redistributable**) and injected at deterministic priority **`10`** (`5: BedrockInjector.dll -> 10: VibrantPT.dll -> 20: BedrockLOD.dll`).

**DitherTracer** ships as a built-in **drop-in Style Pack** (`packs/dithertracer/`) layered post-DLSS via Style Pack ABI v1 (`sdk/vibrantpt_style_sdk.hlsli`).

---

## 1. Standalone RenderDragon `1.26.7101.0` Engine Pipeline
- **Mojang Stage A G-Buffers (`RenderChunkPrepass`, `ActorPrepass`, `ParticlePrepass`, `WaterPrepass`):**
  - `gbuf0Uint16` (`R16G16B16A16_UINT`): `.x` lo=Emissive, hi=LinearRoughness; `.yz`=RGBM voxel blocklight; `.w` lo=skylight, bits `9..11`=quantized cardinal normal.
  - `gbuf1Unorm8` (`R8G8B8A8_UNORM`): `.rgb`=albedo * biome tint; `.a`=dual metalness/subsurface.
  - `gbuf2Fp16` (`R16G16B16A16_FLOAT`): `.xy`=octahedral normal; `.zw`=screen-space motion vectors (including native per-bone entity MVs).
- **PSO Classification & Companion PSO Swaps (`RenderDragonFrontend` + `D3D12Hook`):**
  - Eagerly initializes on `LazyHookDevice` and before every `OnCreate*PipelineState` hook so startup-cached materials are classified immediately.
  - Exact ABI-matched `D3D12_PIPELINE_STATE_STREAM_DESC` & `D3D12_GRAPHICS_PIPELINE_STATE_DESC` classification.
  - Reclaims Mojang shadow cascades, sky/clouds/bloom/deferred water, `CS:Volumetrics*`, and duplicate `WaterPrepass`.
  - Swaps `VolumeScattering` & `LuminanceHistogram` final passes to Companion Neutral PSOs (`rd_neutral_volume.hlsl`, `rd_neutral_exposure.hlsl`), tags selection outlines (`rd_selection_outline_ps.hlsl`), and keeps forward `BeaconBeam.material.bin` intact for post-LOD HDR preservation.
- **5-Point `ExecuteCommandLists` Splice (`RenderDragonSplice`):**
  1. **`listA1`:** Copy `opaqueDepth` + `RenderDragonUnpackPass` (`256^3` toroidal `g_VoxelBlockIdTex`, `543`-mask `CutoutAlphaAtlas`, full-skylight flag in `c3.a`, beacon core emission, rail tagging).
  2. **`listA2`:** `CSActorSkin` dynamic entity BLAS -> chunk BLAS/TLAS (8-slot compaction ring, bounded per-frame BLAS destroy drain) -> Translucent unpack -> Stage B0 (Nearest-16,384 emitter selection, dynamic power-of-2 Morton/Bitonic/LightTree/Grid) -> B1–B3 (SHaRC `2^20` cache) -> B4v (Volumetrics) -> B4a (`CSComposite` ReSTIR DI + upward DXR roof-ray indoor rain gating) -> B4b (`CSIndirectAndSpec` 1-bounce GI + reflections w/ `indoorSkyGate`) -> Stage C (DLSS-RR) -> Stage C2 (`CSTranslucent` w/ native-4K interior-sky bypass + race-free water/rain).
  3. **`listCPre`:** Snapshot selection outline + blit `mHdrTarget` -> `deferredHdr` before Mojang forward draws (`BeaconBeam`, glass, portals, particles, hand).
  4. **`listC`:** `CSGlassComposite` (bounded-step glass + Band-4 copper grates) -> `BedrockLOD` interop pass (`RecordLodPasses`) -> `CSBloomPrefilter`/`Downsample`/`Upsample` + `CSFinalPost` + `post_aa.hlsl` (post-LOD `BeaconBeam` HDR core preservation, night-sky Bayer fade, post-DLSS DitherTracer 16x16 snap or Pure VibrantPT smooth output, tonemapper).
  5. **`listB`:** Blit LDR -> `preHudLdr`; `ImGuiOverlay` (`F8` / `F9`) draws onto swapchain backbuffer on Present under `mImGuiMutex`.

---

## 2. Repository & Runtime Layout
- **`mod/src/hook/`:** `D3D12Hook.cpp`, `D3D12Runtime.{h,cpp}`, `RenderDragonSplice.{h,cpp}`, `RenderDragonFrontend.{h,cpp}`, `ResourceStateTracker.{h,cpp}`, `RenderDragonDumper.{h,cpp}` (polling opt-in via `VIBRANTPT_ENABLE_RD_DUMP_POLL=1`).
- **`mod/src/dxr/`:** `RayQueryLightingPass`, `AccelerationStructureManager`, `ChunkGeometryPool`, `TexelCache`, `FinalPostPass`, `ActorGeometryCapture`, `CutoutAlphaAtlas`, `RenderDragonUnpackPass`, `EmissivePalette.h`.
- **`mod/src/interop/`:** `InteropHost.{h,cpp}`, byte-identical `BedrockHostApiV1.h` (3 repos) & `BedrockModInteropV1.h` (2 repos).
- **`mod/src/standalone/`:** `StandaloneEntry.cpp`, `BedrockOffsets.{h,cpp}` (`offsets.json` + PE `.text`-validated Tier-2 AOB -> `logs/offsets_cache.json`), `StandaloneWorldAdapter.cpp`, `StandaloneChunkStreamer.cpp` (`kRad=11`, `sy=-4..-1`, `543` masks, throttled live `BedrockLodLiveChunkV1` RAM capture).
- **`mod/src/core/` & `style/` & `overlay/`:** `SettingsStore` (atomic JSON saves), `ShippingDefaults.inl`, `FrameTelemetry` (24-query GPU timer ring), `AsyncLogger` (`std::deque` ring + wide Win32 handles), `StylePackManager`, `ImGuiOverlay`.
- **`mod/shaders/` (`20` HLSL sources):** Compute passes (`cs_6_5`, including `post_aa.hlsl`), `hdr_blit.hlsl` (`vs_6_0`/`ps_6_0`), `rd_selection_outline_ps.hlsl`, `rd_neutral_{exposure,volume}.hlsl`.
- **`tools/`:** `check_abi.py` (safe `ast.parse` evaluator), `port_bedrock_offsets.py`, `plot_bench.py`, `audit_blocks.py`. (Injection & GUI launching are owned by `BedrockInjector/BedrockLauncher.exe` + `BedrockInjector.exe`.)
- **`packs/` & `sdk/`:** `packs/dithertracer/`, `packs/retro_amber/`, `sdk/vibrantpt_style_sdk.hlsli`.
- **`docs/`:** [AUDIT_v1.0.0.md](AUDIT_v1.0.0.md), [CONTRACT.md](CONTRACT.md), [ARCHITECTURE.md](ARCHITECTURE.md), [BLOCK_COVERAGE_AUDIT.md](BLOCK_COVERAGE_AUDIT.md), [STYLE_PACK_SDK.md](STYLE_PACK_SDK.md), [WORKFLOW.md](WORKFLOW.md).
