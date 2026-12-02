#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

uniform mat4 gbufferModelViewInverse;

out vec4 vColor;
out vec3 vFeetDir;

void main() {
    vec4 viewPos = gl_ModelViewMatrix * gl_Vertex;
    vec4 feetPos = gbufferModelViewInverse * viewPos;

    vColor   = gl_Color;
    vFeetDir = feetPos.xyz;

    gl_Position = gl_ProjectionMatrix * viewPos;
}
