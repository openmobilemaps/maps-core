/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#ifndef POLYGON_EXTRUSION_SHADER_COMMON
#define POLYGON_EXTRUSION_SHADER_COMMON
#include <metal_stdlib>
#include "DataStructures.metal"
using namespace metal;

struct PolygonExtrusionGroupVertexOut {
    float4 position [[ position ]];
    float stylingIndex;
    float3 normal;
    float2 gradientPosition;
};

struct PolygonExtrusionGroupStyling {
    float color[4];
    float opacity;
    float height;
    float gradient;
    float flat;
    float rounded;
    float padding[3];
};

inline PolygonExtrusionGroupVertexOut extrusionPosition(
    float4 pointPosition, float4 normalLevel, float4 insetDrop, float4 anchorUp,
    float height, float flat, float rounded, bool sphere,
    float4x4 vpMatrix, float4 originOffset, float4 tileOrigin,
    TerrainDisplacementParams terrainDisplacement,
    constant TerrainFieldParams &terrainField, TerrainFieldLevels terrainLevels)
{
    float3 local = pointPosition.xyz + insetDrop.xyz * rounded;
    float3 world = local + tileOrigin.xyz;
    float3 up = sphere ? normalize(world) : float3(0, 0, 1);
    if (sphere) {
        // Stable tile-relative normalization at sub-metre building scale.
        float delta = dot(local, local) + 2.0 * dot(local, tileOrigin.xyz);
        float radius = sqrt(1.0 + delta);
        local += world * (-delta / (radius * (1.0 + radius)));
    }
    float elevation = 0;
    float terrain = dot(sphereElevationOffset(world, terrainDisplacement, terrainField, terrainLevels), up);
    float reference = dot(sphereElevationOffset(anchorUp.xyz, terrainDisplacement, terrainField, terrainLevels), normalize(anchorUp.xyz));
    elevation = mix(terrain, reference, flat);
    float4 position = float4(local + up * (elevation + height - insetDrop.w * rounded), 1) + originOffset;
    float3 normal = normalLevel.xyz + up * anchorUp.w;
    return PolygonExtrusionGroupVertexOut {
        .position = vpMatrix * position,
        .stylingIndex = pointPosition.w,
        .normal = normal,
        .gradientPosition = float2((height - insetDrop.w * rounded) * (sphere ? 6378137.0 : 1.0), anchorUp.w),
    };
}

inline float extrusionShade(float3 normal, float2 gradientPosition, float gradient) {
    float shade = 0.55 + 0.45 * abs(dot(normalize(normal), normalize(float3(1, 2, 3))));
    float wallShade = 1.0 - 0.25 * exp(-max(gradientPosition.x, 0.0) / 20.0);
    return shade * mix(1.0, mix(wallShade, 1.0, gradientPosition.y), gradient);
}

#endif
