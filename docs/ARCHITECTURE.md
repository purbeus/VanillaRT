# VibrantPT / DitherTracer Architecture (`docs/ARCHITECTURE.md`)

**VibrantPT** is a standalone native DXR 1.1 (`cs_6_5` inline `RayQuery`) + 2-bounce SHaRC GI + ReSTIR DI + NVIDIA Streamline DLSS Ray Reconstruction (`sl::kFeatureDLSS_RR`) path-tracing engine running directly inside retail **Minecraft Bedrock `1.26.7003.0`** (PE key `6AFF85C6_149C6000`) on branch `feat/renderdragon-native` with **zero LeviLamina and zero Arke dependencies**.

**DitherTracer** is architected as a separate, built-in **drop-in Style Pack** (`packs/dithertracer/`) on top of VibrantPT Core, proving the public Style Pack SDK so creators can author and drop in custom stylized packs.

---

## 1. Verified RenderDragon 1.26.7003.0 Frame Pipeline (w57 Baseline)
- **G-Buffer Layout (`RenderChunkPrepass` DXIL Verified):**
  - `gbuf0Uint16` (`R16G16B16A16_UINT`): `.x` lo=Native Emissive, hi=LinearRoughness; `.yz`=RGBM voxel blocklight (1/6 scale); `.w` lo=skylight, bits 9..11=quantized cardinal normal.
  - `gbuf1Unorm8` (`R8G8B8A8_UNORM`): `.rgb`=albedo * COLOR0 (biome tint x baked Smooth Lighting AO); `.a`=dual metalness (>0.5) / subsurface (<0.5).
  - `gbuf2Fp16` (`R16G16B16A16_FLOAT`): `.xy`=octahedral world normal; `.zw`=screen-space motion vectors.
- **5-Point `ExecuteCommandLists` Splice:**
  1. `listA1` (after opaque prepass): Copy opaque depth + `RenderDragonUnpackPass` (256^3 toroidal voxel-ID volume, native-MERS 5-tier model, rail ground tagging).
  2. `listA2` (after translucent prepass): `CSActorSkin` + dynamic entity BLAS (w60) -> chunk BLAS/TLAS -> Translucent unpack -> Stage B0 (Morton sort, Light Tree, Light Grid) -> B1-B3 (SHaRC) -> B4v (Volumetrics) -> B4a (ReSTIR DI) -> B4b (GI + Spec) -> Stage C (DLSS-RR) -> Stage C2 (`CSTranslucent` water).
  3. `listCPre` (before forward PBR): HDR blit into `deferredHdr` so campfire smoke, particles, Nether portals, rails, and hand composite cleanly.
  4. `listC` (after forward PBR): `CSGlassComposite` + `CSBloomPrefilter` + `CSFinalPost` (Khronos PBR-Neutral tonemapper, unified rail relighter, 3D-shaded hand auto-exposure, F1 parity).
  5. `listB` (before HUD): Copy LDR output into `preHudLdr`.
- **Lifecycle Guards:** Delayed MRT resize GPU flush/reset (`EnsureRdSpliceResources`), menu-exit watchdog (`mFramesSinceCamPush > 15`), and 89 skipped actor shadow-cascade draws/frame.

---

## 2. Target Modular Codebase Layout (w58a -> Release 1.0)
- `mod/src/hook/D3D12Hook.{h,cpp}`: COM/MinHook detours, `g_InternalCallDepth`, sharded lock-free/read-mostly per-command-list state table, resize/menu resource-map purge.
- `mod/src/hook/RenderDragonSplice.{h,cpp}`: 5-point splice orchestration, `EnsureRdSpliceResources`, triple-buffered immutable `FrameSnapshot` latch.
- `mod/src/hook/RenderDragonFrontend.{h,cpp}`: PSO hash/digest pass classifier, MRT lock, unique-digest `ExactSkip`, `g_HandForwardCmdList` latch.
- `mod/src/core/FrameTelemetry.{h,cpp}`: 24-query full-splice GPU timestamp ring across `listA1`/`listA2`/`listC`/`listB`, CPU QPC timers, DXGI VRAM, DXR counters, rolling F8 graph history, CSV export.
- `mod/src/core/AsyncLogger.{h,cpp}`: Bounded background log writer for calibration/hitch/bench logs; VEH crash log stays strictly synchronous.
- `mod/src/dxr/ActorGeometryCapture.{h,cpp}` + `mod/shaders/actor_skin.hlsl`: GPU capture & skinning of `ActorPrepass` (`CMD[17..18]`) into per-frame `PREFER_FAST_BUILD` dynamic BLAS.
- `mod/src/style/StylePackManager.{h,cpp}` + `packs/dithertracer/`: Drop-in Style Pack discovery, JSON/LUT overrides, hot-swappable `cs_6_5` shader hooks (`sdk/vibrantpt_style_sdk.hlsli`).
- `mod/src/standalone/`: `StandaloneEntry.cpp`, `BedrockOffsets.*` (Tier 1 JSON + Tier 2 automatic runtime AOB/`.pdata` + `offsets_cache.json`), `StandaloneWorldAdapter.cpp`, `StandaloneChunkStreamer.cpp`.
- `tools/`: `check_abi.py` (pre-build ABI guard), `plot_bench.py` (CSV chart generator), `port_bedrock_offsets.py`, `vanillart-inject.cpp`, and compact Win32 `VibrantPT-Launcher.exe`.
- `build/generated/dxil/`: Gitignored xmake-compiled `*DXIL.h` headers with `.hlsli` dependency tracking.
- `legacy/`: Archived Arke/LeviLamina `1.26.60.05` target (`vanillart-mod`, gated behind `--with-legacy=y`).
