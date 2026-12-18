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
#include "Common.metal"
using namespace metal;

const constant float BlendScale = 100.0;
const constant float BlendOffset = 0.01;

inline float4 unitSpherePositionFromFrameCoordinate(float2 coordinate, float4 origin) {
    float x = 1.0 * sin(coordinate.y) * cos(coordinate.x) - origin.x;
    float y = 1.0 * cos(coordinate.y) - origin.y;
    float z = -1.0 * sin(coordinate.y) * sin(coordinate.x) - origin.z;
    return float4(x, y, z, 0.0);
}

inline float mercatorY(float theta) {
    return log(tan((theta + M_PI_F) * 0.5));
}

inline float mercatorTheta(float y) {
    return 2.0 * atan(exp(y)) - M_PI_F;
}

// keep in sync with MERCATOR_INTERPOLATION_DEFINITION in BaseShaderProgramOpenGl.cpp
// Terrain field coordinates: patches below 0.003 in Mercator y (finer than z11 Web Mercator tiles,
// 2 pi / 2048 = 0.00307) use the series; coarser patches use the absolute round trip.
constant float MercatorSeriesMaxPatchDy = 0.003;

// Offset of theta interpolated in Mercator space from the linear interpolation dot(theta, weights), as a
// series in the corner deviations; m1 is the rounding error of the float linear interpolation (~0
// analytically). Only valid for small spans, see mercatorSeriesCoversPatch.
inline float mercatorInterpolationOffset(float4 theta, float4 weights) {
    float linear = dot(theta, weights);
    float4 d = theta - linear;
    float sinS = -sin(linear);
    float cosS = -cos(linear);
    float invSin = 1.0 / sinS;
    float4 d2 = d * d;
    float m1 = dot(d, weights);
    float m2 = dot(d2, weights);
    float m3 = dot(d2 * d, weights);

    float curvature = invSin * (-0.5 * cosS * m2 + (1.0 + cosS * cosS) * (1.0 / 6.0) * invSin * m3);
    float u = m1 + curvature;
    return curvature + 0.5 * cosS * invSin * u * u;
}

// Whether the series of mercatorInterpolationOffset is used for a whole patch: its corners span less
// than MercatorSeriesMaxPatchDy in Mercator y (estimated as the theta extent divided by |sin theta|).
// Patch constant, so no patch mixes the series with the absolute round trip.
inline bool mercatorSeriesCoversPatch(float4 theta) {
    float3 extent = abs(theta.yzw - theta.x);
    return max3(extent.x, extent.y, extent.z) < MercatorSeriesMaxPatchDy * abs(sin(theta.x));
}

// keep in sync with TERRAIN_PATCH_FIELD_COORDINATE_DEFINITION in BaseShaderProgramOpenGl.cpp
// Terrain field coordinate (relative to window 0, see terrainFieldRelative) of a point in a patch.
// Absolute render coordinates in float resolve only about 0.4 m and the Mercator round trip through
// log/tan/atan/exp loses more, so heights looked up at absolute coordinates jitter by up to a few
// metres between neighbouring vertices and steep close-up terrain turns wavy. The corners are
// converted exactly and interpolated in float; patches sharing an edge get identical values on it.
// For Web Mercator tiles the series offset of mercatorInterpolationOffset is added, beyond its range
// the absolute round trip.
inline float terrainPatchMercatorRelativeY(float relativeY, float4 theta, float4 weights,
                                           constant TerrainFieldParams &field) {
    if (mercatorSeriesCoversPatch(theta)) {
        return relativeY + mercatorInterpolationOffset(theta, weights);
    }
    return mercatorTheta(dot(float4(mercatorY(theta.x), mercatorY(theta.y), mercatorY(theta.z), mercatorY(theta.w)), weights))
           - field.windows[0].y;
}

inline float2 quadPatchFieldCoordinate(Vertex3DTextureTessellatedIn vA, Vertex3DTextureTessellatedIn vB,
                                       Vertex3DTextureTessellatedIn vC, Vertex3DTextureTessellatedIn vD, float2 p,
                                       bool webMercator, constant TerrainFieldParams &field) {
    float2 relative = mix(mix(terrainFieldRelative(vA.frameCoord, field), terrainFieldRelative(vB.frameCoord, field), p.x),
                          mix(terrainFieldRelative(vC.frameCoord, field), terrainFieldRelative(vD.frameCoord, field), p.x), p.y);
    if (webMercator) {
        float4 weights = float4((1.0 - p.x) * (1.0 - p.y), p.x * (1.0 - p.y), (1.0 - p.x) * p.y, p.x * p.y);
        relative.y = terrainPatchMercatorRelativeY(
            relative.y, float4(vA.frameCoord.y, vB.frameCoord.y, vC.frameCoord.y, vD.frameCoord.y), weights, field);
    }
    return relative;
}

inline float2 trianglePatchFieldCoordinate(Vertex3DTextureTessellatedIn vA, Vertex3DTextureTessellatedIn vB,
                                           Vertex3DTextureTessellatedIn vC, float3 bary, bool webMercator,
                                           constant TerrainFieldParams &field) {
    float2 relative = interpolateBarycentric(terrainFieldRelative(vA.frameCoord, field), terrainFieldRelative(vB.frameCoord, field),
                                             terrainFieldRelative(vC.frameCoord, field), bary);
    if (webMercator) {
        relative.y = terrainPatchMercatorRelativeY(
            relative.y, float4(vA.frameCoord.y, vB.frameCoord.y, vC.frameCoord.y, vA.frameCoord.y), float4(bary, 0.0), field);
    }
    return relative;
}

[[patch(quad, 4)]] vertex VertexOut
quadTessellationVertexShader(const patch_control_point<Vertex3DTextureTessellatedIn> controlPoints [[stage_in]],
                             const float2 positionInPatch [[position_in_patch]],
                             constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                             constant float4x4 &mMatrix [[buffer(2)]],
                             constant float4 &originOffset [[buffer(3)]],
                             constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
                             constant bool &is3d [[buffer(5)]],
                             constant bool &webMercator [[buffer(7)]])
{
    Vertex3DTextureTessellatedIn vA = controlPoints[0];
    Vertex3DTextureTessellatedIn vB = controlPoints[1];
    Vertex3DTextureTessellatedIn vC = controlPoints[2];
    Vertex3DTextureTessellatedIn vD = controlPoints[3];
    half2 p = half2(positionInPatch);
    
    float4 position = interpolateBilinearFast(vA.position, vB.position, vC.position, vD.position, p);
    if (is3d) {
        float2 frameCoord = interpolateBilinearFast(vA.frameCoord, vB.frameCoord, vC.frameCoord, vD.frameCoord, p);
        if (webMercator) {
            float top = mix(mercatorY(vA.frameCoord.y), mercatorY(vB.frameCoord.y), float(p.x));
            float bottom = mix(mercatorY(vC.frameCoord.y), mercatorY(vD.frameCoord.y), float(p.x));
            frameCoord.y = mercatorTheta(mix(top, bottom, float(p.y)));
        }
        float4 bent = unitSpherePositionFromFrameCoordinate(frameCoord, origin) - originOffset;
        float blend = saturate(length(originOffset) * BlendScale - BlendOffset);
        position = mix(position, bent, blend);
    }
    float2 uv = interpolateBilinearFast(vA.uv, vB.uv, vC.uv, vD.uv, p);
    
    VertexOut out {
        .position = vpMatrix * ((mMatrix * float4(position.xyz, 1.0)) + originOffset),
        .uv = uv
    };
  
    return out;
}

[[patch(quad, 4)]] vertex RasterSamplingVisualizationVertexOut
quadTessellationSamplingVisualizationVertexShader(
    const patch_control_point<Vertex3DTextureTessellatedIn> controlPoints [[stage_in]],
    const float2 positionInPatch [[position_in_patch]],
    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
    constant float4x4 &mMatrix [[buffer(2)]],
    constant float4 &originOffset [[buffer(3)]],
    constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
    constant bool &is3d [[buffer(5)]],
    constant bool &webMercator [[buffer(7)]])
{
    Vertex3DTextureTessellatedIn vA = controlPoints[0];
    Vertex3DTextureTessellatedIn vB = controlPoints[1];
    Vertex3DTextureTessellatedIn vC = controlPoints[2];
    Vertex3DTextureTessellatedIn vD = controlPoints[3];
    half2 p = half2(positionInPatch);

    float4 position = interpolateBilinearFast(vA.position, vB.position, vC.position, vD.position, p);
    if (is3d) {
        // Same geometry as quadTessellationVertexShader, so the measured derivatives match the normal render.
        float2 frameCoord = interpolateBilinearFast(vA.frameCoord, vB.frameCoord, vC.frameCoord, vD.frameCoord, p);
        if (webMercator) {
            float top = mix(mercatorY(vA.frameCoord.y), mercatorY(vB.frameCoord.y), float(p.x));
            float bottom = mix(mercatorY(vC.frameCoord.y), mercatorY(vD.frameCoord.y), float(p.x));
            frameCoord.y = mercatorTheta(mix(top, bottom, float(p.y)));
        }
        float4 bent = unitSpherePositionFromFrameCoordinate(frameCoord, origin) - originOffset;
        float blend = saturate(length(originOffset) * BlendScale - BlendOffset);
        position = mix(position, bent, blend);
    }
    float2 uv = interpolateBilinearFast(vA.uv, vB.uv, vC.uv, vD.uv, p);
    float4 clipPosition = vpMatrix * ((mMatrix * float4(position.xyz, 1.0)) + originOffset);
    float reciprocalW = 1.0 / clipPosition.w;
    return RasterSamplingVisualizationVertexOut {
        .position = clipPosition,
        .uvOverW = uv * reciprocalW,
        .tileUv = positionInPatch,
        .reciprocalW = reciprocalW,
        .demTexel = float2(0.0),
        .demValid = 0.0
    };
}

[[patch(triangle, 3)]] vertex VertexOut
texturedPolygonTessellationVertexShader(const patch_control_point<Vertex3DTextureTessellatedIn> controlPoints [[stage_in]],
                                        const float3 positionInPatch [[position_in_patch]],
                                        constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                                        constant float4x4 &mMatrix [[buffer(2)]],
                                        constant float4 &originOffset [[buffer(3)]],
                                        constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
                                        constant bool &is3d [[buffer(5)]],
                                        constant bool &webMercator [[buffer(7)]])
{
    Vertex3DTextureTessellatedIn vA = controlPoints[0];
    Vertex3DTextureTessellatedIn vB = controlPoints[1];
    Vertex3DTextureTessellatedIn vC = controlPoints[2];

    float4 position = interpolateBarycentric(vA.position, vB.position, vC.position, positionInPatch);
    if (is3d) {
        float2 frameCoord = interpolateBarycentric(vA.frameCoord, vB.frameCoord, vC.frameCoord, positionInPatch);
        if (webMercator) {
            frameCoord.y = mercatorTheta(interpolateBarycentric(mercatorY(vA.frameCoord.y),
                                                                mercatorY(vB.frameCoord.y),
                                                                mercatorY(vC.frameCoord.y),
                                                                positionInPatch));
        }
        float4 bent = unitSpherePositionFromFrameCoordinate(frameCoord, origin) - originOffset;
        float blend = saturate(length(originOffset) * BlendScale - BlendOffset);
        position = mix(position, bent, blend);
    }
    float2 uv = interpolateBarycentric(vA.uv, vB.uv, vC.uv, positionInPatch);

    VertexOut out {
        .position = vpMatrix * ((mMatrix * float4(position.xyz, 1.0)) + originOffset),
        .uv = uv
    };

    return out;
}

[[patch(triangle, 3)]] vertex RasterSamplingVisualizationVertexOut
texturedPolygonTessellationSamplingVisualizationVertexShader(
    const patch_control_point<Vertex3DTextureTessellatedIn> controlPoints [[stage_in]],
    const float3 positionInPatch [[position_in_patch]],
    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
    constant float4x4 &mMatrix [[buffer(2)]],
    constant float4 &originOffset [[buffer(3)]],
    constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
    constant bool &is3d [[buffer(5)]],
    constant bool &webMercator [[buffer(7)]])
{
    Vertex3DTextureTessellatedIn vA = controlPoints[0];
    Vertex3DTextureTessellatedIn vB = controlPoints[1];
    Vertex3DTextureTessellatedIn vC = controlPoints[2];

    float4 position = interpolateBarycentric(vA.position, vB.position, vC.position, positionInPatch);
    if (is3d) {
        float2 frameCoord = interpolateBarycentric(vA.frameCoord, vB.frameCoord, vC.frameCoord, positionInPatch);
        if (webMercator) {
            frameCoord.y = mercatorTheta(interpolateBarycentric(mercatorY(vA.frameCoord.y),
                                                                mercatorY(vB.frameCoord.y),
                                                                mercatorY(vC.frameCoord.y),
                                                                positionInPatch));
        }
        float4 bent = unitSpherePositionFromFrameCoordinate(frameCoord, origin) - originOffset;
        float blend = saturate(length(originOffset) * BlendScale - BlendOffset);
        position = mix(position, bent, blend);
    }

    float2 uv = interpolateBarycentric(vA.uv, vB.uv, vC.uv, positionInPatch);
    float4 clipPosition = vpMatrix * ((mMatrix * float4(position.xyz, 1.0)) + originOffset);
    float reciprocalW = 1.0 / clipPosition.w;
    return RasterSamplingVisualizationVertexOut {
        .position = clipPosition,
        .uvOverW = uv * reciprocalW,
        .tileUv = uv,
        .reciprocalW = reciprocalW,
        .demTexel = float2(0.0),
        .demValid = 0.0
    };
}

[[patch(triangle, 3)]] vertex VertexOut
polygonTessellationVertexShader(const patch_control_point<Vertex3DTessellatedIn> controlPoints [[stage_in]],
                                const float3 positionInPatch [[position_in_patch]],
                                constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                                constant float4x4 &mMatrix [[buffer(2)]],
                                constant float4 &originOffset [[buffer(3)]],
                                constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
                                constant bool &is3d [[buffer(5)]],
                                constant TerrainDisplacementParams &terrainDisplacement [[buffer(6)]],
                                constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                                TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    Vertex3DTessellatedIn vA = controlPoints[0];
    Vertex3DTessellatedIn vB = controlPoints[1];
    Vertex3DTessellatedIn vC = controlPoints[2];

    float4 position = interpolateBarycentric(vA.position, vB.position, vC.position, positionInPatch);
    if (is3d) {
        float2 frameCoord = interpolateBarycentric(vA.frameCoord, vB.frameCoord, vC.frameCoord, positionInPatch);
        float4 bent = unitSpherePositionFromFrameCoordinate(frameCoord, origin) - originOffset;
        float blend = saturate(length(originOffset) * BlendScale - BlendOffset);
        position = mix(position, bent, blend);

        if (terrainDisplacement.enabled > 0.5) {
            float3 surfaceNormal = normalize(position.xyz + origin.xyz + originOffset.xyz);
            // interpolate window-relative corners, see quadPatchFieldCoordinate
            float2 fieldCoord = interpolateBarycentric(terrainFieldRelative(vA.frameCoord, terrainField),
                                                       terrainFieldRelative(vB.frameCoord, terrainField),
                                                       terrainFieldRelative(vC.frameCoord, terrainField), positionInPatch);
            float elevation = drapedElevationRelative(fieldCoord, terrainDisplacement, terrainField, terrainLevels);
            position.xyz += surfaceNormal * elevation;
        }
    }

    VertexOut out {
        .position = vpMatrix * (float4(position.xyz, 1.0) + originOffset),
    };

    return out;
}

[[patch(quad, 4)]] vertex VertexOut
quadTessellationDisplacementVertexShader(const patch_control_point<Vertex3DTextureTessellatedIn> controlPoints [[stage_in]],
                                         const float2 positionInPatch [[position_in_patch]],
                                         constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                                         constant float4x4 &mMatrix [[buffer(2)]],
                                         constant float4 &originOffset [[buffer(3)]],
                                         constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
                                         constant uint &is3d [[buffer(5)]],
                                         constant TerrainDisplacementParams &terrainDisplacement [[buffer(6)]],
                                         constant uint &webMercator [[buffer(7)]],
                                         constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                                         TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    Vertex3DTextureTessellatedIn vA = controlPoints[0];
    Vertex3DTextureTessellatedIn vB = controlPoints[1];
    Vertex3DTextureTessellatedIn vC = controlPoints[2];
    Vertex3DTextureTessellatedIn vD = controlPoints[3];
    half2 p = half2(positionInPatch);

    float4 position = interpolateBilinearFast(vA.position, vB.position, vC.position, vD.position, p);
    float2 uv = interpolateBilinearFast(vA.uv, vB.uv, vC.uv, vD.uv, p);

    if (is3d != 0) {
        float2 frameCoord = interpolateBilinearFast(vA.frameCoord, vB.frameCoord, vC.frameCoord, vD.frameCoord, p);
        if (webMercator != 0) {
            float top = mix(mercatorY(vA.frameCoord.y), mercatorY(vB.frameCoord.y), float(p.x));
            float bottom = mix(mercatorY(vC.frameCoord.y), mercatorY(vD.frameCoord.y), float(p.x));
            frameCoord.y = mercatorTheta(mix(top, bottom, float(p.y)));
        }
        float2 fieldCoord = quadPatchFieldCoordinate(vA, vB, vC, vD, positionInPatch, webMercator != 0, terrainField);
        float4 bent = unitSpherePositionFromFrameCoordinate(frameCoord, origin) - originOffset;
        float blend = saturate(length(originOffset) * BlendScale - BlendOffset);
        position = mix(position, bent, blend);

        if (terrainDisplacement.enabled > 0.5) {
            float3 surfaceNormal = normalize(position.xyz + origin.xyz + originOffset.xyz);
            float elevation = drapedElevationRelative(fieldCoord, terrainDisplacement, terrainField, terrainLevels);
            position.xyz += surfaceNormal * elevation;
        }
    }

    VertexOut out {
        .position = vpMatrix * ((mMatrix * float4(position.xyz, 1)) + originOffset),
        .uv = uv
    };

    return out;
}

[[patch(quad, 4)]] vertex RasterSamplingVisualizationVertexOut
quadTessellationDisplacementSamplingVisualizationVertexShader(
    const patch_control_point<Vertex3DTextureTessellatedIn> controlPoints [[stage_in]],
    const float2 positionInPatch [[position_in_patch]],
    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
    constant float4x4 &mMatrix [[buffer(2)]],
    constant float4 &originOffset [[buffer(3)]],
    constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
    constant bool &is3d [[buffer(5)]],
    constant TerrainDisplacementParams &terrainDisplacement [[buffer(6)]],
    constant bool &webMercator [[buffer(7)]],
    constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
    TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    Vertex3DTextureTessellatedIn vA = controlPoints[0];
    Vertex3DTextureTessellatedIn vB = controlPoints[1];
    Vertex3DTextureTessellatedIn vC = controlPoints[2];
    Vertex3DTextureTessellatedIn vD = controlPoints[3];
    half2 p = half2(positionInPatch);

    float4 position = interpolateBilinearFast(vA.position, vB.position, vC.position, vD.position, p);
    float2 uv = interpolateBilinearFast(vA.uv, vB.uv, vC.uv, vD.uv, p);

    float2 demTexel = float2(0.0);
    float demValid = 0.0;
    if (is3d) {
        float2 frameCoord = interpolateBilinearFast(vA.frameCoord, vB.frameCoord, vC.frameCoord, vD.frameCoord, p);
        if (webMercator) {
            float top = mix(mercatorY(vA.frameCoord.y), mercatorY(vB.frameCoord.y), float(p.x));
            float bottom = mix(mercatorY(vC.frameCoord.y), mercatorY(vD.frameCoord.y), float(p.x));
            frameCoord.y = mercatorTheta(mix(top, bottom, float(p.y)));
        }
        float2 fieldCoord = quadPatchFieldCoordinate(vA, vB, vC, vD, positionInPatch, webMercator, terrainField);
        float4 bent = unitSpherePositionFromFrameCoordinate(frameCoord, origin) - originOffset;
        float blend = saturate(length(originOffset) * BlendScale - BlendOffset);
        position = mix(position, bent, blend);

        if (terrainDisplacement.enabled > 0.5) {
            float3 surfaceNormal = normalize(position.xyz + origin.xyz + originOffset.xyz);
            float elevation = drapedElevationRelative(fieldCoord, terrainDisplacement, terrainField, terrainLevels);
            position.xyz += surfaceNormal * elevation;
            demValid = terrainFieldSampledTexel(frameCoord, terrainField, terrainLevels, demTexel) ? 1.0 : 0.0;
        }
    }

    float4 clipPosition = vpMatrix * ((mMatrix * float4(position.xyz, 1)) + originOffset);
    float reciprocalW = 1.0 / clipPosition.w;
    RasterSamplingVisualizationVertexOut out {
        .position = clipPosition,
        .uvOverW = uv * reciprocalW,
        .tileUv = positionInPatch,
        .reciprocalW = reciprocalW,
        .demTexel = demTexel,
        .demValid = demValid
    };
    return out;
}

[[patch(triangle, 3)]] vertex VertexOut
texturedPolygonTessellationDisplacementVertexShader(const patch_control_point<Vertex3DTextureTessellatedIn> controlPoints [[stage_in]],
                                                    const float3 positionInPatch [[position_in_patch]],
                                                    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
                                                    constant float4x4 &mMatrix [[buffer(2)]],
                                                    constant float4 &originOffset [[buffer(3)]],
                                                    constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
                                                    constant bool &is3d [[buffer(5)]],
                                                    constant TerrainDisplacementParams &terrainDisplacement [[buffer(6)]],
                                                    constant bool &webMercator [[buffer(7)]],
                                                    constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
                                                    TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    Vertex3DTextureTessellatedIn vA = controlPoints[0];
    Vertex3DTextureTessellatedIn vB = controlPoints[1];
    Vertex3DTextureTessellatedIn vC = controlPoints[2];

    float4 position = interpolateBarycentric(vA.position, vB.position, vC.position, positionInPatch);
    float2 uv = interpolateBarycentric(vA.uv, vB.uv, vC.uv, positionInPatch);

    if (is3d) {
        float2 frameCoord = interpolateBarycentric(vA.frameCoord, vB.frameCoord, vC.frameCoord, positionInPatch);
        if (webMercator) {
            frameCoord.y = mercatorTheta(interpolateBarycentric(mercatorY(vA.frameCoord.y),
                                                                mercatorY(vB.frameCoord.y),
                                                                mercatorY(vC.frameCoord.y),
                                                                positionInPatch));
        }
        float2 fieldCoord = trianglePatchFieldCoordinate(vA, vB, vC, positionInPatch, webMercator, terrainField);
        float4 bent = unitSpherePositionFromFrameCoordinate(frameCoord, origin) - originOffset;
        float blend = saturate(length(originOffset) * BlendScale - BlendOffset);
        position = mix(position, bent, blend);

        const float skirtOffset = interpolateBarycentric(vA.skirtOffset, vB.skirtOffset, vC.skirtOffset, positionInPatch);
        if (terrainDisplacement.enabled > 0.5) {
            float3 surfaceNormal = normalize(position.xyz + origin.xyz + originOffset.xyz);
            float elevation = drapedElevationRelative(fieldCoord, terrainDisplacement, terrainField, terrainLevels);
            position.xyz += surfaceNormal * (elevation - skirtOffset);
        }
    }

    VertexOut out {
        .position = vpMatrix * ((mMatrix * float4(position.xyz, 1.0)) + originOffset),
        .uv = uv
    };

    return out;
}

[[patch(triangle, 3)]] vertex RasterSamplingVisualizationVertexOut
texturedPolygonTessellationDisplacementSamplingVisualizationVertexShader(
    const patch_control_point<Vertex3DTextureTessellatedIn> controlPoints [[stage_in]],
    const float3 positionInPatch [[position_in_patch]],
    constant float4x4 &vpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]],
    constant float4x4 &mMatrix [[buffer(2)]],
    constant float4 &originOffset [[buffer(3)]],
    constant float4 &origin [[buffer(MC_GLOBAL_ORIGIN_BUFFER_INDEX)]],
    constant bool &is3d [[buffer(5)]],
    constant TerrainDisplacementParams &terrainDisplacement [[buffer(6)]],
    constant bool &webMercator [[buffer(7)]],
    constant TerrainFieldParams &terrainField [[buffer(MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX)]],
    TerrainFieldLevels terrainLevels [[texture(MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX)]])
{
    Vertex3DTextureTessellatedIn vA = controlPoints[0];
    Vertex3DTextureTessellatedIn vB = controlPoints[1];
    Vertex3DTextureTessellatedIn vC = controlPoints[2];

    float4 position = interpolateBarycentric(vA.position, vB.position, vC.position, positionInPatch);
    float2 uv = interpolateBarycentric(vA.uv, vB.uv, vC.uv, positionInPatch);

    float2 demTexel = float2(0.0);
    float demValid = 0.0;
    if (is3d) {
        float2 frameCoord = interpolateBarycentric(vA.frameCoord, vB.frameCoord, vC.frameCoord, positionInPatch);
        if (webMercator) {
            frameCoord.y = mercatorTheta(interpolateBarycentric(mercatorY(vA.frameCoord.y),
                                                                mercatorY(vB.frameCoord.y),
                                                                mercatorY(vC.frameCoord.y),
                                                                positionInPatch));
        }
        float2 fieldCoord = trianglePatchFieldCoordinate(vA, vB, vC, positionInPatch, webMercator, terrainField);
        float4 bent = unitSpherePositionFromFrameCoordinate(frameCoord, origin) - originOffset;
        float blend = saturate(length(originOffset) * BlendScale - BlendOffset);
        position = mix(position, bent, blend);

        if (terrainDisplacement.enabled > 0.5) {
            float3 surfaceNormal = normalize(position.xyz + origin.xyz + originOffset.xyz);
            float elevation = drapedElevationRelative(fieldCoord, terrainDisplacement, terrainField, terrainLevels);
            float skirtOffset = interpolateBarycentric(vA.skirtOffset, vB.skirtOffset, vC.skirtOffset, positionInPatch);
            position.xyz += surfaceNormal * (elevation - skirtOffset);
            demValid = terrainFieldSampledTexel(frameCoord, terrainField, terrainLevels, demTexel) ? 1.0 : 0.0;
        }
    }

    float4 clipPosition = vpMatrix * ((mMatrix * float4(position.xyz, 1.0)) + originOffset);
    float reciprocalW = 1.0 / clipPosition.w;
    return RasterSamplingVisualizationVertexOut {
        .position = clipPosition,
        .uvOverW = uv * reciprocalW,
        .tileUv = uv,
        .reciprocalW = reciprocalW,
        .demTexel = demTexel,
        .demValid = demValid
    };
}
