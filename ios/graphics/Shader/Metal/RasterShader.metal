/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include <metal_stdlib>
#include "DataStructures.metal"
using namespace metal;

struct RasterStyle {
    float opacity;
    float brightnessMin;
    float brightnessMax;
    float contrast;
    float saturation;
    float gamma;
    float brightnessShift;
};

struct LookupStyle {
    float mode;
    float u;
    float v;
    float width;
    float height;
    float y;
};

static LookupStyle makeLookupStyle(constant RasterStyle &style) {
    // RasterStyle fields are reused in lookup mode to keep the shared style buffer unchanged.
    return LookupStyle{
        style.brightnessMin,
        style.brightnessMax,
        style.contrast,
        style.saturation,
        style.gamma,
        style.brightnessShift
    };
}

static float lookupX(float value, LookupStyle style) {
    return style.u + clamp(value, 0.0, 1.0) * style.width;
}

static float lookupY(float normalizedZoom, LookupStyle style) {
    return style.v + clamp(normalizedZoom, 0.0, 1.0) * style.height;
}

static float dualLookupY(float normalizedZoom, bool lowerHalf, LookupStyle style, texture2d<half> lookupTexture) {
    float fullRows = style.height * float(lookupTexture.get_height()) + 1.0;
    float halfRows = max(floor(fullRows * 0.5), 1.0);
    float halfRange = max(halfRows - 1.0, 0.0) / float(lookupTexture.get_height());
    float halfStart = style.v + (lowerHalf ? halfRows / float(lookupTexture.get_height()) : 0.0);
    return halfStart + clamp(normalizedZoom, 0.0, 1.0) * halfRange;
}

static float quadLookupX(float value, bool rightHalf, LookupStyle style, texture2d<half> lookupTexture) {
    float fullColumns = style.width * float(lookupTexture.get_width()) + 1.0;
    float halfColumns = max(floor(fullColumns * 0.5), 1.0);
    float halfRange = max(halfColumns - 1.0, 0.0) / float(lookupTexture.get_width());
    float halfStart = style.u + (rightHalf ? halfColumns / float(lookupTexture.get_width()) : 0.0);
    return halfStart + clamp(value, 0.0, 1.0) * halfRange;
}

static half4 applyLookupStyle(half4 color, constant RasterStyle &rasterStyle, texture2d<half> lookupTexture, sampler textureSampler) {
    LookupStyle style = makeLookupStyle(rasterStyle);
    half4 lookupColor;
    if (style.mode <= -2.5) {
        // Quad mode: red selects the horizontal value in both left/right halves,
        // green blends top/bottom rows, blue blends left/right halves.
        half blendY = half(clamp(float(color.g), 0.0, 1.0));
        half blendX = half(clamp(float(color.b), 0.0, 1.0));
        half4 primaryColor = lookupTexture.sample(textureSampler, float2(quadLookupX(float(color.r), false, style, lookupTexture), dualLookupY(style.y, false, style, lookupTexture)));
        half4 secondaryColor = lookupTexture.sample(textureSampler, float2(quadLookupX(float(color.r), false, style, lookupTexture), dualLookupY(style.y, true, style, lookupTexture)));
        half4 tertiaryColor = lookupTexture.sample(textureSampler, float2(quadLookupX(float(color.r), true, style, lookupTexture), dualLookupY(style.y, false, style, lookupTexture)));
        half4 quaternaryColor = lookupTexture.sample(textureSampler, float2(quadLookupX(float(color.r), true, style, lookupTexture), dualLookupY(style.y, true, style, lookupTexture)));
        lookupColor = mix(mix(primaryColor, secondaryColor, blendY), mix(tertiaryColor, quaternaryColor, blendY), blendX);
    } else if (style.mode <= -1.5) {
        // Dual mode: red selects the value in both halves, green blends top/bottom rows.
        half4 primaryColor = lookupTexture.sample(textureSampler, float2(lookupX(float(color.r), style), dualLookupY(style.y, false, style, lookupTexture)));
        half4 secondaryColor = lookupTexture.sample(textureSampler, float2(lookupX(float(color.r), style), dualLookupY(style.y, true, style, lookupTexture)));
        lookupColor = mix(primaryColor, secondaryColor, half(clamp(float(color.g), 0.0, 1.0)));
    } else {
        // Mono mode: red selects the lookup value, y is the clamped zoom position.
        lookupColor = lookupTexture.sample(textureSampler, float2(lookupX(float(color.r), style), lookupY(style.y, style)));
    }
    return half4(lookupColor.rgb * color.a, color.a) * rasterStyle.opacity;
}

static half4 applyNormalStyle(half4 color, constant RasterStyle &style) {
    half3 rgb = color.rgb;

    rgb = clamp(rgb + style.brightnessShift, half3(0.0), half3(1.0));

    float average = (color.r + color.g + color.b) / 3.0;

    rgb += (average - rgb) * style.saturation;

    rgb = clamp((rgb - 0.5) * style.contrast + 0.5, half3(0.0), half3(1.0));

    half3 brightnessMin = half3(style.brightnessMin, style.brightnessMin, style.brightnessMin);
    half3 brightnessMax = half3(style.brightnessMax, style.brightnessMax, style.brightnessMax);

    float gamma = style.gamma;
    rgb = pow(rgb, (1.0 / (gamma)));
    rgb = mix(brightnessMin, brightnessMax, min(rgb / color.a, half3(1.0)));
    return half4(rgb * color.a, color.a) * style.opacity;
}

vertex RasterSamplingVisualizationVertexOut
rasterSamplingVisualizationVertexShader(const Vertex3DTextureIn vertexIn [[stage_in]],
                                          constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                                          constant float4x4 &mMatrix [[buffer(2)]],
                                          constant float4 &originOffset [[buffer(3)]])
{
    float4x4 modelToWorldCameraCentric = mMatrix;
    modelToWorldCameraCentric[3] += originOffset;
    float4 clipPosition = vpMatrix * (modelToWorldCameraCentric * vertexIn.position);
    float reciprocalW = 1.0 / clipPosition.w;
    return RasterSamplingVisualizationVertexOut {
        .position = clipPosition,
        .uvOverW = vertexIn.uv * reciprocalW,
        .tileUv = vertexIn.uv,
        .reciprocalW = reciprocalW,
        .demTexel = float2(0.0),
        .demValid = 0.0
    };
}

fragment FragmentOut
rasterFragmentShader(VertexOut in [[stage_in]],
                   constant RasterStyle *styling [[buffer(1)]],
                   // > 0 for tiles draped over a terrain depth written by another object
                   constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                   texture2d<half> texture0 [[ texture(0)]],
                   texture2d<half> lookupTexture [[ texture(1)]],
                   sampler textureSampler [[sampler(0)]],
                   constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    half4 color = texture0.sample(textureSampler, in.uv);

    if (color.a == 0.0 || styling[0].opacity == 0.0) {
        return fragmentOutWithDepthTolerance(half4(0.0), in.position, logDepth, depthToleranceMeters);
    }

    if (styling[0].brightnessMin < 0.0) {
        return fragmentOutWithDepthTolerance(applyLookupStyle(color, styling[0], lookupTexture, textureSampler), in.position,
                                             logDepth, depthToleranceMeters);
    }

    return fragmentOutWithDepthTolerance(applyNormalStyle(color, styling[0]), in.position, logDepth, depthToleranceMeters);
}

// Density in the weakest direction: the smaller singular value of the screen-to-source Jacobian.
static inline float weakestDirectionDensity(float2 dx, float2 dy) {
    float xx = dot(dx, dx), yy = dot(dy, dy);
    float major = sqrt(0.5 * (xx + yy + length(float2(xx - yy, 2.0 * dot(dx, dy)))));
    return major > 0.0 ? abs(dx.x * dy.y - dx.y * dy.x) / major : 0.0;
}

// Density in the strongest direction: the larger singular value. Shows detail wasted along the
// view ray of oblique surfaces, which the weakest direction hides.
static inline float strongestDirectionDensity(float2 dx, float2 dy) {
    float xx = dot(dx, dx), yy = dot(dy, dy);
    return sqrt(0.5 * (xx + yy + length(float2(xx - yy, 2.0 * dot(dx, dy)))));
}

static inline float directionalDensity(float2 dx, float2 dy, constant SamplingVisualizationParams &params) {
    return params.strongestDirection != 0 ? strongestDirectionDensity(dx, dy) : weakestDirectionDensity(dx, dy);
}

// Encode log2 density on the linear 8-bit attachment. Midgray (128) starts at 1:1. Codes 3 and 252
// mark the tails below 1/16 and at or above 16. Code 0 marks pixels without a value for the metric.
// The palette maps codes to output colors; the identity palette keeps the grayscale encoding.
static inline FragmentOut samplingVisualizationOut(float density, bool valid, float2 tileUv,
                                                   constant SamplingVisualizationParams &params,
                                                   constant packed_uchar4 *palette, float4 position,
                                                   constant float4 &logDepth, float depthToleranceMeters) {
    if (params.outputTileIdentifier != 0) {
        uint identifier = params.tileIdentifier;
        half3 rgb = half3(float3((identifier >> 16) & 0xFF, (identifier >> 8) & 0xFF, identifier & 0xFF) / 255.0);
        return fragmentOutWithDepthTolerance(half4(rgb, 1.0h), position, logDepth, depthToleranceMeters);
    }
    uint code = valid ? uint(clamp(128.0 + floor(31.0 * log2(max(density, 1e-12))), 3.0, 252.0)) : 0u;
    half4 color = half4(palette[code]) / 255.0h;
    if (params.tileBorders != 0) {
        float2 distanceToEdge = min(tileUv, 1.0 - tileUv);
        float2 edgeWidth = max(abs(dfdx(tileUv)) + abs(dfdy(tileUv)), 1e-6);
        float edgeDistancePixels = min(distanceToEdge.x / edgeWidth.x, distanceToEdge.y / edgeWidth.y);
        color.rgb *= half(mix(0.25, 1.0, smoothstep(0.0, 1.5, edgeDistancePixels)));
    }
    return fragmentOutWithDepthTolerance(half4(color.rgb, 1.0h), position, logDepth, depthToleranceMeters);
}

fragment FragmentOut
rasterSamplingVisualizationFragmentShader(RasterSamplingVisualizationVertexOut in [[stage_in]],
                                           constant RasterStyle &style [[buffer(1)]],
                                           sampler textureSampler [[sampler(0)]],
                                           constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                                           constant SamplingVisualizationParams &params [[buffer(MC_SAMPLING_VISUALIZATION_BUFFER_INDEX)]],
                                           constant packed_uchar4 *palette [[buffer(MC_SAMPLING_VISUALIZATION_PALETTE_BUFFER_INDEX)]],
                                           texture2d<half> texture0 [[texture(0)]],
                                           constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    float2 uv = in.uvOverW / in.reciprocalW;
    if (style.opacity <= 0.0 || texture0.sample(textureSampler, uv).a == 0.0h)
        discard_fragment();

    float density;
    bool valid = true;
    if (params.metric == MC_SAMPLING_METRIC_DEM) {
        // Height-field texels per screen pixel where this surface follows the terrain.
        density = directionalDensity(dfdx(in.demTexel), dfdy(in.demTexel), params);
        valid = in.demValid > 0.999;
    } else {
        float2 textureDimensions = float2(texture0.get_width(), texture0.get_height());
        density = directionalDensity(dfdx(uv) * textureDimensions, dfdy(uv) * textureDimensions, params);
    }
    return samplingVisualizationOut(density, valid, in.tileUv, params, palette, in.position, logDepth, depthToleranceMeters);
}

// The sampling visualization outputs plus screen-linear barycentrics of the rasterized triangle.
struct RasterMeshDensityFragmentIn {
    float4 position [[position]];
    float2 uvOverW [[center_no_perspective]];
    float2 tileUv [[center_perspective]];
    float reciprocalW [[center_no_perspective]];
    float3 barycentric [[barycentric_coord, center_no_perspective]];
};

// Mesh vertices per screen pixel: the inverse edge length of a right isosceles triangle with the
// rasterized triangle's screen area. Requires MTLDevice.supportsShaderBarycentricCoordinates.
fragment FragmentOut
rasterMeshDensityFragmentShader(RasterMeshDensityFragmentIn in [[stage_in]],
                                constant RasterStyle &style [[buffer(1)]],
                                sampler textureSampler [[sampler(0)]],
                                constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                                constant SamplingVisualizationParams &params [[buffer(MC_SAMPLING_VISUALIZATION_BUFFER_INDEX)]],
                                constant packed_uchar4 *palette [[buffer(MC_SAMPLING_VISUALIZATION_PALETTE_BUFFER_INDEX)]],
                                texture2d<half> texture0 [[texture(0)]],
                                constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    float2 uv = in.uvOverW / in.reciprocalW;
    if (style.opacity <= 0.0 || texture0.sample(textureSampler, uv).a == 0.0h)
        discard_fragment();

    // |grad(l0) x grad(l1)| = 1 / (2 * area) in pixels.
    float2 dx = dfdx(in.barycentric.xy), dy = dfdy(in.barycentric.xy);
    float inverseDoubleArea = abs(dx.x * dy.y - dx.y * dy.x);
    float density = sqrt(inverseDoubleArea) * MC_SAMPLING_MESH_ENCODING_SCALE;
    FragmentOut out = samplingVisualizationOut(density, inverseDoubleArea > 0.0, in.tileUv, params, palette, in.position,
                                               logDepth, depthToleranceMeters);
    if (params.meshLines != 0) {
        // Triangles keep their density color; edges about 1 px wide are darkened to show the mesh.
        float3 edgeDistancePixels = in.barycentric / max(fwidth(in.barycentric), 1e-6);
        if (min3(edgeDistancePixels.x, edgeDistancePixels.y, edgeDistancePixels.z) <= 0.5) {
            out.color.rgb *= 0.65;
        }
    }
    return out;
}
