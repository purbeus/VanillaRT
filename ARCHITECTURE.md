# VibrantPT / DitherTracer Architecture Overview

**VibrantPT `v1.0.0` (`w84`)** runs natively inside retail **Minecraft Bedrock `1.26.7003.0`** (`6AFF85C6_149C6000`) via D3D12 MinHook + DXR 1.1 (`cs_6_5` inline `RayQuery`) + Streamline DLSS-RR, with **zero LeviLamina and zero Arke dependencies**.

For full technical documentation, see:
- [docs/ARCHITECTURE.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/ARCHITECTURE.md) — Standalone RenderDragon 5-point splice, G-buffer unpacking, 30 DXIL shaders, Companion PSOs, and module layout.
- [docs/CONTRACT.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/CONTRACT.md) — Locked C++/HLSL ABI (`33` bitflags, `5` structs verified by [tools/check_abi.py](file:///C:/Users/kaize/Documents/Projects/VanillaRT/tools/check_abi.py)).
- [docs/AUDIT_v1.0.0.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/AUDIT_v1.0.0.md) — 6-pillar pre-`v1.0.0` codebase, shader, safety, and dependency audit.
- [docs/STYLE_PACK_SDK.md](file:///C:/Users/kaize/Documents/Projects/VanillaRT/docs/STYLE_PACK_SDK.md) — Style Pack SDK (`packs/dithertracer/`, `packs/retro_amber/`, `sdk/vibrantpt_style_sdk.hlsli`).

## Quick Build & Launch (`v1.0.0`)
```powershell
xmake f -P mod -m release --with_legacy=n
xmake build -P mod -v vanillart-standalone vanillart-inject vibrantpt-launcher
```
Launch via `build\standalone\VibrantPT-Launcher.exe` (or the Desktop shortcut `Launch VibrantPT.lnk`).
