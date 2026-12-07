#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

in vec4 mc_Entity;
in vec4 mc_midTexCoord;
in vec4 at_tangent;

uniform mat4 gbufferModelViewInverse;

out vec2 vTexCoord;
out vec4 vColor;
out vec3 vWorldNormal;
out vec3 vWorldTangent;
out vec3 vWorldBitangent;
out vec3 vFeetPos;
flat out vec2 vMidCoord;
flat out vec2 vAbsMidCoord;
flat out int  vBlockId;

void main() {
    vec4 viewPos = gl_ModelViewMatrix * gl_Vertex;
    vec4 feetPos = gbufferModelViewInverse * viewPos;

    mat3 mvInv3  = mat3(gbufferModelViewInverse);
    vec3 wNorm   = normalize(mvInv3 * (gl_NormalMatrix * gl_Normal));

    vec3 wTan = vec3(0.0);
    vec3 wBit = vec3(0.0);
    if (dot(at_tangent.xyz, at_tangent.xyz) > 1e-4) {
        wTan = normalize(mvInv3 * (gl_NormalMatrix * at_tangent.xyz));
        wBit = normalize(cross(wTan, wNorm) * (at_tangent.w < 0.0 ? -1.0 : 1.0));
    }

    vec2 uv  = (gl_TextureMatrix[0] * gl_MultiTexCoord0).xy;
    vec2 mid = (gl_TextureMatrix[0] * mc_midTexCoord).xy;

    vFeetPos        = feetPos.xyz;
    vTexCoord       = uv;
    vColor          = gl_Color;
    vWorldNormal    = wNorm;
    vWorldTangent   = wTan;
    vWorldBitangent = wBit;
    vMidCoord       = mid;
    vAbsMidCoord    = abs(uv - mid);
    vBlockId        = int(mc_Entity.x + 0.5);

    gl_Position = gl_ProjectionMatrix * viewPos;
}
