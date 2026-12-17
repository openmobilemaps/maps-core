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
using namespace metal;

#define MC_GLOBAL_VP_MATRIX_BUFFER_INDEX 20
#define MC_GLOBAL_ORIGIN_BUFFER_INDEX 21
#define MC_GLOBAL_SCREEN_PIXEL_FACTOR_BUFFER_INDEX 22
#define MC_GLOBAL_TIME_BUFFER_INDEX 23
#define MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX 24
#define MC_DRAPED_DEPTH_TOLERANCE_BUFFER_INDEX 19

struct FragmentOut {
    float4 color [[color(0)]];
    float depth [[depth(any)]];
};

static inline float fragmentDepth(float4 fragmentPosition,
                                  constant float4 &logarithmicDepthParameters,
                                  float cameraDistanceToleranceMeters) {
    if (logarithmicDepthParameters.x <= 0.5) {
        return fragmentPosition.z;
    }

    const float earthRadiusMeters = 6378137.0;
    float nearDistance = exp2(logarithmicDepthParameters.y);
    float cameraDepth = max(1.0 / fragmentPosition.w, nearDistance);
    // Log depth is monotonic, so testing depth(cameraDepth - tolerance) <= storedDepth
    // is equivalent to accepting cameraDepth <= storedCameraDepth + tolerance.
    float cameraDistanceTolerance = max(cameraDistanceToleranceMeters, 0.0) / earthRadiusMeters;
    if (cameraDistanceToleranceMeters > 0.0) {
        // Slope-scaled part: where the surface is seen at a grazing angle (ridge silhouettes), a
        // small height difference between the draped mesh and the depth reference becomes a large
        // difference along the view ray. Accept as many extra metres as the depth changes over a
        // few pixels of this surface, like a slope-scaled depth bias.
        const float slopePixels = 2.0;
        float depthSlope = abs(dfdx(cameraDepth)) + abs(dfdy(cameraDepth));
        cameraDistanceTolerance += slopePixels * depthSlope;
    }
    cameraDepth = max(cameraDepth - cameraDistanceTolerance, nearDistance);
    return clamp((log2(cameraDepth) - logarithmicDepthParameters.y) *
                 logarithmicDepthParameters.z, 0.0, 1.0);
}

static inline FragmentOut fragmentOut(float4 color,
                                      float4 fragmentPosition,
                                      constant float4 &logarithmicDepthParameters) {
    return {color, fragmentDepth(fragmentPosition, logarithmicDepthParameters, 0.0)};
}

static inline FragmentOut fragmentOut(half4 color,
                                      float4 fragmentPosition,
                                      constant float4 &logarithmicDepthParameters) {
    return fragmentOut(float4(color), fragmentPosition, logarithmicDepthParameters);
}

static inline FragmentOut fragmentOutWithDepthTolerance(
    float4 color,
    float4 fragmentPosition,
    constant float4 &logarithmicDepthParameters,
    float cameraDistanceToleranceMeters) {
    return {
        color,
        fragmentDepth(
            fragmentPosition,
            logarithmicDepthParameters,
            cameraDistanceToleranceMeters)
    };
}

static inline FragmentOut fragmentOutWithDepthTolerance(
    half4 color,
    float4 fragmentPosition,
    constant float4 &logarithmicDepthParameters,
    float cameraDistanceToleranceMeters) {
    return fragmentOutWithDepthTolerance(
        float4(color),
        fragmentPosition,
        logarithmicDepthParameters,
        cameraDistanceToleranceMeters);
}

struct VertexIn {
    float2 position [[attribute(0)]];
    float2 uv [[attribute(1)]];
};

// NOTE: float3 also take up 4 * sizeOf(float) bytes
// therefore we always use float4 for better alignment and to reduce errors when filling the buffer
struct Vertex3DIn {
    float4 position [[attribute(0)]];
};

struct Vertex3DLitIn {
    float4 position [[attribute(0)]];
    float4 normal [[attribute(1)]];
    float4 materialColor [[attribute(2)]];
};

struct MeshLitVertexOut {
    float4 position [[position]];
    float3 cameraCentricPos;
    float3 worldNormal;
    float2 uv;
    float3 materialColor;
};

struct Vertex3DTessellatedIn {
  float4 position [[attribute(0)]];
  float2 frameCoord [[attribute(1)]];
};

struct Vertex3DTextureIn {
    float4 position [[attribute(0)]];
    float2 uv [[attribute(1)]];
};

struct Vertex3DTextureTessellatedIn {
    float4 position [[attribute(0)]];
    float2 frameCoord [[attribute(1)]];
    float2 uv [[attribute(2)]];
    float skirtOffset [[attribute(3)]];
};

struct VertexOut {
    float4 position [[ position ]];
    float2 uv;
};

struct RasterSamplingVisualizationVertexOut {
    float4 position [[position]];
    float2 uvOverW [[center_no_perspective]];
    float2 tileUv [[center_perspective]];
    float reciprocalW [[center_no_perspective]];
    // Texel position in the terrain height-field level that displaced this vertex (see
    // terrainFieldSampledTexel); demValid is 0 where no level covers the vertex.
    float2 demTexel [[center_perspective]];
    float demValid [[center_perspective]];
};

// Fragment parameters of the sampling visualization (see SamplingVisualizationSettings.swift).
#define MC_SAMPLING_VISUALIZATION_BUFFER_INDEX 18
#define MC_SAMPLING_VISUALIZATION_PALETTE_BUFFER_INDEX 17
#define MC_SAMPLING_METRIC_RASTER 0
#define MC_SAMPLING_METRIC_DEM 1
#define MC_SAMPLING_METRIC_MESH 2
// Mesh densities are encoded times 8, so the codes cover 1/128 to 2 vertices per pixel.
#define MC_SAMPLING_MESH_ENCODING_SCALE 8.0
struct SamplingVisualizationParams {
    uint metric;
    uint tileBorders;
    uint meshLines;
    // Texel metrics: 1 measures the strongest (most detailed) direction instead of the weakest.
    uint strongestDirection;
    // 1: write each draw's tileIdentifier as a 24-bit RGB color instead of the density color, so
    // analysis tools can attribute pixels to tiles.
    uint outputTileIdentifier;
    uint tileIdentifier;
    uint padding0;
    uint padding1;
};

// terrain displacement of a draped object (see TerrainHeightField): an enabled object is lifted by
// the field height minus heightOffset (render system units, e.g. the terrain background's floor);
// a disabled one stays on the sphere
struct TerrainDisplacementParams {
    float enabled;
    float heightOffset;
    float2 padding;
};

#define MC_GLOBAL_TERRAIN_FIELD_BUFFER_INDEX 25
#define MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX 16
#define MC_TERRAIN_FIELD_MAX_LEVELS 12

// Shared terrain height field (see TerrainHeightField in the shared module): a pyramid of float
// height/coverage levels, finest first, each a window in render system coordinates (north-west corner,
// width > 0, height < 0, radians). Bound once per frame by the rendering context together with
// the level textures; levelCount == 0 means no field. Objects opt in through their
// TerrainDisplacementParams.
struct TerrainFieldParams {
    float4 windows[MC_TERRAIN_FIELD_MAX_LEVELS];
    uint levelCount;
    float blendBand; // fraction of a window's extent over which a level fades into the next one
    // 1 on GPUs without 32-bit float filtering: the levels are filtered in the shader instead
    uint manualFiltering;
    float padding;
};

typedef array<texture2d<float>, MC_TERRAIN_FIELD_MAX_LEVELS> TerrainFieldLevels;

// A render system coordinate relative to the north-west corner of window 0, x wrapped into the
// window's 2-pi period. Absolute render coordinates in float resolve only about 0.4 m; tessellated
// vertices convert their patch corners first (exact, as the corners lie close to the window) and
// interpolate the relative values, so the height lookup stays exact between the corners.
static inline float2 terrainFieldRelative(float2 renderCoord, constant TerrainFieldParams &field) {
    float4 window = field.windows[0];
    float centerX = window.x + 0.5 * window.z;
    float x = renderCoord.x - rint((renderCoord.x - centerX) / (2.0 * M_PI_F)) * 2.0 * M_PI_F;
    return float2(x - window.x, renderCoord.y - window.y);
}

// window uv of a coordinate relative to window 0 (terrainFieldRelative)
static inline float2 terrainFieldUv(float2 relative, constant TerrainFieldParams &field, uint level) {
    float4 window = field.windows[level];
    return (relative + (field.windows[0].xy - window.xy)) / window.zw;
}

// Bilinear filtering in the shader at full float precision (clamp to edge, like the hardware sampler).
// The levels are always rg32Float, which older GPUs (supports32BitFloatFiltering == false) cannot filter;
// a rg16Float field would quantize heights to 1-4 m in mountains instead.
static inline float2 terrainFieldReadBilinear(texture2d<float> field, float2 uv) {
    float2 size = float2(field.get_width(), field.get_height());
    float2 position = clamp(uv * size - 0.5, float2(0.0), size - 1.0);
    float2 corner = floor(position);
    float2 weight = position - corner;
    uint2 c0 = uint2(corner);
    uint2 c1 = min(c0 + 1, uint2(size) - 1);
    float2 top = mix(field.read(c0).rg, field.read(uint2(c1.x, c0.y)).rg, weight.x);
    float2 bottom = mix(field.read(uint2(c0.x, c1.y)).rg, field.read(c1).rg, weight.x);
    return mix(top, bottom, weight.y);
}

static inline float2 terrainFieldSampleLevel(uint level, float2 uv, constant TerrainFieldParams &field,
                                             TerrainFieldLevels levels) {
    uv = clamp(uv, 0.0, 1.0);
    if (field.manualFiltering != 0) {
        return terrainFieldReadBilinear(levels[level], uv);
    }
    constexpr sampler fieldSampler(coord::normalized, filter::linear, address::clamp_to_edge);
    return levels[level].sample(fieldSampler, uv).rg;
}

// height in render system units at a render system coordinate: the finest level containing the
// position, blended into the next coarser level towards the window edge so neighbouring vertices
// never jump between levels
static inline float terrainFieldHeightRelativeFromLevel(float2 relative, constant TerrainFieldParams &field,
                                                        TerrainFieldLevels levels, uint firstLevel) {
    uint count = min(field.levelCount, (uint)MC_TERRAIN_FIELD_MAX_LEVELS);
    for (uint l = firstLevel; l < count; ++l) {
        float2 uv = terrainFieldUv(relative, field, l);
        float edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
        if (edge < 0.0) {
            continue;
        }
        float2 sample = terrainFieldSampleLevel(l, uv, field, levels);
        // Cleared texels have zero coverage. Linear filtering must not mix missing
        // DEM data into a valid height: try a covered coarser level instead.
        if (sample.y < 0.999) {
            continue;
        }
        if (l + 1 < count && edge < field.blendBand) {
            float2 nextUv = terrainFieldUv(relative, field, l + 1);
            float nextEdge = min(min(nextUv.x, 1.0 - nextUv.x), min(nextUv.y, 1.0 - nextUv.y));
            if (nextEdge >= 0.0) {
                float2 nextSample = terrainFieldSampleLevel(l + 1, nextUv, field, levels);
                if (nextSample.y >= 0.999) {
                    return mix(nextSample.x, sample.x, edge / field.blendBand);
                }
            }
        }
        return sample.x;
    }
    return 0.0;
}

static inline float terrainFieldHeightFromLevel(float2 renderCoord, constant TerrainFieldParams &field,
                                                TerrainFieldLevels levels, uint firstLevel) {
    return terrainFieldHeightRelativeFromLevel(terrainFieldRelative(renderCoord, field), field, levels, firstLevel);
}

// Texel coordinate (in texels of that level) of the level terrainFieldHeightFromLevel(..., 0) samples
// first. Returns false where no covered level contains the position.
static inline bool terrainFieldSampledTexel(float2 renderCoord, constant TerrainFieldParams &field, TerrainFieldLevels levels,
                                            thread float2 &texel) {
    float2 relative = terrainFieldRelative(renderCoord, field);
    uint count = min(field.levelCount, (uint)MC_TERRAIN_FIELD_MAX_LEVELS);
    for (uint l = 0; l < count; ++l) {
        float2 uv = terrainFieldUv(relative, field, l);
        if (min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y)) < 0.0) {
            continue;
        }
        if (terrainFieldSampleLevel(l, uv, field, levels).y < 0.999) {
            continue;
        }
        texel = uv * float2(levels[l].get_width(), levels[l].get_height());
        return true;
    }
    texel = float2(0.0);
    return false;
}

static inline float terrainFieldHeight(float2 renderCoord, constant TerrainFieldParams &field, TerrainFieldLevels levels) {
    return terrainFieldHeightFromLevel(renderCoord, field, levels, 0);
}

// render system coordinate of a unit sphere direction (inverse of unitSpherePositionFromFrameCoordinate)
static inline float2 renderCoordinateForSphereNormal(float3 surfaceNormal) {
    float renderY = -acos(clamp(surfaceNormal.y, -1.0, 1.0));
    // Avoid the signed-zero atan2 fast-math ambiguity on the positive Z axis.
    float renderX = surfaceNormal.x == 0.0f
        ? (surfaceNormal.z > 0.0f ? M_PI_F * 0.5f : (surfaceNormal.z < 0.0f ? -M_PI_F * 0.5f : 0.0f))
        : atan2(surfaceNormal.z, -surfaceNormal.x);
    return float2(renderX, renderY);
}

// height at a render system coordinate: the field height minus the object's offset, 0 when the
// object is not displaced
static inline float drapedElevation(float2 renderCoord, TerrainDisplacementParams params, constant TerrainFieldParams &field,
                                    TerrainFieldLevels levels) {
    if (params.enabled < 0.5) {
        return 0.0;
    }
    return terrainFieldHeight(renderCoord, field, levels) - params.heightOffset;
}

// drapedElevation at a coordinate relative to window 0 (terrainFieldRelative)
static inline float drapedElevationRelative(float2 relative, TerrainDisplacementParams params, constant TerrainFieldParams &field,
                                            TerrainFieldLevels levels) {
    if (params.enabled < 0.5) {
        return 0.0;
    }
    return terrainFieldHeightRelativeFromLevel(relative, field, levels, 0) - params.heightOffset;
}

static inline float drapedElevationFromLevel(float2 renderCoord, TerrainDisplacementParams params,
                                             constant TerrainFieldParams &field, TerrainFieldLevels levels,
                                             uint firstLevel) {
    if (params.enabled < 0.5) return 0.0;
    return terrainFieldHeightFromLevel(renderCoord, field, levels, firstLevel) - params.heightOffset;
}

// elevation offset along the surface normal for a unit sphere position (absolute, incl. origins)
static inline float3 sphereElevationOffset(float3 absPosition, TerrainDisplacementParams params, constant TerrainFieldParams &field,
                                           TerrainFieldLevels levels) {
    if (params.enabled < 0.5) {
        return float3(0.0);
    }
    float3 surfaceNormal = normalize(absPosition);
    float elevation = terrainFieldHeight(renderCoordinateForSphereNormal(surfaceNormal), field, levels) - params.heightOffset;
    return surfaceNormal * elevation;
}
