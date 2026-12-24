# VibrantPT Locked Milestones

> **Test Environment:** Minecraft Bedrock Creative world `"test"`  
> **Verification Harness:** `python tools/verify_capture.py` (automated visual + frametime gates)  
> **Core Aesthetic Invariant:** Universal 16×16 texel-snap consistency across all applicable lighting, shadows, and water effects.

---

## Milestone 1 (M1): Zero-Flicker, Zero-Dropout Stability & Perf Baseline — **COMPLETE (2026-12-02)**
**Goal:** Eliminate active rendering defects and establish automated visual and frametime baselines in Creative world `"test"`.

### Scope
* Instrument and fix **shadow flickering** (audit async BLAS fence waits, Halton jitter un-projection sign in `RayQuery`, unjittered `colortex4` motion vectors, ReSTIR history rejection, and `sl::Resource::state`).
* Instrument and fix **intermittent total lighting dropouts** (audit RenderDragon `colortex0`/`colortex5` hook stability, null/empty TLAS frames, descriptor heap restoration, UAV barriers before DLSS-RR, and NaN/Inf clamping).
* Wire lightweight `D3D12_QUERY_TYPE_TIMESTAMP` brackets (TLAS, `RayQuery` CS, DLSS-RR, `final.fsh`) and CSV output for `tools/verify_capture.py`.
* Capture and lock the initial performance baseline (`M1`) in `.agents/perf/baselines.json`.

### Exit Criteria (Automated Gates) — **ALL PASSED**
* [x] `build-shader-verifier`: Clean C++ (`xmake`), HLSL (`dxc -T cs_6_5 -WX`), and GLSL (`glslangValidator`) builds.
* [x] `visual-verifier` (`verify_capture.py --mode static` & `--mode pan` across 32-frame bursts in `"test"`):
  * [x] **0** unlit/dropout frames (`mean_luma >= 0.65 * burst_median`, zero dark-spike anomalies — static `0/32`, daylight moving pan `0/32`).
  * [x] **0** `NaN`/`Inf`/negative pixels in `colortex0` and `colortex5` (`4/4` `.f16` HDR dumps clean).
  * [x] Static shadow flicker score below threshold (`temporal_std_p99 = 0.031532 <= 0.045`, `flicker_pixel_ratio = 0.003116 <= 0.025`).
  * [x] **0** D3D12 validation errors, `DEVICE_REMOVED`, Streamline errors, or RenderDragon handle-loss logs.
* [x] `perf-optimizer`: 600-frame benchmark trace recorded in `.agents/perf/baselines.json` (`version = "M1"`) with `vibrantpt_stall_16ms_count = 0` (`present_ms` median `7.5624 ms`, VibrantPT GPU total median `6.7062 ms` / max `8.4951 ms`, `cpu_dxr_ms` median `1.2001 ms` / max `3.3001 ms`).

---

## Milestone 2 (M2): Rethinking Voxels Texel-Snapped Blocklight & `../Revox` Palette — **COMPLETE (2026-12-02)**
**Goal:** Deliver the signature crisp 16×16 texel-snapped lighting identity using the exact emissive color palette ported from `../Revox`.

### Scope
* Read `../Revox` from the parent project directory and port its exact emissive color palette, temperatures, and relative intensities into `mod/shaders/emissive_palette.hlsli` and C++ `EmissiveLight` emission setup.
* Implement branchless world-locked 16×16 tangent-plane texel snapping (`CONTRACT.md` §7) across ReSTIR DI blocklight, direct sun shadows, and diffuse GI.
* Prevent self-intersection/corner light leaks and ensure moving entities/hand avoid world-grid swimming.
* Polish `final.fsh` (bloom, auto-exposure, AgX tone mapping) so `../Revox` colors render faithfully without hue shifting.

### Exit Criteria (Automated Gates) — **ALL PASSED**
* [x] `visual-verifier`: Crisp 16×16 texel-aligned blocklight shadows verified in `"test"` (`m2_static` daylight `temporal_std_p99 = 0.026279`, `flicker = 0.27%`, HDR `0 NaN/Inf/neg`; `m2_night` static `temporal_std_p99 = 0.013835`, `flicker = 0.16%`; moving-camera `m2_pan` `dropout = 0`, zero entity/texel swimming, `0` D3D12/Streamline/RenderDragon log errors).
* [x] `perf-optimizer`: Math & `RayQuery` register-pressure audit passed; locked as `"M2"` in `.agents/perf/baselines.json` (`median_ms = 7.4109 ms` [`-2.0%` vs M1], `rayquery_ms = 0.6881 ms` [`-35.76%` vs M1], `vibrantpt_gpu_total_median_ms = 6.5817 ms` [`-1.86%` vs M1], `p99_ms = 11.6550 ms` [`-41.29%`], `vibrantpt_stall_16ms_count = 0`).

---

## Milestone 3 (M3): Complementary Reimagined Two-Layer Cube Clouds, Sky & Cave GI
**Goal:** Establish sky/atmosphere identity with dual-layer blocky clouds and clean 1-bounce cave GI.

### Scope
* Implement **two-layer Complementary Reimagined–style cube clouds** (lower primary blocky cumulus deck + higher secondary thin blocky layer) with crisp beveled sun lighting, subtle shadow depth, and horizon fade.
* Upgrade sky zenith/horizon/twilight curves and synchronize `FrameConstants` (`skyZenith`, `skyHorizon`, `sunRadiance`) so missed GI/reflection rays match the sky color accurately.
* Polish 1-bounce diffuse GI in enclosed spaces/caves and cutout foliage (`0x02`) shadow/translucency handling while strictly maintaining the 16×16 texel-snap look.

### Exit Criteria (Automated Gates)
* `visual-verifier`: Both cloud layers clearly visible with crisp blocky geometry, zero depth-sorting/z-fighting artifacts against terrain, accurate twilight transitions, and zero M1/M2 regressions.
* `perf-optimizer`: Cloud pass GPU timestamp audited and optimized (DDA/analytical box stepping, early-out via wave intrinsics); no hitch/stutter regressions against M2 baseline.

---

## Milestone 4 (M4): Universal Texel-Snapped Water & Tinted Shadows (Perf Bake-Off)
**Goal:** Complete water, specular, and stained-glass tinted shadows while keeping every effect locked to the 16×16 texture grid and picking the fastest tinted-shadow algorithm.

### Scope
* **Universal Snap Audit:** Enforce 16×16 texel snapping across all remaining lighting, reflection, and shadow paths where applicable.
* **Tinted Shadows A/B Performance Study (Required):**
  1. Prototype **Approach A (RayQuery Transmissive Traversal):** Extend existing shadow `RayQuery` over Instance Mask `0x04` to accumulate stained-glass/water color transmittance directly.
  2. Prototype **Approach B (Analytical / Fake Tinted Shadow):** Evaluate whether a cheaper approximation (e.g., screen/voxel-grid tint lookup or single-hit tinted shadow proxy) achieves equivalent 16×16-snapped tinted shadows at significantly lower `rayquery_ms`.
  3. Record side-by-side visual captures and `perf-optimizer` GPU timestamps in `.agents/perf/m4_tinted_shadow_bakeoff.md`, then lock the winning approach.
* **16×16 Grid-Locked Water Shader:** Implement water wave normals, reflections, and underwater caustics strictly quantized to the 16×16 texture grid (`gbuffers_water.*` + `RayQuery` CS).
* Final end-to-end `perf-optimizer` math/VGPR/barrier sweep across `/mod`, `/mod/shaders`, and `/shaderpack`.

### Exit Criteria (Automated Gates)
* `visual-verifier`: Stained glass casts crisp 16×16-snapped colored shadows; water ripples, reflections, and caustics stay cleanly inside the 16×16 texel grid; zero flicker/dropouts/NaNs.
* `perf-optimizer`: Bake-off report completed with benchmark evidence; final M4 median frametime, P99/1% low, hitch rate, and VRAM high-water mark pass all §9.1 gates and update `.agents/perf/baselines.json`.