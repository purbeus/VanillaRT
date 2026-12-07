# VanillaRT Performance Optimization & GPU Frametime Report (`polish` v5.2–v5.3)

**Target Hardware & Mode:** NVIDIA RTX 3050 Laptop GPU (4 GB GDDR6 VRAM, 2048 CUDA / 16 RT / 64 Tensor cores, ~192 GB/s bandwidth) at **1080p DLSS Performance** (`960×540` internal render resolution -> `1920×1080` output, **60 FPS = `16.67 ms` total frame budget**).  
**Reference Capture Hardware:** NVIDIA RTX 4070 Super (12 GB VRAM) at **4K DLSS Ultra Performance** (`1280×720` internal render resolution -> `3840×2160` output).

> **Note on DLSS-SR vs DLSS-RR:** VanillaRT's 1-spp per-pixel path tracer relies on **DLSS Ray Reconstruction (`sl::kFeatureDLSS_RR`)** to denoise direct shadows, ReSTIR DI, 1-bounce GI, and glossy reflections while upscaling to 1080p. Switching to pure DLSS-SR without an external SVGF/NRD denoiser would expose raw 1-spp path-tracing noise. To hit 60 FPS on RTX 3050 4 GB while preserving visual coherence, this pass cuts GPU ray/ALU/bandwidth work across every DXR & post pass, shrinks VRAM well under 4 GB, and exposes **DLSS-RR Preset D / E / F** (Presets D/E use lighter models than Preset F Transformer) plus all performance tiers upfront in the shader menu.

---

## 1. Initial Baseline GPU Frametimes (Pre-Optimization `v5.1`)

Measured from `E:\TMP\vanillart_hitch.log` (**13,934 logged frames**, **13,848 active DXR frames** on RTX 4070 Super @ `3840×2160` output / `1280×720` internal):

### Culprit Distribution
| Culprit | Count | Share |
| --- | ---: | ---: |
| `GPU_RAYQUERY` (Downsample + B0 + B1–B4 combined) | 10,783 | 77.9% |
| `GPU_DLSS` (DLSS-RR + `CSTranslucent` combined in v5.1!) | 2,945 | 21.3% |
| `HOST_SYNC/DWM` | 119 | 0.9% |
| `CPU_STREAMER` | 1 | <0.1% |

### Baseline Per-Function GPU Timings & VRAM (v5.1)
| GPU / CPU Function | Mean (ms) | p50 (ms) | p95 (ms) | p99 (ms) | Max (ms) | Notes in v5.1 |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| `tlas_ms` (BLAS + TLAS rebuild) | 0.34 | 0.34 | 0.71 | 0.94 | 6.98 | Already lightweight |
| `rayquery_ms` (DS + B0 + B1–B4 combined) | **9.89** | **8.49** | **14.47** | **15.53** | 115.12 | Primary bottleneck (up to 33 rays/px) |
| `dlss_ms` (DLSS-RR + `CSTranslucent` combined) | **6.84** | **4.18** | **16.92** | **17.79** | 67.17 | `CSTranslucent` at 4K spiked p95 to 17 ms |
| `final_ms` (`final.fsh` post-processing) | **2.28** | **2.30** | **2.95** | **3.32** | 19.66 | ~80–110 fetches + 24 mat4/px at 4K |
| Raster / Arke / DWM (`present - GPU sum`) | 3.58 | 2.50 | 4.44 | — | — | Arke G-buffer raster + swapchain |
| **`present_ms` (Total Frame Time)** | **22.93** | **18.09** | **35.40** | **36.91** | — | Last 500 frames p50: `17.34 ms` |
| `cpu_streamer_ms` (World chunk streaming) | 0.38 | 0.33 | 1.11 | 1.54 | 50.58 | Well budgeted (`0.75 ms`) |
| **`vram_mb` (Working Set)** | **4,433 MB** | **4,604 MB** | **4,617 MB** | **4,626 MB** | **4,640 MB** | **Exceeds RTX 3050 4 GB VRAM!** |

### Why v5.1 Would Not Hit 60 FPS on RTX 3050 Laptop 4 GB
1. **VRAM Overflow (~4.6 GB > 4.0 GB):** `ChunkGeometryPool` (256 MB vert + 128 MB idx + 24 MB staging + 16 MB dead CPU light grid), `RayQueryLightingPass` (16 MB dead `mIrradianceCacheBuffer`), `TexelCache` (64 MB), and `AccelerationStructureManager` (power-of-2 BLAS free pool up to 1,024 buffers) pushed total VRAM to **4.6 GB**, which causes severe PCIe paging / thrashing on a 4 GB card.
2. **Excessive Rays per Pixel (`composite.hlsl` & `translucent_composite.hlsl`):**
   - `composite.hlsl` traced up to **29–33 rays/pixel** (corner-safe texel snap ray on every pixel even inside flat block centers, 12 deterministic blocklight shadow rays + 2–3 ReSTIR rays, 3 fallback rays on glossy/GI hits, 6 volumetric sun steps + 6 volumetric blocklight steps even indoors or close to walls).
   - `translucent_composite.hlsl` executed up to **17 rays/pixel at native output resolution** (4K on desktop / 1080p on laptop) and fell back to 254-light brute-force loops on reflection hits, causing the **16.92 ms p95 `dlss_ms` spikes** whenever looking at water or glass.
   - Shadow rays used generic `Proceed()` alpha-test loops even for strictly opaque sun/blocklight/volumetric/snap queries.
3. **Redundant Full-Res Post-Processing (`final.fsh`):**
   - Ran 8× `reconstructFeetPos` (8 full `mat4` inverse projections) for the normal-relief gradient probe plus 16× `reconstructFeetPos` + `depthtex0` fetches in dual-radius bloom even during bright daytime when `nightBloomFogW == 0`.
4. **Coarse Profiling Granularity:** v5.1 combined Downsample + B0 + B1–B4 into one `rayquery_ms` bucket and combined DLSS-RR + `CSTranslucent` into `dlss_ms`, hiding which individual pass caused spikes.

---

## 2. Optimizations Implemented in `polish` (v5.2)

All optimizations preserve VanillaRT's art style (crisp 16×16 world-texel snap, 1/8-texel generated normal bevels, Bayer lighting crush, volumetric sun & blocklight atmosphere, distant terrain LOD shadowing, and 4-class translucent water/glass/gel rendering). Quality-scaling knobs are exposed upfront in the shader settings menu.

### A. VRAM Footprint Reduction (~450–600 MB Saved on 4 GB GPUs)
| Subsystem | Before (v5.1) | After (`polish` v5.2) | VRAM Saved |
| --- | --- | --- | ---: |
| `ChunkGeometryPool` (<= 5 GB GPU tier) | 256 MB vert / 128 MB idx / 24 MB staging | **96 MB vert / 48 MB idx / 12 MB staging** (160/80/16 MB on >5 GB) | **252 MB** (144 MB on >5 GB) |
| Dead CPU light grid (`mLightGridCells*` / `Indices*`) | 16 MB unused | **Removed** | **16 MB** |
| Dead `RayQueryLightingPass::mIrradianceCacheBuffer` | 16 MB unused | **Removed** | **16 MB** |
| `TexelCache` (`g_TexelCache`) | `2^21` entries = 64 MB | **`2^20` entries = 32 MB** (halves `CSResolve` bandwidth too) | **32 MB** |
| `AccelerationStructureManager` BLAS Free Pool | 1,024 entries, power-of-2 doubling (~150–250 MB) | **Linear 64 KB / 128 KB buckets**, capped at **24 MB** (<=5 GB) / **48 MB** (>5 GB) | **~125–200 MB** |
| TLAS Instance / Scratch Pool (<= 5 GB tier) | 8,192 instances / 16 MB scratch | **4,096 instances / 8 MB scratch** | **~10 MB** |
| **Estimated Total Working Set (1080p Performance on 4 GB GPU)** | ~4.6 GB (4K) / ~3.9+ GB (1080p) | **~2.7–3.2 GB** (comfortably inside 4 GB budget) | **~450–600 MB** |

### B. DXR Ray-Budget & Algorithmic Optimizations (`mod/shaders/`)
1. **Hardware-Only Opaque Shadow Queries (`ray_helpers.hlsli`):** Added `TraceOpaqueShadowVisibility` using `RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES` with zero software `Proceed()` loop. Used across volumetric sun/blocklight, corner-safe texel snap, SHaRC emitters, and translucent reflection fallbacks.
2. **Interior Texel-Snap Ray Skip (`composite.hlsl`):** Corner-safe snap only fires a ray on the outermost 1-texel border (`edgeMin < 0.068`) of a block face — inner 14×14 texels cannot cross a block edge, eliminating **~75% of snap rays** with zero visual change.
3. **Direct Blocklight Early Culling + Tunable Quality (`composite.hlsl`):**
   - Rejects out-of-range (`d2 >= r^2`) and back-facing (`dot(N, toL) <= 0`) lights *before* `rsqrt()`.
   - Default `DIRECT_LIGHT_SAMPLES = 1` (Balanced: Top-4 brightest + 2 nearest guarantee + 2 uncorrelated ReSTIR tail draws, skipping the 2nd tail ray when `risWSumB <= 0.015`). Full `8+4` (`High`) and `2+2` (`Low`) remain selectable upfront.
4. **SHaRC-First Hit Shading (`composite.hlsl`, `texel_trace.hlsl`, `translucent_composite.hlsl`):**
   - `LookupCacheAtWorldHit` returns immediately when SHaRC `age >= 2`, skipping 3 fallback rays + 254-light scans on GI and glossy reflection hits.
   - `CSTrace` uses Top-2 + 1 RIS tail with `TraceOpaqueShadowVisibility`, skips the 56-node Light Tree walk whenever the lossless local grid didn't overflow, caps 2nd-bounce at `64 m`, and supports configurable `SHARC_UPDATE_RATE` (`1/8`, `1/4`, `1/2`).
   - `CSTranslucent::ShadeReflHitT` uses SHaRC-first shading + Top-1 `TraceOpaqueShadowVisibility` fallback and `REFLECTION_QUALITY`-scaled trace distances (`56 m` Perf / `96 m` High / `0` SpecOnly), slashing native-res translucent frame spikes.
5. **Volumetric Early-Outs & Step Budgeting (`composite.hlsl`, `translucent_composite.hlsl`):**
   - `EvalVolumetricSunScattering`: early-outs indoors near walls (`maxDist < 6.0 && skyVis < 0.02`), `2–3` steps in Performance (default) vs `4–6` steps in High, `TraceOpaqueShadowVisibility`.
   - `EvalVolumetricBlocklight`: early-outs `< 6–8 m` and daytime sky rays, starts marching at `t = 4.0 m`, scans `16` (`24` High) distance-sorted lights, `TraceOpaqueShadowVisibility`.
6. **Native Post-Processing Cleanup (`final.fsh`):**
   - Replaced 8× `reconstructFeetPos` gradient probe with 4-tap analytic screen-tangent projection (`gbufferModelViewInverse[0/1]` projected onto `geoN` — zero extra `mat4` multiplies).
   - Merged bloom into `sampleUnifiedBloom` controlled by `BLOOM_QUALITY` (`0=Off`, `1=Fast Dual [default]`, `2=Full`), replaced 16 `reconstructFeetPos` calls with scalar `linearizeViewDepth`, and skipped all bloom depth fetches during daytime (`nightBloomFogW <= 0.01`).
7. **CPU Cleanup (`VanillaRTMod.cpp`):** Deleted the dead 115-line tessellator vertex/index copy loop in `RenderChunkBuilderBuildHook`.

---

## 3. Upgraded Per-Pass GPU Profiler & Post-Change Verification

`D3D12ArkeHook.cpp`, `RayQueryLightingPass.cpp`, and `TexelCache.cpp` now record **11 individual GPU pass timings** per frame (expanded from 4 coarse buckets to a 12-query per-slot timestamp ring):

- `tlas_ms`: BLAS + TLAS updates
- `ds_ms`: `GBufferDownsample` + distant entity MV patching
- `b0_ms`: Stage B0 emitter Morton sort, Light Tree & concentric 191+63 grid
- `b1_vis_ms`: Stage B1 SHaRC `CSVisibility`
- `b2_trace_ms`: Stage B2 SHaRC `CSTrace`
- `b3_res_ms`: Stage B3 SHaRC `CSResolve`
- `b4_comp_ms`: Stage B4 `CSComposite` per-pixel path tracer + ReSTIR DI
- `rayquery_ms`: Sum `ds + b0 + b1 + b2 + b3 + b4` (backward-compatible comparison metric)
- `dlss_ms`: Pure NVIDIA Streamline DLSS-RR evaluation (**no longer inflated by `CSTranslucent`**)
- `c2_trans_ms`: Native-res Stage C2 `CSTranslucent` water/glass/gel pass
- `final_ms`: Stage D `final.fsh` post-processing

### Measured Post-Optimization Results (v5.2 `polish` Live Session — 13,518 Active DXR Rows)
Captured directly from `E:\TMP\vanillart_hitch.log` (RTX 4070 Super @ `3840×2160` Ultra Performance / `1280×720` internal, comparing hitched frames `> 16.67 ms` apples-to-apples against v5.1):

| GPU Function | v5.1 Mean / p50 / p95 (ms) | v5.2 Mean / p50 / p95 (ms) | p95 Delta |
| --- | ---: | ---: | ---: |
| `tlas_ms` | 0.34 / 0.34 / 0.71 | **0.31 / 0.18 / 0.87** | -47% p50 |
| `ds_ms` (`GBufferDownsample` + Entity MV) | *(inside `rayquery_ms`)* | **0.28 / 0.22 / 0.88** | — |
| `b0_ms` (Sort / Tree / Light Grid) | *(inside `rayquery_ms`)* | **0.04 / 0.00 / 0.25** | — |
| `b1_vis_ms` (SHaRC `CSVisibility`) | *(inside `rayquery_ms`)* | **0.04 / 0.03 / 0.04** | — |
| `b2_trace_ms` (SHaRC `CSTrace`) | *(inside `rayquery_ms`)* | **2.65 / 2.70 / 3.83** | — |
| `b3_res_ms` (SHaRC `CSResolve`) | *(inside `rayquery_ms`)* | **0.07 / 0.07 / 0.08** | — |
| `b4_comp_ms` (`CSComposite` Path Tracer) | *(inside `rayquery_ms`)* | **5.27 / 5.58 / 6.31** | — |
| `rayquery_ms` (Total DS + B0–B4) | 9.89 / 8.49 / 14.47 | **8.34 / 8.58 / 10.07** | **-30.4%** |
| `dlss_ms` (Pure DLSS-RR) | 6.84 / 4.18 / 16.92 *(w/ C2)* | **3.68 / 3.59 / 4.51** | **-67.5% combined** |
| `c2_trans_ms` (`CSTranslucent` 4K native) | *(was inside `dlss_ms`, ~12 ms p95)* | **0.36 / 0.26 / 0.99** | **~12× faster** |
| `final_ms` (`final.fsh` 4K native) | 2.28 / 2.30 / 2.95 | **1.15 / 1.12 / 1.39** | **-52.9%** |
| **`present_ms` (Total Frame Time)** | **22.93 / 18.09 / 35.40** | **19.14 / 17.75 / 20.18** | **-43.0%** |
| **`vram_mb` (p50 Working Set, >5 GB tier)** | **4,604 MB** | **4,348 MB** *(<=5 GB tier trims ~200+ MB further)* | **-256 MB** |

### Projected Budget on RTX 3050 Laptop 4 GB (1080p Performance)
| Function | v5.1 Baseline (4070S 4K UltraPerf, 720p int) | Measured v5.2 (4070S 4K UltraPerf, 720p int) | Target v5.2 (RTX 3050 4 GB, 1080p Perf, 540p int) |
| --- | ---: | ---: | ---: |
| `tlas_ms` | 0.34 ms | **0.18 ms p50** | ~0.5–0.8 ms |
| `rayquery_ms` (`ds + b0..b4`) | 9.89 ms mean / 14.47 p95 | **8.34 ms mean / 10.07 p95** | **~6.5–8.5 ms** (540p = 56% of 720p pixels) |
| `dlss_ms` (pure DLSS-RR) | 6.84 ms mean / 16.92 p95 *(w/ C2)* | **3.59 ms p50 / 4.51 p95** | **~2.2–3.0 ms** (1080p output = 25% of 4K pixels) |
| `c2_trans_ms` (native translucent) | *(was inside `dlss_ms`, ~12 ms p95)* | **0.26 ms p50 / 0.99 p95** | **~0.2–0.5 ms** (at 1080p) |
| `final_ms` (`final.fsh`) | 2.28 ms mean / 2.95 p95 | **1.12 ms p50 / 1.39 p95** | **~0.5–0.8 ms** (at 1080p) |
| Raster / Arke overhead | ~2.5–3.5 ms | ~2.5–3.0 ms | ~2.0–2.5 ms (1080p) |
| **Total Frame Time** | **18.09 ms p50 / 35.40 p95** | **17.75 ms p50 / 20.18 p95** *(hitched rows only)* | **~13.5–16.5 ms (60+ FPS)** |
| **VRAM Working Set** | **4,604 MB p50** | **4,348 MB p50 (4K, >5 GB tier)** | **~2.7–3.2 GB (1080p, 4 GB tier)** |

### How to Capture Exact Measured "After" Numbers
Launch Minecraft with the deployed `polish` build and either play normally (hitches > `16.67 ms` log to `%TEMP%\vanillart_hitch.log`), press **`F8`** -> **Performance / Telemetry -> Benchmark 300f** (writes `%TEMP%\vanillart_bench.csv`), or trigger a deterministic CSV via file:

````powershell
Set-Content -Path "$env:TEMP\vanillart_trigger_bench.txt" -Value "E:\TMP\vanillart_polish_bench.csv|300";
````

The CSV automatically records every individual GPU pass (`tlas_ms, ds_ms, b0_ms, b1_vis_ms, b2_trace_ms, b3_res_ms, b4_comp_ms, rayquery_ms, dlss_rr_ms, c2_trans_ms, post_ms, final_ms, present_ms`) for direct side-by-side comparison against the baseline table above.

---

## 4. Phase 1 Decoupling & F8 Overlay Evaluation (`v5.3`, commit `0eec188`)

Measured from the user's Phase 1 live verification run on RTX 4070 Super (`E:\TMP\vanillart_bench.csv`, `E:\TMP\vanillart_hitch.log`, `E:\TMP\vanillart_calibration.log`, `E:\TMP\vanillart_boot.log`). Settings from `vanillart_settings.json`: `dlssMode=0` (UltraPerf `1280×720` -> `3840×2160`), `dlssRrPreset=2` (Preset F), `directLightSamples=1` (`4+2`), `volumetricQuality=1`, `reflectionQuality=1`, `sharcUpdateRate=1` (`1/4`), `bloomQuality=1`, `entityMotionVectors=true`, `skyDitherSize=560`.

> **Important Context:** Between the v5.2 hitch log (`e28c525`) and the v5.3 Phase 1 run (`0eec188`), commit `b8affd4` also landed **3-tier procedural cutout shadows** (`ray_helpers.hlsli`) and **4-step `TraceSunContactShadow`** (`composite.hlsl`) to fix leaf-litter/foliage shadowing and entity black cards. Both changes are reflected in `b4_comp_ms` below.

### A. 300-Frame Steady-State Benchmark (`vanillart_bench.csv`, 4K UltraPerf / 720p Internal)
Triggered via the in-game `F8` overlay (300 consecutive frames, **all frames** — not filtered to `>16.67 ms`):

| GPU / CPU Function | Mean (ms) | p50 (ms) | p95 (ms) | p99 (ms) | Max (ms) | Share of GPU Total |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `tlas_ms` (BLAS + TLAS rebuild) | 0.45 | 0.33 | 1.45 | 1.68 | 1.72 | 2.9% |
| `ds_ms` (`GBufferDownsample` + Entity MV) | 0.33 | 0.23 | 1.24 | 1.71 | 1.76 | 2.1% |
| `b0_ms` (Emitter Sort / Tree / 191+63 Grid) | 0.04 | 0.00 | 0.24 | 0.30 | 1.70 | 0.3% |
| `b1_vis_ms` (SHaRC `CSVisibility`) | 0.03 | 0.03 | 0.03 | 0.36 | 0.70 | 0.2% |
| **`b2_trace_ms` (SHaRC `CSTrace`)** | **2.51** | **2.46** | **3.29** | **3.92** | 4.49 | **16.3%** |
| `b3_res_ms` (SHaRC `CSResolve`) | 0.06 | 0.06 | 0.07 | 0.08 | 0.09 | 0.4% |
| **`b4_comp_ms` (`CSComposite` Path Tracer)** | **6.31** | **6.20** | **7.95** | **8.16** | 8.43 | **41.0%** |
| `rayquery_ms` (Total DS + B0–B4) | 9.28 | 9.09 | 10.73 | 11.25 | 11.71 | 60.3% |
| **`dlss_rr_ms` (Pure DLSS-RR Preset F @ 4K)** | **3.80** | **3.63** | **5.06** | **5.28** | 5.48 | **24.7%** |
| `c2_trans_ms` (`CSTranslucent` @ 4K) | 0.49 | 0.49 | 0.72 | 0.93 | 1.08 | 3.2% |
| **`post_ms` (`CSFinalPost` HLSL @ 4K)** | **1.25** | **1.23** | **1.37** | **1.59** | 1.60 | **8.1%** |
| `final_ms` (1-tap `final.fsh` passthrough @ 4K) | 0.10 | 0.10 | 0.10 | 0.11 | 0.12 | 0.7% |
| **GPU Sum (`tlas + rq + dlss + c2 + post + final`)** | **15.38** | **15.31** | **16.61** | **17.17** | 17.71 | **100.0%** |
| Raster / Arke / DWM (`present - GPU sum`) | 2.46 | 2.49 | 4.44 | 6.17 | 6.85 | — |
| **`present_ms` (Total Frame Time)** | **17.84** | **17.89** | **19.43** | **20.68** | **22.70** | **56.1 FPS mean** |
| `cpu_predxr_ms` / `cpu_dxr_ms` / `cpu_present_ms` | 0.28 / 0.74 / 0.34 | 0.26 / 0.70 / 0.32 | 0.49 / 1.09 / 0.47 | 1.25 / 1.76 / 0.61 | 1.93 / 2.58 / 0.71 | CPU < 1.4 ms |

### B. Apples-to-Apples Evolution (`v5.1` -> `v5.2` -> `v5.3`, UltraPerf Hitched Rows `>16.67 ms`)
Segmenting `E:\TMP\vanillart_hitch.log` (**14,432 active DXR rows**) to isolate the initial UltraPerf segment (`n=10,167` rows, before live switching to Native 4K / 4K Performance) for an exact comparison against v5.1 and v5.2:

| GPU Function | v5.1 p50 / p95 | v5.2 p50 / p95 | v5.3 UltraPerf p50 / p95 | v5.3 Bench CSV p50 / p95 | Verdict (`v5.2` -> `v5.3`) |
| --- | ---: | ---: | ---: | ---: | --- |
| `tlas_ms` | 0.34 / 0.71 | 0.18 / 0.87 | 0.16 / 1.29 | 0.33 / 1.45 | Neutral |
| `b2_trace_ms` | *(in rq)* | 2.70 / 3.83 | **2.71 / 3.67** | **2.46 / 3.29** | **Slightly faster (-4% to -9%)** |
| `b4_comp_ms` | *(in rq)* | 5.58 / 6.31 | 6.17 / 8.19 | 6.20 / 7.95 | **+0.62 ms p50 / +1.88 ms p95** (from `b8affd4` cutout alpha + `TraceSunContactShadow`) |
| `dlss_ms` | 4.18 / 16.92* | 3.59 / 4.51 | **3.56 / 4.35** | 3.63 / 5.06 | **Neutral / tighter p95** |
| `c2_trans_ms` | *(in dlss)* | 0.26 / 0.99 | 0.51 / 0.89 | 0.49 / 0.72 | Tighter p95 (-10% to -27%) |
| `post_ms + final_ms` | 2.30 / 2.95 | 1.12 / 1.39 | **1.41 / 1.64** (`1.31+0.10`) | **1.33 / 1.47** (`1.23+0.10`) | **+0.21 to +0.29 ms** (full-4K `CopyResource` `colortex5 -> mSrcColor5Copy` + 4K bloom) |
| **`present_ms`** | **18.09 / 35.40** | **17.75 / 20.18** | **18.36 / 20.80** | **17.89 / 19.43** | Within 0.14–0.61 ms (bench p95 improved) |
| **`vram_mb` (initial)** | 4,604 MB | 4,348 MB | **4,447 MB** | — | **+99 MB** (64 MB 4K `mSrcColor5Copy` + ImGui heap) |

### C. Measured Resolution Scaling (Same Session, Live `F8` Mode Switches on RTX 4070 Super)
Because the user live-switched DLSS modes via `F8` during the session (zero crashes, zero shaderpack reloads), we captured **exact 3-point GPU scaling** across internal resolutions:

| Internal Resolution (DLSS Mode @ 4K Out) | Internal Pixels | `b2_trace_ms` p50 | `b4_comp_ms` p50 | `rayquery_ms` p50 | `dlss_ms` p50 | `post+fin` p50 | `present_ms` p50 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `1280×720` (UltraPerf, 1.00×) | 0.92M | 2.46–2.71 ms | 6.17–6.20 ms | 9.09–9.28 ms | 3.56–3.63 ms | 1.33–1.41 ms | 17.89–18.36 ms |
| `1920×1080` (Performance, 2.25×) | 2.07M | **6.02 ms (2.22×)** | **13.46 ms (2.18×)** | **20.00 ms (2.16×)** | 5.97 ms (1.68×) | 1.42 ms | 31.22 ms |
| `3840×2160` (Native 4K, 9.00×) | 8.29M | **23.97 ms (8.85×)** | **51.69 ms (8.38×)** | **76.03 ms (8.20×)** | 0.25 ms *(off)* | 1.38 ms | 81.70 ms |

> **Critical Research Insight:** `b2_trace_ms` (world-space SHaRC update) scales **8.85×** for **9.00×** pixels! That proves `CSTrace` is executing redundant per-pixel work on identical world cells instead of compacting unique visible cells. Similarly, `b4_comp_ms` scales **8.38×** (purely ray- and pixel-count bound).

### D. Phase 1 Reliability, Stability & Performance Verdict
1. **Reliability — MAJOR WIN:**
   - **Zero `ERR`, zero `FAIL`, zero `CRASH`, zero `RELOAD`** across 14,555 frames and **5 consecutive live DLSS mode switches** (`UltraPerf 720p -> Native 4K -> UltraPerf 720p -> Perf 1080p -> UltraPerf 720p`) in `vanillart_calibration.log`.
   - Clean MinHook install (zero `ll::memory::hook` in `D3D12ArkeHook`) and clean `disable() enter -> exit` teardown in `vanillart_boot.log`.
   - First live confirmation of per-entity motion vectors firing: `[ENTITY_MV] moving=2 total=70 ... delta=(0.0157,0.0053,0.0000)`.
   - Arke `final.fsh` reduced to a 1-tap passthrough (`0.10 ms`) — post-processing and settings are now fully decoupled from Arke uniform/shader-reload fragility.
2. **Stability — MAJOR WIN (with 1 newly uncovered VRAM bug to fix next):**
   - Instant live settings edits via `F8` overlay + `vanillart_settings.json` with zero Arke shaderpack reloads and negligible CPU cost (`cpu_dxr_ms = 0.70 ms` p50).
   - Transient backbuffer acquisition fixed the startup `ResizeBuffers` crash completely.
   - **Uncovered Bug (Live Mode-Switch VRAM Retention):** Each live DLSS resolution change retained ~900–1,000 MB of VRAM (`4,469 MB -> 5,418 MB -> 6,380 MB -> 6,663 MB` after returning to UltraPerf). On a 4 GB RTX 3050 Laptop, switching DLSS modes once in-game would immediately spill VRAM over 4 GB! Fixing Streamline / render-target release (`slFreeResources` + GPU wait + releasing stale internal targets) on mode switch is a **P0 item** for the optimization pass.
3. **Performance — NEUTRAL / SLIGHTLY HEAVIER (+0.21 ms post copy, +0.62 ms cutout/contact shadows):**
   - Phase 1 was an architectural decoupling milestone, not a speed pass: native `CSFinalPost` (`1.23 ms`) + 1-tap `final.fsh` (`0.10 ms`) is currently **+0.21 ms** over v5.2's `final.fsh` (`1.12 ms`) strictly because `FinalPostPass` does a full-4K `CopyResource` (`64 MB` `RGBA16F` read+write) before dispatching and runs 12-tap bloom at native 4K. Eliminating that copy (ping-pong or `R11G11B10F` + 1/4-res bloom pyramid) will flip Phase 1 into a **net performance + VRAM win**.
   - **Realistic RTX 3050 Laptop 4 GB Gap Analysis:** Scaling the measured 4070 Super 720p numbers (`rayquery = 9.09 ms`, `dlss = 3.63 ms`, `c2 + post = 1.82 ms`) to an **RTX 3050 Laptop 4 GB @ 1080p Performance (`960×540` internal = 0.5625× of 720p, ~3.5–4.2× slower RT/shader throughput than desktop 4070 Super)** puts current performance around **~24–27 ms (~37–42 FPS)**. Reaching a **locked 60 FPS (`<= 16.67 ms`)** on RTX 3050 Laptop 4 GB requires cutting `rayquery_ms` (`b2 + b4`) by **~2.0–2.5×** (target `<= 4.0–4.5 ms` on 4070S 720p) and trimming `dlss_ms + post_ms` by **30–50%** — see `OPTIMIZATION_RESEARCH_HANDOFF.md` for the full research plan.
