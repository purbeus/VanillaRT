# VibrantPT / DitherTracer — Orchestrator Handoff (`w58+`)

> **Date:** 2026-12-13 | **Last Verified Build:** `w57` on `feat/renderdragon-native`
> **Target Host:** Retail Minecraft Bedrock `1.26.7003.0` (`TimeDateStamp=0x6AFF85C6`, `SizeOfImage=0x149C6000`)

## 1. Verified Working State (Post-`w57`)
- **Zero-LeviLamina Standalone Runtime:** `vanillart-standalone.dll` + `vanillart-inject.exe` launched silently via Desktop `Launch VibrantPT.lnk` -> `Launch-VibrantPT.vbs`; logs isolated on NVMe at `build\standalone\logs\`.
- **Fullscreen <-> Windowed Resize (`w57` FIXED):** `EnsureRdSpliceResources` flushes GPU idle and resets DLSS-RR (`FreeViewportResources`), `FinalPostPass` sized targets, and `ResourceStateTracker` scaled G-buffers when Bedrock resizes its deferred MRT 1-2 frames after `ResizeBuffers`.
- **Forward Rails (`w57` FIXED):** `gbuffer_rd_unpack.hlsl` tags opaque terrain/hopper pixels beneath rail voxels (`29u`) with `col3.a = 0.25`; `final_post.hlsl` runs a unified day/night/indoor/outdoor 8-tap peak-normalized 5-tap DXR irradiance relighter (zero indoor flicker, no yellow outdoor cast, shaded at night, visible under F1).
- **F1 Parity & Hand (`w54`-`w57` FIXED):** Order-independent `g_HandForwardCmdList` latch + per-frame `handDepth` clear preserves campfire smoke, particles, portals, and rails under F1 while keeping the 3D-shaded hand (9-tap self-referenced auto-exposure) intact in normal play.
- **Vibrant Visuals Sheen Removed (`w56` FIXED):** Clean Khronos PBR-Neutral tonemapper (`ToneMapAgX` replacement, `sc=0.68`, `dSat=0.16`, `pow 1.08`) eliminated AgX `agxInset` chalky desaturation globally; Purkinje Shift strictly gated to scotopic night/caves.
- **Native-MERS + 5-Tier Physical Materials (`w56` FIXED):** Replaced ~140 lines of per-block RGB heuristics with native `gbuf0Uint16.x` MERS emissive/roughness + `gbuf1Unorm8.a` metalness/subsurface + 5 physical tiers. Brewing stands (`26u` checked before `subsurface`), froglights (`17.5` brightness, `4.4` solid self-emit cap), and Nether portals (flicker-free purple pass-through) are all verified clean.
- **Low-CPU Frame Pipeline (`w56` FIXED):** `ShadowMap` classified & skipped BEFORE `ActorPrepass` (cuts all 89 wasted actor shadow-cascade draws/frame); `O(1)` local `+/-7` toroidal voxel-slot ownership table; `kRad = 11` + `1/8`-striped `r <= 10` `SubChunkStorage` pointer-swap sweep + `1.6 ms` steady-state tick budget.

## 2. Exact `RenderChunkPrepass` G-Buffer Layout (Decoded `w56`)
- `SV_TARGET 0` (`gbuf0Uint16`, `R16G16B16A16_UINT`): `.x` lo=Emissive, hi=LinearRoughness; `.yz`=RGBM voxel blocklight; `.w` lo=skylight, bits `9..11`=quantized cardinal normal.
- `SV_TARGET 1` (`gbuf1Unorm8`, `R8G8B8A8_UNORM`): `.rgb`=`tex.rgb * COLOR0.rgb` (biome tint * baked Smooth Lighting vertex AO; no separate AO channel exists); `.a`=dual metalness (`>0.5`) / subsurface (`<0.5`).
- `SV_TARGET 2` (`gbuf2Fp16`, `R16G16B16A16_FLOAT`): `.xy`=octahedral world normal; `.zw`=RenderDragon screen-space MV.
- **Live Frame Dumper:** F8 -> `Dump 1:1 Frame Graph` (`RenderDragonDumper`) -> `build\standalone\logs\vanillart_rd_dump.log`. Key `w56` passes: `CMD[10..14]` `RenderChunkPrepass`, `CMD[15]` `ItemInHandPrepass`, `CMD[17..18]` `ActorPrepass` (31 draws), `CMD[20..21,59..62]` `WaterPrepass`, `CMD[53..55]` `CS:Volumetrics*`, `CMD[73]` `RenderChunkForwardPBR`, `CMD[75,77]` `ItemInHandForwardPBR`.

## 3. Priority Backlog (`w58+`)
1. **[P0] Pixel-Perfect Entity Shadows (GPU `ActorPrepass` Geometry Capture):**
   - Start with a read-only probe disassembling `ActorPrepass.material.bin` VS (`dxc -dumpbin`) + reading `D3D12ArkeHook.cpp` `DrawIndexedInstanced` / IA hooks to design GPU vertex/skinning capture -> per-frame `PREFER_FAST_BUILD` dynamic BLASes (retires CPU AABB shadow boxes & armor-stand hacks for vanilla mobs, players, capes & Actions & Stuff custom models).
2. **[P1] Cutout Cross-Quad Flora Shadows (Grass, Tall Grass, Flowers, Ferns, Crops, Saplings):**
   - Emit lightweight cross-quad cutout shadow geometry (`cutoutVerts` / `RAY_MASK_CUTOUT`) in `StandaloneChunkStreamer.cpp` for thin cross-quad flora currently dropped by `isNonOccludingOrThin` (`voxelClass = 0u`), keeping CPU cost minimal and solid emitters unblocked.
3. **[P1] Texel-Locked Glass Reflections (DitherTracer Mode):**
   - Quantize reflection ray origins and reflected surface shading coordinates in `glass_composite.hlsl` (`CSGlassComposite`) and `composite.hlsl` (`isGlass`) onto the 16x16 world-texel grid when DitherTracer texel-snap is enabled (keep smooth in VibrantPT mode).
4. **[P2] Strip Vanilla Smooth Lighting Vertex AO:**
   - Offline `dumpbin /DISASM` around `RenderChunkBuilder::build` / `BlockTessellator` in `1.26.7003.0` to evaluate a clean CPU toggle/hook that removes baked corner vertex AO from `COLOR0` while keeping biome grass/foliage tint intact.
5. **[P2] CPU/GPU Perf Reclamation & 4K Benchmark:**
   - Audit `CMD[53..55]` (`CS:Volumetrics*`) and `CMD[59..62]` (`1,230` `WaterPrepass` draws), capture 600-frame `vanillart_bench.csv`, update `.agents/perf/baselines.json` (beat `15.19 ms` 4K DLSS-RR Performance).
6. **[P3] Release 1.0 Refactor & Packaging:**
   - Split `D3D12ArkeHook.cpp`, separate VibrantPT vs DitherTracer modules cleanly, archive `legacy/`, harden `tools/port_bedrock_offsets.py`, and build native 1-click `VibrantPT-Launcher.exe`.

## 4. Mandatory Patch Engine Rules
- Always probe first (`docs\audits\<tag>_audit.txt`) — zero unseen anchors.
- Use atomic in-memory `PatchTx` + GZip+Base64 paste-safe PowerShell wrapper (`SKILL.md` / `references/patch_engine.md`).
- Pre-verify HLSL entry points before `dxc.exe`, build all 3 targets, verify `dumpbin` (zero LeviLamina imports on standalone), stage + SHA-256 + `icacls`, push `feat/renderdragon-native`, and include a post-build interactive checklist.
