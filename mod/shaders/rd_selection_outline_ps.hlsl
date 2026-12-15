// VanillaRT w89: Companion pixel shader for Mojang BlockSelectionOutline.material.bin
// Writes an unmistakable HDR sentinel (> 120.0, outside VibrantPT [0..64] HDR range)
// into deferredHdr (R11G11B10_FLOAT) so CSFinalPost renders dynamic-contrast/white/black
// block selection outlines post-tonemapping with zero bloom bleed.
float4 main() : SV_Target0 {
    return float4(220.0, 220.0, 220.0, 1.0);
}
