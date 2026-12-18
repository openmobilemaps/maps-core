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

struct IcosahedronVertexIn {
    float2 position [[attribute(0)]];
    float value [[attribute(1)]];
};

struct IcosahedronVertexOut {
    float4 position [[ position ]];
    float value [[attribute(1)]];
};

vertex IcosahedronVertexOut
icosahedronVertexShader(const IcosahedronVertexIn vertexIn [[stage_in]],
                 constant float4x4 &mvpMatrix [[buffer(MC_GLOBAL_VP_MATRIX_BUFFER_INDEX)]])
{
    const float phi = (vertexIn.position.y - 180.0) * M_PI_F / 180.0;
    const float th = (vertexIn.position.x - 90.0) * M_PI_F / 180.0;

    float4 adjPos = float4(1.0 * sin(th) * cos(phi),
                       1.0 * cos(th),
                       -1.0 * sin(th) * sin(phi),
                       1.0);
    
    IcosahedronVertexOut out {
        .position = mvpMatrix * adjPos,
        .value = vertexIn.value
    };

    return out;
}

fragment FragmentOut
icosahedronFragmentShader(IcosahedronVertexOut in [[stage_in]],
                          constant half &color [[buffer(1)]],
                          constant float4 &logDepth [[buffer(MC_GLOBAL_LOGARITHMIC_DEPTH_BUFFER_INDEX)]])
{
    if (in.value < 0.01) {
        discard_fragment();
        return fragmentOut(half4(0, 0, 0, 0), in.position, logDepth);
    }
    half alpha = 0.6;
    return fragmentOut(
        mix(half4(half3(0.149, 0.0, 0.941) * alpha, alpha),
            half4(half3(0.51, 1.0, 0.36) * alpha, alpha), in.value),
        in.position,
        logDepth);
}
