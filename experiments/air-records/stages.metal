// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct Sample {
    float4 position [[position]];
    float2 xy;
};

vertex Sample sample_position(uint index [[vertex_id]], device const float2 *table [[buffer(0)]]) {
    float2 point = table[index];
    return {float4(point, 0, 1), (point + 1) * 0.5f};
}

fragment float4 sample_color(Sample in [[stage_in]], constant float2 &gain [[buffer(0)]]) {
    float2 components = in.xy * gain;
    return float4(components, 0.25f, 1);
}

kernel void weighted_pair(device const float *left [[buffer(0)]],
                          device const float *right [[buffer(1)]],
                          device float *out [[buffer(2)]],
                          uint i [[thread_position_in_grid]]) {
    float a = left[i] * 0.25f;
    float b = right[i] * 0.75f;
    out[i] = a + b;
}
