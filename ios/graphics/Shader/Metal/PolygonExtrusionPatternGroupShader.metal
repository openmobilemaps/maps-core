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
#include "PolygonExtrusionShaderCommon.metal"
using namespace metal;

struct PolygonExtrusionPatternVertexOut {
    float4 position [[position]];
    float stylingIndex;
    float3 normal;
    float2 gradientPosition;
    float2 patternPosition;
};

struct PolygonExtrusionPatternStyling {
    PolygonExtrusionGroupStyling base;
    float4 patternRect;
    float2 patternSize;
    float pattern;
    float padding;
};

struct PolygonExtrusionPatternVertexIn {
    float4 position [[attribute(0)]];
    float4 normalLevel [[attribute(1)]];
    float4 insetDrop [[attribute(2)]];
    float4 anchorUp [[attribute(3)]];
    float4 pattern [[attribute(4)]];
};

inline PolygonExtrusionPatternVertexOut extrusionPatternPosition(
    float4 pointPosition, float4 normalLevel, float4 insetDrop, float4 anchorUp, float4 pattern,
    float height, float flat, float rounded, bool sphere,
    float4x4 vpMatrix, float4 originOffset, float4 tileOrigin,
    TerrainDisplacementParams terrainDisplacement,
    constant TerrainFieldParams &terrainField, TerrainFieldLevels terrainLevels)
{
    auto projected = extrusionPosition(pointPosition, normalLevel, insetDrop, anchorUp,
        height, flat, rounded, sphere, vpMatrix, originOffset, tileOrigin,
        terrainDisplacement, terrainField, terrainLevels);
    return {projected.position, projected.stylingIndex, projected.normal, projected.gradientPosition,
            pattern.xy + float2(0, -projected.gradientPosition.x * pattern.z)};
}

vertex PolygonExtrusionPatternVertexOut
polygonExtrusionPatternGroupVertexShader(const PolygonExtrusionPatternVertexIn vertexIn [[stage_in]],
                 constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                 constant float4 &originOffset [[buffer(2)]],
                 constant PolygonExtrusionPatternStyling *styling [[buffer(1)]],
                 constant bool &isUnitSphere [[buffer(7)]],
                 constant float4 &tileOrigin [[buffer(4)]],
                 constant TerrainDisplacementParams &terrainDisplacement [[buffer(5)]],
                 constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                 TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    auto style = styling[int(vertexIn.position.w)].base;
    auto base = styling[int(vertexIn.position.w) + 1].base;
    return extrusionPatternPosition(vertexIn.position, vertexIn.normalLevel, vertexIn.insetDrop, vertexIn.anchorUp, vertexIn.pattern,
        mix(base.height, style.height, vertexIn.normalLevel.w), mix(base.flat, style.flat, vertexIn.normalLevel.w), style.rounded, isUnitSphere, vpMatrix, originOffset, tileOrigin,
        terrainDisplacement, terrainField, terrainLevels);
}

[[patch(triangle, 3)]] vertex PolygonExtrusionPatternVertexOut
polygonExtrusionPatternGroupTessellationVertexShader(
    const patch_control_point<PolygonExtrusionPatternVertexIn> controlPoints [[stage_in]],
    const float3 positionInPatch [[position_in_patch]],
    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
    constant float4 &originOffset [[buffer(2)]],
    constant PolygonExtrusionPatternStyling *styling [[buffer(1)]],
    constant float4 &tileOrigin [[buffer(4)]],
    constant TerrainDisplacementParams &terrainDisplacement [[buffer(5)]],
    constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
    TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    float4 pointPosition = float4(0), normalLevel = float4(0), insetDrop = float4(0), anchorUp = float4(0), pattern = float4(0);
    float height = 0, flat = 0;
    for (int i = 0; i < 3; ++i) {
        float weight = positionInPatch[i];
        auto point = controlPoints[i];
        pointPosition += point.position * weight;
        normalLevel += point.normalLevel * weight;
        insetDrop += point.insetDrop * weight;
        anchorUp += point.anchorUp * weight;
        pattern += point.pattern * weight;
        height += mix(styling[int(point.position.w) + 1].base.height, styling[int(point.position.w)].base.height, point.normalLevel.w) * weight;
        flat += mix(styling[int(point.position.w) + 1].base.flat, styling[int(point.position.w)].base.flat, point.normalLevel.w) * weight;
    }
    pointPosition.w = controlPoints[0].position.w;
    return extrusionPatternPosition(pointPosition, normalLevel, insetDrop, anchorUp, pattern,
        height, flat, styling[int(pointPosition.w)].base.rounded, true, vpMatrix, originOffset, tileOrigin,
        terrainDisplacement, terrainField, terrainLevels);
}

fragment FragmentOut
polygonExtrusionPatternGroupFragmentShader(PolygonExtrusionPatternVertexOut in [[stage_in]],
                        constant PolygonExtrusionPatternStyling *styling [[buffer(1)]],
                        texture2d<float> patternTexture [[texture(1)]],
                        sampler patternSampler [[sampler(1)]],
                        constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                        constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    PolygonExtrusionPatternStyling s = styling[int(in.stylingIndex)];
    float shade = extrusionShade(in.normal, in.gradientPosition, s.base.gradient);
    if (s.base.opacity <= 0.0 || s.pattern < 0.0) discard_fragment();
    float4 color = float4(s.base.color[0], s.base.color[1], s.base.color[2], 1);
    if (s.pattern > 0.0) {
        float2 uv = s.patternRect.xy + fract(in.patternPosition / s.patternSize) * s.patternRect.zw;
        color = patternTexture.sample(patternSampler, uv);
        if (color.a <= 0.0) discard_fragment();
    }
    return fragmentOutWithDepthTolerance(
        half4(half3(color.rgb) * half(shade), half(color.a)) * s.base.opacity,
        in.position,
        logDepth,
        depthToleranceMeters);
}
