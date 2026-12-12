# VibrantPT / DitherTracer (VanillaRT) Architecture & Handoff Guide

> **Current State (2026-12-13 — Post-`w57` Verified Live):** Standalone native DXR 1.1 path-tracing engine running directly inside retail **Minecraft Bedrock `1.26.7003.0`** (PE key `6AFF85C6_149C6000`) on branch `feat/renderdragon-native` with **zero LeviLamina and zero Arke dependencies**.
> **Next Active Wave:** **`w58`** — Pixel-Perfect GPU `ActorPrepass` Entity Shadows, Cutout Cross-Quad Flora Shadows (Grass/Flowers/Ferns/Crops/Saplings), Texel-Locked Glass Reflections (DitherTracer mode), Smooth Lighting AO Investigation, and Release 1.0 Cleanup.

---

## 1. System Architecture & Product Split

1. **VibrantPT Core (Pure Physically Based Path Tracing):**
   - Native DXR 1.1 (`cs_6_5` `RayQuery`), 2-bounce SHaRC world-space irradiance cache, LightGrid + LightTree ReSTIR DI, half-res temporal volumetric sun/blocklight mist, neutral dielectric water/glass optics, NVIDIA Streamline DLSS Ray Reconstruction (`sl::kFeatureDLSS_RR`), native-MERS + 5-tier material decoding, and Khronos PBR-Neutral tonemapping (eliminating Mojang Vibrant Visuals' chalky AgX inset sheen).
2. **DitherTracer Layer (Pluggable Retro Pixel-Art Stylization):**
   - Live F8 `Render Type` dropdown (`0 = DitherTracer`, `1 = VibrantPT`).
   - DitherTracer enables 16x16 world-locked texel snapping, native-resolution extruded 16x16 bevel normals + crevice darkening, Stage-D Bayer lighting crush, pixelated firefly orbs, pixelated sun/moon/halo, and blocky two-layer clouds.
   - VibrantPT disables texel snapping, bevels, Bayer crush, and pixelated halo/water quantization for smooth non-texel-locked path tracing.

---

## 2. Standalone RenderDragon 1.26.7003.0 Pipeline (5-Point `ExecuteCommandLists` Splice)

```text
Mojang Stage A: RenderChunkPrepass + ActorPrepass + ParticlePrepass + WaterPrepass
  -> Writes MRT: gbuf0Uint16 (R16G16B16A16_UINT), gbuf1Unorm8 (R8G8B8A8_UNORM),
                 gbuf2Fp16 (R16G16B16A16_FLOAT), opaqueDepth, translucentDepth
  -> ShadowMap (NumRenderTargets==0, D16/R16) skipped BEFORE ActorPrepass (cuts 89 actor shadow draws/frame)
  -> ExactSkip strips vanilla clouds, sun/moon, stars, bloom mips, deferred surface radiance & water
  ▼
[Splice 1] listA1 (after opaqueIdx):
  -> RenderDragonUnpackPass (gbuffer_rd_unpack.hlsl CSMain):
     Decodes Mojang MRT + 256^3 toroidal voxel-ID volume (strict +/-7 local window, O(1) slot-owner table)
     Native-MERS + 5-tier physical model + col3.a=0.25 rail-underneath mask + col3.a=0.75 EntityMotionBox mask
     Copies opaqueDepth -> mRdOpaqueDepthCopy
  ▼
[Splice 2] listA2 (after transIdx):
  -> PreDXR: BLAS builds + TLAS build + LightGrid/LightTree build
  -> Translucent unpack (gbuffer_rd_translucent_unpack.hlsl -> mRdC6 / mRdC7)
  -> Stage B0-B4b: SHaRC trace, volumetrics, indirect specular, composite.hlsl (CSComposite)
  -> Stage C: NVIDIA Streamline DLSS-RR -> mHdrTarget (RGBA16F)
  -> Stage C2: CSTranslucent (water refraction/reflection/caustics/foam)
  ▼
[Splice 3] listCPre (before fwdBegIdx = ssrCompIdx + 1):
  -> BlitHdrToRenderTarget: mHdrTarget -> Mojang deferredHdr (R11G11B10F)
  ▼
Mojang Forward Pass (CMD[73..77]):
  -> RenderChunkForwardPBR (rails, Nether portals), ParticleForwardPBR (campfire smoke, fireflies),
     ItemInHandForwardPBR (held items & hand -> handDepth)
  -> Order-independent g_HandForwardCmdList latch keeps hand in normal mode AND rails/smoke/portals under F1
  ▼
[Splice 4] listC (after fwdEndIdx):
  -> CSGlassComposite (glass_composite.hlsl) on native resolution
  -> FinalPostPass (CSBloomPrefilter/Down/Up + CSFinalPost in final_post.hlsl):
     - Self-referenced 9-tap hand auto-exposure (3D shading day/night/indoors)
     - Unified col3.a=0.25 rail relighting (8-tap peak-normalized albedo * 5-tap DXR irradiance)
     - Purple-chroma Nether portal pass-through (zero movement flicker)
     - DitherTracer 16x16 texel snap + bevels + Stage-D Bayer crush
     - Scotopic-only night Purkinje shift + Khronos PBR-Neutral tonemapper -> mRdOutputLdr
  ▼
[Splice 5] listB (after preHudIdx):
  -> Copies mRdOutputLdr -> Mojang preHudLdr before Bedrock native HUD/UI draws onto swapchain
```

### Verified `RenderChunkPrepass` G-Buffer Bit Layout (`1.26.7003.0` DXBC/DXIL Disassembly)
- **`SV_TARGET 0` (`gbuf0Uint16`, `R16G16B16A16_UINT`):** `.x` lo=Native Emissive (`0..255`), hi=LinearRoughness (`0..255`); `.yz`=RGBM voxel blocklight (`1/6` scale); `.w` lo=skylight (`0..255`), bits `9..11`=quantized cardinal normal.
- **`SV_TARGET 1` (`gbuf1Unorm8`, `R8G8B8A8_UNORM`):** `.rgb`=`tex.rgb * COLOR0.rgb` (biome tint x baked Smooth Lighting vertex AO; no separate AO channel exists in `gbuf0..2`); `.a`=dual metalness (`>0.5`) / subsurface (`<0.5`).
- **`SV_TARGET 2` (`gbuf2Fp16`, `R16G16B16A16_FLOAT`):** `.xy`=octahedral world normal; `.zw`=RenderDragon screen-space motion vectors.

---

## 3. Build, Verify, Stage & Push Gate (Mandatory Every Wave)
1. Audit/probe first (`docs\audits\<tag>_audit.txt`) — zero unseen anchors.
2. Apply edits via atomic in-memory `PatchTx` delivered in a GZip+Base64 paste-safe PowerShell wrapper.
3. Pre-verify HLSL entry points (`CSMain`, `CSComposite`, `CSGlassComposite`, `CSBloomPrefilter`, `CSFinalPost`) and compile via `C:\VulkanSDK\1.4.363.0\Bin\dxc.exe -T cs_6_5 -E <Entry> -WX -O3`.
4. Build all 3 targets: `xmake build -P mod -v vanillart-standalone vanillart-inject vanillart-mod`.
5. Verify `dumpbin /DEPENDENTS` (zero LeviLamina imports on `vanillart-standalone.dll`) and `dumpbin /EXPORTS` (`ll_mod_load`, `ll_memory_operator_overrided` intact on `vanillart-mod.dll`).
6. Stage `.dll`, `.pdb`, `vanillart-inject.exe` to `build\standalone\` with SHA-256 parity and AppContainer ACLs (`RX` on `build\standalone`, `M` on `build\standalone\logs`).
7. Commit source changes only (exclude `docs/audits`, block binaries/logs) and push `feat/renderdragon-native`.
