#ifndef VANILLART_MOTION_GLSL
#define VANILLART_MOTION_GLSL

#ifdef IS_ARKE
// Optional Arke-provided unjittered projection / jitter NDC uniforms
uniform mat4 arkeUnjitteredProjection;
uniform mat4 arkePrevUnjitteredProjection;
uniform vec2 arkeJitterNdc;
#endif

// Converts OpenGL NDC [-1, 1] (+Y up) -> bottom-up UV [0, 1] matching Arke's OpenGL-backed D3D12 interop textures
vec2 ndcToD3DUv(vec2 ndc) {
    return vec2(ndc.x * 0.5 + 0.5, ndc.y * 0.5 + 0.5);
}

// Removes Halton sub-pixel jitter from a clip-space coordinate if injected into projection
vec4 unjitterClipPos(vec4 clipPos, vec2 jitterNdc) {
    vec4 res = clipPos;
    res.xy -= jitterNdc * clipPos.w;
    return res;
}

// CONTRACT.md §5.3: colortex4.rg = prevUvD3D - currUvD3D
vec2 computeMotionVectorFromClips(vec4 currClipUnjittered, vec4 prevClipUnjittered) {
    float currInvW = (abs(currClipUnjittered.w) > 1e-6) ? (1.0 / currClipUnjittered.w) : 1.0;
    float prevInvW = (abs(prevClipUnjittered.w) > 1e-6) ? (1.0 / prevClipUnjittered.w) : 1.0;

    vec2 currNdc = currClipUnjittered.xy * currInvW;
    vec2 prevNdc = prevClipUnjittered.xy * prevInvW;

    return ndcToD3DUv(prevNdc) - ndcToD3DUv(currNdc);
}

// Computes analytic unjittered motion vectors for static world geometry given feet-space position
vec2 computeStaticWorldMotion(
    vec3 currFeetPos,
    mat4 currProj,
    mat4 prevProj,
    mat4 currModelView,
    mat4 prevModelView,
    vec3 currCameraPos,
    vec3 prevCameraPos
) {
    vec3 prevFeetPos = currFeetPos + (currCameraPos - prevCameraPos);

    vec4 currView = currModelView * vec4(currFeetPos, 1.0);
    vec4 prevView = prevModelView * vec4(prevFeetPos, 1.0);

#ifdef IS_ARKE
    vec4 currClip = unjitterClipPos(currProj * currView, arkeJitterNdc);
    vec4 prevClip = prevProj * prevView;
#else
    vec4 currClip = currProj * currView;
    vec4 prevClip = prevProj * prevView;
#endif

    return computeMotionVectorFromClips(currClip, prevClip);
}

#endif // VANILLART_MOTION_GLSL
