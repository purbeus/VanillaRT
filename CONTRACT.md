# VanillaRT ABI & Rendering Contract (v4.1 - Option B: RTX Remix + Translucent Split)

Single source of truth across C++ (`mod/src/ContractABI.h`), HLSL (`mod/shaders/contract_abi.hlsli`, `texel_key.hlsli`), and GLSL (`shaderpack/shaders/lib/common.glsl`, `shaders.properties`).

## 0. Chat, Script & ABI Evolution Policy (Mandatory)
- **Formatting:** Always wrap PowerShell scripts and multi-line code blocks in four backticks (
````
). Avoid unescaped pipes where copy-paste can corrupt them, and terminate statements with `;`.
- **ABI Evolution Policy:** Root signatures, constant buffers, render passes, and guide textures are **not frozen**. Modify or expand them freely whenever an optimization improves FPS or visual fidelity—provided `CONTRACT.md`, `ContractABI.h`, `contract_abi.hlsli`, and `common.glsl` are updated in lockstep in the same commit.

## 1. Option B Frame Pipeline (`option-b-rtx-remix`)
1. **Stage A (Arke GLSL G-Buffers):** `colortex1` (linear albedo + 8-bit `matFlags`), `colortex2` (F0 + roughness), `colortex3` (world normal + `a`: `0.0` static/water, `(0.02..0.48]` glass/ice opacity, `>0.5` dynamic entities), `colortex4` (RG16F motion vectors), `depthtex0`. `shadow*` stays disabled (`shadowMapResolution=1`).
2. **Stage B0 (GPU Emitter Sort, Light Tree & 191+63 Concentric Direct-Scatter Grid):** `CSMortonCodes` + `CSBitonicSort` (16,384 keys) -> 14-level `LightTreeNode` hierarchy (`t12`) + 32 MB 32^3x256 `CSBuildTop4Grid` concentric distance-prioritized local grid (`t13`: 191 Primary + 63 Secondary/overflow per 8x8x8 cell across up to 65,536 active emitters, 8 distance-ordered passes).
3. **Stage B1-B3 (Secondary-Only 2-Bounce SHaRC Cache, `g_TexelCache` `u6`):**
   - **B1 `CSVisibility`:** Allocates fixed `lod=2` (4x4/block) world-space radiance cache cells in `g_TexelCache` (`2^21` entries, 64 MB).
   - **B2 `CSTrace`:** 1/4-rate rotating 2x2 screen update (once `age>=2`) with tinted sun/moon shadows, top-4 local emitters, Light Tree tail, and recursive tangent-jittered `lod=2` 2-bounce GI.
   - **B3 `CSResolve`:** Adaptive temporal EMA, dirty-AABB invalidation, sun/time reset, and smoothed `skyVis8`.
4. **Stage B4 (`CSComposite` -> Per-Pixel Path Tracer + Spatiotemporal ReSTIR DI):**
   - Uncorrelated per-pixel direct sun/moon (tinted shadows, 16x16 world-texel-snapped origins on static terrain) + foliage subsurface scattering.
   - **Hybrid Direct Blocklight:** Top-4 deterministic front-facing emitters + 1-ray **Spatiotemporal ReSTIR DI** (`t10`/`u3` `DIReservoir` ping-pong, `g_PrevViewProj` reprojection, `M<=16`, visibility reuse) covering lights 5..126 in the 63+63 cell.
   - 1-bounce uncorrelated cosine-hemisphere GI querying tangent-jittered `lod=2` SHaRC + SHaRC-guided boiling/firefly guard.
   - Per-pixel water, glass (with 4-tap SHaRC indirect fill + 16x16 procedural micro-texel detail until live block atlas UVs are bound), glossy GGX reflections, Bayer sky + 2-layer SSS clouds, and outdoor fog.
   - Writes clean linear HDR `colortex0` (`u0`), `mod_dlss_roughness` (`u1`), `mod_dlss_spec_hit_dist` (`u2`), and `g_CurrReservoirs` (`u3`).
5. **Stage C (`StreamlineManager`):** Evaluates **DLSS Ray Reconstruction (`sl::kFeatureDLSS_RR`, Preset F, `VANILLART_LEGACY_RR=1`)** on the opaque world (`colortex1..4` + `mOpaqueDepthTex`) into native-res `colortex5`.
5b. **Stage C2 (`CSTranslucent`):** Native-res DXR composite reading `colortex6` (`RGBA8` translucent albedo+alpha), `colortex7` (`RGBA8` world normal+tag), `depthtex0` (translucent depth), `mOpaqueDepthTex` (opaque depth), and `colortex5` (real textured DLSS-RR opaque scene) -> composites Revox glass borders/tint, context-aware refracted water, and DXR Fresnel reflections into `colortex5`.
6. **Stage D (`final.fsh`):** Post-DLSS 16x16 world-texel snap (`ENABLE_POST_DLSS_TEXEL_SNAP`), underwater FX, Revox dual-radius Karis bloom, damped 5x5 auto-exposure, shadow toe lift, highlight saturation roll-off, AgX tonemapping, warm/cool split toning, subtle vignette, and 8-bit dither.

## 2. Key Binary Layouts
- **`DIReservoir` (32 B, `t10`/`u3`):** `lightIndex`, `targetPdf`, `weightSum`, `M`, `hitPos[3]`, `rngState` (allocated at internal render resolution `W*H*32B` ping-pong).
- **`TexelCacheEntry` (32 B, `2^21` entries = 64 MB, `u6`):** `keyLo`, `keyHi`, `accumR/G/B`, `sampleCount`, `historyRGB9E5`, `age16_lastFrame16`.
- **`TexelCacheParams` (656 B, `b1`):** Live tuning + dirty AABBs.
- **`EmissiveLight::blockTypeId`:** Bit 31 = solid full-cube flag; bits 24..26 = emitter group (`0..5`).

## Reference Companion Path
- Local Revox shaderpack reference: `C:\Users\kaize\Documents\Projects\Revox` (emissive palette, sky/cloud color balance, overworld saturation).
