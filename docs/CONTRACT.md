# VibrantPT / VibrantPT ABI & Rendering Contract (`docs/CONTRACT.md`)

**Target:** Retail Minecraft Bedrock `1.26.7003.0` (`6AFF85C6_149C6000`) | **Wave:** `w85` (`v1.0.0`)
Single source of truth across C++ ([ContractABI.h](../mod/src/ContractABI.h), [FinalPostPass.cpp](../mod/src/dxr/FinalPostPass.cpp)) and HLSL ([contract_abi.hlsli](../mod/shaders/contract_abi.hlsli), [texel_key.hlsli](../mod/shaders/texel_key.hlsli)), automatically verified on every build by [check_abi.py](../tools/check_abi.py).

---

## 1. Frame Pipeline (`w85` Standalone RenderDragon 5-Point Splice)
1. **Mojang Stage A (`RenderChunkPrepass`, `ActorPrepass`, `ParticlePrepass`, `WaterPrepass`):**
   - Writes `gbuf0Uint16` (`R16G16B16A16_UINT`), `gbuf1Unorm8` (`R8G8B8A8_UNORM`), `gbuf2Fp16` (`R16G16B16A16_FLOAT`, including native per-bone `.zw` entity motion vectors), `opaqueDepth`, and `translucentDepth`.
   - `RenderDragonFrontend` eagerly initializes (`InitializeOnce()`) on `LazyHookDevice` and at entry to every `OnCreate*PipelineState` hook so persistent/startup-compiled PSOs are never missed. Classifies both `CreateGraphicsPipelineState` and `CreatePipelineState` streams (exact `GetFeSubobjLayout` covering `0..28` subobjects): skips Mojang shadow cascades, `Clouds*`/`SunMoon*`/`Stars*`/`Bloom`/`WaterExtinction`/`DeferredWater` and duplicate `WaterPrepass`, swaps `VolumeScattering` & `LuminanceHistogram` output CSs to deterministic Companion Neutral PSOs (`0.90f` at `0.20x` pre-exposure), and swaps `BeaconBeam` (`Opaque` & `Transparent`) to HDR Companion PSs bypassing `COLOR1` (`TileLightColor`) & `COLOR2` (`FogColor`) washout.
2. **Splice 1 (`listA1`, after `opaqueIdx`):**
   - Copies `opaqueDepth` -> `mRdOpaqueDepthCopy`.
   - `RenderDragonUnpackPass` ([gbuffer_rd_unpack.hlsl](../mod/shaders/gbuffer_rd_unpack.hlsl)) decodes `gbuf0..2` + `256^3` toroidal voxel-ID window (`g_VoxelBlockIdTex`) + `543`-mask `CutoutAlphaAtlas`, reconstructs `colortex1..4`, preserves `c3.a = 0.75` dynamic actors / `0.25` rails, and flags beacon inner star cores (`ipbrEmT = 15u`).
3. **Splice 2 (`listA2`, after `transIdx`):**
   - `CSActorSkin` skins `ActorPrepass` draws into per-frame dynamic entity BLAS (`RAY_MASK_ENTITY`, `meta.vertexStrideBytes = 0u`).
   - Chunk BLAS/TLAS update + [gbuffer_rd_translucent_unpack.hlsl](../mod/shaders/gbuffer_rd_translucent_unpack.hlsl) (`blkClass == 25u` beacon glass shell cleared to `alpha = 0.08`).
   - **B0:** `CSMortonCodes`, `CSBitonicSortLocal`/`CSBitonicSort`, `CSInitLeaves`, `CSReduceLevel`, `CSBuildTop4Grid`.
   - **B1–B3 (`g_TexelCache` 32 MB `2^20` entries):** `CSVisibility`, `CSTrace`, `CSResolve`.
   - **B4 (`CSVolumetrics` -> `CSComposite` -> `CSIndirectAndSpec`):** Smooth sky-elevation-masked volumetrics ([volumetrics.hlsl](../mod/shaders/volumetrics.hlsl)), ReSTIR DI + direct lighting (with smooth full-height beacon column surface lighting up to `Y = 320` in [composite.hlsl](../mod/shaders/composite.hlsl)), and 1-bounce GI + glossy GGX reflections with `indoorSkyGate` (`skyVis < 0.20`) sky-bleed protection ([indirect_spec.hlsl](../mod/shaders/indirect_spec.hlsl)).
   - **Stage C (`StreamlineManager`):** DLSS Ray Reconstruction (`sl::kFeatureDLSS_RR`) -> `mHdrTarget` (`RGBA16F`).
   - **Stage C2 (`CSTranslucent` in [translucent_composite.hlsl](../mod/shaders/translucent_composite.hlsl)):** Native-4K interior-sky bypass (`3x3` far-sky `g_Colortex3` check evaluates `EvaluateSkyEx` + smooth volumetric godrays while keeping 1 px DLSS-RR silhouette AA untouched), plus 4-class water/glass/rain/portal compositing.
4. **Splice 3 (`listCPre`, before forward PBR):**
   - [hdr_blit.hlsl](../mod/shaders/hdr_blit.hlsl) copies `mHdrTarget` -> Mojang `deferredHdr` (`R11G11B10_FLOAT`).
   - Mojang Forward Pass executes `BeaconBeam` (`12.0x` Opaque / `14.0x` Transparent Companion HDR PSOs, peak-normalized so white and colored/rainy beams stay luminous from `Y = -64` to `Y = 320`), stained glass/grates, nether portals, particles, and held items (`handDepth`).
5. **Splice 4 (`listC`, after `fwdEndIdx`):**
   - `CSGlassComposite` ([glass_composite.hlsl](../mod/shaders/glass_composite.hlsl)) handles DXR glass & Band-4 copper grates cleanly around beacon star cores.
   - `CSBloomPrefilter` / `CSBloomDownsample` / `CSBloomUpsample` + `CSFinalPost` ([final_post.hlsl](../mod/shaders/final_post.hlsl)): `R11G11B10_FLOAT` 5-bit Blue `qEps` guard (`0.035`), smooth max-channel `beaconW` (`1.45..2.75`) across sky & terrain, unified rail relighting, `0.90f` forward hand calibration, post-DLSS **DitherTracer** 16x16 texel snap + normal relief + Stage-D Bayer crush (`VibrantPT` pure smooth mode disables them cleanly), Khronos/Soft-Filmic/AgX tonemapping, and hot-swappable Tier-2 Style Pack final pass hook.
6. **Splice 5 (`listB`, before UI/Present):**
   - Copies final LDR output -> `preHudLdr`, then `ImGuiOverlay` draws the `F8` menu onto the swapchain backbuffer only when open.

---

## 2. G-Buffer / `colortex1..7` & `RAY_MASK_*` Reference Table

| Surface / Channel | Encoding & Semantic Values |
|---|---|
| `colortex1.a` (`8-bit` `pfMask`) | Bits `0..3`: `MAT_EMISSIVE_TIER_MASK` (`0x0F`); `0x10`: `MAT_FLAG_FOLIAGE_CUTOUT`; `0x20`: `MAT_FLAG_WATER_TRANSMISSIVE`; `0x40`: `MAT_FLAG_FIRST_PERSON_HAND`; `0x80`: `MAT_FLAG_SKY_UNLIT` |
| `colortex3.a` (Object Tag) | `0.0`: terrain/solid/sky; `0.25`: forward rail relight mask; `0.60..0.88` (`0.75`): dynamic `ActorPrepass` entity; `1.0`: non-grid block entity |
| `colortex7.a` (`classId`) | `0.0`: none; `0.25`: water; `0.40`: Band-4 copper grate/metal; `0.52`: slime/honey gel; `0.68`: tinted glass; `0.75`: glass/ice (`alpha = 0.08` for beacon shell `blkClass == 25u`); `1.0`: Nether portal |
| `RAY_MASK_OPAQUE` (`0x01`) | Solid full cubes & partial opaque shapes (`stairs`, `slabs`, `walls`, `fences`, `shelves`, `doors`, `torches`, `lanterns`, `chests`) |
| `RAY_MASK_CUTOUT` (`0x02`) | `CutoutAlphaAtlas` foliage/flora, copper grates, perforated doors/trapdoors, leaves, vines |
| `RAY_MASK_WATER` (`0x04`) | Water, glass cubes, stained glass panes |
| `RAY_MASK_ENTITY` (`0x08`) | `CSActorSkin` dynamic entity BLAS (`vertexStrideBytes == 0u`, `InstanceMetadata::instanceFlags & 4u`) |

---

## 3. Automated ABI Contract (`tools/check_abi.py` Verified)
**33 bitflags** and **5 structs** checked across C++ & HLSL:
- **`FrameConstants` — `368 B` (`22` fields):** `viewProj[16]`, `invViewProj[16]`, `prevViewProj[16]`, `cameraPos[4]`, `prevCameraPos[4]`, `sunDir[4]`, `sunRadiance[4]`, `skyZenith[4]`, `skyHorizon[4]`, `renderSize[2]`, `outputSize[2]`, `jitterPx[2]`, `frameIndex`, `emissiveLightCount`, `depthInverted`, `flags`, `texelGridDensity`, `lightGridCellSize`, `lightGridOrigin[3]`, `lightGridIndexCount`, `lightGridDims[3]`, `_pad0`.
- **`TexelCacheParams` — `1088 B` (`46` fields):** Tuning parameters, dirty AABBs, bitflags (`kTexelCacheFlag*` bits `0..11`, `15..19`), `perfFlags`, biome atmosphere (`7 x float4`), cloud/creative vectors (`8 x float4`), VV parity (`4 x float4`).
- **`FinalPostCBData` — `416 B` (`31` fields):** Post matrices, camera vectors, sizes, flags (`POST_FLAG_*` / `FINAL_POST_FLAG_*`), grading, optics, and `v1.0.0` `F8` overlay / corner badge state (`ApplyVersionBadge`).
- **`EmissiveLight` — `32 B` (`4` fields):** `position[3]`, `radius`, `radiance[3]`, `blockTypeId` (`kEmitterFlagSolidCube = 0x80000000u`, `kEmitterFlagBeaconBeam = 0x08000000u`, `kEmitterOpenFaceMaskBits = 0x3Fu`).
- **`InstanceMetadata` — `32 B` (`6` fields):** `vertexByteOffset`, `indexByteOffset`, `vertexStrideBytes` (`0u` for GPU-skinned dynamic actors), `instanceFlags`, `chunkOrigin[3]`, `_pad`.
- **`DIReservoir` (`32 B`), `TexelCacheEntry` (`32 B`, `2^20` entries = 32 MB):** Unchanged compact layouts.
