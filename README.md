# VibrantPT 1.0

**VibrantPT** is a standalone native **DXR 1.1 (`cs_6_5` inline `RayQuery`) + 2-Bounce SHaRC GI + ReSTIR DI + NVIDIA Streamline DLSS Ray Reconstruction** path-tracing engine for retail **Minecraft Bedrock (`1.26.7003.0`)** with **zero LeviLamina and zero Arke dependencies**.

**DitherTracer** is shipped as a built-in **drop-in Style Pack** (`packs/dithertracer/`), proving the public VibrantPT Style Pack ecosystem so creators can build and share their own stylized packs.

---

## Key Features (Release 1.0)
- **Standalone Native RenderDragon 1.26.7003.0 Splice:** 5-point `ExecuteCommandLists` splice (`listA1` -> `listA2` -> `listCPre` -> Mojang forward -> `listC` -> `listB`), delayed MRT resize recovery, menu-exit watchdog, F1 parity, and automatic `CS:Volumetrics*` & duplicate `WaterPrepass` reclamation.
- **Full-Scene DXR 1.1 Path Tracing:**
  - **GPU `ActorPrepass` Entity Shadows (`ActorGeometryCapture` + `CSActorSkin`):** Real-time GPU skinning and per-frame `PREFER_FAST_BUILD` dynamic entity BLAS with live F8 Entity Self-Shadowing.
  - **3-Class Cutout Cross-Quad Flora Shadows:** Procedural 16×16 grass/ferns, flowers/stems, and crops/saplings/reeds (`26 m` meadow cutoff, `TRIANGLE_CULL_DISABLE`).
  - **2-Bounce SHaRC GI + ReSTIR DI + Half-Res Temporal Volumetrics + DLSS-RR + Khronos PBR-Neutral Tonemapper.**
- **Drop-In Style Pack Ecosystem (`packs/`, `sdk/`):**
  - Switch live in `F8` between **VibrantPT (Pure PT)**, **DitherTracer**, **Retro Amber (Sample)**, or any third-party Tier 1 JSON / Tier 2 `cs_6_5` shader pack.
  - See [docs/STYLE_PACK_SDK.md](docs/STYLE_PACK_SDK.md) and [sdk/vibrantpt_style_sdk.hlsli](sdk/vibrantpt_style_sdk.hlsli).
- **24-Query Full-Splice Telemetry & Live `F8` Graphs:** Stacked horizontal GPU stage bar, 240-frame rolling sparklines, P50/P95/P99/1%-low FPS, 600-frame CSV capture, and offline [tools/plot_bench.py](tools/plot_bench.py).
- **Compact Native Win32 Launcher:** Run `build\standalone\VibrantPT-Launcher.exe` (or `--silent`) for 1-click launch, Style Pack selection, PE/offset status, and automatic AppContainer ACL setup.

---

## Building from Source
```powershell
xmake f -P mod -m release --with_legacy=n
xmake build -P mod -v vanillart-standalone vanillart-inject vibrantpt-launcher
```
- `mod/xmake.lua` automatically runs `python tools/check_abi.py` and compiles all 26 HLSL shaders (`-WX -O3`) into gitignored `build/generated/dxil/dxr/`.
- Archived `1.26.60.05` LeviLamina/Arke target lives under `legacy/` (gated behind `--with_legacy=y`).

## Documentation
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- [docs/CONTRACT.md](docs/CONTRACT.md)
- [docs/STYLE_PACK_SDK.md](docs/STYLE_PACK_SDK.md)
- [docs/WORKFLOW.md](docs/WORKFLOW.md)
