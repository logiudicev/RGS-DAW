// Metal versions of quad.vert / quad.frag for SDL_GPU on macOS.
// Hand-written; keep in step with the GLSL files.
#include <metal_stdlib>
using namespace metal;

struct VertexIn {
    float2 position [[attribute(0)]];
    float2 uv       [[attribute(1)]];
    float4 color    [[attribute(2)]];
    float2 local    [[attribute(3)]];
    float4 params   [[attribute(4)]];
    float  kind     [[attribute(5)]];
};

struct VertexOut {
    float4 position [[position]];
    float2 uv;
    float4 color;
    float2 local;
    float4 params;
    float kind;
};

struct Screen {
    float2 sizeInPixels;
    float2 unused;
};

vertex VertexOut quad_vertex(VertexIn in [[stage_in]], constant Screen& screen [[buffer(0)]]) {
    VertexOut out;
    float2 ndc = float2(in.position.x / screen.sizeInPixels.x * 2.0 - 1.0,
                        1.0 - in.position.y / screen.sizeInPixels.y * 2.0);
    out.position = float4(ndc, 0.0, 1.0);
    out.uv = in.uv;
    out.color = in.color;
    out.local = in.local;
    out.params = in.params;
    out.kind = in.kind;
    return out;
}

// Shape kinds and parameters: see quad.frag.
constant float kTwoPi = 6.28318530718;

static float RoundRectDistance(float2 p, float2 halfSize, float radius) {
    float2 q = abs(p) - halfSize + radius;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
}

fragment float4 quad_fragment(VertexOut in [[stage_in]],
                              texture2d<float> atlas [[texture(0)]],
                              sampler atlasSampler [[sampler(0)]],
                              texture2d_array<float> images [[texture(1)]],
                              sampler imageSampler [[sampler(1)]]) {
    float coverage;
    if (in.kind < 0.5) {
        coverage = atlas.sample(atlasSampler, in.uv).r;
    } else if (in.kind < 1.5) {
        float d = RoundRectDistance(in.local, in.params.xy, in.params.z);
        if (in.params.w > 0.0) d = abs(d + in.params.w * 0.5) - in.params.w * 0.5;
        coverage = clamp(0.5 - d, 0.0, 1.0);
    } else if (in.kind < 2.5) {
        float r = length(in.local);
        float d = abs(r - (in.params.x - in.params.y * 0.5)) - in.params.y * 0.5;
        coverage = clamp(0.5 - d, 0.0, 1.0);
        if (in.params.w < kTwoPi) {
            float rel = atan2(in.local.y, in.local.x) - in.params.z;
            rel = rel - kTwoPi * floor(rel / kTwoPi);
            float edge = rel <= in.params.w ? -min(rel, in.params.w - rel) : min(rel - in.params.w, kTwoPi - rel);
            coverage *= clamp(0.5 - edge * max(r, 1.0), 0.0, 1.0);
        }
    } else if (in.kind < 3.5) {
        float2 ba = in.params.xy;
        float h = clamp(dot(in.local, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
        float d = length(in.local - ba * h) - in.params.z;
        coverage = clamp(0.5 - d, 0.0, 1.0);
    } else if (in.kind < 4.5) {
        float d = RoundRectDistance(in.local, in.params.xy, in.params.z);
        coverage = 1.0 - smoothstep(-in.params.w * 0.5, in.params.w, d);
    } else {
        float d = RoundRectDistance(in.local, in.params.xy, in.params.z);
        float4 texel = images.sample(imageSampler, in.uv, uint(in.params.w + 0.5));
        return float4(texel.rgb * in.color.rgb, texel.a * in.color.a * clamp(0.5 - d, 0.0, 1.0));
    }
    return float4(in.color.rgb, in.color.a * coverage);
}
