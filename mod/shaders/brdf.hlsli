#ifndef VANILLART_BRDF_HLSLI
#define VANILLART_BRDF_HLSLI

static const float PI = 3.14159265359;

uint PcgHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

uint InitRng(uint2 px, uint frameIndex) {
    uint seed = px.x * 1973u + px.y * 9277u + frameIndex * 26699u + 1u;
    return PcgHash(seed);
}

float NextFloat(inout uint state) {
    state = PcgHash(state);
    return float(state & 0x00FFFFFFu) / 16777216.0;
}

float2 NextFloat2(inout uint state) {
    return float2(NextFloat(state), NextFloat(state));
}

void BuildONB(float3 N, out float3 T, out float3 B) {
    float s = (N.z >= 0.0) ? 1.0 : -1.0;
    float a = -1.0 / (s + N.z);
    float b = N.x * N.y * a;
    T = float3(1.0 + s * N.x * N.x * a, s * b, -s * N.x);
    B = float3(b, s + N.y * N.y * a, -N.y);
}

float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float D_GGX(float NdotH, float alpha) {
    float a2 = alpha * alpha;
    float d  = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-6);
}

float V_SmithGGXCorrelated(float NdotV, float NdotL, float alpha) {
    float a2    = alpha * alpha;
    float ggxV  = NdotL * sqrt(NdotV * NdotV * (1.0 - a2) + a2);
    float ggxL  = NdotV * sqrt(NdotL * NdotL * (1.0 - a2) + a2);
    return 0.5 / max(ggxV + ggxL, 1e-6);
}

float3 F_Schlick(float cosTheta, float3 F0) {
    float u  = saturate(1.0 - cosTheta);
    float u2 = u * u;
    float f  = u2 * u2 * u;
    return F0 + (1.0 - F0) * f;
}

float3 EvalCookTorranceBRDF(
    float3 diffuseAlbedo,
    float3 F0,
    float  linearRoughness,
    float3 N,
    float3 V,
    float3 L
) {
    float NdotL = saturate(dot(N, L));
    float NdotV = max(dot(N, V), 1e-4);
    if (NdotL <= 0.0) {
        return 0.0;
    }

    float3 halfSum   = V + L;
    float  halfLenSq = dot(halfSum, halfSum);
    float3 H         = (halfLenSq > 1e-6) ? (halfSum * rsqrt(halfLenSq)) : N;
    float  NdotH = saturate(dot(N, H));
    float  VdotH = saturate(dot(V, H));
    float  alpha = max(linearRoughness * linearRoughness, 0.001);

    float  D = D_GGX(NdotH, alpha);
    float  G = V_SmithGGXCorrelated(NdotV, NdotL, alpha);
    float3 F = F_Schlick(VdotH, F0);

    float3 specular = D * G * F;
    float3 kD       = (1.0 - F);
    float3 diffuse  = kD * diffuseAlbedo / PI;

    return (diffuse + specular) * NdotL;
}

float3 SampleCosineHemisphere(float2 u, float3 N) {
    float phi      = 2.0 * PI * u.x;
    float cosTheta = sqrt(saturate(1.0 - u.y));
    float sinTheta = sqrt(saturate(u.y));

    float3 T, B;
    BuildONB(N, T, B);
    return normalize(T * (cos(phi) * sinTheta) + B * (sin(phi) * sinTheta) + N * cosTheta);
}

// Heitz VNDF GGX importance sampling in world space
float3 SampleGGXVNDF(float3 V, float3 N, float linearRoughness, float2 u) {
    float3 T, B;
    BuildONB(N, T, B);

    // Transform V to local Z-up frame
    float3 Vl = float3(dot(V, T), dot(V, B), max(dot(V, N), 1e-4));
    float  alpha = max(linearRoughness * linearRoughness, 0.002);

    float3 Vh = normalize(float3(alpha * Vl.x, alpha * Vl.y, Vl.z));
    float  lensq = Vh.x * Vh.x + Vh.y * Vh.y;
    float3 T1 = (lensq > 1e-7) ? (float3(-Vh.y, Vh.x, 0.0) * rsqrt(lensq)) : float3(1.0, 0.0, 0.0);
    float3 T2 = cross(Vh, T1);

    float r   = sqrt(u.x);
    float phi = 2.0 * PI * u.y;
    float t1  = r * cos(phi);
    float t2  = r * sin(phi);
    float s   = 0.5 * (1.0 + Vh.z);
    t2 = (1.0 - s) * sqrt(saturate(1.0 - t1 * t1)) + s * t2;

    float3 Nh = t1 * T1 + t2 * T2 + sqrt(saturate(1.0 - t1 * t1 - t2 * t2)) * Vh;
    float3 Hlocal = normalize(float3(alpha * Nh.x, alpha * Nh.y, max(0.0, Nh.z)));

    return normalize(T * Hlocal.x + B * Hlocal.y + N * Hlocal.z);
}

#endif // VANILLART_BRDF_HLSLI
