# VanillaRT Optimization Research Handoff (`polish` Branch, v5.3 Phase 1)

**Purpose:** Self-contained technical handoff for an optimization research pass on **VanillaRT** (`C:\Users\kaize\Documents\Projects\VanillaRT`). Read this alongside `PERFORMANCE_OPTIMIZATION.md`, `CONTRACT.md`, and `ARCHITECTURE.md`.

---

## 1. Mission & Non-Negotiable Constraints

### Performance Target
- **Target GPU:** NVIDIA **RTX 3050 Laptop GPU** (**4 GB GDDR6 VRAM**, 2048 CUDA / 16 Gen-2 RT / 64 Gen-3 Tensor cores, ~192 GB/s, 40–60 W TGP).
- **Target Resolution & Framerate:** **1080p (`1920×1080` output) at locked 60 FPS (`<= 16.67 ms` total frame time; `<= 14.0–14.5 ms` GPU DXR+DLSS+Post budget)** using **DLSS Performance** (`960×540` internal render resolution).
- **VRAM Ceiling:** Strictly **`< 3.5 GB`** total process working set on a 4 GB card (to guarantee zero WDDM/PCIe paging hitches), including zero VRAM leaks across live `F8` DLSS mode/preset switches.

### Non-Negotiable Visual Guardrails
**Zero sacrifices to art style or coherence from a distance are allowed.** Every default optimization MUST preserve:
1. **Crisp 16×16 world-texel snap** + **motion-invariant 1/8-texel generated normal bevels** (`final_post.hlsl`, `composite.hlsl`).
2. **Distance coherence:** 128 m TLAS shadows seamlessly blending into Distant Terrain LOD screen-space horizon shadows (`112–148 m`), emissive blocklights visible out to `220 m+`, preserved distant 1–2 px dynamic entities with accurate motion vectors (`GBufferDownsample`), and crisp procedural cutout shadows on foliage/grass/leaf litter.
3. **Art style pillars:** Revox-saturated spherical skybox (`SKY_DITHER_SIZE=560`, `SKY_BIT_CRUSH=32`), 32-level Bayer lighting crush, hardware-raytraced volumetric sun & blocklight atmosphere, 2-bounce diffuse GI (`SHaRC`), glossy reflections, 4-class translucent water/glass/gel/portal (`CSTranslucent`), and neutral-shadow AgX tonemapping.
4. **Opt-in Policy:** If a research idea meaningfully alters visual quality or trades fidelity for speed, expose it as a **live toggle/preset in `core::SettingsStore` (`vanillart_settings.json`) + `ImGuiOverlay` (`F8`)**, keeping the art-accurate path available.

---

## 2. Current Measured Baseline (`v5.3` Phase 1, Commit `0eec188`)

Captured on the reference machine (**RTX 4070 Super 12 GB**, `3840×2160` output) with `vanillart_settings.json` defaults (`dlssMode=0` UltraPerf `1280×720` internal, `dlssRrPreset=2` Preset F, `directLightSamples=1` [4+2], `volumetricQuality=1`, `reflectionQuality=1`, `sharcUpdateRate=1` [1/4], `bloomQuality=1`, `entityMotionVectors=true`).

### A. 300-Frame Steady-State Benchmark (`E:\TMP\vanillart_bench.csv`, 4K UltraPerf / 720p Internal)
| Pass | Mean (ms) | p50 (ms) | p95 (ms) | Max (ms) | % of GPU | Hot Source File |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| `tlas_ms` | 0.45 | 0.33 | 1.45 | 1.72 | 2.9% | `mod/src/dxr/AccelerationStructureManager.cpp` |
| `ds_ms` | 0.33 | 0.23 | 1.24 | 1.76 | 2.1% | `mod/shaders/gbuffer_downsample.hlsl` |
| `b0_ms` | 0.04 | 0.00 | 0.24 | 1.70 | 0.3% | `emitter_sort.hlsl`, `light_tree_build.hlsl` |
| `b1_vis_ms` | 0.03 | 0.03 | 0.03 | 0.70 | 0.2% | `mod/shaders/texel_visibility.hlsl` |
| **`b2_trace_ms`** | **2.51** | **2.46** | **3.29** | **4.49** | **16.3%** | `mod/shaders/texel_trace.hlsl` (325 lines) |
| `b3_res_ms` | 0.06 | 0.06 | 0.07 | 0.09 | 0.4% | `mod/shaders/texel_resolve.hlsl` |
| **`b4_comp_ms`** | **6.31** | **6.20** | **7.95** | **8.43** | **41.0%** | `mod/shaders/composite.hlsl` (**1,190 lines; 130k-line DXIL!**) |
| **`rayquery_ms` (DS+B0–B4)** | **9.28** | **9.09** | **10.73** | **11.71** | **60.3%** | — |
| **`dlss_rr_ms` (Preset F @ 4K)** | **3.80** | **3.63** | **5.06** | **5.48** | **24.7%** | `mod/src/dlss/StreamlineManager.cpp` |
| `c2_trans_ms` (4K native) | 0.49 | 0.49 | 0.72 | 1.08 | 3.2% | `mod/shaders/translucent_composite.hlsl` (416 lines) |
| **`post_ms` (`CSFinalPost` @ 4K)** | **1.25** | **1.23** | **1.37** | **1.60** | **8.1%** | `mod/shaders/final_post.hlsl` (546 lines), `FinalPostPass.cpp` |
| `final_ms` (1-tap `final.fsh`) | 0.10 | 0.10 | 0.10 | 0.12 | 0.7% | `shaderpack/shaders/final.fsh` |
| **GPU Total** | **15.38** | **15.31** | **16.61** | **17.71** | **100%** | — |
| Raster / Arke / DWM | 2.46 | 2.49 | 4.44 | 6.85 | — | Bedrock + Arke G-buffer raster |
| **`present_ms` (Total)** | **17.84** | **17.89** | **19.43** | **22.70** | **56.1 FPS** | `cpu_dxr_ms` = `0.70 ms` p50 |

### B. Measured 3-Point Internal Resolution Scaling (RTX 4070 Super, `E:\TMP\vanillart_hitch.log`)
| Internal Res | Pixel Ratio | `b2_trace_ms` p50 | `b4_comp_ms` p50 | `rayquery_ms` p50 | `dlss_ms` p50 | `present_ms` p50 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `1280×720` (4K UltraPerf) | 1.00× | 2.46–2.71 ms | 6.17–6.20 ms | 9.09–9.28 ms | 3.56–3.63 ms | 17.89–18.36 ms |
| `1920×1080` (4K Perf) | 2.25× | **6.02 ms (2.22×)** | **13.46 ms (2.18×)** | **20.00 ms (2.16×)** | 5.97 ms | 31.22 ms |
| `3840×2160` (Native 4K) | 9.00× | **23.97 ms (8.85×)** | **51.69 ms (8.38×)** | **76.03 ms (8.20×)** | 0.25 ms *(off)* | 81.70 ms |

### C. Realistic Gap to 60 FPS on RTX 3050 Laptop 4 GB (1080p Performance = `960×540` Internal)
- **Hardware Ratio:** RTX 4070 Super (56 Ada Gen-3 RT cores, 7168 CUDA, 504 GB/s) vs RTX 3050 Laptop 4 GB (16 Ampere Gen-2 RT cores, 2048 CUDA, 192 GB/s, power-limited) is approximately **3.5–4.2× faster** in raytracing/compute throughput.
- **Pixel Ratio:** `960×540` internal = **0.5625×** of `1280×720`; `1920×1080` output = **0.25×** of `3840×2160`.
- **Projected Current v5.3 Cost on RTX 3050 Laptop 4 GB (1080p Perf):**
  - `rayquery_ms` (`ds + b0..b4`): `9.09 ms × 0.5625 × ~3.8 ≈ 19.4 ms` (**already exceeds the entire 16.67 ms budget!**)
  - `dlss_rr_ms` (Preset F @ 1080p): `3.63 ms × 0.25 × ~3.5 ≈ 3.2 ms`
  - `c2_trans + post + final` (@ 1080p): `1.82 ms × 0.25 × ~3.0 ≈ 1.4 ms`
  - `tlas_ms` + Arke/Bedrock raster + DWM: `~2.5–3.0 ms`
  - **Total Projected Today:** **`~26–27 ms` (~37–39 FPS)** — roughly **10–11 ms over budget**!
- **Required Target on Reference RTX 4070 Super (4K UltraPerf / 720p Internal) to Unlock 60 FPS on RTX 3050 Laptop:**
  - **`rayquery_ms` (`b2 + b4`):** Cut from **`9.09 ms` -> `<= 4.0–4.5 ms`** (a **2.0–2.3×** speedup -> projects to **`~8.5–9.5 ms`** on RTX 3050 @ 540p).
  - **`dlss_ms`:** Cut from **`3.63 ms` -> `<= 2.0–2.5 ms`** (Preset D/E or NRD/SVGF+DLSS-SR -> projects to **`~1.5–2.2 ms`** on RTX 3050 @ 1080p).
  - **`post_ms`:** Cut from **`1.23 ms` -> `<= 0.45–0.55 ms`** (projects to **`~0.4 ms`** on RTX 3050 @ 1080p).

---

## 3. Prioritized Optimization Research Backlog (Ranked by ROI)

### P0 — Immediate Quick Wins & Newly Discovered Bugs

#### P0.1: Fix Live DLSS Mode-Switch VRAM Leak (`+950 MB` per switch!)
- **Evidence:** In `E:\TMP\vanillart_hitch.log`, switching DLSS modes live via `F8` caused `vram_mb` to climb monotonically: `4,469 MB` (UltraPerf) -> `4,954 MB` (Native 4K) -> `5,418 MB` (back to UltraPerf) -> `6,380 MB` (4K Perf) -> **`6,663 MB`** (back to UltraPerf).
- **Root Cause Verified in Code:** `mod/src/dlss/StreamlineManager.cpp:145` loads `slFreeResources` into `mFnFreeResources`, **but never invokes it** when `SetMode()`, `SetPreset()`, or output resolution changes! Check also whether `TexelCache`, `GBufferDownsamplePass`, or `RayQueryLightingPass` retain stale resolution-dependent buffers or wait on GPU completion before releasing them.
- **Fix:** Flush the GPU queue cleanly on DLSS mode/preset/resolution transitions and call `mFnFreeResources(sl::kFeatureDLSS_RR, viewport)` (and `sl::kFeatureDLSS` when applicable) before re-evaluating at the new resolution. **ROI: Prevents instant 4 GB VRAM OOM on RTX 3050.**

#### P0.2: Eliminate Full-Res `mSrcColor5Copy` & Move Bloom to 1/4-Res Dual-Filter Pyramid
- **Evidence:** `mod/src/dxr/FinalPostPass.cpp:295` executes `cmdList->CopyResource(mSrcColor5Copy.Get(), nativeRes.colortex5)` on a full-resolution `RGBA16F` texture every frame (**64 MB VRAM at 4K / 16 MB at 1080p**, 128 MB read+write bandwidth = **~0.25 ms at 4K**), AND `mod/shaders/final_post.hlsl` computes dual-radius 12-tap Karis bloom directly at native output resolution (`post_ms = 1.23 ms` p50).
- **Research/Fix:**
  1. Either downsample `colortex5` into a **1/4-res `R11G11B10_FLOAT` bloom pyramid** (2–3 Kawase/Dual-Filter passes = ~0.10–0.15 ms total at 4K, < 2 MB VRAM!) and do single-pass in-place read-modify-write in `CSFinalPost` (or `R11G11B10_FLOAT` scratch for the 3×3 texel-snap neighborhood — cutting scratch VRAM & bandwidth in half!).
  2. Notice `final_post.hlsl` only needs a 3×3 neighborhood for texel-snap / normal-relief (or groupshared 10×10 tile preload in `[numthreads(8,8,1)]`!). If `CSFinalPost` reads `colortex5` directly with a groupshared tile or `R11G11B10_FLOAT` half-size buffer, you eliminate the 64 MB copy AND most texture fetches.
- **ROI: `-0.65 to -0.80 ms` on 4070S 4K, `-16 to -64 MB` VRAM.**

#### P0.3: Reclaim `+0.62 ms p50 / +1.88 ms p95` Regression in `b4_comp_ms` (`b8affd4` Cutout & Contact Shadows)
- **Evidence:** Between v5.2 (`e28c525`, `b4_comp_ms = 5.58 / 6.31 ms` p50/p95) and v5.3 (`0eec188`, `b4_comp_ms = 6.20 / 7.95 ms` p50/p95), commit `b8affd4` added 3-tier procedural cutout alpha in `mod/shaders/ray_helpers.hlsli` and 4-step `TraceSunContactShadow` in `mod/shaders/composite.hlsl`.
- **Research/Fix:**
  1. Profile `TraceSunContactShadow` separately: skip it completely when hardware `sunVis <= 0.01` (already in shadow!), when `linearDepth > 14.0 m` (leaf litter is sub-pixel past ~12–14 m), or on non-ground upward-facing surfaces where screen-space depth cannot represent ground decals. Reduce 4 steps -> 2–3 jittered steps.
  2. In `ray_helpers.hlsli`, profile the procedural cutout `Proceed()` loop: replace expensive trig/modulo hashes with a 1-instruction integer bit-hash or `uint64` 8×8 mask LUT, and distance-gate `RAY_MASK_CUTOUT` alpha-testing (beyond ~40 m treat dense canopy blocks with `RAY_FLAG_FORCE_OPAQUE` or a cheap single-hash skip).
- **ROI: `-0.5 to -1.5 ms` p95 on 4070S 720p (`-1.0 to -3.0 ms` on RTX 3050).**

---

### P1 — Major Algorithmic Breakthroughs (Required to Hit 60 FPS on RTX 3050 Laptop)

#### P1.1: Compact Unique-Cell SHaRC Dispatch (`b2_trace_ms`: `2.46–2.71 ms` -> `< 0.50 ms` on 4070S!)
- **Smoking-Gun Evidence:** In the 3-point scaling table above, `b2_trace_ms` scaled **8.85×** when pixel count increased **9.00×** (`2.71 ms` @ 720p -> `6.02 ms` @ 1080p -> `23.97 ms` @ 2160p), even though SHaRC operates on fixed world-space `lod=2` (4×4 per block) cells!
- **Why It's Slow:** `CSVisibility` (`texel_visibility.hlsl`) writes a cache slot index per screen pixel, and `CSTrace` (`texel_trace.hlsl`) launches `W × H` threads (one per screen pixel, throttled by `SHARC_UPDATE_RATE`). When a close-up wall or grass block covers 200 screen pixels, dozens of threads independently trace rays for the **exact same SHaRC world cell** and fight over `InterlockedAdd` atomics!
- **Research Proposal:**
  1. In `CSVisibility` (`0.03 ms`!), maintain a per-frame `lastQueuedFrame` / atomic stamp in each `TexelCacheEntry` (or a small 128 KB bitfield for `2^20` slots).
  2. The **first** screen pixel to touch a visible SHaRC slot this frame atomically claims it (`InterlockedCompareExchange`) and appends `(slotIndex, representativeWorldPos, normal)` to a compact `RWStructuredBuffer<SharcWorkItem>` (`max ~65k–131k` unique visible cells, vs 921,600 screen pixels at 720p!).
  3. Dispatch `CSTrace` via **`ExecuteIndirect`** (or fixed indirect threadgroup count) with **1 thread per unique visible cell** (optionally round-robin `1/2` or `1/4` of the compact list per frame so update rate is uniform across near & far surfaces!).
  4. Also evaluate `RAY_FLAG_FORCE_OPAQUE` for 2nd-bounce GI rays inside `CSTrace` (sub-texel foliage cutouts on bounce #2 have zero visible impact).
- **Estimated ROI:** **4×–8× faster `b2_trace_ms`** (`2.5 ms -> ~0.35–0.60 ms` on 4070S; **saves `~4.0–4.8 ms` on RTX 3050 Laptop!**) with **better temporal stability** (zero atomic contention, uniform convergence on distant walls).

#### P1.2: Decompose & Streamline Monolithic `CSComposite` (`b4_comp_ms`: `6.20 ms` -> `<= 3.0–3.5 ms` on 4070S!)
- **Evidence:** `mod/shaders/composite.hlsl` (1,190 lines) + `restir_di.hlsli` (385) + `sky.hlsli` (354) + `ray_helpers.hlsli` (330) + `gi_specular.hlsli` (159) + `brdf.hlsli` (127) = **2,545 lines of HLSL compiled into a single 130,610-line DXIL header (`CompositeDXIL.h`)!**
- **Why It's Slow:**
  1. **Massive VGPR / Register Pressure & Occupancy Collapse:** Combining sky raymarching, volumetric sun, volumetric blocklight, direct sun, 4+2 deterministic blocklights, 2-sample ReSTIR DI, 1-bounce GI, glossy reflections, and distant LOD horizon march in ONE shader forces worst-case register allocation across all warps (very likely spilling to local memory on Ampere/Ada!).
  2. **Per-Pixel Ray Count Is Still High:** Even at `DIRECT_LIGHT_SAMPLES=1` (Balanced), a lit indoor/outdoor pixel can trace:
     - 1 direct sun ray (+ 1 edge texel-snap ray on borders + 4 contact shadow depth steps)
     - Up to **4 deterministic + 2 nearest + 2 ReSTIR DI = 8 blocklight shadow rays!**
     - 1 cosine-hemisphere GI ray
     - 1 glossy reflection ray
     - 2–3 volumetric sun shadow rays + 3–4 volumetric blocklight shadow rays
     - **Total: ~12–19 DXR rays per pixel!**
  3. **Full-Res Volumetrics:** `EvalVolumetricSunScattering` and `EvalVolumetricBlocklight` march at full internal resolution every frame even though volumetric fog is inherently low-frequency!
- **High-ROI Research Directions:**
  1. **Split `CSComposite` into Coherent Specialized Passes** (measure DXC/Nsight register counts & occupancy before/after!):
     - **Pass 1 (`CSSkyAndVolumetrics`):** Run **volumetric sun + volumetric blocklight at Half-Res (`W/2 × H/2`)** (4× fewer volumetric rays!) with temporal reprojection + bilateral depth-aware upsample into the main pass! Keep crisp 1×1 spherical stars/clouds/skybox full-res (pure ALU, fast).
     - **Pass 2 (`CSDirectLighting` — Sun + ReSTIR DI):** Dedicated low-register shader for direct sun + blocklight.
     - **Pass 3 (`CSIndirectLighting` — 1-Bounce GI + Glossy Reflections + Combine):** Dedicated shader; skips reflection rays cleanly on rough surfaces (`roughness > 0.65`) via tile/wave compaction or early-out.
  2. **Replace `4+2` Deterministic Blocklight Rays with Smarter Unbiased ReSTIR DI (`restir_di.hlsli`):**
     - Currently VanillaRT traces 4 brightest + 2 nearest deterministic shadow rays *plus* 2 RIS tail rays (= up to 8 shadow rays/px) because pure 1-sample ReSTIR had boiling/lag when moving around dense torch grids.
     - **Research:** Can **Top-1 brightest deterministic + 1–2 temporally-reused ReSTIR DI reservoirs** (with Jacobian-checked visibility reuse + spatial 1–2 neighbor reuse clamped to same normal/depth plane, fed directly into DLSS-RR) cut blocklight shadow rays from **6–8 -> 2–3 rays/px** with zero boiling and identical distant coherence? That alone could save **1.5–2.5 ms** on 4070S (**3–5 ms** on RTX 3050!).
  3. **Secondary-Ray Fast Flags & Distance/Roughness Pruning:**
     - Use `RAY_FLAG_FORCE_OPAQUE` on 1-bounce GI and rough glossy reflection rays (`roughness > 0.35`).
     - Test half-rate or checkerboard glossy reflections on high-roughness (`0.35 < roughness < 0.70`) surfaces (DLSS-RR reconstructs specular from hit-distance + motion vectors!).
  4. **Shader Execution Reordering (SER) / Software Tile Classification:**
     - Check if DXR `HitObject` / NVAPI SER is available or if simple 8×8 tile classification (sky-only tiles vs outdoor-sunlit vs indoor-dark vs rough-only) cuts warp divergence in `CSComposite`.
- **Estimated ROI:** **`6.20 ms -> ~2.8–3.5 ms` on 4070S 720p** (**saves `~6.0–7.5 ms` on RTX 3050 Laptop!**).

#### P1.3: Denoiser & Upscaler Research (`dlss_rr_ms`: `3.63 ms` @ 4K / `~3.2 ms` est @ 3050 1080p)
- **Context:** VanillaRT currently defaults to **`sl::kFeatureDLSS_RR` Preset F (Transformer)**. On Ampere (RTX 3050 Laptop), the Transformer model is dramatically heavier than **Preset D / E (CNN)** and **DLSS-SR**.
- **Research Tasks:**
  1. **Benchmark DLSS-RR Preset D (`dlssRrPreset=0`) vs Preset E (`1`) vs Preset F (`2`)** live via `F8` -> record exact `dlss_rr_ms` and visually compare motion-invariant normal bevels, distant mobs, and dark interior noise! If Preset D/E saves 35–50% of `dlss_rr_ms` with minimal visual delta, make Preset D or E the auto-default on `<= 5 GB` GPUs!
  2. **Investigate DLSS-SR + Lightweight Denoiser (NVIDIA NRD ReBLUR/ReLAX or custom 3-pass SVGF):**
     - The user's original target mentioned `1080p DLSS-SR performance`. Compare total cost (`denoiser_ms + dlss_sr_ms` + VRAM footprint) vs `dlss_rr_ms` (Preset D) on Ampere. Note: `StreamlineManager.cpp` already has the `#if VANILLART_LEGACY_RR` dual compile path (`sl::kFeatureDLSS` vs `sl::kFeatureDLSS_RR`), so prototyping is straightforward!

---

### P2 — 4 GB VRAM Hardening & Dead-Code Cleanup

1. **Full VRAM Audit on 1080p (`<= 5 GB` Tier):**
   - Current measured working set on 4070S (`> 5 GB` tier, 4K UltraPerf, before live mode switch): **`4,447 MB`**.
   - Known allocations to audit & trim for the `<= 5 GB` (RTX 3050 4 GB) tier:
     - `StreamlineManager` live-switch leak (**P0.1**: up to `~2,200 MB` leaked across 3 switches!).
     - `FinalPostPass::mSrcColor5Copy` (**P0.2**: `64 MB` @ 4K / `16 MB` @ 1080p).
     - `RayQueryLightingPass` lossless 32³×256 light grid (**`32 MB`**): Uses `uint32_t` indices for up to 65,536 emitters — packing 2× `uint16_t` emitter indices per `uint32_t` cuts this buffer **50% (`32 MB -> 16 MB`)** and halves memory bandwidth in `CSBuildTop4Grid` + `CSComposite`!
     - `TexelCache` (`32 MB`, `2^20` entries): On `<= 5 GB` tier at 540p internal, `2^19` entries (`16 MB`) covers 524,288 unique world cells (more than enough for 540p!) and halves `CSResolve` bandwidth.
     - `ChunkGeometryPool` (`96 MB` vert / `48 MB` idx / `12 MB` staging = `156 MB` on `<= 5 GB` tier) + `AccelerationStructureManager` (`24 MB` BLAS free pool + `8 MB` scratch + live BLASes).
2. **Dead Shader/Binary Cleanup:**
   - Check `mod/src/dxr/RayQueryLightingDXIL.h` (**146,277 lines** — unreferenced by any `.cpp`!) and `mod/shaders/rayquery_lighting.hlsl` (325 lines). If unused, removing it speeds up builds and keeps the repo clean.

---

## 4. Key Codebase Files & Architecture Quick Map

| Area | Files | Notes |
| --- | --- | --- |
| **ABI & Contract** | `CONTRACT.md`, `mod/src/ContractABI.h`, `mod/shaders/contract_abi.hlsli`, `shaderpack/shaders/lib/common.glsl` | **Update all 4 in lockstep** on any CB/resource/pass change! |
| **Main Path Tracer (B4)** | `mod/shaders/composite.hlsl` (1,190 L), `restir_di.hlsli` (385 L), `ray_helpers.hlsli` (330 L), `sky.hlsli` (354 L), `gi_specular.hlsli` (159 L), `brdf.hlsli` (127 L) | `#1` GPU bottleneck (`6.20 ms` p50, 41% of GPU). |
| **SHaRC World Cache (B1–B3)** | `mod/shaders/texel_visibility.hlsl`, `texel_trace.hlsl` (325 L), `texel_resolve.hlsl`, `texel_key.hlsli`, `mod/src/dxr/TexelCache.*` | `#2` GPU bottleneck (`2.46 ms` p50, 16.3% of GPU). |
| **Emitter Grid & Sort (B0)** | `mod/shaders/emitter_sort.hlsl`, `light_tree_build.hlsl`, `mod/src/dxr/RayQueryLightingPass.*` | `0.00–0.04 ms` p50; owns 32 MB lossless grid (`u16` packing candidate). |
| **DLSS-RR / Streamline (C)** | `mod/src/dlss/StreamlineManager.*` | `#3` GPU bottleneck (`3.63 ms` p50); **fix `slFreeResources` VRAM leak here**. |
| **Translucent Pass (C2)** | `mod/shaders/translucent_composite.hlsl` (416 L) | `0.49 ms` p50 @ 4K; runs in `TexelCache.cpp`. |
| **Native Post-Processing (D)** | `mod/shaders/final_post.hlsl` (546 L), `mod/src/dxr/FinalPostPass.*` | `1.23 ms` p50 @ 4K; **remove `mSrcColor5Copy` + 1/4-res bloom here**. |
| **Downsample + Entity MV (A2)** | `mod/shaders/gbuffer_downsample.hlsl`, `mod/src/dxr/GBufferDownsamplePass.*` | `0.23 ms` p50; preserves distant mobs & writes entity MVs. |
| **Hooks, Profiling & Frame Loop** | `mod/src/hook/D3D12ArkeHook.*` (3,194 L), `ResourceStateTracker.*` | MinHook D3D12 hooks, 13-timestamp GPU ring, CSV bench & hitch logger. |
| **Settings & F8 Overlay (E)** | `mod/src/core/SettingsStore.*`, `mod/src/overlay/ImGuiOverlay.*` | Add any new opt-in perf toggles here (`vanillart_settings.json`). |
| **World Streamer & Entities** | `mod/src/VanillaRTMod.cpp` (2,809 L), `AccelerationStructureManager.*`, `ChunkGeometryPool.*` | LeviLamina world hooks, BLAS/TLAS pools, VRAM tiering (`<= 5120 MB`). |

---

## 5. Build, Validate, Deploy & Benchmarking Playbook

> **Mandatory Formatting Rule (`CONTRACT.md` §0):** Always wrap PowerShell scripts and multi-line code blocks in **four backticks** (````), avoid unescaped pipes where copy-paste can corrupt them, and terminate PowerShell statements with `;`.

### Tool Paths on This Machine
- **DXC:** `C:\VulkanSDK\1.4.363.0\Bin\dxc.exe` (on `PATH`)
- **glslangValidator:** `C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe` (on `PATH`)
- **Build system:** `xmake` (`clang-cl` toolchain, `mod/xmake.lua`)
- **Deployed Mod DLL:** `C:\Users\kaize\AppData\Local\LeviLauncher\Instances\1.26.60.05\mods\vanillart-mod\vanillart-mod.dll`
- **Deployed Shaderpack:** `C:\Users\kaize\AppData\Local\LeviLauncher\Instances\1.26.60.05\Arke\shaderpacks\VanillaRT\` (verify exact folder if editing GLSL)
- **Live Settings File:** `C:\Users\kaize\AppData\Local\LeviLauncher\Instances\1.26.60.05\mods\vanillart-mod\vanillart_settings.json`
- **Logs & Benchmarks (`TEMP` is redirected to `E:\TMP`):**
  - `E:\TMP\vanillart_bench.csv` (300-frame benchmark triggered via `F8` overlay button)
  - `E:\TMP\vanillart_hitch.log` (CSV of every frame `> 16.67 ms` with per-pass GPU times + `vram_mb`)
  - `E:\TMP\vanillart_calibration.log` (DLSS mode switches, entity MV stats, errors)
  - `E:\TMP\vanillart_boot.log` (MinHook / LeviLamina init & clean teardown)

### Step 1: Compile Changed HLSL Shaders to DXIL Headers
Each HLSL shader embeds its compiled `cs_6_5` DXIL bytecode directly into a `mod/src/dxr/*DXIL.h` header via `dxc.exe -T cs_6_5 -WX -O3 -Fh <header> -Vn <symbol>`:

````powershell
$dxc = "C:\VulkanSDK\1.4.363.0\Bin\dxc.exe";
& $dxc -T cs_6_5 -E CSMain -WX -O3 -I mod\shaders -Fh mod\src\dxr\GBufferDownsampleDXIL.h -Vn kGBufferDownsampleDXIL mod\shaders\gbuffer_downsample.hlsl;
& $dxc -T cs_6_5 -E CSVisibility -WX -O3 -I mod\shaders -Fh mod\src\dxr\TexelVisibilityDXIL.h -Vn kTexelVisibilityDXIL mod\shaders\texel_visibility.hlsl;
& $dxc -T cs_6_5 -E CSTrace -WX -O3 -I mod\shaders -Fh mod\src\dxr\TexelTraceDXIL.h -Vn kTexelTraceDXIL mod\shaders\texel_trace.hlsl;
& $dxc -T cs_6_5 -E CSResolve -WX -O3 -I mod\shaders -Fh mod\src\dxr\TexelResolveDXIL.h -Vn kTexelResolveDXIL mod\shaders\texel_resolve.hlsl;
& $dxc -T cs_6_5 -E CSComposite -WX -O3 -I mod\shaders -Fh mod\src\dxr\CompositeDXIL.h -Vn kCompositeDXIL mod\shaders\composite.hlsl;
& $dxc -T cs_6_5 -E CSTranslucent -WX -O3 -I mod\shaders -Fh mod\src\dxr\TranslucentCompositeDXIL.h -Vn kTranslucentCompositeDXIL mod\shaders\translucent_composite.hlsl;
& $dxc -T cs_6_5 -E CSFinalPost -WX -O3 -I mod\shaders -Fh mod\src\dxr\FinalPostDXIL.h -Vn kFinalPostDXIL mod\shaders\final_post.hlsl;
````

*(Check exact `-E` entry point and `-Vn` symbol names at the top/bottom of each `*DXIL.h` header before overwriting! Also recompile `emitter_sort.hlsl` / `light_tree_build.hlsl` if touching Stage B0.)*

### Step 2: Validate GLSL (If Any Shaderpack File Changed)
````powershell
$glsl = "C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe";
Get-ChildItem -Path shaderpack\shaders -Include *.vsh,*.fsh -Recurse | ForEach-Object { & $glsl -l $_.FullName; & $glsl -l -DIS_ARKE=1 $_.FullName; };
````

### Step 3: Build & Deploy DLL
````powershell
xmake build -P mod -v;
Copy-Item -Force mod\build\windows\x64\release\vanillart-mod.dll "C:\Users\kaize\AppData\Local\LeviLauncher\Instances\1.26.60.05\mods\vanillart-mod\vanillart-mod.dll";
````
*(Verify `ll_mod_load` and `ll_memory_operator_overrided` remain exported via `dumpbin /EXPORTS` after build!)*

### Step 4: Deterministic A/B Benchmarking Workflow
1. Always measure **before and after** in the **same world spot & camera angle** using the **`F8` -> Performance -> Benchmark 300f** button (writes `E:\TMP\vanillart_bench.csv`).
2. To test **1080p Performance (`960×540` internal)** directly on the 4070 Super desktop, either window Minecraft to `1920×1080` + set `DLSS Mode = Performance` in `F8`, OR compare at `4K UltraPerf` (`1280×720` internal) and apply the verified scaling table above.
3. Also verify **VRAM stability** across 3 consecutive live `F8` DLSS mode switches (`UltraPerf -> Performance -> UltraPerf`) in `E:\TMP\vanillart_hitch.log` (`vram_mb` must return to baseline!).

---

## 6. Decoupling Context Reminder (`DECOUPLING_INVESTIGATION.md`)
- **Phase 1 (IMPLEMENTED in v5.3):** `IBedrockWorldAdapter`, `IGBufferFrontend`, vendored MinHook for D3D12, `SettingsStore` (`vanillart_settings.json`), native HLSL `final_post.hlsl`, and the in-game `F8` D3D12 ImGui overlay.
- **Phase 2 (LeviLamina removal) & Phase 3 (Arke removal):** Currently **ON ICE** by user decision. Do not start Phase 2/3 work during the optimization pass — simply remind the user about `DECOUPLING_INVESTIGATION.md` if a future LeviLamina or Arke update breaks VanillaRT.
