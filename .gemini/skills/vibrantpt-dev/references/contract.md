# VibrantPT Architecture & Interface Contract (`CONTRACT.md`)

> **Status:** Authoritative Cross-Component Specification — **Active Implementation & Autonomous Refinement Phase**  
> **Scope:** `/mod` (C++20 legacy-loader / D3D12 / Streamline), `/mod/shaders` (HLSL `cs_6_5` `RayQuery`), `/shaderpack` (RenderDragon / Iris GLSL), and `/.agents` (Orchestrator & Autonomous Verification/Research/Performance Subagents)

This document locks down every binary interface, resource format, D3D12 barrier transition, root signature binding, mathematical convention, visual target, performance budget, and autonomous agent workflow shared across VibrantPT. Any change to a buffer layout, root parameter, or coordinate convention **must** be updated here first and mirrored simultaneously across C++, HLSL, and GLSL.

---

## 1. Monorepo Layout & Ownership Boundaries

```text
VibrantPT/
├── CONTRACT.md                  # Authoritative ABI, buffer formats, barriers, visual target, and agent rules
├── tools/
│   └── verify_capture.py        # Standalone CLI for dropout/flicker/NaN/log/frametime pass-fail gates
├── .agents/
│   ├── milestones.md            # Locked major milestones (M1–M4)
│   ├── scouting/
│   │   └── feature_matrix.md    # Reference shaderpack & Minecraft RT feature mapping
│   ├── perf/                    # Versioned frametime baselines (baselines.json) & regression/bake-off reports
│   └── agents/
│       ├── orchestrator.md
│       ├── build-shader-verifier.md
│       ├── visual-verifier.md
│       ├── perf-optimizer.md
│       └── rt-researcher.md
├── mod/                         # C++20 legacy-loader client companion mod (xmake, clang-cl)
│   ├── xmake.lua
│   ├── manifest.json
│   ├── src/                     # D3D12/RenderDragon hooks, Halton jitter, DXR 1.1 AS manager, Streamline DLSS-RR, capture & GPU timestamps
│   └── shaders/                 # Native HLSL cs_6_5 RayQuery compute shaders (.hlsl / .hlsli) + emissive_palette.hlsli
└── shaderpack/                  # Clean-slate RenderDragon/Iris shaderpack (16x16 texel-snapped Rethinking Voxels aesthetic)
    └── shaders/
        ├── shaders.properties   # Buffer formats, resolution decoupling, shadow pass disabled
        ├── lib/                 # Shared GLSL helpers (sRGB EOTF, LabPBR packing, motion vectors)
        ├── gbuffers_terrain.*
        ├── gbuffers_entities.*
        ├── gbuffers_hand.*
        ├── gbuffers_water.*
        ├── gbuffers_skybasic.*
        ├── gbuffers_textured.*
        └── final.fsh            # Native-res bloom, auto-exposure, AgX tone mapping, sRGB OETF
```

### Component Responsibilities

| Component | Owned Responsibilities | Explicitly Forbidden |
| :--- | :--- | :--- |
| **`/mod` (C++20 / D3D12)** | Hook D3D12 device/command list around RenderDragon passes; build/compact per-chunk DXR 1.1 BLAS on async compute + per-frame TLAS; inject Halton `(2,3)` jitter; manage barriers; dispatch `RayQuery` CS; execute `sl::kFeatureDLSS_RR`; restore RenderDragon D3D12 state; expose non-invasive diagnostic capture and GPU timestamp telemetry. | No tone mapping, bloom, or G-buffer shading in C++; no altering `colortex0..5` channel meanings. |
| **`/mod/shaders` (HLSL `cs_6_5`)** | Evaluate direct sun shadows, 16×16 texel-snapped ReSTIR DI emissive block lights, 1-bounce diffuse GI, tinted shadows, and grid-locked specular/water reflections via `RayQuery`; populate `colortex0`, `mod_dlss_roughness`, `mod_dlss_spec_hit_dist`, and `g_CurrReservoirs`. | No temporal accumulation/denoising on final radiance (`colortex0` must remain noisy 1-spp/low-spp linear HDR for DLSS-RR). |
| **`/shaderpack` (RenderDragon / Iris GLSL)** | Output clean unlit G-buffer guide textures (`colortex1..4`, `depthtex0`) at internal render resolution; render 16×16 grid-locked water normals and two-layer cube clouds; perform native-resolution post-processing (`final.fsh`) on `colortex5`. | **NO `shadow` pass**, **NO built-in TAA**, **NO spatial or temporal denoiser** in GLSL. |
| **`/.agents` (Orchestrator & Subagents)** | Execute milestone-driven implementation loops; research Minecraft RT implementations and port `../Revox` colors; compile/validate shaders and C++; autonomously inspect live game output in Creative world `"test"` for visual bugs; monitor cross-version frametime health and audit math/algorithm performance. | No silently bypassing `CONTRACT.md` ABI rules; no declaring a milestone complete without passing build, visual, **and** performance gates. |

---

## 2. Render Target & Buffer Contract

### 2.1 Resolution Domains
- **Internal Render Resolution ($W_{\text{in}} \times H_{\text{in}}$):** Queried from NVIDIA Streamline via `slDLSSDGetOptimalSettings` for the active quality preset (**default: Balanced `sl::DLSSMode::eBalanced` ($1.7\times$), with Performance `sl::DLSSMode::eMaxPerformance` ($2.0\times$) recommended for 4K on RTX 4070 Super**) and native swapchain size ($W_{\text{out}} \times H_{\text{out}}$).
- **Native Swapchain Resolution ($W_{\text{out}} \times H_{\text{out}}$):** Swapchain backbuffer dimensions.

### 2.2 Shaderpack & Auxiliary Buffer Specification

| Buffer Name | Iris `shaders.properties` | `DXGI_FORMAT` | Resolution | Producer | Consumer(s) | Streamline `sl::BufferType` | Channel Semantics |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`colortex0`** | `RGBA16F` | `DXGI_FORMAT_R16G16B16A16_FLOAT` *(mod injects `ALLOW_UNORDERED_ACCESS`)* | Internal | `RayQuery` CS (`u0`) | DLSS-RR | `kBufferTypeScalingInputColor` | `.rgb`: Noisy linear HDR radiance (Rec.709 linear, pre-exposure, 16×16 texel-snapped per §7).<br>`.a`: `1.0` valid geometry, `0.0` sky. |
| **`colortex1`** | `RGBA8` | `DXGI_FORMAT_R8G8B8A8_UNORM` | Internal | `gbuffers_*` | `RayQuery` (`t1`), DLSS-RR | `kBufferTypeAlbedo` | `.rgb`: Linear unlit diffuse albedo (exact sRGB EOTF applied in G-buffer, clamped `[0.02, 0.99]`).<br>`.a`: 8-bit packed Material/Emissive flags (see §2.3). |
| **`colortex2`** | `RGBA8` | `DXGI_FORMAT_R8G8B8A8_UNORM` | Internal | `gbuffers_*` | `RayQuery` (`t2`), DLSS-RR (`kBufferTypeSpecularAlbedo` reads `.rgb`) | `kBufferTypeSpecularAlbedo` | `.rgb`: Linear specular albedo $F_0$ (`0.04` dielectric default, `0.02` water, LabPBR metal tint if present).<br>`.a`: Linear perceptual roughness $r \in [0.02, 1.0]$ ($\alpha = r^2$ applied in `brdf.hlsli` and DLSS-RR). |
| **`colortex3`** | `RGBA16F` | `DXGI_FORMAT_R16G16B16A16_FLOAT` | Internal | `gbuffers_*` | `RayQuery` (`t3`, read-only), DLSS-RR (`kBufferTypeNormals` reads `.rgb`) | `kBufferTypeNormals` | `.rgb`: Unit-length world-space shading normal (Minecraft RH: `+X` East, `+Y` Up, `+Z` South).<br>`.a`: `0.0` for static terrain/water/hand, `1.0` for dynamic moving entities (`gbuffers_entities.fsh`, suppresses world-grid texel snap); specular hit distance lives solely in `mod_dlss_spec_hit_dist`. |
| **`colortex4`** | `RG16F` | `DXGI_FORMAT_R16G16_FLOAT` | Internal | `gbuffers_*` | `RayQuery` (`t4`), DLSS-RR | `kBufferTypeMotionVectors` | `.rg`: Unjittered 2D screen-space motion vector `prevUvD3D - currUvD3D` in normalized D3D12 UV space (`+X` right, `+Y` down; `[-1, 1]`), including entity velocity. |
| **`colortex5`** | `RGBA16F` | `DXGI_FORMAT_R16G16B16A16_FLOAT` *(mod injects `ALLOW_UNORDERED_ACCESS \| ALLOW_RENDER_TARGET`)* | Native Swapchain | DLSS-RR | `final.fsh` (`uniform sampler2D colortex5`) | `kBufferTypeScalingOutputColor` | `.rgb`: Denoised, upscaled linear HDR radiance at native resolution.<br>`.a`: `1.0`. |
| **`depthtex0`** | Depth32F | `DXGI_FORMAT_R32_TYPELESS` (DSV `D32_FLOAT`, SRV `R32_FLOAT`) | Internal | `gbuffers_*` | `RayQuery` (`t5`), DLSS-RR | `kBufferTypeDepth` | Hardware depth buffer. `depthInverted` (`1` for reverse-Z, `0` for standard-Z) is plumbed to both `FrameConstants` and `sl::Constants`. |
| **`mod_dlss_roughness`** *(Mod Aux)* | *(Not exposed to Iris)* | `DXGI_FORMAT_R8_UNORM` | Internal | `RayQuery` CS (`u1`) | DLSS-RR | `kBufferTypeRoughness` | Copied from `colortex2.a` during `RayQuery` CS so DLSS-RR uses `DLSSDNormalRoughnessMode::eUnpacked` with zero extra fullscreen pass. |
| **`mod_dlss_spec_hit_dist`** *(Mod Aux)* | *(Not exposed to Iris)* | `DXGI_FORMAT_R16_FLOAT` | Internal | `RayQuery` CS (`u2`) | DLSS-RR | `kBufferTypeSpecularHitDistance` | World-space specular ray hit distance in blocks (`0.0` on miss). |
| **`mod_restir_reservoirs[2]`** *(Mod Aux)* | *(Not exposed to Iris)* | StructuredBuffer (`32 B/px`) | Internal | `RayQuery` CS (`u3`) | `RayQuery` CS (`t10`, next frame) | *(N/A)* | Ping-pong temporal ReSTIR DI reservoirs (`DIReservoir`, 32 bytes per pixel). |

### 2.3 `colortex1.a` Material & Emissive Bitfield (`8-bit UNORM`)

Encoded in GLSL as `float(flags) / 255.0` and decoded in HLSL as `uint flags = (uint)round(colortex1.a * 255.0);`:

| Bits | Mask | Constant Name | Semantics |
| :--- | :--- | :--- | :--- |
| `0..3` | `0x0F` | `MAT_EMISSIVE_TIER_MASK` | `0` = non-emissive; `1..15` = 15-tier `../Revox` emissive radiance palette (`mod/shaders/emissive_palette.hlsli`, mirrored per-block in `mod/src/EmissivePalette.h`). |
| `4` | `0x10` | `MAT_FLAG_FOLIAGE_CUTOUT` | Double-sided / thin foliage translucency (leaves, grass, vines). |
| `5` | `0x20` | `MAT_FLAG_WATER_TRANSMISSIVE` | Water, ice, and stained glass surfaces. |
| `6` | `0x40` | `MAT_FLAG_FIRST_PERSON_HAND` | First-person view-model hand/held-item mask. |
| `7` | `0x80` | `MAT_FLAG_SKY_UNLIT` | Sky / unlit bypass (skip ray lighting; `colortex0.a = 0.0`). |

---

## 3. Frame Execution Order & `D3D12_RESOURCE_BARRIER` State Machine

All rendering passes on a frame execute on Bedrock/RenderDragon's Direct Graphics Command Queue (`D3D12_COMMAND_LIST_TYPE_DIRECT`), synchronized via fence against the Mod's Async Compute Queue (`D3D12_COMMAND_LIST_TYPE_COMPUTE`) used for chunk BLAS builds/compactions.

### 3.1 Stage-by-Stage Execution & Resource States

| Stage | Description | `colortex0` | `colortex1`, `colortex2`, `colortex4` | `colortex3` | `colortex5` | `depthtex0` | `mod_dlss_*` | `mod_restir[curr / prev]` |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Stage A** | RenderDragon G-Buffer Passes (`gbuffers_terrain`, `entities`, `hand`, `water`, `skybasic`, `textured`) | `NON_PIXEL_SHADER_RESOURCE` | `RENDER_TARGET` | `RENDER_TARGET` | `PIXEL_SHADER_RESOURCE` | `DEPTH_WRITE` | `NON_PIXEL_SHADER_RESOURCE` | `prev`: `UNORDERED_ACCESS` (from N-1)<br>`curr`: `NON_PIXEL_SHADER_RESOURCE` |
| **Barrier Set 1** | **Pre-DXR Transitions** + Async BLAS Fence Wait + TLAS Build & `UAV` Barrier | `-> UNORDERED_ACCESS` | `-> NON_PIXEL_SHADER_RESOURCE` | `-> NON_PIXEL_SHADER_RESOURCE` | *(Unchanged)* | `-> NON_PIXEL_SHADER_RESOURCE` | `-> UNORDERED_ACCESS` | `curr -> UNORDERED_ACCESS`<br>`prev -> NON_PIXEL_SHADER_RESOURCE` |
| **Stage B** | Mod `cs_6_5` `RayQuery` Lighting Dispatch (`[numthreads(8,8,1)]`) | `UNORDERED_ACCESS` (`u0`) | `NON_PIXEL_SHADER_RESOURCE` (`t1,t2,t4`) | `NON_PIXEL_SHADER_RESOURCE` (`t3`) | *(Idle)* | `NON_PIXEL_SHADER_RESOURCE` (`t5`) | `UNORDERED_ACCESS` (`u1,u2`) | `curr`: `UNORDERED_ACCESS` (`u3`)<br>`prev`: `NON_PIXEL_SHADER_RESOURCE` (`t10`) |
| **Barrier Set 2** | **Pre-DLSS-RR Transitions** (UAVs -> `NON_PIXEL_SHADER_RESOURCE`, `colortex5` -> `UAV`) | `-> NON_PIXEL_SHADER_RESOURCE` | *(Remain `NON_PIXEL_SHADER_RESOURCE`)* | *(Remain `NON_PIXEL_SHADER_RESOURCE`)* | `-> UNORDERED_ACCESS` | *(Remain `NON_PIXEL_SHADER_RESOURCE`)* | `-> NON_PIXEL_SHADER_RESOURCE` | *(Remain in place until next frame)* |
| **Stage C** | `slSetConstants` + `slDLSSDSetOptions` + `slSetTagForFrame` + `slEvaluateFeature(sl::kFeatureDLSS_RR)` | `kBufferTypeScalingInputColor` | `kBufferTypeAlbedo`, `SpecularAlbedo`, `MotionVectors` | `kBufferTypeNormals` | `kBufferTypeScalingOutputColor` | `kBufferTypeDepth` | `kBufferTypeRoughness`, `SpecularHitDistance` | *(Not tagged)* |
| **Barrier Set 3** | **Pre-`final.fsh` Transitions** + Restore RenderDragon Descriptor Heaps & Root Signature | *(Restored/Idle)* | *(Restored per RenderDragon tracker)* | *(Restored per RenderDragon tracker)* | `-> PIXEL_SHADER_RESOURCE` | *(Restored per RenderDragon tracker)* | *(Remain `NON_PIXEL_SHADER_RESOURCE`)* | *(Swap `curr`/`prev` indices)* |
| **Stage D** | RenderDragon `final.fsh` (Native Swapchain Res) -> Swapchain RTV | *(Unused)* | *(Unused)* | *(Unused)* | `PIXEL_SHADER_RESOURCE` | *(Unused)* | *(Unused)* | *(Unused)* |

### 3.2 Critical Streamline & D3D12 Rules
1. **Exact `sl::Resource::state` Reporting:** Every `sl::Resource` passed to `slSetTagForFrame()` (with `sl::PreferenceFlags::eUseFrameBasedResourceTagging`) must carry the **exact** `D3D12_RESOURCE_STATES` value the resource holds at `slEvaluateFeature()` time (from Barrier Set 2 above).
2. **`colortex3` Read-Only Normals:** `colortex3` stays `NON_PIXEL_SHADER_RESOURCE` (`t3`) across Stage B and Stage C; specular ray hit distance is written solely to `mod_dlss_spec_hit_dist` (`u2`), eliminating any R/W UAV dependency on normals.
3. **RenderDragon State Preservation:** Before Stage B/C mutates D3D12 command list state (`SetDescriptorHeaps`, `SetComputeRootSignature`, `SetPipelineState`), `/mod` must restore RenderDragon's active SRV/CBV/UAV descriptor heaps and graphics root signature in Barrier Set 3 prior to Stage D (`final.fsh`).
4. **Streamline `DLSSDOptions` & `sl::Constants`:**
   - `DLSSDOptions::mode = sl::DLSSMode::eBalanced` (default; configurable to `eMaxPerformance` / `eMaxQuality` / `eDLAA`)
   - `DLSSDOptions::normalRoughnessMode = sl::DLSSDNormalRoughnessMode::eUnpacked`
   - `DLSSDOptions::colorBuffersHDR = sl::Boolean::eTrue`
   - `DLSSDOptions::worldToCameraView` & `cameraViewToWorld`: Row-major $4 \times 4$ view and inverse-view matrices matching `colortex3` world-space normals.
   - `sl::Constants::cameraViewToClip`: **Unjittered** row-major projection matrix.
   - `sl::Constants::jitterOffset`: Sub-pixel Halton jitter in **pixel units** (`jitterPx.x`, `jitterPx.y`).
   - `sl::Constants::mvecScale`: `{ 1.0f, 1.0f }` (because `colortex4` outputs normalized `[-1, 1]` UV deltas).
   - `sl::Constants::cameraMotionIncluded = sl::Boolean::eTrue`, `sl::Constants::motionVectors3D = sl::Boolean::eFalse`, `sl::Constants::motionVectorsJittered = sl::Boolean::eFalse`.
   - `sl::Constants::depthInverted`: Matches `FrameConstants.depthInverted`.
5. **Non-Invasive Diagnostic Capture:** When autonomous visual verification (§8) requests a frame or G-buffer dump, readback copies (`CopyTextureRegion` to a staging buffer) must transition the target back to its exact prior state before resuming the pipeline so capture never masks or introduces a barrier bug.
6. **Lightweight GPU Timestamp Instrumentation:** `/mod` maintains a ring-buffered `D3D12_QUERY_HEAP_TYPE_TIMESTAMP` heap (with double-buffered readback, zero CPU stalls) bracketing TLAS build, Stage B (`RayQuery` CS), Stage C (DLSS-RR), and Stage D (`final.fsh`). Elapsed milliseconds must be computed in double precision via `deltaTicks / (double)queueFrequency * 1000.0` (`ID3D12CommandQueue::GetTimestampFrequency`), with optional `ID3D12Device::SetStablePowerState(TRUE)` during dedicated benchmark runs (`perf-optimizer`, §9).

---

## 4. HLSL `cs_6_5` `RayQuery` Root Signature & Constant Buffer ABI

All bindings reside in register space `space0`.

### 4.1 Root Signature Layout

| Root Parameter | Type | HLSL Register | C++ / Shader Binding |
| :--- | :--- | :--- | :--- |
| **Param 0** | Root CBV (256-byte placement aligned) | `b0` | `ConstantBuffer<FrameConstants> g_Frame` |
| **Param 1** | Root SRV (Acceleration Structure) | `t0` | `RaytracingAccelerationStructure g_SceneTLAS` |
| **Param 2** | SRV Descriptor Table (`t1..t11`) | `t1` | `Texture2D<float4> g_Colortex1` (Diffuse Albedo + Flags) |
| | | `t2` | `Texture2D<float4> g_Colortex2` ($F_0$ + Linear Perceptual Roughness) |
| | | `t3` | `Texture2D<float4> g_Colortex3` (World-Space Normal, read-only) |
| | | `t4` | `Texture2D<float2> g_Colortex4` (Motion Vectors) |
| | | `t5` | `Texture2D<float> g_DepthTex0` (Hardware Depth) |
| | | `t6` | `ByteAddressBuffer g_ChunkVertices` (Pooled BLAS vertex pool) |
| | | `t7` | `ByteAddressBuffer g_ChunkIndices` (Pooled BLAS index pool) |
| | | `t8` | `StructuredBuffer<InstanceMetadata> g_InstanceMetadata` |
| | | `t9` | `StructuredBuffer<EmissiveLight> g_EmissiveLights` |
| | | `t10` | `StructuredBuffer<DIReservoir> g_PrevReservoirs` |
| | | `t11` | `Texture2D<float4> g_BlockAtlas` (Cutout alpha + hit-point albedo) |
| **Param 3** | UAV Descriptor Table (`u0..u3`) | `u0` | `RWTexture2D<float4> g_OutColor0` (`colortex0`) |
| | | `u1` | `RWTexture2D<unorm float> g_OutRoughness` (`mod_dlss_roughness`) |
| | | `u2` | `RWTexture2D<float> g_OutSpecHitDist` (`mod_dlss_spec_hit_dist`) |
| | | `u3` | `RWStructuredBuffer<DIReservoir> g_CurrReservoirs` |
| **Static Sampler 0** | `D3D12_FILTER_MIN_MAG_MIP_POINT`, `CLAMP` | `s0` | `SamplerState g_PointClamp` |
| **Static Sampler 1** | `D3D12_FILTER_MIN_MAG_MIP_LINEAR`, `CLAMP` | `s1` | `SamplerState g_LinearClamp` |

### 4.2 C++ / HLSL Shared Struct ABI

All matrices are **row-major** on the C++ side (`row_major float4x4` in HLSL and `DirectX::XMFLOAT4X4` in C++).

> **Camera-Relative Precision Invariant:** `FrameConstants::viewProj`, `invViewProj`, `prevViewProj`, `g_SceneTLAS` instance transforms, `InstanceMetadata::chunkOrigin`, and all `RayQuery` ray origins operate in **camera-relative world space** (camera at `(0,0,0)` with unrotated world axes) to preserve float32 precision far from world origin. `FrameConstants::cameraPos.xyz` and `prevCameraPos.xyz` retain absolute world positions for rebasing `EmissiveLight` entries, temporal ReSTIR history, and world-locked texel snapping (§7).

```cpp
// Mirrored in mod/src/.../ContractABI.h and mod/shaders/contract_abi.hlsli
struct alignas(16) FrameConstants {
    float    viewProj[16];          // Unjittered camera-relative world -> clip (row-major)
    float    invViewProj[16];       // Unjittered clip -> camera-relative world (row-major)
    float    prevViewProj[16];      // Previous frame unjittered camera-relative world -> clip
    float    cameraPos[4];          // xyz = absolute world camera position, w = nearPlane
    float    prevCameraPos[4];      // xyz = previous absolute world camera position, w = farPlane
    float    sunDir[4];             // xyz = unit vector toward sun/moon, w = sunAngularRadiusRad
    float    sunRadiance[4];        // rgb = linear direct solar/lunar radiance, w = sunElevationSin
    float    skyZenith[4];          // rgb = linear zenith radiance, w = rainStrength
    float    skyHorizon[4];         // rgb = linear horizon radiance, w = timeOfDayNorm
    uint32_t renderSize[2];         // Internal render width, height
    uint32_t outputSize[2];         // Native swapchain width, height
    float    jitterPx[2];           // Halton (2,3) offset in pixels [-0.5, +0.5)
    uint32_t frameIndex;            // Monotonic frame counter
    uint32_t emissiveLightCount;    // Active entries in g_EmissiveLights
    uint32_t depthInverted;         // 1 = reverse-Z (1 near, 0 far), 0 = standard-Z (0 near, 1 far)
    uint32_t flags;                 // Bit 0: GI, Bit 1: ReSTIR, Bit 2: Specular, Bit 3: Texel-Snapped Lighting (§7)
    uint32_t texelGridDensity;      // Texels per block for §7 snapping (default 16; 0 = disabled)
    uint32_t _pad[1];               // Pad to 16-byte multiple (total 336 bytes)
};

struct InstanceMetadata {           // 32 bytes (indexed by InstanceID())
    uint32_t vertexByteOffset;      // Byte offset into g_ChunkVertices
    uint32_t indexByteOffset;       // Byte offset into g_ChunkIndices
    uint32_t vertexStrideBytes;     // Vertex stride (e.g., 24 bytes: pos3f, uv2f, normal_flags4u8)
    uint32_t instanceFlags;         // Bit 0: cutout foliage, Bit 1: water, Bit 2: entity
    float    chunkOrigin[3];        // World-space origin of subchunk / entity
    uint32_t _pad;
};

struct EmissiveLight {              // 32 bytes
    float    position[3];           // World-space block center
    float    radius;                // Effective attenuation radius in blocks
    float    radiance[3];           // Linear HDR emission color * power
    uint32_t blockTypeId;           // Material / emitter classification
};

struct DIReservoir {                // 32 bytes per pixel
    uint32_t lightIndex;            // Index into g_EmissiveLights (0xFFFFFFFF = invalid)
    float    targetPdf;             // Selected sample target luminance p_hat
    float    weightSum;             // Reservoir W_sum / final unbiased weight W
    float    M;                     // Confidence weight (capped at M_max = 20)
    float    hitPos[3];             // World-space sample point for visibility/Jacobian check
    uint32_t rngState;              // Per-pixel PCG/XORShift seed
};
```

### 4.3 DXR 1.1 Instance Masks & `RayQuery` Traversal Rules

| Instance Group | Instance Mask | `D3D12_RAYTRACING_GEOMETRY_FLAGS` | `RayQuery` Handling |
| :--- | :--- | :--- | :--- |
| **Opaque Terrain** | `0x01` | `D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE` | Committed automatically in hardware; no AnyHit evaluation. |
| **Cutout Foliage** | `0x02` | `D3D12_RAYTRACING_GEOMETRY_FLAG_NONE` | `RayQuery<RAY_FLAG_NONE>` loops `while (q.Proceed())` on `CANDIDATE_NON_OPAQUE_TRIANGLE`: fetches UVs from `g_ChunkIndices`/`g_ChunkVertices` via `CandidateInstanceID()` + `CandidatePrimitiveIndex()`, samples `g_BlockAtlas.SampleLevel(g_PointClamp, uv, 0).a`, calls `q.CommitNonOpaqueTriangleHit()` if `alpha >= 0.5`. |
| **Water / Transmissive** | `0x04` | `D3D12_RAYTRACING_GEOMETRY_FLAG_NONE` | Excluded from opaque shadow rays (`mask = 0x01 \| 0x02 \| 0x08`) or evaluated for tinted shadows/caustics per M4 bake-off; included in specular reflection rays when origin is outside water. |
| **Dynamic Entities** | `0x08` | `D3D12_RAYTRACING_GEOMETRY_FLAG_NONE` (or `OPAQUE`) | Included in shadow & reflection masks (`0x0B`). |

- **Shadow Rays:** Use `RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH` when tracing `0x01 | 0x08` only, or `RAY_FLAG_NONE` with early abort on commit when `0x02` cutout foliage is included.
- **GI / Reflection Rays:** Trace `0x01 | 0x02 | 0x08` with `RAY_FLAG_NONE` (closest hit); compute hit point shading via `InstanceMetadata` + `g_ChunkVertices` + `g_BlockAtlas`.

---

## 5. Halton `(2,3)` Camera Jitter & Unjittered Motion Vector Math

### 5.1 Deterministic Halton `(2,3)` Sequence

- **Phase Length $N$:** Scales with the upscaling ratio to guarantee full sub-pixel coverage at native display resolution:
  $$N = \operatorname{clamp}\left(\left\lceil 8 \cdot \left(\frac{W_{\text{out}}}{W_{\text{in}}}\right)^2 \right\rceil, \; 8, \; 64\right)$$
  *(Examples: DLAA $1.0\times \Rightarrow N=8$; DLSS Quality $1.5\times \Rightarrow N=18$; DLSS Balanced $1.7\times \Rightarrow N=24$; DLSS Performance $2.0\times \Rightarrow N=32$.)*
- **Sample Index (1-based):** `idx = (frameIndex % N) + 1` (avoids `(0,0)` on index 0).
- **Pixel Jitter Offset `jitterPx`:**
  $$\text{jitterPx}.x = \operatorname{VanDerCorput}(\text{idx}, 2) - 0.5 \in [-0.5, +0.5)$$
  $$\text{jitterPx}.y = \operatorname{VanDerCorput}(\text{idx}, 3) - 0.5 \in [-0.5, +0.5)$$
  where $+x$ shifts right in screen pixels and $+y$ shifts down in D3D12 screen pixels.

### 5.2 Projection Matrix Injection

In OpenGL / Iris right-handed clip space ($+Y$ up, $-Z$ forward, $w_{\text{clip}} = -z_{\text{view}}$):
$$\text{ndcJitter}_x = \frac{2.0 \cdot \text{jitterPx}.x}{W_{\text{in}}}, \qquad \text{ndcJitter}_y = \frac{-2.0 \cdot \text{jitterPx}.y}{H_{\text{in}}}$$
Because $x_{\text{ndc}} = x_{\text{clip}} / (-z_{\text{view}})$, adding $\text{ndcJitter}$ to NDC adds $-\text{ndcJitter}$ to column 2 of the column-major projection matrix $P_{\text{gl}}$ (row-major $P_{\text{dx}}$ row 2 has $+$/$-$ according to $+Z$ forward):
$$P_{\text{gl}}[2][0] \mathrel{-}= \text{ndcJitter}_x, \qquad P_{\text{gl}}[2][1] \mathrel{-}= \text{ndcJitter}_y$$

> **Critical Invariant:** `sl::Constants::cameraViewToClip` and `FrameConstants::viewProj` / `invViewProj` / `prevViewProj` **MUST remain unjittered**. Only `sl::Constants::jitterOffset = { jitterPx.x, jitterPx.y }` and `FrameConstants::jitterPx` carry the jitter offset. When reconstructing camera-relative position from hardware `depthtex0` in the `RayQuery` compute shader, compensate explicitly for the jittered rasterization sample before multiplying by unjittered `invViewProj`:
> $$\text{unjitteredUv} = \frac{\text{px} + 0.5 - \text{jitterPx}}{(W_{\text{in}}, H_{\text{in}})}$$

### 5.3 Unjittered Motion Vectors (`colortex4`)

Computed analytically in G-buffer shaders using **unjittered** current and previous view-projection matrices (never derived from jittered clip positions):
1. Compute `currPosWorld` and `prevPosWorld`:
   - Static terrain (`gbuffers_terrain`, `gbuffers_water`): `prevPosWorld = currPosWorld` (camera-relative offset `currPosFeet + cameraPosition - previousCameraPosition`).
   - Dynamic entities (`gbuffers_entities`): `prevPosWorld = prevModelMatrix * prevLocalPos` (using entity velocity / previous bone/model transform).
   - First-person hand (`gbuffers_hand`): `prevPosCameraSpace = currPosCameraSpace` (hand tracks camera rigidly unless swing animation delta is provided), yielding near-zero screen-space velocity so DLSS-RR does not ghost the held item against moving terrain.
2. Project with **unjittered** matrices into NDC $[-1, 1]^2$:
   $$\text{currNdc} = \frac{\text{currClipUnjittered}.xy}{\text{currClipUnjittered}.w}, \qquad \text{prevNdc} = \frac{\text{prevClipUnjittered}.xy}{\text{prevClipUnjittered}.w}$$
3. Convert OpenGL NDC ($+Y$ up) to D3D12 UV space ($+Y$ down, $[0, 1]^2$):
   $$\text{currUvD3D} = \left( 0.5 \cdot \text{currNdc}.x + 0.5, \; 0.5 - 0.5 \cdot \text{currNdc}.y \right)$$
   $$\text{prevUvD3D} = \left( 0.5 \cdot \text{prevNdc}.x + 0.5, \; 0.5 - 0.5 \cdot \text{prevNdc}.y \right)$$
4. Write `colortex4.rg`:
   $$\text{colortex4.rg} = \text{prevUvD3D} - \text{currUvD3D}$$
   With `sl::Constants::mvecScale = { 1.0f, 1.0f }`, Streamline maps `currUvD3D + colortex4.rg -> prevUvD3D` directly.

---

## 6. RenderDragon / Iris Shaderpack Interop Rules

1. **`shaders.properties` Directives:**
   - Declare exact formats: `format.colortex0=RGBA16F`, `format.colortex1=RGBA8`, `format.colortex2=RGBA8`, `format.colortex3=RGBA16F`, `format.colortex4=RG16F`, `format.colortex5=RGBA16F`.
   - Disable shadow map allocation/passes (`shadowMapResolution=1` or `shadow.enabled=false` per RenderDragon support; **zero** `shadow.*` shader files in `/shaderpack`).
   - Enable `separateHardwareSamplers=true` / `oldLighting=false` so vanilla lightmap/AO shading is not baked into `colortex1.rgb` unlit albedo.
2. **Resolution Decoupling:**
   - `gbuffers_*` and `colortex0..4` + `depthtex0` run at Internal Render Resolution ($W_{\text{in}} \times H_{\text{in}}$).
   - `colortex5` and `final.fsh` run at Native Swapchain Resolution ($W_{\text{out}} \times H_{\text{out}}$).
   - `final.fsh` samples `colortex5` (already denoised and upscaled by DLSS-RR) and writes directly to swapchain/output color with bloom, auto-exposure, AgX tone mapping preserving `../Revox` color fidelity, and sRGB OETF.
3. **RenderDragon Interop & `#ifdef IS_RENDERDRAGON` Guards:**
   - `LiteLDev/RenderDragon` exposes shader-side preprocessor macros (`IS_RENDERDRAGON`, `RENDERDRAGON_VERSION`) without a public C++ SDK for querying `colortex` handles. `/mod` therefore binds `colortex0..5` and `depthtex0` via D3D12 resource creation / render-target signature hooking (`DXGI_FORMAT` + internal vs. native swapchain resolution matching).
   - Any legacy-frontend uniform extensions in `/shaderpack` (e.g., unjittered matrices or entity previous transforms if exposed via RenderDragon) are guarded under `#ifdef IS_RENDERDRAGON` with standard Iris fallbacks so `glslangValidator` validates cleanly offline.

---

## 7. Target Aesthetic: Universal 16×16 Texel-Snapped Visual Identity

VibrantPT's visual identity is strictly anchored to Minecraft's **16×16 block texel grid** (Rethinking Voxels "Pixelated Blocklight" aesthetic). Every lighting, shadow, and surface shading effect must adhere to this 16×16 texel grid wherever applicable.

### 7.1 Universal World-Locked Texel Snapping (`RayQuery` CS & Water)

When `FrameConstants::flags & (1u << 3)` is set and `texelGridDensity > 0` (default $D = 16.0$):
1. **Absolute World Quantization (No Camera Swimming):** Convert camera-relative position $\mathbf{p}_{\text{rel}}$ using fractional absolute camera position:
   $$\mathbf{p}_{\text{frac}} = \operatorname{frac}(\text{cameraPos.xyz}) + \mathbf{p}_{\text{rel}}$$
   Quantize the two tangent axes of the dominant normal face to texel centers while holding the normal axis on the surface plane:
   $$\mathbf{p}_{\text{snapped,frac}} = \frac{\lfloor \mathbf{p}_{\text{frac}} \cdot D \rfloor + 0.5}{D}, \qquad \mathbf{p}_{\text{snap,rel}} = \mathbf{p}_{\text{snapped,frac}} - \operatorname{frac}(\text{cameraPos.xyz})$$
2. **Scope (Snap Everything Applicable):**
   - **Direct Sun Shadows, ReSTIR DI Blocklight, Diffuse GI, & Tinted Shadows:** Evaluated via branchless 16×16 tangent-plane texel snapping from $\mathbf{p}_{\text{snap,rel}} + \epsilon \cdot \mathbf{n}$ with displacement clamped to $\le \frac{\sqrt{2}}{2 D}$ to prevent corner leaking, excluding dynamic entities (`colortex3.a > 0.5`). Solid emitters use analytical unit-cube ray-exit clearance (`0.52 / max3(|L|)`) to prevent corner self-shadowing and neighbor-wall light leaks.
   - **Dynamic Entities, Cutout Foliage, & Held Items:** Suppress world-grid snapping on dynamic entities (`colortex3.a > 0.5`) so moving entities never exhibit world-grid swimming while preserving crisp 16×16 texel shading.
   - **Water Shader (`gbuffers_water.*` + `RayQuery` CS):** Animated water ripples, surface normals, refraction/reflection perturbations, and caustics **must** remain quantized to the 16×16 block texture grid (block-aligned / texel-stepped wave normals and snapped reflection/refraction origins).
   - **Emissive Color Palette:** All 15 emitter tiers (`MAT_EMISSIVE_TIER_MASK`, `mod/shaders/emissive_palette.hlsli`) and `EmissiveLight` entries (`mod/src/EmissivePalette.h`) mirror the exact palette of sibling pack `../Revox`.
3. **DLSS-RR Edge Preservation:** `colortex0` remains unblurred noisy linear HDR; exact `colortex1` albedo and `colortex4` unjittered motion vectors allow DLSS-RR to preserve crisp 16×16 texel light boundaries without smearing.

---

## 8. Autonomous Visual Verification & Bug-Detection Protocol

Agents **must not** rely on manual user screenshots or human descriptions to discover rendering regressions. The verification loop inspects live game output autonomously inside Creative world `"test"`.

### 8.1 Active Known Rendering Defects (Priority Baseline — M1)
1. **Shadow Flickering:** Frame-to-frame temporal instability in direct sun or blocklight shadows (check async BLAS fence waits, jitter-compensation sign in `RayQuery` depth reconstruction, unjittered vs. jittered `colortex4` motion vectors, ReSTIR history rejection/NaN cycling, and `sl::Resource::state`).
2. **Intermittent Total Lighting Dropouts (Unlit Frames):** Frames or entire viewports abruptly losing all ray-traced lighting and rendering unlit/black (check RenderDragon D3D12 hook handle loss on `colortex0`/`colortex5`, empty/null TLAS on chunk rebuild frames, CBV/descriptor heap clobbering, missing UAV barrier before DLSS-RR, and NaN/Inf poisoning of DLSS-RR history).

### 8.2 Closed-Loop Game-Output Inspection Pipeline
The **Visual Verification Subagent** (`visual-verifier`) runs the following automated loop in Creative world `"test"`:
1. **Launch & Capture:** Attach/launch Bedrock + legacy-loader + VibrantPT, enter world `"test"`, wait for world/shader stabilization, and capture 16–32 consecutive frames (static pose + controlled slow pan) of `final.fsh` output plus optional diagnostic HDR taps (`colortex0`, `colortex5`).
2. **Automated Quantitative Gates (`python tools/verify_capture.py`):**
   - **Dropout / Unlit Detector:** Fail if any frame drops $> 35\%$ below burst median luminance or spikes in dark pixels ($> 0.25$ over median).
   - **Shadow Flicker Detector:** On static bursts, fail if `temporal_std_p99 > 0.045` or flickering pixel area `> 2.5%`.
   - **NaN / Inf / Negative Guard:** Fail on any `NaN`, `Inf`, or negative radiance pixel in `colortex0` or `colortex5`.
   - **Log Health Check:** Fail on any `DEVICE_REMOVED`, D3D12 validation error, Streamline error, or RenderDragon handle-loss log entry.
3. **Direct Visual Inspection:** Inspect captured PNGs and the generated temporal std-dev heatmap PNG directly to classify artifacts (flicker, blackouts, ghosting, texel swim, cloud sorting, water grid drift) and report root-cause findings to the Orchestrator.

---

## 9. Autonomous Frametime Health, Performance Regression & Optimization (`perf-optimizer`)

### 9.1 Frametime Health & Cross-Version Regression Watching
For every milestone candidate or significant commit, `perf-optimizer` captures a deterministic **300–600 frame** timing CSV (`frame_idx,present_ms,tlas_ms,rayquery_ms,dlss_rr_ms,final_ms,cpu_predxr_ms,cpu_dxr_ms,cpu_present_ms`) in Creative world `"test"` (diagnostic image capture disabled) and runs `python tools/verify_capture.py --timings-csv <csv> --baseline .agents/perf/baselines.json`:

| Metric | Measurement Source | Regression / Anomaly Fail Gate |
| :--- | :--- | :--- |
| **Median & Mean Frametime** | Swapchain present delta (`present_ms`) | **Fail** if $> +5\%$ slower than the previous baseline without approved milestone budget. |
| **Tail Latency (P95 / P99 / 1% Low / 0.1% Low)** | Sorted frame-delta distribution & VibrantPT GPU pass distribution | **Fail** if `p95_ms`, `p99_ms`, or VibrantPT GPU tail (`vibrantpt_gpu_total_low_1pct_ms` / `vibrantpt_gpu_total_max_ms`) degrades by $> +10\%$ (falls back to raw `present_ms` `low_1pct_ms` when per-pass breakdown is absent, isolating genuine GPU/DXR regressions from 1s host OS/Bedrock timer jitter). |
| **Anomalous Hitch / Stutter Rate** | Frames exceeding $\max(1.5 \times \text{median}, \; \text{median} + 4.0\text{ ms})$ (`present_ms`), plus VibrantPT `> 16.67 ms` stall check | **Fail** if hitch count increases or VibrantPT GPU+CPU work (`tlas_ms + rayquery_ms + dlss_rr_ms + final_ms > 16.67` or `cpu_dxr_ms > 16.67`) stalls $> 16.67\text{ ms}$ (falls back to `present_ms > 16.67` when breakdown columns are absent; `host_present_stall_16ms_count` is always reported). |
| **Per-Pass GPU & CPU Timings** | `D3D12_QUERY_TYPE_TIMESTAMP` (§3.2.6) + QPC CPU hooks | Tracks `tlas_ms`, `rayquery_ms`, `dlss_rr_ms`, `final_ms`, `cpu_predxr_ms`, `cpu_dxr_ms`, `cpu_present_ms`. **Fail** if `rayquery_ms` regresses $> +7\%$ for equivalent feature scope. |
| **VRAM & Scratch Budget** | D3D12 memory / AS scratch high-water mark | Flags unbounded BLAS/scratch growth or leaked per-frame upload buffers. |

### 9.2 Algorithm & Math Optimization Review Mandate
Before any new or modified algorithm is merged, `perf-optimizer` audits both **math** and **implementation**:
1. **Mathematical Simplification:** Replace costly transcendentals (`pow`, `acos`, `atan2`, `sin`/`cos`, `sqrt`, divisions) in per-pixel hot loops with algebraic identities, `rcp`/`rsqrt`/`mad`-friendly math, fast ONB construction, squared-distance checks, and branchless dominant-axis texel snapping.
2. **HLSL `cs_6_5` `RayQuery` & GPU Occupancy:** Minimize live `RayQuery` VGPR pressure (never hold two `RayQuery` objects live simultaneously); enforce tightest ray flags (`RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH`, `RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES`, `RAY_FLAG_CULL_NON_OPAQUE` when mask `0x02` is excluded) and tight `TMax`; use wave intrinsics (`WaveActiveAllTrue`) for sky early-out and coalesced reservoir/vertex loads.
3. **C++20 / D3D12 CPU & Async Compute Efficiency:** Zero per-frame heap allocations on the render thread; batched `D3D12_RESOURCE_BARRIER` arrays; time/triangle-throttled async BLAS builds/compactions.

---

## 10. Multi-Agent Orchestration, RT Research Mandate & Milestone Lifecycle

### 10.1 Role Boundaries
Defined in `.agents/agents/`:
- **`orchestrator.md`**: Owns the autonomous milestone loop (`Plan -> Research -> Implement -> Math/Perf Audit -> Build Verify -> Visual & Perf Verify -> Diagnose/Fix`).
- **`rt-researcher.md`**: Surveys external Minecraft RT/shaderpack techniques and extracts exact assets/palettes from `../Revox`.
- **`build-shader-verifier.md`**: Verifies offline C++, HLSL, GLSL compilation and ABI parity.
- **`visual-verifier.md`**: Runs autonomous live captures in Creative world `"test"` and inspects frames/heatmaps via `tools/verify_capture.py`.
- **`perf-optimizer.md`**: Audits math/shader/C++ efficiency and enforces cross-version frametime gates against `.agents/perf/baselines.json`.

### 10.2 Autonomous Milestone Execution Loop
Milestones M1–M4 are locked in `.agents/milestones.md`. The Orchestrator runs continuously until the active milestone's exit criteria pass all build, visual, and performance gates, updates `.agents/perf/baselines.json`, reports the verification summary, and pauses only at major milestone boundaries.