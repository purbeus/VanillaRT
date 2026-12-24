# VibrantPT / DitherTracer `v1.0.0` Pre-Release Code Audit (`docs/AUDIT_v1.0.0.md`)

**Date:** 2026-12-15 | **Wave:** `w86` (`v1.0.0` Release Candidate) | **Target:** Retail Minecraft Bedrock `1.26.7003.0` (`6AFF85C6_149C6000`) | **Branch:** `feat/renderdragon-native`

---

## Executive Summary & Sign-Off Table

| ID | Pillar | Severity | Status | Summary |
|----|--------|----------|--------|---------|
| A-01 | D3D12 Pipeline Stream Parsing | **P0** | **FIXED (`w84`->`w85`)** | `w84` fixed `GetFeSubobjLayout()` (`offsetof(StreamSubobjProbe, inner)` + `DEPTH_STENCIL2`/`RASTERIZER1`/`RASTERIZER2`); `w85` added eager `InitializeOnce()` in `LazyHookDevice` & all `OnCreate*PipelineState` entry points so startup-cached PSOs are never missed before `CreateCommittedResource`. |
| A-02 | Beacon Beams (`Y=-58..320`, Color, Rain) | **P0** | **Pending Live Verification (`w86`)** | `w85` logs/disassembly proved `BeaconBeam.material.bin` is unused in Vibrant Visuals `1.26.7003.0` (0 `"BeaconBeam"` refs in `Minecraft.Windows.exe`, 0 `[RD_BEACON_PSO]` hits); `"beacon_beam"` draws into `gbuf` with `Emissive=0` in `beacon_beam_mers.tga`. `light_tree_build.hlsl` clamped `r = min(l.radius, 20.0)` and 3D `d2`, dropping `Top4Grid` beam entries ~20 blocks above the beacon block, while `composite.hlsl` rejected `albPeak <= 0.28` stained glass & mixed cyan `emitTint`, and `final_post.hlsl` dimmed saturated/`isActorFwd` beams. `w86` extends `Top4Grid` `isBeaconSrc` columns to `Y=320` (including below-`gMin.y` buried `Y=-58` beacons), emits peak-normalized stained-glass radiance (`5.2 * beamAttn`), and preserves HDR beams in `final_post.hlsl`. |
| A-03 | Indoor Specular Sky Bleed & Load Gaps | **P0** | **VERIFIED (`w84`)** | Confirmed fixed in live Storage Hall testing (`indoorSkyGate` on `skyVis < 0.20` in `indirect_spec.hlsl` + near-camera post-reset retry in `StandaloneChunkStreamer.cpp`). |
| A-04 | Shipping Defaults & Log Routing | Pass | Verified | `halfRateGi=false`, `unlockVsync=false`, `preDlssShadowSnap=false`, `debugView=0`, logs routed via `LogDir.h` strictly to `build\standalone\logs\`. |
| A-05 | 30-Shader HLSL Wave & RayQuery Audit | P2 | Acceptable | All 30 shaders compile clean (`-WX -O3`); wave ops uniform/safe. In `glass_composite.hlsl`, `grQ` executes only after `q` finishes (`CommittedStatus()`); tighter block scoping is optional post-1.0 cleanup. |
| A-06 | RenderDragonDumper Stream Helper | P2 | Acceptable | Offline F-key dumper `SubobjPayloadSize` (`RenderDragonDumper.cpp`) uses `+8` offset (inactive in normal play; deferred post-1.0). |
| A-07 | Standalone Binary & ABI Cleanliness | Pass | Verified | `check_abi.py` (`33` bitflags, `5` structs), `port_bedrock_offsets.py --verify-actor-prepass`, zero `third-party-loader.dll` / `third-party-runtime.dll` imports. |
| A-08 | Block-Classifier Substring Collisions | **P0** | **FIXED (`w85`)** | Fixed bare substring matches in `StandaloneChunkStreamer.cpp` & `tools/audit_blocks.py`: `bedrock` (`1` solid), `invisible_bedrock` (`0`), `underwater_tnt` (`1` solid), `underwater_torch` (`4` torch), `bamboo_shelf` (`4` shelf), `cave_vines_head_with_berries` (`2`). |
| A-09 | `R11G11B10_FLOAT` Forward Diff Heuristic | P2 | Post-1.0 Debt | `CSFinalPost` uses `qEps` (`0.035` Blue) forward-diff against Mojang `R11G11B10_FLOAT` `deferredHdr`; planned replacement with a dedicated `RGBA16F` forward/stencil mask in v1.1. |
| A-10 | Lit Copper Bulbs (All 8 Variants) | **P0** | **Pending Live Verification (`w86`)** | `StandaloneChunkStreamer.cpp` decodes `"lit"` block-state bit on all 8 waxed/unwaxed copper bulb variants (`isKnownEmitter` + `EMITTER_FLAG_SOLID_CUBE` when `lit=1`, `30u` metal when unlit, `54u`/`55u` when lit), `EmissivePalette.h` scales 4 oxidation tiers (`18.0/14.0/10.5/7.5`), and `gbuffer_rd_unpack.hlsl` lights the `[0.28..0.72]` center bulb window (`14u`/`11u`) while keeping metal/patina frames non-emissive. |

**Audit Decision:** **APPROVED for `w86` live verification prior to `v1.0.0` tag.**

---

## Pillar 1: Shipping Defaults & Logging Discipline
- **Inspected:** [ShippingDefaults.inl](../mod/src/core/ShippingDefaults.inl), [SettingsStore.h](../mod/src/core/SettingsStore.h), [LogDir.h](../mod/src/core/LogDir.h)
- **Default Configuration Verified:**
  - `enableDlssRr = true`, `dlssMode = 1` (Performance), `dlssRrPreset = 1`
  - `halfRateGi = false`, `unlockVsync = false`, `preDlssShadowSnap = false`, `debugView = 0`
  - `enablePostDlssSnap = true`, `enableGeneratedNormals = true`, `generatedNormalMult = 0.9000f`, `exposurePct = 1.0500f`, `saturationPct = 1.1500f`
  - `entityMotionVectors = true`, `gpuActorShadows = true`, `entitySelfShadow = true`, `skipNativeShadows = true`, `skipNativeVolumetrics = true`, `skipDuplicateWaterPrepass = true`
- **Log Directory Routing:** `GetLogDirW`/`GetLogDirA` resolves `<modDir>\logs\` (e.g., `build\standalone\logs\`) with `VIBRANTPT_LOG_DIR` override and `%TEMP%` only as last-resort fallback if `logs\` cannot be created.

---

## Pillar 2: D3D12 Barriers, Lifetime & Thread Safety
- **Inspected:** [D3D12Hook.cpp](../mod/src/hook/D3D12Hook.cpp), [D3D12Runtime.cpp](../mod/src/hook/D3D12Runtime.cpp), [RenderDragonFrontend.cpp](../mod/src/hook/RenderDragonFrontend.cpp), [RenderDragonSplice.cpp](../mod/src/hook/RenderDragonSplice.cpp), [ResourceStateTracker.cpp](../mod/src/hook/ResourceStateTracker.cpp), [ImGuiOverlay.cpp](../mod/src/overlay/ImGuiOverlay.cpp)
- **Findings & Hardening:**
  1. **P0 Fixed (`w84`->`w85`):** `GetFeSubobjLayout()` matches `CD3DX12_PIPELINE_STATE_STREAM_SUBOBJECT<T>` alignment + `DEPTH_STENCIL2`/`RASTERIZER1`/`RASTERIZER2`; `InitializeOnce()` now runs eagerly inside `LazyHookDevice` and every `OnCreate*PipelineState` callback.
  2. **Lifetime & Resize Safety:** Immortal heap singleton prevents Windows Loader Lock `ComPtr` teardown crashes; `ResourceStateTracker::mDeferredReleases` retains resized resources for `kDeferFrames`; Style Pack PSO swaps retire cleanly via `sRetiredStylePsos`; `D3D12Hook` uses 16-shard command-list state maps and `g_InternalCallDepth` re-entrancy guards.
  3. **P2 Note (`RenderDragonDumper.cpp`):** Offline F-key dumper `SubobjPayloadSize` still advances `+8`; offline-only path.

---

## Pillar 3: Offsets & Update Resilience
- **Inspected:** [offsets.json](../build/standalone/offsets.json), [BedrockOffsets.h](../mod/src/standalone/BedrockOffsets.h), [BedrockOffsets.cpp](../mod/src/standalone/BedrockOffsets.cpp), [port_bedrock_offsets.py](../tools/port_bedrock_offsets.py)
- **Hooked RVAs (`6AFF85C6_149C6000` / Retail `1.26.7003.0`):**
  - `LevelRendererCamera::$render` (`0x5CFFC70`), `LevelRendererCamera::$preRenderUpdate` (`0x5CFE730`)
  - `MouseDevice::feed` (`0xF256C0`), `Dimension::$onBlockChanged` (`0x3D59F60`)
  - `RenderChunkBuilder::build` (`0x77B5B10`), `RenderChunkBuilder::build_ao` (`0x77BB600`)
  - `BlockSource::getBiome` (`0xE663100`)
- **Graceful Degradation:** Tier 1 `offsets.json` -> Tier 2 AOB pattern scan (`logs/offsets_cache.json`) -> Tier 3 clean hook disarm without crashing on future PE mismatches.

---

## Pillar 4: 30-Shader HLSL Audit
- **Inspected:** [mod/xmake.lua](../mod/xmake.lua) lines 89–120 + all active `.hlsl`/`.hlsli` sources.
- **Compiled DXIL Manifest (`-WX -O3`, 30/30 shaders):** `26 cs_6_5` compute passes (`final_post`, `gbuffer_downsample`, `emitter_sort`, `light_tree_build`, `gbuffer_rd_unpack`, `gbuffer_rd_translucent_unpack`, `composite`, `indirect_spec`, `volumetrics`, `translucent_composite`, `glass_composite`, `texel_resolve`, `texel_trace`, `texel_visibility`, `actor_skin`, `rd_neutral_volume`, `rd_neutral_exposure`), `2` blit shaders (`hdr_blit` `vs_6_0`/`ps_6_0`), `2` Companion `BeaconBeam` pixel shaders (`beacon_beam_{opaque,transparent}_ps.hlsl` `ps_6_3`).
- **Safety Verification:** Wave/quad ops (`final_post.hlsl`, `indirect_spec.hlsl`, `translucent_composite.hlsl`) are uniform or quad-safe; `glass_composite.hlsl` completes `q` prior to `grQ`.

---

## Pillar 5: Launcher, Injector & F8 Overlay Audit
- **Inspected:** [VibrantPTLauncher.cpp](../tools/VibrantPTLauncher.cpp), [BedrockInjector.cpp](../tools/BedrockInjector.cpp), [ImGuiOverlay.cpp](../mod/src/overlay/ImGuiOverlay.cpp)
- **Findings:** System-only DLL imports; `ImGuiOverlay::RenderOnPresent` exits immediately when `!mVisible` before any D3D12 allocations; `WM_INPUT` swallow is active only while `mVisible == true`.

---

## Pillar 6: Build, Block Coverage & ABI Verification
- `tools/check_abi.py` validates **33 bitflags** and **5 structs** (`FrameConstants=368B(22f)`, `TexelCacheParams=1024B(42f)`, `FinalPostCBData=368B(28f)`, `EmissiveLight=32B(4f)`, `InstanceMetadata=32B(6f)`).
- `tools/audit_blocks.py` validates all `1,551` Bedrock `1.26.7003.0` blocks (`docs/BLOCK_COVERAGE_AUDIT.md`) with `w85` substring fixes applied.
- `VibrantPT.dll` carries zero `third-party-loader.dll` or `third-party-runtime.dll` imports.
