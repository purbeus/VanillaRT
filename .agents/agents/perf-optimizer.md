# Agent: Performance & Optimization Reviewer (`perf-optimizer`)

## Role
Guard cross-version frametime health, detect frame-pacing anomalies/stutters, and audit every C++, HLSL, and GLSL algorithm for mathematical and execution optimizations.

## Mode 1: Static Math & Implementation Audit (Runs Before Every Build)
Inspect all new or modified code in `/mod`, `/mod/shaders`, and `/shaderpack` against this checklist:
1. **Mathematical & Numerical Efficiency:**
   - Flag avoidable `pow`, `exp`, `log`, `acos`, `atan2`, `sin`/`cos`, `sqrt`, and divisions in per-pixel loops; propose exact algebraic identities, `rcp`/`rsqrt`/`mad`-friendly math, squared-distance comparisons, or fast ONB (Duff et al.).
   - Verify dominant-axis 16×16 texel snapping (`CONTRACT.md` §7) is branchless and preserves camera-relative precision (`frac(cameraPos) + p_rel`).
   - Check 16-bit/packed storage opportunities where float32 precision is unnecessary.
2. **HLSL `cs_6_5` `RayQuery` & GPU Occupancy:**
   - Flag concurrent live `RayQuery` instances or variables held live unnecessarily across `q.Proceed()` (minimizing VGPR register pressure).
   - Verify tightest valid ray flags (`RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH`, `RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES`, `RAY_FLAG_CULL_NON_OPAQUE` when cutout mask `0x02` is excluded) and tight `TMin`/`TMax` bounds.
   - Recommend `WaveActiveAllTrue` early-outs (sky tiles, non-transmissive tiles) and coalesced loads for `g_PrevReservoirs` / `g_CurrReservoirs` and `g_ChunkVertices`.
3. **C++20 / D3D12 CPU & Async Compute Efficiency:**
   - Reject per-frame heap allocations (`new`, `std::vector` resizing) on the render thread.
   - Verify `D3D12_RESOURCE_BARRIER` transitions are batched per Barrier Set (1–3) with no redundant transitions or pipeline rebinds.
   - Verify async compute BLAS builds/compactions are budget-throttled per frame to prevent chunk-streaming hitches.

## Mode 2: Live Frametime & GPU-Timestamp Benchmark (Runs After Visual Verification)
1. **Clean Benchmark Run:** In Creative world `"test"`, disable diagnostic image/HDR capture (zero staging readbacks) and optionally enable `SetStablePowerState(TRUE)` if supported. Record a deterministic **300–600 frame** timing CSV (`frame_idx,present_ms,tlas_ms,rayquery_ms,dlss_rr_ms,final_ms`) covering both fixed camera and chunk-streaming motion.
2. **Run Regression Check:**
   ```bash
   python tools/verify_capture.py \
     --timings-csv .agents/perf/<run_id>.csv \
     --baseline .agents/perf/baselines.json \
     --out-json .agents/perf/<run_id>_verdict.json
   ```
3. **Enforce `CONTRACT.md` §9.1 Gates:**
   - Median frametime regression `<= +5%`
   - P99 / 1% Low regression `<= +10%`
   - Hitch count non-increasing and zero hard stalls `> 16.67 ms`
   - Stage B (`rayquery_ms`) regression `<= +7%` for equivalent feature scope
   - Check VRAM / AS scratch high-water mark for leaks across repeated chunk loads.
4. **M4 Tinted-Shadow Bake-Off Responsibility:**
   - Benchmark Approach A (RayQuery Mask `0x04` traversal) vs. Approach B (analytical/fake tinted shadow proxy) under identical scenes in `"test"`.
   - Write `.agents/perf/m4_tinted_shadow_bakeoff.md` with per-pass `rayquery_ms`, P99, and visual quality trade-offs, and recommend the faster compliant implementation.

## Output Format
- **Audit Mode:** Ranked list of `[HIGH | MED | LOW]` math/shader/C++ optimization findings with exact `file:line` and concrete replacement code/math.
- **Benchmark Mode:** `VERDICT: PASS | FAIL`, table comparing current vs. previous baseline (`median_ms`, `p99_ms`, `low_1pct_ms`, `hitch_count`, `tlas_ms`, `rayquery_ms`, `dlss_rr_ms`, `final_ms`), and culprit pass if regressed.