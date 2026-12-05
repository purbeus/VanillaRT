# VanillaRT ABI & Rendering Contract (v3.0 — Monolithic Workflow)

Single source of truth across C++ (`mod/src/ContractABI.h`), HLSL (`mod/shaders/contract_abi.hlsli`, `texel_key.hlsli`), and GLSL (`shaderpack/shaders/lib/common.glsl`, `shaders.properties`).

## 0. Chat & Script Formatting Rule (Mandatory)
- **Always wrap PowerShell scripts and multi-line code blocks in four backticks (````).**
- Never embed raw triple or quadruple backticks inside PowerShell here-strings; construct backticks via `[string][char]96`.
- Keep pasted PowerShell blocks short and terminate statements with `;` so Windows Terminal paste cannot merge adjacent lines.

## 1. Frame Pipeline
1. **Stage A (Arke GLSL G-Buffers):** `colortex1` (linear albedo + 8-bit `matFlags`), `colortex2` (F0 + roughness), `colortex3` (world normal + `a`: `0.0` static/water, `(0.02..0.48]` glass/ice opacity, `>0.5` dynamic entities), `colortex4` (RG16F motion vectors), `depthtex0`. `shadow*` stays disabled (`shadowMapResolution=1`).
2. **Stage B0 (GPU Emitter Sort, Light Tree & Top-8 Grid):** `CSMortonCodes` + `CSBitonicSort` (16,384 keys) -> 14-level `LightTreeNode` hierarchy + 32^3x8 `CSBuildTop4Grid` local Top-8 table (`t13`).
3. **Stage B1-B4 (World-Space Texel Irradiance Cache):**
   - **B1 `CSVisibility`:** World-locked 16x16 texel hash + projected-footprint LOD (`mod_texel_slot` `R32_UINT`) + cross-LOD (`lod+/-1`) history seeding + stale eviction (`120` frames).
   - **B2 `CSTrace`:** Tinted sun/moon & emitter shadows (`RAY_MASK_WATER`), up to 8 deterministic shadowed Top-8 local lights (near & `LOD>=1` up to 120 blocks) + 4-cand (near) / 8-cand (far `LOD>=1`) unbiased Light Tree tail, recursive matched-LOD multi-bounce GI, and `skyHits` tracking.
   - **B3 `CSResolve`:** Adaptive temporal EMA (`ageMax=64`, `alphaMin<=0.04`), low-sample spike guard, dirty-AABB invalidation, sun-direction/luminance/elevation-flip reset, and smoothed `skyVis8` in bits `8..15` of `age16_lastFrame16`.
   - **B4 `CSComposite`:** Bidirectional isolated-hole/firefly-guarded coplanar world-texel bilateral filter (12-tap near / 16-tap `LOD>=1`), clean un-stippled HDR into DLSS-SR, Fresnel + refracted/transmitted `g_TexelCache` water & glass with emissive passthrough, world cache probe for hand/entities, Bayer-dithered stepped sky + procedural square sun/moon/stars + 2-layer SSS clouds, and outdoor-only fog.
4. **Stage C (`StreamlineManager`):** Evaluates `sl::kFeatureDLSS` (DLSS-SR AA/upscaling, `VANILLART_LEGACY_RR=0`) when enabled, or copies `colortex0 -> colortex5` when off.
5. **Stage D (`final.fsh`):** Underwater screen effects (`isEyeInWater`), Karis bloom, exposure, AgX tonemapping, saturation, and 8-bit dither.

## 2. Key Binary Layouts
- **`TexelCacheEntry` (32 B, 2^21 entries = 64 MB, `u6`):** `keyLo`, `keyHi`, `accumR/G/B`, `sampleCount` (`[0..15]=count`, `[16..31]=skyHits`), `historyRGB9E5`, `age16_lastFrame16` (`[0..7]=age`, `[8..15]=skyVis8`, `[16..31]=lastFrame`).
- **`TexelCacheParams` (656 B, `b1`):** `tableMask`, `maxProbes`, `ageMax`, `evictFrames`, `alphaMin`, `lodFootprintPx`, `bayerLevels`, `shadowSoftness`, `flags` (bits 0..7: LOD, Bayer, SunChanged, ForceReset, DistFog, GroundFog, TintedShadows, SteppedSky), `srMode`, `dirtyAabbCount`, `_pad0`, `blocklightTint[4]`, `blocklightGroupScale[8]`, `skyCloudParams[4]`, `fogParams[4]`, `materialParams[4]`, `dirtyAabbs[32][4]`.
- **`EmissiveLight::blockTypeId`:** Bit 31 = solid full-cube emitter flag; bits 24..26 = group (`0=Torch/Lantern, 1=Sea/Glowstone, 2=Soul, 3=Lava/Magma, 4=Redstone, 5=Firefly/Subtle`).

## 3. Architectural Option B: RTX Remix-Style Re-Architecture (Deferred for Post-Eval)
- **Trigger to Adopt:** Evaluate only if distant `LOD>=1` noise or camera-pan stability after the ~0.3-0.5 ms cross-LOD seeding + bidirectional coplanar filter still falls short of quality gates.
- **Lighting Sampling:** Replace primary-wall spatial hash LOD shading with flat distance-culled emitters + screen-space spatiotemporal **RTXDI** reservoirs (eliminating discrete spatial light-LOD transitions).
- **Secondary Cache Only:** Retain `g_TexelCache` (SHaRC-style) strictly for secondary GI bounce, water, glass, and reflection hit lookups.
- **Demodulated Per-Pixel Denoising:** Fire uncorrelated per-pixel primary rays -> demodulate albedo -> run Direct Light Boiling Filter + outlier Post Filter -> denoise uniformly across all distances via **NVIDIA NRD (`ReLAX`/`ReBLUR`, ~1.4-2.4 ms internal)** or **DLSS-RR (`sl::kFeatureDLSS_RR` Preset F, ~4.5-5.5 ms, +3.5-4.0 ms over DLSS-SR)** -> optionally apply post-denoise 16x16 world-texel snapping and albedo remodulation in `final.fsh`.