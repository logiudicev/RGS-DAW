#version 450
// UI quad vertex shader. Positions arrive in physical pixels (top-left origin)
// and are mapped to SDL_GPU's normalized device coordinates (y up). The shape
// attributes pass straight through to the fragment shader (see quad.frag).
layout(location = 0) in vec2 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inColor;
layout(location = 3) in vec2 inLocal;
layout(location = 4) in vec4 inParams;
layout(location = 5) in float inKind;

layout(location = 0) out vec2 outUv;
layout(location = 1) out vec4 outColor;
layout(location = 2) out vec2 outLocal;
layout(location = 3) out vec4 outParams;
layout(location = 4) out float outKind;

// SDL_GPU SPIR-V convention: vertex uniform buffers live in set 1.
layout(set = 1, binding = 0) uniform Screen {
    vec2 sizeInPixels;
    vec2 unused;
} screen;

void main() {
    vec2 ndc = vec2(inPosition.x / screen.sizeInPixels.x * 2.0 - 1.0,
                    1.0 - inPosition.y / screen.sizeInPixels.y * 2.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
    outUv = inUv;
    outColor = inColor;
    outLocal = inLocal;
    outParams = inParams;
    outKind = inKind;
}
