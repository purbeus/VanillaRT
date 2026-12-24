# VibrantPT vs. Minecraft Vibrant Visuals — Feature Parity & Roadmap (`VIBRANT_VISUALS_PARITY.md`)

**Status Legend:**
- `SURPASSED` — Path-traced / DXR 1.1 hardware implementation exceeds Vibrant Visuals' raster/shadow-map equivalent.
- `IMPLEMENTED` — Full feature parity active in current build (`WO-016`).
- `PARTIAL` — Core mechanism exists, needs expansion or keyframing/tuning.
- `MISSING` — Not yet implemented; planned with target GPU budget below.

**Target Budgets:**
- **Reference (4K DLSS Performance, `1920×1080` internal -> `3840×2160`):** `present_ms <= 16.5 ms` (`>= 60 FPS`).
- **Target (RTX 3050 Laptop 4 GB, 1080p DLSS Performance, `960×540` internal -> `1920×1080`):** `present_ms <= 16.5 ms` (`>= 60 FPS`, `< 3.5 GB` VRAM).

---

## 1. Features Where VibrantPT Already Matches or Surpasses Vibrant Visuals

| Feature | Status | VibrantPT Implementation |
| --- | --- | --- |
| **Sun / Moon Shadows** | `SURPASSED` | DXR 1.1 hardware `RayQuery` shadows (`TraceShadowVisibility` / `TraceTintedShadowVisibility`) + 16×16 procedural leaf/foliage cutouts & screen-space horizon blend (`112–148 m`), zero shadow-map cascade acne or shimmer. |
| **Stained-Glass & Water Tinted Shadows** | `SURPASSED` | Two-query sequential tinted shadow traversal (`DecodeTransmissiveTint`) casting colored light through stained glass and aqua sun transmission through water. |
| **Global Illumination (Color Bleed)** | `SURPASSED` | 2-bounce world-space SHaRC texel cache (`g_TexelCache`, 32 MB, 64-material bounce) + full-res `<= 22 m` / 2×2 shared `> 22 m` 1-bounce diffuse GI (`CSIndirectAndSpec`). |
| **Local Emissive Lighting (Torches, Lanterns, Lava, Sculk)** | `SURPASSED` | GPU 191+63 concentric 32³ Light Grid + depth-14 Light Tree + pixel-evaluated `bestId` + `nearId` + unbiased 2-sample ReSTIR DI (`CSComposite`). |
| **Glossy Reflections** | `SURPASSED` | GGX VNDF ray-traced hardware reflections (`TraceClosestHit` / `TraceClosestHitOpaque`) up to `40–72 m` (terrain) and `56–96 m` (water). |
| **16×16 World-Texel-Snap Identity** | `IMPLEMENTED` | World-locked 16×16 texel snapping across direct lighting, GI, water ripples, unified wave caustics, and post-DLSS normal relief (`CSFinalPost`). |
| **Unified Wave-Driven Water Caustics & Snell's Window** | `IMPLEMENTED` | Unit-amplitude 16×16 `EvalWaterWaveHeight16` Laplacian caustics (`0` extra rays) + underwater Snell's window & downward TIR seafloor reflections (`CSTranslucent`). |
| **Dual-Layer Blocky Clouds** | `IMPLEMENTED` | Ray-marched dual-deck 3D blocky clouds with Henyey-Greenstein SSS, world-locked fixed-scale cumulus + stratus density blending (`sky.hlsli`). |
| **Weather & Rain Wetness** | `IMPLEMENTED` | Dynamic rain puddle/wetness roughness boost on sky-exposed surfaces + translucent `colortex6`-only rain streaks (`gbuffers_weather.fsh`) preserving water underneath. |
| **Dynamic `F8` Biome Archetype Editor** | `SURPASSED` | Live in-game `Biomes` tab (`BiomeArchetypeStore`, `vibrantpt_biomes.json`) with 19 archetypes, Add/Delete/Assign-Current-Biome, 5 cloud noise presets, and `Export C++ Defaults`. |
| **AI Ray Reconstruction & Upscaling** | `SURPASSED` | NVIDIA Streamline DLSS-RR (`nvngx_dlssd.dll 310.9.16.0`) with configurable Presets D/E/F and `EntityMotionBox` dynamic actor motion vectors. |

---

## 2. Vibrant Visuals Features Still Missing or Partial (Implementation Plan)

| Feature | Status | Path-Traced Implementation Plan | Est. GPU Cost (4K Perf / 1080p Perf) |
| --- | --- | --- | --- |
| **End Light Flash** | `IMPLEMENTED` | Periodic directional dimensional flash exclusive to The End (`dimId == 2u`, 14–28 s interval + manual `F8` trigger): CPU 2.4 s asymmetric envelope in `StandaloneEntry.cpp` drives `TexelCacheParams::endFlashDirAndIntensity` / `endFlashColorAndPhase`; `sky.hlsli` renders radial End rift burst & `CSComposite` casts real DXR shadows. |
| **Cloud Shadows on Terrain & Water** | `OMITTED (Design Choice)` | Intentionally removed in w23 per visual direction; analytical cloud shadows disabled across terrain and water. | — |
| **Time-of-Day Keyframed Lighting, Sky & Fog Curves** | `IMPLEMENTED` | 4-phase Dawn / Noon / Dusk / Midnight `BiomeTodKeyframe` curves in `BiomeAtmosphereProfile` + `ShippingDefaults.inl`, smoothly interpolated on CPU in `PushEnvironmentToRuntime`. |
| **Expanded MERS-Style Subsurface Scattering** | `SURPASSED` | `isFoliage` rim SSS + `0`-extra-ray `CSComposite` SSS on dynamic entities, snow/ice, and warm wax/honey/coral blocks (`mersSssStrength`). |
| **Underwater Volumetric Light Shafts** | `IMPLEMENTED` | 4-step jittered HG (`g = 0.68`) sun-shaft ray march in `CSVolumetrics` when `EYE_IN_WATER` is set, modulated by `EvalCausticWebScalar16` and DXR shadow visibility. |
| **Emissive Core Desaturation Slider** | `IMPLEMENTED` | `emissiveCoreDesat` (`0.0..1.0`) in `SettingsStore` / `TexelCacheParams` + `EvalEmissiveSurfaceRadiance`. |
| **Biome-Aware Ambient & Sky Irradiance Controls** | `IMPLEMENTED` | Per-biome `ambientTint` & `ambientFloor` in `BiomeAtmosphereProfile`, `F8`, and `CSIndirectAndSpec` (`g_BiomeAmbientParams`). |
| **Custom Cloud Shape Designer & Full `F8` Creative Overhaul + Compile-to-Defaults** | `IMPLEMENTED` | Unified `F8` creative tabs, zero-slide parametric `CloudShapePreset` designer, DLSS-RR jitter/specular albedo fixes, and one-click `Export C++ Defaults`. |
| **16×16 Cellular Caustics + Above-Water Shoreline Bounce** | `SURPASSED` | Dual-ridge `EvalVibrantCaustic16RGB` cellular network (underwater floors/walls, refracted seabed, AND 1-ray `RAY_MASK_WATER` upward bounce caustics on dry shoreline/overhang blocks). |
| **Native Bedrock `MERS` Resource-Pack Loading** | `MISSING` | Tracked under upcoming `feat/renderdragon-native` branch (Phase 3 native RenderDragon / Vibrant Visuals G-buffer frontend). |
