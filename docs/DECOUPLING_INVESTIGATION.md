# VibrantPT Standalone Port: Native RenderDragon & Standalone-Native Architecture

**Status:** **COMPLETE & LIVE** on branch `feat/renderdragon-native` (retail Minecraft Bedrock **`1.26.7003.0`**, PE key `6AFF85C6_149C6000`).
VibrantPT now runs end-to-end — DXR 1.1 `RayQuery`, 2-bounce SHaRC GI, ReSTIR DI, NVIDIA Streamline DLSS-RR, native-res `C2 Translucent` water/glass, `CSFinalPost` AgX + 16x16 texel snap, and the `F8` Dear ImGui overlay — **directly inside retail `Minecraft.Windows.exe` with zero legacy-loader and zero RenderDragon dependencies**.

---

## 1. Why We Decoupled

VibrantPT originally relied on two external companions:
1. **legacy-loader** (mod loader, symbol provider, `<mc/...>` headers, and `ll::memory::hook`) for world voxel streaming, camera/environment hooks, and input capture.
2. **RenderDragon** (Iris-compatible OpenGL-on-D3D12 shaderpack layer) for rasterizing `colortex1..4` / `colortex6..7` / `depthtex0`, executing `final.fsh`, and hosting shader settings.

When Mojang shipped the **1.26.7003.0** Game Drop, legacy-loader was not yet updated. Because **Phase 1** had already isolated ~80% of VibrantPT (`dxr/`, `dlss/`, `camera/`, `overlay/`, `core/`, vendored MinHook, and HLSL `final_post.hlsl`) behind `core::IBedrockWorldAdapter` and `core::IGBufferFrontend`, we thawed **Phase 2** (zero legacy-loader) and **Phase 3** (native RenderDragon / Vibrant Visuals) together across `w24`–`w35`.

---

## 2. Phase 1 Foundation (Already In Place Before the Drop)

- **`core::IBedrockWorldAdapter` & `core::IGBufferFrontend`:** Clean interfaces isolating the DXR/SHaRC/ReSTIR/DLSS-RR/Post/Overlay core from Bedrock world hooks and G-buffer providers (`mod/src/core/`).
- **Vendored MinHook (`third_party/minhook/`):** Replaced `ll::memory::hook` for all DXGI/D3D12 vtable detours inside `D3D12Runtime.cpp`.
- **Native HLSL Stage D (`mod/shaders/final_post.hlsl`, `FinalPostPass.*`):** Replaced RenderDragon's `final.fsh` with an internal compute pass owning bloom, AgX, 16x16 demodulated texel snap, underwater FX, and debug views.
- **In-Game `F8` D3D12 ImGui Overlay & JSON Stores:** `SettingsStore` (`vibrantpt_settings.json`), `BiomeArchetypeStore` (`vibrantpt_biomes.json`), and `CloudShapeStore` (`vibrantpt_clouds.json`) eliminated all RenderDragon menu/config coupling.

---

## 3. Phase 2 — Eliminating legacy-loader (Zero-SDK Standalone Runtime)

### A. Standalone DLL & One-Click Retail Launcher (`w25`–`w27`)
- **`mod/src/standalone/StandaloneEntry.cpp`:** Minimal Win32 `DllMain` (`DisableThreadLibraryCalls` + worker thread, zero Loader-Lock work, `RtlDllShutdownInProgress()` detach safety) + `StandaloneVehHandler` crash logger (`%TEMP%\vibrantpt_crash.log`).
- **`mod/xmake.lua` (`target("VibrantPT")`):** Compiles the full core with `VIBRANTPT_STANDALONE=1`, zero `legacy-loader` package dependency, and zero `third-party-loader.dll` / `third-party-runtime.dll` PE imports (verified via `dumpbin /DEPENDENTS`). The legacy `VibrantPT` target remains intact for `1.26.60.05`.
- **`tools/BedrockInjector.cpp` (`BedrockInjector.exe`):** Activates retail Minecraft for Windows (`--launch`) via COM `IApplicationActivationManager::ActivateApplication` (`Microsoft.MinecraftUWP_8wekyb3d8bbwe!App`), polls every `5 ms` for `Minecraft.Windows.exe`, and injects `build\standalone\VibrantPT.dll` (`LoadLibraryW`) before D3D12 device creation. `icacls` grants `*S-1-15-2-1:(OI)(CI)(RX)` (`ALL APPLICATION PACKAGES`) so AppContainer/GDK loads succeed cleanly.

### B. Automated Cross-Version Porting & `.pdata` Body-Anchor Scanning (`w26`–`w30`)
- **`tools/port_bedrock_offsets.py` + `PatternScanner` + `BedrockOffsets` (`build\standalone\offsets.json`):**
  - Uses our local `1.26.60.5` binary (`6AD79EE4_13847000`) and legacy-loader `26.60.12` `offsetof` ground truth to generate relocation-masked AOB signatures and verify struct field shifts against `1.26.7003.0` (`6AFF85C6_149C6000`).
  - **`PatternScanner::ResolveFunctionStartRva` (`RtlLookupFunctionEntry`):** Snaps unique mid-function body AOB hits back to the exact PE `.pdata` function entry point, making hooks resilient to compiler prologue stack-frame changes across Game Drops.
  - Key `1.26.60.5` -> `1.26.7003.0` shifts caught and verified in disassembly:
    - `LevelRendererCamera`: `mCameraPos` `1612 -> 1620`, `mWorldSpaceCamera` `1848 -> 1856`, `mDimension` `2440 -> 2448` (`+8 B` base shift).
    - `ViewRenderData`: inline at `renderObj + 0` (`mIsShadowPass = +135`).
    - `ILevel::getTime`: vtable slot shifted `132 (+0x420) -> 133 (+0x428)`.
    - `BlockType::mNameInfo`: shifted `144 (+0x90) -> 152 (+0x98)` (`mFullName.mStr` at `+240`).
    - `Block::mCachedComponentData`: `mLightEmission` byte unreliable raw -> gated strictly via `LookupRevoxEmitter(typeName)`.

### C. Crash-Safe World Adapter & Chunk Streamer (`w28`–`w35`)
- **`StandaloneWorldAdapter` (`mod/src/standalone/StandaloneWorldAdapter.*`):**
  - Hooks `LevelRendererCamera::$preRenderUpdate` (`0x5CFE730`), `LevelRendererCamera::$render` (`0x5CFFC70`), and `MouseDevice::feed` (`0xF256C0`).
  - Reads `std::deque<Matrix>` stacks directly (`_Myproxy=+0, _Map=+8, _Mysize=+32`), deriving `fov`/`aspect`/`zNear`/`zFar` analytically from `proj[16]` when scalar fields are zeroed.
  - Remaps `mWorldSpaceCamera` row-vector column 2 from OpenGL `[-1, 1]` -> D3D12 `[0, 1]` (`w38`) so depth reconstruction, SHaRC, and Streamline DLSS-RR match RenderDragon's `[0, 1]` `opaqueDepth` (`n = 0.025`).
  - Queries verified `Dimension::vtbl[3]` (2-arg `getDimensionId`), `Dimension::mLevel (+192)` -> `ILevel::vtbl[133]` (`getTime` -> live `timeOfDay` + `moonPhaseNorm`), `Dimension::mWeather (+488)`, and `Dimension::mChunkSource (+472)`.
  - Every raw Bedrock dereference is SEH-guarded (`__try / __except`), and no unverified vtable slot is ever invoked (protecting against Windows CFG `0xC0000409` fast-fail).
- **`StandaloneChunkStreamer` (`mod/src/standalone/StandaloneChunkStreamer.*`):**
  - Hooks `RenderChunkBuilder::build` (`0x77B5B10`, `mLocalSource=+40`, `RenderChunkGeometry::mPosition=+52`) with a frame-1 `Dimension::mChunkSource` fallback.
  - Walks `LevelChunk::mSubChunks (+552, stride 104)` -> `SubChunk::mBlocksReadPtr[0]` (`+0x30`, primary blocks) and `mBlocksReadPtr[1]` (`+0x38`, waterlogged extra layer) via `SubChunkStorage::getElement` (`vtbl[3]`), performing 6-face neighbor culling, accurate opaque/cutout/water/flora classification, `LookupRevoxEmitter` extraction, and live `SampleEyeMedium` (`EYE_IN_WATER` / `EYE_IN_LAVA`).

---

## 4. Phase 3 — Eliminating RenderDragon (Native RenderDragon / Vibrant Visuals Frontend)

### A. Built-In Frame-Graph Discovery & `.material.bin` DXIL Reverse-Engineering (`w23`–`w27`)
- **`RenderDragonDumper` (`mod/src/hook/RenderDragonDumper.*`):** Hooked `CreateCommittedResource`, `OMSetRenderTargets`, `ResourceBarrier`, `Dispatch`, and `ID3D12CommandQueue::ExecuteCommandLists` (`vtable[10]`) plus zero-stall 4-frame deferred `CopyTextureRegion` pixel probes to map Mojang's entire 88–116 command-list frame graph without RenderDoc friction.
- **`tools/inspect_vv_gbuffer.py`:** Extracted embedded `DXBC`/`DXIL` blobs from Mojang's `DeferredMixedResolutionSurfaceRadiance.material.bin` and `DeferredWater.material.bin` and ran `dxc.exe -dumpbin`, recovering the exact native Vibrant Visuals G-buffer contract:
  - **RT0 (`R16G16B16A16_UINT`, `s_EmissiveAmbientLinearRoughnessTexture`):** `emissive = (u.x & 0xFF) / 255.0`, `linearRoughness = ((u.x >> 8) & 0xFF) / 255.0`, `ambient = (u.w & 0xFF) / 255.0`.
  - **RT1 (`R8G8B8A8_UNORM`, `s_ColorMetalnessSubsurfaceTexture`):** sRGB albedo in `.rgb`; dual-packed PBR in `.a` (`metalness = saturate((a - 128/255) * 255/127)`, `subsurface = saturate((127/255 - a) * 255/127)`).
  - **RT2 (`R16G16B16A16_FLOAT`, `s_NormalTexture`):** World-space octahedral-encoded unit normal in `.xy` (decoded directly with zero view-matrix multiply, verified in Mojang DXIL Container #12).
  - **Depth (`R24G8_TYPELESS` / `D24_UNORM_S8_UINT`):** Standard non-reversed-Z `[0, 1]` (`1.0` = sky), copied by Mojang to a second `R24G8_TYPELESS` target (`translucentDepth`) before the translucent pass.

### B. Fused Unpack Shaders & 3-Point `ExecuteCommandLists` Splice (`w28`–`w35`)
- **`RenderDragonFrontend` (`mod/src/hook/RenderDragonFrontend.*`):** Passively detects the 3-RT Vibrant Visuals signature, `opaqueDepth`, `translucentDepth`, and `preHudLdr` (`R8G8B8A8_UNORM` pre-HUD target), recording per-frame barrier splice markers (`opaqueGbufDoneCmdList`, `translucentGbufDoneCmdList`, `preHudDoneCmdList`) without mutating Mojang's command lists or resource flags.
- **`gbuffer_rd_unpack.hlsl` & `gbuffer_rd_translucent_unpack.hlsl` (`RenderDragonUnpackPass.*`):**
  - Unpacks Mojang's 3 MRTs + `opaqueDepth` straight into VibrantPT's internal-resolution `ScaledColor1..4` + `ScaledDepth`, generating exact analytical static camera + `EntityMotionBox` motion vectors (zero full-res MV RT needed from Mojang) and preserving native Bedrock **MERS** resource-pack metalness, roughness, emissives, and SSS natively!
  - Unpacks Mojang's translucent pass (`transD < opqD`) into mod-owned `mRdC6` (`RGBA8`) + `mRdC7` (`RGBA16F`) for Stage `C2 Translucent` (`CSTranslucent`).
- **3-Point Fenced Command-List Splice (`D3D12Runtime::HookExecuteCommandLists`):**
  1. **`listA1` (after `opaqueIdx`):** Snapshots `opaqueDepth -> mRdOpaqueDepthCopy` and runs `RenderDragonUnpackPass::Dispatch` (`~0.13 ms`).
  2. **`listA2` (after `transIdx`):** Runs all 13 GPU timestamps contiguously across `PreDXR` (BLAS/TLAS + UAV barrier) -> `DispatchTranslucent` -> `Stage B` (`B0`–`B4b`) -> `Stage C` (Streamline DLSS-RR into `hdrTarget`) -> `Stage C2` (`CSTranslucent` water/glass/portal) -> `Stage D` (`CSFinalPost` into mod-owned `mRdOutputLdr`).
  3. **`listB` (after `preHudIdx`):** `CopyResource(targets.preHudLdr, mRdOutputLdr)` right before Mojang renders the native Bedrock HUD/hotbar cleanly on top.
- **D3D12 Y-Down Coordinate Parity (`w32`):** Added zero-ABI-cost flag bits `TEXEL_CACHE_FLAG_D3D12_Y_DOWN` (`1 << 11`) and `POST_FLAG_D3D12_Y_DOWN` (`1 << 6`) so native top-down D3D12 coordinates (`ndc.y = 1.0 - uv.y * 2.0`, upright bottom-right badge) work seamlessly alongside RenderDragon's OpenGL bottom-up convention (`flags = 0`).
- **Native Shadow-Pass Skipping (`w33`–`w34`):** `RenderDragonFrontend` isolates Mojang's pure `2048x2048` `R16_TYPELESS` shadow-map worker command lists (zero barriers, zero dispatches) and omits **21 redundant shadow lists per frame** when `F8 -> Skip Native RenderDragon Shadows` is enabled.
- **D3D12 DRED Diagnostics (`w34`):** Forced-on auto-breadcrumbs + page-fault reporting dump exact command-list names (`VibrantPT_listA1/A2/B`) on any `DXGI_ERROR_DEVICE_REMOVED`.

---

## 5. Future Game Drop Update Playbook

When Mojang ships the next Bedrock Game Drop:
1. Run `python tools/port_bedrock_offsets.py` against the new `C:\XboxGames\Minecraft for Windows\Content\Minecraft.Windows.exe`.
2. Verify the 4 hooked `.pdata` RVAs (`$preRenderUpdate`, `$render`, `MouseDevice::feed`, `RenderChunkBuilder::build`) and check struct field displacements (`LevelRendererCamera`, `Dimension`, `LevelChunk`, `Block`, `BlockType`, `ILevel::getTime`).
3. Add the new `<TimeDateStamp>_<SizeOfImage>` block to `build\standalone\offsets.json`, rebuild `VibrantPT`, and launch via `BedrockInjector.exe --launch`.

## 6. Remaining Standalone Parity Polish
- **Dynamic Entity Shadows & `EntityMotionBox` (`Dimension::mActorIDEntityIDMap` + `fetchEntity`):** Offsets prefetched in `w33`–`w34`, ready to wire cleanly once `fetchEntity` (`vtbl[14]`) and `Actor` offsets are verified on `1.26.7003.0`.
- **Live Per-Biome Name Lookup (`BlockSource::getBiome`):** Currently pushes the Overworld/Nether/End archetype + ToD keyframes + custom clouds + End Light Flash; verifying the true 2-arg `BlockSource::getBiome` RVA will unlock automatic biome switching on walk-in.
- **Additional Vibrant Visuals Pass-Skipping:** Beyond the 21 shadow-map worker lists, Mojang's redundant deferred shading, froxel fog, and bloom passes remain candidates for further frametime reclamation.