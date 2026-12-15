# VibrantPT Style Pack SDK (`docs/STYLE_PACK_SDK.md`)

**VibrantPT** separates the core physically based DXR 1.1 path-tracing engine from drop-in **Style Packs** stored under `packs\<your_pack>\`.

## 1. Folder Layout
```
build\standalone\
  vanillart-standalone.dll
  sdk\
    vibrantpt_style_sdk.hlsli
  packs\
    dithertracer\
      pack.json
    retro_amber\
      pack.json
    <your_pack>\
      pack.json
      shaders\
        my_post.cso   (optional Tier 2 shader hook)
```

## 2. Tier 1 Data Pack (`pack.json`, `schemaVersion: 1`)
```json
{
  "schemaVersion": 1,
  "id": "my_style_pack",
  "name": "My Style Pack",
  "version": "1.0.0",
  "author": "Your Name",
  "description": "Short description shown in F8 overlay.",
  "stylization": {
    "texelLocked": true,
    "preDlssShadowSnap": false,
    "postDlssTexelSnap": true,
    "generatedNormals": true,
    "generatedNormalMult": 1.0,
    "generatedNormalSharpness": 0.85,
    "generatedNormalCrevice": 0.35,
    "bayerCrush": true,
    "bayerLevels": 31.0,
    "skySteps": 32.0,
    "skyDitherSize": 560.0
  },
  "overrides": {
    "sunIntensity": 1.0,
    "ambientScale": 1.0,
    "giBounceStrength": 1.0,
    "fogDensity": 1.25,
    "waterClarity": 1.0,
    "waterReflectivity": 1.0,
    "glassOpacity": 1.0,
    "bloomStrength": 1.25,
    "exposure": 1.0,
    "saturation": 1.15,
    "contrast": 1.0,
    "sunsetWarmth": 1.60,
    "blocklightWarmth": 1.0,
    "purkinjeStrength": 0.75,
    "starGlareStrength": 0.65
  }
}
```

## 3. Tier 2 Shader-Hook Pack (`cs_6_5` `.cso`)
Add a `"shaders"` object to `pack.json` pointing to precompiled DXIL `.cso` files relative to your pack folder (no `..` traversal):
```json
"shaders": {
  "finalPost": "shaders/my_post.cso"
}
```
Compile against `sdk/vibrantpt_style_sdk.hlsli`:
```powershell
dxc.exe -T cs_6_5 -E CSFinalPost -O3 -I sdk -Fo packs\my_pack\shaders\my_post.cso my_post.hlsl
```
- **Exact Bindings:** See [sdk/vibrantpt_style_sdk.hlsli](../sdk/vibrantpt_style_sdk.hlsli) for exact `b0` (`FinalPostCBData`), `t0..t8`, and `u0` register bindings.
- **Hot-Reload:** Click **Rescan Packs** or **Reload Pack** in the in-game `F8` overlay.
- **Safe Fallback:** Invalid JSON, missing files, or incompatible root signatures log a `[STYLE_PACK]` warning, display the error in `F8`, and automatically fall back to VibrantPT Core without crashing.
