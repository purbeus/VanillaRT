# VibrantPT Architecture & Development Guide

> **Purpose:** Self-contained technical handoff for iterating on **VibrantPT** inside the Gemini app (and alongside `CONTRACT.md` and `.agents/milestones.md`).  
> **Current State (2026-12-03):** **Milestone 1 (M1)** and **Milestone 2 (M2)** are **complete and verified** in Minecraft Bedrock `1.26.60.05`. Next up: **Milestone 3 (M3)** — Complementary Reimagined Two-Layer Cube Clouds, Sky Atmosphere Upgrades & Cave GI.

---

## 1. System Overview & Non-Negotiable Invariants

VibrantPT is a hybrid ray-traced lighting architecture for **Minecraft Bedrock (`1.26.60.05`)** powered by a **legacy-loader (`26.60.12`) C++20 companion mod** and an **RenderDragon/Iris GLSL shaderpack**:

1. **RenderDragon (GLSL Shaderpack)** renders unlit surface G-buffers (`colortex1..4`, `depthtex0`) and runs native-resolution final tone mapping (`final.fsh` on `colortex5`). Shadow mapping, vanilla blocklight bake, and GLSL TAA/denoising are **disabled**.
2. **VibrantPT Mod (C++20 / D3D12)** passively hooks Bedrock/RenderDragon's DXGI/D3D12 device, command lists, and swapchain, extracts chunk voxel geometry & camera/sun state from Bedrock, builds per-subchunk DXR 1.1 BLASes + a per-frame camera-relative TLAS, dispatches a native **HLSL `cs_6_5` `RayQuery` compute shader**, runs **NVIDIA Streamline DLSS Ray Reconstruction (`sl::kFeatureDLSS_RR`)**, and restores RenderDragon's D3D12 pipeline state seamlessly.

### Hard Invariants (Never Break These)
- **Contract-First (`CONTRACT.md`):** Never change a struct layout, buffer format, channel meaning, root parameter, or D3D12 resource barrier without updating `CONTRACT.md` first and mirroring C++ (`mod/src/ContractABI.h`), HLSL (`mod/shaders/contract_abi.hlsli`), and GLSL (`shaderpack/shaders/lib/common.glsl`) together.
- **Universal 16×16 Texel-Snap Identity (`CONTRACT.md` §7):** Direct sun shadows, ReSTIR DI blocklight, diffuse GI, and (in M4) water/tinted shadows must stay locked to Minecraft's **16×16 block texel grid** (Rethinking Voxels "Pixelated Blocklight" aesthetic). Dynamic entities (`colortex3.a > 0.5`) suppress world-grid snapping to avoid swimming.
- **Exact `../Revox` Emissive Palette:** The 15 emissive surface tiers and per-block `EmissiveLight` entries mirror the sibling shaderpack `../Revox` (`mod/shaders/emissive_palette.hlsli` + `mod/src/EmissivePalette.h` + `shaderpack/shaders/block.properties`).
- **No Shadow Pass / No Denoiser in GLSL:** `shadow*` uniforms/samplers in GLSL must remain `0`; `colortex0` must remain unblurred 1-spp/low-spp linear HDR so DLSS-RR (`colortex5`) reconstructs crisp 16×16 light edges without smearing.

---

## 2. Repository Map

```text
VibrantPT/
├── AGENTS.md                        # Workspace rules & autonomous verification mandate
├── ARCHITECTURE.md                  # This handoff guide
├── CONTRACT.md                      # Authoritative C++/HLSL/GLSL ABI, barriers, §7 math & §8–§9 gates
├── tools/
│   └── verify_capture.py            # Automated visual/HDR/log/perf verification & baseline gate CLI
├── .agents/
│   ├── milestones.md                # M1–M4 roadmap & verified exit status
│   ├── scouting/feature_matrix.md   # Feature-to-milestone matrix
│   ├── agents/                      # orchestrator, build-shader-verifier, visual-verifier, perf-optimizer, rt-researcher
│   └── perf/
│       └── baselines.json           # Locked performance history ("M1", "M2")
├── mod/
│   ├── xmake.lua                    # C++20 legacy-loader client DLL build (clang-cl, Streamline SDK)
│   └── src/
│       ├── ContractABI.h            # FrameConstants (336B), InstanceMetadata/EmissiveLight/DIReservoir (32B)
│       ├── EmissivePalette.h        # Ported ../Revox per-block emissive color/brightness/emitter lookup
│       ├── RuntimeBridge.h/.cpp      # legacy-loader hooks (Camera PreRender/SetupCamera/Render, RenderChunkBuilder::build, reset)
│       ├── RuntimeBridge.h/.cpp     # Bridges Bedrock game/render hooks to D3D12/DXR/Streamline
│       ├── camera/HaltonJitter.*    # Camera history ring, unjittered VP/InvVP/PrevVP, FrameConstants population
│       ├── dxr/
│       │   ├── ChunkGeometryPool.*  # Vertex/index arena pools + nearest-first 512 emissive light sorting (96-block radius)
│       │   ├── AccelerationStructureManager.* # Budgeted BLAS builds (24/frame), 300-block eviction, per-frame TLAS
│       │   ├── RayQueryLightingPass.*         # Root sig, cs_6_5 PSO, CBV/SRV/UAV ring dispatch
│       │   └── RayQueryLightingDXIL.h         # Compiled DXIL bytecode array (`kRayQueryLightingDXIL`) from dxc.exe
│       ├── dlss/StreamlineManager.* # Streamline sl.interposer init, DLSS-RR options, per-frame tagging & evaluation
│       └── hook/
│           ├── ResourceStateTracker.*         # Pre-DXR / Pre-DLSS-RR / Pre-Final barriers + aux UAV/hit-dist textures
│           └── D3D12Runtime.*                # DXGI/D3D12 passive hooks, target discovery, BMP/.f16 capture, QPC+GPU timestamps
│   └── shaders/
│       ├── contract_abi.hlsli       # C++/HLSL ABI mirror + packed normal & triangle fetch helpers
│       ├── brdf.hlsli               # PCG RNG, Dufresne/Duff ONB, GGX VNDF, Cook-Torrance, algebraic F_Schlick
│       ├── emissive_palette.hlsli   # Exact 15-tier ../Revox linear Rec.709 palette (`EvalEmissiveSurfaceRadiance`)
│       ├── sky.hlsli                # Analytic Rayleigh/Mie sky dome + analytic y=[192,197] blocky clouds (M3 upgrade target)
│       ├── ray_helpers.hlsli        # Inline DXR 1.1 RayQuery shadow (first-hit) & closest-hit helpers
│       ├── restir_di.hlsli          # Top-3 deterministic hard-shadowed lights + far-light ReSTIR DI + analytical unit-cube clearance
│       ├── gi_specular.hlsli        # 1-bounce cosine diffuse GI + GGX specular reflections
│       └── rayquery_lighting.hlsl   # Main cs_6_5 compute entry (`CSMain`), branchless `SnapToTexel`, wave sky early-out
└── shaderpack/shaders/
    ├── shaders.properties           # Buffer formats (`RGBA16F`/`RGBA8`/`RG16F`/`Depth32F`), shadowMapResolution=1
    ├── block.properties             # Block IDs: 10001 foliage, 10002 water, 10003 glass/ice, 10011..10025 emitters, 10030 metal
    ├── lib/
    │   ├── common.glsl              # Bitfield flags (`colortex1.a`), sRGB EOTF/OETF, `emissiveTierFromBlockId`
    │   ├── material.glsl            # LabPBR 1.3 decode + vanilla PBR fallbacks
    │   └── motion.glsl              # Unjittered D3D12 UV motion vector math (`frameJitterNdc` compensation)
    ├── gbuffers_terrain.vsh/.fsh    # Static world geometry + cutout foliage double-sided normal flip
    ├── gbuffers_entities.vsh/.fsh   # Dynamic entities (writes `colortex3.a = 1.0`, includes `entityVelocity` in motion vectors)
    ├── gbuffers_hand.vsh/.fsh       # First-person viewmodel (`MAT_FLAG_FIRST_PERSON_HAND`, zero motion vectors)
    ├── gbuffers_water.vsh/.fsh      # Translucent water (`MAT_FLAG_WATER_TRANSMISSIVE`)
    ├── gbuffers_skybasic.* / _skytextured.* # Sky bypass (`MAT_FLAG_SKY_UNLIT`)
    ├── gbuffers_clouds.* / _textured.*    # Clouds currently `discard` (M3 will upgrade clouds & sky)
    └── final.vsh/.fsh               # Native-res Karis bloom + 9-tap auto-exposure + calibrated AgX Punchy + sRGB dither
```

---

## 3. Frame Execution Pipeline & Buffer ABI

Every frame executes sequentially on Bedrock/RenderDragon's `DIRECT` command queue:

```text
Stage A (RenderDragon GLSL G-Buffers)
  ├── gbuffers_terrain / entities / hand / water / skybasic
  ├── Writes: colortex1 (linear albedo + flags), colortex2 (F0 + roughness),
  │           colortex3 (world normal + entity flag .a), colortex4 (unjittered D3D12 MV), depthtex0
  ▼
Barrier Set 1 (D3D12Runtime -> ResourceStateTracker::TransitionPreDXR + PreDXRCallback)
  ├── TLAS build & chunk BLAS uploads (camera-relative world coords) + emissive light buffer upload
  ├── colortex0 -> UAV, mod_dlss_* -> UAV, colortex1..4 & depthtex0 -> NON_PIXEL_SHADER_RESOURCE
  ▼
Stage B (HLSL cs_6_5 Compute: rayquery_lighting.hlsl [8,8,1])
  ├── Wave-coherent sky early-out (`EvaluateSky`)
  ├── Branchless 16×16 tangent-plane `SnapToTexel` (suppressed for `colortex3.a > 0.5` dynamic entities & hand)
  ├── Revox 15-tier self-emission + soft solar disk shadow + ReSTIR DI blocklight + 1-bounce GI + GGX specular
  ├── Writes: colortex0 (noisy linear HDR .rgb, geometry mask .a),
  │           mod_dlss_roughness (u1), mod_dlss_spec_hit_dist (u2), g_CurrReservoirs (u3)
  ▼
Barrier Set 2 (TransitionPreDLSSRR)
  ├── colortex0, mod_dlss_roughness, mod_dlss_spec_hit_dist -> NON_PIXEL_SHADER_RESOURCE
  ├── colortex5 -> UNORDERED_ACCESS
  ▼
Stage C (NVIDIA Streamline DLSS-RR: StreamlineManager::Evaluate)
  ├── Inputs: colortex0 (ScalingInputColor), colortex1..4, depthtex0, mod_dlss_roughness, mod_dlss_spec_hit_dist
  ├── Output: colortex5 (ScalingOutputColor at native swapchain resolution)
  ▼
Barrier Set 3 (TransitionPreFinal + RestoreCommandListState)
  ├── colortex5 -> PIXEL_SHADER_RESOURCE; RenderDragon descriptor heaps, root signature, PSO restored
  ▼
Stage D (RenderDragon GLSL final.fsh -> Swapchain Backbuffer)
  └── 12-tap Karis bloom + 9-tap log-avg auto-exposure [0.78, 1.32] + AgX Punchy + 8-bit dither
```

### Render Targets & Auxiliary Buffers

| Buffer | Format | Resolution | Channel Semantics |
| :--- | :--- | :--- | :--- |
| `colortex0` | `RGBA16F` | Render | `.rgb`: Noisy linear HDR radiance; `.a`: `1.0` geometry, `0.0` sky |
| `colortex1` | `RGBA8` | Render | `.rgb`: Linear albedo `[0.02, 0.99]`; `.a`: bitfield (`0x0F` emissive tier `1..15`, `0x10` cutout, `0x20` water/glass, `0x40` hand, `0x80` sky) |
| `colortex2` | `RGBA8` | Render | `.rgb`: Linear $F_0$; `.a`: Linear perceptual roughness $r \in [0.02, 1.0]$ ($\alpha = r^2$ in BRDF) |
| `colortex3` | `RGBA16F` | Render | `.rgb`: World normal (`+X` E, `+Y` U, `+Z` S); `.a`: `1.0` dynamic entity, `0.0` static/water/hand |
| `colortex4` | `RG16F` | Render | `.rg`: Unjittered `prevUvD3D - currUvD3D` motion vectors in `[-1, 1]` |
| `colortex5` | `RGBA16F` | Native Output | `.rgb`: DLSS-RR denoised linear HDR output |
| `depthtex0` | `R32_TYPELESS` | Render | Hardware depth (`depthInverted` plumbed to `FrameConstants` & `sl::Constants`) |
| `mod_dlss_roughness` | `R8_UNORM` | Render | Unpacked roughness copied in `CSMain` |
| `mod_dlss_spec_hit_dist` | `R16_FLOAT` | Render | Specular hit distance in blocks (`0.0` on miss) |
| `mod_restir_reservoirs[2]` | Structured `32B` | Render | Ping-pong `DIReservoir` per pixel |

### DXR & Root Signature (`space0`)
- **`b0`:** `FrameConstants` (`336` B: `viewProj`, `invViewProj`, `prevViewProj`, `cameraPos`, `prevCameraPos`, `sunDir`, `sunRadiance`, `skyZenith`, `skyHorizon`, `renderSize`, `outputSize`, `jitterPx`, `frameIndex`, `emissiveLightCount`, `depthInverted`, `flags`, `texelGridDensity`, `_pad`).
- **`t0`..`t11`:** TLAS (`t0`), `colortex1..4` (`t1..t4`), `depthtex0` (`t5`), `g_ChunkVertices` (`t6`), `g_ChunkIndices` (`t7`), `g_InstanceMetadata` (`t8`), `g_EmissiveLights` (`t9`), `g_PrevReservoirs` (`t10`), `g_BlockAtlas` (`t11`).
- **`u0`..`u3`:** `colortex0` (`u0`), `mod_dlss_roughness` (`u1`), `mod_dlss_spec_hit_dist` (`u2`), `g_CurrReservoirs` (`u3`).
- **DXR Instance Masks:** `0x01` Opaque, `0x02` Cutout foliage, `0x04` Water/Transmissive, `0x08` Dynamic Entity.

---

## 4. Key Implementation Details & Resolved Pitfalls (M1–M2)

1. **Zero-Lag Camera Matching:** Bedrock's game thread (`LevelRendererPlayer::$setupCamera`) runs ahead of the render thread. `StandaloneEntry.cpp` pushes unjittered matrices into a 16-slot ring (`g_CamRing`) and `LevelRendererCamera::$render` matches `ViewRenderObject::mViewData` (`lag=0`) before invoking `UpdateCamera`. `CommitExecutedFrame()` runs once inside `ExecuteLightingAndDLSSRR` so multiple `OMSetRenderTargets` calls per frame never clobber `prevViewProj`/`prevCameraPos`.
2. **Command-List Splits (`nvoglv64`):** RenderDragon's OpenGL-on-D3D12 interop splits a single frame across multiple command lists. G-buffer detection and `mLastRgba16fToSrv` (`colortex5`) state live at frame scope on `D3D12Runtime`, validated by `outputWidth x outputHeight`, `R16G16B16A16_FLOAT`, and `ALLOW_UNORDERED_ACCESS`.
3. **RenderDragon Interop UV Orientation:** `colortex1..4` and `depthtex0` store row 0 at bottom-left (`ndc.y = unjitteredUv.y * 2.0 - 1.0`), verified in `ReconstructRelPos`.
4. **Chunk Streaming Stability:** `RenderChunkGeometryResetHook` deliberately skips `RemoveSubchunk` on pool recycle; subchunks are replaced atomically on rebuild and evicted at `> 300` blocks (`AccelerationStructureManager.cpp`). Render-thread scratch vectors eliminate per-frame heap allocations.
5. **ReSTIR Temporal Normalization & Solid Emitters:** `restir_di.hlsli` divides by the unclamped `mTotal = r.M + prevM` before clamping stored `M <= 12.0` (preventing runaway light accumulation), and uses analytical unit-cube exit clearance `0.52 * rcp(max(maxAxis, 0.5))` for solid block emitters (`Lava`, `Glowstone`, `Froglight`, etc.).
6. **Non-Invasive Telemetry & Capture Triggers:**
   - Capture: writing `<out_dir>|<frames>|<dump_hdr>` to `.agents/captures/trigger_capture.txt` dumps sequential 24-bit swapchain BMPs (`frame_XXXX.bmp`) + optional `colortex0`/`colortex5` `.f16` raw HDR dumps and writes `capture.done`.
   - Benchmark: writing `<csv_path>|<frames>` to `.agents/perf/trigger_bench.txt` records 9 columns (`frame_idx,present_ms,tlas_ms,rayquery_ms,dlss_rr_ms,final_ms,cpu_predxr_ms,cpu_dxr_ms,cpu_present_ms`) via ring-buffered D3D12 GPU queries + QPC timers.
   - Calibration logs write to `$env:TEMP\vibrantpt_boot.log` and `$env:TEMP\vibrantpt_calibration.log`.

---

## 5. Build, Validation, Deploy & Verification Commands

### Compile HLSL (`cs_6_5` DXIL Header)
```powershell
& "C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\dxc.exe" -T cs_6_5 -E CSMain -WX -O3 -Fh mod\src\dxr\RayQueryLightingDXIL.h -Vn kRayQueryLightingDXIL mod\shaders\rayquery_lighting.hlsl
```

### Validate GLSL (`36` checks: plain + `-DIS_RENDERDRAGON=1`)
```powershell
$g = (Get-Command glslangValidator.exe).Source
foreach ($f in Get-ChildItem shaderpack\shaders\*.vsh) { & $g -l -S vert $f.FullName; & $g -l -S vert -DIS_RENDERDRAGON=1 $f.FullName }
foreach ($f in Get-ChildItem shaderpack\shaders\*.fsh) { & $g -l -S frag $f.FullName; & $g -l -S frag -DIS_RENDERDRAGON=1 $f.FullName }
```

### Build C++20 Mod DLL & Check Exports
```powershell
$env:Path = [System.Environment]::GetEnvironmentVariable("Path","Machine") + ";" + [System.Environment]::GetEnvironmentVariable("Path","User")
xmake build -P mod -v
dumpbin /EXPORTS mod\bin\VibrantPT\VibrantPT.dll
```

### Deploy to LeviLauncher Bedrock (`1.26.60.05`)
```powershell
$inst = "$env:LOCALAPPDATA\LeviLauncher\Instances\1.26.60.05\mods"
Copy-Item -Force mod\bin\VibrantPT\VibrantPT.dll, mod\bin\VibrantPT\VibrantPT.pdb "$inst\VibrantPT\"
Copy-Item -Force -Recurse shaderpack\shaders\* "$inst\renderdragon\shaderpacks\shaderpack\shaders\"
Remove-Item -Force -Recurse "$inst\renderdragon\cache\shaders\*" -ErrorAction SilentlyContinue
```

### Automated Verification (`tools/verify_capture.py`)
```powershell
# Static 32f + HDR + logs
python tools/verify_capture.py --frames-dir .agents/captures/mX_static --mode static --hdr-dir .agents/captures/mX_static/hdr --log-file "$env:TEMP/vibrantpt_calibration.log" --heatmap-out .agents/captures/mX_static_heatmap.png --out-json .agents/captures/mX_static_verdict.json

# Moving-camera pan 32f
python tools/verify_capture.py --frames-dir .agents/captures/mX_pan --mode pan --log-file "$env:TEMP/vibrantpt_calibration.log" --heatmap-out .agents/captures/mX_pan_heatmap.png --out-json .agents/captures/mX_pan_verdict.json

# 600-frame benchmark comparison (keep trigger_capture.txt absent!)
python tools/verify_capture.py --timings-csv .agents/perf/mX_bench.csv --baseline .agents/perf/baselines.json --out-json .agents/perf/mX_perf_verdict.json
```

---

## 6. Verified Baselines & Remaining Roadmap

### Locked Baselines (`.agents/perf/baselines.json`)

| Version | `present_ms` Med / P99 | `vibrantpt_gpu_total` Med / Max | `rayquery_ms` Med | `dlss_rr_ms` Med | `cpu_dxr_ms` Med / Max | VibrantPT `>16.67ms` Stalls | Static Flicker (`p99` / ratio) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **M1** | `7.5624` / `19.8528` ms | `6.7062` / `8.4951` ms | `1.0711` ms | `5.3914` ms | `1.2001` / `3.3001` ms | `0` | `0.031532` / `0.31%` |
| **M2** | `7.4109` / `11.6550` ms | `6.5817` / `8.8053` ms | `0.6881` ms (`-35.8%`) | `5.4390` ms | `1.2702` / `2.4558` ms | `0` | `0.026279` / `0.27%` |

*(Note: Both M1 and M2 observed 5–7 periodic ~1.02s host Bedrock/OS `present_ms` spikes outside VibrantPT's hooks; per `CONTRACT.md` §9.1, hard-stall and tail-regression gates evaluate VibrantPT's own GPU/CPU pipeline alongside `p95_ms`/`p99_ms`.)*

### Remaining Milestones
- **Milestone 3 (Next): Complementary Reimagined Two-Layer Cube Clouds, Sky & Cave GI**
  - Currently `shaderpack/shaders/gbuffers_clouds.fsh` `discard`s and clouds are evaluated analytically in `mod/shaders/sky.hlsli::EvaluateBlockyClouds` (single deck `y=[192,197]`).
  - Upgrade to **dual-layer Complementary Reimagined–style blocky cube clouds** (primary lower cumulus deck + higher thin upper deck) with beveled sun lighting, subtle self-shadow depth, and clean horizon fade without depth-sorting artifacts.
  - Upgrade sky zenith/horizon/twilight curves synced to `FrameConstants` (`skyZenith`, `skyHorizon`, `sunRadiance`) so missed GI/reflection rays match the sky accurately.
  - Polish 1-bounce cave GI & cutout foliage (`RAY_MASK_CUTOUT = 0x02`) while keeping 16×16 texel snapping intact and passing all `verify_capture.py` gates vs `M2`.
- **Milestone 4 (Final): Universal Texel-Snapped Water & Tinted Shadows (Perf Bake-Off)**
  - Quantize water ripples, surface normals, reflection/refraction origins, and caustics strictly to the 16×16 block grid (`gbuffers_water.*` + `RayQuery` CS).
  - Run an A/B `rayquery_ms` performance bake-off comparing **Approach A (DXR Mask `0x04` RayQuery Transmissive Traversal)** vs **Approach B (Analytical / Proxy Tinted Shadow)** and lock `M4` on the winner.
