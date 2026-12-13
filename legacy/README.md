# Legacy Arke / LeviLamina Target (`legacy/`)

This directory archives the legacy `1.26.60.05` LeviLamina + Arke shaderpack target (`vanillart-mod`):
- `legacy/shaderpack/` — Legacy Iris/Arke GLSL shaderpack
- `legacy/VanillaRTMod.cpp` — Legacy LeviLamina mod entrypoint

VibrantPT Release 1.0 (`vanillart-standalone.dll`) is 100% standalone with zero LeviLamina and zero Arke dependencies.

To build the archived legacy target for A/B comparisons:
```powershell
xmake f -P mod -m release --with_legacy=y
xmake build -P mod vanillart-mod
```
