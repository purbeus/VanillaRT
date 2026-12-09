#version 330 compatibility
#extension GL_GOOGLE_include_directive : enable

out vec2 vTexCoord;
out vec4 vColor;

void main() {
    vTexCoord = (gl_TextureMatrix[0] * gl_MultiTexCoord0).xy;
    vColor    = gl_Color;
    gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;
}
