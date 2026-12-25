# VibrantPT `v1.3-dev` (v1.2 Art Pass Complete)

> **Development Notice:** The **v1.2 Art Pass** (Overworld lighting, weather optics, DitherTracer stylization, and DXGI pipelining) is now capped. **v1.3 Dimensions** (Nether and The End) is actively in development and not yet final.

**VibrantPT** is a standalone native **DXR 1.1 (`cs_6_5` inline `RayQuery`) + 2-Bounce SHaRC GI + ReSTIR DI + NVIDIA Streamline DLSS Ray Reconstruction** path-tracing engine for retail **Minecraft Bedrock (`1.26.7101.0`, PE key `6B1C57C1_149EE000`)** with zero external mod-loader dependencies.

**DitherTracer** ships as a built-in **drop-in Style Pack** (`packs/dithertracer/`), demonstrating the public VibrantPT Style Pack SDK (`sdk/vibrantpt_style_sdk.hlsli`) for retro world-locked 16×16 texel-snapped stylization.

---

## Key Features
- **Pure VibrantPT vs. DitherTracer Mode:** Switch seamlessly between smooth native-res path tracing (**VibrantPT**) and retro 16×16 world-locked texel snapping, beveled normals, Bayer crush, and stepped sky/clouds (**DitherTracer**).
- **Standalone Native RenderDragon `1.26.7101.0` Engine:** 5-point `ExecuteCommandLists` splice, automatic `CS:Volumetrics*` & duplicate `WaterPrepass` reclamation, Companion Neutral Exposure/Volumetrics PSOs, selection-outline preservation (`rd_selection_outline_ps.hlsl`), distant HDR `BeaconBeam` preservation over sky & BedrockLOD, native 4K analytical interior-sky bypass, indoor rain-puddle suppression (strict skylight + upward DXR roof ray), delayed resize recovery, and atomic `[WORLD_RESET]`.
- **Full-Scene DXR 1.1 Path Tracing:**
  - `ActorGeometryCapture` + `CSActorSkin` dynamic entity shadows + native per-bone entity motion vectors.
  - `543`-mask 16×16 `CutoutAlphaAtlas` foliage/cutout shadows + Band-4 copper grates.
  - 2-Bounce SHaRC GI + ReSTIR DI + nearest-16,384 emitter selection + dynamic power-of-2 bitonic light sort + smooth temporal volumetrics + DLSS-RR + `CSGlassComposite` + `post_aa.hlsl` + Khronos/Soft-Filmic/AgX tonemapping.
- **Zero-Collision Ecosystem Interop (`5 -> 10 -> 20`):** Co-loads cleanly with `BedrockInjector.dll` (priority `5`, `BedrockHostApiV1.h`) and `BedrockLOD.dll` (priority `20`, `BedrockModInteropV1.h`), including live client `LevelChunk` RAM snapshots (`BedrockLodLiveChunkV1`) for Realms & local edits.
- **Drop-In Style Pack Ecosystem (`packs/`, `sdk/`):** Live switching & hot-reload in `F8` across **VibrantPT**, **DitherTracer**, **Retro Amber**, or custom Tier 1/Tier 2 packs.
- **24-Query Telemetry & `F8` Overlay:** Live stage breakdown bar, rolling sparklines, 600-frame CSV export to `BedrockRuntime\logs\`, and [tools/plot_bench.py](tools/plot_bench.py).

---

## Requirements & Launch
- **Host:** Windows 10/11 x64, **Microsoft Visual C++ 2015–2022 x64 Redistributable** (`/MD`, `/EHa`), retail **Minecraft Bedrock `1.26.7101.0`** (Xbox/UWP), DXR 1.1 RTX GPU (calibrated on RTX 3050 4 GB `LowVram4GB` `<= 340 MB` VPT VRAM budget & Desktop 8 GB+ 4K), up-to-date NVIDIA driver.
- **Launch:** Run `BedrockLauncher.exe` (or `BedrockInjector.exe --launch --manifest bedrock_mods.json`) from the unified `BedrockRuntime\` staging directory (deterministic priority **`5 -> 10 -> 20`**: `BedrockInjector.dll -> VibrantPT.dll -> BedrockLOD.dll`).
- **In-Game (`F8` / `F9`):** Press `F8` to open VibrantPT Settings, Style Packs & Live Telemetry; press `F9` when co-loaded with `BedrockLOD`.

---

## Building & Porting Offsets from Source
```powershell
xmake f -P mod -p windows -a x64 -m release -y
xmake build -P mod -v VibrantPT
```
- Runs [tools/check_abi.py](tools/check_abi.py) and compiles all **20** HLSL shader sources (`mod/shaders/*.hlsl`, compiled with `dxc -WX -O3`) into gitignored `build/generated/dxil/dxr/`.
- When a new Bedrock update ships, run `python tools/port_bedrock_offsets.py` (and `python tools/port_bedrock_offsets.py --verify-actor-prepass`) to update `offsets.json` / verify `ActorPrepass.material.bin` bone registers; `BedrockOffsets` also falls back to Tier-2 runtime AOB caching in `logs/offsets_cache.json` with PE `.text` bounds validation.

---

## Documentation
- [docs/AUDIT_v1.0.0.md](docs/AUDIT_v1.0.0.md) (and ecosystem audit `BedrockInjector/docs/AUDIT_ECOSYSTEM_v1.0.md`)
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- [docs/CONTRACT.md](docs/CONTRACT.md)
- [docs/BLOCK_COVERAGE_AUDIT.md](docs/BLOCK_COVERAGE_AUDIT.md)
- [docs/STYLE_PACK_SDK.md](docs/STYLE_PACK_SDK.md)
- [docs/WORKFLOW.md](docs/WORKFLOW.md)
