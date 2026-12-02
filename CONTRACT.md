# VanillaRT Architecture & Interface Contract (`CONTRACT.md`)

> **Status:** Authoritative Cross-Component Specification  
> **Scope:** `/mod` (C++20 LeviLamina / D3D12 / Streamline), `/mod/shaders` (HLSL `cs_6_5` `RayQuery`), and `/shaderpack` (Arke / Iris GLSL)

This document locks down every binary interface, resource format, D3D12 barrier transition, root signature binding, and mathematical convention shared across VanillaRT. Any change to a buffer layout, root parameter, or coordinate convention **must** be updated here first and mirrored simultaneously across C++, HLSL, and GLSL.

---

## 1. Monorepo Layout & Ownership Boundaries

```text
VanillaRT/
├── CONTRACT.md                  # Authoritative ABI, buffer formats, barriers, and math contract
├── .agents/agents/              # Verification subagents (build-shader-verifier)
├── mod/                         # C++20 LeviLamina client companion mod (xmake, clang-cl)
│   ├── xmake.lua
│   ├── manifest.json
│   ├── src/                     # D3D12/Arke hooks, Halton jitter, DXR 1.1 AS manager, Streamline DLSS-RR
│   └── shaders/                 # Native HLSL cs_6_5 RayQuery compute shaders (.hlsl / .hlsli)
└── shaderpack/                  # Clean-slate Arke/Iris shaderpack (Rethinking Voxels aesthetic)
    └── shaders/
        ├── shaders.properties   # Buffer formats, resolution decoupling, shadow pass disabled
        ├── lib/                 # Shared GLSL helpers (sRGB EOTF, LabPBR packing, motion vectors)
        ├── gbuffers_terrain.*
        ├── gbuffers_entities.*
        ├── gbuffers_hand.*
        ├── gbuffers_water.*
        ├── gbuffers_skybasic.*
        └── final.fsh            # Native-res bloom, auto-exposure, tone mapping, sRGB OETF
```

### Component Responsibilities

| Component | Owned Responsibilities | Explicitly Forbidden |
| :--- | :--- | :--- |
| **`/mod` (C++20 / D3D12)** | Hook D3D12 device/command list around Arke passes; build/compact per-chunk DXR 1.1 BLAS on async compute + per-frame TLAS; inject Halton `(2,3)` jitter; manage barriers; dispatch `RayQuery` CS; execute `sl::kFeatureDLSS_RR`; restore Arke D3D12 state. | No tone mapping, bloom, or G-buffer shading in C++; no altering `colortex0..5` channel meanings. |
| **`/mod/shaders` (HLSL `cs_6_5`)** | Evaluate direct sun shadows, ReSTIR DI emissive block lights, 1-bounce diffuse GI, and GGX specular reflections via `RayQuery`; populate `colortex0`, `colortex3.a`, `mod_dlss_roughness`, `mod_dlss_spec_hit_dist`, and `g_CurrReservoirs`. | No temporal accumulation/denoising on final radiance (`colortex0` must remain noisy 1-spp/low-spp linear HDR for DLSS-RR). |
| **`/shaderpack` (Arke / Iris GLSL)** | Output clean unlit G-buffer guide textures (`colortex1..4`, `depthtex0`) at internal render resolution; perform native-resolution post-processing (`final.fsh`) on `colortex5`. | **NO `shadow` pass**, **NO built-in TAA**, **NO spatial or temporal denoiser** in GLSL. |

---

## 2. Render Target & Buffer Contract

### 2.1 Resolution Domains
- **Internal Render Resolution ($W_{\text{in}} \times H_{\text{in}}$):** Queried from NVIDIA Streamline via `slDLSSDGetOptimalSettings` for the active quality preset (**default: Balanced `sl::DLSSMode::eBalanced` ($1.7\times$), with Performance `sl::DLSSMode::eMaxPerformance` ($2.0\times$) recommended for 4K on RTX 4070 Super**) and native swapchain size ($W_{\text{out}} \times H_{\text{out}}$).
- **Native Swapchain Resolution ($W_{\text{out}} \times H_{\text{out}}$):** Swapchain backbuffer dimensions.

### 2.2 Shaderpack & Auxiliary Buffer Specification

| Buffer Name | Iris `shaders.properties` | `DXGI_FORMAT` | Resolution | Producer | Consumer(s) | Streamline `sl::BufferType` | Channel Semantics |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`colortex0`** | `RGBA16F` | `DXGI_FORMAT_R16G16B16A16_FLOAT` | Internal | `RayQuery` CS (`u0`) | DLSS-RR | `kBufferTypeScalingInputColor` | `.rgb`: Noisy linear HDR radiance (Rec.709 linear, pre-exposure).<br>`.a`: `1.0` valid geometry, `0.0` sky. |
| **`colortex1`** | `RGBA8` | `DXGI_FORMAT_R8G8B8A8_UNORM` | Internal | `gbuffers_*` | `RayQuery` (`t1`), DLSS-RR | `kBufferTypeAlbedo` | `.rgb`: Linear unlit diffuse albedo (exact sRGB EOTF applied in G-buffer, clamped `[0.02, 0.99]`).<br>`.a`: 8-bit packed Material/Emissive flags (see §2.3). |
| **`colortex2`** | `RGBA8` | `DXGI_FORMAT_R8G8B8A8_UNORM` | Internal | `gbuffers_*` | `RayQuery` (`t2`), DLSS-RR (`kBufferTypeSpecularAlbedo` reads `.rgb`) | `kBufferTypeSpecularAlbedo` | `.rgb`: Linear specular albedo $F_0$ (`0.04` dielectric default, `0.02` water, LabPBR metal tint if present).<br>`.a`: Linear GGX roughness $\alpha \in [0.02, 1.0]$. |
| **`colortex3`** | `RGBA16F` | `DXGI_FORMAT_R16G16B16A16_FLOAT` | Internal | `.rgb`: `gbuffers_*`<br>`.a`: `RayQuery` (`u1`) | `RayQuery` (`u1` R/W), DLSS-RR (`kBufferTypeNormals` reads `.rgb`) | `kBufferTypeNormals` | `.rgb`: Unit-length world-space shading normal (Minecraft RH: `+X` East, `+Y` Up, `+Z` South).<br>`.a`: World-space specular ray hit distance in blocks (`0.0` on sky/miss). |
| **`colortex4`** | `RG16F` | `DXGI_FORMAT_R16G16_FLOAT` | Internal | `gbuffers_*` | `RayQuery` (`t3`), DLSS-RR | `kBufferTypeMotionVectors` | `.rg`: Unjittered 2D screen-space motion vector `prevUvD3D - currUvD3D` in normalized D3D12 UV space (`+X` right, `+Y` down; `[-1, 1]`), including entity velocity. |
| **`colortex5`** | `RGBA16F` | `DXGI_FORMAT_R16G16B16A16_FLOAT` (`ALLOW_UNORDERED_ACCESS \| ALLOW_RENDER_TARGET`) | Native Swapchain | DLSS-RR | `final.fsh` (`uniform sampler2D colortex5`) | `kBufferTypeScalingOutputColor` | `.rgb`: Denoised, upscaled linear HDR radiance at native resolution.<br>`.a`: `1.0`. |
| **`depthtex0`** | Depth32F | `DXGI_FORMAT_R32_TYPELESS` (DSV `D32_FLOAT`, SRV `R32_FLOAT`) | Internal | `gbuffers_*` | `RayQuery` (`t4`), DLSS-RR | `kBufferTypeDepth` | Hardware depth buffer. `depthInverted` (`1` for reverse-Z, `0` for standard-Z) is plumbed to both `FrameConstants` and `sl::Constants`. |
| **`mod_dlss_roughness`** *(Mod Aux)* | *(Not exposed to Iris)* | `DXGI_FORMAT_R8_UNORM` | Internal | `RayQuery` CS (`u2`) | DLSS-RR | `kBufferTypeRoughness` | Copied from `colortex2.a` during `RayQuery` CS so DLSS-RR uses `DLSSDNormalRoughnessMode::eUnpacked` with zero extra fullscreen pass. |
| **`mod_dlss_spec_hit_dist`** *(Mod Aux)* | *(Not exposed to Iris)* | `DXGI_FORMAT_R16_FLOAT` | Internal | `RayQuery` CS (`u3`) | DLSS-RR | `kBufferTypeSpecularHitDistance` | Written simultaneously with `colortex3.a` during `RayQuery` CS (world-space specular hit distance in blocks, `0.0` on miss). |
| **`mod_restir_reservoirs[2]`** *(Mod Aux)* | *(Not exposed to Iris)* | StructuredBuffer (`32 B/px`) | Internal | `RayQuery` CS (`u4`) | `RayQuery` CS (`t9`, next frame) | *(N/A)* | Ping-pong temporal ReSTIR DI reservoirs (`DIReservoir`, 32 bytes per pixel). |

### 2.3 `colortex1.a` Material & Emissive Bitfield (`8-bit UNORM`)

Encoded in GLSL as `float(flags) / 255.0` and decoded in HLSL as `uint flags = (uint)round(colortex1.a * 255.0);`:

| Bits | Mask | Constant Name | Semantics |
| :--- | :--- | :--- | :--- |
| `0..3` | `0x0F` | `MAT_EMISSIVE_TIER_MASK` | `0` = non-emissive; `1..15` = emissive radiance tier lookup (torches, lava, glowstone, sea lanterns, soul fire, etc.). |
| `4` | `0x10` | `MAT_FLAG_FOLIAGE_CUTOUT` | Double-sided / thin foliage translucency (leaves, grass, vines). |
| `5` | `0x20` | `MAT_FLAG_WATER_TRANSMISSIVE` | Water, ice, and stained glass surfaces. |
| `6` | `0x40` | `MAT_FLAG_FIRST_PERSON_HAND` | First-person view-model hand/held-item mask. |
| `7` | `0x80` | `MAT_FLAG_SKY_UNLIT` | Sky / unlit bypass (skip ray lighting; `colortex0.a = 0.0`). |

---

## 3. Frame Execution Order & `D3D12_RESOURCE_BARRIER` State Machine

All rendering passes on a frame execute on Bedrock/Arke's Direct Graphics Command Queue (`D3D12_COMMAND_LIST_TYPE_DIRECT`), synchronized via fence against the Mod's Async Compute Queue (`D3D12_COMMAND_LIST_TYPE_COMPUTE`) used for chunk BLAS builds/compactions.

### 3.1 Stage-by-Stage Execution & Resource States

| Stage | Description | `colortex0` | `colortex1`, `colortex2`, `colortex4` | `colortex3` | `colortex5` | `depthtex0` | `mod_dlss_*` | `mod_restir[curr / prev]` |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Stage A** | Arke G-Buffer Passes (`gbuffers_terrain`, `entities`, `hand`, `water`, `skybasic`) | `NON_PIXEL_SHADER_RESOURCE` | `RENDER_TARGET` | `RENDER_TARGET` | `PIXEL_SHADER_RESOURCE` | `DEPTH_WRITE` | `NON_PIXEL_SHADER_RESOURCE` | `prev`: `UNORDERED_ACCESS` (from N-1)<br>`curr`: `NON_PIXEL_SHADER_RESOURCE` |
| **Barrier Set 1** | **Pre-DXR Transitions** + Async BLAS Fence Wait + TLAS Build & `UAV` Barrier | `-> UNORDERED_ACCESS` | `-> NON_PIXEL_SHADER_RESOURCE` | `-> UNORDERED_ACCESS` | *(Unchanged)* | `-> NON_PIXEL_SHADER_RESOURCE` | `-> UNORDERED_ACCESS` | `curr -> UNORDERED_ACCESS`<br>`prev -> NON_PIXEL_SHADER_RESOURCE` |
| **Stage B** | Mod `cs_6_5` `RayQuery` Lighting Dispatch (`[numthreads(8,8,1)]`) | `UNORDERED_ACCESS` (`u0`) | `NON_PIXEL_SHADER_RESOURCE` (`t1,t2,t3`) | `UNORDERED_ACCESS` (`u1`, R/W) | *(Idle)* | `NON_PIXEL_SHADER_RESOURCE` (`t4`) | `UNORDERED_ACCESS` (`u2,u3`) | `curr`: `UNORDERED_ACCESS` (`u4`)<br>`prev`: `NON_PIXEL_SHADER_RESOURCE` (`t9`) |
| **Barrier Set 2** | **Pre-DLSS-RR Transitions** (UAVs -> `NON_PIXEL_SHADER_RESOURCE`, `colortex5` -> `UAV`) | `-> NON_PIXEL_SHADER_RESOURCE` | *(Remain `NON_PIXEL_SHADER_RESOURCE`)* | `-> NON_PIXEL_SHADER_RESOURCE` | `-> UNORDERED_ACCESS` | *(Remain `NON_PIXEL_SHADER_RESOURCE`)* | `-> NON_PIXEL_SHADER_RESOURCE` | *(Remain in place until next frame)* |
| **Stage C** | `slSetConstants` + `slDLSSDSetOptions` + `slSetTagForFrame` + `slEvaluateFeature(sl::kFeatureDLSS_RR)` | `kBufferTypeScalingInputColor` | `kBufferTypeAlbedo`, `SpecularAlbedo`, `MotionVectors` | `kBufferTypeNormals` | `kBufferTypeScalingOutputColor` | `kBufferTypeDepth` | `kBufferTypeRoughness`, `SpecularHitDistance` | *(Not tagged)* |
| **Barrier Set 3** | **Pre-`final.fsh` Transitions** + Restore Arke Descriptor Heaps & Root Signature | *(Restored/Idle)* | *(Restored per Arke tracker)* | *(Restored per Arke tracker)* | `-> PIXEL_SHADER_RESOURCE` | *(Restored per Arke tracker)* | *(Remain `NON_PIXEL_SHADER_RESOURCE`)* | *(Swap `curr`/`prev` indices)* |
| **Stage D** | Arke `final.fsh` (Native Swapchain Res) -> Swapchain RTV | *(Unused)* | *(Unused)* | *(Unused)* | `PIXEL_SHADER_RESOURCE` | *(Unused)* | *(Unused)* | *(Unused)* |

### 3.2 Critical Streamline & D3D12 Rules
1. **Exact `sl::Resource::state` Reporting:** Every `sl::Resource` passed to `slSetTagForFrame()` (with `sl::PreferenceFlags::eUseFrameBasedResourceTagging`) must carry the **exact** `D3D12_RESOURCE_STATES` value the resource holds at `slEvaluateFeature()` time (from Barrier Set 2 above).
2. **`colortex3` Read-Modify-Write:** `colortex3` is bound as `UNORDERED_ACCESS` (`u1`) during Stage B so the `RayQuery` compute shader reads `.rgb` (world normal) and writes `.a` (specular hit distance) without SRV/UAV state conflict.
3. **Arke State Preservation:** Before Stage B/C mutates D3D12 command list state (`SetDescriptorHeaps`, `SetComputeRootSignature`, `SetPipelineState`), `/mod` must restore Arke's active SRV/CBV/UAV descriptor heaps and graphics root signature in Barrier Set 3 prior to Stage D (`final.fsh`).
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

---

## 4. HLSL `cs_6_5` `RayQuery` Root Signature & Constant Buffer ABI

All bindings reside in register space `space0`.

### 4.1 Root Signature Layout

| Root Parameter | Type | HLSL Register | C++ / Shader Binding |
| :--- | :--- | :--- | :--- |
| **Param 0** | Root CBV (32-bit aligned) | `b0` | `ConstantBuffer<FrameConstants> g_Frame` |
| **Param 1** | Root SRV (Acceleration Structure) | `t0` | `RaytracingAccelerationStructure g_SceneTLAS` |
| **Param 2** | SRV Descriptor Table (`t1..t10`) | `t1` | `Texture2D<float4> g_Colortex1` (Diffuse Albedo + Flags) |
| | | `t2` | `Texture2D<float4> g_Colortex2` ($F_0$ + Roughness) |
| | | `t3` | `Texture2D<float2> g_Colortex4` (Motion Vectors) |
| | | `t4` | `Texture2D<float> g_DepthTex0` (Hardware Depth) |
| | | `t5` | `ByteAddressBuffer g_ChunkVertices` (Pooled BLAS vertex pool) |
| | | `t6` | `ByteAddressBuffer g_ChunkIndices` (Pooled BLAS index pool) |
| | | `t7` | `StructuredBuffer<InstanceMetadata> g_InstanceMetadata` |
| | | `t8` | `StructuredBuffer<EmissiveLight> g_EmissiveLights` |
| | | `t9` | `StructuredBuffer<DIReservoir> g_PrevReservoirs` |
| | | `t10` | `Texture2D<float4> g_BlockAtlas` (Cutout alpha + hit-point albedo) |
| **Param 3** | UAV Descriptor Table (`u0..u4`) | `u0` | `RWTexture2D<float4> g_OutColor0` (`colortex0`) |
| | | `u1` | `RWTexture2D<float4> g_RWNormalHitDist` (`colortex3`) |
| | | `u2` | `RWTexture2D<unorm float> g_OutRoughness` (`mod_dlss_roughness`) |
| | | `u3` | `RWTexture2D<float> g_OutSpecHitDist` (`mod_dlss_spec_hit_dist`) |
| | | `u4` | `RWStructuredBuffer<DIReservoir> g_CurrReservoirs` |
| **Static Sampler 0** | `D3D12_FILTER_MIN_MAG_MIP_POINT`, `CLAMP` | `s0` | `SamplerState g_PointClamp` |
| **Static Sampler 1** | `D3D12_FILTER_MIN_MAG_MIP_LINEAR`, `CLAMP` | `s1` | `SamplerState g_LinearClamp` |

### 4.2 C++ / HLSL Shared Struct ABI

All matrices are **row-major** on the C++ side (`float4x4` in HLSL compiled with `/Zpr` or explicit `mul(vec, mat)` convention; locked to `row_major float4x4` in HLSL and `DirectX::XMFLOAT4X4` in C++).

```cpp
// Mirrored in mod/src/.../ContractABI.h and mod/shaders/contract_abi.hlsli
struct alignas(16) FrameConstants {
    float    viewProj[16];          // Unjittered world -> clip (row-major)
    float    invViewProj[16];       // Unjittered clip -> world (row-major)
    float    prevViewProj[16];      // Previous frame unjittered world -> clip
    float    cameraPos[4];          // xyz = world camera position, w = nearPlane
    float    prevCameraPos[4];      // xyz = previous world camera position, w = farPlane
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
    uint32_t flags;                 // Feature toggles (bit 0: GI, bit 1: ReSTIR, bit 2: Specular)
    uint32_t _pad[2];               // Pad to 16-byte multiple (total 336 bytes)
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
| **Water / Transmissive** | `0x04` | `D3D12_RAYTRACING_GEOMETRY_FLAG_NONE` | Excluded from opaque shadow rays (`mask = 0x01 \| 0x02 \| 0x08`) or attenuated for caustics/tinted shadow rays; included in specular reflection rays when origin is outside water. |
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

> **Critical Invariant:** `sl::Constants::cameraViewToClip` and `FrameConstants::viewProj` / `invViewProj` / `prevViewProj` **MUST remain unjittered**. Only `sl::Constants::jitterOffset = { jitterPx.x, jitterPx.y }` and `FrameConstants::jitterPx` carry the jitter offset.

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

## 6. Arke / Iris Shaderpack Interop Rules

1. **`shaders.properties` Directives:**
   - Declare exact formats: `format.colortex0=RGBA16F`, `format.colortex1=RGBA8`, `format.colortex2=RGBA8`, `format.colortex3=RGBA16F`, `format.colortex4=RG16F`, `format.colortex5=RGBA16F`.
   - Disable shadow map allocation/passes (`shadowMapResolution=1` or `shadow.enabled=false` per Arke support; **zero** `shadow.*` shader files in `/shaderpack`).
   - Enable `separateHardwareSamplers=true` / `oldLighting=false` so vanilla lightmap/AO shading is not baked into `colortex1.rgb` unlit albedo.
2. **Resolution Decoupling:**
   - `gbuffers_*` and `colortex0..4` + `depthtex0` run at Internal Render Resolution ($W_{\text{in}} \times H_{\text{in}}$).
   - `colortex5` and `final.fsh` run at Native Swapchain Resolution ($W_{\text{out}} \times H_{\text{out}}$).
   - `final.fsh` samples `colortex5` (already denoised and upscaled by DLSS-RR) and writes directly to swapchain/output color with Rethinking Voxels–inspired warm/cool contrast, bloom, auto-exposure, AgX/ACES tone mapping, and sRGB OETF.
3. **Arke Interop & `#ifdef IS_ARKE` Guards:**
   - `LiteLDev/Arke` exposes shader-side preprocessor macros (`IS_ARKE`, `ARKE_VERSION`) without a public C++ SDK for querying `colortex` handles. `/mod` therefore binds `colortex0..5` and `depthtex0` via D3D12 resource creation / render-target signature hooking (`DXGI_FORMAT` + internal vs. native swapchain resolution matching).
   - Any Arke-specific uniform extensions in `/shaderpack` (e.g., unjittered matrices or entity previous transforms if exposed via Arke) are guarded under `#ifdef IS_ARKE` with standard Iris fallbacks so `glslangValidator` validates cleanly offline.
