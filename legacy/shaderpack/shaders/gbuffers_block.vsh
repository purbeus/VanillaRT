#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

in vec4 mc_Entity;

uniform mat4 gbufferModelViewInverse;

out vec2 vTexCoord;
out vec2 vLmCoord;
out vec4 vColor;
out vec3 vWorldNormal;
out vec3 vFeetPos;
flat out int vBlockId;

void main() {
    vec4 viewPos = gl_ModelViewMatrix * gl_Vertex;
    vec4 feetPos = gbufferModelViewInverse * viewPos;

    vFeetPos     = feetPos.xyz;
    vTexCoord    = (gl_TextureMatrix[0] * gl_MultiTexCoord0).xy;
    vLmCoord     = (gl_TextureMatrix[1] * gl_MultiTexCoord1).xy;
    vColor       = gl_Color;
    vWorldNormal = normalize(mat3(gbufferModelViewInverse) * (gl_NormalMatrix * gl_Normal));
    vBlockId     = int(mc_Entity.x + 0.5);

    gl_Position = gl_ProjectionMatrix * viewPos;
}
