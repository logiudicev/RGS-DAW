#version 450
// UI quad fragment shader. Every quad is one of:
//   kind 0  atlas coverage (red channel): text, and solid rects via the white texel
//   kind 1  rounded rect      local = pixel - centre; params = half w, half h, radius, outline width (0 = fill)
//   kind 2  arc / ring / disc local = pixel - centre; params = outer radius, thickness, start angle, sweep
//           (radians, clockwise from +x on screen; sweep >= 2*pi is a full ring)
//   kind 3  line (capsule)    local = pixel - start; params = end - start (xy), half width, unused
//   kind 4  soft shadow       local = pixel - centre; params = half w, half h, radius, blur
//   kind 5  image             uv = image coordinates (repeat), colour = tint and opacity;
//           local = pixel - centre; params = half w, half h, corner radius, image layer
// Distances are in physical pixels, so edges are antialiased over one pixel.
layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec2 inLocal;
layout(location = 3) in vec4 inParams;
layout(location = 4) in float inKind;
layout(location = 0) out vec4 outColor;

// SDL_GPU SPIR-V convention: fragment samplers live in set 2.
layout(set = 2, binding = 0) uniform sampler2D atlas;
layout(set = 2, binding = 1) uniform sampler2DArray images;

const float kTwoPi = 6.28318530718;

float RoundRectDistance(vec2 p, vec2 halfSize, float radius) {
    vec2 q = abs(p) - halfSize + radius;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
}

void main() {
    float coverage;
    if (inKind < 0.5) {
        coverage = texture(atlas, inUv).r;
    } else if (inKind < 1.5) {
        float d = RoundRectDistance(inLocal, inParams.xy, inParams.z);
        if (inParams.w > 0.0) d = abs(d + inParams.w * 0.5) - inParams.w * 0.5;
        coverage = clamp(0.5 - d, 0.0, 1.0);
    } else if (inKind < 2.5) {
        float r = length(inLocal);
        float d = abs(r - (inParams.x - inParams.y * 0.5)) - inParams.y * 0.5;
        coverage = clamp(0.5 - d, 0.0, 1.0);
        if (inParams.w < kTwoPi) {
            float rel = atan(inLocal.y, inLocal.x) - inParams.z;
            rel = rel - kTwoPi * floor(rel / kTwoPi);
            float edge = rel <= inParams.w ? -min(rel, inParams.w - rel) : min(rel - inParams.w, kTwoPi - rel);
            coverage *= clamp(0.5 - edge * max(r, 1.0), 0.0, 1.0);
        }
    } else if (inKind < 3.5) {
        vec2 ba = inParams.xy;
        float h = clamp(dot(inLocal, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
        float d = length(inLocal - ba * h) - inParams.z;
        coverage = clamp(0.5 - d, 0.0, 1.0);
    } else if (inKind < 4.5) {
        float d = RoundRectDistance(inLocal, inParams.xy, inParams.z);
        coverage = 1.0 - smoothstep(-inParams.w * 0.5, inParams.w, d);
    } else {
        float d = RoundRectDistance(inLocal, inParams.xy, inParams.z);
        vec4 texel = texture(images, vec3(inUv, inParams.w));
        outColor = vec4(texel.rgb * inColor.rgb, texel.a * inColor.a * clamp(0.5 - d, 0.0, 1.0));
        return;
    }
    outColor = vec4(inColor.rgb, inColor.a * coverage);
}
