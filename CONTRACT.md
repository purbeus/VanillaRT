# VanillaRT Architecture & Interface Contract (`CONTRACT.md` — v2.1)

> **Status:** Authoritative Cross-Component Specification — **M3.18+ (World-Space Light Grid, Unified Block RT Descriptor & Live DLSS-RR Scaling)**
> **Scope:** `/mod` (C++20 LeviLamina / D3D12 / Streamline), `/mod/shaders` (HLSL `cs_6_5` `RayQuery`), `/shaderpack` (Arke / Iris GLSL), and `/.agents`

This document locks down every binary interface, resource format, D3D12 barrier transition, root signature binding, spatial radius invariant, ray budget, mathematical convention, visual target, and performance gate shared across VanillaRT. Any change to a buffer layout, root parameter, or coordinate convention **must** be updated here first and mirrored simultaneously across `mod/src/ContractABI.h`, `mod/shaders/contract_abi.hlsli`, `shaderpack/shaders/lib/common.glsl`, and `shaderpack/shaders/shaders.properties`.

---

## 1. Monorepo Layout & Ownership Boundaries

| Component | Owned Responsibilities | Explicitly Forbidden |
| :--- | :--- | :--- |
| **`/mod` (C++20 / D3D12)** | Hook D3D12 device/command list around Arke passes; build per-subchunk DXR 1.1 BLAS + per-frame TLAS; maintain unified `GetBlockRTDescriptor` table; maintain stable-slot `g_EmissiveLights` + world-space 3D Light Grid (`g_LightGridCells` / `g_LightGridIndices`); dispatch `GBufferDownsamplePass` & `RayQuery` CS; execute `sl::kFeatureDLSS_RR` (Preset F); restore Arke D3D12 state; expose GPU `mTimestampHeap` telemetry. | No tone mapping, bloom, or G-buffer shading in C++; no altering `colortex0..5` channel semantics. |
| **`/mod/shaders` (HLSL `cs_6_5`)** | Downsample native G-buffers via representative-texel selection when `DLSS_MODE < DLAA`; evaluate direct sun shadows, world-space Light Grid ReSTIR DI blocklight, 1-bounce diffuse GI, specular/water reflections, and M4 tinted shadows via `RayQuery`; populate `colortex0`, `mod_dlss_roughness`, `mod_dlss_spec_hit_dist`, and `g_CurrReservoirs`. | No temporal denoising on `colortex0` (must remain noisy linear HDR for DLSS-RR); no two live `RayQuery` objects simultaneously; no clamp on RIS weight W. |
| **`/shaderpack` (Arke / Iris GLSL)** | Output clean unlit native-res G-buffer guide textures (`colortex1..4`, `depthtex0`); perform native-res post-DLSS Option A 16x16 texel snapping, bloom, auto-exposure, AgX tone mapping, and sRGB OETF in `final.fsh`. | **ZERO `shadow*` uniforms/samplers/passes**, **NO built-in TAA**, **NO GLSL denoiser**. |

---

## 2. Render Target & Buffer Contract

### 2.1 Resolution Domains, Live `DLSS_MODE` Scaling & Downsample Policy
- **Native Swapchain Resolution (W_out x H_out):** Arke G-buffers (`colortex1..4`, `depthtex0`) and `colortex5` / `final.fsh` run at native resolution so post-DLSS Option A 16x16 texel snapping has crisp native geometry edges.
- **Internal Render Resolution (W_in x H_in):** Determined by `DLSS_MODE` (`0` Ultra Performance to `4` DLAA) via `slDLSSDGetOptimalSettings`.
- **Representative-Texel Downsample Rule (`GBufferDownsamplePass`, `cs_6_5`):** Because `colortex1.a` is an 8-bit packed bitfield, `colortex3.a` is a binary entity snap flag, and `colortex4.rg` / `depthtex0` are discontinuous across geometric edges, `GBufferDownsamplePass` **must never linearly filter or average** any G-buffer channel. For each internal pixel, it selects **one representative native texel** within the footprint (center or nearest-to-camera depth texel) and copies `colortex1`, `colortex2`, `colortex3`, `colortex4`, and `depthtex0` verbatim from that exact texel.

### 2.2 Shaderpack & Auxiliary Buffer Specification

| Buffer Name | Iris `shaders.properties` | `DXGI_FORMAT` | Resolution | Producer | Consumer(s) | Streamline `sl::BufferType` | Channel Semantics |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`colortex0`** | `RGBA16F` | `R16G16B16A16_FLOAT` (+UAV) | Internal | `RayQuery` CS (`u0`) | DLSS-RR | `kBufferTypeScalingInputColor` | `.rgb`: Noisy linear HDR radiance (Rec.709 linear, pre-exposure). `.a`: `1.0` geometry, `0.0` sky. |
| **`colortex1`** | `RGBA8` | `R8G8B8A8_UNORM` | Native (point-selected to Internal) | `gbuffers_*` | Downsample / `RayQuery` (`t1`), DLSS-RR, `final.fsh` | `kBufferTypeAlbedo` | `.rgb`: Linear unlit diffuse albedo. `.a`: 8-bit packed Material/Emissive flags (§2.3). |
| **`colortex2`** | `RGBA8` | `R8G8B8A8_UNORM` | Native (point-selected to Internal) | `gbuffers_*` | Downsample / `RayQuery` (`t2`), DLSS-RR | `kBufferTypeSpecularAlbedo` | `.rgb`: Linear specular F0. `.a`: Linear perceptual roughness r. |
| **`colortex3`** | `RGBA16F` | `R16G16B16A16_FLOAT` | Native (point-selected to Internal) | `gbuffers_*` | Downsample / `RayQuery` (`t3`, RO), DLSS-RR, `final.fsh` | `kBufferTypeNormals` | `.rgb`: Unit world-space normal. `.a`: `0.0` static, `1.0` dynamic entity (suppresses snap). |
| **`colortex4`** | `RG16F` | `R16G16_FLOAT` | Native (point-selected to Internal) | `gbuffers_*` | Downsample / `RayQuery` (`t4`), DLSS-RR | `kBufferTypeMotionVectors` | `.rg`: Unjittered `prevUvD3D - currUvD3D` in normalized D3D12 UV space. |
| **`colortex5`** | `RGBA16F` | `R16G16B16A16_FLOAT` (+UAV, +RTV) | Native | DLSS-RR | `final.fsh` | `kBufferTypeScalingOutputColor` | `.rgb`: Denoised, upscaled linear HDR radiance at native resolution. `.a`: `1.0`. |
| **`depthtex0`** | Depth32F | `R32_TYPELESS` (`D32_FLOAT` / `R32_FLOAT`) | Native (point-selected to Internal) | `gbuffers_*` | Downsample / `RayQuery` (`t5`), DLSS-RR, `final.fsh` | `kBufferTypeDepth` | Hardware depth buffer (`depthInverted` plumbed to `FrameConstants` and `sl::Constants`). |
| **`mod_dlss_roughness`** | (Mod Aux) | `R8_UNORM` | Internal | `RayQuery` CS (`u1`) | DLSS-RR | `kBufferTypeRoughness` | Copied from `colortex2.a` (`DLSSDNormalRoughnessMode::eUnpacked`). |
| **`mod_dlss_spec_hit_dist`** | (Mod Aux) | `R16_FLOAT` | Internal | `RayQuery` CS (`u2`) | DLSS-RR | `kBufferTypeSpecularHitDistance` | World-space specular ray hit distance in blocks (`0.0` on miss). |
| **`mod_restir_reservoirs[2]`** | (Mod Aux) | StructuredBuffer (32 B/px) | Internal | `RayQuery` CS (`u3`) | `RayQuery` CS (`t10`, N+1) | (N/A) | Ping-pong temporal ReSTIR DI reservoirs (`DIReservoir`). |

### 2.3 `colortex1.a` Material & Emissive Bitfield (8-bit UNORM)
- Bits 0..3 (`0x0F`): `MAT_EMISSIVE_TIER_MASK` (`0` = non-emissive; `1..15` = exact `../Revox` palette synced across `emissive_palette.hlsli`, `EmissivePalette.h`, and `block.properties` `10011..10025`).
- Bit 4 (`0x10`): `MAT_FLAG_FOLIAGE_CUTOUT`
- Bit 5 (`0x20`): `MAT_FLAG_WATER_TRANSMISSIVE`
- Bit 6 (`0x40`): `MAT_FLAG_FIRST_PERSON_HAND`
- Bit 7 (`0x80`): `MAT_FLAG_SKY_UNLIT`

---

## 3. Frame Execution Order & `D3D12_RESOURCE_BARRIER` State Machine

1. **Stage A — Arke G-Buffer Passes:** Writes native `colortex1..4` (`RENDER_TARGET`) and `depthtex0` (`DEPTH_WRITE`).
2. **Barrier Set 1 — Pre-DXR + TLAS/LightGrid Upload:**
   - Upload `g_EmissiveLights`, `g_LightGridCells`, `g_LightGridIndices`, and `g_InstanceMetadata` (`COPY_DEST -> NON_PIXEL_SHADER_RESOURCE`).
   - Build budgeted BLASes + per-frame TLAS + global `UAV` barrier.
   - Transition `colortex1..4`, `depthtex0` to `NON_PIXEL_SHADER_RESOURCE`; `colortex0`, `mod_dlss_*`, `mod_restir[curr]` to `UNORDERED_ACCESS`; `mod_restir[prev]` to `NON_PIXEL_SHADER_RESOURCE`.
3. **Stage B0 (if `DLSS_MODE < 4`) — `GBufferDownsamplePass` (`cs_6_5`):** Representative-texel downsample of native `colortex1..4` + `depthtex0` into internal-res mod guides (`UAV -> NON_PIXEL_SHADER_RESOURCE`).
4. **Stage B1 — `RayQueryLightingPass` (`cs_6_5`, `[numthreads(8,8,1)]`):** Writes `colortex0`, `mod_dlss_roughness`, `mod_dlss_spec_hit_dist`, `mod_restir[curr]`.
5. **Barrier Set 2 — Pre-DLSS-RR:** `colortex0`, `mod_dlss_*` to `NON_PIXEL_SHADER_RESOURCE`; `colortex5` to `UNORDERED_ACCESS`.
6. **Stage C — Streamline DLSS-RR (`sl::kFeatureDLSS_RR`, Preset F):** Tags exact states via `slSetTagForFrame`, evaluates into native `colortex5`.
7. **Barrier Set 3 — Pre-`final.fsh`:** `colortex5` to `PIXEL_SHADER_RESOURCE`; restore Arke descriptor heaps, root signature, and tracked resource states; swap `curr`/`prev` reservoir indices.
8. **Stage D — Arke `final.fsh` (Native Res):** Post-DLSS Option A 16x16 texel snap (`colortex5` + native `colortex3`/`depthtex0`), bloom, auto-exposure, AgX tone mapping, sRGB OETF.

---

## 4. HLSL `cs_6_5` `RayQuery` Root Signature, ABI & Spatial Invariants

All bindings reside in `space0`.

### 4.1 Root Signature Layout

| Root Parameter | Type | HLSL Register | Binding |
| :--- | :--- | :--- | :--- |
| **Param 0** | Root CBV (256-byte aligned) | `b0` | `ConstantBuffer<FrameConstants> g_Frame` |
| **Param 1** | Root SRV (AS) | `t0` | `RaytracingAccelerationStructure g_SceneTLAS` |
| **Param 2** | SRV Descriptor Table (`t1..t13`) | `t1..t5` | `g_Colortex1..4`, `g_DepthTex0` (internal-res guides) |
| | | `t6..t8` | `g_ChunkVertices`, `g_ChunkIndices`, `g_InstanceMetadata` |
| | | `t9` | `StructuredBuffer<EmissiveLight> g_EmissiveLights` (stable-slot pool, cap `16384`) |
| | | `t10` | `StructuredBuffer<DIReservoir> g_PrevReservoirs` |
| | | `t11` | `Texture2D<float4> g_BlockAtlas` |
| | | **`t12`** | **`StructuredBuffer<LightGridCell> g_LightGridCells`** (`32x32x32 = 32,768` cells, 256 KB) |
| | | **`t13`** | **`StructuredBuffer<uint> g_LightGridIndices`** (cap `2,097,152` uint32s, 8 MB) |
| **Param 3** | UAV Descriptor Table (`u0..u3`) | `u0..u3` | `g_OutColor0`, `g_OutRoughness`, `g_OutSpecHitDist`, `g_CurrReservoirs` |
| **Static Samplers** | Point Clamp / Linear Clamp | `s0`, `s1` | `g_PointClamp`, `g_LinearClamp` |

### 4.2 C++ / HLSL Shared Struct ABI

All matrices are row-major and camera-relative. `cameraPos.xyz` and `prevCameraPos.xyz` are absolute world coordinates.

- `FrameConstants` (368 bytes, 16-byte aligned):
  - `0..63`: `float viewProj[16]` (unjittered camera-relative world to clip)
  - `64..127`: `float invViewProj[16]` (unjittered clip to camera-relative world)
  - `128..191`: `float prevViewProj[16]` (previous unjittered camera-relative world to clip)
  - `192..207`: `float cameraPos[4]` (xyz = abs world cam pos, w = nearPlane)
  - `208..223`: `float prevCameraPos[4]` (xyz = prev abs world cam pos, w = farPlane)
  - `224..239`: `float sunDir[4]` (xyz = unit vector toward sun/moon, w = sunAngularRadiusRad)
  - `240..255`: `float sunRadiance[4]` (rgb = linear solar/lunar radiance, w = sunElevationSin)
  - `256..271`: `float skyZenith[4]` (rgb = linear zenith radiance, w = rainStrength)
  - `272..287`: `float skyHorizon[4]` (rgb = linear horizon radiance, w = timeOfDayNorm)
  - `288..295`: `uint32_t renderSize[2]` (internal render width, height)
  - `296..303`: `uint32_t outputSize[2]` (native swapchain width, height)
  - `304..311`: `float jitterPx[2]` (Halton (2,3) offset in pixels)
  - `312..315`: `uint32_t frameIndex`
  - `316..319`: `uint32_t emissiveLightCount` (high-water slot count in `g_EmissiveLights`)
  - `320..323`: `uint32_t depthInverted` (`1` = reverse-Z, `0` = standard-Z)
  - `324..327`: `uint32_t flags` (bit 0: GI, bit 1: ReSTIR, bit 2: Spec, bit 3: TexelSnap, bit 4: LightGrid, bit 5: ResetReservoirs)
  - `328..331`: `uint32_t texelGridDensity` (texels per block, default `16`; `0` = disabled)
  - `332..335`: `uint32_t lightGridCellSize` (world blocks per grid cell, default `8`)
  - `336..347`: `int32_t lightGridOrigin[3]` (world min corner of cell (0,0,0), snapped to multiples of `lightGridCellSize`)
  - `348..351`: `uint32_t lightGridIndexCount` (total active indices in `g_LightGridIndices`, <= 524,288)
  - `352..363`: `uint32_t lightGridDims[3]` (grid cell dimensions, default `32, 32, 32`)
  - `364..367`: `uint32_t _pad0`
- `InstanceMetadata` (32 bytes): `vertexByteOffset`, `indexByteOffset`, `vertexStrideBytes`, `instanceFlags` (bit 0: cutout, bit 1: water, bit 2: entity), `chunkOrigin[3]`, `_pad`.
- `EmissiveLight` (32 bytes):
  - `position[3]`: Absolute world-space emitter origin (aligned via §4.5).
  - `radius`: **Effective influence radius** in world blocks (distance where the smooth attenuation window reaches `0.0`, typically `6..18` blocks; `0.0` marks a freed/inactive slot).
  - `radiance[3]`: Linear HDR emission color * power.
  - `blockTypeId`: Bit 31 = `solidEmitterFlag` (§4.5); bits 0..30 = block ID.
- `LightGridCell` (8 bytes): `offset` (start index in `g_LightGridIndices`), `count` (overlapping emitter count, <= 128).
- `DIReservoir` (32 bytes):
  - `lightIndex`: Stable slot index into `g_EmissiveLights` (`0xFFFFFFFF` = invalid).
  - `targetPdf`: Selected sample target luminance p_hat.
  - `weightSum`: Stores the **normalized unbiased RIS weight** W = (1 / p_hat) * (W_sum / M), ready for direct shading (`contrib * W * vis`). During temporal combine, reconstruct running sum via `w = p_hat * W * M`.
  - `M`: Temporal confidence count, clamped strictly to `kMaxTemporalM = 12.0`.
  - `hitPos[3]`: Camera-relative shading point.
  - `rngState`: Per-pixel RNG state.

### 4.3 DXR 1.1 Instance Masks
- `0x01`: Opaque Terrain (`GEOMETRY_FLAG_OPAQUE`)
- `0x02`: Cutout Foliage (`GEOMETRY_FLAG_NONE`, alpha-tested via `g_BlockAtlas`)
- `0x04`: Water / Transmissive (M4)
- `0x08`: Dynamic Entities (`TRIANGLE_CULL_DISABLE`)

### 4.4 World-Space 3D Light Grid & Reservoir Semantics (v2.1)
- **Symmetric 3D Coverage:** `32 x 32 x 32` cells x `8` blocks/cell = **256 x 256 x 256 blocks** (`+/-128` blocks on X, Y, and Z), matching `R_emitter = 128` identically in all three axes. `lightGridOrigin` snaps to multiples of `8` blocks so cell borders never swim.
- **Outside-Grid Behavior:** Pixels or 1-bounce GI hits outside `[lightGridOrigin, lightGridOrigin + lightGridDims * cellSize)` evaluate `0` local emissive blocklight (no fallback global linear scan) and continue sun/moon direct lighting + sky ambient/GI normally.
- **Stable Slot Allocation & Overflow Policy:**
  - `g_EmissiveLights` uses a **stable free-list slot allocator** (cap `kMaxEmissiveLights = 16384`) so active lights keep their `lightIndex` across frames until unloaded or broken.
  - If >16384 emitters exist within the grid volume, overflow retains highest `power / (distSqToCam + 256.0)` (`Luminance(radiance) * radius^2`), tie-broken by **stable world-space block coordinate hash**, preventing massive distant builds from evicting nearby lanterns/torches.
  - Each active emitter is binned into every cell overlapped by `[pos - radius, pos + radius]`. Per-cell capacity is `kMaxLightsPerCell = 128`; if a cell exceeds 128 lights, it retains the top 128 ranked by **cell-AABB contribution** (`Luminance(radiance) / (distSqToCellAABB + 0.35)`), tie-broken by stable world-space block coordinate hash.
  - Flattened index pool capacity is `kMaxLightGridIndices = 2,097,152` (8 MB). If total binned indices exceed capacity, remaining cells truncate cleanly at the pool limit and log `[LIGHTGRID_OVERFLOW]` once per crossing.
- **Reservoir Rules (No W Clamping):**
  - Clamp **only** `M <= 12.0`. **Never** clamp `W` (no `min(W, 3.5)` or equivalent).
  - **Temporal Reuse Validation:** Before merging `prevR`, validate: (1) `(g_Flags & FEATURE_FLAG_RESET_RESERVOIRS) == 0`, (2) `prevR.lightIndex < g_EmissiveLightCount` and `g_EmissiveLights[prevR.lightIndex].radius > 0.0`, (3) `prevR.lightIndex` is present in the current pixel's `LightGridCell` list, and (4) `dot(deltaP, deltaP) < 0.75`.
  - **Mandatory Reset Conditions (`FEATURE_FLAG_RESET_RESERVOIRS`):** Set on first frame (`frameIndex == 0`), swapchain resize, live `DLSS_MODE` change, camera teleport (`|camPos - prevCamPos| > 16.0` blocks), or Arke shader reload (`[RELOAD_RESET]`).

### 4.5 Unified Block RT Descriptor & Emitter Self-Occlusion Invariant (v2.1)
- A single `GetBlockRTDescriptor(const Block&, const IConstBlockSource*, BlockPos)` is the **sole** authority for `voxelClass` (`0` partial/air, `1` solid full-cube, `2` cutout, `3` water), `opaqueBoxes[]` (BLAS shadow-caster sub-boxes), and `emitterOriginOffset` / `solidEmitterFlag`.
- **Solid Unit-Cube Emitters (`solidEmitterFlag == 1`):** Full-cube emitters (`sea_lantern`, `glowstone`, `froglight`, `shroomlight`, `redstone_lamp`, `copper_bulb`, `jack_o_lantern`, `magma`, `beacon`, `lava`) exist as opaque cubes in the BLAS. `TraceEmitterVisibility` computes the analytical ray-entry distance `tEnter` to the emitter's `[-0.51, +0.51]^3` world cube and traces up to `tMax = max(tEnter - 0.015, 0.02)` (returning `1.0` if `tEnter <= 0.03`), preventing both self-shadowing and light leaks through adjacent walls.
- **Composite Non-Cube Emitters:** `torch`, `candle`, `campfire`, `lantern`, and `soul_lantern` emit only their non-glowing structural sub-boxes (wood sticks, wax bases, campfire logs, thin iron lantern caps) with `emitterOriginOffset` guaranteed outside those boxes by at least `0.08` blocks.
- **Zero-Box Full-Body Emitters (Intentional):** `end_rod`, `fire`, `portal`, `conduit`, `amethyst`, `sea_pickle`, `glow_lichen`, and `cave_vines` emit **zero** opaque BLAS boxes and intentionally cast no shadows so their 360-degree blocklight never self-occludes.

### 4.6 Aligned Spatial Radii & Pool Budgets (v2.1)
All streaming, emitter, and eviction cutoffs must obey:
R_emitter <= R_stream and R_evict >= R_stream + 96 blocks.
- **Default Radii:** `R_stream = 128 blocks` (8 chunks XZ, ~201 columns), `R_emitter = 128 blocks` (matches half-width of 256^3 Light Grid), `R_evict = 256 blocks` (16 chunks).
- **Re-Derived GPU Pool Sizing (for ~2.5x streamed columns vs M3.17):**
  - `ChunkGeometryPool`: **256 MB** vertex pool, **128 MB** index pool, **24 MB** triple-buffered staging ring.
  - `AccelerationStructureManager`: `maxTlasInstances = 16,384` (expected ~1,600–3,500 active instances at `R_stream = 128`), `maxBlasBuildsPerFrame = 24`, `maxScratchBytesPerFrame = 16 MB`.

### 4.7 HLSL `cs_6_5` Performance Rules & Per-Pixel Ray Budget Gate (v2.1)
- **Per-Pixel Ray Budget Gate (worst-case <= 6 rays/pixel):**
  - **Sky Early-Out:** `WaveActiveAllTrue` sky check exits the wave with **0 rays**.
  - **Direct Sun/Moon:** **0 rays** when `dot(N, sunDir) <= 0.0`, else **1 shadow ray**.
  - **Local Emissive DI (Light Grid):** Scan up to `min(cell.count, 128)` candidates; shade top **4 deterministic hard-shadowed lights** (4 shadow rays) + **1 ReSTIR RIS light** over remaining cell candidates (1 shadow ray) = **max 5 DI shadow rays/pixel**.
  - **1-Bounce Diffuse GI:** **1 bounce ray/pixel** (`FEATURE_FLAG_GI`); bounce hit evaluates sun shadow (0–1 ray if `N_hit·L > 0`) + local Light Grid unshadowed emissive lookup (0 extra rays).
  - **Specular Reflections:** **0 rays** when `roughness > 0.65`, else **1 GGX reflection ray/pixel** (`FEATURE_FLAG_SPEC`).
- **Mandatory HLSL Coding Invariants:**
  - Prefer `rsqrt`, `rcp`, and algebraic powers over transcendentals (`pow`/`sqrt`/divisions) in per-pixel loops.
  - Never hold two live `RayQuery` objects simultaneously (single-scoped `RayQuery` per helper).
  - Shadow rays must use `RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES`.

---

## 5-10. Preserved Invariants & Re-Baslining Note
- **§5 Halton (2,3) Jitter & Unjittered Motion Vectors:** `unjitteredUv = (px + 0.5 - jitterPx) / renderSize`; `colortex4 = prevUvD3D - currUvD3D`.
- **§6 Arke / Iris Interop:** Zero `shadow*` refs; `#ifdef IS_ARKE` guards; 36 GLSL passes validated via `glslangValidator`.
- **§7 Universal 16x16 Texel-Snap Identity:** Post-DLSS Option A world-space texel snap in `final.fsh` (`texture(colortex5, snapUv)` with depth/normal edge rejection); `colortex3.a = 1.0` suppresses snap on dynamic entities.
- **§8-§10 Verification, Re-Baslining & Milestones:** M1/M2 `.agents/perf/baselines.json` gates were captured at `R_stream = 80` without the Light Grid. **M3.18 must capture and lock a new `m3_18_baseline`** via `mTimestampHeap` (including worst-case dense sea-lantern hall) before gating further M3 (two-layer cube clouds, sky/twilight sync) and M4 (16x16 water + tinted shadows) work.