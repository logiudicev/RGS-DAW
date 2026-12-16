#version 450
// UI quad vertex shader. Positions arrive in physical pixels (top-left origin)
// and are mapped to SDL_GPU's normalized device coordinates (y up).
layout(location = 0) in vec2 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inColor;

layout(location = 0) out vec2 outUv;
layout(location = 1) out vec4 outColor;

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
}
