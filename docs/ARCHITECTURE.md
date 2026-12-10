# VanillaRT Architecture & Pipeline Reference (`docs/ARCHITECTURE.md`)

VanillaRT is a standalone DXR 1.1 (`cs_6_5` inline `RayQuery`) + 2-bounce SHaRC GI + ReSTIR DI + NVIDIA Streamline DLSS Ray Reconstruction (`sl::kFeatureDLSS_RR`) path-tracing renderer running natively inside retail **Minecraft Bedrock `1.26.7003.0`** (PE key `6AFF85C6_149C6000`) with **zero LeviLamina and zero Arke dependencies**.

The original LeviLamina (`26.60.12`) + Arke/Iris GLSL target (`vanillart-mod` + `shaderpack/`) is preserved for `1.26.60.05` compatibility (slated to be isolated under `legacy/` during the `w40` standalone naming refactor).

---

## 1. Operating Protocol & Living Documentation (`docs/`)
- `docs/WORKFLOW.md` - Dual-mode operating protocol (**Direct Mode** vs. **Executor Mode**), startup `/mode` prompt, J.A.R.V.I.S. communication style, mandatory `docs/ARCHITECTURE.md` sync rule, and GitHub push gate.
- `docs/CONTRACT.md` - Authoritative C++/HLSL/GLSL ABI (`TexelCacheParams = 1024 B`, `FinalPostCBData = 336 B`, `u0..u10`, bit-31 solid-emitter packing, `0` GLSL `shadow*`).
- `docs/VIBRANT_VISUALS_PARITY.md` - Feature parity matrix against Bedrock Vibrant Visuals.
- `docs/DECOUPLING_INVESTIGATION.md` - Complete post-mortem and porting playbook for zero-LeviLamina + native RenderDragon execution.

---

## 2. Standalone Native RenderDragon Frame Pipeline (`feat/renderdragon-native`)

1. **Pre-Device Injection (`tools/vanillart-inject.cpp` -> `build\standalone\vanillart-inject.exe`):**
   - Activates retail `Minecraft.Windows.exe` via COM `IApplicationActivationManager` (`--launch`), polls at `5 ms`, and injects `build\standalone\vanillart-standalone.dll` prior to `D3D12CreateDevice`. `icacls` grants `*S-1-15-2-1:(OI)(CI)(RX)` (`ALL APPLICATION PACKAGES`).
2. **Bedrock World & Voxel Streaming (`mod/src/standalone/`):**
   - `BedrockOffsets.*` + `PatternScanner.*`: PE-keyed `build\standalone\offsets.json` + `.pdata` body-anchor snapping via `RtlLookupFunctionEntry`.
   - `StandaloneWorldAdapter.*`: Hooks `LevelRendererCamera::$preRenderUpdate` (populates a 16-slot `g_CamRing` with `mCameraPos` + `mCameraTargetPos`), `LevelRendererCamera::$render` (SEH-isolated `OnRenderCameraBegin` extracts live `mWorldSpaceCamera` directly from `LevelRendererCamera*` when `!mIsShadowPass` with `g_CamRing` fallback, paired with strict FIFO `front()/pop_front()` consumption in `RecordRdSpliceLists` after a one-time pre-splice drain), and `MouseDevice::feed`. Remaps `mWorldSpaceCamera` row-vector column 2 from OpenGL `[-1, 1]` -> D3D12 `[0, 1]` (`w38`, `n = 0.025`), aligns Bedrock `timeOfDay` by `(ticks - 6000) % 24000`, and pushes Overworld/Nether/End `BiomeArchetypeStore` + `CloudShapeStore` profiles.
   - `StandaloneChunkStreamer.*`: Hooks `RenderChunkBuilder::build` + reads live `Dimension::mChunkSource` (`LevelChunk::mSubChunks` -> `SubChunk::mBlocksReadPtr[0..1]`). Performs 6-face neighbor culling, full 64-material bounce LUT mapping (`ResolveOpaqueMaterialId` parity), foliage-only `cutoutVerts` isolation (preventing green leaf bounce on trapdoors/lanterns), exact `EmissivePalette.h` Revox radiance/radius + bit-31 solid-emitter packing (`w39`), SEH-safe auto-discovered `CompoundTag` (`Block::mSerializationId` runtime scan `+120..+448`) state decoding + exact `EmitSubBox` geometry for half-slabs, neighbor-aware straight/inner/outer corner stairs (`w39b`), stone walls, wooden fences, and iron/copper bars (`w39d`), selective core/beacon-beam emission + forward pass splice (`w39f`), and zero-drift camera drain, `kRad=8` retry streaming, overflow-proof ceiling emission, first-person/offhand hand exemption (`w39g`), gap-aware FIFO shadow lock + VanillaRT water default (`w39h`), and barrier-safe VV draw suppression, `cellOverflow`-free Light Grid, `r<=2` chunk priority + border-seam fix, and 16x16 blocky water waves (`w39i`), depth-strict volumetric bilateral occlusion, full 16x16 quad-shared water + shadow-tested glints + zero-ray volumetric reuse, VV compute/IBL/froxel pass suppression, and eyeZ hand detection (`w39j`), forward-safe VV pass/compute stripping with water-protected forward splice for portals/glass/hand, dense-cell self-emission & loaded-air border fix, and MERS PBR reflection tuning (`w39j2`), world/dimension switch eviction, `kRad = 6` (`+/-96 m`) spiral seeding, and live `SampleEyeMedium` (`EYE_IN_WATER` / `EYE_IN_LAVA`).
3. **Passive Frame-Graph Observation & 3-Point `ExecuteCommandLists` Splice (`mod/src/hook/`):**
   - `RenderDragonFrontend.*`: Passively observes `OMSetRenderTargets`, `ResourceBarrier`, and `Dispatch` to lock Vibrant Visuals MRTs (with race-free `DEPTH_WRITE->COPY_SOURCE` / `->COPY_DEST` depth-role locking, GPU-execution-ordered `IsGbufDoneCmdList` splice resolution from `w39d`, and post-translucent `deferredHdr` `0x8C0->0x4` / `0x4->0xAC3` forward PBR pass detection from `w39f`) (`RT0: R16G16B16A16_UINT`, `RT1: R8G8B8A8_UNORM`, `RT2: R16G16B16A16_FLOAT`, `opaqueDepth`, `translucentDepth`, `deferredHdr`, `preHudLdr`) and isolate 21 skippable `2048x2048` `R16_TYPELESS` native shadow-map worker lists (`F8 -> Skip Native RenderDragon Shadows`).
   - `D3D12ArkeHook.*` (planned `w40` split into `d3d12/D3D12Hook`, `RenderDragonSplice`, `FrameTelemetry`): Vendored MinHook DXGI/D3D12 detours, forced DRED auto-breadcrumbs, `RecordRdSpliceLists` consuming the latest frame-matched camera (`g_PendingCamQueue.back()` + backlog clear), and 3-to-5-point insertion:
     - **`listA1` (after `opaqueIdx`):** Copies `opaqueDepth -> mRdOpaqueDepthCopy` and dispatches `RenderDragonUnpackPass` (`gbuffer_rd_unpack.hlsl`, `~0.13 ms`, direct world-space octahedral normals + analytical static/entity motion vectors + native Bedrock MERS roughness/metalness/emissive/SSS).
     - **`listA2` (after `transIdx`, all 13 GPU timestamps contiguous):** `PreDXR` (BLAS/TLAS + UAV barrier) -> `DispatchTranslucent` (`gbuffer_rd_translucent_unpack.hlsl` into `mRdC6`/`mRdC7`) -> Stage B0 (GPU emitter Morton sort, 14-level Light Tree, 32 MB 191+63 concentric Light Grid) -> Stage B1-B3 (32 MB `2^20` 2-bounce SHaRC cache) -> Stage B4v (`CSVolumetrics`) -> Stage B4a (`CSDirectLighting`, ReSTIR DI) -> Stage B4b (`CSIndirectAndSpec`, 1-bounce GI + GGX reflections) -> Stage C (`StreamlineManager` DLSS-RR `sl::kFeatureDLSS_RR`) -> Stage C2 (`CSTranslucent` water/glass/caustics/Snell window) -> Stage D (`CSFinalPost`, or deferred to `listC` when `RenderChunkForwardPBR` is active).
     - **`listCPre` (before `fwdBegIdx`, when `RenderChunkForwardPBR` is active):** Fullscreen-triangle graphics blit (`hdr_blit.hlsl`) converting `mHdrTarget` (`RGBA16F`) -> `deferredHdr` (`R11G11B10F`) so Mojang's `RenderChunkForwardPBR` alpha-blends stained glass and Nether portals onto our ray-traced HDR scene.
     - **`listC` (after `fwdEndIdx`, when `RenderChunkForwardPBR` is active):** Dispatches Stage D (`CSFinalPost` bloom, AgX, demodulated 16x16 texel snap, underwater FX reading `deferredHdr` -> `mRdOutputLdr`).
     - **`listB` (after `preHudIdx`):** `CopyResource(preHudLdr, mRdOutputLdr)` immediately before Mojang renders the native Bedrock HUD.
   - `ImGuiOverlay.*`: Lazy-initialized D3D12 Dear ImGui `v1.91.8` `F8` overlay rendered on the swapchain backbuffer in `HookPresent`, persisting live JSON stores (`vanillart_settings.json`, `vanillart_biomes.json`, `vanillart_clouds.json`) and one-click `ShippingDefaults.inl` export.

---

## 3. Codebase Map
- `mod/src/standalone/` - `StandaloneEntry.cpp` (DllMain + non-blocking VEH with SEH probe guard `g_StandaloneSehProbeDepth`), `BedrockOffsets.*`, `PatternScanner.*`, `StandaloneWorldAdapter.*`, `StandaloneChunkStreamer.*`.
- `mod/src/hook/` - `D3D12ArkeHook.*`, `RenderDragonFrontend.*`, `RenderDragonDumper.*`, `ResourceStateTracker.*`.
- `mod/src/dxr/` - `ChunkGeometryPool.*`, `AccelerationStructureManager.*`, `RenderDragonUnpackPass.*`, `GBufferDownsamplePass.*` (legacy Arke), `RayQueryLightingPass.*`, `TexelCache.*`, `FinalPostPass.*`.
- `mod/src/dlss/` - `StreamlineManager.*` (`sl.interposer.dll` + `nvngx_dlssd.dll 310.9.16.0`, Presets D/E/F).
- `mod/src/camera/` - `HaltonJitter.*` (`CameraHistoryTracker`, invView row-3 `mCameraPos` lock, camera-relative `mRelViewProj` / `mInvRelViewProj`).
- `mod/src/core/` - `IBedrockWorldAdapter.h`, `IGBufferFrontend.h`, `SettingsStore.*`, `BiomeAtmosphere.*`, `CloudShapeStore.*`, `ShippingDefaults.inl`.
- `mod/src/overlay/` - `ImGuiOverlay.*` (`F8` D3D12 overlay).
- `mod/shaders/` - `gbuffer_rd_unpack.hlsl`, `gbuffer_rd_translucent_unpack.hlsl`, `emitter_sort.hlsl`, `light_tree_build.hlsl`, `texel_visibility.hlsl`, `texel_trace.hlsl`, `texel_resolve.hlsl`, `volumetrics.hlsl`, `composite.hlsl`, `indirect_spec.hlsl`, `translucent_composite.hlsl`, `hdr_blit.hlsl`, `final_post.hlsl`, `sky.hlsli`, `ray_helpers.hlsli`, `texel_key.hlsli`, `contract_abi.hlsli`.
- `tools/` - `vanillart-inject.cpp`, `port_bedrock_offsets.py`, `inspect_vv_gbuffer.py`, `baselines.json`.
- Legacy (`1.26.60.05` LeviLamina/Arke): `mod/src/VanillaRTMod.cpp`, `shaderpack/shaders/` (planned move to `legacy/` in `w40`).

---

## 4. Performance Baselines & Active Optimization Targets (4K DLSS Performance)
- **Arke Reference Baseline (Storage Hall, 7,932 emitters):** `present_ms = 15.19-15.63 ms` (`64.0 FPS`).
- **Standalone `w38` Measurement (Storage Hall, Skip Native Shadows ON):** `present_ms = 19.10 ms` (`52.3 FPS`) = **`8.50 ms` VanillaRT GPU total** (`tlas 0.09`, `ds 0.13`, `b1 0.06`, `b2 0.06`, `b3 0.07`, `b4v 0.12`, `b4a 0.41`, `b4b 1.04`, `dlss_rr 5.21`, `c2 0.19`, `post 0.93`) + **`10.54 ms` Mojang/Host residual** (redundant Vibrant Visuals deferred shading, froxel fog, SSR, and bloom passes between `transIdx` and `preHudIdx`).
- **Roadmap:** `w40` = Standalone module rename, `D3D12ArkeHook.cpp` split, and `legacy/` isolation -> `w41` = Skip remaining redundant Mojang post-`transIdx` deferred/froxel/SSR/bloom passes (targeting `present_ms <= 14-15 ms`) -> `w42` = Standalone dynamic entities (`Dimension::mActorIDEntityIDMap` + `fetchEntity`) and 2-arg `BlockSource::getBiome`.

---

## 5. Build, Verify, Stage & Telemetry Commands
1. **Compile changed HLSL:** `C:\VulkanSDK\1.4.363.0\Bin\dxc.exe -T cs_6_5 -WX -O3 -E <Entry> -Fh <Header> -Vn <Var> <Shader.hlsl>`.
2. **Build all 3 targets:** `xmake build -P mod -v vanillart-standalone vanillart-inject vanillart-mod` (outputs to `build\windows\x64\release\`).
3. **Verify PE boundaries:** `dumpbin /DEPENDENTS build\windows\x64\release\vanillart-standalone.dll` (ZERO `LeviLamina.dll` / `bedrock_runtime_api.dll` imports) and `dumpbin /EXPORTS build\windows\x64\release\vanillart-mod.dll` (`ll_mod_load`, `ll_memory_operator_overrided`).
4. **Stage & Launch:** Stop `Minecraft.Windows`, copy `vanillart-standalone.dll`, `.pdb`, and `vanillart-inject.exe` to `build\standalone\` with SHA-256 parity, refresh `icacls build\standalone /grant *S-1-15-2-1:(OI)(CI)(RX) /T`, and launch via `build\standalone\vanillart-inject.exe --launch`.
5. **Telemetry Logs (`%TEMP%` / `E:\TMP`):** `vanillart_standalone.log`, `vanillart_calibration.log`, `vanillart_hitch.log`, and `vanillart_bench.csv` (`F8` 300-frame benchmark button).
