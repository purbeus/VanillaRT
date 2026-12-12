# VibrantPT / DitherTracer (VanillaRT) Milestones & Release 1.0 Roadmap

> **Active Branch:** `feat/renderdragon-native` | **Target Host:** Retail Minecraft Bedrock `1.26.7003.0` (`6AFF85C6_149C6000`)
> **Last Completed Wave:** **`w57`** (2026-12-13) — Fullscreen/windowed resize flicker fixed, F1 + day/night/indoor/outdoor rails fixed, PBR-Neutral tonemapper (no Vibrant Visuals sheen), native-MERS + 5-tier material model, 89 actor shadow draws skipped.

---

## Completed Milestones

### Legacy Arke Phase (M1-M4, `1.26.60.05` — COMPLETE)
* **M1-M2:** Zero-flicker DXR 1.1 + DLSS-RR baseline (`7.41 ms` 1080p, `15.19 ms` 4K DLSS-RR Performance), Rethinking Voxels 16x16 texel snapping, `../Revox` 15-tier emissive palette.
* **M3-M4:** Two-layer blocky clouds, sky atmosphere, SHaRC 2-bounce GI, LightGrid + LightTree ReSTIR DI, half-res temporal volumetrics, tinted stained-glass shadows, 16x16 water ripples/caustics, and native HLSL `FinalPostPass`.

### Standalone RenderDragon Port (`w28`-`w57`, `1.26.7003.0` — CORE COMPLETE)
* [x] Zero-LeviLamina, zero-Arke standalone DLL (`vanillart-standalone.dll`) + injector (`vanillart-inject.exe`) + silent Desktop launcher (`Launch VibrantPT.lnk`).
* [x] Passive MRT lock + 5-point `ExecuteCommandLists` splice + F8 `Dump 1:1 Frame Graph` (`RenderDragonDumper`) + NVMe log isolation (`build\standalone\logs\`).
* [x] Live `Biome+0x198` lookup, `SubChunkStorage` pointer-swap detection, `O(1)` `+/-7` toroidal voxel-ID cache (`256^3`), `kRad = 11` far chunk illumination, `1.6 ms` steady CPU budget.
* [x] Fullscreen <-> windowed delayed MRT resize recovery (GPU flush + DLSS-RR/scaled/post reset).
* [x] F1 parity for campfire smoke, particles, glass panes, Nether portals, and rails + 3D-shaded first-person hand auto-exposure.
* [x] Clean Khronos PBR-Neutral tonemapper (removed Vibrant Visuals chalky AgX sheen), native-MERS + 5-tier physical material model (full brewing stand glow, balanced froglights), unified day/night/indoor/outdoor forward rail relighting, and 89 wasted actor shadow-cascade draws skipped per frame.
* [x] Live F8 `Render Type` toggle separating **DitherTracer** (16x16 texel-locked) vs **VibrantPT** (smooth non-texel-locked PT).

---

## Active Roadmap (`w58+` -> Release 1.0)

### Phase A (`w58`-`w59`): Pixel-Perfect Shadows & Universal Texel-Snap Fidelity
* **[P0] Pixel-Perfect Entity Shadows (GPU `ActorPrepass` Geometry Capture):**
  - Replace CPU physics AABB shadow boxes (`SyncDynamicEntitiesStandalone`) with GPU-captured `ActorPrepass` geometry (`CMD[17..18]`, ~31 draws/frame).
  - Disassemble `ActorPrepass.material.bin` VS (`dxc -dumpbin`) to inspect vertex layout + bone/world CBVs, hook `IASetVertexBuffers`/`IASetIndexBuffer`/root CBVs/`DrawIndexedInstanced` during `PsoClass::ActorPrepass` (on `gbuf` MRT only), compute-skin into a dynamic world-space triangle buffer, and build per-frame `PREFER_FAST_BUILD` dynamic BLASes (+ optional hardware entity mask retiring CPU `EntityMotionBox` AABBs).
* **[P1] Cutout Cross-Quad Flora Shadows (Short Grass, Tall Grass, Flowers, Ferns, Crops, Saplings):**
  - `StandaloneChunkStreamer.cpp` currently puts thin cross-quad flora (`isNonOccludingOrThin`) in `voxelClass = 0u` (zero BLAS triangles -> zero shadows).
  - Add lightweight cross-quad cutout shadow geometry (`cutoutVerts` / `RAY_MASK_CUTOUT`) so grass and similar flora cast accurate shadows without blocking solid emitters or spiking CPU usage.
* **[P1] Texel-Locked Glass Reflections (DitherTracer Mode):**
  - `glass_composite.hlsl` (`CSGlassComposite`) currently traces specular reflections from continuous native-res `relPos` without 16x16 world-texel snapping.
  - Quantize glass reflection ray origins and reflected surface lookup coordinates to the 16x16 world-texel grid when DitherTracer texel-snap is enabled (keep smooth in VibrantPT mode).

### Phase B (`w60`): Vanilla Smooth Lighting AO & Remaining RenderDragon Perf
* **[P2] Strip Vanilla Smooth Lighting Vertex AO (Vibrant Visuals Locked Setting):**
  - Bedrock locks Smooth Lighting ON in Vibrant Visuals and premultiplies vertex AO into `COLOR0` in `RenderChunkBuilder` / `BlockTessellator` before `RenderChunkPrepass` runs (no separate AO channel in `gbuf0..2`).
  - Disassemble `1.26.7003.0` `RenderChunkBuilder`/`BlockTessellator` smooth-lighting check offline via `dumpbin /DISASM` to evaluate a clean CPU toggle/hook that strips baked corner vertex AO while preserving biome tint.
* **[P2] Reclaim Remaining Mojang VV Pass Overhead & Lock 4K Benchmark:**
  - Audit `CMD[53..55]` (`CS:Volumetrics*`) and `CMD[59..62]` (`1,230` `WaterPrepass` draws), capture a fresh 600-frame `vanillart_bench.csv` at 4K DLSS-RR Performance, and update `.agents/perf/baselines.json` (target: surpass Legacy Arke `15.19 ms`).

### Phase C (`w61+`): Release 1.0 Architecture & Packaging
* **[P3] Clean Module Split & Archival:** Split monolithic `D3D12ArkeHook.cpp` (`~4,600` lines), formalize `VibrantPT` core vs `DitherTracer` stylization modules, and archive legacy Arke/LeviLamina files under `legacy/`.
* **[P3] Update-Resilient Offsets & 1-Click Launcher:** Harden relocation-masked AOB signatures + `tools/port_bedrock_offsets.py` for future Bedrock Game Drops and ship native `VibrantPT-Launcher.exe`.
