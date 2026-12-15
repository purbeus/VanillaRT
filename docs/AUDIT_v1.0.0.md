# VibrantPT / DitherTracer `v1.0.0` Pre-Release Code Audit (`docs/AUDIT_v1.0.0.md`)

**Date:** 2026-12-15 | **Wave:** `w84` (`v1.0.0` Release Candidate) | **Target:** Retail Minecraft Bedrock `1.26.7003.0` (`6AFF85C6_149C6000`) | **Branch:** `feat/renderdragon-native`

---

## Executive Summary & Sign-Off Table

| ID | Pillar | Severity | Status | Summary |
|----|--------|----------|--------|---------|
| A-01 | D3D12 Pipeline Stream Parsing | **P0** | **FIXED (`w84`)** | Fixed `OnCreatePipelineStateStream` / `streamCopy` subobject layout alignment (`GetFeSubobjLayout` using `offsetof(StreamSubobjProbe, inner)` + added `DEPTH_STENCIL2`, `RASTERIZER1`, `RASTERIZER2`), unblocking `BeaconBeam` PSO classification and companion swap. |
| A-02 | Beacon Beam High-Alt & Color/Rain | **P0** | **FIXED (`w84`)** | Removed `COLOR1`/`COLOR2` fog/tile-light darkening, normalized peak HDR radiance in companion PSs, and replaced luminance cliff with smooth max-channel `beaconW` in `final_post.hlsl`. |
| A-03 | Indoor Specular Sky Bleed & Load Gaps | **P0** | **FIXED (`w84`)** | Added `indoorSkyGate` (`skyVis < 0.20`) in `indirect_spec.hlsl` miss branch + single deferred retry (`<= 2` chunks, first `120` ticks after reset) in `StandaloneChunkStreamer.cpp`. |
| A-04 | Shipping Defaults & Log Routing | Pass | Verified | `halfRateGi=false`, `unlockVsync=false`, `preDlssShadowSnap=false`, `debugView=0`, logs routed via `LogDir.h` strictly to `build\standalone\logs\`. |
| A-05 | 30-Shader HLSL Wave & RayQuery Audit | P2 | Acceptable | All 30 shaders compile clean (`-WX -O3`); wave ops uniform/safe. In `glass_composite.hlsl`, `grQ` only executes when `q` is finished (`CommittedStatus()`); wrapping `q` in a tighter block is optional post-1.0 cleanup. |
| A-06 | RenderDragonDumper Stream Helper | P2 | Acceptable | Offline F-key dumper `SubobjPayloadSize` (`RenderDragonDumper.cpp`) uses `+8` offset (inactive in normal play; parity fix deferred post-1.0). |
| A-07 | Standalone Binary & ABI Cleanliness | Pass | Verified | `check_abi.py` (`33` bitflags, `5` structs), `port_bedrock_offsets.py --verify-actor-prepass`, zero `LeviLamina.dll` / `bedrock_runtime_api.dll` imports. |

**Audit Decision:** **APPROVED for `w84` live verification prior to `v1.0.0` tag.**

---

## Pillar 1: Shipping Defaults & Logging Discipline
- **Inspected:** [ShippingDefaults.inl](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/core/ShippingDefaults.inl), [SettingsStore.h](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/core/SettingsStore.h), [LogDir.h](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/core/LogDir.h)
- **Default Configuration Verified:**
  - `enableDlssRr = true`, `dlssMode = 1` (Performance), `dlssRrPreset = 1`
  - `halfRateGi = false`, `unlockVsync = false`, `preDlssShadowSnap = false`, `debugView = 0`
  - `enablePostDlssSnap = true`, `enableGeneratedNormals = true`, `generatedNormalMult = 0.9000f`, `exposurePct = 1.0500f`, `saturationPct = 1.1500f`
  - `entityMotionVectors = true`, `gpuActorShadows = true`, `entitySelfShadow = true`, `skipNativeShadows = true`, `skipNativeVolumetrics = true`, `skipDuplicateWaterPrepass = true`
- **Log Directory Routing:** `GetLogDirW`/`GetLogDirA` resolves `<modDir>\logs\` (e.g., `build\standalone\logs\`) with `VANILLART_LOG_DIR` override and `%TEMP%` only as last-resort fallback if the `logs\` directory cannot be opened/created. Calibration, async hitch, bench CSV, and trigger paths all use `GetLogDirA`. Zero unconditional `%TEMP%` writes remain.

---

## Pillar 2: D3D12 Barriers, Lifetime & Thread Safety
- **Inspected:** [D3D12Hook.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/hook/D3D12Hook.cpp), [D3D12ArkeHook.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/hook/D3D12ArkeHook.cpp), [RenderDragonFrontend.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/hook/RenderDragonFrontend.cpp), [RenderDragonSplice.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/hook/RenderDragonSplice.cpp), [ResourceStateTracker.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/hook/ResourceStateTracker.cpp), [ImGuiOverlay.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/overlay/ImGuiOverlay.cpp)
- **Findings & Hardening:**
  1. **P0 Fixed (`w84`) — Pipeline State Stream Subobject Alignment:** `CD3DX12_PIPELINE_STATE_STREAM_SUBOBJECT<T, Type>` aligns `inner` to `alignof(T)` (`+4` for `UINT`/`DXGI_FORMAT`/`D3D12_BLEND_DESC`/`D3D12_RASTERIZER_DESC`/`D3D12_DEPTH_STENCIL_DESC`/`D3D12_RT_FORMAT_ARRAY`, `+8` for pointer-aligned descriptors) and pads stride to `alignof(void*)` (`8`). Fixed `RenderDragonFrontend::OnCreatePipelineStateStream` and companion PSO `streamCopy` with `GetFeSubobjLayout()` + `DEPTH_STENCIL2`/`RASTERIZER1`/`RASTERIZER2`.
  2. **Lifetime & Resize Safety:**
     - `D3D12ArkeHook::Instance()` is intentionally heap-allocated to prevent `ComPtr` destruction under Windows Loader Lock during `Alt+F4` shutdown.
     - `ResourceStateTracker::mDeferredReleases` retains resized auxiliary resources (`mRoughnessTex`, `mSpecHitDistTex`, `mSpecAlbedoTex`, `mReservoirs`, `mVolumetricTex`) across `kDeferFrames` before release; Style Pack PSO hot-swap defers retired PSO release in `sRetiredStylePsos`.
     - `D3D12Hook` uses 16-shard command-list state maps and `g_InternalCallDepth` re-entrancy guards around spliced command recording and companion PSO creation (`tl_CreatingBeaconPso`, `tl_CreatingNeutralPso`).
  3. **P2 Note (`RenderDragonDumper.cpp`):** Offline F-key dumper `SubobjPayloadSize` still advances `+8`; offline-only, non-shipping path.

---

## Pillar 3: Offsets & Update Resilience
- **Inspected:** [offsets.json](file:///C:/Users/kaize/Documents/Projects/VanillaRT/build/standalone/offsets.json), [BedrockOffsets.h](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/standalone/BedrockOffsets.h), [BedrockOffsets.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/standalone/BedrockOffsets.cpp), [port_bedrock_offsets.py](file:///C:/Users/kaize/Documents/Projects/VanillaRT/tools/port_bedrock_offsets.py)
- **Hooked RVAs (`6AFF85C6_149C6000` / Retail `1.26.7003.0`):**
  - `LevelRendererCamera::$render` (`0x5CFFC70`), `LevelRendererCamera::$preRenderUpdate` (`0x5CFE730`)
  - `MouseDevice::feed` (`0xF256C0`), `Dimension::$onBlockChanged` (`0x3D59F60`)
  - `RenderChunkBuilder::build` (`0x77B5B10`), `RenderChunkBuilder::build_ao` (`0x77BB600`)
  - `BlockSource::getBiome` (`0xE663100`)
- **Graceful Degradation on Future PE Mismatch:** `BedrockOffsets::LoadAndScan()` checks cached `offsets_cache.json`, then runs AOB pattern scans for unseen PE keys, cleanly disabling optional Stage 2 hooks if required targets cannot be safely resolved (`ResolveVA(...) == 0`) rather than jumping to stale RVAs. `--verify-actor-prepass` offline script validates `ActorPrepass.material.bin` bone register layout (`reg24(384)=4`, `reg28(448)=4`).

---

## Pillar 4: 30-Shader HLSL Audit
- **Inspected:** [mod/xmake.lua](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/xmake.lua) lines 89–120 + all active `.hlsl`/`.hlsli` sources.
- **Compiled DXIL Manifest (`-WX -O3`, 30/30 shaders):**
  - **26 Compute Shaders (`cs_6_5`):** `CSFinalPost`, `CSBloomPrefilter`, `CSBloomDownsample`, `CSBloomUpsample` (`final_post.hlsl`); `CSMain` (`gbuffer_downsample.hlsl`); `CSMortonCodes`, `CSBitonicSort`, `CSBitonicSortLocal` (`emitter_sort.hlsl`); `CSInitLeaves`, `CSReduceLevel`, `CSBuildTop4Grid` (`light_tree_build.hlsl`); `CSMain` (`gbuffer_rd_unpack.hlsl`); `CSMain` (`gbuffer_rd_translucent_unpack.hlsl`); `CSComposite` (`composite.hlsl`); `CSIndirectAndSpec` (`indirect_spec.hlsl`); `CSVolumetrics` (`volumetrics.hlsl`); `CSTranslucent` (`translucent_composite.hlsl`); `CSGlassComposite` (`glass_composite.hlsl`); `CSResolve` (`texel_resolve.hlsl`); `CSTrace` (`texel_trace.hlsl`); `CSClearWorkMeta`, `CSBuildTraceArgs`, `CSVisibility` (`texel_visibility.hlsl`); `CSActorSkin` (`actor_skin.hlsl`); `CSNeutralVolume` (`rd_neutral_volume.hlsl`); `CSNeutralExposure` (`rd_neutral_exposure.hlsl`).
  - **2 HDR Blit Shaders (`vs_6_0`/`ps_6_0`):** `VSMain`, `PSMain` (`hdr_blit.hlsl`).
  - **2 Companion BeaconBeam Shaders (`ps_6_3`):** `main` (`beacon_beam_opaque_ps.hlsl`), `main` (`beacon_beam_transparent_ps.hlsl`).
- **Safety Verification:**
  - `WaveIsFirstLane` / `WaveReadLaneFirst` in `final_post.hlsl` is gated purely by CBV-uniform flags (`g_PostOpticsA.z`, `g_DebugView`).
  - `QuadReadAcrossX`/`Y` in `indirect_spec.hlsl` executes unconditionally across active/inactive lanes before `if (!active) return;`.
  - `QuadReadLaneAt` in `translucent_composite.hlsl` executes only under `quadAllTopWater` (all 4 lanes active top-water).
  - `RayQuery` usage in `glass_composite.hlsl` completes `q` prior to entering the grate fallback `grQ` branch (`P2` cleanup note: `q` can be block-scoped in a later refactor).

---

## Pillar 5: Launcher, Injector & F8 Overlay Audit
- **Inspected:** [VibrantPTLauncher.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/tools/VibrantPTLauncher.cpp), [vanillart-inject.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/tools/vanillart-inject.cpp), [ImGuiOverlay.cpp](file:///C:/Users/kaize/Documents/Projects/VanillaRT/mod/src/overlay/ImGuiOverlay.cpp)
- **Findings:**
  - `VibrantPT-Launcher.exe` and `vanillart-inject.exe` link exclusively against standard Windows system DLLs (`kernel32`, `user32`, `gdi32`, `comctl32`, `shell32`, `advapi32`, `ole32`, `version`), manage Style Pack selection, AppContainer ACLs (`ALL APPLICATION PACKAGES`), and wait/launch injection cleanly.
  - `ImGuiOverlay::RenderOnPresent` checks `!mVisible` **before** `InitializeDx12Locked` and `EnsureAllocatorsLocked`, ensuring zero D3D12 allocations and zero GPU work when the F8 overlay is closed. Raw mouse `WM_INPUT` is swallowed only when `mVisible` is true.

---

## Pillar 6: Build, Dependency & ABI Verification
- `tools/check_abi.py` validates **33 bitflags** and **5 structs** (`FrameConstants=368B(22f)`, `TexelCacheParams=1024B(42f)`, `FinalPostCBData=368B(28f)`, `EmissiveLight=32B(4f)`, `InstanceMetadata=32B(6f)`).
- `vanillart-standalone.dll` carries zero `LeviLamina.dll` or `bedrock_runtime_api.dll` imports.
