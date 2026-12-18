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

struct PolygonGroupVertexOut {
    float4 position [[ position ]];
    float stylingIndex;
};

struct PolygonGroupStyling {
    float color[4];
    float opacity;
};


struct PolygonGroupStripedVertexOut {
  float4 position [[ position ]];
  float2 uv;
  float stylingIndex;
};


struct PolygonExtrusionVertexIn {
    float4 position [[attribute(0)]];
    float4 normalLevel [[attribute(1)]];
    float4 insetDrop [[attribute(2)]];
    float4 anchorUp [[attribute(3)]];
};

struct PolygonGroupStripeStyling {
    float color[4];
    float opacity;
    float stripeInfoX;
    float stripeInfoY;
    float fadeInPattern;
};

vertex PolygonGroupVertexOut
polygonGroupVertexShader(const Vertex3DIn vertexIn [[stage_in]],
                 constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                 constant float4 &originOffset [[buffer(2)]],
                 constant float4 &tileOrigin [[buffer(4)]],
                 constant TerrainDisplacementParams &terrainDisplacement [[buffer(5)]],
                 constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                 TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    float4 position = float4(vertexIn.position.xyz, 1.0) + originOffset;
    position.xyz += sphereElevationOffset(vertexIn.position.xyz + tileOrigin.xyz, terrainDisplacement, terrainField, terrainLevels);

    PolygonGroupVertexOut out {
        .position = vpMatrix * position,
        .stylingIndex = vertexIn.position.w,
    };

    return out;
}

vertex PolygonExtrusionGroupVertexOut
polygonExtrusionGroupVertexShader(const PolygonExtrusionVertexIn vertexIn [[stage_in]],
                 constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                 constant float4 &originOffset [[buffer(2)]],
                 constant PolygonExtrusionGroupStyling *styling [[buffer(1)]],
                 constant bool &isUnitSphere [[buffer(7)]],
                 constant float4 &tileOrigin [[buffer(4)]],
                 constant TerrainDisplacementParams &terrainDisplacement [[buffer(5)]],
                 constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                 TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    auto style = styling[int(vertexIn.position.w)];
    auto base = styling[int(vertexIn.position.w) + 1];
    return extrusionPosition(vertexIn.position, vertexIn.normalLevel, vertexIn.insetDrop, vertexIn.anchorUp,
        mix(base.height, style.height, vertexIn.normalLevel.w), mix(base.flat, style.flat, vertexIn.normalLevel.w), style.rounded, isUnitSphere, vpMatrix, originOffset, tileOrigin,
        terrainDisplacement, terrainField, terrainLevels);
}

inline float4 tessellatedPolygonGroupPosition(
    float3 positionA,
    float3 positionB,
    float3 positionC,
    float3 barycentricPosition,
    float4 tileOrigin,
    float4 originOffset,
    constant TerrainDisplacementParams &terrainDisplacement,
    constant TerrainFieldParams &terrainField,
    TerrainFieldLevels terrainLevels)
{
    float3 localPosition =
        positionA * barycentricPosition.x +
        positionB * barycentricPosition.y +
        positionC * barycentricPosition.z;

    // Linear interpolation cuts through the globe. Apply its radial correction in tile-relative
    // space so the projected position retains the local coordinate precision of the control points.
    float3 worldPosition = localPosition + tileOrigin.xyz;
    float correction = 1.0 / length(worldPosition) - 1.0;
    float3 tileRelativeSurfacePosition = localPosition + worldPosition * correction;
    float4 position = float4(tileRelativeSurfacePosition, 1.0) + originOffset;
    position.xyz += sphereElevationOffset(tileRelativeSurfacePosition + tileOrigin.xyz, terrainDisplacement, terrainField, terrainLevels);
    return position;
}

[[patch(triangle, 3)]] vertex PolygonExtrusionGroupVertexOut
polygonExtrusionGroupTessellationVertexShader(
    const patch_control_point<PolygonExtrusionVertexIn> controlPoints [[stage_in]],
    const float3 positionInPatch [[position_in_patch]],
    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
    constant float4 &originOffset [[buffer(2)]],
    constant PolygonExtrusionGroupStyling *styling [[buffer(1)]],
    constant float4 &tileOrigin [[buffer(4)]],
    constant TerrainDisplacementParams &terrainDisplacement [[buffer(5)]],
    constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
    TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    float4 pointPosition = float4(0), normalLevel = float4(0), insetDrop = float4(0), anchorUp = float4(0);
    float height = 0, flat = 0;
    for (int i = 0; i < 3; ++i) {
        float weight = positionInPatch[i];
        auto point = controlPoints[i];
        pointPosition += point.position * weight;
        normalLevel += point.normalLevel * weight;
        insetDrop += point.insetDrop * weight;
        anchorUp += point.anchorUp * weight;
        height += mix(styling[int(point.position.w) + 1].height, styling[int(point.position.w)].height, point.normalLevel.w) * weight;
        flat += mix(styling[int(point.position.w) + 1].flat, styling[int(point.position.w)].flat, point.normalLevel.w) * weight;
    }
    pointPosition.w = controlPoints[0].position.w;
    return extrusionPosition(pointPosition, normalLevel, insetDrop, anchorUp,
        height, flat, styling[int(pointPosition.w)].rounded, true, vpMatrix, originOffset, tileOrigin,
        terrainDisplacement, terrainField, terrainLevels);
}

fragment FragmentOut
polygonExtrusionGroupFragmentShader(PolygonExtrusionGroupVertexOut in [[stage_in]],
                        constant PolygonExtrusionGroupStyling *styling [[buffer(1)]],
                        constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                        constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    PolygonExtrusionGroupStyling s = styling[int(in.stylingIndex)];
    float shade = extrusionShade(in.normal, in.gradientPosition, s.gradient);
    if (s.opacity <= 0.0) discard_fragment();
    return fragmentOutWithDepthTolerance(
        half4(half3(s.color[0], s.color[1], s.color[2]) * half(shade), 1.0) * s.opacity * s.color[3],
        in.position,
        logDepth,
        depthToleranceMeters);
}

[[patch(triangle, 3)]] vertex PolygonGroupVertexOut
polygonGroupTessellationVertexShader(
    const patch_control_point<Vertex3DIn> controlPoints [[stage_in]],
    const float3 positionInPatch [[position_in_patch]],
    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
    constant float4 &originOffset [[buffer(2)]],
    constant float4 &tileOrigin [[buffer(4)]],
    constant TerrainDisplacementParams &terrainDisplacement [[buffer(5)]],
    constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
    TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    float4 position = tessellatedPolygonGroupPosition(
        controlPoints[0].position.xyz, controlPoints[1].position.xyz, controlPoints[2].position.xyz,
        positionInPatch, tileOrigin, originOffset, terrainDisplacement, terrainField, terrainLevels);

    return PolygonGroupVertexOut {
        .position = vpMatrix * position,
        .stylingIndex = controlPoints[0].position.w,
    };
}

fragment FragmentOut
polygonGroupFragmentShader(PolygonGroupVertexOut in [[stage_in]],
                        constant PolygonGroupStyling *styling [[buffer(1)]],
                        constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                        constant bool &discardTransparent [[buffer(10)]],
                        constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    PolygonGroupStyling s = styling[int(in.stylingIndex)];
    if (discardTransparent && s.opacity * s.color[3] == 0.0) discard_fragment();
    return fragmentOutWithDepthTolerance(
        half4(s.color[0], s.color[1], s.color[2], 1.0) * s.opacity * s.color[3],
        in.position,
        logDepth,
        depthToleranceMeters);
}

struct PolygonPatternGroupVertexOut {
    float4 position [[ position ]];
    float stylingIndex;
    float2 pixelPosition;
    float sidePixelPosition;
    float3 terrainNormal;
    float3 terrainUp;
    float2 heightPosition;
    float terrainEnabled [[flat]];
};

struct PolygonPatternGroupVertexIn {
    float4 position [[attribute(0)]];
    float2 patternPosition [[attribute(1)]];
};

vertex PolygonGroupStripedVertexOut
polygonStripedGroupVertexShader(const Vertex3DIn vertexIn [[stage_in]],
                                constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                                constant float4 &originOffset [[buffer(2)]],
                                constant float *patternOffsets [[buffer(3)]],
                                constant float4 &tileOrigin [[buffer(4)]],
                                constant TerrainDisplacementParams &terrainDisplacement [[buffer(5)]],
                                constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                                TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]]
                                )
{
    float4 position = float4(vertexIn.position.xyz, 1.0) + originOffset;
    position.xyz += sphereElevationOffset(vertexIn.position.xyz + tileOrigin.xyz, terrainDisplacement, terrainField, terrainLevels);

    PolygonGroupStripedVertexOut out {
        .position = vpMatrix * position,
        .uv = vertexIn.position.xy + float2(patternOffsets[int(vertexIn.position.w)], 0.0),
        .stylingIndex = vertexIn.position.w,
    };

    return out;
}

[[patch(triangle, 3)]] vertex PolygonGroupStripedVertexOut
polygonStripedGroupTessellationVertexShader(
    const patch_control_point<Vertex3DIn> controlPoints [[stage_in]],
    const float3 positionInPatch [[position_in_patch]],
    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
    constant float4 &originOffset [[buffer(2)]],
    constant float *patternOffsets [[buffer(3)]],
    constant float4 &tileOrigin [[buffer(4)]],
    constant TerrainDisplacementParams &terrainDisplacement [[buffer(5)]],
    constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
    TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    float4 position = tessellatedPolygonGroupPosition(
        controlPoints[0].position.xyz, controlPoints[1].position.xyz, controlPoints[2].position.xyz,
        positionInPatch, tileOrigin, originOffset, terrainDisplacement, terrainField, terrainLevels);
    float2 uv =
        controlPoints[0].position.xy * positionInPatch.x +
        controlPoints[1].position.xy * positionInPatch.y +
        controlPoints[2].position.xy * positionInPatch.z;

    return PolygonGroupStripedVertexOut {
        .position = vpMatrix * position,
        .uv = uv + float2(patternOffsets[int(controlPoints[0].position.w)], 0.0),
        .stylingIndex = controlPoints[0].position.w,
    };
}


fragment FragmentOut
polygonGroupStripedFragmentShader(PolygonGroupStripedVertexOut in [[stage_in]],
                                  constant PolygonGroupStripeStyling *styling [[buffer(1)]],
                                  constant float2 &scaleFactors [[buffer(2)]],
                                  constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                                  constant bool &discardTransparent [[buffer(10)]],
                                  constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    PolygonGroupStripeStyling s = styling[int(in.stylingIndex)];

    float disPx = (in.uv.x + in.uv.y) / scaleFactors.y;
    float totalPx = s.stripeInfoX + s.stripeInfoY;
    float adjLineWPx = s.stripeInfoX / scaleFactors.y * scaleFactors.x;
    float lineAlpha = 0.0;
    if (totalPx > 0.0) {
        float phase = disPx - floor(disPx / totalPx) * totalPx;
        if (phase <= adjLineWPx) {
            lineAlpha = 1.0;
        } else if (s.fadeInPattern > 0.0) {
            float shiftedPhase = disPx + totalPx * 0.5;
            shiftedPhase -= floor(shiftedPhase / totalPx) * totalPx;
            if (shiftedPhase <= adjLineWPx) {
                lineAlpha = clamp(scaleFactors.y / scaleFactors.x - 1.0, 0.0, 1.0);
            }
        }
    }
    if (discardTransparent && lineAlpha * s.opacity * s.color[3] == 0.0) discard_fragment();
    if (lineAlpha <= 0.0) {
        return fragmentOutWithDepthTolerance(
            half4(0.0, 0.0, 0.0, 0.0), in.position, logDepth, depthToleranceMeters);
    }

    return fragmentOutWithDepthTolerance(
        half4(s.color[0], s.color[1], s.color[2], 1.0) * s.opacity * s.color[3] * lineAlpha,
        in.position,
        logDepth,
        depthToleranceMeters);
}

vertex PolygonPatternGroupVertexOut
polygonPatternGroupVertexShader(const PolygonPatternGroupVertexIn vertexIn [[stage_in]],
                                constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                                constant float2 &scalingFactor [[buffer(2)]],
                                constant float4 *patternOrigins [[buffer(3)]],
                                constant float4 &originOffset [[buffer(4)]],
                                constant float4 &tileOrigin [[buffer(5)]],
                                constant TerrainDisplacementParams &terrainDisplacement [[buffer(6)]],
                                constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                                TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]]) {
    const float4 patternOrigin = patternOrigins[int(vertexIn.position.w)];
    float2 pixelPosition = (vertexIn.patternPosition + patternOrigin.xy) / scalingFactor;
    const float sidePixelPosition = (vertexIn.patternPosition.y + patternOrigin.z) / scalingFactor.x;

    float4 position = float4(vertexIn.position.xyz, 1.0) + originOffset;
    const float3 world = vertexIn.position.xyz + tileOrigin.xyz;
    const float3 up = normalize(world);
    const float3 elevation = sphereElevationOffset(world, terrainDisplacement, terrainField, terrainLevels);
    position.xyz += elevation;
    // Height is anchored to sea level, independently of tile origins and the terrain floor.
    const float height = dot(elevation, up) + terrainDisplacement.heightOffset;
    // Both horizontal pattern axes are Mercator-scaled, so height must match that scale.
    const float longitudeScale = max(length(up.xz), 0.0001);

    float3 terrainNormal = up;
    if (terrainDisplacement.enabled > 0.5) {
        // Smooth blend normals avoid exposing the draped polygon's subdivision triangles.
        const float step = 20.0 / 6378137.0;
        const float3 east = float3(up.z, 0, -up.x) / longitudeScale;
        const float3 south = cross(east, up);
        const float eastHigh = dot(sphereElevationOffset(up + east * step, terrainDisplacement, terrainField, terrainLevels), up);
        const float eastLow = dot(sphereElevationOffset(up - east * step, terrainDisplacement, terrainField, terrainLevels), up);
        const float southHigh = dot(sphereElevationOffset(up + south * step, terrainDisplacement, terrainField, terrainLevels), up);
        const float southLow = dot(sphereElevationOffset(up - south * step, terrainDisplacement, terrainField, terrainLevels), up);
        terrainNormal = normalize(up - east * ((eastHigh - eastLow) / (2 * step))
                                     - south * ((southHigh - southLow) / (2 * step)));
    }

    PolygonPatternGroupVertexOut out {
        .position = vpMatrix * position,
        .stylingIndex = vertexIn.position.w,
        .pixelPosition = pixelPosition,
        .sidePixelPosition = sidePixelPosition,
        .terrainNormal = terrainNormal,
        .terrainUp = up,
        .heightPosition = float2(height / longitudeScale) / scalingFactor,
        .terrainEnabled = terrainDisplacement.enabled
    };

    return out;
}

// The globe's radial frame varies continuously across tile boundaries.
inline float3 terrainPatternWeights(PolygonPatternGroupVertexOut in) {
    if (in.terrainEnabled < 0.5) return float3(0, 0, 1);
    float3 up = normalize(in.terrainUp);
    float3 east = float3(up.z, 0, -up.x) / max(length(up.xz), 0.0001);
    float3 south = cross(east, up);
    float3 normal = normalize(in.terrainNormal);
    const float3 alignment = abs(float3(dot(normal, east), dot(normal, south), dot(normal, up)));
    float3 weights = max(alignment - 0.707, float3(0));
    const float total = weights.x + weights.y + weights.z;
    // Leave uncovered orientations transparent for this blend experiment.
    return weights / max(total, 1.0e-6);
}

inline half4 samplePolygonPattern(float2 pixelPosition, int styleIndex,
    texture2d<half> texture0, sampler textureSampler,
    constant half *opacity, constant float *texureCoordinates) {
    int offset = styleIndex * 5;
    const float2 uvOrig = float2(texureCoordinates[offset + 0], texureCoordinates[offset + 1]);
    const float2 uvSize = float2(texureCoordinates[offset + 2], texureCoordinates[offset + 3]);
    const int combined = int(texureCoordinates[offset + 4]);
    const float2 pixelSize = float2(combined & 0xFFFF, combined >> 16);

    const float2 uv = fmod(fmod(pixelPosition, pixelSize) / pixelSize + float2(1.0, 1.0), float2(1.0, 1.0));
    const float2 texUv = uvOrig + uvSize * float2(uv.x, uv.y);
    const half4 color = texture0.sample(textureSampler, texUv);

    return color * opacity[styleIndex];
}

inline half4 samplePolygonFadeInPattern(float2 pixelPosition, int styleIndex,
    texture2d<half> texture0, sampler textureSampler,
    constant half *opacity, constant float *texureCoordinates, float screenPixelAsRealMeterFactor, float2 scalingFactor) {

    int offset = styleIndex * 5;
    const float2 uvOrig = float2(texureCoordinates[offset], texureCoordinates[offset + 1]);
    const float2 uvSize = float2(texureCoordinates[offset + 2], texureCoordinates[offset + 3]);
    const int combined = int(texureCoordinates[offset + 4]);
    const float2 pixelSize = float2(combined & 0xFFFF, combined >> 16);

    const float scalingFactorFactor = (scalingFactor.x / screenPixelAsRealMeterFactor) - 1.0;
    const float2 spacing = pixelSize * scalingFactorFactor;
    const float2 totalSize = pixelSize + spacing;
    const float2 adjustedPixelPosition = pixelPosition + pixelSize * 0.5;

    float2 uvTot = fmod(fmod(adjustedPixelPosition, totalSize) + totalSize, totalSize);

    const int yIndex = int(floor(adjustedPixelPosition.y / totalSize.y)) % 2;

    if(yIndex != 0 && uvTot.y <= pixelSize.y) {
        uvTot.x = fmod(fmod(adjustedPixelPosition.x + totalSize.x * 0.5, totalSize.x) + totalSize.x, totalSize.x);
    }

    half4 resultColor = half4(0.0,0.0,0.0,0.0);

    if(uvTot.x > pixelSize.x || uvTot.y > pixelSize.y) {
        if(uvTot.x > pixelSize.x && uvTot.y < pixelSize.y) {
            // topRight
            const float2 spacingTexSize = float2(spacing.x, spacing.x);
            float relative = uvTot.y - (pixelSize.y - spacing.x) / 2;
            if(relative > 0.0 && relative < spacing.x) {
                float xPos = uvTot.x - pixelSize.x;
                float2 uv = fmod(float2(xPos, relative) / spacingTexSize + float2(1.0,1.0), float2(1.0,1.0));

                const float2 texUv = uvOrig + uvSize * uv;
                resultColor = texture0.sample(textureSampler, texUv);
            }
        } else {
            uvTot.x = fmod(fmod(adjustedPixelPosition.x + spacing.x * 0.5, totalSize.x) + totalSize.x, totalSize.x);
            if(uvTot.x > pixelSize.x && uvTot.y > pixelSize.y) {
                // bottom right
                const float2 uv = fmod((uvTot - pixelSize) / spacing + float2(1.0, 1.0), float2(1.0,1.0));
                const float2 texUv = uvOrig + uvSize * uv;
                resultColor = texture0.sample(textureSampler, texUv);
            } else {
                // bottom left
                const float2 spacingTexSize = float2(spacing.y, spacing.y);
                const float relativeX = uvTot.x - (pixelSize.x - spacing.x) / 2.0;

                if(relativeX > 0.0 && relativeX < spacing.y) {
                    const float2 uv = fmod(float2(relativeX, uvTot.y - pixelSize.y) / spacingTexSize + float2(1.0, 1.0), float2(1.0,1.0));
                    const float2 texUv = uvOrig + uvSize * uv;
                    resultColor = texture0.sample(textureSampler, texUv);
                }
            }
        }
    } else {
        const float2 uv = fmod(uvTot / pixelSize + float2(1.0,1.0), float2(1.0,1.0));
        const float2 texUv = uvOrig + uvSize * uv;
        resultColor = texture0.sample(textureSampler, texUv);
    }

    return resultColor * opacity[styleIndex];
}

fragment FragmentOut
polygonPatternGroupFragmentShader(PolygonPatternGroupVertexOut in [[stage_in]],
                                  texture2d<half> texture0 [[ texture(0)]],
                                  sampler textureSampler [[sampler(0)]],
                                  constant half *opacity [[buffer(0)]],
                                  constant float *texureCoordinates [[buffer(1)]],
                                  constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                                  constant bool &discardTransparent [[buffer(10)]],
                                  constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    float3 weights = terrainPatternWeights(in);
    half4 color = samplePolygonPattern(in.pixelPosition, int(in.stylingIndex), texture0, textureSampler, opacity, texureCoordinates) * half(weights.z);
    // Keep implicit texture derivatives outside slope-dependent branches.
    if (in.terrainEnabled > 0.5) {
        color += samplePolygonPattern(float2(in.sidePixelPosition, in.heightPosition.y), int(in.stylingIndex), texture0, textureSampler, opacity, texureCoordinates) * half(weights.x);
        color += samplePolygonPattern(float2(in.pixelPosition.x, in.heightPosition.x), int(in.stylingIndex), texture0, textureSampler, opacity, texureCoordinates) * half(weights.y);
    }
    if (discardTransparent && color.a == 0.0) discard_fragment();
    return fragmentOutWithDepthTolerance(color, in.position, logDepth, depthToleranceMeters);
}

fragment FragmentOut
polygonPatternGroupFadeInFragmentShader(PolygonPatternGroupVertexOut in [[stage_in]],
                                  texture2d<half> texture0 [[ texture(0)]],
                                  sampler textureSampler [[sampler(0)]],
                                  constant half *opacity [[buffer(0)]],
                                  constant float *texureCoordinates [[buffer(1)]],
                                  constant float &screenPixelAsRealMeterFactor [[buffer(MC_GLOBAL_SCREEN_PIXEL_FACTOR_BUFFER_INDEX)]],
                                  constant float2 &scalingFactor [[buffer(3)]],
                                  constant float &depthToleranceMeters [[buffer(MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX)]],
                                  constant bool &discardTransparent [[buffer(10)]],
                                  constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    float3 weights = terrainPatternWeights(in);
    half4 color = samplePolygonFadeInPattern(in.pixelPosition, int(in.stylingIndex), texture0, textureSampler, opacity, texureCoordinates, screenPixelAsRealMeterFactor, scalingFactor) * half(weights.z);
    // Keep implicit texture derivatives outside slope-dependent branches.
    if (in.terrainEnabled > 0.5) {
        color += samplePolygonFadeInPattern(float2(in.sidePixelPosition, in.heightPosition.y), int(in.stylingIndex), texture0, textureSampler, opacity, texureCoordinates, screenPixelAsRealMeterFactor, scalingFactor) * half(weights.x);
        color += samplePolygonFadeInPattern(float2(in.pixelPosition.x, in.heightPosition.x), int(in.stylingIndex), texture0, textureSampler, opacity, texureCoordinates, screenPixelAsRealMeterFactor, scalingFactor) * half(weights.y);
    }
    if (discardTransparent && color.a == 0.0) discard_fragment();
    return fragmentOutWithDepthTolerance(color, in.position, logDepth, depthToleranceMeters);
}
