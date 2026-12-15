# VibrantPT `v1.0.0`

**VibrantPT** is a standalone native **DXR 1.1 (`cs_6_5` inline `RayQuery`) + 2-Bounce SHaRC GI + ReSTIR DI + NVIDIA Streamline DLSS Ray Reconstruction** path-tracing engine for retail **Minecraft Bedrock (`1.26.7003.0`, PE key `6AFF85C6_149C6000`)** with **zero LeviLamina and zero Arke dependencies**.

**DitherTracer** ships as a built-in **drop-in Style Pack** (`packs/dithertracer/`), demonstrating the public VibrantPT Style Pack SDK (`sdk/vibrantpt_style_sdk.hlsli`) for retro world-locked 16×16 texel-snapped stylization.

---

## Key Features (`v1.0.0`)
- **Pure VibrantPT vs. DitherTracer Mode:** Switch seamlessly between smooth native-res path tracing (**VibrantPT**) and retro 16×16 world-locked texel snapping, beveled normals, Bayer crush, and stepped sky/clouds (**DitherTracer**).
- **Standalone Native RenderDragon `1.26.7003.0` Engine:** 5-point `ExecuteCommandLists` splice, automatic `CS:Volumetrics*` & duplicate `WaterPrepass` reclamation, Companion Neutral Exposure/Volumetrics PSOs, HDR Companion `BeaconBeam` PSOs across day/night sky & terrain, native 4K analytical interior-sky bypass, delayed resize recovery, and atomic `[WORLD_RESET]`.
- **Full-Scene DXR 1.1 Path Tracing:**
  - `ActorGeometryCapture` + `CSActorSkin` dynamic entity shadows + native per-bone entity motion vectors.
  - `543`-mask 16×16 `CutoutAlphaAtlas` foliage/cutout shadows + Band-4 copper grates.
  - 2-Bounce SHaRC GI + ReSTIR DI + smooth temporal volumetrics + DLSS-RR + `CSGlassComposite` + Khronos/Soft-Filmic/AgX tonemapping.
- **Drop-In Style Pack Ecosystem (`packs/`, `sdk/`):** Live switching & hot-reload in `F8` across **VibrantPT**, **DitherTracer**, **Retro Amber**, or custom Tier 1/Tier 2 packs.
- **24-Query Telemetry & `F8` Overlay:** Live stage breakdown bar, rolling sparklines, 600-frame CSV export to `build\standalone\logs\`, and [tools/plot_bench.py](file:///C:/Users/kaize/Documents/Projects/VanillaRT/tools/plot_bench.py).

---

## Requirements & 1-Click Launch
- **Host:** Windows 10/11 x64, retail **Minecraft Bedrock `1.26.7003.0`** (Xbox/UWP), DXR 1.1 RTX GPU (calibrated on RTX 3050 4 GB 4K DLSS-RR Performance `~13.3–13.9 ms`), up-to-date NVIDIA driver.
- **Launch:** Run `build\standalone\VibrantPT-Launcher.exe` (or the Desktop shortcut `Launch VibrantPT.lnk`). Click **Launch** to check offsets/AppContainer ACLs, start Minecraft, and inject automatically.
- **In-Game (`F8`):** Press `F8` to open the Settings, Style Pack & Live Telemetry overlay (`Unlock VSync`, Quality Presets, Biome/Cloud controls, Style Pack reload).

---

## Building & Porting Offsets from Source
```powershell
xmake f -P mod -m release --with_legacy=n
xmake build -P mod -v vanillart-standalone vanillart-inject vibrantpt-launcher
```
- Runs [tools/check_abi.py](file:///C:/Users/kaize/Documents/Projects/VanillaRT/tools/check_abi.py) and compiles all **30** HLSL shaders (`-WX -O3`) into gitignored `build/generated/dxil/dxr/`.
- When a new Bedrock update ships, run `python tools/port_bedrock_offsets.py` (and `python tools/port_bedrock_offsets.py --verify-actor-prepass`) to update `offsets.json` / verify `ActorPrepass.material.bin` bone registers; `BedrockOffsets` also falls back cleanly to Tier-2 runtime AOB caching in `logs/offsets_cache.json`.

---

## Documentation
- [docs/AUDIT_v1.0.0.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/AUDIT_v1.0.0.md)
- [docs/ARCHITECTURE.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/ARCHITECTURE.md)
- [docs/CONTRACT.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/CONTRACT.md)
- [docs/STYLE_PACK_SDK.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/STYLE_PACK_SDK.md)
- [docs/WORKFLOW.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/WORKFLOW.md)
