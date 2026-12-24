# VibrantPT - Master Execution Plan (w58 -> Release 1.0)

**Date:** 2026-12-13 | **Repo:** `C:\Users\kaize\Documents\Projects\VibrantPT` | **Branch:** `feat/renderdragon-native`
**Target Host:** Retail Minecraft Bedrock `1.26.7003.0` (PE key `6AFF85C6_149C6000`), zero legacy-loader / zero RenderDragon dependencies.
**Product Architecture:** **VibrantPT** is the standalone native DXR 1.1 path-tracing engine. **DitherTracer** is a separate, built-in **drop-in Style Pack** (`packs/dithertracer/`), establishing the public VibrantPT Style Pack ecosystem.

---

## 1. Locked Architectural Decisions (Blocks 1-4)
### Block 1 - Phase A Rendering & Raycast Contracts
- **Goal:** Maximize real raycast participation across all entities, custom models, and materials.
- **[P0] GPU `ActorPrepass` Entity Shadows:** New `ActorGeometryCapture.{h,cpp}` + `actor_skin.hlsl` (`CSActorSkin`) handling both Instanced (`TEXCOORD7/6/5` + `Bones[8]`) and Non-Instanced (`u_model[0]` + `Bones[8]`) variants from 1,504-byte `VertexUniforms` CB0. Persistent GPU triangle ring (256 draws / 65,536 tris) -> single per-frame `PREFER_FAST_BUILD` dynamic BLAS (`RAY_MASK_ENTITY`, `TRIANGLE_CULL_DISABLE`). Entity self-shadowing re-enabled behind live F8 toggle (default ON, raised normal bias). Keep 1st-person player shadow only if 1:1 parity with real geometry/RenderDragon is achievable; otherwise drop synthetic CPU box cleanly.
- **[P1] Cutout Cross-Quad Flora Shadows:** Add `voxelClass = 6u` in `StandaloneChunkStreamer.cpp` emitting O(1) diagonal cross-quads to `cutoutVerts` (`RAY_MASK_CUTOUT`) with 3 procedural silhouette classes in `ray_helpers.hlsli` (`uv.x` 2..3 grass/ferns, 4..5 flowers/stems, 6..7 crops/saplings/reeds) and a 26 m meadow `Proceed()` cutoff.
- **[P1] Texel-Locked Glass Reflections & Fresnel (DitherTracer Pack):** When DitherTracer texel-snap is active, quantize glass reflection origin, snapped view vector `V_refl`, reflection ray `R_refl`, reflected hit shading, AND Fresnel (`ndotv`) onto the 16x16 world-texel grid across `glass_composite.hlsl`, `translucent_composite.hlsl`, and `composite.hlsl`. Keep smooth/continuous in pure VibrantPT.

### Block 2 - Strangler-Fig Refactor & Build Hygiene (Pulled Forward to w58a)
- Gate `VibrantPT` behind `--with-legacy=y` in `mod/xmake.lua`.
- Compile HLSL `cs_6_5` shaders via xmake into gitignored `build/generated/dxil/` with `.hlsli` dependency tracking; untrack committed `*DXIL.h` files.
- Add `tools/check_abi.py` pre-build ABI symmetry guard.
- Split `D3D12Runtime.cpp` (~4,591 lines) ahead of `ActorPrepass` into `D3D12Hook`, `RenderDragonSplice`, `FrameTelemetry`, and `AsyncLogger`.

### Block 3 - Cross-Thread Ownership, Maximum Telemetry & Async Logging
- Triple-buffered immutable `FrameSnapshot` latched once at splice entry.
- Sharded / read-mostly per-command-list state table replacing global `mMutex` inside hot recording hooks.
- Hard purge of tracked D3D12 resource/RTV/DSV maps on `ResizeBuffers` and menu-exit watchdog.
- 24-query full-splice GPU timestamp ring covering `listA1`, `listA2` (preserving B0..B4b/DLSS/C2 + adding `actor_skin_ms`), `listC` (`glass_ms`, `post_ms`), `listB` (`prehud_ms`), derived `mojang_pre_ms` / `mojang_fwd_ms` / `present_wait_ms`, CPU QPC timers, VRAM, DXR counts, live F8 ImGui rolling graphs + stacked bar, and offline `tools/plot_bench.py`.
- Async background log writer for calibration/hitch/bench logs; synchronous VEH crash log.

### Block 4 - Drop-In Style Packs, Automatic AOB & Compact Launcher
- Extract DitherTracer completely into `packs/dithertracer/` via `StylePackManager` (Tier 1 JSON/LUT packs + Tier 2 `cs_6_5` shader-hook packs against `sdk/vibrantpt_style_sdk.hlsli`).
- Tier 2 automatic live relocation-masked AOB + `.pdata` fallback writing `offsets_cache.json` on unseen Bedrock PE keys + safe CFG-free degradation.
- Compact native Win32 `VibrantPT-Launcher.exe` (pack picker, PE/offset status, automatic ACL fix, logs/packs buttons, 1-click launch + `--silent`).

---

## 2. Sequenced Wave Roadmap (w58a -> Release 1.0)
| Wave | Phase | Scope | Exit Gate |
| :--- | :--- | :--- | :--- |
| **w58a** | Foundation | Gate `VibrantPT`, xmake DXIL rule -> `build/generated/dxil/`, `tools/check_abi.py`, split `D3D12Runtime.cpp`, `FrameSnapshot`, sharded cmd-list map, `AsyncLogger`, 24-query telemetry + F8 graphs + `tools/plot_bench.py` + w59/w60 prefetch | Zero regressions vs w57; `post_ms > 0` & `mojang_fwd_ms` live; zero legacy-loader imports |
| **w59** | Phase A1 [P1] | 3-class cutout cross-quad flora shadows (26 m cutoff) + `dithertracer.hlsli` + 16x16 snapped glass reflections & Fresnel | Crisp flora shadows, no CPU/meadow spike; 16x16 glass+Fresnel in DitherTracer, smooth in VibrantPT |
| **w60** | Phase A2 [P0] | `ActorGeometryCapture` + `CSActorSkin` + per-frame `PREFER_FAST_BUILD` entity BLAS + F8 Entity Self-Shadow toggle (default ON) | Pixel-perfect shadows on mobs, players, capes, Actions & Stuff models; `actor_skin_ms` verified |
| **w61** | Phase B1 Ecosystem | `StylePackManager`, `sdk/vibrantpt_style_sdk.hlsli`, extract DitherTracer to `packs/dithertracer/`, sample custom pack | Live F8 pack switching between Pure VibrantPT, DitherTracer, and custom drop-in pack |
| **w62** | Phase B2 [P2] | Strip VV-locked Smooth Lighting vertex AO (`BlockTessellator` disasm) + reclaim `CS:Volumetrics*`/`WaterPrepass` + 600-frame 4K benchmark + charts | Clean unbaked corners; 4K DLSS-RR Perf median beats Legacy RenderDragon 15.19 ms |
| **w63** | Phase C Release 1.0 | Tier 2 automatic runtime AOB + `offsets_cache.json`, harden `port_bedrock_offsets.py`, archive `legacy/`, docs rewrite, compact `VibrantPT-Launcher.exe` | Zero-friction 1-click launch, drop-in pack picker, Release 1.0 sign-off |
