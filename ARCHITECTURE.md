# VanillaRT Architecture & Development Guide

> **Purpose:** Authoritative technical architecture and developer handoff for **VanillaRT** (aligned with `CONTRACT.md` v2.1 and `.agents/milestones.md`).  
> **Current State (`VRT M4.0` / `CONTRACT.md` v2.1):** **Milestone 1**, **Milestone 2**, and **Milestone 3 (3D Light Grid, Two-Layer Cube Clouds, Sky/Twilight Sync & Cave GI)** are implemented. Active focus: **Milestone 4** — 16×16 Texel-Locked Water, Translucent Particle Sorting, and Two-Query Tinted Shadows.

---

## 1. System Overview & Non-Negotiable Invariants

VanillaRT is a hybrid ray-traced lighting companion for **Minecraft Bedrock (`1.26.60.05`)** combining a **LeviLamina (`26.60.12`) C++20 D3D12 mod**, **HLSL `cs_6_5` `RayQuery` compute shaders**, **NVIDIA Streamline DLSS Ray Reconstruction (`sl::kFeatureDLSS_RR`, Preset F)**, and an **Arke/Iris GLSL G-buffer shaderpack**:

1. **Arke (GLSL Shaderpack)** renders unlit surface G-buffers (`colortex1..4`, `depthtex0`) at internal render resolution and executes native-resolution post-processing + Option A post-DLSS 16×16 texel snapping (`final.fsh` on `colortex5`). Shadow mapping, vanilla blocklight bake, and GLSL TAA/denoising are **disabled**.
2. **VanillaRT Mod (C++20 / D3D12)** passively hooks Bedrock/Arke's DXGI/D3D12 device, command lists, and swapchain; extracts chunk voxel geometry, cutout foliage, emitters, dynamic entities, and camera/sun state from Bedrock; builds per-subchunk DXR 1.1 BLASes + a per-frame camera-relative TLAS; populates a world-space **3D Light Grid (`256^3`)**; runs a representative-texel G-buffer downsample when DLSS scaling is active; dispatches the **HLSL `cs_6_5` `RayQuery` compute shader**; executes **Streamline DLSS-RR**; and restores Arke's D3D12 pipeline state seamlessly.

### Hard Invariants (Never Break These)

- **Contract-First ABI Symmetry (`CONTRACT.md` v2.1):** Update `CONTRACT.md` first before modifying any struct offset, buffer format, channel semantic (`colortex0..5`, `depthtex0`, `mod_dlss_*`), root signature binding (`b0`, `t0`, `t1..t13`, `u0..u3`), or D3D12 barrier, and mirror across C++ (`mod/src/ContractABI.h`), HLSL (`mod/shaders/contract_abi.hlsli`), GLSL (`shaderpack/shaders/lib/common.glsl`), and `shaderpack/shaders/shaders.properties`.
- **Universal 16×16 Texel-Snap Identity (`CONTRACT.md` §7):** Direct sun shadows, ReSTIR DI blocklight, 1-bounce diffuse GI, tinted shadows, and water ripples/reflections remain world-locked to Minecraft's **16×16 block texel grid** (`SnapToTexel` in `RayQuery` + post-DLSS Option A `applyPostDlssTexelSnap` in `final.fsh` with matched bilinear `colortex1` demodulation and `colortex4` motion damping). Dynamic entities set `colortex3.a = 1.0` to suppress world-grid snapping and prevent swimming.
- **Exact `../Revox` Emissive Palette:** The 15-tier linear Rec.709 palette (`mod/shaders/emissive_palette.hlsli`), C++ per-block emitter table (`mod/src/EmissivePalette.h`), and GLSL block mappings (`shaderpack/shaders/block.properties`, IDs `10011..10025`) stay strictly synchronized.
- **Zero GLSL Shadow Pass / Zero GLSL Denoiser:** `shadow*` uniforms/samplers in GLSL must stay `0`; `colortex0` must remain unblurred linear HDR so DLSS-RR (`colortex5`) reconstructs crisp 16×16 light boundaries cleanly.
- **HLSL `cs_6_5` Performance Rules (`CONTRACT.md` §4.7):** Prefer `rsqrt`/`rcp`/algebraic powers over transcendentals in per-pixel loops; never hold two live `RayQuery` objects simultaneously; keep `RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES` on shadow rays; preserve `WaveActiveAllTrue` sky early-out; clamp only `M <= 12.0` (never clamp RIS weight `W`); keep `<= 6` rays/pixel budget.

---

## 2. Repository Map

```text
VanillaRT/
├── AGENTS.md                        # Workspace rules & autonomous verification mandate
├── ARCHITECTURE.md                  # This architecture & optimization guide
├── CONTRACT.md                      # Authoritative v2.1 C++/HLSL/GLSL ABI, barriers, §7 math & §8–§9 gates
├── tools/
│   └── verify_capture.py            # Automated visual/HDR/log/frametime verification & baseline gate CLI
├── .agents/
│   ├── milestones.md                # M1–M4 roadmap & verified exit status
│   ├── perf/
│   │   └── baselines.json           # Locked performance history ("M1", "M2", upcoming "M3"/"M4")
│   └── agents/                      # orchestrator, build-shader-verifier, visual-verifier, perf-optimizer, rt-researcher
├── mod/
│   ├── xmake.lua                    # C++20 LeviLamina client DLL build (clang-cl, Streamline SDK)
│   └── src/
│       ├── ContractABI.h            # FrameConstants (368B), LightGridCell (8B), InstanceMetadata/EmissiveLight/DIReservoir (32B)
│       ├── EmissivePalette.h        # Exact ../Revox per-block emissive color/brightness/emitter lookup
│       ├── VanillaRTMod.h/.cpp      # LeviLamina hooks (Camera, RenderChunkBuilder->QueueDirtySubchunk), voxel/cutout/emitter extraction
│       ├── RuntimeBridge.h/.cpp      # Bridges Bedrock game/render hooks to D3D12/DXR/Streamline
│       ├── camera/HaltonJitter.*    # Camera history ring, unjittered VP/InvVP/PrevVP, FrameConstants population
│       ├── dxr/
│       │   ├── ChunkGeometryPool.*  # 256MB VB / 128MB IB / 24MB staging arenas + 32^3x8 World-Space 3D Light Grid (4096 slots, 64/cell)
│       │   ├── AccelerationStructureManager.* # Budgeted BLAS builds, R_stream=128 / R_evict=256, per-frame TLAS
│       │   ├── GBufferDownsamplePass.*        # Representative-texel (zero-filtering) G-buffer downsample for DLSS scaling
│       │   ├── GBufferDownsampleDXIL.h        # Compiled DXIL bytecode (`kGBufferDownsampleDXIL`)
│       │   ├── RayQueryLightingPass.*         # Root sig (b0, t0, t1..t13, u0..u3), cs_6_5 PSO, ring descriptor dispatch
│       │   └── RayQueryLightingDXIL.h         # Compiled DXIL bytecode (`kRayQueryLightingDXIL`)
│       ├── dlss/StreamlineManager.* # Streamline sl.interposer init, DLSS-RR Preset F options, per-frame tagging & evaluation
│       └── hook/
│           ├── ResourceStateTracker.*         # Pre-DXR / Post-Downsample / Pre-DLSS-RR / Pre-Final barriers + aux textures
│           └── D3D12ArkeHook.*                # DXGI/D3D12 passive hooks, target discovery, BMP/.f16 capture, QPC+GPU timestamps
│   └── shaders/
│       ├── contract_abi.hlsli       # C++/HLSL v2.1 ABI mirror + packed normal & triangle fetch helpers
│       ├── brdf.hlsli               # PCG RNG, Dufresne/Duff ONB, GGX VNDF, Cook-Torrance, algebraic F_Schlick
│       ├── emissive_palette.hlsli   # Exact 15-tier ../Revox linear Rec.709 palette (`EvalEmissiveSurfaceRadiance`)
│       ├── sky.hlsli                # Analytic Rayleigh/Mie sky dome + two-layer Complementary-style 3D cube clouds (no cloud shadows)
│       ├── ray_helpers.hlsli        # Inline DXR 1.1 RayQuery shadow (first-hit) & closest-hit helpers
│       ├── restir_di.hlsli          # 3D Light Grid lookup + top-k local deterministic lights + wave/temporal ReSTIR DI
│       ├── gi_specular.hlsli        # 1-bounce Light Grid diffuse GI (0 extra shadow rays) + gated GGX specular & water
│       ├── gbuffer_downsample.hlsl  # Zero-filtering representative-texel downsample pass
│       └── rayquery_lighting.hlsl   # Main cs_6_5 compute entry (`CSMain`), branchless `SnapToTexel`, wave sky early-out
└── shaderpack/shaders/
    ├── shaders.properties           # Buffer formats (`RGBA16F`/`RGBA8`/`RG16F`/`Depth32F`), shadowMapResolution=1
    ├── block.properties             # Block IDs: 10001 foliage, 10002 water, 10003 glass/ice, 10011..10025 emitters, 10030 metal
    ├── lib/
    │   ├── common.glsl              # Bitfield flags (`colortex1.a`), sRGB EOTF/OETF, `emissiveTierFromBlockId`
    │   ├── material.glsl            # LabPBR 1.3 decode + vanilla PBR fallbacks
    │   └── motion.glsl              # Unjittered D3D12 UV motion vector math (`arkeJitterNdc` compensation)
    ├── gbuffers_terrain.vsh/.fsh    # Static world geometry + cutout foliage double-sided normal flip
    ├── gbuffers_entities.vsh/.fsh   # Dynamic entities (`colortex3.a = 1.0`, entity velocity in motion vectors)
    ├── gbuffers_hand.vsh/.fsh       # First-person viewmodel (`MAT_FLAG_FIRST_PERSON_HAND`, zero motion vectors)
    ├── gbuffers_water.vsh/.fsh      # 16×16 texel-locked water normals & transmissive flags (`MAT_FLAG_WATER_TRANSMISSIVE`)
    ├── gbuffers_skybasic.* / _skytextured.* # Sky bypass (`MAT_FLAG_SKY_UNLIT`)
    ├── gbuffers_clouds.* / _textured.*    # Clouds discard in GLSL (rendered analytically in `sky.hlsli`); particles in `textured`
    └── final.vsh/.fsh               # Native-res Option A 16×16 texel snap + Karis bloom + auto-exposure + AgX + sRGB dither
```
