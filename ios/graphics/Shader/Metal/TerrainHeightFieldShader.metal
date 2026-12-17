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

// Blits one raster-dem tile into the shared terrain height field (a two-channel float
// target: height and coverage, see TerrainHeightField in the shared module). The quad vertices are given in render
// system coordinates (Quad2d frame, 2d path); the window maps them into the target.
struct TerrainHeightFieldBlitParams {
    float4 window; // north-west corner x/y, width (> 0), height (< 0), render system coordinates
    float4 decode; // rgb factors and base shift: height = dot(rgb, decode.xyz) - decode.w
};

vertex VertexOut
terrainHeightFieldBlitVertexShader(const Vertex3DTextureIn vertexIn [[stage_in]],
                                   constant TerrainHeightFieldBlitParams &params [[buffer(4)]])
{
    float2 uv = (vertexIn.position.xy - params.window.xy) / params.window.zw;
    VertexOut out {
        // row 0 of the target is the northern edge of the window
        .position = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0),
        .uv = vertexIn.uv
    };
    return out;
}

static float
terrainHeightFieldBlitHeightAt(texture2d<float> demTexture, int2 texel, int2 maxTexel, float4 decode)
{
    float3 rgb = demTexture.read(uint2(clamp(texel, int2(0), maxTexel))).rgb;
    // restore the exact 8-bit values, in case the read returns reduced precision
    rgb = floor(rgb * 255.0 + 0.5) / 255.0;
    return dot(rgb, decode.xyz) - decode.w;
}

fragment float4
terrainHeightFieldBlitFragmentShader(VertexOut in [[stage_in]],
                                     constant TerrainHeightFieldBlitParams &params [[buffer(1)]],
                                     texture2d<float> demTexture [[texture(0)]])
{
    // Hardware bilinear filtering of 8-bit textures runs at reduced precision, which loses the carry
    // between the packed channels. Decode the four neighbours to meters first, then interpolate.
    const int2 size = int2(demTexture.get_width(), demTexture.get_height());
    const int2 maxTexel = size - int2(1);
    const float2 position = in.uv * float2(size) - 0.5;
    const float2 base = floor(position);
    const float2 weight = position - base;
    const int2 texel = int2(base);
    const float northRow = mix(terrainHeightFieldBlitHeightAt(demTexture, texel, maxTexel, params.decode),
                               terrainHeightFieldBlitHeightAt(demTexture, texel + int2(1, 0), maxTexel, params.decode), weight.x);
    const float southRow = mix(terrainHeightFieldBlitHeightAt(demTexture, texel + int2(0, 1), maxTexel, params.decode),
                               terrainHeightFieldBlitHeightAt(demTexture, texel + int2(1, 1), maxTexel, params.decode), weight.x);
    return float4(mix(northRow, southRow, weight.y), 1.0, 0.0, 1.0);
}
