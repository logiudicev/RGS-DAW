#version 450
// UI quad fragment shader. The atlas holds coverage in its red channel:
// a white texel for solid rectangles, glyph coverage for text.
layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 0) out vec4 outColor;

// SDL_GPU SPIR-V convention: fragment samplers live in set 2.
layout(set = 2, binding = 0) uniform sampler2D atlas;

void main() {
    float coverage = texture(atlas, inUv).r;
    outColor = vec4(inColor.rgb, inColor.a * coverage);
}
