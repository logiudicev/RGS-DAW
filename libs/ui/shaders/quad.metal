// Metal versions of quad.vert / quad.frag for SDL_GPU on macOS.
// Hand-written; keep in step with the GLSL files.
#include <metal_stdlib>
using namespace metal;

struct VertexIn {
    float2 position [[attribute(0)]];
    float2 uv       [[attribute(1)]];
    float4 color    [[attribute(2)]];
};

struct VertexOut {
    float4 position [[position]];
    float2 uv;
    float4 color;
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
    return out;
}

fragment float4 quad_fragment(VertexOut in [[stage_in]],
                              texture2d<float> atlas [[texture(0)]],
                              sampler atlasSampler [[sampler(0)]]) {
    float coverage = atlas.sample(atlasSampler, in.uv).r;
    return float4(in.color.rgb, in.color.a * coverage);
}
