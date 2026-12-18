#include <metal_stdlib>
#include "DataStructures.metal"
#include "Common.metal"
using namespace metal;

// Simple bilinear sampling helper that decodes elevation from four neighbors and blends.
inline float bilinearSampleElevation(texture2d<half> srcTex,
                                     sampler s,
                                     float2 uv) {
    // Sample the four neighboring texels around the target coordinate.
    float2 texSize = float2(srcTex.get_width(), srcTex.get_height());
    float2 coord = uv * texSize - 0.5; // shift so integer coords land at texel centers

    float2 base = floor(coord);
    float2 f = coord - base; // fractional part for weights

    float2 uv00 = (base + float2(0.0, 0.0) + 0.5) / texSize;
    float2 uv10 = (base + float2(1.0, 0.0) + 0.5) / texSize;
    float2 uv01 = (base + float2(0.0, 1.0) + 0.5) / texSize;
    float2 uv11 = (base + float2(1.0, 1.0) + 0.5) / texSize;

    half4 c00 = srcTex.sample(s, uv00);
    half4 c10 = srcTex.sample(s, uv10);
    half4 c01 = srcTex.sample(s, uv01);
    half4 c11 = srcTex.sample(s, uv11);

    float e00 = decodePackedElevationMeters(c00);
    float e10 = decodePackedElevationMeters(c10);
    float e01 = decodePackedElevationMeters(c01);
    float e11 = decodePackedElevationMeters(c11);

    // Bilinear interpolation
    float e0 = mix(e00, e10, f.x);
    float e1 = mix(e01, e11, f.x);
    float e = mix(e0, e1, f.y);

    return e;
}

fragment half4
elevationInterpolationFragmentShader(VertexOut in [[stage_in]],
                   constant float &alpha [[buffer(1)]],
                   texture2d<half> texture0 [[ texture(0)]],
                   sampler textureSampler [[sampler(0)]])
{
    float elevation = bilinearSampleElevation(texture0, textureSampler, in.uv);
    return encodeElevationMeters(elevation);
}
