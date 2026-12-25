#ifndef VIBRANTPT_PHYSICAL_ATMOSPHERE_HLSLI
#define VIBRANTPT_PHYSICAL_ATMOSPHERE_HLSLI

// Shared Pure Physical Atmosphere & Horizon Cohesion Model
// Included identically by composite_shared.hlsli (native terrain), translucent_composite.hlsl (native water),
// glass_composite.hlsl (glass/ice), and final_post.hlsl (BedrockLOD horizon) for 100% seamless native<->LOD parity!
//
// Features (all live-toggleable via flags):
//   1. Rayleigh + Henyey-Greenstein forward Mie scattering (g = 0.72) along sun direction
//   2. Sunrise / Sunset Alpenglow on elevated mountain ridges (worldY > 76, sunEl in [-0.06, 0.26])
//   3. Analytical height-stratified exponential valley ground mist d(y) = d0 * exp(-k * max(0, y - 63))
//      with safe L'Hopital limit for near-horizontal rays (abs(rayDir.y) < 1e-4)
//   4. Emissive in-scatter glow into valley mist before bloom

float EvalHenyeyGreensteinMie(float cosTheta, float g) {
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 0.045);
    return (1.0 - g2) * rcp(12.5663706 * denom * sqrt(denom));
}

// Analytical line integral of exp(-k * max(0, y(t) - baseY)) for t in [0, dist] along ray y(t) = y0 + dy * t.
float IntegrateHeightMistOpticalDepth(float y0, float dy, float dist, float baseY, float kDecay) {
    float h0 = max(y0 - baseY, 0.0);
    float y1 = y0 + dy * dist;
    float h1 = max(y1 - baseY, 0.0);
    if (abs(dy) < 1e-4) {
        return exp(-kDecay * h0) * dist;
    }
    // Exact analytical integral of exp(-k * h) across [0, dist]
    // Clamp sub-baseY segments cleanly by using effective slope between clamped heights
    float dh = h1 - h0;
    if (abs(dh) < 1e-3) {
        return exp(-kDecay * 0.5 * (h0 + h1)) * dist;
    }
    float e0 = exp(-kDecay * h0);
    float e1 = exp(-kDecay * h1);
    return abs((e0 - e1) / (kDecay * (dh * rcp(max(dist, 1e-3)))));
}

float3 EvaluatePhysicalAtmosphere(
    float3 radiance,
    float3 camPos,
    float3 worldPos,
    float  dist,
    float3 baseFogCol,
    float  fogStart,
    float  aerialDens,
    float3 sunDir,
    float  sunEl,
    float3 sunRad,
    float3 skyZenith,
    float  rain,
    float  biomeHumidity,
    float  valleyMistStrength,
    float  outdoorMask,
    bool   enablePhysicalAtmo,
    bool   enableValleyMist,
    bool   enableAlpenglow
) {
    if (outdoorMask <= 0.005 || dist <= 0.5) return radiance;

    float3 toP    = worldPos - camPos;
    float  invD   = rcp(max(dist, 1e-4));
    float3 rayDir = toP * invD;
    float  dayW   = smoothstep(-0.08, 0.22, sunEl);
    float  nightW = smoothstep(0.02, -0.14, sunEl);

    // 1. Sunrise / Sunset Alpenglow on elevated mountain ridges (tamed warm peach-amber, never neon pink!)
    float3 col = radiance;
    if (enableAlpenglow && sunEl > -0.06 && sunEl < 0.26 && worldPos.y > 76.0) {
        float alpenBell = smoothstep(-0.06, 0.04, sunEl) * (1.0 - smoothstep(0.10, 0.26, sunEl));
        float ridgeW    = smoothstep(76.0, 128.0, worldPos.y) * smoothstep(32.0, 180.0, dist);
        float sunFace   = 0.55 + 0.45 * saturate(-dot(rayDir.xz, sunDir.xz));
        float alpenAmt  = alpenBell * ridgeW * sunFace * (1.0 - 0.70 * rain) * outdoorMask;
        float lumC      = dot(col, float3(0.2126, 0.7152, 0.0722));
        float3 coralGlow = float3(1.08, 0.60, 0.42) * max(lumC * 0.36 + 0.028, 0.020);
        col += coralGlow * (alpenAmt * 0.36);
    }

    // 2. Rayleigh + Henyey-Greenstein Forward Mie In-Scattering (g = 0.72)
    float3 fogCol = baseFogCol;
    float  effDist = max(dist - fogStart, 0.0);
    float  aerialFogT = clamp(1.0 - exp(-effDist * max(aerialDens, 0.0)), 0.0, 0.92);

    if (enablePhysicalAtmo) {
        float cosS     = dot(rayDir, sunDir);
        float miePhase = EvalHenyeyGreensteinMie(cosS, 0.72);
        float sunVisW  = smoothstep(-0.06, 0.14, sunEl) * (1.0 - 0.68 * rain);
        float sunsetW  = smoothstep(-0.06, 0.05, sunEl) * (1.0 - smoothstep(0.14, 0.42, sunEl));
        float3 mieTint = lerp(float3(1.00, 0.94, 0.84), float3(1.14, 0.78, 0.50), sunsetW);
        float  mieScale = saturate(miePhase * 0.38) * sunVisW * (0.35 + 0.65 * saturate(effDist * 0.0035));
        fogCol += sunRad * mieTint * (mieScale * 0.14);
        // Soft tone compression prevents sunset atmospheric scatter from clipping to neon magenta/pink
        float fPk = max(fogCol.r, max(fogCol.g, fogCol.b));
        if (fPk > 1.25) {
            float fL = dot(fogCol, float3(0.2126, 0.7152, 0.0722));
            fogCol = lerp(fogCol, float3(fL * 1.12, fL * 0.92, fL * 0.78), saturate((fPk - 1.25) * 0.30));
        }
        // High-altitude Rayleigh clarity: cool blue zenith shift when looking up through thin air
        float rayleighLift = saturate(rayDir.y * 1.6) * dayW * (1.0 - 0.55 * rain);
        fogCol = lerp(fogCol, max(skyZenith, fogCol * 0.85), rayleighLift * 0.18);
    }

    // 3. Analytical Height-Stratified Exponential Valley Ground Mist (d(y) = d0 * exp(-k * max(0, y - 63)))
    float valleyMistT = 0.0;
    float3 mistCol    = fogCol;
    if (enableValleyMist && valleyMistStrength > 0.005) {
        float dawnCool  = smoothstep(-0.10, 0.04, sunEl) * (1.0 - smoothstep(0.10, 0.30, sunEl));
        float coolBoost = 1.0 + dawnCool * 0.65 + nightW * 0.35 + rain * 0.75 + saturate(biomeHumidity) * 0.45;
        float d0        = 0.00115 * valleyMistStrength * coolBoost;
        float optDepth  = IntegrateHeightMistOpticalDepth(camPos.y, rayDir.y, min(dist, 900.0), 63.0, 0.052);
        float nearRamp  = smoothstep(18.0, 68.0, dist);
        float altMask   = 1.0 - smoothstep(66.0, 124.0, min(camPos.y, worldPos.y));
        valleyMistT     = clamp((1.0 - exp(-optDepth * d0)) * nearRamp * altMask, 0.0, 0.68);
        // Mist carries cool silvery-blue hue at dawn/night and warm golden scatter when looking toward low sun
        float3 coolMistTint = lerp(float3(0.86, 0.93, 1.04), float3(0.72, 0.84, 1.02), nightW);
        mistCol = fogCol * lerp(float3(1.0, 1.0, 1.0), coolMistTint, saturate(0.35 + 0.45 * dawnCool + 0.35 * nightW));
        // Emissive scatter into valley mist before bloom (distant towns/lava/shroomlights softly halo in valley fog!)
        float colPeak = max(col.r, max(col.g, col.b));
        if (colPeak > 0.95 && valleyMistT > 0.02) {
            float emBoost = smoothstep(0.95, 2.80, colPeak) * valleyMistT * 0.35;
            mistCol += min(col, float3(2.5, 2.5, 2.5)) * emBoost;
        }
    }

    float3 outCol = lerp(col, fogCol, saturate(aerialFogT * outdoorMask));
    if (valleyMistT > 0.001) {
        outCol = lerp(outCol, mistCol, saturate(valleyMistT * outdoorMask));
    }
    return outCol;
}

#endif
